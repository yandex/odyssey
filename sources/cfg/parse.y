%start config

%define api.pure full
%define parse.error verbose
%locations

%parse-param { yyscan_t scanner }
%parse-param { od_cfg_parse_ctx_t *ctx }

%lex-param   { yyscan_t scanner }

/*
 * machinarium stacks are small, so need to use heap and
 * limit initial size
 */
%code top {
#define YYINITDEPTH 32
#define YYMAXDEPTH 200
#define YYSTACK_USE_ALLOCA 0

/*
 * default YYLLOC_DEFAULT only copies first/last line and column,
 * leaving our custom `filename` and `first_offset`/`last_offset` fields
 * uninitialized.  This propagates filename and offsets from the first
 * RHS symbol so that `od_cfg_location_copy(@N)` never dereferences
 * garbage (notably for empty mid-rule actions and non-terminals)
 */
#define YYLLOC_DEFAULT(Current, Rhs, N)                                  \
	do {                                                             \
		if (N) {                                                 \
			(Current).first_line   = (Rhs)[1].first_line;   \
			(Current).first_column = (Rhs)[1].first_column; \
			(Current).last_line    = (Rhs)[N].last_line;     \
			(Current).last_column  = (Rhs)[N].last_column;   \
			(Current).first_offset = (Rhs)[1].first_offset; \
			(Current).last_offset  = (Rhs)[N].last_offset;   \
			(Current).filename     = (Rhs)[1].filename;     \
		} else {                                                 \
			(Current).first_line   = (Current).last_line =   \
				(Rhs)[0].last_line;                      \
			(Current).first_column = (Current).last_column = \
				(Rhs)[0].last_column;                    \
			(Current).first_offset = (Current).last_offset = \
				(Rhs)[0].last_offset;                    \
			(Current).filename     = (Rhs)[0].filename;     \
		}                                                        \
	} while (0)
}

%code requires {
	#include <odyssey.h>
	#include <od_memory.h>
	#include <cfg/loc.h>
	#include <cfg/model.h>

#ifndef YY_TYPEDEF_YY_SCANNER_T
#define YY_TYPEDEF_YY_SCANNER_T
	typedef void *yyscan_t;
#endif

	typedef struct od_cfg_parse_ctx od_cfg_parse_ctx_t;

#ifndef YYLTYPE_IS_DECLARED
#define YYLTYPE_IS_DECLARED 1
	typedef od_cfg_location_t YYLTYPE;
#endif
}

%code {
	/* bison 3.x generates yynerrs in pure parsers but doesn't use it */
	#pragma GCC diagnostic ignored "-Wunused-but-set-variable"

	#include <cfg/ctx.h>
	#include <cfg/model.h>
	#include <cfg/reader.h>
	#include <cfg/keywords.h>
	#include <machinarium/uring.h>
	#include <misc.h>
	#include <duration.h>
	#include <sysv.h>

	int yylex(YYSTYPE *yylval, YYLTYPE *yylloc, yyscan_t scanner);

	static int od_cfg_bool_from_str(od_cfg_diag_list_t *diags,
					od_cfg_location_t loc,
					const char *value)
	{
		bool v = false;

		if (!parse_bool(value, &v)) {
			od_cfg_diag_error(diags, loc,
					  "invalid boolean value '%s'",
					  value);
			return -1;
		}

		return v ? 1 : 0;
	}

	static void yyerror(YYLTYPE *loc,
						yyscan_t scanner,
						od_cfg_parse_ctx_t *ctx,
						const char *msg)
	{
		(void)scanner;

		const char *hint = NULL;
		char hint_buf[256];

		if (ctx->last_unknown_ident != NULL &&
		    strstr(msg, "IDENT") != NULL) {
			size_t ilen = strlen(ctx->last_unknown_ident);
			const char *sugg = od_cfg_keyword_suggest(
				ctx->last_unknown_ident, ilen, 2);
			if (sugg != NULL) {
				snprintf(hint_buf, sizeof(hint_buf),
					 "unknown directive '%s'; did you mean '%s'?",
					 ctx->last_unknown_ident, sugg);
				hint = hint_buf;
			} else {
				snprintf(hint_buf, sizeof(hint_buf),
					 "unknown directive '%s'",
					 ctx->last_unknown_ident);
				hint = hint_buf;
			}
		}

		if (hint != NULL) {
			od_cfg_diag_error_with_hint(ctx->diags, *loc, hint,
						    "%s", msg);
		}
		else {
			od_cfg_diag_error(ctx->diags, *loc, "%s", msg);
		}
	}
}

%union {
	char *str;
	int64_t num;
	double real;
	int boolean;
	struct {
		char *address;
		int   conn_type;
	} selector;
	od_cfg_time_value_t time;
}

%token ERROR_TOKEN

/* PostgreSQL GUC-style time value with a unit, e.g. 500ms or 1h */
%token <num> DURATION
/* float value, e.g. 1.5 */
%token <real> REAL

%token <str> IDENT
%token <str> STRING
%token <num> NUMBER
%token <num> SIZE_NUMBER

%destructor { od_free($$); } <str>
%destructor { od_free($$.address); } <selector>

%token YES "yes"
%token NO "no"
%token DAEMONIZE "daemonize"
%token SEQUENTIAL_ROUTING "sequential_routing"
%token ENABLE_ONLINE_RESTART "enable_online_restart"
%token VIRTUAL_PROCESSING "virtual_processing"
%token GRACEFUL_DIE_ON_ERRORS "graceful_die_on_errors"
%token BINDWITH_REUSEPORT "bindwith_reuseport"
%token ENABLE_HOST_WATCHER "enable_host_watcher"
%token LOG_DEBUG "log_debug"
%token LOG_DEBUG_SAMPLING "log_debug_sampling"
%token LOG_TO_STDOUT "log_to_stdout"
%token LOG_CONFIG "log_config"
%token LOG_SESSION "log_session"
%token LOG_QUERY "log_query"
%token LOG_QUERY_SAMPLING "log_query_sampling"
%token LOG_STATS "log_stats"
%token LOG_ASYNC "log_async"
%token LOG_SYSLOG "log_syslog"
%token SMART_SEARCH_PATH_ENQUOTING "smart_search_path_enquoting"
%token NODELAY "nodelay"
%token DISABLE_NOLINGER "disable_nolinger"
%token LOG_GENERAL_STATS_PROM "log_general_stats_prom"
%token LOG_ROUTE_STATS_PROM "log_route_stats_prom"
%token REPLICATION_PROXY "replication_proxy"
%token REPLICATION_PROXY_PHYS "replication_proxy_phys"
%token REPLICATION_PROXY_LOGIC "replication_proxy_logic"
%token PID_FILE "pid_file"
%token UNIX_SOCKET_DIR "unix_socket_dir"
%token UNIX_SOCKET_MODE "unix_socket_mode"
%token LOCKS_DIR "locks_dir"
%token EXTERNAL_AUTH_SOCKET_PATH "external_auth_socket_path"
%token AVAILABILITY_ZONE "availability_zone"
%token LOG_FILE "log_file"
%token LOG_FORMAT "log_format"
%token LOG_SYSLOG_IDENT "log_syslog_ident"
%token LOG_SYSLOG_FACILITY "log_syslog_facility"
%token CPU_AFFINITY "cpu_affinity"
%token HBA_FILE "hba_file"
%token PRIORITY "priority"
%token GRACEFUL_SHUTDOWN_TIMEOUT_MS "graceful_shutdown_timeout_ms"
%token LOG_QUEUE_DEPTH "log_queue_depth"
%token STATS_INTERVAL "stats_interval"
%token CLIENT_MAX "client_max"
%token CLIENT_MAX_ROUTING "client_max_routing"
%token ACCEPT_RATE_LIMIT "accept_rate_limit"
%token SERVER_LOGIN_RETRY "server_login_retry"
%token IO_METHOD "io_method"
%token IO_URING_QUEUE_DEPTH "io_uring_queue_depth"
%token READAHEAD "readahead"
%token WRITEBUF "writebuf"
%token KEEPALIVE "keepalive"
%token KEEPALIVE_KEEP_INTERVAL "keepalive_keep_interval"
%token KEEPALIVE_PROBES "keepalive_probes"
%token KEEPALIVE_USR_TIMEOUT "keepalive_usr_timeout"
%token MAX_SIGTERMS_TO_DIE "max_sigterms_to_die"
%token BACKEND_CONNECT_TIMEOUT_MS "backend_connect_timeout_ms"
%token CANCEL_TIMEOUT_MS "cancel_timeout_ms"
%token CANCEL_QUEUE_TIMEOUT_MS "cancel_queue_timeout_ms"
%token CANCEL_MAX_INFLIGHT "cancel_max_inflight"
%token CANCEL_RATE_LIMIT "cancel_rate_limit"
%token IGNORE_CANCEL "ignore_cancel"
%token RESOLVERS "resolvers"
%token DNS_CACHE_TTL "dns_cache_ttl"
%token CACHE_MSG_GC_SIZE "cache_msg_gc_size"
%token CACHE_MSG_GC_COUNT "cache_msg_gc_count"
%token CACHE_COROUTINE "cache_coroutine"
%token COROUTINE_STACK_SIZE "coroutine_stack_size"
%token SYSTEM_COROUTINE_STACK_SIZE "system_coroutine_stack_size"
%token PROMHTTP_SERVER_PORT "promhttp_server_port"
%token GROUP_CHECKER_INTERVAL "group_checker_interval"
%token AUTH_QUERY_CACHE_TTL "auth_query_cache_ttl"
%token AUTH_QUERY_CACHE_TTL_JITTER "auth_query_cache_ttl_jitter"
%token AUTH_QUERY_CACHE_ERROR_RETRY "auth_query_cache_error_retry"
%token AUTH_QUERY_CACHE_STALE_ON_ERROR "auth_query_cache_stale_on_error"
%token AUTH_QUERY_TIMEOUT "auth_query_timeout"
%token SHARED_POOL "shared_pool"
%token POOL_SIZE "pool_size"
%token CONN_DROP_OPTIONS "conn_drop_options"
%token ONLINE_RESTART_DROP_OPTIONS "online_restart_drop_options"
%token DROP_ENABLED "drop_enabled"
%token RATE "rate"
%token INTERVAL_MS "interval_ms"
%token LISTEN "listen"
%token HOST "host"
%token PORT "port"
%token TARGET_SESSION_ATTRS "target_session_attrs"
%token AUTO_ROUTE_RO_ON_STANDBY "auto_route_ro_on_standby"
%token ENABLE_RWR_CONSISTENT "enable_rwr_consistent"
%token CLIENT_LOGIN_TIMEOUT "client_login_timeout"
%token BACKLOG "backlog"
%token TLS "tls"
%token TLS_CA_FILE "tls_ca_file"
%token TLS_KEY_FILE "tls_key_file"
%token TLS_CERT_FILE "tls_cert_file"
%token TLS_PROTOCOLS "tls_protocols"
%token CATCHUP_TIMEOUT "catchup_timeout"
%token CATCHUP_CHECKS "catchup_checks"
%token STORAGE "storage"
%token TYPE "type"
%token SERVER_MAX_ROUTING "server_max_routing"
%token ENDPOINTS_STATUS_POLL_INTERVAL "endpoints_status_poll_interval"
%token RWR_WAIT_TIMEOUT "rwr_wait_timeout"
%token BALANCING "balancing"
%token METHOD "method"
%token SHOW_NOTICE_MESSAGES "show_notice_messages"
%token COMPRESSION "compression"
%token WORKERS "workers"
%token PIPELINE "pipeline"
%token CACHE "cache"
%token CACHE_CHUNK "cache_chunk"
%token PACKET_READ_SIZE "packet_read_size"
%token PACKET_WRITE_QUEUE "packet_write_queue"
%token SOFT_OOM_LIMIT "soft_oom_limit"
%token SOFT_OOM_PROCESS "soft_oom_process"
%token SOFT_OOM_CHECK_INTERVAL_MS "soft_oom_check_interval_ms"
%token SOFT_OOM_PROCESS_DROP_SIGNAL "soft_oom_process_drop_signal"
%token SOFT_OOM_PROCESS_DROP_MAX_RATE "soft_oom_process_drop_max_rate"
%token SOFT_OOM_CLIENT_DROP_PERCENT "soft_oom_client_drop_percent"
%token SOFT_OOM_CLIENT_DROP_MAX_COUNT "soft_oom_client_drop_max_count"
%token SOFT_OOM_PSI_THRESHOLD "soft_oom_psi_threshold"
%token SOFT_OOM_IO_THRESHOLD "soft_oom_io_threshold"
%token SOFT_OOM_RECLAIM_WINDOW_MS "soft_oom_reclaim_window_ms"
%token SOFT_OOM_KSWAPD_THRESHOLD "soft_oom_kswapd_threshold"
%token SOFT_OOM_KSWAPD_WINDOW_MS "soft_oom_kswapd_window_ms"
%token SOFT_OOM_ACTIVATION_MODE "soft_oom_activation_mode"
%token LDAP_ENDPOINT "ldap_endpoint"
%token LDAP_SERVER "ldapserver"
%token LDAP_PORT "ldapport"
%token LDAP_PREFIX "ldapprefix"
%token LDAP_SUFFIX "ldapsuffix"
%token LDAP_BASEDN "ldapbasedn"
%token LDAP_BINDDN "ldapbinddn"
%token LDAP_BIND_PASSWD "ldapbindpasswd"
%token LDAP_SEARCH_ATTRIBUTE "ldapsearchattribute"
%token LDAP_SCHEME "ldapscheme"
%token LDAP_SCOPE "ldapscope"
%token LDAP_SEARCH_FILTER "ldapsearchfilter"
%token DEFAULT "default"
%token DATABASE "database"
%token USER "user"
%token LOCAL "local"
%token HOSTSSL "hostssl"
%token HOSTNOSSL "hostnossl"
%token LDAP_STORAGE_USERNAME "ldap_storage_username"
%token LDAP_STORAGE_PASSWORD "ldap_storage_password"
%token AUTH_COMMON_NAME "auth_common_name"
%token AUTHENTICATION "authentication"
%token AUTH_MODULE "auth_module"
%token ENABLE_MDB_IAMPROXY_AUTH "enable_mdb_iamproxy_auth"
%token MDB_IAMPROXY_SOCKET_PATH "mdb_iamproxy_socket_path"
%token AUTH_PAM_SERVICE "auth_pam_service"
%token AUTH_QUERY "auth_query"
%token AUTH_QUERY_DB "auth_query_db"
%token AUTH_QUERY_USER "auth_query_user"
%token PASSWORD_PASSTHROUGH "password_passthrough"
%token PASSWORD "password"
%token PASSWORD_PGPASS "password_pgpass"
%token ROLE "role"
%token CLIENT_FWD_ERROR "client_fwd_error"
%token CLIENT_SHOW_ID "client_show_id"
%token RESERVE_SESSION_SERVER_CONNECTION "reserve_session_server_connection"
%token QUANTILES "quantiles"
%token APPLICATION_NAME_ADD_HOST "application_name_add_host"
%token SERVER_DROP_ON_CACHED_PLAN_ERROR "server_drop_on_cached_plan_error"
%token SERVER_DROP_ON_OOM "server_drop_on_oom"
%token SERVER_LIFETIME "server_lifetime"
%token SERVER_PSTMT_CACHE_SIZE "server_pstmt_cache_size"
%token LDAP_POOL_SIZE "ldap_pool_size"
%token LDAP_POOL_TIMEOUT "ldap_pool_timeout"
%token LDAP_POOL_TTL "ldap_pool_ttl"
%token MAINTAIN_PARAMS "maintain_params"
%token POOL "pool"
%token POOL_ROUTING "pool_routing"
%token MIN_POOL_SIZE "min_pool_size"
%token POOL_TIMEOUT "pool_timeout"
%token POOL_TTL "pool_ttl"
%token POOL_DISCARD "pool_discard"
%token POOL_SMART_DISCARD "pool_smart_discard"
%token POOL_DISCARD_QUERY "pool_discard_query"
%token POOL_CANCEL "pool_cancel"
%token POOL_ROLLBACK "pool_rollback"
%token POOL_RESET_TIMEOUT_MS "pool_reset_timeout_ms"
%token POOL_RESERVE_PREPARED_STATEMENT "pool_reserve_prepared_statement"
%token POOL_PIN_ON_LISTEN "pool_pin_on_listen"
%token POOL_ATTACH_CHECK "pool_attach_check"
%token POOL_ACQUIRE_FAIL_FAST "pool_acquire_fail_fast"
%token POOL_NOTICE_AFTER_WAITING_MS "pool_notice_after_waiting_ms"
%token POOL_CLIENT_IDLE_TIMEOUT "pool_client_idle_timeout"
%token POOL_IDLE_IN_TRANSACTION_TIMEOUT "pool_idle_in_transaction_timeout"
%token STORAGE_DATABASE "storage_db"
%token STORAGE_USER "storage_user"
%token STORAGE_PASSWORD "storage_password"
%token LDAP_ENDPOINT_NAME "ldap_endpoint_name"
%token LDAP_STORAGE_CREDENTIALS_ATTR "ldap_storage_credentials_attr"
%token LDAP_STORAGE_CREDENTIALS "ldap_storage_credentials"
%token WATCHDOG_LAG_QUERY "watchdog_lag_query"
%token WATCHDOG_LAG_INTERVAL "watchdog_lag_interval"
%token WATCHDOG "watchdog"
%token OPTIONS "options"
%token BACKEND_STARTUP_OPTIONS "backend_startup_options"
%token GROUP_QUERY "group_query"
%token GROUP_QUERY_USER "group_query_user"
%token GROUP_QUERY_DB "group_query_db"
%token GROUP "group"
%token INCLUDE "include"
%token AZ_AWARE "az_aware"
%token VIRTUAL_TRANSACTION "virtual_transaction"
%token QUERY_PARSING_MODE "query_parsing_mode"
%token QUERY_PARSING_MEM_LIMIT "query_parsing_mem_limit"
%token QUERY_PARSING_MAX_QUERY_LEN "query_parsing_max_query_len"
%token QUERY_PARSING_STANDBY_FUNCTION_LIST "query_parsing_standby_function_list"
%token DISABLED "disabled"
%token MINIMAL "minimal"
%token FULL "full"
%token RESERVED_CLIENTS "reserved_clients"

%type <boolean> bool_value
%type <str> string_value
%type <num> int_value
%type <num> size_value
%type <time> time_value
%type <num> conn_type
%type <selector> route_selector

%%

config:
	{
		/*
		 * @$ is unset for this empty mid-rule action, so use the
		 * parser context filename directly.  Make an owning copy
		 * since od_cfg_model_free() will od_cfg_location_free() it.
		 *
		 * only set it once (top-level config): included files share
		 * the same model and would otherwise leak the previous
		 * strdup by overwriting model->location
		 */
		if (ctx->include_depth == 0) {
			od_cfg_location_t loc =
				od_cfg_location_empty(ctx->filename);
			ctx->model->location = od_cfg_location_copy(loc);
		}
	}
	top_items
	;

top_items:
	  %empty
	| top_items top_item
	;

top_item:
	DAEMONIZE bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.daemonize,
							$2,
							@1,
							"daemonize");
		}
	| SEQUENTIAL_ROUTING bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.sequential_routing,
							$2,
							@1,
							"sequential_routing");
		}
	| ENABLE_ONLINE_RESTART bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.enable_online_restart,
							$2,
							@1,
							"enable_online_restart");
		}
	| VIRTUAL_PROCESSING bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.virtual_processing,
							$2,
							@1,
							"virtual_processing");
		}
	| VIRTUAL_TRANSACTION bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.virtual_transaction,
							$2,
							@1,
							"virtual_transaction");
		}
	| GRACEFUL_DIE_ON_ERRORS bool_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
										@1,
										"graceful_die_on_errors");
		}
	| BINDWITH_REUSEPORT bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.bindwith_reuseport,
							$2,
							@1,
							"bindwith_reuseport");
		}
	| ENABLE_HOST_WATCHER bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.enable_host_watcher,
							$2,
							@1,
							"enable_host_watcher");
		}
	| LOG_DEBUG bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_debug,
							$2,
							@1,
							"log_debug");
		}
	| MAINTAIN_PARAMS bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.maintain_params,
							$2,
							@1,
							"maintain_params");
		}
	| LOG_DEBUG_SAMPLING int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.log_debug_sampling,
							$2,
							0,
							100,
							@1,
							"log_debug_sampling");
		}
	| LOG_TO_STDOUT bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_to_stdout,
							$2,
							@1,
							"log_to_stdout");
		}
	| LOG_CONFIG bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_config,
							$2,
							@1,
							"log_config");
		}
	| POOL string_value
		{
			od_cfg_set_string(ctx->diags,
							&ctx->model->global.default_pool,
							$2,
							@1,
							"pool");
			$2 = NULL;
		}
	| LOG_SESSION bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_session,
							$2,
							@1,
							"log_session");
		}
	| LOG_QUERY bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_query,
							$2,
							@1,
							"log_query");
		}
	| LOG_QUERY_SAMPLING int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.log_query_sampling,
							$2,
							0,
							100,
							@1,
							"log_query_sampling");
		}
	| LOG_STATS bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_stats,
							$2,
							@1,
							"log_stats");
		}
	| LOG_ASYNC bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_async,
							$2,
							@1,
							"log_async");
		}
	| LOG_SYSLOG bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_syslog,
							$2,
							@1,
							"log_syslog");
		}
	| SMART_SEARCH_PATH_ENQUOTING bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.smart_search_path_enquoting,
							$2,
							@1,
							"smart_search_path_enquoting");
		}
	| NODELAY bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.nodelay,
							$2,
							@1,
							"nodelay");
		}
	| DISABLE_NOLINGER bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.disable_nolinger,
							$2,
							@1,
							"disable_nolinger");
		}
	| LOG_GENERAL_STATS_PROM bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_general_stats_prom,
							$2,
							@1,
							"log_general_stats_prom");
		}
	| LOG_ROUTE_STATS_PROM bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.log_route_stats_prom,
							$2,
							@1,
							"log_route_stats_prom");
		}
	| REPLICATION_PROXY bool_value
		{
			od_cfg_set_bool(ctx->diags,
					&ctx->model->global.replication_proxy,
					$2,
					@1,
					"replication_proxy");
		}
	| REPLICATION_PROXY_PHYS bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.replication_proxy_phys,
							$2,
							@1,
							"replication_proxy_phys");
		}
	| REPLICATION_PROXY_LOGIC bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->model->global.replication_proxy_logic,
							$2,
							@1,
							"replication_proxy_logic");
		}
	| PID_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.pid_file,
							  $2,
							  @1,
							  "pid_file");
			$2 = NULL;
		}
	| UNIX_SOCKET_DIR string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.unix_socket_dir,
							  $2,
							  @1,
							  "unix_socket_dir");
			$2 = NULL;
		}
	| UNIX_SOCKET_MODE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.unix_socket_mode,
							  $2,
							  @1,
							  "unix_socket_mode");
			$2 = NULL;
		}
	| LOCKS_DIR string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.locks_dir,
							  $2,
							  @1,
							  "locks_dir");
			$2 = NULL;
		}
	| EXTERNAL_AUTH_SOCKET_PATH string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.external_auth_socket_path,
							  $2,
							  @1,
							  "external_auth_socket_path");
			$2 = NULL;
		}
	| AVAILABILITY_ZONE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.availability_zone,
							  $2,
							  @1,
							  "availability_zone");
			$2 = NULL;
		}
	| LOG_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.log_file,
							  $2,
							  @1,
							  "log_file");
			$2 = NULL;
		}
	| LOG_FORMAT string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.log_format,
							  $2,
							  @1,
							  "log_format");
			$2 = NULL;
		}
	| LOG_SYSLOG_IDENT string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.log_syslog_ident,
							  $2,
							  @1,
							  "log_syslog_ident");
			$2 = NULL;
		}
	| LOG_SYSLOG_FACILITY string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.log_syslog_facility,
							  $2,
							  @1,
							  "log_syslog_facility");
			$2 = NULL;
		}
	| CPU_AFFINITY string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.cpu_affinity,
							  $2,
							  @1,
							  "cpu_affinity");
			$2 = NULL;
		}
	| HBA_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->global.hba_file,
							  $2,
							  @1,
							  "hba_file");
			$2 = NULL;
		}
	| PRIORITY int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.priority,
							$2,
							@1,
							"priority");
		}
	| GRACEFUL_SHUTDOWN_TIMEOUT_MS time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.graceful_shutdown_timeout_ms,
						&$2, 1, 0, INT64_MAX,
						@1,
						"graceful_shutdown_timeout_ms");
		}
	| LOG_QUEUE_DEPTH int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.log_queue_depth,
							$2,
							@1,
							"log_queue_depth");
		}
	| STATS_INTERVAL time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.stats_interval_ms,
						&$2, 1000, 0, INT_MAX,
						@1,
						"stats_interval");
		}
	| CLIENT_MAX int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.client_max,
							$2,
							@1,
							"client_max");
		}
	| CLIENT_MAX_ROUTING int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.client_max_routing,
							$2,
							@1,
							"client_max_routing");
		}
	| ACCEPT_RATE_LIMIT int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.accept_rate_limit,
							$2,
							1,
							INT_MAX,
							@1,
							"accept_rate_limit");
		}
	| SERVER_LOGIN_RETRY time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.server_login_retry_ms,
						&$2, 1, 0, INT_MAX,
						@1,
						"server_login_retry");
		}
	| IO_METHOD string_value
		{
			od_cfg_set_string(ctx->diags, &ctx->model->global.io_method,
					  $2, @1, "io_method");
			$2 = NULL;
		}
	| IO_URING_QUEUE_DEPTH int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
					&ctx->model->global.io_uring_queue_depth,
					$2, 1, MM_IO_URING_QUEUE_DEPTH_MAX,
					@1, "io_uring_queue_depth");
		}
	| IO_URING_QUEUE_DEPTH ERROR_TOKEN
		{
			od_cfg_diag_error(ctx->diags, @1,
					  "invalid value for option 'io_uring_queue_depth'");
			YYABORT;
		}
	| READAHEAD size_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.readahead,
							$2,
							0,
							INT_MAX,
							@1,
							"readahead");
		}
	| WRITEBUF size_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.writebuf,
							$2,
							0,
							INT_MAX,
							@1,
							"writebuf");
		}
	| KEEPALIVE time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.keepalive_ms,
						&$2, 1000, 0, INT64_MAX,
						@1,
						"keepalive");
		}
	| KEEPALIVE_KEEP_INTERVAL time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.keepalive_keep_interval_ms,
						&$2, 1000, 0, INT64_MAX,
						@1,
						"keepalive_keep_interval");
		}
	| KEEPALIVE_PROBES int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.keepalive_probes,
							$2,
							@1,
							"keepalive_probes");
		}
	| KEEPALIVE_USR_TIMEOUT time_value
		{
			od_cfg_set_time_i64_ms(ctx->diags,
						&ctx->model->global.keepalive_usr_timeout_ms,
						&$2, 1, INT64_MIN, INT64_MAX,
						@1,
						"keepalive_usr_timeout");
		}
	| MAX_SIGTERMS_TO_DIE int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.max_sigterms_to_die,
							$2,
							@1,
							"max_sigterms_to_die");
		}
	| BACKEND_CONNECT_TIMEOUT_MS time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.backend_connect_timeout_ms,
						&$2, 1, 0, INT_MAX,
						@1,
						"backend_connect_timeout_ms");
		}
	| RWR_WAIT_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(
				ctx->diags,
				&ctx->model->global.rwr_wait_timeout_ms,
				&$2, 1, 0, INT_MAX,
				@1,
				"rwr_wait_timeout");
		}
	| CANCEL_TIMEOUT_MS time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.cancel_timeout_ms,
						&$2, 1, 0, INT_MAX,
						@1,
						"cancel_timeout_ms");
		}
	| CANCEL_QUEUE_TIMEOUT_MS time_value
		{
			od_cfg_set_time_i64_ms(ctx->diags,
						&ctx->model->global.cancel_queue_timeout_ms,
						&$2, 1, INT64_MIN, INT_MAX,
						@1,
						"cancel_queue_timeout_ms");
		}
	| CANCEL_MAX_INFLIGHT int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.cancel_max_inflight,
							$2,
							@1,
							"cancel_max_inflight");
		}
	| CANCEL_RATE_LIMIT int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.cancel_rate_limit,
							$2,
							1,
							INT_MAX,
							@1,
							"cancel_rate_limit");
		}
	| IGNORE_CANCEL bool_value
		{
			od_cfg_set_bool(ctx->diags,
						&ctx->model->global.ignore_cancel,
						$2,
						@1,
						"ignore_cancel");
		}
	| RESOLVERS int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.resolvers,
							$2,
							1,
							INT_MAX,
							@1,
							"resolvers");
		}
	| DNS_CACHE_TTL time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.dns_cache_ttl_ms,
						&$2, 1, 0, INT_MAX,
						@1,
						"dns_cache_ttl");
		}
	| CACHE_MSG_GC_SIZE int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.cache_msg_gc_size,
							$2,
							@1,
							"cache_msg_gc_size");
		}
	| CACHE_MSG_GC_COUNT int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.cache_msg_gc_count,
							$2,
							@1,
							"cache_msg_gc_count");
		}
	| CACHE_COROUTINE int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.cache_coroutine,
							$2,
							@1,
							"cache_coroutine");
		}
	| COROUTINE_STACK_SIZE int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.coroutine_stack_size,
							$2,
							@1,
							"coroutine_stack_size");
		}
	| SYSTEM_COROUTINE_STACK_SIZE int_value
		{
			od_cfg_set_int_from_i64(ctx->diags,
							&ctx->model->global.system_coroutine_stack_size,
							$2,
							@1,
							"system_coroutine_stack_size");
		}
	| PROMHTTP_SERVER_PORT int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.promhttp_server_port,
							$2,
							1, 65535,
							@1,
							"promhttp_server_port");
		}
	| GROUP_CHECKER_INTERVAL time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.group_checker_interval_ms,
						&$2, 1, 0, INT_MAX,
						@1,
						"group_checker_interval");
		}
	| AUTH_QUERY_CACHE_TTL time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.auth_query_cache_ttl_ms,
						&$2, 1, 0, INT64_MAX,
						@1,
						"auth_query_cache_ttl");
		}
	| AUTH_QUERY_CACHE_TTL_JITTER time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.auth_query_cache_ttl_jitter_ms,
						&$2, 1, 0, INT64_MAX,
						@1,
						"auth_query_cache_ttl_jitter");
		}
	| AUTH_QUERY_CACHE_ERROR_RETRY time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.auth_query_cache_error_retry_ms,
						&$2, 1, 0, INT64_MAX,
						@1,
						"auth_query_cache_error_retry");
		}
	| AUTH_QUERY_CACHE_STALE_ON_ERROR bool_value
		{
			od_cfg_set_bool(ctx->diags,
						&ctx->model->global.auth_query_cache_stale_on_error,
						$2,
						@1,
						"auth_query_cache_stale_on_error");
		}
	| AUTH_QUERY_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->model->global.auth_query_timeout_ms,
						&$2, 1, 1, INT_MAX,
						@1,
						"auth_query_timeout");
		}
	| WORKERS int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ctx->model->global.workers,
							$2,
							1,
							INT_MAX,
							@1,
							"workers");
		}
	| WORKERS string_value
		{
			if (strcmp($2, "auto") != 0) {
				od_cfg_diag_error(ctx->diags, @1,
								  "'%s' is invalid value for workers", $2);
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			od_cfg_set_int_from_i64(ctx->diags,
						&ctx->model->global.workers,
						(1 + od_get_ncpu()) / 2,
						@1,
						"workers");
			od_free($2);
			$2 = NULL;
		}
	| PIPELINE int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
											@1,
											"pipeline");
		}
	| CACHE int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
											@1,
											"cache");
		}
	| CACHE_CHUNK int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
											@1,
											"cache_chunk");
		}
	| PACKET_READ_SIZE int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
											@1,
											"packet_read_size");
		}
	| PACKET_WRITE_QUEUE int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
											@1,
											"packet_write_queue");
		}
	| listen_section
	| storage_section
	| database_section
	| ldap_endpoint_section
	| shared_pool_section
	| conn_drop_options_section
	| SOFT_OOM_LIMIT size_value
		{
			if ($2 < 0) {
				od_cfg_diag_error(ctx->diags, @1,
						  "soft_oom_limit must be non-negative");
			} else {
				od_cfg_set_u64(ctx->diags,
							&ctx->model->soft_oom.limit,
							(uint64_t) $2,
							@1,
							"soft_oom_limit");
			}
		}
	| SOFT_OOM_PROCESS string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->soft_oom.process,
							  $2,
							  @1,
							  "soft_oom_process");
			$2 = NULL;
		}
	| SOFT_OOM_CHECK_INTERVAL_MS time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
									&ctx->model->soft_oom.check_interval_ms,
									&$2, 1, 0, INT_MAX,
									@1,
									"soft_oom_check_interval_ms");
		}
	| SOFT_OOM_PROCESS_DROP_SIGNAL string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->soft_oom.drop.process_signal,
							  $2,
							  @1,
							  "soft_oom_process_drop_signal");
			$2 = NULL;
		}
	| SOFT_OOM_PROCESS_DROP_MAX_RATE int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
									&ctx->model->soft_oom.drop.process_max_rate,
									$2,
									0, INT_MAX,
									@1,
									"soft_oom_process_drop_max_rate");
		}
	| SOFT_OOM_CLIENT_DROP_PERCENT int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
									&ctx->model->soft_oom.drop.client_percent,
									$2,
									0, 100,
									@1,
									"soft_oom_client_drop_percent");
		}
	| SOFT_OOM_CLIENT_DROP_MAX_COUNT int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
										&ctx->model->soft_oom.drop.client_max_count,
										$2,
										0, INT_MAX,
										@1,
										"soft_oom_client_drop_max_count");
		}
	| SOFT_OOM_PSI_THRESHOLD int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
										&ctx->model->soft_oom.psi_threshold,
										$2,
										1, 100,
										@1,
										"soft_oom_psi_threshold");
		}
	| SOFT_OOM_IO_THRESHOLD int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
										&ctx->model->soft_oom.io_threshold,
										$2,
										1, 100,
										@1,
										"soft_oom_io_threshold");
		}
	| SOFT_OOM_RECLAIM_WINDOW_MS time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
									&ctx->model->soft_oom.reclaim_window_ms,
									&$2, 1, 0, INT_MAX,
									@1,
									"soft_oom_reclaim_window_ms");
		}
	| SOFT_OOM_KSWAPD_THRESHOLD int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
										&ctx->model->soft_oom.kswapd_threshold,
										$2,
										1, 100,
										@1,
										"soft_oom_kswapd_threshold");
		}
	| SOFT_OOM_KSWAPD_WINDOW_MS time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
									&ctx->model->soft_oom.kswapd_window_ms,
									&$2, 1, 0, INT_MAX,
									@1,
									"soft_oom_kswapd_window_ms");
		}
	| SOFT_OOM_ACTIVATION_MODE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->model->soft_oom.activation_mode,
							  $2,
							  @1,
							  "soft_oom_activation_mode");
			$2 = NULL;
		}
	| QUERY_PARSING_MODE DISABLED
		{
			od_cfg_set_query_parsing_mode(ctx->diags,
										  &ctx->model->query_parsing.mode,
										  OD_CFG_QUERY_PARSING_MODE_DISABLED,
										  @1,
										  "query_parsing_mode");
		}
	| QUERY_PARSING_MODE MINIMAL
		{
			od_cfg_set_query_parsing_mode(ctx->diags,
										  &ctx->model->query_parsing.mode,
										  OD_CFG_QUERY_PARSING_MODE_MINIMAL,
										  @1,
										  "query_parsing_mode");
		}
	| QUERY_PARSING_MODE FULL
		{
			od_cfg_set_query_parsing_mode(ctx->diags,
										  &ctx->model->query_parsing.mode,
										  OD_CFG_QUERY_PARSING_MODE_FULL,
										  @1,
										  "query_parsing_mode");
		}
	| QUERY_PARSING_MEM_LIMIT size_value
		{
			if ($2 < 0) {
				od_cfg_diag_error(ctx->diags, @1,
						  "query_parsing_mem_limit must be non-negative");
			} else {
				od_cfg_set_u64(ctx->diags,
						   &ctx->model->query_parsing.mem_limit,
						   $2,
						   @1,
						   "query_parsing_mem_limit");
			}
		}
	| QUERY_PARSING_MAX_QUERY_LEN int_value
		{
			if ($2 < 0) {
				od_cfg_diag_error(ctx->diags, @1,
						  "query_parsing_max_query_len must be non-negative");
			} else {
				od_cfg_set_u64(ctx->diags,
						   &ctx->model->query_parsing.max_query_len,
						   $2,
						   @1,
						   "query_parsing_max_query_len");
			}
		}
	| QUERY_PARSING_STANDBY_FUNCTION_LIST
		{
			od_cfg_string_list_begin(ctx->diags,
						  &ctx->model->query_parsing.standby_function_list,
						  @1,
						  "query_parsing_standby_function_list");
		}
	  '{' standby_function_list_items '}'
	| INCLUDE STRING
		{
			if (!ctx->allow_include) {
				
				od_cfg_diag_error(ctx->diags, @1,
								  "includes are forbidden in this context");
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			int rc = od_cfg_parse_file_depth($2, ctx->model,
							 ctx->diags,
							 ctx->include_depth + 1, ctx->allow_include);
			od_free($2);
			if (rc != 0) {
				YYABORT;
			}
		}
	;

database_section:
	  database_named
	| database_default
	;

database_named:
	DATABASE string_value
		{
			od_cfg_database_t *db = od_cfg_model_add_database(ctx->model,
															  $2,
															  0 /* is_default */,
															  @2, @1);
			if (db == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate database");
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			$2 = NULL;

			ctx->current_database = db;
		}
	'{' database_items '}'
	{
		ctx->current_database = NULL;
	}
	;

database_default:
	DATABASE DEFAULT
		{
			od_cfg_database_t *db = od_cfg_model_add_database(ctx->model,
															  NULL,
															  1 /* is_default */,
															  @2, @1);
			if (db == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate database");
				YYERROR;
			}

			ctx->current_database = db;
		}
	'{' database_items '}'
	{
		ctx->current_database = NULL;
	}
	;

database_items:
	  %empty
	| database_items database_item
	;

database_item:
	user_route_item
	;

user_route_item:
	  user_named
	| user_default
	| group
	;

group:
	GROUP string_value route_selector
		{
			ctx->current_group = od_cfg_database_add_group(ctx->current_database,
														   $2,
														   @1,
														   @1,
														   $3.address,
														   @1,
														   $3.conn_type,
														   @1);
			if (ctx->current_group == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate group");
				od_free($2);
				od_free($3.address);
				$2 = NULL;
				$3.address = NULL;
				YYERROR;
			}
			ctx->current_user = ctx->current_group;
			$2 = NULL;
			$3.address = NULL;
		}
		'{' route_items '}'
		{
			ctx->current_user = NULL;
			ctx->current_group = NULL;
		}

user_default:
	USER DEFAULT route_selector
		{
			od_cfg_route_t *user = od_cfg_database_add_user(ctx->current_database,
																 NULL,
																 1 /* is_default */,
																 @1,
																 @1,
																 $3.address,
																 @1,
																 $3.conn_type,
																 @1);
			if (user == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate user");
				$3.address = NULL;
				YYERROR;
			}

			$3.address = NULL;

			ctx->current_user = user;
		}
		'{' route_items '}'
		{
			ctx->current_user = NULL;
		}
	;

user_named:
	USER string_value route_selector
		{
			od_cfg_route_t *user = od_cfg_database_add_user(ctx->current_database,
																 $2,
																 0 /* is_default */,
																 @1,
																 @1,
																 $3.address,
																 @1,
																 $3.conn_type,
																 @1);
			if (user == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate user");
				od_free($2);
				$2 = NULL;
				od_free($3.address);
				$3.address = NULL;
				YYERROR;
			}

			$2 = NULL;
			$3.address = NULL;
			ctx->current_user = user;
		}
		'{' route_items '}'
		{
			ctx->current_user = NULL;
		}
	;


conn_type:
	  DEFAULT   { $$ = OD_CFG_CONN_TYPE_DEFAULT; }
	| HOST      { $$ = OD_CFG_CONN_TYPE_HOST; }
	| HOSTSSL   { $$ = OD_CFG_CONN_TYPE_HOSTSSL; }
	| HOSTNOSSL { $$ = OD_CFG_CONN_TYPE_HOSTNOSSL; }
	| LOCAL     { $$ = OD_CFG_CONN_TYPE_LOCAL; }
	;

/*
 * route_selector — optional address + optional conn_type in any order.
 *
 * Supported combinations (matching old parser behaviour):
 *   <empty>
 *   "addr"
 *   conn_type
 *   "addr" conn_type
 *   conn_type "addr"
 */
route_selector:
	  %empty
		{ $$.address = NULL; $$.conn_type = OD_CFG_CONN_TYPE_DEFAULT; }
	| string_value
		{ $$.address = $1; $1 = NULL; $$.conn_type = OD_CFG_CONN_TYPE_DEFAULT; }
	| conn_type
		{ $$.address = NULL; $$.conn_type = $1; }
	| string_value conn_type
		{ $$.address = $1; $1 = NULL; $$.conn_type = $2; }
	| conn_type string_value
		{ $$.address = $2; $2 = NULL; $$.conn_type = $1; }
	;

route_items:
	  %empty
	| route_items route_item
	;

route_item:
	  AUTH_COMMON_NAME string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_rule_auth_common_name_t *cn = od_cfg_user_route_add_auth_common_name(ur,
																						$2,
																						0 /* is_default */,
																						@1,
																						@1);
			if (cn == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate auth common name");
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			$2 = NULL;
		}
	| AUTH_COMMON_NAME DEFAULT
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_rule_auth_common_name_t *cn = od_cfg_user_route_add_auth_common_name(ur,
																						NULL,
																						1 /* is_default */,
																						@1,
																						@1);
			if (cn == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate auth common name");
				YYERROR;
			}
		}
	| AUTHENTICATION string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->authentication,
							  $2,
							  @1,
							  "authentication");
			$2 = NULL;
		}
	| AUTH_MODULE string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->auth_module,
							  $2,
							  @1,
							  "auth_module");
			$2 = NULL;
		}
	| ENABLE_MDB_IAMPROXY_AUTH bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->enable_mdb_iamproxy_auth,
							$2,
							@1,
							"enable_mdb_iamproxy_auth");
		}
	| MDB_IAMPROXY_SOCKET_PATH string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->mdb_iamproxy_socket_path,
							  $2,
							  @1,
							  "mdb_iamproxy_socket_path");
			$2 = NULL;
		}
	| AUTH_PAM_SERVICE string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->auth_pam_service,
							  $2,
							  @1,
							  "auth_pam_service");
			$2 = NULL;
		}
	
	| TARGET_SESSION_ATTRS string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->target_session_attrs,
							  $2,
							  @1,
							  "target_session_attrs");
			$2 = NULL;
		}

	| AUTH_QUERY string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->auth_query,
							  $2,
							  @1,
							  "auth_query");
			$2 = NULL;
		}
	| AUTH_QUERY_DB string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->auth_query_db,
							  $2,
							  @1,
							  "auth_query_db");
			$2 = NULL;
		}
	| AUTH_QUERY_USER string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->auth_query_user,
							  $2,
							  @1,
							  "auth_query_user");
			$2 = NULL;
		}
	| PASSWORD_PASSTHROUGH bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->password_passthrough,
							$2,
							@1,
							"password_passthrough");
		}
	| PASSWORD string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->password,
							  $2,
							  @1,
							  "password");
			$2 = NULL;
		}
	| PASSWORD_PGPASS string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->password_pgpass,
							  $2,
							  @1,
							  "password_pgpass");
			$2 = NULL;
		}
	| ROLE string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->role,
							  $2,
							  @1,
							  "role");
			$2 = NULL;
		}
	| CLIENT_MAX int_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_int_range_from_i64(ctx->diags,
										  &ur->client_max,
										  $2,
										  1,
										  INT_MAX,
										  @1,
										  "client_max");
		}
	| CLIENT_FWD_ERROR bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->client_fwd_error,
							$2,
							@1,
							"client_fwd_error");
		}
	| CLIENT_SHOW_ID bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->client_show_id,
							$2,
							@1,
							"client_show_id");
		}
	| RESERVE_SESSION_SERVER_CONNECTION bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->reserve_session_server_connection,
							$2,
							@1,
							"reserve_session_server_connection");
		}
	| QUANTILES string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->quantiles,
							  $2,
							  @1,
							  "quantiles");
			$2 = NULL;
		}
	| APPLICATION_NAME_ADD_HOST bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->application_name_add_host,
							$2,
							@1,
							"application_name_add_host");
		}
	| AUTO_ROUTE_RO_ON_STANDBY bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->auto_route_ro_on_standby,
							$2,
							@1,
							"auto_route_ro_on_standby");
		}
	| SERVER_DROP_ON_CACHED_PLAN_ERROR bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->server_drop_on_backend_plan_error,
							$2,
							@1,
							"server_drop_on_backend_plan_error");
		}
	| SERVER_DROP_ON_OOM bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags, &ur->server_drop_on_oom, $2,
						@1, "server_drop_on_oom");
		}
	| SERVER_LIFETIME time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ctx->current_user->server_lifetime_ms,
						   &$2, 1000, 0, INT64_MAX,
						   @1,
						   "server_lifetime");
		}
	| LDAP_POOL_SIZE int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
										@1,
										"ldap_pool_size");
		}
	| LDAP_POOL_TIMEOUT int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
										@1,
										"ldap_pool_timeout");
		}
	| LDAP_POOL_TTL int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
										@1,
										"ldap_pool_ttl");
		}
	| MAINTAIN_PARAMS bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->maintain_params,
							$2,
							@1,
							"maintain_params");
		}
	| POOL string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->pool,
							  $2,
							  @1,
							  "pool");
			$2 = NULL;
		}
	| POOL_ROUTING string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->pool_routing,
							  $2,
							  @1,
							  "pool_routing");
			$2 = NULL;
		}
	| MIN_POOL_SIZE int_value
		{
			if ($2 < 0) {
				od_cfg_diag_error(ctx->diags, @1,
								  "min_pool_size must be non-negative");
			} else {
				od_cfg_route_t *ur = ctx->current_user;
				od_cfg_set_int(ctx->diags,
							   &ur->min_pool_size,
							   (uint64_t)$2,
							   @1,
							   "min_pool_size");
			}
		}
	| POOL_SIZE int_value
		{
			if ($2 < 0) {
				od_cfg_diag_error(ctx->diags, @1,
								  "pool_size must be non-negative");
			} else {
				od_cfg_route_t *ur = ctx->current_user;
				od_cfg_set_int(ctx->diags,
							   &ur->pool_size,
							   (uint64_t)$2,
							   @1,
							   "pool_size");
			}
		}
	| POOL_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ctx->current_user->pool_timeout_ms,
						   &$2, 1, 0, INT64_MAX,
						   @1,
						   "pool_timeout");
		}
	| POOL_TTL time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ctx->current_user->pool_ttl_ms,
						   &$2, 1000, 0, INT64_MAX,
						   @1,
						   "pool_ttl");
		}
	| POOL_DISCARD bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->pool_discard,
							$2,
							@1,
							"pool_discard");
		}
	| POOL_SMART_DISCARD bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->pool_smart_discard,
							$2,
							@1,
							"pool_smart_discard");
		}
	| POOL_DISCARD_QUERY string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->pool_discard_query,
							  $2,
							  @1,
							  "pool_discard_query");
			$2 = NULL;
		}
	| POOL_CANCEL bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->pool_cancel,
							$2,
							@1,
							"pool_cancel");
		}
	| POOL_ROLLBACK bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->pool_rollback,
							$2,
							@1,
							"pool_rollback");
		}
	| RWR_WAIT_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(
				ctx->diags,
				&ctx->current_user->rwr_wait_timeout_ms,
				&$2, 1, 0, INT_MAX,
				@1,
				"rwr_wait_timeout");
		}
	| POOL_RESET_TIMEOUT_MS time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ctx->current_user->pool_reset_timeout_ms,
						   &$2, 1, 0, INT64_MAX,
						   @1,
						   "pool_reset_timeout_ms");
		}
	| POOL_RESERVE_PREPARED_STATEMENT bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->pool_reserve_prepared_statement,
							$2,
							@1,
							"pool_reserve_prepared_statement");
		}
	| SERVER_PSTMT_CACHE_SIZE int_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_int_range_from_i64(ctx->diags,
							  &ur->server_pstmt_cache_size,
							  $2,
							  0, INT_MAX,
							  @1,
							  "server_pstmt_cache_size");
		}
	| POOL_PIN_ON_LISTEN bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->pool_pin_on_listen,
							$2,
							@1,
							"pool_pin_on_listen");
		}
	| POOL_ATTACH_CHECK bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->pool_attach_check,
							$2,
							@1,
							"pool_attach_check");
		}
	| POOL_ACQUIRE_FAIL_FAST bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->pool_acquire_fail_fast,
							$2,
							@1,
							"pool_acquire_fail_fast");
		}
	| POOL_NOTICE_AFTER_WAITING_MS time_value
		{
			od_cfg_set_time_i64_ms(ctx->diags,
						   &ctx->current_user->pool_notice_after_waiting_ms,
						   &$2, 1, INT64_MIN, INT_MAX,
						   @1,
						   "pool_notice_after_waiting_ms");
		}
	| POOL_CLIENT_IDLE_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ctx->current_user->pool_client_idle_timeout_ms,
						   &$2, 1000, 0, INT64_MAX,
						   @1,
						   "pool_client_idle_timeout");
		}
	| POOL_IDLE_IN_TRANSACTION_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ctx->current_user->pool_idle_in_transaction_timeout_ms,
						   &$2, 1000, 0, INT64_MAX,
						   @1,
						   "pool_idle_in_transaction_timeout");
		}
	| SHARED_POOL string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->shared_pool,
							  $2,
							  @1,
							  "shared_pool");
			$2 = NULL;
		}
	| STORAGE string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->storage,
							  $2,
							  @1,
							  "storage");
			$2 = NULL;
		}
	| STORAGE_DATABASE string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->storage_database,
							  $2,
							  @1,
							  "storage_database");
			$2 = NULL;
		}
	| STORAGE_USER string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->storage_user,
							  $2,
							  @1,
							  "storage_user");
			$2 = NULL;
		}
	| STORAGE_PASSWORD string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->storage_password,
							  $2,
							  @1,
							  "storage_password");
			$2 = NULL;
		}
	| LOG_DEBUG bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->log_debug,
							$2,
							@1,
							"log_debug");
		}
	| LOG_DEBUG_SAMPLING int_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ur->log_debug_sampling,
							$2,
							0,
							100,
							@1,
							"log_debug_sampling");
		}
	| LOG_QUERY bool_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_bool(ctx->diags,
							&ur->log_query,
							$2,
							@1,
							"log_query");
		}
	| LOG_QUERY_SAMPLING int_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_int_range_from_i64(ctx->diags,
							&ur->log_query_sampling,
							$2,
							0,
							100,
							@1,
							"log_query_sampling");
		}
	| LDAP_ENDPOINT_NAME string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->ldap_endpoint_name,
							  $2,
							  @1,
							  "ldap_endpoint_name");
			$2 = NULL;
		}
	| LDAP_STORAGE_CREDENTIALS_ATTR string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_string(ctx->diags,
							  &ur->ldap_storage_credentials_attr,
							  $2,
							  @1,
							  "ldap_storage_credentials_attr");
			$2 = NULL;
		}
	| LDAP_STORAGE_CREDENTIALS string_value
		{
			od_cfg_database_t *db = ctx->current_database;
			od_cfg_route_t *ur = ctx->current_user;

			od_cfg_ldap_storage_credentials_t *creds = od_cfg_user_route_add_ldap_creds(ur, @1, $2);
			if (creds == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "can't allocate ldap storage credentials for %s.%s",
								  db->name, ur->name);
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			$2 = NULL;

			ctx->current_ldap_creds = creds;
		}
		'{' ldap_storage_credentials_items '}'
	| WATCHDOG_LAG_QUERY string_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_database_t *db = ctx->current_database;

			if (ctx->current_watchdog == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "watchdog_lag_query is not allowed outside watchdog, rule %s.%s",
								  db->name, ur->name);
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			od_cfg_set_string(ctx->diags,
							  &ur->watchdog_lag_query,
							  $2,
							  @1,
							  "watchdog_lag_query");
			$2 = NULL;
		}
	| WATCHDOG_LAG_INTERVAL time_value
		{
			if (ctx->current_watchdog == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
						  "watchdog_lag_interval is not allowed outside watchdog, rule %s.%s",
						  ctx->current_database->name,
						  ctx->current_user->name);
				YYERROR;
			}

			od_cfg_set_time_u64_ms(ctx->diags,
						   &ctx->current_user->watchdog_lag_interval_ms,
						   &$2, 1000, 0, INT64_MAX,
						   @1,
						   "watchdog_lag_interval");
		}
	| CATCHUP_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ctx->current_user->catchup_timeout_ms,
						   &$2, 1000, 0, INT64_MAX,
						   @1,
						   "catchup_timeout");
		}
	| CATCHUP_CHECKS int_value
		{
			od_cfg_diag_deprecated_ignored(ctx->diags,
										@1,
										"catchup_checks");
		}
	| GROUP_QUERY string_value
		{
			od_cfg_database_t *db = ctx->current_database;
			od_cfg_route_t *ur = ctx->current_user;

			if (ctx->current_group == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "group_query is not allowed outside group, rule %s.%s",
								  db->name, ur->name);
				YYERROR;
			}

			od_cfg_set_string(ctx->diags,
							  &ur->group_query,
							  $2,
							  @1,
							  "group_query");
			$2 = NULL;
		}
	| GROUP_QUERY_USER string_value
		{
			od_cfg_database_t *db = ctx->current_database;
			od_cfg_route_t *ur = ctx->current_user;

			if (ctx->current_group == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "group_query_user is not allowed outside group, rule %s.%s",
								  db->name, ur->name);
				YYERROR;
			}

			od_cfg_set_string(ctx->diags,
							  &ur->group_query_user,
							  $2,
							  @1,
							  "group_query_user");
			$2 = NULL;
		}
	| GROUP_QUERY_DB string_value
		{
			od_cfg_database_t *db = ctx->current_database;
			od_cfg_route_t *ur = ctx->current_user;

			if (ctx->current_group == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "group_query_db is not allowed outside group, rule %s.%s",
								  db->name, ur->name);
				YYERROR;
			}

			od_cfg_set_string(ctx->diags,
							  &ur->group_query_db,
							  $2,
							  @1,
							  "group_query_db");
			$2 = NULL;
		}
	| OPTIONS
		{
			ctx->current_kvp_list = &ctx->current_user->pgoptions;
		}
		'{' kvp_items '}'
		{
			ctx->current_kvp_list = NULL;
		}
	| BACKEND_STARTUP_OPTIONS
		{
			ctx->current_kvp_list = &ctx->current_user->backend_startup_options;
		}
		'{' kvp_items '}'
		{
			ctx->current_kvp_list = NULL;
		}
	| KEEPALIVE time_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ur->keepalive_ms,
						   &$2, 1000, 0, INT64_MAX,
						   @1,
						   "keepalive");
		}
	| KEEPALIVE_KEEP_INTERVAL time_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_time_u64_ms(ctx->diags,
						   &ur->keepalive_keep_interval_ms,
						   &$2, 1000, 0, INT64_MAX,
						   @1,
						   "keepalive_keep_interval");
		}
	| KEEPALIVE_PROBES int_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_int(ctx->diags,
						   &ur->keepalive_probes,
						   (uint64_t)$2,
						   @1,
						   "keepalive_probes");
		}
	| KEEPALIVE_USR_TIMEOUT time_value
		{
			od_cfg_route_t *ur = ctx->current_user;
			od_cfg_set_time_i64_ms(ctx->diags,
						   &ur->keepalive_usr_timeout_ms,
						   &$2, 1, INT64_MIN, INT64_MAX,
						   @1,
						   "keepalive_usr_timeout");
		}
	;

kvp_items:
	  %empty
	| kvp_items string_value string_value
		{
			od_cfg_string_kvp_t *p = od_cfg_string_kvp_list_add(ctx->current_kvp_list,
																@1,
																$2,
																@1,
																$3,
																@1);
			if (p == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate key value pair");
				od_free($2);
				od_free($3);
				$2 = NULL;
				$3 = NULL;
				YYERROR;
			}

			$2 = NULL;
			$3 = NULL;
		}
	;

ldap_storage_credentials_items:
	  %empty
	| ldap_storage_credentials_items ldap_storage_credentials_item
	;

ldap_storage_credentials_item:
	  LDAP_STORAGE_USERNAME string_value
		{
			od_cfg_ldap_storage_credentials_t *ur = ctx->current_ldap_creds;
			od_cfg_set_string(ctx->diags,
							  &ur->ldap_storage_username,
							  $2,
							  @1,
							  "ldap_storage_username");
			$2 = NULL;
		}
	| LDAP_STORAGE_PASSWORD string_value
		{
			od_cfg_ldap_storage_credentials_t *ur = ctx->current_ldap_creds;
			od_cfg_set_string(ctx->diags,
							  &ur->ldap_storage_password,
							  $2,
							  @1,
							  "ldap_storage_password");
			$2 = NULL;
		}
	;

ldap_endpoint_section:
	  LDAP_ENDPOINT string_value
		{
			ctx->current_ldap_endpoint =
				od_cfg_model_add_ldap_endpoint(ctx->model, $2, @2, @1);

			if (ctx->current_ldap_endpoint == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate ldap_endpoint");
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			$2 = NULL;
		}
	  '{' ldap_endpoint_items '}'
		{
			ctx->current_ldap_endpoint = NULL;
		}
	;

ldap_endpoint_items:
	  %empty
	| ldap_endpoint_items ldap_endpoint_item
	;

ldap_endpoint_item:
	  LDAP_SERVER string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapserver,
							  $2, @1, "ldapserver");
			$2 = NULL;
		}
	| LDAP_PORT int_value
		{
			if ($2 < 0) {
				od_cfg_diag_error(ctx->diags, @1,
								  "ldapport must be non-negative");
			} else {
				od_cfg_set_u64(ctx->diags,
							   &ctx->current_ldap_endpoint->ldapport,
							   (uint64_t)$2,
							   @1,
							   "ldapport");
			}
		}
	| LDAP_PREFIX string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapprefix,
							  $2, @1, "ldapprefix");
			$2 = NULL;
		}
	| LDAP_SUFFIX string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapsuffix,
							  $2, @1, "ldapsuffix");
			$2 = NULL;
		}
	| LDAP_SEARCH_ATTRIBUTE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapsearchattribute,
							  $2, @1, "ldapsearchattribute");
			$2 = NULL;
		}
	| LDAP_SCOPE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapscope,
							  $2, @1, "ldapscope");
			$2 = NULL;
		}
	| LDAP_SCHEME string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapscheme,
							  $2, @1, "ldapscheme");
			$2 = NULL;
		}
	| LDAP_BASEDN string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapbasedn,
							  $2, @1, "ldapbasedn");
			$2 = NULL;
		}
	| LDAP_BINDDN string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapbinddn,
							  $2, @1, "ldapbinddn");
			$2 = NULL;
		}
	| LDAP_BIND_PASSWD string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapbindpasswd,
							  $2, @1, "ldapbindpasswd");
			$2 = NULL;
		}
	| LDAP_SEARCH_FILTER string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_ldap_endpoint->ldapsearchfilter,
							  $2, @1, "ldapsearchfilter");
			$2 = NULL;
		}
	;



storage_section:
	  STORAGE string_value
		{
			ctx->current_storage =
				od_cfg_model_add_storage(ctx->model, $2, @2, @1);

			if (ctx->current_storage == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate storage section");
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			$2 = NULL;
		}
	  '{' storage_items '}'
		{
			ctx->current_storage = NULL;
		}
	;

storage_items:
	  %empty
	| storage_items storage_item
	;

storage_item:
	  TYPE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_storage->type,
							  $2,
							  @1,
							  "type");
			$2 = NULL;
		}
	| HOST string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_storage->host,
							  $2,
							  @1,
							  "host");
			$2 = NULL;
		}
	| PORT int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
									&ctx->current_storage->port,
									$2,
									1,
									65535,
									@1,
									"port");
		}
	| TLS string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_storage->tls,
							  $2,
							  @1,
							  "tls");
			$2 = NULL;
		}
	| TLS_CA_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_storage->tls_ca_file,
							  $2, @1, "tls_ca_file");
			$2 = NULL;
		}
	| TLS_KEY_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_storage->tls_key_file,
							  $2,
							  @1,
							  "tls_key_file");
			$2 = NULL;
		}
	| TLS_CERT_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_storage->tls_cert_file,
							  $2,
							  @1,
							  "tls_cert_file");
			$2 = NULL;
		}
	| TLS_PROTOCOLS string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_storage->tls_protocols,
							  $2,
							  @1,
							  "tls_protocols");
			$2 = NULL;
		}
	| SERVER_MAX_ROUTING int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
									&ctx->current_storage->server_max_routing,
									$2,
									0, INT_MAX,
									@1,
									"server_max_routing");
		}
	| ENDPOINTS_STATUS_POLL_INTERVAL time_value
		{
			od_cfg_set_time_u64_ms(
				ctx->diags,
				&ctx->current_storage->endpoints_status_poll_interval_ms,
				&$2, 1, 1, INT_MAX,
				@1,
				"endpoints_status_poll_interval");
		}
	| WATCHDOG
		{
			od_cfg_storage_t *s = ctx->current_storage;

			if (s->watchdog != NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "redefinition of watchdog for storage '%s'", s->name);
				YYERROR;
			}

			od_cfg_route_t *r = od_cfg_storage_add_watchdog(s, @1);
			if (r == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "can't allocate watchdog for storage '%s'", s->name);
				YYERROR;
			}

			ctx->current_watchdog = r;
			ctx->current_user = r;
		}
		'{' route_items '}'
		{
			ctx->current_watchdog = NULL;
			ctx->current_user = NULL;
		}
	| storage_balancing_section
	;

storage_balancing_section:
	  /* set current_balancing before entering balancing_section */
	  {
		ctx->current_balancing = &ctx->current_storage->balancing;
	  }
	  balancing_section
	;

balancing_section:
	  BALANCING
		{
			od_cfg_balancing_t *b = ctx->current_balancing;

			if (b == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "balancing section is not allowed here");
				YYERROR;
			}

			if (b->seen.is_set) {
				od_cfg_diag_error(ctx->diags, @1,
								  "balancing section is redefined");
				YYERROR;
			}

			od_cfg_seen_set(&b->seen, @1);
			b->location = od_cfg_location_copy(@1);
		}
	  '{' balancing_items '}'
		{
			ctx->current_balancing = NULL;
		}
  ;


balancing_items:
	  %empty
	| balancing_items balancing_item
	;

balancing_item:
	  balancing_method_section
	| SHOW_NOTICE_MESSAGES bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->current_balancing->show_notice_messages,
							$2,
							@1,
							"show_notice_messages");
		}
	;

balancing_method_section:
	  METHOD string_value
		{
			od_cfg_balancing_method_t *m =
				&ctx->current_balancing->method;

			if (m->seen.is_set) {
				od_cfg_diag_error(ctx->diags, @1,
								  "balancing method is redefined");
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			od_cfg_seen_set(&m->seen, @1);
			m->location = od_cfg_location_copy(@1);

			m->name = $2;
			$2 = NULL;

			ctx->current_balancing_method = m;
		}
	  '{' balancing_method_items '}'
		{
			ctx->current_balancing_method = NULL;
		}
	;

balancing_method_items:
	  %empty
	| balancing_method_items balancing_method_item
	;

balancing_method_item:
	  AZ_AWARE bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->current_balancing_method->az_aware,
							$2,
							@1,
							"az_aware");
		}
	;

listen_section:
	  LISTEN
		{
			ctx->current_listen =
				od_cfg_model_add_listen(ctx->model, @1);

			if (ctx->current_listen == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate listen section");
				YYERROR;
			}
		}
	  '{' listen_items '}'
		{
			ctx->current_listen = NULL;
		}
	;

listen_balancing_section:
	  /* set current_balancing before entering balancing_section */
	  {
		ctx->current_balancing = &ctx->current_listen->balancing;
	  }
	  balancing_section
	;

listen_items:
	  %empty
	| listen_items listen_item
	;

listen_item:
	  HOST string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_listen->host,
							  $2,
							  @1,
							  "host");
			$2 = NULL;
		}
	| PORT int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
									&ctx->current_listen->port,
									$2,
									1, 65535,
									@1,
									"port");
		}
	| TARGET_SESSION_ATTRS string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_listen->target_session_attrs,
							  $2,
							  @1,
							  "target_session_attrs");
			$2 = NULL;
		}
	| AUTO_ROUTE_RO_ON_STANDBY bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->current_listen->auto_route_ro_on_standby,
							$2,
							@1,
							"auto_route_ro_on_standby");
		}
	| listen_balancing_section
	| ENABLE_RWR_CONSISTENT bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->current_listen->enable_rwr_consistent,
							$2,
							@1,
							"enable_rwr_consistent");
		}
	| CLIENT_LOGIN_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
						&ctx->current_listen->client_login_timeout_ms,
						&$2, 1, 0, INT_MAX,
						@1,
						"client_login_timeout");
		}
	| BACKLOG int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
									&ctx->current_listen->backlog,
									$2,
									0, INT_MAX,
									@1,
									"backlog");
		}
	| TLS string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_listen->tls,
							  $2,
							  @1,
							  "tls");
			$2 = NULL;
		}
	| TLS_CA_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_listen->tls_ca_file,
							  $2,
							  @1,
							  "tls_ca_file");
			$2 = NULL;
		}
	| TLS_KEY_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_listen->tls_key_file,
							  $2,
							  @1,
							  "tls_key_file");
			$2 = NULL;
		}
	| TLS_CERT_FILE string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_listen->tls_cert_file,
							  $2,
							  @1,
							  "tls_cert_file");
			$2 = NULL;
		}
	| TLS_PROTOCOLS string_value
		{
			od_cfg_set_string(ctx->diags,
							  &ctx->current_listen->tls_protocols,
							  $2,
							  @1,
							  "tls_protocols");
			$2 = NULL;
		}
	| CATCHUP_TIMEOUT time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
								&ctx->current_listen->catchup_timeout_ms,
								&$2, 1000, 0, INT64_MAX,
								@1,
								"catchup_timeout");
		}
	| COMPRESSION bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->current_listen->compression,
							$2,
							@1,
							"compression");
		}
	| STORAGE string_value
		{
			od_cfg_listen_storage_t *s = od_cfg_listen_add_storage(ctx->current_listen, @1, $2);
			od_free($2);
			$2 = NULL;
			if (s == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate storage");
				YYERROR;
			}
		}
	| RESERVED_CLIENTS int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
								&ctx->current_listen->reserved_clients,
								$2,
								0, INT_MAX,
								@1,
								"reserved_clients");
		}
	;

shared_pool_section:
	  SHARED_POOL string_value
		{
			ctx->current_shared_pool =
				od_cfg_model_add_shared_pool(ctx->model, $2, @1, @1);
			if (ctx->current_shared_pool == NULL) {
				od_cfg_diag_error(ctx->diags, @1,
								  "failed to allocate shared_pool");
				od_free($2);
				$2 = NULL;
				YYERROR;
			}
			$2 = NULL;
		}
	  '{' shared_pool_items '}'
		{
			ctx->current_shared_pool = NULL;
		}
	;

conn_drop_options_section:
	  conn_drop_options_keyword
		{
			od_cfg_conn_drop_options_t *opts =
				&ctx->model->conn_drop_options;

			if (opts->seen.is_set) {
				od_cfg_diag_error(ctx->diags, @1,
								  "conn_drop_options is redefined");
				YYERROR;
			}

			od_cfg_seen_set(&opts->seen, @1);
			opts->location = od_cfg_location_copy(@1);

			ctx->current_conn_drop_options = opts;
		}
	  '{' conn_drop_options_items '}'
		{
			ctx->current_conn_drop_options = NULL;
		}
	;

standby_function_list_items:
	  %empty
	| standby_function_list_items STRING
		{
			od_cfg_string_list_append(
				ctx->diags,
				&ctx->model->query_parsing.standby_function_list,
				$2);
			$2 = NULL;
		}
	;

conn_drop_options_keyword:
	  CONN_DROP_OPTIONS
	| ONLINE_RESTART_DROP_OPTIONS
	;

conn_drop_options_items:
	  %empty
	| conn_drop_options_items conn_drop_options_item
	;

conn_drop_options_item:
	  DROP_ENABLED bool_value
		{
			od_cfg_set_bool(ctx->diags,
							&ctx->current_conn_drop_options->drop_enabled,
							$2,
							@1,
							"drop_enabled");
		}
	| RATE int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
									&ctx->current_conn_drop_options->rate,
									$2,
									1, INT_MAX,
									@1,
									"rate");
		}
	| INTERVAL_MS time_value
		{
			od_cfg_set_time_u64_ms(ctx->diags,
									&ctx->current_conn_drop_options->interval_ms,
									&$2, 1, 1, INT_MAX,
									@1,
									"interval_ms");
		}
	;

shared_pool_items:
	  %empty
	| shared_pool_items shared_pool_item
	;

shared_pool_item:
	  POOL_SIZE int_value
		{
			od_cfg_set_int_range_from_i64(ctx->diags,
									&ctx->current_shared_pool->pool_size,
									$2,
									0, INT_MAX,
									@1,
									"pool_size");
		}
	;

bool_value:
	  YES { $$ = 1; }
	| NO  { $$ = 0; }
	| NUMBER
		{
			if ($1 != 0 && $1 != 1) {
				od_cfg_diag_error(ctx->diags, @1,
						  "invalid boolean value %lld: expected 0 or 1",
						  (long long)$1);
				YYERROR;
			}

			$$ = (int)$1;
		}
	| STRING
		{
			int v = od_cfg_bool_from_str(ctx->diags, @1, $1);
			od_free($1);
			$1 = NULL;
			if (v < 0) {
				YYERROR;
			}

			$$ = v;
		}
	| IDENT
		{
			int v = od_cfg_bool_from_str(ctx->diags, @1, $1);
			od_free($1);
			$1 = NULL;
			if (v < 0) {
				YYERROR;
			}

			$$ = v;
		}
	;

string_value:
	STRING { $$ = $1; $1 = NULL; }
	;

int_value:
	NUMBER { $$ = $1; }
	;

size_value:
	SIZE_NUMBER { $$ = $1; }
	| NUMBER    { $$ = $1; }
	;

/*
 * time_value — a value for a time-valued option, in PostgreSQL GUC style
 * (see guc.c parse_int and the duration.h header comment).
 *
 * A bare NUMBER/REAL keeps its literal value; the grammar action scales it
 * with the per-rule bare unit via od_cfg_set_time_*_ms(), so every option
 * keeps its historic base unit for unitless values.  A DURATION token
 * ("500ms") or a number+unit pair with whitespace ("30 min") carries an
 * explicit unit and is already converted to milliseconds by
 * od_duration_parse_ms().
 */
time_value:
	STRING
		{
			const char *hint = NULL;
			if (!od_duration_parse_value($1, &$$, &hint)) {
				od_cfg_diag_error_with_hint(ctx->diags, @1, hint,
							    "invalid duration value '%s'", $1);
				od_free($1);
				$1 = NULL;
				YYERROR;
			}
			od_free($1);
			$1 = NULL;
		}
	| NUMBER
		{
			$$.has_unit = 0;
			$$.is_real = 0;
			$$.bare = $1;
			$$.real = 0;
			$$.ms = 0;
		}
	| REAL
		{
			$$.has_unit = 0;
			$$.is_real = 1;
			$$.bare = 0;
			$$.real = $1;
			$$.ms = 0;
		}
	| DURATION
		{
			$$.has_unit = 1;
			$$.is_real = 0;
			$$.bare = 0;
			$$.real = 0;
			$$.ms = $1;
		}
	| NUMBER IDENT
		{
			char buf[64];

			snprintf(buf, sizeof(buf), "%lld %s",
				 (long long)$1, $2);

			const char *hint = NULL;
			if (!od_duration_parse_ms(buf, &$$.ms, &hint)) {
				if (hint != NULL) {
					od_cfg_diag_error_with_hint(
						ctx->diags, @1, hint,
						"invalid duration value '%s'",
						buf);
				} else {
					od_cfg_diag_error(
						ctx->diags, @1,
						"invalid duration value '%s'",
						buf);
				}
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			$$.has_unit = 1;
			$$.is_real = 0;
			$$.bare = 0;
			$$.real = 0;
			od_free($2);
		}
	| REAL IDENT
		{
			char buf[64];

			snprintf(buf, sizeof(buf), "%.17g %s", $1, $2);

			const char *hint = NULL;
			if (!od_duration_parse_ms(buf, &$$.ms, &hint)) {
				if (hint != NULL) {
					od_cfg_diag_error_with_hint(
						ctx->diags, @1, hint,
						"invalid duration value '%s'",
						buf);
				} else {
					od_cfg_diag_error(
						ctx->diags, @1,
						"invalid duration value '%s'",
						buf);
				}
				od_free($2);
				$2 = NULL;
				YYERROR;
			}

			$$.has_unit = 1;
			$$.is_real = 0;
			$$.bare = 0;
			$$.real = 0;
			od_free($2);
		}
	;

%%
