#pragma once

/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

/*
 * Virtual portals: the query is answered by odyssey itself or rewritten
 * for the backend (see virtual.c). The caller initializes, writes and frees
 * the portal; try_virtual_process_query() only fills it.
 */

#include <odyssey.h>

#include <machinarium/msg.h>
#include <sys/uio.h>

#include <status.h>
#include <query.h>
#include <tuple_table_slot.h>

#define OD_VIRTUAL_QUERY_IOV_PREFIX 5
#define OD_VIRTUAL_QUERY_IOV_MAX 5
#define OD_VIRTUAL_QUERY_BUFFER_SIZE 128

typedef struct {
	/* tuples for SHOW-like answers; NULL when the answer has none */
	od_tuple_table_slot_t *tts;

	/*
	 * the portal payload as already assembled protocol messages,
	 * in the wire order; any of them may be absent:
	 *
	 *   NOTICE "processed virtually by odyssey"
	 *   RowDescription + DataRows   (SHOW-like answers)
	 *   CommandComplete            (or ErrorResponse on a reject)
	 *   EmptyQueryResponse          (an empty query, ";")
	 *   ReadyForQuery              (assembled on the write path,
	 *                               as the tx status is live)
	 */
	machine_msg_t *notice;
	machine_msg_t *command_complete;
	machine_msg_t *error;
	machine_msg_t *empty;

	/* Reserve space for the optional RWR query and rewritten simple query. */
	struct iovec query_iov[OD_VIRTUAL_QUERY_IOV_PREFIX +
			       OD_VIRTUAL_QUERY_IOV_MAX];
	size_t query_iov_count;
	size_t query_body_size;
	char query_storage[OD_VIRTUAL_QUERY_BUFFER_SIZE];

	/*
	 * ReadyForQuery transaction status; when zero, it is taken from
	 * the server the client is attached to (BEGIN forces its own)
	 */
	uint8_t txstatus_force;
} od_virtual_portal_t;

static inline int od_portal_has_query(const od_virtual_portal_t *portal)
{
	return portal->query_iov_count != 0;
}

void virtual_portal_init(od_virtual_portal_t *portal);
void virtual_portal_free(od_virtual_portal_t *portal);

od_frontend_status_t
od_virtual_portal_write_reply(od_client_t *client,
			      const od_virtual_portal_t *portal);

od_frontend_status_t try_virtual_process_query(od_client_t *client,
					       const char *query,
					       uint32_t query_len,
					       od_virtual_portal_t *portal,
					       uint32_t timeout_ms);
