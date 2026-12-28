
/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <odyssey.h>

#include <kiwi/kiwi.h>

#include <rwr.h>
#include <backend.h>
#include <global.h>
#include <instance.h>
#include <stream.h>
#include <server.h>
#include <storage.h>
#include <rules.h>
#include <util.h>

static od_retcode_t od_rwr_parse_text_datarow(char *data, size_t data_size,
					      char *buf, size_t buf_size)
{
	if (data_size < 1 || data_size - 1 > UINT32_MAX) {
		return NOT_OK_RESPONSE;
	}
	char *pos = data + 1;
	uint32_t pos_size = (uint32_t)(data_size - 1);

	/* size */
	uint32_t size;
	int rc;
	rc = kiwi_read32(&size, &pos, &pos_size);
	if (kiwi_unlikely(rc == -1)) {
		return NOT_OK_RESPONSE;
	}

	/* count */
	uint16_t count;
	rc = kiwi_read16(&count, &pos, &pos_size);
	if (kiwi_unlikely(rc == -1)) {
		return NOT_OK_RESPONSE;
	}

	/* we expect exactly one column */
	if (count != 1) {
		return NOT_OK_RESPONSE;
	}

	uint32_t len;
	rc = kiwi_read32(&len, &pos, &pos_size);
	if (kiwi_unlikely(rc == -1)) {
		return NOT_OK_RESPONSE;
	}

	/* SQL NULL is encoded as length = -1 (0xFFFFFFFF in uint32_t) */
	if (len == (uint32_t)-1) {
		return NOT_OK_RESPONSE;
	}

	/* the declared column length must fit the rest of the message */
	if (len > pos_size) {
		return NOT_OK_RESPONSE;
	}

	if (len + 1 > buf_size) {
		return NOT_OK_RESPONSE;
	}

	memcpy(buf, pos, len);
	buf[len] = '\0';

	return OK_RESPONSE;
}

static od_retcode_t od_rwr_lsn_is_valid(const char *lsn)
{
	/* pg_lsn format: [0-9A-F]{1,8}/[0-9A-F]{1,8}, e.g. 0/302CD20 */
	int slashes = 0;
	const char *p;
	for (p = lsn; *p != '\0'; ++p) {
		if (*p == '/') {
			slashes++;
			continue;
		}
		if (!isxdigit((unsigned char)*p)) {
			return NOT_OK_RESPONSE;
		}
	}
	if (slashes != 1) {
		return NOT_OK_RESPONSE;
	}
	if (lsn[0] == '\0' || lsn[0] == '/' || p[-1] == '/') {
		return NOT_OK_RESPONSE;
	}
	return OK_RESPONSE;
}

/*
 * Rule overrides the global timeout, including an explicit 0 (no limit).
 */
static uint32_t od_rwr_timeout_ms(od_client_t *client)
{
	od_instance_t *instance = client->global->instance;
	uint64_t timeout_ms = instance->config.rwr_wait_timeout_ms;
	if (client->rule->rwr_wait_timeout_ms >= 0) {
		timeout_ms = client->rule->rwr_wait_timeout_ms;
	}
	return timeout_ms == 0 ? UINT32_MAX : (uint32_t)timeout_ms;
}

typedef struct {
	od_client_t *client;
	int rows;
	int failed;
} od_rwr_capture_context_t;

static void od_rwr_capture_lsn_result(void *arg, char *data, size_t size)
{
	od_rwr_capture_context_t *capture = arg;
	od_client_t *client = capture->client;
	od_instance_t *instance = client->global->instance;
	char lsn[OD_RWR_LSN_MAX];
	if (++capture->rows > 1 ||
	    od_rwr_parse_text_datarow(data, size, lsn, sizeof(lsn)) !=
		    OK_RESPONSE ||
	    od_rwr_lsn_is_valid(lsn) != OK_RESPONSE) {
		od_error(&instance->logger, client, client->server,
			 "can't parse pg_current_wal_insert_lsn result");
		client->rwr_last_lsn_valid = false;
		capture->failed = 1;
		return;
	}

	od_snprintf(client->rwr_last_lsn, sizeof(client->rwr_last_lsn), "%s",
		    lsn);
	client->rwr_last_lsn_valid = true;
	od_debug(&instance->logger, client, client->server,
		 "read-your-writes: captured lsn %s", lsn);
}

od_retcode_t od_rwr_capture_lsn(od_client_t *client, od_server_t *server)
{
	if (client == NULL || !client->rwr_consistent ||
	    server->is_transaction || server->endpoint == NULL) {
		return OK_RESPONSE;
	}

	const char *query =
		"SELECT pg_current_wal_insert_lsn() WHERE NOT pg_is_in_recovery()";
	od_rwr_capture_context_t capture = { .client = client };
	if (od_backend_query(server, query, NULL, strlen(query) + 1, UINT32_MAX,
			     od_rwr_capture_lsn_result,
			     &capture) != OK_RESPONSE ||
	    capture.failed) {
		client->rwr_last_lsn_valid = false;
		return NOT_OK_RESPONSE;
	}
	return OK_RESPONSE;
}

int od_rwr_wait_query_init(od_client_t *client, uint32_t timeout_ms,
			   struct iovec wait_iov[2])
{
	od_server_t *server = client->server;
	if (server == NULL || !server->rwr_wait_pending || server->xproto_err) {
		return 0;
	}

	if (!client->rwr_consistent || !client->rwr_last_lsn_valid ||
	    server->is_transaction || server->endpoint == NULL) {
		server->rwr_wait_pending = false;
		return 0;
	}

	od_storage_endpoint_t *endpoint = server->endpoint;
	int version = od_storage_endpoint_server_version(endpoint);
	if (version < 19) {
		od_instance_t *instance = client->global->instance;
		od_debug(
			&instance->logger, client, server,
			"read-your-writes: skipping WAIT FOR LSN; PostgreSQL %d does not support it",
			version);
		server->rwr_wait_pending = false;
		return 0;
	}

	if (od_rwr_lsn_is_valid(client->rwr_last_lsn) != OK_RESPONSE) {
		server->rwr_wait_pending = false;
		return 0;
	}

	/* NO_THROW makes standby_replay safe on a primary. */
	uint32_t wait_timeout_ms =
		od_min(timeout_ms, od_rwr_timeout_ms(client));
	char *query = wait_iov[1].iov_base;
	kiwi_header_t *header = wait_iov[0].iov_base;
	if (wait_timeout_ms == UINT32_MAX) {
		od_snprintf(
			query, OD_RWR_WAIT_QUERY_SIZE,
			"WAIT FOR LSN '%s' WITH (MODE 'standby_replay', NO_THROW)",
			client->rwr_last_lsn);
	} else {
		od_snprintf(
			query, OD_RWR_WAIT_QUERY_SIZE,
			"WAIT FOR LSN '%s' WITH (MODE 'standby_replay', TIMEOUT '%ums', NO_THROW)",
			client->rwr_last_lsn, wait_timeout_ms);
	}

	size_t query_len = strlen(query) + 1;
	header->type = KIWI_FE_QUERY;
	kiwi_header_set_size(header, sizeof(*header) + query_len);
	wait_iov[0].iov_len = sizeof(*header);
	wait_iov[1].iov_len = query_len;
	return 1;
}

od_frontend_status_t od_rwr_wait_query_complete(od_client_t *client)
{
	client->server->rwr_wait_pending = false;
	return od_service_stream_server_until_rfq(client->server,
						  1 /* ignore errors */,
						  UINT32_MAX,
						  OD_WAIT_QUERY_SERVER_READ);
}
