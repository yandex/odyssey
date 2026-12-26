/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <odyssey.h>

#include <regex.h>

#include <machinarium/io_method.h>
#include <machinarium/file.h>
#include <machinarium/io.h>
#include <machinarium/memory.h>

#include <cfg/convert.h>
#include <od_memory.h>
#include <duration.h>
#include <util.h>
#include <shared_pool.h>
#include <affinity.h>
#include <rules.h>
#include <hba_rule.h>
#include <tsa.h>
#include <global.h>
#include <cron.h>

#ifdef PROMHTTP_FOUND
#include <prom_metrics.h>
#endif

typedef struct {
	od_list_t spools;
	od_config_t *config;
	od_hba_rules_t *hba_rules;
	od_cfg_diag_list_t *diags;
	od_rules_t *rules;
	od_global_t *global;
	regex_t rfc952_hostname_regex;
} convert_ctx_t;

#define COPY_STR(field, out, diags)                                     \
	do {                                                            \
		if ((field).seen.is_set) {                              \
			out = od_strdup((field).value);                 \
			if (out == NULL) {                              \
				od_cfg_diag_error(                      \
					diags, (field).seen.location,   \
					"can't allocate string value"); \
				goto error;                             \
			}                                               \
		}                                                       \
	} while (0)

#define COPY_INT(field, out)                 \
	do {                                 \
		if ((field).seen.is_set) {   \
			out = (field).value; \
		}                            \
	} while (0)

#define COPY_BOOL(field, out)                \
	do {                                 \
		if ((field).seen.is_set) {   \
			out = (field).value; \
		}                            \
	} while (0)

#define COPY_U64(field, out)                 \
	do {                                 \
		if ((field).seen.is_set) {   \
			out = (field).value; \
		}                            \
	} while (0)

#define COPY_I64(field, out)                 \
	do {                                 \
		if ((field).seen.is_set) {   \
			out = (field).value; \
		}                            \
	} while (0)

/*
 * Convert a millisecond duration to whole seconds for options whose
 * runtime granularity is one second (cron ticks, TCP socket options,
 * replication lag comparisons), rounding half-to-even like PostgreSQL
 * rounds a GUC value to its base unit.
 */
static inline int od_cfg_ms_to_sec(od_cfg_diag_list_t *diags,
				   od_cfg_location_t location, const char *name,
				   int64_t ms)
{
	int64_t sec = (int64_t)rint((double)ms / 1000.0);

	if (ms > 0 && sec == 0) {
		od_cfg_diag_warning(
			diags, location,
			"%s: %lld ms rounds down to 0 seconds, the option is treated as disabled",
			name, (long long)ms);
	} else if (ms > 0 && (ms % 1000) != 0) {
		od_cfg_diag_warning(
			diags, location,
			"%s: %lld ms is not a whole number of seconds, rounding to %lld s",
			name, (long long)ms, (long long)sec);
	}

	return (int)sec;
}

static int parse_tsa(const char *s, od_target_session_attrs_t *out)
{
	if (strcmp(s, "read-write") == 0) {
		*out = OD_TARGET_SESSION_ATTRS_RW;
		return 0;
	} else if (strcmp(s, "any") == 0) {
		*out = OD_TARGET_SESSION_ATTRS_ANY;
		return 0;
	} else if (strcmp(s, "prefer-standby") == 0) {
		*out = OD_TARGET_SESSION_ATTRS_PREFER_STANDBY;
		return 0;
	} else if (strcmp(s, "read-only") == 0) {
		*out = OD_TARGET_SESSION_ATTRS_RO;
		return 0;
	}

	return 1;
}

#define COPY_TSA(field, out, diags)                                                   \
	do {                                                                          \
		if ((field).seen.is_set) {                                            \
			int rc = parse_tsa((field).value, &out);                      \
			if (rc) {                                                     \
				od_cfg_diag_error(                                    \
					diags, (field).seen.location,                 \
					"can't parse target session attrs from '%s'", \
					(field).value);                               \
				goto error;                                           \
			}                                                             \
		}                                                                     \
	} while (0)

static int convert_balancing(const od_cfg_balancing_t *cfg,
			     od_storage_balancing_t *out,
			     od_cfg_diag_list_t *diags)
{
	od_storage_balancing_init(out);

	if (!cfg->seen.is_set) {
		return 0;
	}

	if (cfg->method.seen.is_set) {
		int mlen = (int)strlen(cfg->method.name);
		od_balancing_method_t method =
			od_balancing_method_from_str(cfg->method.name, mlen);
		if (method == OD_BALANCING_METHOD_UNDEF) {
			od_cfg_diag_error(diags, cfg->method.seen.location,
					  "unexpected balancing method '%s'",
					  cfg->method.name);
			return -1;
		}

		if (method != OD_BALANCING_METHOD_ROUNDROBIN &&
		    method != OD_BALANCING_METHOD_LEASTCONN) {
			od_cfg_diag_error(
				diags, cfg->method.seen.location,
				"not implemented balancing method '%s'",
				cfg->method.name);
			return -1;
		}

		out->method.type = method;
		COPY_BOOL(cfg->method.az_aware, out->method.az_aware);
	}

	COPY_BOOL(cfg->show_notice_messages, out->debug_notice);
	return 0;
}

static inline void ldap_not_supported(od_cfg_diag_list_t *diags,
				      od_cfg_location_t location)
	__attribute__((unused));

static inline void ldap_not_supported(od_cfg_diag_list_t *diags,
				      od_cfg_location_t location)
{
	od_cfg_diag_error(diags, location,
			  "LDAP is not supported by this build");
}

#define CHECK_LDAP_NOT_SET(field, diags)                                    \
	do {                                                                \
		if ((field).seen.is_set) {                                  \
			ldap_not_supported((diags), (field).seen.location); \
			goto error;                                         \
		}                                                           \
	} while (0)

static od_rule_conn_type_t convert_conn_type(od_cfg_conn_type_t type)
{
	switch (type) {
	case OD_CFG_CONN_TYPE_LOCAL:
		return OD_RULE_CONN_TYPE_LOCAL;
	case OD_CFG_CONN_TYPE_HOST:
		return OD_RULE_CONN_TYPE_HOST;
	case OD_CFG_CONN_TYPE_HOSTSSL:
		return OD_RULE_CONN_TYPE_HOSTSSL;
	case OD_CFG_CONN_TYPE_HOSTNOSSL:
		return OD_RULE_CONN_TYPE_HOSTNOSSL;
	case OD_CFG_CONN_TYPE_DEFAULT:
	default:
		return OD_RULE_CONN_TYPE_DEFAULT;
	}
}

static int parse_hba_names(const char *path, int line_no, const char *token,
			   od_hba_rule_name_t *name, bool is_db,
			   od_cfg_diag_list_t *diags, od_cfg_location_t loc)
{
	/* token may be a comma-separated list: db1,db2 or a keyword */
	char *copy = od_strdup(token);
	if (copy == NULL) {
		od_cfg_diag_error(diags, loc, "%s:%d: out of memory", path,
				  line_no);
		return -1;
	}

	char *save = NULL;
	char *item = strtok_r(copy, ",", &save);
	while (item != NULL) {
		if (strcmp(item, "all") == 0) {
			name->flags |= OD_HBA_NAME_ALL;
		} else if (is_db && strcmp(item, "sameuser") == 0) {
			name->flags |= OD_HBA_NAME_SAMEUSER;
		} else {
			od_hba_rule_name_item_t *ni =
				od_hba_rule_name_item_add(name);
			if (ni == NULL) {
				od_free(copy);
				od_cfg_diag_error(diags, loc,
						  "%s:%d: out of memory", path,
						  line_no);
				return -1;
			}
			ni->value = od_strdup(item);
			if (ni->value == NULL) {
				od_free(copy);
				od_cfg_diag_error(diags, loc,
						  "%s:%d: out of memory", path,
						  line_no);
				return -1;
			}
		}
		item = strtok_r(NULL, ",", &save);
	}

	od_free(copy);
	return 0;
}

static int parse_hba_file(const char *path, od_hba_rules_t *hba_rules,
			  od_cfg_diag_list_t *diags, od_cfg_location_t loc)
{
	char *buf;
	size_t buf_size;
	if (mm_file_read_all(path, &buf, &buf_size) != 0) {
		od_cfg_diag_error(diags, loc, "can't open hba_file '%s': %s",
				  path, strerror(errno));
		return -1;
	}

	int line_no = 0;
	int rc = 0;

	char *cursor = buf;
	char *line;
	while ((line = od_next_line(&cursor)) != NULL) {
		line_no++;

		/* strip trailing newline / comment */
		char *comment = strchr(line, '#');
		if (comment) {
			*comment = '\0';
		}

		/* tokenise by whitespace */
		char *save = NULL;
		char *tok[6];
		int ntok = 0;
		char *t = strtok_r(line, " \t\r\n", &save);
		while (t != NULL && ntok < 6) {
			tok[ntok++] = t;
			t = strtok_r(NULL, " \t\r\n", &save);
		}

		if (ntok == 0) {
			continue; /* blank / comment line */
		}

		od_cfg_location_t rule_loc = od_cfg_location_empty(path);
		rule_loc.first_line = line_no;
		rule_loc.last_line = line_no;

		od_hba_rule_t *rule = od_hba_rule_create();
		if (rule == NULL) {
			od_cfg_diag_error(diags, rule_loc,
					  "%s:%d: out of memory", path,
					  line_no);
			rc = -1;
			break;
		}

		/* field 0: connection type */
		const char *conn_str = tok[0];
		if (strcmp(conn_str, "local") == 0) {
			rule->connection_type = OD_CONFIG_HBA_LOCAL;
		} else if (strcmp(conn_str, "host") == 0) {
			rule->connection_type = OD_CONFIG_HBA_HOST;
		} else if (strcmp(conn_str, "hostssl") == 0) {
			rule->connection_type = OD_CONFIG_HBA_HOSTSSL;
		} else if (strcmp(conn_str, "hostnossl") == 0) {
			rule->connection_type = OD_CONFIG_HBA_HOSTNOSSL;
		} else {
			od_cfg_diag_error(diags, rule_loc,
					  "%s:%d: unknown connection type '%s'",
					  path, line_no, conn_str);
			od_hba_rule_free(rule);
			rc = -1;
			break;
		}

		int is_local = (rule->connection_type == OD_CONFIG_HBA_LOCAL);
		/* local: conn db user auth   => 4 tokens
		 * host:  conn db user addr   auth  => 5 tokens (CIDR)
		 *        conn db user addr   mask auth => 6 tokens (separate mask) */
		int min_tok = is_local ? 4 : 5;
		if (ntok < min_tok) {
			od_cfg_diag_error(
				diags, rule_loc,
				"%s:%d: too few fields (got %d, expected at least %d)",
				path, line_no, ntok, min_tok);
			od_hba_rule_free(rule);
			rc = -1;
			break;
		}

		/* field 1: database */
		if (parse_hba_names(path, line_no, tok[1], &rule->database,
				    true, diags, rule_loc) != 0) {
			od_hba_rule_free(rule);
			rc = -1;
			break;
		}

		/* field 2: user */
		if (parse_hba_names(path, line_no, tok[2], &rule->user, false,
				    diags, rule_loc) != 0) {
			od_hba_rule_free(rule);
			rc = -1;
			break;
		}

		const char *auth_str;

		if (!is_local) {
			/* field 3: address (possibly addr/prefix) */
			char *addr_tok = od_strdup(tok[3]);
			if (addr_tok == NULL) {
				od_cfg_diag_error(diags, rule_loc,
						  "%s:%d: out of memory", path,
						  line_no);
				od_hba_rule_free(rule);
				rc = -1;
				break;
			}

			char *slash = strchr(addr_tok, '/');
			if (slash) {
				/* CIDR notation: addr/prefix */
				*slash++ = '\0';
				if (od_address_read(&rule->address_range.addr,
						    addr_tok) != 0) {
					od_cfg_diag_error(
						diags, rule_loc,
						"%s:%d: invalid IP address '%s'",
						path, line_no, addr_tok);
					od_free(addr_tok);
					od_hba_rule_free(rule);
					rc = -1;
					break;
				}
				if (od_address_range_read_prefix(
					    &rule->address_range, slash) ==
				    -1) {
					od_cfg_diag_error(
						diags, rule_loc,
						"%s:%d: invalid prefix length '%s'",
						path, line_no, slash);
					od_free(addr_tok);
					od_hba_rule_free(rule);
					rc = -1;
					break;
				}
				od_free(addr_tok);
				/* field 4: auth method */
				auth_str = tok[4];
			} else {
				/* separate address + mask: field 3 = addr, field 4 = mask, field 5 = auth */
				if (od_address_read(&rule->address_range.addr,
						    addr_tok) != 0) {
					od_cfg_diag_error(
						diags, rule_loc,
						"%s:%d: invalid IP address '%s'",
						path, line_no, addr_tok);
					od_free(addr_tok);
					od_hba_rule_free(rule);
					rc = -1;
					break;
				}
				od_free(addr_tok);
				if (ntok < 6) {
					od_cfg_diag_error(
						diags, rule_loc,
						"%s:%d: expected network mask and auth method",
						path, line_no);
					od_hba_rule_free(rule);
					rc = -1;
					break;
				}
				if (od_address_read(&rule->address_range.mask,
						    tok[4]) != 0) {
					od_cfg_diag_error(
						diags, rule_loc,
						"%s:%d: invalid network mask '%s'",
						path, line_no, tok[4]);
					od_hba_rule_free(rule);
					rc = -1;
					break;
				}
				auth_str = tok[5];
			}
		} else {
			auth_str = tok[3];
		}

		/* auth method */
		if (strcmp(auth_str, "allow") == 0 ||
		    strcmp(auth_str, "trust") == 0) {
			rule->auth_method = OD_CONFIG_HBA_ALLOW;
		} else if (strcmp(auth_str, "deny") == 0 ||
			   strcmp(auth_str, "reject") == 0) {
			rule->auth_method = OD_CONFIG_HBA_DENY;
		} else {
			od_cfg_diag_error(
				diags, rule_loc,
				"%s:%d: unknown auth method '%s' "
				"(only allow/trust/deny/reject supported)",
				path, line_no, auth_str);
			od_hba_rule_free(rule);
			rc = -1;
			break;
		}

		od_hba_rules_add(hba_rules, rule);
	}

	mm_free(buf);
	return rc;
}

static int import_hba(const od_cfg_string_field_t *hba_file,
		      od_config_t *config, od_hba_rules_t *hba_rules,
		      od_cfg_diag_list_t *diags)
{
	(void)config;
	return parse_hba_file(hba_file->value, hba_rules, diags,
			      hba_file->seen.location);
}

int convert_global(const od_cfg_global_t *cfg, od_config_t *config,
		   od_global_t *global, od_hba_rules_t *hba_rules,
		   od_cfg_diag_list_t *diags)
{
	COPY_BOOL(cfg->daemonize, config->daemonize);
	COPY_BOOL(cfg->sequential_routing, config->sequential_routing);
	COPY_BOOL(cfg->enable_online_restart,
		  config->enable_online_restart_feature);
	COPY_BOOL(cfg->virtual_processing, config->virtual_processing);
	COPY_BOOL(cfg->virtual_transaction, config->virtual_transaction);
	COPY_BOOL(cfg->bindwith_reuseport, config->bindwith_reuseport);
	COPY_BOOL(cfg->enable_host_watcher, config->host_watcher_enabled);
	COPY_BOOL(cfg->log_debug, config->log_debug);
	COPY_INT(cfg->log_debug_sampling, config->log_debug_sampling);
	COPY_BOOL(cfg->log_to_stdout, config->log_to_stdout);
	COPY_BOOL(cfg->log_config, config->log_config);
	COPY_BOOL(cfg->log_session, config->log_session);
	COPY_BOOL(cfg->log_query, config->log_query);
	COPY_INT(cfg->log_query_sampling, config->log_query_sampling);
	COPY_BOOL(cfg->log_stats, config->log_stats);
	COPY_BOOL(cfg->log_async, config->log_async);
	COPY_BOOL(cfg->log_syslog, config->log_syslog);
	COPY_BOOL(cfg->smart_search_path_enquoting,
		  config->smart_search_path_enquoting);
	COPY_BOOL(cfg->nodelay, config->nodelay);
	COPY_BOOL(cfg->disable_nolinger, config->disable_nolinger);
	COPY_BOOL(cfg->log_general_stats_prom, config->log_general_stats_prom);
	COPY_BOOL(cfg->log_route_stats_prom, config->log_route_stats_prom);
	if (cfg->replication_proxy.seen.is_set) {
		/*
		 * 'replication_proxy' is a shorthand alias: it enables (or
		 * disables) both proxy kinds at once.  The more specific
		 * replication_proxy_phys/replication_proxy_logic options,
		 * when set explicitly, override the alias below.
		 */
		config->replication_proxy_phys = cfg->replication_proxy.value;
		config->replication_proxy_logic = cfg->replication_proxy.value;
	}
	COPY_BOOL(cfg->replication_proxy_phys, config->replication_proxy_phys);
	COPY_BOOL(cfg->replication_proxy_logic,
		  config->replication_proxy_logic);
	COPY_BOOL(cfg->ignore_cancel, config->ignore_cancel);

	COPY_INT(cfg->priority, config->priority);
	COPY_U64(cfg->graceful_shutdown_timeout_ms,
		 config->graceful_shutdown_timeout_ms);
	COPY_INT(cfg->log_queue_depth, config->log_queue_depth);
	if (cfg->stats_interval_ms.seen.is_set) {
		config->stats_interval =
			od_cfg_ms_to_sec(diags,
					 cfg->stats_interval_ms.seen.location,
					 "stats_interval",
					 (int64_t)cfg->stats_interval_ms.value);
	}
	COPY_INT(cfg->client_max, config->client_max);
	if (config->client_max > 0) {
		config->client_max_set = 1;
	}
	COPY_INT(cfg->client_max_routing, config->client_max_routing);
	COPY_INT(cfg->accept_rate_limit, config->accept_rate_limit);
	COPY_U64(cfg->server_login_retry_ms, config->server_login_retry_ms);
	COPY_INT(cfg->io_uring_queue_depth, config->io_uring_queue_depth);
	COPY_INT(cfg->readahead, config->readahead);
	COPY_INT(cfg->writebuf, config->writebuf);
	if (cfg->keepalive_ms.seen.is_set) {
		config->keepalive =
			od_cfg_ms_to_sec(diags, cfg->keepalive_ms.seen.location,
					 "keepalive",
					 (int64_t)cfg->keepalive_ms.value);
	}
	if (cfg->keepalive_keep_interval_ms.seen.is_set) {
		config->keepalive_keep_interval = od_cfg_ms_to_sec(
			diags, cfg->keepalive_keep_interval_ms.seen.location,
			"keepalive_keep_interval",
			(int64_t)cfg->keepalive_keep_interval_ms.value);
	}
	COPY_INT(cfg->keepalive_probes, config->keepalive_probes);
	COPY_I64(cfg->keepalive_usr_timeout_ms,
		 config->keepalive_usr_timeout_ms);
	COPY_INT(cfg->max_sigterms_to_die, config->max_sigterms_to_die);
	COPY_U64(cfg->backend_connect_timeout_ms,
		 config->backend_connect_timeout_ms);
	COPY_U64(cfg->cancel_timeout_ms, config->cancel_timeout_ms);
	COPY_I64(cfg->cancel_queue_timeout_ms, config->cancel_queue_timeout_ms);
	COPY_INT(cfg->cancel_max_inflight, config->cancel_max_inflight);
	COPY_INT(cfg->cancel_rate_limit, config->cancel_rate_limit);
	COPY_INT(cfg->resolvers, config->resolvers);
	COPY_INT(cfg->dns_cache_ttl_ms, config->dns_cache_ttl_ms);
	COPY_INT(cfg->cache_msg_gc_size, config->cache_msg_gc_size);
	COPY_INT(cfg->cache_msg_gc_count, config->cache_msg_gc_count);
	COPY_INT(cfg->cache_coroutine, config->cache_coroutine);
	COPY_INT(cfg->coroutine_stack_size, config->coroutine_stack_size);
	if (config->coroutine_stack_size < 16) {
		od_cfg_diag_warning(
			diags, cfg->coroutine_stack_size.seen.location,
			"coroutine_stack_size %d is below the recommended minimum of 16 pages (%d KB); "
			"values below 16 may cause stack overflows with TLS, LDAP, or config reload",
			config->coroutine_stack_size,
			config->coroutine_stack_size * 4);
	}
	COPY_INT(cfg->system_coroutine_stack_size,
		 config->system_coroutine_stack_size);
	COPY_U64(cfg->group_checker_interval_ms,
		 config->group_checker_interval_ms);
	COPY_INT(cfg->workers, config->workers);

	COPY_U64(cfg->auth_query_cache_ttl_ms, config->auth_query_cache_ttl_ms);
	COPY_U64(cfg->auth_query_cache_ttl_jitter_ms,
		 config->auth_query_cache_ttl_jitter_ms);
	COPY_U64(cfg->auth_query_cache_error_retry_ms,
		 config->auth_query_cache_error_retry_ms);
	COPY_BOOL(cfg->auth_query_cache_stale_on_error,
		  config->auth_query_cache_stale_on_error);
	COPY_U64(cfg->auth_query_timeout_ms, config->auth_query_timeout_ms);

	if (config->keepalive_usr_timeout_ms < 0) {
		/* the advice is returned in milliseconds (TCP_USER_TIMEOUT) */
		config->keepalive_usr_timeout_ms =
			mm_io_advice_keepalive_usr_timeout(
				config->keepalive,
				config->keepalive_keep_interval,
				config->keepalive_probes);
	}

	if (!config->client_max_routing) {
		config->client_max_routing = config->workers * 64;
	}

	if (cfg->promhttp_server_port.seen.is_set) {
#ifdef PROMHTTP_FOUND
		/* Config checks have no cron and must not change live metrics. */
		if (global->cron != NULL &&
		    od_prom_set_port(cfg->promhttp_server_port.value,
				     global->cron->metrics) != OK_RESPONSE) {
			od_cfg_diag_error(
				diags, cfg->promhttp_server_port.seen.location,
				"can't set prom http server port %d",
				cfg->promhttp_server_port.value);
			return -1;
		}
#else
		(void)global;
		od_cfg_diag_error(
			diags, cfg->promhttp_server_port.seen.location,
			"can't set prom http server port: current build does not support PROMHTTP");
		return -1;
#endif
	}

	COPY_STR(cfg->pid_file, config->pid_file, diags);
	COPY_STR(cfg->unix_socket_dir, config->unix_socket_dir, diags);
	COPY_STR(cfg->unix_socket_mode, config->unix_socket_mode, diags);
	COPY_STR(cfg->locks_dir, config->locks_dir, diags);
	COPY_STR(cfg->external_auth_socket_path,
		 config->external_auth_socket_path, diags);
	COPY_STR(cfg->log_file, config->log_file, diags);
	COPY_STR(cfg->log_format, config->log_format, diags);
	COPY_STR(cfg->log_syslog_ident, config->log_syslog_ident, diags);
	COPY_STR(cfg->log_syslog_facility, config->log_syslog_facility, diags);

	if (cfg->io_method.seen.is_set) {
		char available[64];
		mm_io_method_t method =
			mm_io_method_parse(cfg->io_method.value);

		if (method == MM_IO_METHOD_UNDEF) {
			mm_io_method_available_names(available,
						     sizeof(available));
			od_cfg_diag_error(
				diags, cfg->io_method.seen.location,
				"invalid io_method '%s' (available: %s)",
				cfg->io_method.value, available);
			return -1;
		}
		config->io_method = method;
	}

	if (cfg->availability_zone.seen.is_set) {
		const char *val = cfg->availability_zone.value;
		size_t len = strlen(val);
		if (len > OD_MAX_AVAILABILITY_ZONE_LENGTH - 1) {
			od_cfg_diag_error(
				diags, cfg->availability_zone.seen.location,
				"availability_zone string is too large (%lu, but max is %u)",
				len, OD_MAX_AVAILABILITY_ZONE_LENGTH - 1);
			return -1;
		}
		strcpy(config->availability_zone, val);
	}

	if (cfg->cpu_affinity.seen.is_set) {
		config->cpu_affinity = od_malloc(sizeof(od_affinity_config_t));
		if (config->cpu_affinity == NULL) {
			od_cfg_diag_error(diags,
					  cfg->cpu_affinity.seen.location,
					  "can't allocate cpu_affinity");
			return -1;
		}
		od_affinity_config_init(config->cpu_affinity);

		char buf[256];
		int rc = od_affinity_config_parse(
			cfg->cpu_affinity.value,
			strlen(cfg->cpu_affinity.value), config->cpu_affinity,
			buf, sizeof(buf));
		if (rc != 0) {
			od_cfg_diag_error(diags,
					  cfg->cpu_affinity.seen.location,
					  "can't parse cpu_affinity: %s", buf);
			return -1;
		}
	}

	if (cfg->hba_file.seen.is_set) {
		COPY_STR(cfg->hba_file, config->hba_file, diags);
		int rc = import_hba(&cfg->hba_file, config, hba_rules, diags);
		if (rc != 0) {
			return rc;
		}
	}

	if (cfg->cancel_max_inflight.seen.is_set &&
	    cfg->cancel_rate_limit.seen.is_set) {
		od_cfg_diag_error(
			diags, cfg->cancel_rate_limit.seen.location,
			"can't set cancel_max_inflight and cancel_rate_limit simultaneously");
		return -1;
	}

	return 0;

error:
	return -1;
}

static int parse_quantiles(od_cfg_diag_list_t *diags,
			   const od_cfg_string_field_t *field,
			   double **quantiles, int *count)
{
	int comma_cnt = 1;
	const char *c = field->value;
	while (*c) {
		if (*c == ',') {
			comma_cnt++;
		}
		c++;
	}
	*quantiles = od_malloc(sizeof(double) * comma_cnt);
	if (*quantiles == NULL) {
		od_cfg_diag_error(diags, field->seen.location,
				  "can't allocate quantiles");
		return -1;
	}
	double *array = *quantiles;
	*count = 0;
	c = field->value;
	while (*c) {
		int length = sscanf(c, "%lf", array + *count);
		if (length != 1 || array[*count] > 1 || array[*count] < 0) {
			od_cfg_diag_error(diags, field->seen.location,
					  "can't parse quantiles from '%s'",
					  field->value);
			od_free(*quantiles);
			return -1;
		}
		*count += 1;
		while (*c != '\0' && *c != ',') {
			c++;
		}
		if (*c == '\0') {
			break;
		}
		c++;
	}

	return 0;
}

static int convert_rule_settings(const od_cfg_route_t *cfg, od_list_t *spools,
				 od_rules_t *rules, od_rule_t *rule,
				 od_cfg_diag_list_t *diags)
{
	(void)rules;

#ifdef LDAP_FOUND
	od_ldap_storage_credentials_t *lsc = NULL;
#endif

	COPY_STR(cfg->authentication, rule->auth, diags);

	for (size_t i = 0; i < cfg->auth_common_names_count; ++i) {
		od_cfg_rule_auth_common_name_t *name =
			cfg->auth_common_names[i];
		if (name->is_default) {
			rule->auth_common_name_default = 1;
			continue;
		}

		od_rule_auth_t *auth = od_rules_auth_add(rule);
		if (auth == NULL) {
			od_cfg_diag_error(diags, name->location,
					  "can't allocate rule auth");
			goto error;
		}

		auth->common_name = od_strdup(name->name);
		if (auth->common_name == NULL) {
			od_cfg_diag_error(diags, name->location,
					  "can't allocate name");
			goto error;
		}
	}

	for (size_t i = 0; i < cfg->auth_spiffe_ids_count; ++i) {
		od_cfg_rule_auth_spiffe_id_t *sid = cfg->auth_spiffe_ids[i];
		if (!od_rules_spiffe_id_valid(sid->name)) {
			od_cfg_diag_error(diags, sid->name_location,
					  "'%s' is not a valid SPIFFE ID",
					  sid->name);
			goto error;
		}
		for (size_t j = 0; j < i; ++j) {
			if (strcmp(cfg->auth_spiffe_ids[j]->name, sid->name) ==
			    0) {
				od_cfg_diag_error(
					diags, sid->name_location,
					"duplicate auth_spiffe_id '%s'",
					sid->name);
				goto error;
			}
		}
	}

	if (cfg->auth_spiffe_ids_count > 0) {
		if (cfg->authentication.seen.is_set &&
		    strcmp(cfg->authentication.value, "cert") != 0) {
			od_cfg_diag_error(
				diags, cfg->auth_spiffe_ids[0]->location,
				"auth_spiffe_id is only supported with authentication \"cert\"");
			goto error;
		}
		if (cfg->auth_common_names_count > 0) {
			od_cfg_diag_error(
				diags, cfg->auth_spiffe_ids[0]->location,
				"auth_spiffe_id and auth_common_name cannot be specified together");
			goto error;
		}
	}

	for (size_t i = 0; i < cfg->auth_spiffe_ids_count; ++i) {
		od_cfg_rule_auth_spiffe_id_t *sid = cfg->auth_spiffe_ids[i];

		od_rule_auth_spiffe_id_t *auth =
			od_rules_auth_spiffe_id_add(rule);
		if (auth == NULL) {
			od_cfg_diag_error(diags, sid->location,
					  "can't allocate rule auth");
			goto error;
		}

		auth->spiffe_id = od_strdup(sid->name);
		if (auth->spiffe_id == NULL) {
			od_cfg_diag_error(diags, sid->location,
					  "can't allocate spiffe id");
			goto error;
		}
	}

	COPY_STR(cfg->auth_module, rule->auth_module, diags);
	COPY_BOOL(cfg->enable_mdb_iamproxy_auth,
		  rule->enable_mdb_iamproxy_auth);
	COPY_STR(cfg->mdb_iamproxy_socket_path, rule->mdb_iamproxy_socket_path,
		 diags);
#ifdef PAM_FOUND
	COPY_STR(cfg->auth_pam_service, rule->auth_pam_service, diags);
#else
	if (cfg->auth_pam_service.seen.is_set) {
		od_cfg_diag_error(diags, cfg->auth_pam_service.seen.location,
				  "PAM is not supported by this build");
		goto error;
	}
#endif
	COPY_TSA(cfg->target_session_attrs, rule->target_session_attrs, diags);
	COPY_BOOL(cfg->auto_route_ro_on_standby,
		  rule->auto_route_ro_on_standby);
	if (cfg->target_session_attrs.seen.is_set &&
	    cfg->auto_route_ro_on_standby.seen.is_set) {
		od_cfg_diag_error(
			diags, cfg->auto_route_ro_on_standby.seen.location,
			"target_session_attrs and auto_route_ro_on_standby cannot be specified together");
		goto error;
	}
	COPY_STR(cfg->auth_query, rule->auth_query, diags);
	COPY_STR(cfg->auth_query_db, rule->auth_query_db, diags);
	COPY_STR(cfg->auth_query_user, rule->auth_query_user, diags);
	COPY_BOOL(cfg->password_passthrough, rule->enable_password_passthrough);
	COPY_STR(cfg->password, rule->password, diags);
	if (rule->password != NULL) {
		rule->password_len = strlen(rule->password);
	}
	COPY_STR(cfg->password_pgpass, rule->password_pgpass, diags);

	if (cfg->role.seen.is_set) {
		if (strcmp(cfg->role.value, "admin") == 0) {
			rule->user_role = OD_RULE_ROLE_ADMIN;
		} else if (strcmp(cfg->role.value, "stat") == 0) {
			rule->user_role = OD_RULE_ROLE_STAT;
		} else if (strcmp(cfg->role.value, "notallow") == 0) {
			rule->user_role = OD_RULE_ROLE_NOTALLOW;
		} else {
			od_cfg_diag_error(diags, cfg->role.seen.location,
					  "role type '%s' is unknown",
					  cfg->role.value);
			goto error;
		}
	}

	COPY_INT(cfg->client_max, rule->client_max);
	if (rule->client_max > 0) {
		rule->client_max_set = 1;
	}
	COPY_BOOL(cfg->client_fwd_error, rule->client_fwd_error);
	COPY_BOOL(cfg->client_show_id, rule->client_show_id);
	COPY_BOOL(cfg->reserve_session_server_connection,
		  rule->reserve_session_server_connection);
	if (cfg->quantiles.seen.is_set) {
		int rc = parse_quantiles(diags, &cfg->quantiles,
					 &rule->quantiles,
					 &rule->quantiles_count);
		if (rc != 0) {
			goto error;
		}
	}
	COPY_BOOL(cfg->application_name_add_host,
		  rule->application_name_add_host);
	COPY_BOOL(cfg->server_drop_on_backend_plan_error,
		  rule->server_drop_on_cached_plan_error);
	COPY_BOOL(cfg->server_drop_on_oom, rule->server_drop_on_oom);
	if (cfg->server_lifetime_ms.seen.is_set) {
		rule->server_lifetime_us =
			cfg->server_lifetime_ms.value * 1000ULL;
	}

	/* ignore ldap_pool_* */
	/*
	 * route-level maintain_params, when set, overrides the global one;
	 * otherwise the global value (set in convert_global below) is the
	 * default -- but only for rules created from the config file,
	 * so stash the "explicitly set" marker in the rule
	 */
	if (cfg->maintain_params.seen.is_set) {
		rule->maintain_params = cfg->maintain_params.value;
		rule->maintain_params_set = 1;
	}
	COPY_STR(cfg->pool, rule->pool->pool_type_str, diags);
	COPY_STR(cfg->pool_routing, rule->pool->routing_type, diags);
	COPY_INT(cfg->min_pool_size, rule->pool->min_size);
	COPY_INT(cfg->pool_size, rule->pool->size);
	COPY_U64(cfg->pool_timeout_ms, rule->pool->timeout_ms);
	if (cfg->pool_ttl_ms.seen.is_set) {
		rule->pool->ttl =
			od_cfg_ms_to_sec(diags, cfg->pool_ttl_ms.seen.location,
					 "pool_ttl",
					 (int64_t)cfg->pool_ttl_ms.value);
	}
	COPY_BOOL(cfg->pool_discard, rule->pool->discard);
	COPY_BOOL(cfg->pool_smart_discard, rule->pool->smart_discard);
	COPY_STR(cfg->pool_discard_query, rule->pool->discard_query, diags);
	COPY_BOOL(cfg->pool_cancel, rule->pool->cancel);
	COPY_BOOL(cfg->pool_rollback, rule->pool->rollback);
	COPY_U64(cfg->pool_reset_timeout_ms, rule->pool->reset_timeout_ms);
	COPY_BOOL(cfg->pool_reserve_prepared_statement,
		  rule->pool->reserve_prepared_statement);
	COPY_INT(cfg->server_pstmt_cache_size,
		 rule->pool->server_pstmt_cache_size);
	COPY_BOOL(cfg->pool_pin_on_listen, rule->pool->pin_on_listen);
	COPY_BOOL(cfg->pool_attach_check, rule->pool->attach_check);
	COPY_BOOL(cfg->pool_acquire_fail_fast, rule->pool->acquire_fail_fast);
	COPY_I64(cfg->pool_notice_after_waiting_ms,
		 rule->pool->notice_after_waiting_ms);
	if (cfg->pool_client_idle_timeout_ms.seen.is_set) {
		rule->pool->client_idle_timeout =
			cfg->pool_client_idle_timeout_ms.value * 1000ULL;
	}
	if (cfg->pool_idle_in_transaction_timeout_ms.seen.is_set) {
		rule->pool->idle_in_transaction_timeout =
			cfg->pool_idle_in_transaction_timeout_ms.value *
			1000ULL;
	}

	if (cfg->shared_pool.seen.is_set) {
		od_list_t *i;
		od_list_foreach (spools, i) {
			od_shared_pool_t *sp =
				od_container_of(i, od_shared_pool_t, link);
			if (strcmp(cfg->shared_pool.value, sp->name) == 0) {
				rule->shared_pool = od_shared_pool_ref(sp);
				break;
			}
		}

		if (rule->shared_pool == NULL) {
			od_cfg_diag_error(diags, cfg->shared_pool.seen.location,
					  "unknown shared_pool \"%s\"",
					  cfg->shared_pool.value);
			goto error;
		}
	}

	COPY_STR(cfg->storage, rule->storage_name, diags);
	COPY_STR(cfg->storage_database, rule->storage_db, diags);
	COPY_STR(cfg->storage_user, rule->storage_user, diags);
	if (rule->storage_user != NULL) {
		rule->storage_user_len = strlen(rule->storage_user);
	}
	COPY_STR(cfg->storage_password, rule->storage_password, diags);
	if (rule->storage_password != NULL) {
		rule->storage_password_len = strlen(rule->storage_password);
	}
	COPY_BOOL(cfg->log_debug, rule->log_debug);
	COPY_INT(cfg->log_debug_sampling, rule->log_debug_sampling);
	if (cfg->log_debug_sampling.seen.is_set) {
		rule->log_debug_sampling_set = 1;
	}
	COPY_BOOL(cfg->log_query, rule->log_query);
	COPY_INT(cfg->log_query_sampling, rule->log_query_sampling);
	if (cfg->log_query_sampling.seen.is_set) {
		rule->log_query_sampling_set = 1;
	}
	if (cfg->keepalive_ms.seen.is_set) {
		rule->keepalive =
			od_cfg_ms_to_sec(diags, cfg->keepalive_ms.seen.location,
					 "keepalive",
					 (int64_t)cfg->keepalive_ms.value);
	}
	if (cfg->keepalive_keep_interval_ms.seen.is_set) {
		rule->keepalive_keep_interval = od_cfg_ms_to_sec(
			diags, cfg->keepalive_keep_interval_ms.seen.location,
			"keepalive_keep_interval",
			(int64_t)cfg->keepalive_keep_interval_ms.value);
	}
	COPY_INT(cfg->keepalive_probes, rule->keepalive_probes);
	if (cfg->keepalive_usr_timeout_ms.seen.is_set) {
		rule->keepalive_usr_timeout =
			(int)cfg->keepalive_usr_timeout_ms.value;
	}
#ifdef LDAP_FOUND
	COPY_STR(cfg->ldap_endpoint_name, rule->ldap_endpoint_name, diags);

	if (cfg->ldap_endpoint_name.seen.is_set) {
		od_ldap_endpoint_t *le = od_ldap_endpoint_find(
			&rules->ldap_endpoints, cfg->ldap_endpoint_name.value);
		if (le == NULL) {
			od_cfg_diag_error(diags,
					  cfg->ldap_endpoint_name.seen.location,
					  "LDAP endpoint \"%s\" is unknown",
					  cfg->ldap_endpoint_name.value);
			goto error;
		}
		rule->ldap_endpoint = od_ldap_endpoint_ref(le);
	}

	COPY_STR(cfg->ldap_storage_credentials_attr,
		 rule->ldap_storage_credentials_attr, diags);

#else
	CHECK_LDAP_NOT_SET(cfg->ldap_endpoint_name, diags);
	CHECK_LDAP_NOT_SET(cfg->ldap_endpoint_name, diags);
	CHECK_LDAP_NOT_SET(cfg->ldap_storage_credentials_attr, diags);
#endif

	for (size_t i = 0; i < cfg->ldap_storage_credentials_count; ++i) {
		od_cfg_ldap_storage_credentials_t *c =
			cfg->ldap_storage_credentials[i];

#ifdef LDAP_FOUND
		lsc = od_ldap_storage_credentials_alloc();
		if (lsc == NULL) {
			od_cfg_diag_error(diags, c->location,
					  "can't allocate LDAP storage cred");
			goto error;
		}

		lsc->name = od_strdup(c->name);
		if (lsc->name == NULL) {
			od_cfg_diag_error(
				diags, c->location,
				"can't allocate LDAP storage cred name");
			goto error;
		}

		if (strlen(lsc->name) == 0) {
			od_cfg_diag_error(
				diags, c->location,
				"empty LDAP storage credentials definition");
			goto error;
		}

		if (od_ldap_storage_credentials_find(
			    &rule->ldap_storage_creds_list, lsc->name) !=
		    NULL) {
			od_cfg_diag_error(
				diags, c->location,
				"redefinition of LDAP storage creds \"%s\"",
				lsc->name);
			goto error;
		}

		COPY_STR(c->ldap_storage_username, lsc->lsc_username, diags);
		COPY_STR(c->ldap_storage_password, lsc->lsc_password, diags);

		if (lsc->lsc_username == NULL ||
		    strlen(lsc->lsc_username) == 0) {
			od_cfg_diag_error(
				diags, c->location,
				"username in ldap_storage_credentials '%s' is not defined or is empty",
				lsc->name);
			goto error;
		}

		if (lsc->lsc_password == NULL ||
		    strlen(lsc->lsc_password) == 0) {
			od_cfg_diag_error(
				diags, c->location,
				"password in ldap_storage_credentials '%s' is not defined or is empty",
				lsc->name);
			goto error;
		}

		od_rule_ldap_storage_credentials_add(rule, lsc);
		od_ldap_storage_credentials_free(lsc);
		lsc = NULL;
#else
		ldap_not_supported(diags, c->location);
		goto error;
#endif
	}

#ifdef LDAP_FOUND
	if (rule->ldap_storage_credentials_attr != NULL) {
		if (rule->ldap_endpoint == NULL) {
			od_cfg_diag_error(
				diags,
				cfg->ldap_storage_credentials_attr.seen.location,
				"ldap endpoint is not set, but storage cred attrs is");
			goto error;
		}
	}
#endif

	if (cfg->catchup_timeout_ms.seen.is_set) {
		rule->catchup_timeout = od_cfg_ms_to_sec(
			diags, cfg->catchup_timeout_ms.seen.location,
			"catchup_timeout_ms",
			(int64_t)cfg->catchup_timeout_ms.value);
	}
	if (rule->catchup_timeout != 0) {
		/* TODO: remove catchup_checks */
		rule->catchup_checks = 1;
	}

	for (size_t i = 0; i < cfg->pgoptions.pairs_count; ++i) {
		od_cfg_string_kvp_t *kvp = cfg->pgoptions.pairs[i];
		kiwi_vars_update(&rule->vars, kvp->key, strlen(kvp->key) + 1,
				 kvp->value, strlen(kvp->value) + 1);
	}

	if (cfg->backend_startup_options.pairs_count > 0) {
		rule->backend_startup_vars_sz =
			cfg->backend_startup_options.pairs_count;
		rule->backend_startup_vars =
			od_calloc(rule->backend_startup_vars_sz,
				  sizeof(untyped_kiwi_var_t));
		if (rule->backend_startup_vars == NULL) {
			od_cfg_diag_error(
				diags, cfg->location,
				"can't allocate backend startup options");
			goto error;
		}

		for (size_t i = 0; i < cfg->backend_startup_options.pairs_count;
		     ++i) {
			untyped_kiwi_var_t *ptr =
				&rule->backend_startup_vars[i];

			ptr->name = od_strdup(
				cfg->backend_startup_options.pairs[i]->key);
			if (ptr->name == NULL) {
				od_cfg_diag_error(
					diags, cfg->location,
					"can't allocate backend startup options");
				goto error;
			}
			ptr->name_len = strlen(ptr->name);

			ptr->value = od_strdup(
				cfg->backend_startup_options.pairs[i]->value);
			if (ptr->value == NULL) {
				od_cfg_diag_error(
					diags, cfg->location,
					"can't allocate backend startup options");
				goto error;
			}
			ptr->value_len = strlen(ptr->value);
		}
	}

	if (cfg->shared_pool.seen.is_set && cfg->pool_size.seen.is_set) {
		od_cfg_diag_error(
			diags, cfg->location,
			"shared_pool and pool_size can't be set simultaneously");
		goto error;
	}

	return 0;

error:
#ifdef LDAP_FOUND
	if (lsc != NULL) {
		od_ldap_storage_credentials_free(lsc);
	}
#endif
	return -1;
}

static int convert_shared_pool(convert_ctx_t *ctx,
			       const od_cfg_shared_pool_t *cfg)
{
	od_list_t *pools = &ctx->spools;
	od_cfg_diag_list_t *diags = ctx->diags;

	od_list_t *i;
	od_list_foreach (pools, i) {
		od_shared_pool_t *s =
			od_container_of(i, od_shared_pool_t, link);
		if (strcmp(s->name, cfg->name) == 0) {
			od_cfg_diag_error(diags, cfg->name_location,
					  "redefinition of shared pool \"%s\"",
					  cfg->name);
			return -1;
		}
	}

	od_shared_pool_t *sp = od_shared_pool_create(cfg->name);
	if (sp == NULL) {
		od_cfg_diag_error(diags, cfg->location,
				  "can't allocate shared pool");
		return -1;
	}

	COPY_INT(cfg->pool_size, sp->pool_size);

	od_list_append(pools, &sp->link);

	return 0;
}

static int convert_shared_pools(convert_ctx_t *ctx, const od_cfg_model_t *cfg)
{
	for (size_t i = 0; i < cfg->shared_pools_count; ++i) {
		const od_cfg_shared_pool_t *sp = cfg->shared_pools[i];
		int rc = convert_shared_pool(ctx, sp);
		if (rc != 0) {
			return rc;
		}
	}

	return 0;
}

static int convert_listen(convert_ctx_t *ctx, const od_cfg_listen_t *cfg)
{
	od_config_t *config = ctx->config;
	od_cfg_diag_list_t *diags = ctx->diags;

	od_config_listen_t *listen = od_config_listen_add(config);
	if (listen == NULL) {
		od_cfg_diag_error(diags, cfg->location,
				  "can't allocate listen");
		return -1;
	}

	COPY_STR(cfg->host, listen->host, diags);
	COPY_INT(cfg->port, listen->port);
	COPY_TSA(cfg->target_session_attrs, listen->target_session_attrs,
		 diags);
	COPY_BOOL(cfg->auto_route_ro_on_standby,
		  listen->auto_route_ro_on_standby);
	if (cfg->target_session_attrs.seen.is_set &&
	    cfg->auto_route_ro_on_standby.seen.is_set) {
		od_cfg_diag_error(
			diags, cfg->auto_route_ro_on_standby.seen.location,
			"target_session_attrs and auto_route_ro_on_standby cannot be specified together");
		goto error;
	}
	{
		int rc = convert_balancing(&cfg->balancing,
					   &listen->balancing_override, diags);
		if (rc != 0) {
			goto error;
		}
		listen->balancing_override_set = cfg->balancing.seen.is_set;
	}
	COPY_INT(cfg->client_login_timeout_ms, listen->client_login_timeout_ms);
	if (cfg->catchup_timeout_ms.seen.is_set) {
		listen->catchup_timeout = od_cfg_ms_to_sec(
			diags, cfg->catchup_timeout_ms.seen.location,
			"catchup_timeout_ms",
			(int64_t)cfg->catchup_timeout_ms.value);
	}
	COPY_INT(cfg->reserved_clients, listen->reserved_clients);
	COPY_INT(cfg->backlog, listen->backlog);
	COPY_STR(cfg->tls, listen->tls_opts->tls, diags);
	COPY_STR(cfg->tls_ca_file, listen->tls_opts->tls_ca_file, diags);
	COPY_STR(cfg->tls_key_file, listen->tls_opts->tls_key_file, diags);
	COPY_STR(cfg->tls_cert_file, listen->tls_opts->tls_cert_file, diags);
	COPY_STR(cfg->tls_protocols, listen->tls_opts->tls_protocols, diags);

	COPY_BOOL(cfg->compression, listen->compression);

	listen->storage_count = cfg->storages_count;
	if (listen->storage_count > 0) {
		listen->storage_names =
			od_malloc(sizeof(char *) * listen->storage_count);
		if (listen->storage_names == NULL) {
			od_cfg_diag_error(diags, cfg->location,
					  "can't allocate storage names");
			goto error;
		}
		memset(listen->storage_names, 0,
		       sizeof(char *) * listen->storage_count);

		for (size_t i = 0; i < listen->storage_count; ++i) {
			/* validate that the storage exists */
			int found = 0;
			od_list_t *li;
			od_list_foreach (&ctx->rules->storages, li) {
				od_rule_storage_t *storage = od_container_of(
					li, od_rule_storage_t, link);
				if (strcmp(storage->name,
					   cfg->storages[i]->name) == 0) {
					found = 1;
					break;
				}
			}

			if (!found) {
				for (size_t j = 0; j < i; ++j) {
					od_free(listen->storage_names[j]);
				}
				od_free(listen->storage_names);
				listen->storage_names = NULL;
				listen->storage_count = 0;
				od_cfg_diag_error(diags, cfg->location,
						  "unknown storage '%s'",
						  cfg->storages[i]->name);
				goto error;
			}

			listen->storage_names[i] =
				od_strdup(cfg->storages[i]->name);
			if (listen->storage_names[i] == NULL) {
				for (size_t j = 0; j < i; ++j) {
					od_free(listen->storage_names[j]);
				}
				od_free(listen->storage_names);
				listen->storage_names = NULL;
				listen->storage_count = 0;
				od_cfg_diag_error(
					diags, cfg->location,
					"can't allocate storage name");
				goto error;
			}
		}
	}

	return 0;

error:
	return -1;
}

static int convert_listens(convert_ctx_t *ctx, const od_cfg_model_t *model)
{
	if (model->listens_count == 0) {
		od_cfg_diag_error(ctx->diags, model->location,
				  "no listen sections defined");
		return -1;
	}

	for (size_t i = 0; i < model->listens_count; ++i) {
		od_cfg_listen_t *l = model->listens[i];
		int rc = convert_listen(ctx, l);
		if (rc != 0) {
			return rc;
		}
	}

	return 0;
}

static int convert_storage(const od_cfg_storage_t *cfg, od_list_t *spools,
			   od_rules_t *rules, od_global_t *global,
			   od_cfg_diag_list_t *diags)
{
	od_rule_storage_t *storage = od_rules_storage_allocate();
	if (storage == NULL) {
		od_cfg_diag_error(diags, cfg->location,
				  "can't allocate storage");
		return -1;
	}

	if (od_rules_storage_match(rules, cfg->name) != NULL) {
		od_cfg_diag_error(diags, cfg->location,
				  "duplicate storage '%s' definition",
				  cfg->name);
		goto error;
	}

	storage->name = od_strdup(cfg->name);
	if (storage->name == NULL) {
		od_cfg_diag_error(diags, cfg->name_location,
				  "can't allocate name");
		goto error;
	}

	od_rules_storage_add(rules, storage);

	COPY_STR(cfg->type, storage->type, diags);
	COPY_STR(cfg->host, storage->host, diags);
	COPY_INT(cfg->port, storage->port);
	COPY_STR(cfg->tls, storage->tls_opts->tls, diags);
	COPY_STR(cfg->tls_ca_file, storage->tls_opts->tls_ca_file, diags);
	COPY_STR(cfg->tls_key_file, storage->tls_opts->tls_key_file, diags);
	COPY_STR(cfg->tls_cert_file, storage->tls_opts->tls_cert_file, diags);
	COPY_STR(cfg->tls_protocols, storage->tls_opts->tls_protocols, diags);
	COPY_INT(cfg->server_max_routing, storage->server_max_routing);
	COPY_U64(cfg->endpoints_status_poll_interval_ms,
		 storage->endpoints_status_poll_interval_ms);

	if (cfg->host.seen.is_set) {
		int rc = od_storage_parse_endpoints(cfg->host.value,
						    &storage->endpoints,
						    &storage->endpoints_count);
		if (rc != 0) {
			od_cfg_diag_error(diags, cfg->host.seen.location,
					  "can't parse endpoints from '%s'",
					  cfg->host.value);
			goto error;
		}

		for (size_t i = 0; i < storage->endpoints_count; ++i) {
			storage->endpoints[i].storage = storage;
			od_storage_endpoint_status_init(
				&storage->endpoints[i].status);
		}
	}

	{
		int rc = convert_balancing(&cfg->balancing, &storage->balancing,
					   diags);
		if (rc != 0) {
			goto error;
		}
	}

	if (cfg->watchdog != NULL) {
		storage->watchdog = od_storage_watchdog_allocate(global);
		if (storage->watchdog == NULL) {
			od_cfg_diag_error(diags, cfg->watchdog->location,
					  "can't allocate watchdog");
			goto error;
		}

		od_storage_watchdog_t *watchdog = storage->watchdog;
		size_t route_name_sz =
			sizeof("watchdog_int_") + strlen(cfg->name);
		watchdog->route_usr = od_malloc(route_name_sz);
		if (watchdog->route_usr == NULL) {
			od_cfg_diag_error(diags, cfg->watchdog->location,
					  "can't allocate watchdog route");
			goto error;
		}
		snprintf(watchdog->route_usr, route_name_sz, "watchdog_int_%s",
			 cfg->name);

		watchdog->route_db = od_strdup(watchdog->route_usr);
		if (watchdog->route_db == NULL) {
			od_cfg_diag_error(diags, cfg->watchdog->location,
					  "can't allocate watchdog route");
			goto error;
		}

		od_rule_t *rule;
		od_address_range_t address_range =
			od_address_range_create_default();
		rule = od_rules_add_new_rule(
			rules, watchdog->route_db, 0 /* db_is_default */,
			watchdog->route_usr, 0 /* user_is_default */,
			&address_range, OD_RULE_CONN_TYPE_DEFAULT,
			1 /* pool_internal */);
		od_address_range_destroy(&address_range);

		if (rule == NULL) {
			od_cfg_diag_error(diags, cfg->watchdog->location,
					  "route '%s.%s': is redefined",
					  watchdog->route_db,
					  watchdog->route_usr);
			goto error;
		}

		int rc = convert_rule_settings(cfg->watchdog, spools, rules,
					       rule, diags);
		if (rc != 0) {
			goto error;
		}

		COPY_STR(cfg->watchdog->watchdog_lag_query, watchdog->query,
			 diags);
		if (cfg->watchdog->watchdog_lag_interval_ms.seen.is_set) {
			watchdog->interval = od_cfg_ms_to_sec(
				diags,
				cfg->watchdog->watchdog_lag_interval_ms.seen
					.location,
				"watchdog_lag_interval_ms",
				(int64_t)cfg->watchdog->watchdog_lag_interval_ms
					.value);
		}

		watchdog->storage_db = rule->storage_db;
		watchdog->storage_user = rule->storage_user;
		rule->pool->routing = OD_RULE_POOL_INTERNAL;
		watchdog->storage = storage;
	}

	return 0;

error:
	/* A failed conversion must not leave a freed storage in rules. */
	od_list_unlink(&storage->link);
	od_rules_storage_unref(storage);
	return -1;
}

static int convert_storages(const od_cfg_model_t *model, od_list_t *spools,
			    od_rules_t *rules, od_global_t *global,
			    od_cfg_diag_list_t *diags)
{
	if (model->storages_count == 0) {
		od_cfg_diag_error(diags, model->location,
				  "no storage sections defined");
		return -1;
	}

	for (size_t i = 0; i < model->storages_count; ++i) {
		od_cfg_storage_t *cfg = model->storages[i];
		int rc = convert_storage(cfg, spools, rules, global, diags);
		if (rc != 0) {
			return rc;
		}
	}

	return 0;
}

static int convert_conn_drop_opts(const od_cfg_conn_drop_options_t *cfg,
				  od_config_t *config)
{
	if (!cfg->seen.is_set) {
		return 0;
	}

	od_config_conn_drop_options_t *opts = &config->conn_drop_options;

	COPY_BOOL(cfg->drop_enabled, opts->drop_enabled);
	COPY_INT(cfg->rate, opts->rate);
	COPY_INT(cfg->interval_ms, opts->interval_ms);

	return 0;
}

struct sig_name_num {
	const char *name;
	int num;
};

static int parse_signal(const char *name)
{
	static const struct sig_name_num sigs[] = {
#ifdef SIGHUP
		{ "SIGHUP", SIGHUP },
#endif
#ifdef SIGINT
		{ "SIGINT", SIGINT },
#endif
#ifdef SIGQUIT
		{ "SIGQUIT", SIGQUIT },
#endif
#ifdef SIGABRT
		{ "SIGABRT", SIGABRT },
#endif
#ifdef SIGKILL
		{ "SIGKILL", SIGKILL },
#endif
#ifdef SIGUSR1
		{ "SIGUSR1", SIGUSR1 },
#endif
#ifdef SIGUSR2
		{ "SIGUSR2", SIGUSR2 },
#endif
#ifdef SIGTERM
		{ "SIGTERM", SIGTERM },
#endif
#ifdef SIGSTOP
		{ "SIGSTOP", SIGSTOP },
#endif
#ifdef SIGTSTP
		{ "SIGTSTP", SIGTSTP },
#endif
	};

	for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); ++i) {
		if (strcasecmp(sigs[i].name, name) == 0) {
			return sigs[i].num;
		}

		if (strncasecmp(name, "SIG", 3) != 0) {
			if (strcasecmp(sigs[i].name + 3, name) == 0) {
				return sigs[i].num;
			}
		}
	}

	return -1;
}

static int convert_soft_oom(convert_ctx_t *ctx, const od_cfg_soft_oom_t *cfg)
{
	od_config_t *config = ctx->config;
	od_cfg_diag_list_t *diags = ctx->diags;
	od_config_soft_oom_t *soft_oom = &config->soft_oom;

	if (!cfg->limit.seen.is_set && !cfg->psi_threshold.seen.is_set &&
	    !cfg->io_threshold.seen.is_set &&
	    !cfg->reclaim_window_ms.seen.is_set &&
	    !cfg->kswapd_threshold.seen.is_set) {
		return 0;
	}

	COPY_INT(cfg->limit, soft_oom->limit_bytes);
	COPY_U64(cfg->check_interval_ms, soft_oom->check_interval_ms);

	if (cfg->psi_threshold.seen.is_set) {
		soft_oom->psi.enabled = 1;
		COPY_INT(cfg->psi_threshold, soft_oom->psi.threshold_percent);
	}

	if (cfg->io_threshold.seen.is_set) {
		soft_oom->io.enabled = 1;
		COPY_INT(cfg->io_threshold, soft_oom->io.threshold_percent);
	}

	if (cfg->reclaim_window_ms.seen.is_set) {
		soft_oom->reclaim.enabled = 1;
		COPY_U64(cfg->reclaim_window_ms, soft_oom->reclaim.window_ms);
	}

	if (cfg->kswapd_threshold.seen.is_set) {
		soft_oom->kswapd.enabled = 1;
		COPY_INT(cfg->kswapd_threshold,
			 soft_oom->kswapd.threshold_percent);
	}

	COPY_U64(cfg->kswapd_window_ms, soft_oom->kswapd.window_ms);

	if (cfg->activation_mode.seen.is_set) {
		if (strcasecmp(cfg->activation_mode.value, "all") == 0) {
			soft_oom->require_all = 1;
		} else if (strcasecmp(cfg->activation_mode.value, "oneof") ==
			   0) {
			soft_oom->require_all = 0;
		} else {
			od_cfg_diag_error(
				diags, cfg->activation_mode.seen.location,
				"soft_oom_activation_mode must be 'oneof' or 'all', got '%s'",
				cfg->activation_mode.value);
			goto error;
		}
	}

	if (cfg->drop.process_signal.seen.is_set ||
	    cfg->drop.process_max_rate.seen.is_set) {
		soft_oom->drop.process_enabled = 1;
		COPY_INT(cfg->drop.process_max_rate,
			 soft_oom->drop.process_max_rate);

		if (cfg->drop.process_signal.seen.is_set) {
			soft_oom->drop.process_signal =
				parse_signal(cfg->drop.process_signal.value);
			if (soft_oom->drop.process_signal == -1) {
				od_cfg_diag_error(
					diags,
					cfg->drop.process_signal.seen.location,
					"can't parse signal from '%s'",
					cfg->drop.process_signal.value);
				goto error;
			}
		}
	}

	COPY_INT(cfg->drop.client_percent, soft_oom->drop.client_percent);
	COPY_INT(cfg->drop.client_max_count, soft_oom->drop.client_max_count);

	if (cfg->process.seen.is_set) {
		size_t l = strlen(cfg->process.value);
		if (l >= sizeof(soft_oom->process)) {
			od_cfg_diag_error(diags, cfg->process.seen.location,
					  "too long process name, max is %lu",
					  sizeof(soft_oom->process));
			goto error;
		}
		strcpy(soft_oom->process, cfg->process.value);
	}

	return 0;

error:
	return -1;
}

static int parse_standby_function_list(convert_ctx_t *ctx,
				       const od_cfg_query_parsing_t *cfg,
				       od_config_query_parsing_t *qp)
{
	const od_cfg_string_list_field_t *field = &cfg->standby_function_list;

	if (!field->seen.is_set || field->count == 0) {
		return 0;
	}

	qp->standby_function_names = od_malloc(field->count * sizeof(char *));
	if (qp->standby_function_names == NULL) {
		od_cfg_diag_error(ctx->diags, field->seen.location,
				  "can't allocate standby_function_list");
		return -1;
	}

	for (size_t i = 0; i < field->count; ++i) {
		char *name = od_strdup(field->values[i]);
		if (name == NULL) {
			od_cfg_diag_error(
				ctx->diags, field->seen.location,
				"can't allocate standby_function_list");
			return -1;
		}
		qp->standby_function_names[i] = name;
	}
	qp->standby_function_names_count = field->count;

	return 0;
}

static int convert_query_parsing(convert_ctx_t *ctx,
				 const od_cfg_query_parsing_t *cfg)
{
	od_config_t *config = ctx->config;
	od_config_query_parsing_t *qp = &config->query_parsing;

	COPY_U64(cfg->mem_limit, qp->mem_limit_bytes);
	COPY_U64(cfg->max_query_len, qp->max_query_len);

	if (cfg->mode.seen.is_set) {
		switch (cfg->mode.value) {
		case OD_CFG_QUERY_PARSING_MODE_DISABLED:
			qp->mode = OD_CONFIG_QUERY_PARSING_MODE_DISABLED;
			break;
		case OD_CFG_QUERY_PARSING_MODE_MINIMAL:
			qp->mode = OD_CONFIG_QUERY_PARSING_MODE_MINIMAL;
			break;
		case OD_CFG_QUERY_PARSING_MODE_FULL:
			qp->mode = OD_CONFIG_QUERY_PARSING_MODE_FULL;
			break;
		default:
			od_assert(0);
		}
	}

	return parse_standby_function_list(ctx, cfg, qp);
}

static int parse_address_range(const od_cfg_route_t *rcfg,
			       const regex_t *hostname_re,
			       od_address_range_t *out,
			       od_cfg_diag_list_t *diags)
{
	*out = od_address_range_create_default();

	if (rcfg->address_range == NULL) {
		return 0;
	}

	/* free the default "all" string allocated by od_address_range_create_default() */
	od_free(out->string_value);
	out->string_value = NULL;

	/* string_value keeps the original string for display / copy purposes */
	out->string_value = od_strdup(rcfg->address_range);
	if (out->string_value == NULL) {
		od_cfg_diag_error(diags, rcfg->address_range_location,
				  "can't allocate address string");
		return -1;
	}
	out->string_value_len = strlen(out->string_value);
	out->is_default = 0;
	out->is_hostname = 0;

	/* working copy for parsing — we may insert '\0' at the '/' */
	char *addr_str = od_strdup(rcfg->address_range);
	if (addr_str == NULL) {
		od_cfg_diag_error(diags, rcfg->address_range_location,
				  "can't allocate address string");
		od_free(out->string_value);
		out->string_value = NULL;
		return -1;
	}

	char *mask_str = strchr(addr_str, '/');
	if (mask_str) {
		*mask_str++ = 0;
	}

	if (od_address_read(&out->addr, addr_str) != 0) {
		/* not an IP address — try hostname */
		int reti = regexec(hostname_re, addr_str, 0, NULL, 0);
		if (reti == 0) {
			out->is_hostname = 1;
		} else {
			od_cfg_diag_error(diags, rcfg->address_range_location,
					  "invalid address or hostname: '%s'",
					  rcfg->address_range);
			od_free(addr_str);
			od_free(out->string_value);
			out->string_value = NULL;
			return -1;
		}
	} else if (mask_str) {
		if (od_address_range_read_prefix(out, mask_str) == -1) {
			od_cfg_diag_error(
				diags, rcfg->address_range_location,
				"invalid network prefix length in '%s'",
				rcfg->address_range);
			od_free(addr_str);
			od_free(out->string_value);
			out->string_value = NULL;
			return -1;
		}
	} else {
		od_cfg_diag_error(diags, rcfg->address_range_location,
				  "expected network mask in '%s'",
				  rcfg->address_range);
		od_free(addr_str);
		od_free(out->string_value);
		out->string_value = NULL;
		return -1;
	}

	od_free(addr_str);
	return 0;
}

static int convert_user_route(const od_cfg_database_t *db,
			      const od_cfg_route_t *rcfg, od_list_t *spools,
			      od_rules_t *rules, const regex_t *hostname_re,
			      od_cfg_diag_list_t *diags)
{
	od_address_range_t address_range;
	int rc = parse_address_range(rcfg, hostname_re, &address_range, diags);
	if (rc != 0) {
		return -1;
	}

	od_rule_conn_type_t conn_type = convert_conn_type(rcfg->conn_type);

	od_rule_t *rule = od_rules_add_new_rule(rules, db->name, db->is_default,
						rcfg->name, rcfg->is_default,
						&address_range, conn_type,
						0 /* pool_internal */);
	od_address_range_destroy(&address_range);

	if (rule == NULL) {
		od_cfg_diag_error(diags, rcfg->location,
				  "route '%s.%s': is redefined", db->name,
				  rcfg->name);
		return -1;
	}

	return convert_rule_settings(rcfg, spools, rules, rule, diags);
}

static int convert_group_route(const od_cfg_database_t *db,
			       const od_cfg_route_t *gcfg, od_list_t *spools,
			       od_rules_t *rules, od_global_t *global,
			       const regex_t *hostname_re,
			       od_cfg_diag_list_t *diags)
{
	char route_usr[sizeof("group_") + strlen(gcfg->name)];
	snprintf(route_usr, sizeof(route_usr), "group_%s", gcfg->name);

	od_address_range_t address_range;
	int rc = parse_address_range(gcfg, hostname_re, &address_range, diags);
	if (rc != 0) {
		return -1;
	}

	od_rule_conn_type_t conn_type = convert_conn_type(gcfg->conn_type);

	od_rule_t *rule =
		od_rules_add_new_rule(rules, db->name, db->is_default,
				      route_usr, 0 /* user_is_default */,
				      &address_range, conn_type,
				      0 /* pool_internal */);
	od_address_range_destroy(&address_range);

	if (rule == NULL) {
		od_cfg_diag_error(diags, gcfg->location,
				  "route '%s.%s': is redefined", db->name,
				  route_usr);
		return -1;
	}

	od_group_t *group = od_rules_group_allocate(global);
	if (group == NULL) {
		od_cfg_diag_error(diags, gcfg->location,
				  "can't allocate group for '%s.%s'", db->name,
				  gcfg->name);
		return -1;
	}

	group->group_name = od_strdup(gcfg->name);
	group->route_usr = od_strdup(rule->user_name);
	group->route_db = od_strdup(rule->db_name);
	if (group->group_name == NULL || group->route_usr == NULL ||
	    group->route_db == NULL) {
		od_cfg_diag_error(diags, gcfg->location,
				  "can't allocate group strings for '%s.%s'",
				  db->name, gcfg->name);
		od_group_free(group);
		return -1;
	}

	rule->group = group;
	rule->users_in_group = 0;
	rule->user_names = NULL;

	rc = convert_rule_settings(gcfg, spools, rules, rule, diags);
	if (rc != 0) {
		return -1;
	}

	/* group-specific fields go into od_group_t, not od_rule_t */
	if (gcfg->group_query.seen.is_set) {
		group->group_query = od_strdup(gcfg->group_query.value);
		if (group->group_query == NULL) {
			od_cfg_diag_error(diags,
					  gcfg->group_query.seen.location,
					  "can't allocate group_query");
			return -1;
		}
	}
	if (gcfg->group_query_user.seen.is_set) {
		group->group_query_user =
			od_strdup(gcfg->group_query_user.value);
		if (group->group_query_user == NULL) {
			od_cfg_diag_error(diags,
					  gcfg->group_query_user.seen.location,
					  "can't allocate group_query_user");
			return -1;
		}
	}
	if (gcfg->group_query_db.seen.is_set) {
		group->group_query_db = od_strdup(gcfg->group_query_db.value);
		if (group->group_query_db == NULL) {
			od_cfg_diag_error(diags,
					  gcfg->group_query_db.seen.location,
					  "can't allocate group_query_db");
			return -1;
		}
	}

	return 0;
}

static int convert_db(convert_ctx_t *ctx, const od_cfg_database_t *db)
{
	for (size_t i = 0; i < db->users_count; ++i) {
		const od_cfg_route_t *rcfg = db->users[i];
		int rc = convert_user_route(db, rcfg, &ctx->spools, ctx->rules,
					    &ctx->rfc952_hostname_regex,
					    ctx->diags);
		if (rc != 0) {
			return -1;
		}
	}

	for (size_t i = 0; i < db->groups_count; ++i) {
		const od_cfg_route_t *gcfg = db->groups[i];
		int rc = convert_group_route(db, gcfg, &ctx->spools, ctx->rules,
					     ctx->global,
					     &ctx->rfc952_hostname_regex,
					     ctx->diags);
		if (rc != 0) {
			return -1;
		}
	}

	return 0;
}

#ifdef LDAP_FOUND
static int convert_ldap_endpoints(convert_ctx_t *ctx,
				  const od_cfg_model_t *model)
{
	for (size_t i = 0; i < model->ldap_endpoints_count; ++i) {
		const od_cfg_ldap_endpoint_t *cfg = model->ldap_endpoints[i];

		od_ldap_endpoint_t *le = od_ldap_endpoint_alloc();
		if (le == NULL) {
			od_cfg_diag_error(ctx->diags, cfg->location,
					  "can't allocate ldap_endpoint");
			return -1;
		}

		le->name = od_strdup(cfg->name);
		if (le->name == NULL) {
			od_ldap_endpoint_free(le);
			od_cfg_diag_error(ctx->diags, cfg->location,
					  "can't allocate ldap_endpoint name");
			return -1;
		}

#define COPY_LDAP_STR(field)                                                   \
	do {                                                                   \
		if ((cfg->field).seen.is_set) {                                \
			le->field = od_strdup((cfg->field).value);             \
			if (le->field == NULL) {                               \
				od_ldap_endpoint_free(le);                     \
				od_cfg_diag_error(                             \
					ctx->diags,                            \
					(cfg->field).seen.location,            \
					"can't allocate ldap_endpoint field"); \
				return -1;                                     \
			}                                                      \
		}                                                              \
	} while (0)

		COPY_LDAP_STR(ldapserver);
		COPY_LDAP_STR(ldapscheme);
		COPY_LDAP_STR(ldapprefix);
		COPY_LDAP_STR(ldapsuffix);
		COPY_LDAP_STR(ldapsearchattribute);
		COPY_LDAP_STR(ldapscope);
		COPY_LDAP_STR(ldapbasedn);
		COPY_LDAP_STR(ldapbinddn);
		COPY_LDAP_STR(ldapbindpasswd);
		COPY_LDAP_STR(ldapsearchfilter);

#undef COPY_LDAP_STR

		if (cfg->ldapport.seen.is_set) {
			le->ldapport = cfg->ldapport.value;
		}

		if (od_ldap_endpoint_prepare(le) != OK_RESPONSE) {
			od_cfg_diag_error(
				ctx->diags, cfg->location,
				"can't prepare ldap_endpoint \"%s\" (missing ldapserver?)",
				cfg->name);
			od_ldap_endpoint_free(le);
			return -1;
		}

		od_rules_ldap_endpoint_add(ctx->rules, le);
	}

	return 0;
}
#endif

static int convert_rules(convert_ctx_t *ctx, const od_cfg_model_t *cfg)
{
	for (size_t i = 0; i < cfg->databases_count; ++i) {
		od_cfg_database_t *db = cfg->databases[i];
		int rc = convert_db(ctx, db);
		if (rc != 0) {
			return rc;
		}
	}

	return 0;
}

static int apply_default_pool(od_rules_t *rules, const od_cfg_model_t *model,
			      od_cfg_diag_list_t *diags)
{
	const od_cfg_global_t *global = &model->global;
	const char *value = "session";
	if (global->default_pool.seen.is_set) {
		value = global->default_pool.value;
		if (strcmp(value, "session") != 0 &&
		    strcmp(value, "transaction") != 0 &&
		    strcmp(value, "statement") != 0) {
			od_cfg_diag_error(diags,
					  global->default_pool.seen.location,
					  "unknown pool mode \"%s\"", value);
			return -1;
		}
	}

	od_list_t *i;
	od_list_foreach (&rules->rules, i) {
		od_rule_t *rule = od_container_of(i, od_rule_t, link);
		if (rule->pool->pool_type_str != NULL) {
			/* explicit pool takes precedence */
			continue;
		}
		rule->pool->pool_type_str = od_strdup(value);
		if (rule->pool->pool_type_str == NULL) {
			od_cfg_diag_error(diags, model->location,
					  "can't allocate pool mode string");
			return -1;
		}
	}

	return 0;
}

int od_cfg_convert_model(const od_cfg_model_t *model, od_config_t *config,
			 od_rules_t *rules, od_global_t *global,
			 od_hba_rules_t *hba_rules, od_cfg_diag_list_t *diags)
{
	od_list_t *i, *s;
	convert_ctx_t ctx;

	ctx.config = config;
	ctx.diags = diags;
	ctx.global = global;
	ctx.hba_rules = hba_rules;
	ctx.rules = rules;
	od_list_init(&ctx.spools);

	if (regcomp(&ctx.rfc952_hostname_regex,
		    "^(\\.?(([a-zA-Z]|[a-zA-Z][a-zA-Z0-9\\-]*[a-zA-Z0-9])\\.)*([A-Za-z]|[A-Za-z][A-Za-z0-9\\-]*[A-Za-z0-9]))$",
		    REG_EXTENDED)) {
		od_cfg_diag_error(diags, model->location,
				  "can't compile hostname regex");
		return -1;
	}

	int rc;

	rc = convert_shared_pools(&ctx, model);
	if (rc != 0) {
		goto to_return;
	}

	rc = convert_soft_oom(&ctx, &model->soft_oom);
	if (rc != 0) {
		goto to_return;
	}

	rc = convert_query_parsing(&ctx, &model->query_parsing);
	if (rc != 0) {
		goto to_return;
	}

	rc = convert_conn_drop_opts(&model->conn_drop_options, config);
	if (rc != 0) {
		goto to_return;
	}

	rc = convert_global(&model->global, config, global, hba_rules, diags);
	if (rc != 0) {
		goto to_return;
	}

	rc = convert_storages(model, &ctx.spools, rules, global, diags);
	if (rc != 0) {
		goto to_return;
	}

	rc = convert_listens(&ctx, model);
	if (rc != 0) {
		goto to_return;
	}

#ifdef LDAP_FOUND
	rc = convert_ldap_endpoints(&ctx, model);
	if (rc != 0) {
		goto to_return;
	}
#endif

	rc = convert_rules(&ctx, model);
	if (rc != 0) {
		goto to_return;
	}

	/*
	 * rules without an explicit route-level maintain_params inherit
	 * the global value (od_rules_add_new_rule defaults it to 1)
	 */
	if (model->global.maintain_params.seen.is_set) {
		od_list_foreach (&rules->rules, i) {
			od_rule_t *rule = od_container_of(i, od_rule_t, link);
			if (!rule->maintain_params_set) {
				rule->maintain_params =
					model->global.maintain_params.value;
			}
		}
	}

	rc = apply_default_pool(rules, model, diags);
	if (rc != 0) {
		goto to_return;
	}

to_return:
	od_list_foreach_safe (&ctx.spools, i, s) {
		od_shared_pool_t *sp =
			od_container_of(i, od_shared_pool_t, link);
		od_list_unlink(&sp->link);
		od_list_init(&sp->link);
		od_shared_pool_unref(sp);
	}

	regfree(&ctx.rfc952_hostname_regex);

	return rc;
}
