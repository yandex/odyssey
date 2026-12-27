#pragma once

/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <machinarium/machinarium.h>

#include <types.h>

typedef enum {
	OD_SOFT_OOM_CRITERION_MEM_LIMIT = 1 << 0,
	OD_SOFT_OOM_CRITERION_PSI = 1 << 1,
	OD_SOFT_OOM_CRITERION_RECLAIM = 1 << 2,
	OD_SOFT_OOM_CRITERION_IO = 1 << 3,
	OD_SOFT_OOM_CRITERION_KSWAPD = 1 << 4,
} od_soft_oom_criterion_t;

/* max kswapd cpu averaging window, in checker ticks */
#define OD_SOFT_OOM_KSWAPD_MAX_SAMPLES 600

struct od_soft_oom_checker {
	od_config_soft_oom_t *config;
	int64_t machine_id;
	machine_wait_flag_t *stop_flag;

	atomic_uint_fast64_t criteria;
	/* final AND/OR decision over enabled criteria */
	atomic_uint_fast64_t active;

	/* pgscan (kernel reclaim) state, used by checker thread only */
	uint64_t last_pgscan;
	uint64_t last_reclaim_at_ms;

	/* kswapd cpu usage state, used by checker thread only */
	uint64_t last_kswapd_cpu_time;
	uint64_t last_kswapd_check_ms;
	double kswapd_history[OD_SOFT_OOM_KSWAPD_MAX_SAMPLES];
	double kswapd_history_sum;
	int kswapd_history_count;
	int kswapd_history_head;
};

/* starts at separated thread because it uses file i/o */
int od_soft_oom_start_checker(od_config_soft_oom_t *config,
			      od_soft_oom_checker_t *checker);

void od_soft_oom_stop_checker(od_soft_oom_checker_t *checker);

int od_soft_oom_is_in_soft_oom(od_soft_oom_checker_t *checker);

/* function edits meminfo, returns in bytes */
void od_soft_oom_get_system_memory_consumption_from_meminfo(
	char *meminfo, int64_t *mem_available, int64_t *mem_total);

/* function edits psi buffer, returns 'full avg10' in percent */
void od_soft_oom_get_psi_memory_pressure_from_buffer(char *buf,
						     double *full_avg10);

/* function edits psi buffer, returns 'full avg10' in percent */
void od_soft_oom_get_io_pressure_from_buffer(char *buf, double *full_avg10);

/* function edits vmstat buffer, returns sum of pgscan* counters */
void od_soft_oom_get_pgscan_from_buffer(char *buf, uint64_t *result);

/* function edits /proc/<pid>/stat buffer, returns utime + stime in ticks */
void od_soft_oom_get_cpu_time_from_stat_buffer(char *buf, uint64_t *result);
