/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <odyssey.h>

#include <dirent.h>
#include <sys/stat.h>

#include <machinarium/file.h>
#include <machinarium/machinarium.h>
#include <machinarium/memory.h>

#include <status.h>
#include <types.h>
#include <od_memory.h>
#include <util.h>
#include <autoconf.h>

#include <cfg/scan.h>
#include <cfg/model.h>
#include <cfg/ctx.h>
#include <cfg/reader.h>

#include <unistd.h>

static int read_file(const char *path, char **out, size_t *out_size,
		     od_cfg_diag_list_t *diags)
{
	char *buf;
	size_t size;
	if (mm_file_read_all(path, &buf, &size) != 0) {
		od_cfg_diag_error(diags, od_cfg_location_empty(path),
				  "failed to read config file '%s': %s", path,
				  strerror(errno));
		return NOT_OK_RESPONSE;
	}

	*out = buf;
	*out_size = size;
	return OK_RESPONSE;
}

#define OD_CFG_MAX_INCLUDE_DEPTH 16

#define MERGE_PLAIN_FLD(d, s, f)                              \
	do {                                                  \
		if ((s)->f.seen.is_set) {                     \
			od_cfg_seen_free(&(d)->f.seen);       \
			(d)->f.value = (s)->f.value;          \
			(d)->f.seen = (s)->f.seen;            \
			(s)->f.seen.is_set = 0;               \
			(s)->f.seen.location.filename = NULL; \
		}                                             \
	} while (0)

#define MERGE_BOOL(d, s, f) MERGE_PLAIN_FLD(d, s, f)
#define MERGE_INT(d, s, f) MERGE_PLAIN_FLD(d, s, f)
#define MERGE_U64(d, s, f) MERGE_PLAIN_FLD(d, s, f)
#define MERGE_I64(d, s, f) MERGE_PLAIN_FLD(d, s, f)

#define MERGE_STR(d, s, f)                                    \
	do {                                                  \
		if ((s)->f.seen.is_set) {                     \
			od_cfg_seen_free(&(d)->f.seen);       \
			od_free((d)->f.value);                \
			(d)->f.value = (s)->f.value;          \
			(d)->f.seen = (s)->f.seen;            \
			(s)->f.seen.is_set = 0;               \
			(s)->f.seen.location.filename = NULL; \
			(s)->f.value = NULL;                  \
		}                                             \
	} while (0)

static void od_cfg_global_merge(od_cfg_global_t *dst, od_cfg_global_t *src)
{
	MERGE_BOOL(dst, src, daemonize);
	MERGE_BOOL(dst, src, sequential_routing);
	MERGE_BOOL(dst, src, enable_online_restart);
	MERGE_BOOL(dst, src, virtual_processing);
	MERGE_BOOL(dst, src, virtual_transaction);
	MERGE_BOOL(dst, src, bindwith_reuseport);
	MERGE_BOOL(dst, src, enable_host_watcher);
	MERGE_BOOL(dst, src, log_debug);
	MERGE_INT(dst, src, log_debug_sampling);
	MERGE_BOOL(dst, src, maintain_params);
	MERGE_BOOL(dst, src, log_to_stdout);
	MERGE_BOOL(dst, src, log_config);
	MERGE_BOOL(dst, src, log_session);
	MERGE_BOOL(dst, src, log_query);
	MERGE_INT(dst, src, log_query_sampling);
	MERGE_BOOL(dst, src, log_stats);
	MERGE_BOOL(dst, src, log_async);
	MERGE_BOOL(dst, src, log_syslog);
	MERGE_BOOL(dst, src, smart_search_path_enquoting);
	MERGE_BOOL(dst, src, nodelay);
	MERGE_BOOL(dst, src, disable_nolinger);
	MERGE_BOOL(dst, src, log_general_stats_prom);
	MERGE_BOOL(dst, src, log_route_stats_prom);
	MERGE_BOOL(dst, src, replication_proxy);
	MERGE_BOOL(dst, src, replication_proxy_phys);
	MERGE_BOOL(dst, src, replication_proxy_logic);
	MERGE_BOOL(dst, src, ignore_cancel);

	MERGE_STR(dst, src, pid_file);
	MERGE_STR(dst, src, unix_socket_dir);
	MERGE_STR(dst, src, unix_socket_mode);
	MERGE_STR(dst, src, locks_dir);
	MERGE_STR(dst, src, external_auth_socket_path);
	MERGE_STR(dst, src, io_method);
	MERGE_STR(dst, src, availability_zone);
	MERGE_STR(dst, src, log_file);
	MERGE_STR(dst, src, log_format);
	MERGE_STR(dst, src, log_syslog_ident);
	MERGE_STR(dst, src, log_syslog_facility);
	MERGE_STR(dst, src, cpu_affinity);
	MERGE_STR(dst, src, hba_file);
	MERGE_STR(dst, src, default_pool);

	MERGE_INT(dst, src, priority);
	MERGE_U64(dst, src, graceful_shutdown_timeout_ms);
	MERGE_INT(dst, src, log_queue_depth);
	MERGE_U64(dst, src, stats_interval_ms);
	MERGE_INT(dst, src, client_max);
	MERGE_INT(dst, src, client_max_routing);
	MERGE_INT(dst, src, accept_rate_limit);
	MERGE_U64(dst, src, server_login_retry_ms);
	MERGE_INT(dst, src, readahead);
	MERGE_INT(dst, src, writebuf);
	MERGE_U64(dst, src, keepalive_ms);
	MERGE_U64(dst, src, keepalive_keep_interval_ms);
	MERGE_INT(dst, src, keepalive_probes);
	MERGE_I64(dst, src, keepalive_usr_timeout_ms);
	MERGE_INT(dst, src, max_sigterms_to_die);
	MERGE_U64(dst, src, backend_connect_timeout_ms);
	MERGE_U64(dst, src, cancel_timeout_ms);
	MERGE_I64(dst, src, cancel_queue_timeout_ms);
	MERGE_INT(dst, src, cancel_max_inflight);
	MERGE_INT(dst, src, resolvers);
	MERGE_U64(dst, src, dns_cache_ttl_ms);
	MERGE_INT(dst, src, cache_msg_gc_size);
	MERGE_INT(dst, src, cache_msg_gc_count);
	MERGE_INT(dst, src, cache_coroutine);
	MERGE_INT(dst, src, coroutine_stack_size);
	MERGE_INT(dst, src, system_coroutine_stack_size);
	MERGE_INT(dst, src, promhttp_server_port);
	MERGE_U64(dst, src, group_checker_interval_ms);
	MERGE_INT(dst, src, workers);

	MERGE_U64(dst, src, auth_query_cache_ttl_ms);
	MERGE_U64(dst, src, auth_query_cache_ttl_jitter_ms);
	MERGE_U64(dst, src, auth_query_cache_error_retry_ms);
	MERGE_BOOL(dst, src, auth_query_cache_stale_on_error);
	MERGE_U64(dst, src, auth_query_timeout_ms);

#undef MERGE_PLAIN_FLD
#undef MERGE_BOOL
#undef MERGE_INT
#undef MERGE_U64
#undef MERGE_I64
#undef MERGE_STR
}

static int od_cfg_try_autoconf(const char *autoconf_path, od_cfg_model_t *model,
			       od_cfg_diag_list_t *diags)
{
	if (access(autoconf_path, F_OK) != 0) {
		return 0;
	}

	/* swap in a fresh global so autoconf can set fields without duplicate errors */
	od_cfg_global_t saved_global = model->global;
	memset(&model->global, 0, sizeof(model->global));

	int rc = od_cfg_parse_autoconf(autoconf_path, model, diags);

	if (rc != 0) {
		/* autoconf failed */
		od_cfg_global_free(&model->global);
		model->global = saved_global;
		return -1;
	}

	/* autoconf values override base values */
	od_cfg_global_merge(&saved_global, &model->global);

	/* free the scratch global (string values already moved) */
	od_cfg_global_free(&model->global);

	model->global = saved_global;
	return 0;
}

int od_cfg_parse_file_depth(const char *path, od_cfg_model_t *model,
			    od_cfg_diag_list_t *diags, int depth,
			    int allow_include)
{
	if (depth > OD_CFG_MAX_INCLUDE_DEPTH) {
		od_cfg_diag_error(diags, od_cfg_location_empty(path),
				  "include depth limit (%d) exceeded — "
				  "possible circular include",
				  OD_CFG_MAX_INCLUDE_DEPTH);
		return -1;
	}

	char *buf = NULL;
	size_t size = 0;

	int rc = read_file(path, &buf, &size, diags);
	if (rc != 0) {
		return -1;
	}

	od_cfg_parse_ctx_t ctx;
	od_cfg_parse_ctx_init(&ctx, path, buf, size, model, diags);
	ctx.include_depth = depth;
	ctx.allow_include = allow_include;

	yyscan_t scanner;
	if (yylex_init_extra(&ctx, &scanner) != 0) {
		od_cfg_diag_error(diags, od_cfg_location_empty(path),
				  "failed to initialize config scanner");
		od_cfg_parse_ctx_free(&ctx);
		mm_free(buf);
		return -1;
	}

	YY_BUFFER_STATE buffer = yy_scan_bytes(buf, (int)size, scanner);
	if (buffer == NULL) {
		od_cfg_diag_error(diags, od_cfg_location_empty(path),
				  "failed to create config scanner buffer");
		yylex_destroy(scanner);
		od_cfg_parse_ctx_free(&ctx);
		mm_free(buf);
		return -1;
	}

	int parse_rc = yyparse(scanner, &ctx);

	yy_delete_buffer(buffer, scanner);
	yylex_destroy(scanner);

	od_cfg_parse_ctx_free(&ctx);
	mm_free(buf);

	if (parse_rc != 0 || od_cfg_diag_has_errors(diags)) {
		return -1;
	}

	return 0;
}

static int parse_dir(const char *dir, od_cfg_model_t *model,
		     od_cfg_diag_list_t *diags, int depth,
		     od_cfg_location_t location);

int od_cfg_parse_with_autoconf(const char *path, bool is_dir,
			       const char *autoconf_path, od_cfg_model_t *model,
			       od_cfg_diag_list_t *diags)
{
	int rc;
	if (is_dir) {
		od_cfg_location_t loc = od_cfg_location_empty(path);
		model->location = od_cfg_location_copy(loc);
		rc = parse_dir(path, model, diags, 1, loc);
	} else {
		rc = od_cfg_parse_file_depth(path, model, diags, 0, 1);
	}
	if (rc != 0) {
		return -1;
	}

	char *default_path = NULL;
	if (autoconf_path == NULL) {
		default_path = od_autoconf_path(path, is_dir);
		if (default_path == NULL) {
			od_cfg_diag_error(
				diags, od_cfg_location_empty(path),
				"out of memory while building autoconf path");
			return -1;
		}
		autoconf_path = default_path;
	}

	/* include autoconf, override all previous options */
	rc = od_cfg_try_autoconf(autoconf_path, model, diags);
	od_free(default_path);
	if (rc != 0) {
		return -1;
	}

	/* validate only at top level, not for each included file */
	return od_cfg_validate_model(model, diags);
}

int od_cfg_parse_file_with_autoconf(const char *path, const char *autoconf_path,
				    od_cfg_model_t *model,
				    od_cfg_diag_list_t *diags)
{
	return od_cfg_parse_with_autoconf(path, false, autoconf_path, model,
					  diags);
}

int od_cfg_parse_autoconf(const char *path, od_cfg_model_t *model,
			  od_cfg_diag_list_t *diags)
{
	/* nested level, includes are forbidden */
	return od_cfg_parse_file_depth(path, model, diags, 1, 0);
}

static int include_dir_filter(const struct dirent *entry)
{
	const char *ext = strrchr(entry->d_name, '.');
	if (entry->d_name[0] == '.' || ext == NULL) {
		return 0;
	}
#ifdef OD_CONFIG_YAML
	if (strcmp(ext, ".json") == 0 || strcmp(ext, ".yaml") == 0 ||
	    strcmp(ext, ".yml") == 0) {
		return 1;
	}
#endif
	return strcmp(ext, ".conf") == 0;
}

static int include_dir_compare(const struct dirent **a, const struct dirent **b)
{
	return strcmp((*a)->d_name, (*b)->d_name);
}

int od_cfg_include_dir(od_cfg_parse_ctx_t *ctx, const char *path,
		       od_cfg_location_t location)
{
	if (!ctx->allow_include) {
		od_cfg_diag_error(ctx->diags, location,
				  "includes are forbidden in this context");
		return -1;
	}
	if (!*path) {
		od_cfg_diag_error(ctx->diags, location,
				  "empty include_dir path");
		return -1;
	}

	/* Keep the including file's directory prefix for a relative path. */
	const char *slash = path[0] == '/' ? NULL : strrchr(ctx->filename, '/');
	int prefix = slash ? (int)(slash - ctx->filename + 1) : 0;
	char *dir;
	if (od_asprintf(&dir, "%.*s%s", prefix, ctx->filename, path) !=
	    OK_RESPONSE) {
		od_cfg_diag_error(ctx->diags, location,
				  "out of memory resolving include_dir");
		return -1;
	}

	int rc = parse_dir(dir, ctx->model, ctx->diags, ctx->include_depth + 1,
			   location);
	od_free(dir);
	return rc;
}

static int parse_dir(const char *dir, od_cfg_model_t *model,
		     od_cfg_diag_list_t *diags, int depth,
		     od_cfg_location_t location)
{
	struct dirent **entries;
	int count =
		scandir(dir, &entries, include_dir_filter, include_dir_compare);
	if (count == -1) {
		od_cfg_diag_error(
			diags, location,
			"cannot read configuration directory '%s': %s", dir,
			strerror(errno));
		return -1;
	}

	int rc = 0;
	for (int i = 0; i < count; i++) {
		char *file;
		if (od_asprintf(&file, "%s/%s", dir, entries[i]->d_name) !=
		    OK_RESPONSE) {
			od_cfg_diag_error(
				diags, location,
				"out of memory resolving configuration directory entry");
			rc = -1;
			break;
		}
		struct stat st;
		if (stat(file, &st) == -1) {
			od_cfg_diag_error(diags, location,
					  "cannot stat '%s': %s", file,
					  strerror(errno));
			rc = -1;
		} else if (S_ISREG(st.st_mode)) {
			rc = od_cfg_parse_file_depth(file, model, diags, depth,
						     1);
		}
		od_free(file);
		if (rc != 0) {
			break;
		}
	}

	for (int i = 0; i < count; i++) {
		free(entries[i]);
	}
	free(entries);
	return rc;
}
