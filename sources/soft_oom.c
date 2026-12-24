/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <odyssey.h>

#include <sys/types.h>
#include <dirent.h>
#include <signal.h>
#include <unistd.h>

#include <machinarium/file.h>
#include <machinarium/machinarium.h>
#include <machinarium/machine.h>
#include <machinarium/memory.h>

#include <soft_oom.h>
#include <config.h>
#include <od_memory.h>
#include <util.h>
#include <injection.h>
#include <router.h>
#include <global.h>
#include <instance.h>

#define SOFT_OOM_LOG_CONTEXT "soft-oom"
#define PROC_DIR_PATH "/proc"
#define PROC_COMM_FMT "/proc/%d/comm"
#define PROC_SMAPS_ROLLUP "/proc/%d/smaps_rollup"
#define PROC_STAT_FMT "/proc/%d/stat"
#define PROC_MEMINFO "/proc/meminfo"
#define PROC_PRESSURE_MEMORY "/proc/pressure/memory"
#define PROC_PRESSURE_IO "/proc/pressure/io"
#define PROC_VMSTAT "/proc/vmstat"
#define KSWAPD_COMM "kswapd"
#define POSTGRES_COMM "postgres"

static inline int od_soft_oom_get_system_memory_consumption(uint64_t *result)
{
	char *buf;
	size_t size;
	if (mm_file_read_all(PROC_MEMINFO, &buf, &size) != 0) {
		od_gerror(NULL, NULL, "can't open '%s': %s", PROC_MEMINFO,
			  strerror(errno));
		return NOT_OK_RESPONSE;
	}

	int64_t mem_available, mem_total;

	od_soft_oom_get_system_memory_consumption_from_meminfo(
		buf, &mem_available, &mem_total);

	mm_free(buf);

	int64_t mem_used = mem_total - mem_available;

	if (mem_used >= 0) {
		*result = (uint64_t)mem_used;

		od_glog(NULL, NULL,
			"updated memory consumption for system: %" PRIu64
			" bytes",
			*result);
	} else {
		od_glog(NULL, NULL,
			"got negative mem used: total = %" PRId64 " bytes"
			", available = %" PRId64 " bytes",
			mem_total, mem_available);
		*result = 0;
	}

	return OK_RESPONSE;
}

void od_soft_oom_get_system_memory_consumption_from_meminfo(
	char *meminfo, int64_t *mem_available, int64_t *mem_total)
{
	*mem_available = 0;
	*mem_total = 0;

	char *cursor = meminfo;
	char *line;
	while ((line = od_next_line(&cursor)) != NULL) {
		if (sscanf(line, "MemAvailable: %" PRId64 " kB",
			   mem_available) == 1) {
			continue;
		}

		if (sscanf(line, "MemTotal: %" PRId64 " kB", mem_total) == 1) {
			continue;
		}
	}

	*mem_available *= 1024;
	*mem_total *= 1024;
}

/* both /proc/pressure/memory and /proc/pressure/io have the same format */
static inline void
od_soft_oom_get_psi_full_avg10_from_buffer(char *buf, double *full_avg10)
{
	*full_avg10 = 0;

	char *cursor = buf;
	char *line;
	while ((line = od_next_line(&cursor)) != NULL) {
		if (sscanf(line, "full avg10=%lf", full_avg10) == 1) {
			break;
		}
	}
}

void od_soft_oom_get_psi_memory_pressure_from_buffer(char *buf,
						     double *full_avg10)
{
	od_soft_oom_get_psi_full_avg10_from_buffer(buf, full_avg10);
}

static inline int od_soft_oom_read_psi(const char *path, double *full_avg10)
{
	char *buf;
	size_t size;
	if (mm_file_read_all(path, &buf, &size) != 0) {
		od_gerror(NULL, NULL, "can't open '%s': %s", path,
			  strerror(errno));
		return NOT_OK_RESPONSE;
	}

	od_soft_oom_get_psi_full_avg10_from_buffer(buf, full_avg10);

	mm_free(buf);

	return OK_RESPONSE;
}

void od_soft_oom_get_io_pressure_from_buffer(char *buf, double *full_avg10)
{
	od_soft_oom_get_psi_full_avg10_from_buffer(buf, full_avg10);
}

void od_soft_oom_get_pgscan_from_buffer(char *buf, uint64_t *result)
{
	/*
	 * sum all pgscan counters (pgscan_kswapd, pgscan_direct, ...) -
	 * the same value oomd's memory_reclaim plugin reads from cgroup
	 * memory.stat, but for the whole system
	 */
	uint64_t pgscan = 0;

	char *cursor = buf;
	char *line;
	while ((line = od_next_line(&cursor)) != NULL) {
		if (strncmp(line, "pgscan", 6) != 0) {
			continue;
		}

		uint64_t value;
		if (sscanf(line, "%*s %" SCNu64, &value) == 1) {
			pgscan += value;
		}
	}

	*result = pgscan;
}

static inline int od_soft_oom_get_pgscan(uint64_t *result)
{
	char *buf;
	size_t size;
	if (mm_file_read_all(PROC_VMSTAT, &buf, &size) != 0) {
		od_gerror(NULL, NULL, "can't open '%s': %s", PROC_VMSTAT,
			  strerror(errno));
		return NOT_OK_RESPONSE;
	}

	od_soft_oom_get_pgscan_from_buffer(buf, result);

	mm_free(buf);

	return OK_RESPONSE;
}

void od_soft_oom_get_cpu_time_from_stat_buffer(char *buf, uint64_t *result)
{
	*result = 0;

	/*
	 * /proc/<pid>/stat format (man 5 proc):
	 *   pid (comm) state ppid pgrp session tty_nr tpgid flags minflt
	 *   cminflt majflt cmajflt utime stime ...
	 * comm may contain spaces and parentheses, so search for the last ')'
	 */
	char *comm_end = strrchr(buf, ')');
	if (comm_end == NULL) {
		return;
	}

	uint64_t utime = 0;
	uint64_t stime = 0;

	/* skip state, then ppid..cmajflt (10 fields) */
	if (sscanf(comm_end + 1,
		   " %*c %*u %*u %*u %*u %*u %*u %*u %*u %*u %*u %" SCNu64
		   " %" SCNu64,
		   &utime, &stime) != 2) {
		return;
	}

	*result = utime + stime;
}

static inline void strstrip_right(char *s)
{
	size_t size;
	char *end;
	size = strlen(s);
	if (!size) {
		return;
	}
	end = s + size - 1;
	while (end >= s && isspace(*end)) {
		end--;
	}
	*(end + 1) = '\0';
}

static inline int od_soft_oom_is_target_process(const char *target_comm,
						pid_t pid, char *pid_comm,
						int *result)
{
	char comm_path[256];

	snprintf(comm_path, sizeof(comm_path), PROC_COMM_FMT, pid);

	char *buf;
	size_t size;
	if (mm_file_read_all(comm_path, &buf, &size) != 0) {
		return NOT_OK_RESPONSE;
	}

	char *cursor = buf;
	char *comm = od_next_line(&cursor);
	if (comm == NULL) {
		mm_free(buf);
		return NOT_OK_RESPONSE;
	}

	*result = 0;

	if (strstr(comm, target_comm) != NULL) {
		*result = 1;
		strstrip_right(comm);
		strncpy(pid_comm, comm, 32 - 1);
		pid_comm[32 - 1] = '\0';
	}

	mm_free(buf);

	return OK_RESPONSE;
}

static inline int od_soft_oom_accumulate_process_pss(pid_t pid,
						     uint64_t *result)
{
	char smaps_path[256];
	snprintf(smaps_path, sizeof(smaps_path), PROC_SMAPS_ROLLUP, pid);

	char *buf;
	size_t size;
	if (mm_file_read_all(smaps_path, &buf, &size) != 0) {
		return NOT_OK_RESPONSE;
	}

	size_t pss_kb = 0;
	char *cursor = buf;
	char *line;
	while ((line = od_next_line(&cursor)) != NULL) {
		if (sscanf(line, "Pss:%zu", &pss_kb) == 1) {
			break;
		}
	}
	mm_free(buf);

	*result += (pss_kb * 1024);

	return OK_RESPONSE;
}

typedef int (*od_soft_oom_proc_cb)(pid_t pid, const char *comm, void *arg);

static inline int od_soft_oom_iterate_procs_by_comm(const char *comm,
						    od_soft_oom_proc_cb cb,
						    void *arg)
{
	DIR *proc_dir = opendir(PROC_DIR_PATH);
	if (proc_dir == NULL) {
		od_gerror(NULL, NULL, "can't open " PROC_DIR_PATH ": %s",
			  strerror(errno));
		return NOT_OK_RESPONSE;
	}

	int rc = OK_RESPONSE;

	while (1) {
		struct dirent *entry = readdir(proc_dir);
		if (entry == NULL) {
			break;
		}

		if (entry->d_type != DT_DIR) {
			continue;
		}

		pid_t pid = atoi(entry->d_name);
		if (pid <= 0) {
			continue;
		}

		int is_target = 0;
		char pid_comm[32];
		if (od_soft_oom_is_target_process(comm, pid, pid_comm,
						  &is_target) != OK_RESPONSE) {
			od_gerror(NULL, NULL, "can't check pid %d: %s", pid,
				  strerror(errno));
			continue;
		}

		if (!is_target) {
			continue;
		}

		rc = cb(pid, pid_comm, arg);

		if (rc != OK_RESPONSE) {
			break;
		}
	}

	closedir(proc_dir);

	return rc;
}

static inline int od_soft_oom_kswapd_cpu_time_cb(pid_t pid, const char *comm,
						 void *arg)
{
	(void)comm;

	typedef struct {
		uint64_t total;
		int npids;
	} kswapd_cpu_arg_t;

	kswapd_cpu_arg_t *karg = arg;

	char stat_path[256];
	snprintf(stat_path, sizeof(stat_path), PROC_STAT_FMT, pid);

	char *buf;
	size_t size;
	if (mm_file_read_all(stat_path, &buf, &size) != 0) {
		/* return ok in order to not stop on errors */
		return OK_RESPONSE;
	}

	uint64_t cpu_time = 0;
	od_soft_oom_get_cpu_time_from_stat_buffer(buf, &cpu_time);
	mm_free(buf);

	karg->total += cpu_time;
	++karg->npids;

	return OK_RESPONSE;
}

static inline int od_soft_oom_get_kswapd_cpu_time(uint64_t *result)
{
	typedef struct {
		uint64_t total;
		int npids;
	} kswapd_cpu_arg_t;

	kswapd_cpu_arg_t arg = { .total = 0, .npids = 0 };

	int rc = od_soft_oom_iterate_procs_by_comm(
		KSWAPD_COMM, od_soft_oom_kswapd_cpu_time_cb, &arg);

	*result = arg.total;

	if (rc != OK_RESPONSE || arg.npids == 0) {
		return NOT_OK_RESPONSE;
	}

	return OK_RESPONSE;
}

typedef struct {
	uint64_t *result;
	int npids;
} aggregate_pss_cb_arg_t;

static inline int
od_soft_oom_aggregate_consumption_cb(pid_t pid, const char *comm, void *arg)
{
	aggregate_pss_cb_arg_t *carg = arg;

	if (od_soft_oom_accumulate_process_pss(pid, carg->result) !=
	    OK_RESPONSE) {
		od_gerror(NULL, NULL,
			  "can't accumulate pss from pid %d (%s): %s", pid,
			  comm, strerror(errno));
		/* return ok in order to not stop on errors */
		return OK_RESPONSE;
	}

	++carg->npids;

	return OK_RESPONSE;
}

typedef struct {
	uint64_t pss;
	char comm[32];
	pid_t pid;
} proc_pss_info_t;

int proc_pss_info_desc_cmp(const void *a, const void *b)
{
	const proc_pss_info_t *aa = a;
	const proc_pss_info_t *bb = b;

	/* can't do substraction here because numbers are unsigned? */

	if (aa->pss > bb->pss) {
		return -1;
	}

	if (aa->pss < bb->pss) {
		return 1;
	}

	return 0;
}

typedef struct {
	proc_pss_info_t *infos;
	size_t count;
	size_t capacity;
} list_procs_arg_t;

static inline void list_procs_arg_init(list_procs_arg_t *arg)
{
	arg->capacity = 0;
	arg->count = 0;
	arg->infos = NULL;
}

static inline void list_procs_arg_destroy(list_procs_arg_t *arg)
{
	od_free(arg->infos);
}

static inline int list_procs_add(list_procs_arg_t *arg, pid_t pid,
				 const char *comm, uint64_t pss)
{
	if (arg->count >= arg->capacity) {
		arg->capacity = arg->capacity ? (arg->capacity * 2) : 32;
		arg->infos = od_realloc(
			arg->infos, arg->capacity * sizeof(proc_pss_info_t));
		if (arg->infos == NULL) {
			return NOT_OK_RESPONSE;
		}
	}

	proc_pss_info_t *info = &arg->infos[arg->count++];

	info->pid = pid;
	info->pss = pss;
	strcpy(info->comm, comm);

	return OK_RESPONSE;
}

static inline int od_soft_oom_list_procs_cb(pid_t pid, const char *comm,
					    void *arg)
{
	list_procs_arg_t *larg = arg;

	uint64_t pss = 0;

	if (od_soft_oom_accumulate_process_pss(pid, &pss) != OK_RESPONSE) {
		od_gerror(NULL, NULL, "can't accumulate pss from pid %d: %s",
			  pid, strerror(errno));
		/* return ok in order to not stop on errors of pss accumulate */
		return OK_RESPONSE;
	}

	/* can return not ok - any next add will fail if so */
	return list_procs_add(larg, pid, comm, pss);
}

static inline int
od_soft_oom_get_mem_consumption_from_processes(od_config_soft_oom_t *config,
					       uint64_t *result)
{
	aggregate_pss_cb_arg_t arg = { .npids = 0, .result = result };

	int rc = od_soft_oom_iterate_procs_by_comm(
		config->process, od_soft_oom_aggregate_consumption_cb, &arg);

	od_glog(NULL, NULL,
		"updated memory consumption for '%s' (%d pids): %" PRIu64
		" bytes",
		config->process, arg.npids, *result);

	return rc;
}

static inline int od_soft_oom_get_mem_consumption(od_config_soft_oom_t *config,
						  uint64_t *result)
{
	if (config->process[0]) {
		return od_soft_oom_get_mem_consumption_from_processes(config,
								      result);
	}

	return od_soft_oom_get_system_memory_consumption(result);
}

static inline void od_soft_oom_criteria_to_str(char *buf, size_t size,
					       int criteria)
{
	static const struct {
		int flag;
		const char *name;
	} names[] = {
		{ OD_SOFT_OOM_CRITERION_MEM_LIMIT, "mem-limit" },
		{ OD_SOFT_OOM_CRITERION_PSI, "psi" },
		{ OD_SOFT_OOM_CRITERION_IO, "io" },
		{ OD_SOFT_OOM_CRITERION_RECLAIM, "reclaim" },
		{ OD_SOFT_OOM_CRITERION_KSWAPD, "kswapd" },
	};

	size_t off = 0;
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
		if (!(criteria & names[i].flag)) {
			continue;
		}

		int rc = snprintf(buf + off, size - off, "%s%s", off ? "|" : "",
				  names[i].name);
		if (rc < 0 || (size_t)rc >= size - off) {
			break;
		}
		off += (size_t)rc;
	}
}

static inline int mem_limit_bit(od_soft_oom_checker_t *checker)
{
	od_config_soft_oom_t *config = checker->config;

	uint64_t used_mem = 0;
	if (od_soft_oom_get_mem_consumption(config, &used_mem) != OK_RESPONSE) {
		od_gerror(NULL, NULL, "can't read memory consumption state");
		return 0;
	}

	if (used_mem < config->limit_bytes) {
		return 0;
	}

	return OD_SOFT_OOM_CRITERION_MEM_LIMIT;
}

static inline int psi_bit(od_soft_oom_checker_t *checker)
{
	od_config_soft_oom_t *config = checker->config;

	double full_avg10 = 0;
	if (od_soft_oom_read_psi(PROC_PRESSURE_MEMORY, &full_avg10) !=
	    OK_RESPONSE) {
		od_gerror(NULL, NULL, "can't read memory pressure state");
		return 0;
	}

	od_gdebug(NULL, NULL, "memory pressure 'full avg10': %.2f%%",
		  full_avg10);

	if (full_avg10 < (double)config->psi.threshold_percent) {
		return 0;
	}

	return OD_SOFT_OOM_CRITERION_PSI;
}

static inline int io_bit(od_soft_oom_checker_t *checker)
{
	od_config_soft_oom_t *config = checker->config;

	double full_avg10 = 0;
	if (od_soft_oom_read_psi(PROC_PRESSURE_IO, &full_avg10) !=
	    OK_RESPONSE) {
		od_gerror(NULL, NULL, "can't read io pressure state");
		return 0;
	}

	od_gdebug(NULL, NULL, "io pressure 'full avg10': %.2f%%", full_avg10);

	if (full_avg10 < (double)config->io.threshold_percent) {
		return 0;
	}

	return OD_SOFT_OOM_CRITERION_IO;
}

static inline int reclaim_bit(od_soft_oom_checker_t *checker)
{
	od_config_soft_oom_t *config = checker->config;

	uint64_t pgscan = 0;
	if (od_soft_oom_get_pgscan(&pgscan) != OK_RESPONSE) {
		od_gerror(NULL, NULL, "can't read pgscan from '%s'",
			  PROC_VMSTAT);
		return 0;
	}

	od_gdebug(NULL, NULL, "pgscan: %" PRIu64, pgscan);

	uint64_t now_ms = machine_time_ms();
	if (pgscan > checker->last_pgscan) {
		checker->last_reclaim_at_ms = now_ms;
	}
	checker->last_pgscan = pgscan;

	if (now_ms - checker->last_reclaim_at_ms >
	    (uint64_t)config->reclaim.window_ms) {
		return 0;
	}

	return OD_SOFT_OOM_CRITERION_RECLAIM;
}

static inline int kswapd_bit(od_soft_oom_checker_t *checker)
{
	od_config_soft_oom_t *config = checker->config;

	uint64_t cpu_time = 0;
	if (od_soft_oom_get_kswapd_cpu_time(&cpu_time) != OK_RESPONSE) {
		od_gerror(NULL, NULL, "can't find kswapd processes");
		return 0;
	}

	double usage = 0;
	if (checker->last_kswapd_check_ms != 0) {
		uint64_t now_ms = machine_time_ms();
		uint64_t elapsed_ms = now_ms - checker->last_kswapd_check_ms;
		if (elapsed_ms > 0) {
			int64_t ticks =
				(int64_t)(cpu_time -
					  checker->last_kswapd_cpu_time);
			if (ticks < 0) {
				/* kswapd respawned or counter wrapped */
				ticks = 0;
			}

			double clk_tck = (double)sysconf(_SC_CLK_TCK);
			double cpu_seconds = (double)ticks / clk_tck;
			double elapsed_seconds = (double)elapsed_ms / 1000.0;

			usage = cpu_seconds / elapsed_seconds * 100.0;
		}
	}

	checker->last_kswapd_cpu_time = cpu_time;
	checker->last_kswapd_check_ms = machine_time_ms();

	od_gdebug(NULL, NULL, "kswapd cpu usage: %.2f%%", usage);

	/*
	 * average over a sliding window, like oomd's KswapdCpuAbove
	 * plugin does
	 */
	int window = (int)((uint64_t)config->kswapd.window_ms /
			   (uint64_t)config->check_interval_ms);
	if (window < 1) {
		window = 1;
	}
	if (window > OD_SOFT_OOM_KSWAPD_MAX_SAMPLES) {
		window = OD_SOFT_OOM_KSWAPD_MAX_SAMPLES;
	}

	if (checker->kswapd_history_count == window) {
		checker->kswapd_history_sum -=
			checker->kswapd_history[checker->kswapd_history_head];
	} else {
		++checker->kswapd_history_count;
	}

	checker->kswapd_history[checker->kswapd_history_head] = usage;
	checker->kswapd_history_sum += usage;
	checker->kswapd_history_head =
		(checker->kswapd_history_head + 1) % window;

	if (checker->kswapd_history_count < window) {
		return 0;
	}

	double avg = checker->kswapd_history_sum / (double)window;
	if (avg <= (double)config->kswapd.threshold_percent) {
		return 0;
	}

	return OD_SOFT_OOM_CRITERION_KSWAPD;
}

static inline int od_soft_oom_update_criteria(od_soft_oom_checker_t *checker)
{
	od_config_soft_oom_t *config = checker->config;

	int prev = (int)atomic_load_explicit(&checker->criteria,
					     memory_order_relaxed);
	int prev_active = (int)atomic_load_explicit(&checker->active,
						    memory_order_relaxed);

	int enabled = 0;

	int criteria = 0;

	if (config->limit_bytes > 0) {
		enabled |= OD_SOFT_OOM_CRITERION_MEM_LIMIT;
		criteria |= mem_limit_bit(checker);
	}

	if (config->psi.enabled) {
		enabled |= OD_SOFT_OOM_CRITERION_PSI;
		criteria |= psi_bit(checker);
	}

	if (config->io.enabled) {
		enabled |= OD_SOFT_OOM_CRITERION_IO;
		criteria |= io_bit(checker);
	}

	if (config->reclaim.enabled) {
		enabled |= OD_SOFT_OOM_CRITERION_RECLAIM;
		criteria |= reclaim_bit(checker);
	}

	if (config->kswapd.enabled) {
		enabled |= OD_SOFT_OOM_CRITERION_KSWAPD;
		criteria |= kswapd_bit(checker);
	}

	int active = config->require_all ?
			     ((criteria & enabled) == enabled && enabled != 0) :
			     (criteria != 0);

	/*
	 * criteria is consumed by the checker thread only, so relaxed
	 * is enough; active is read by worker threads on the connection
	 * path, publish it with release
	 */
	atomic_store_explicit(&checker->criteria, (uint64_t)criteria,
			      memory_order_relaxed);
	atomic_store_explicit(&checker->active, (uint64_t)active,
			      memory_order_release);

	if (active != prev_active) {
		char criteria_str[64];
		od_soft_oom_criteria_to_str(criteria_str, sizeof(criteria_str),
					    criteria);
		if (active) {
			od_glog(NULL, NULL, "soft oom is active: %s",
				criteria_str);
		} else {
			od_glog(NULL, NULL, "soft oom is not active anymore");
		}
	} else if (criteria != prev) {
		char criteria_str[64];
		od_soft_oom_criteria_to_str(criteria_str, sizeof(criteria_str),
					    criteria);
		od_gdebug(NULL, NULL, "soft oom criteria updated: %s",
			  criteria_str);
	}

	return active;
}

static inline void od_soft_oom_signal_postgres(od_soft_oom_checker_t *checker)
{
	od_config_soft_oom_drop_t *drop = &checker->config->drop;

	if (!drop->process_enabled) {
		return;
	}

	if (!od_soft_oom_is_in_soft_oom(checker)) {
		return;
	}

	char criteria_str[64];
	od_soft_oom_criteria_to_str(
		criteria_str, sizeof(criteria_str),
		(int)atomic_load_explicit(&checker->criteria,
					  memory_order_relaxed));

	od_glog(NULL, NULL,
		"soft oom active [%s], need to signal %d to top %d pss consumers",
		criteria_str, drop->process_signal, drop->process_max_rate);

	list_procs_arg_t arg;
	list_procs_arg_init(&arg);

	int rc = od_soft_oom_iterate_procs_by_comm(
		POSTGRES_COMM, od_soft_oom_list_procs_cb, &arg);
	if (rc != OK_RESPONSE) {
		od_gerror(NULL, NULL, "fail to build pss list");
		list_procs_arg_destroy(&arg);
		return;
	}

	qsort(arg.infos, arg.count, sizeof(proc_pss_info_t),
	      proc_pss_info_desc_cmp);

	for (size_t i = 0; i < arg.count && i < (size_t)drop->process_max_rate;
	     ++i) {
		proc_pss_info_t *info = &arg.infos[i];

		od_glog(NULL, NULL, "sending %d signal to %d (%s)...",
			drop->process_signal, info->pid, info->comm);
		if (kill(info->pid, drop->process_signal) == -1) {
			od_gerror(NULL, NULL, "can't send signal to %d: %s",
				  info->pid, strerror(errno));
		}
	}

	list_procs_arg_destroy(&arg);
}

static inline int od_soft_oom_probabilistic_kill_client_cb(od_client_t *client,
							   void **argv)
{
	if (atomic_load(&client->killed) != 0) {
		return 0;
	}

	od_config_soft_oom_drop_t *drop = argv[0];
	int *killed_count = argv[1];

	if (*killed_count >= drop->client_max_count) {
		return 0;
	}

	int rand_value = (int)(machine_lrand48() % 100) + 1;
	if (rand_value > drop->client_percent) {
		return 0;
	}

	/* temp message */
	od_gdebug(client, NULL,
		  "mark client for disconnection due to soft OOM");

	od_client_kill(client);

	if (client->kill_event != NULL) {
		while (mm_eventfd_write(client->kill_event, 0) == -1) {
			int err = machine_errno();

			if (err == EINTR) {
				continue;
			}

			if (err != EAGAIN) {
				od_gerror(
					client, NULL,
					"failed to signal client kill event: %s",
					strerror(err));
			}

			break;
		}
	}

	(*killed_count)++;

	return 0;
}

static inline int od_soft_oom_client_drop_cb(od_route_t *route, void **argv)
{
	if (route->rule->storage->storage_type == OD_RULE_STORAGE_LOCAL) {
		return 0;
	}

	od_route_lock(route);

	od_client_pool_foreach(&route->client_pool, OD_CLIENT_ACTIVE,
			       od_soft_oom_probabilistic_kill_client_cb, argv);
	od_client_pool_foreach(&route->client_pool, OD_CLIENT_PENDING,
			       od_soft_oom_probabilistic_kill_client_cb, argv);
	od_client_pool_foreach(&route->client_pool, OD_CLIENT_QUEUE,
			       od_soft_oom_probabilistic_kill_client_cb, argv);

	od_route_unlock(route);

	return 0;
}

static inline void od_soft_oom_client_drop(od_soft_oom_checker_t *checker)
{
	od_config_soft_oom_drop_t *drop = &checker->config->drop;

	if (drop->client_percent == 0 || drop->client_max_count == 0) {
		return;
	}

	if (!od_soft_oom_is_in_soft_oom(checker)) {
		return;
	}

	char criteria_str[64];
	od_soft_oom_criteria_to_str(
		criteria_str, sizeof(criteria_str),
		(int)atomic_load_explicit(&checker->criteria,
					  memory_order_relaxed));

	od_glog(NULL, NULL,
		"soft oom active [%s], need to drop %d%% clients (but no more %d clients)",
		criteria_str, drop->client_percent, drop->client_max_count);

	od_router_t *router = od_global_get()->router;

	int killed_count = 0;
	void *argv[] = { drop, &killed_count };
	od_router_foreach(router, od_soft_oom_client_drop_cb, argv);
}

static inline void od_soft_oom_checker(void *arg)
{
	od_soft_oom_checker_t *checker = arg;

	while (1) {
		int rc = machine_wait_flag_wait(
			checker->stop_flag, checker->config->check_interval_ms);
		if (rc == 0) {
			od_glog(NULL, NULL,
				"stop flag is set, exiting soft oom checker");
			break;
		}

		int errno_ = mm_errno_get();
		if (rc == -1 && errno_ != ETIMEDOUT) {
			od_gerror(NULL, NULL, "stop flag wait failed: %s (%d)",
				  strerror(errno_), errno_);
			machine_sleep(checker->config->check_interval_ms);
			continue;
		}

		od_soft_oom_update_criteria(checker);

		od_soft_oom_signal_postgres(checker);
		od_soft_oom_client_drop(checker);
	}
}

int od_soft_oom_start_checker(od_config_soft_oom_t *config,
			      od_soft_oom_checker_t *checker)
{
	machine_wait_flag_t *stop_flag = machine_wait_flag_create();
	if (stop_flag == NULL) {
		return NOT_OK_RESPONSE;
	}

	atomic_store_explicit(&checker->criteria, 0, memory_order_relaxed);
	atomic_store_explicit(&checker->active, 0, memory_order_relaxed);
	checker->last_pgscan = 0;
	checker->last_reclaim_at_ms = 0;
	checker->last_kswapd_cpu_time = 0;
	checker->last_kswapd_check_ms = 0;
	checker->kswapd_history_sum = 0;
	checker->kswapd_history_count = 0;
	checker->kswapd_history_head = 0;
	checker->stop_flag = stop_flag;
	checker->config = config;

	/*
	 * yes, we pass not fully-initialized checker into thread
	 * but that is ok because we dont use machine_id inside new thread
	 */
	checker->machine_id =
		machine_create("soft-oom-worker", od_soft_oom_checker, checker);
	if (checker->machine_id == -1) {
		od_gerror(NULL, NULL,
			  "can't create machine for soft oom checks");
		machine_wait_flag_destroy(checker->stop_flag);
		return NOT_OK_RESPONSE;
	}

	return OK_RESPONSE;
}

void od_soft_oom_stop_checker(od_soft_oom_checker_t *checker)
{
	if (checker->machine_id == 0) {
		return;
	}

	machine_wait_flag_set(checker->stop_flag);

	machine_wait(checker->machine_id);

	machine_wait_flag_destroy(checker->stop_flag);

	atomic_store_explicit(&checker->criteria, 0, memory_order_relaxed);
	atomic_store_explicit(&checker->active, 0, memory_order_relaxed);
	checker->last_pgscan = 0;
	checker->last_reclaim_at_ms = 0;
	checker->last_kswapd_cpu_time = 0;
	checker->last_kswapd_check_ms = 0;
	checker->kswapd_history_sum = 0;
	checker->kswapd_history_count = 0;
	checker->kswapd_history_head = 0;
	checker->machine_id = 0;
	checker->stop_flag = NULL;
}

int od_soft_oom_is_in_soft_oom(od_soft_oom_checker_t *checker)
{
	/* paired with the release store in od_soft_oom_update_criteria */
	int active = (int)atomic_load_explicit(&checker->active,
					       memory_order_relaxed);

	if (!active && od_injection_is_active("soft_oom_force")) {
		active = 1;
	}

	return active;
}
