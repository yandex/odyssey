#pragma once

/*
 * kiwi.
 *
 * postgreSQL protocol interaction library.
 */

#define KIWI_MAX_VAR_SIZE 128

typedef struct kiwi_var kiwi_var_t;
typedef struct kiwi_vars kiwi_vars_t;
typedef struct untyped_kiwi_var untyped_kiwi_var_t;

typedef enum {
	KIWI_VAR_CLIENT_ENCODING,
	KIWI_VAR_DATESTYLE,
	KIWI_VAR_TIMEZONE,
	KIWI_VAR_STANDARD_CONFORMING_STRINGS,
	KIWI_VAR_APPLICATION_NAME,
	KIWI_VAR_COMPRESSION,
	KIWI_VAR_SEARCH_PATH,
	KIWI_VAR_STATEMENT_TIMEOUT,
	KIWI_VAR_WORK_MEM,
	KIWI_VAR_LOCK_TIMEOUT,
	KIWI_VAR_LOG_STATEMENT,
	KIWI_VAR_LOG_MIN_MESSAGES,
	KIWI_VAR_LOG_MIN_ERROR_STATEMENT,
	KIWI_VAR_LOG_MIN_DURATION_STATEMENT,
	KIWI_VAR_IDLE_IN_TRANSACTION_SESSION_TIMEOUT,
	KIWI_VAR_DEFAULT_TABLE_ACCESS_METHOD,
	KIWI_VAR_DEFAULT_TOAST_COMPRESSION,
	KIWI_VAR_CHECK_FUNCTION_BODIES,
	KIWI_VAR_DEFAULT_TRANSACTION_ISOLATION,
	KIWI_VAR_DEFAULT_TRANSACTION_READ_ONLY,
	KIWI_VAR_DEFAULT_TRANSACTION_DEFERRABLE,
	KIWI_VAR_TRANSACTION_ISOLATION,
	KIWI_VAR_TRANSACTION_READ_ONLY,
	KIWI_VAR_IDLE_SESSION_TIMEOUT,
	KIWI_VAR_TRANSACTION_TIMEOUT,
	KIWI_VAR_IS_HOT_STANDBY,
	KIWI_VAR_ROLE,
	KIWI_VAR_SPQRGUARD_PREVENT_DISTRIBUTED_TABLE_MODIFY,
	KIWI_VAR_SPQRGUARD_PREVENT_REFERENCE_TABLE_MODIFY,
	KIWI_VAR_PQ_TEST_PROTOCOL_NEGOTIATION,

	/* greenplum */
	KIWI_VAR_GP_SESSION_ROLE,

	/* odyssey own params */
	KIWI_VAR_ODYSSEY_CATCHUP_TIMEOUT,
	KIWI_VAR_ODYSSEY_TARGET_SESSION_ATTRS,
	KIWI_VAR_ODYSSEY_RWR_CONSISTENT,

	/* always keep this at end */
	KIWI_VAR_MAX,
	KIWI_VAR_UNDEF
} kiwi_var_type_t;

struct kiwi_var {
	kiwi_var_type_t type;
	char *name;
	int name_len;
	char value_buf[KIWI_MAX_VAR_SIZE];
	char *value;
	int value_len;
};

struct untyped_kiwi_var {
	char *name;
	size_t name_len;
	char *value;
	size_t value_len;
};

struct kiwi_vars {
	kiwi_var_t vars[KIWI_VAR_MAX];
};

static inline void kiwi_var_init(kiwi_var_t *var, char *name, int name_len)
{
	var->type = KIWI_VAR_UNDEF;
	var->name = name;
	var->name_len = name_len;
	var->value = var->value_buf;
	var->value_len = 0;
}

static inline int kiwi_var_set(kiwi_var_t *var, kiwi_var_type_t type,
			       const char *value, int value_len)
{
	var->type = type;
	if (value_len > (int)sizeof(var->value_buf)) {
		/*
		 * the value does not fit into the inline buffer,
		 * keep it on the heap;
		 * a heap buffer always has at least value_len bytes,
		 * so it can be reused for a shorter value
		 */
		char *heap;
		if (var->value == var->value_buf) {
			heap = malloc(value_len);
		} else if (value_len > var->value_len) {
			heap = realloc(var->value, value_len);
		} else {
			heap = var->value;
		}
		if (heap == NULL) {
			return -1;
		}
		memcpy(heap, value, value_len);
		var->value = heap;
	} else {
		if (var->value != var->value_buf) {
			free(var->value);
			var->value = var->value_buf;
		}
		memcpy(var->value, value, value_len);
	}
	var->value_len = value_len;
	return 0;
}

static inline void kiwi_var_unset(kiwi_var_t *var)
{
	var->type = KIWI_VAR_UNDEF;
	if (var->value != var->value_buf) {
		free(var->value);
		var->value = var->value_buf;
	}
	var->value_len = 0;
}

static inline void kiwi_var_free(kiwi_var_t *var)
{
	kiwi_var_unset(var);
}

static inline void kiwi_vars_free(kiwi_vars_t *vars)
{
	kiwi_var_type_t type;
	type = KIWI_VAR_CLIENT_ENCODING;
	for (; type < KIWI_VAR_MAX; type++) {
		kiwi_var_free(&vars->vars[type]);
	}
}

static inline int kiwi_var_compare(kiwi_var_t *a, kiwi_var_t *b)
{
	if (a->type != b->type) {
		return 0;
	}
	if (a->value_len != b->value_len) {
		return 0;
	}
	return memcmp(a->value, b->value, a->value_len) == 0;
}

static inline kiwi_var_t *kiwi_vars_of(kiwi_vars_t *vars, kiwi_var_type_t type)
{
	return &vars->vars[type];
}

static inline kiwi_var_t *kiwi_vars_get(kiwi_vars_t *vars, kiwi_var_type_t type)
{
	if (type == KIWI_VAR_UNDEF) {
		return NULL;
	}
	if (vars->vars[type].type != KIWI_VAR_UNDEF) {
		return &vars->vars[type];
	}
	return NULL;
}

static inline void kiwi_vars_init(kiwi_vars_t *vars)
{
	kiwi_var_init(&vars->vars[KIWI_VAR_CLIENT_ENCODING], "client_encoding",
		      16);
	kiwi_var_init(&vars->vars[KIWI_VAR_DATESTYLE], "DateStyle", 10);
	kiwi_var_init(&vars->vars[KIWI_VAR_TIMEZONE], "TimeZone", 9);
	kiwi_var_init(&vars->vars[KIWI_VAR_STANDARD_CONFORMING_STRINGS],
		      "standard_conforming_strings", 28);
	kiwi_var_init(&vars->vars[KIWI_VAR_APPLICATION_NAME],
		      "application_name", 17);
	kiwi_var_init(&vars->vars[KIWI_VAR_COMPRESSION], "compression", 12);
	kiwi_var_init(&vars->vars[KIWI_VAR_SEARCH_PATH], "search_path", 12);
	kiwi_var_init(&vars->vars[KIWI_VAR_STATEMENT_TIMEOUT],
		      "statement_timeout", sizeof("statement_timeout"));
	kiwi_var_init(&vars->vars[KIWI_VAR_WORK_MEM], "work_mem",
		      sizeof("work_mem"));
	kiwi_var_init(&vars->vars[KIWI_VAR_LOCK_TIMEOUT], "lock_timeout",
		      sizeof("lock_timeout"));
	kiwi_var_init(&vars->vars[KIWI_VAR_LOG_STATEMENT], "log_statement",
		      sizeof("log_statement"));
	kiwi_var_init(&vars->vars[KIWI_VAR_LOG_MIN_MESSAGES],
		      "log_min_messages", sizeof("log_min_messages"));
	kiwi_var_init(&vars->vars[KIWI_VAR_LOG_MIN_ERROR_STATEMENT],
		      "log_min_error_statement",
		      sizeof("log_min_error_statement"));
	kiwi_var_init(&vars->vars[KIWI_VAR_LOG_MIN_DURATION_STATEMENT],
		      "log_min_duration_statement",
		      sizeof("log_min_duration_statement"));
	kiwi_var_init(&vars->vars[KIWI_VAR_IDLE_IN_TRANSACTION_SESSION_TIMEOUT],
		      "idle_in_transaction_session_timeout",
		      sizeof("idle_in_transaction_session_timeout"));
	kiwi_var_init(&vars->vars[KIWI_VAR_DEFAULT_TABLE_ACCESS_METHOD],
		      "default_table_access_method",
		      sizeof("default_table_access_method"));
	kiwi_var_init(&vars->vars[KIWI_VAR_DEFAULT_TOAST_COMPRESSION],
		      "default_toast_compression",
		      sizeof("default_toast_compression"));
	kiwi_var_init(&vars->vars[KIWI_VAR_CHECK_FUNCTION_BODIES],
		      "check_function_bodies", sizeof("check_function_bodies"));
	kiwi_var_init(&vars->vars[KIWI_VAR_DEFAULT_TRANSACTION_ISOLATION],
		      "default_transaction_isolation",
		      sizeof("default_transaction_isolation"));
	kiwi_var_init(&vars->vars[KIWI_VAR_DEFAULT_TRANSACTION_READ_ONLY],
		      "default_transaction_read_only",
		      sizeof("default_transaction_read_only"));
	kiwi_var_init(&vars->vars[KIWI_VAR_DEFAULT_TRANSACTION_DEFERRABLE],
		      "default_transaction_deferrable",
		      sizeof("default_transaction_deferrable"));
	kiwi_var_init(&vars->vars[KIWI_VAR_TRANSACTION_ISOLATION],
		      "transaction_isolation", sizeof("transaction_isolation"));
	kiwi_var_init(&vars->vars[KIWI_VAR_TRANSACTION_READ_ONLY],
		      "transaction_read_only", sizeof("transaction_read_only"));
	kiwi_var_init(&vars->vars[KIWI_VAR_IDLE_SESSION_TIMEOUT],
		      "idle_session_timeout", sizeof("idle_session_timeout"));
	kiwi_var_init(&vars->vars[KIWI_VAR_TRANSACTION_TIMEOUT],
		      "transaction_timeout", sizeof("transaction_timeout"));
	kiwi_var_init(&vars->vars[KIWI_VAR_GP_SESSION_ROLE], "gp_session_role",
		      sizeof("gp_session_role"));
	kiwi_var_init(&vars->vars[KIWI_VAR_IS_HOT_STANDBY], "is_hot_standby",
		      sizeof("is_hot_standby"));
	kiwi_var_init(&vars->vars[KIWI_VAR_ODYSSEY_CATCHUP_TIMEOUT],
		      "odyssey_catchup_timeout",
		      sizeof("odyssey_catchup_timeout"));
	kiwi_var_init(&vars->vars[KIWI_VAR_PQ_TEST_PROTOCOL_NEGOTIATION],
		      "_pq_.test_protocol_negotiation",
		      sizeof("_pq_.test_protocol_negotiation"));
	/* XXX: todo - also accept aliases */
	kiwi_var_init(&vars->vars[KIWI_VAR_ODYSSEY_TARGET_SESSION_ATTRS],
		      "odyssey.target_session_attrs",
		      sizeof("odyssey.target_session_attrs"));
	kiwi_var_init(&vars->vars[KIWI_VAR_ODYSSEY_RWR_CONSISTENT],
		      "odyssey.rwr_consistent",
		      sizeof("odyssey.rwr_consistent"));
	kiwi_var_init(&vars->vars[KIWI_VAR_ROLE], "role", sizeof("role"));
	kiwi_var_init(
		&vars->vars[KIWI_VAR_SPQRGUARD_PREVENT_DISTRIBUTED_TABLE_MODIFY],
		"spqrguard.prevent_distributed_table_modify",
		sizeof("spqrguard.prevent_distributed_table_modify"));
	kiwi_var_init(
		&vars->vars[KIWI_VAR_SPQRGUARD_PREVENT_REFERENCE_TABLE_MODIFY],
		"spqrguard.prevent_reference_table_modify",
		sizeof("spqrguard.prevent_reference_table_modify"));
}

static inline int kiwi_vars_set(kiwi_vars_t *vars, kiwi_var_type_t type,
				const char *value, int value_len)
{
	return kiwi_var_set(kiwi_vars_of(vars, type), type, value, value_len);
}

static inline void kiwi_vars_unset(kiwi_vars_t *vars, kiwi_var_type_t type)
{
	kiwi_var_unset(kiwi_vars_of(vars, type));
}

static inline kiwi_var_type_t kiwi_vars_find(kiwi_vars_t *vars, char *name,
					     int name_len)
{
	kiwi_var_type_t type;
	type = KIWI_VAR_CLIENT_ENCODING;
	for (; type < KIWI_VAR_MAX; type++) {
		kiwi_var_t *var = kiwi_vars_of(vars, type);
		if (var->name_len != name_len) {
			continue;
		}
		if (!strncasecmp(var->name, name, name_len)) {
			return type;
		}
	}
	return KIWI_VAR_UNDEF;
}

static inline int kiwi_vars_override(kiwi_vars_t *vars,
				     kiwi_vars_t *override_vars)
{
	kiwi_var_type_t type = 0;
	for (; type < KIWI_VAR_MAX; type++) {
		kiwi_var_t *var = kiwi_vars_of(override_vars, type);
		if (!var->value_len) {
			continue;
		}
		kiwi_vars_set(vars, type, var->value, var->value_len);
	}
	return 0;
}

static inline int kiwi_vars_update(kiwi_vars_t *vars, char *name, int name_len,
				   char *value, int value_len)
{
	kiwi_var_type_t type;
	type = kiwi_vars_find(vars, name, name_len);
	if (type == KIWI_VAR_UNDEF) {
		return -1;
	}
	if (type == KIWI_VAR_IS_HOT_STANDBY) {
		/* skip volatile params caching */
		return 0;
	}
	kiwi_vars_set(vars, type, value, value_len);
	return 0;
}

static inline int kiwi_vars_update_both(kiwi_vars_t *a, kiwi_vars_t *b,
					char *name, int name_len, char *value,
					int value_len)
{
	kiwi_var_type_t type;
	type = kiwi_vars_find(a, name, name_len);
	if (type == KIWI_VAR_UNDEF) {
		return -1;
	}
	kiwi_vars_set(a, type, value, value_len);
	kiwi_vars_set(b, type, value, value_len);
	return 0;
}

static inline int kiwi_enquote(char *src, char *dst, int dst_len)
{
	if (dst_len < 4) {
		return -1;
	}
	char *pos = dst;
	char *end = dst + dst_len - 2;
	*pos++ = 'E';
	*pos++ = '\'';
	while (*src) {
		int escaped = *src == '\'' || *src == '\\';
		if (end - pos < 1 + escaped) {
			return -1;
		}
		if (*src == '\'') {
			*pos++ = '\'';
		} else if (*src == '\\') {
			*pos++ = '\\';
		}
		*pos++ = *src++;
	}
	*pos++ = '\'';
	*pos = 0;
	return (int)(pos - dst);
}

/* Use query_buf while the SQL and its terminating NUL fit in query_buf_len.
 * On success, *query is query_buf or an od_allocated buffer to release with
 * od_free; it is NULL if no settings differ. On error, *query is NULL.
 * *normalize_search_path is true only when an emitted search_path statement
 * preserves the name list. Cache its reported value only after deployment succeeds.
 */
int kiwi_vars_cas(kiwi_vars_t *client, kiwi_vars_t *server, char **query,
		  char *query_buf, int query_buf_len,
		  int smart_enquoting_search_path, int *normalize_search_path);

/* The backend decodes a whole Query message using its current client_encoding
 * before running any statement in it. Stored values are in the client's
 * encoding, so when a value to be deployed has a byte >= 0x80 and the backend
 * is in another encoding, client_encoding must be set in a Query of its own
 * first. Writes "SET client_encoding=...;" to buf and returns its length, or 0
 * if no separate switch is needed, or -1 on error (buf too small).
 */
int kiwi_vars_cas_encoding(kiwi_vars_t *client, kiwi_vars_t *server, char *buf,
			   int buf_len);
