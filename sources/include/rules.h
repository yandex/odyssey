#pragma once

/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <stdatomic.h>

#include <machinarium/list.h>

#include <address.h>
#include <pam.h>
#include <group.h>
#include <rules.h>
#include <storage.h>
#include <logger.h>
#include <tsa.h>
#include <od_memory.h>

#include <od_ldap.h>
#include <ldap_endpoint.h>

typedef enum {
	OD_RULE_AUTH_UNDEF,
	OD_RULE_AUTH_NONE,
	OD_RULE_AUTH_BLOCK,
	OD_RULE_AUTH_CLEAR_TEXT,
	OD_RULE_AUTH_EXTERNAL,
	OD_RULE_AUTH_MD5,
	OD_RULE_AUTH_SCRAM_SHA_256,
	OD_RULE_AUTH_CERT
} od_rule_auth_type_t;

/*
 * Connection type for rule matching
 * just like in https://www.postgresql.org/docs/current/auth-pg-hba-conf.html
 * Currently only any (default), local, host, hostssl, hostnossl are supported
*/
typedef enum {
	OD_RULE_CONN_TYPE_DEFAULT = 0, /* any connection type */
	OD_RULE_CONN_TYPE_LOCAL, /* unix socket connections */
	OD_RULE_CONN_TYPE_HOST, /* ssl or no-ssl connection */
	OD_RULE_CONN_TYPE_HOSTSSL, /* only ssl connections */
	OD_RULE_CONN_TYPE_HOSTNOSSL, /* only non-ssl connections */
} od_rule_conn_type_t;

const char *od_rule_conn_type_to_str(od_rule_conn_type_t ct);

typedef struct {
	od_rule_t *rule;
	machine_wait_flag_t *done_flag;
} od_group_checker_run_args;

struct od_rule_auth {
	char *common_name;
	od_list_t link;
};

struct od_rule_auth_spiffe_id {
	char *spiffe_id;
	od_list_t link;
};

typedef enum {
	OD_RULE_ROLE_ADMIN,
	OD_RULE_ROLE_STAT,
	OD_RULE_ROLE_NOTALLOW,
	OD_RULE_ROLE_UNDEF,
} od_rule_role_type_t;

typedef struct od_rule_key od_rule_key_t;

struct od_rule_key {
	char *usr_name;
	char *db_name;
	od_address_range_t address_range;
	od_rule_conn_type_t conn_type;

	od_list_t link;
};

static inline void od_rule_key_init(od_rule_key_t *rk)
{
	od_list_init(&rk->link);

	rk->usr_name = NULL;
	rk->db_name = NULL;
	rk->address_range = od_address_range_create_default();
	rk->conn_type = OD_RULE_CONN_TYPE_DEFAULT;
}

static inline void od_rule_key_free(od_rule_key_t *rk)
{
	od_list_unlink(&rk->link);

	if (rk->db_name != NULL) {
		od_free(rk->db_name);
	}

	if (rk->usr_name != NULL) {
		od_free(rk->usr_name);
	}

	od_address_range_destroy(&rk->address_range);

	od_free(rk);
}

struct od_rule {
	atomic_int_fast64_t refs;

	/* versioning */
	int mark;
	int obsolete;
	int order;

	/* id */
	char *db_name;
	int db_name_len;
	int db_is_default;
	char *user_name;
	int user_name_len;
	int user_is_default;
	od_address_range_t address_range;
	od_rule_role_type_t user_role;
	od_rule_conn_type_t conn_type;

	/* auth */
	char *auth;
	od_rule_auth_type_t auth_mode;
	char *auth_query;
	char *auth_query_db;
	char *auth_query_user;
	int auth_common_name_default;
	od_list_t auth_common_names;
	int auth_common_names_count;
	od_list_t auth_spiffe_ids;
	int auth_spiffe_ids_count;

	int enable_mdb_iamproxy_auth;
	char *mdb_iamproxy_socket_path;

#ifdef PAM_FOUND
	/*  PAM parameters */
	char *auth_pam_service;
	od_pam_auth_data_t *auth_pam_data;
#endif

#ifdef LDAP_FOUND
	char *ldap_endpoint_name;
	od_ldap_endpoint_t *ldap_endpoint;
	int ldap_pool_timeout;
	int ldap_pool_size;
	int ldap_pool_ttl;
	od_list_t ldap_storage_creds_list;
	char *ldap_storage_credentials_attr;
#endif

	char *auth_module;

	char *password;
	int password_len;

	/* path to .pgpass file containing passwords */
	char *password_pgpass;

	od_rule_storage_t *storage;
	char *storage_name;
	char *storage_db;

	char *storage_user;
	int storage_user_len;

	char *storage_password;
	int storage_password_len;

	/* pool */
	od_rule_pool_t *pool;
	int catchup_timeout;
	int catchup_checks;

	od_shared_pool_t *shared_pool;

	/* Should we deploy user GUCS when attaching? */
	int maintain_params;
	/* set when maintain_params was set on the rule level */
	int maintain_params_set;

	/* group */
	od_group_t *group; /* set if rule is group */
	char **user_names;
	int users_in_group;

	/* PostgreSQL options */
	kiwi_vars_t vars;

	/* misc */
	int client_fwd_error;
	int client_show_id;
	int reserve_session_server_connection;
	int application_name_add_host;
	int client_max_set;
	int client_max;
	int log_debug;
	int log_debug_sampling;
	int log_debug_sampling_set;
	int log_query;
	int log_query_sampling;
	int log_query_sampling_set;
	int enable_password_passthrough;
	double *quantiles;
	int quantiles_count;
	int server_drop_on_cached_plan_error;
	int auto_route_ro_on_standby;
	int server_drop_on_oom;
	uint64_t server_lifetime_us;
	/* TCP keepalive settings: keepalive and interval in seconds,
	 * usr timeout (TCP_USER_TIMEOUT) in milliseconds */
	int keepalive;
	int keepalive_keep_interval;
	int keepalive_probes;
	int keepalive_usr_timeout;

	od_target_session_attrs_t target_session_attrs;

	/* some settings that we are going to force-on
	while backend connection acquiring */
	untyped_kiwi_var_t *backend_startup_vars;
	size_t backend_startup_vars_sz;

	od_list_t link;

	int64_t group_checker_machine_id;

	machine_wait_flag_t *group_checker_online;
	machine_wait_flag_t *group_checker_finished;
};

/*
 * Watchdog coroutine that was signalled offline during a rules/storages
 * merge.  The join is deferred to the caller: a stopping watchdog needs
 * the router lock for its final polling step, so it must not be joined
 * while the router lock is held.
 */
typedef struct {
	int64_t coro_id;
	od_list_t link;
} od_rules_watchdog_join_t;

struct od_rules {
	od_list_t storages;
#ifdef LDAP_FOUND
	od_list_t ldap_endpoints;
#endif
	od_list_t rules;
	int next_order;
};

/* rules */

void od_rules_init(od_rules_t *);
void od_rules_free(od_rules_t *);
int od_rules_validate(od_rules_t *, od_config_t *, od_logger_t *);
/* auto-generate default rules (for auth query etc) if needed */
int od_rules_autogenerate_defaults(od_rules_t *rules, od_logger_t *logger);
int od_rules_merge(od_rules_t *, od_rules_t *, od_list_t *added,
		   od_list_t *deleted, od_list_t *drop, od_list_t *not_changed);
void od_rules_print(od_rules_t *, od_logger_t *);

void od_rules_stop_checkers(od_rules_t *rules);
int od_rules_cleanup(od_rules_t *rules);
int od_rules_storage_merge(od_rules_t *dst, od_rules_t *src,
			   od_list_t *retired_watchdogs);

int od_rules_sort_for_matching(od_rules_t *rules);

/* rule */
od_rule_t *od_rules_add_new_rule(od_rules_t *rules, const char *dbname,
				 int db_is_default, const char *user,
				 int user_is_default,
				 const od_address_range_t *address_range,
				 od_rule_conn_type_t conn_type,
				 int pool_internal);

void od_rules_ref(od_rule_t *);
void od_rules_unref(od_rule_t *);
int od_rules_rule_compare(od_rule_t *, od_rule_t *);

od_rule_t *od_rules_forward(od_rules_t *, const kiwi_be_startup_t *startup,
			    struct sockaddr_storage *, int);

/* search rule with desored characteristik */
od_rule_t *od_rules_match(od_rules_t *rules, const char *db_name,
			  const char *user_name,
			  const od_address_range_t *address_range,
			  od_rule_conn_type_t conn_type, int db_is_default,
			  int user_is_default, int pool_internal);

/* group */
od_group_t *od_rules_group_allocate(od_global_t *global);

void od_rules_rule_free(od_rule_t *rule);

/* storage API */
od_rule_storage_t *od_rules_storage_match(od_rules_t *, const char *);
od_rule_storage_t *od_rules_storage_add(od_rules_t *rules,
					od_rule_storage_t *storage);

int od_rules_storage_compare(od_rule_storage_t *a, od_rule_storage_t *b);

od_retcode_t od_rules_storages_watchdogs_run(od_logger_t *logger,
					     od_rules_t *rules);

#ifdef LDAP_FOUND
/* ldap endpoint */
od_ldap_endpoint_t *od_rules_ldap_endpoint_add(od_rules_t *rules,
					       od_ldap_endpoint_t *ldap);
od_ldap_storage_credentials_t *
od_rule_ldap_storage_credentials_add(od_rule_t *rule,
				     od_ldap_storage_credentials_t *lsc);
#endif

/* auth */
od_rule_auth_t *od_rules_auth_add(od_rule_t *);

void od_rules_auth_free(od_rule_auth_t *);

od_rule_auth_spiffe_id_t *od_rules_auth_spiffe_id_add(od_rule_t *);

void od_rules_auth_spiffe_id_free(od_rule_auth_spiffe_id_t *);

int od_rules_spiffe_id_valid(const char *spiffe_id);

od_retcode_t od_rules_groups_checkers_run(od_logger_t *logger,
					  od_rules_t *rules);

bool od_name_in_rule(const od_rule_t *rule, const char *name);
