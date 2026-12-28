#pragma once

/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <types.h>
#include <status.h>
#include <client.h>
#include <kiwi/kiwi.h>
#include <sys/uio.h>

#define OD_RWR_WAIT_QUERY_SIZE 160

/*
 * Read-your-writes consistency (SET odyssey.rwr_consistent = on, or
 * startup options = '-c odyssey.rwr_consistent=on'):
 *
 * Before returning a primary connection to the pool in od_reset, capture
 * pg_current_wal_insert_lsn() on the primary. When attaching to a replica,
 * run WAIT FOR LSN '<lsn>' before the next batch of client commands, so the
 * read observes all the writes done so far.
 *
 * WAIT FOR LSN uses rwr_wait_timeout as its server-side timeout
 * (milliseconds; 0 = no limit). A rule overrides the global value. Timeout
 * is passed with NO_THROW, so a replica that has not caught up yet can still
 * serve the client query.
 *
 * Capture and wait are independent of SQL parsing and support both
 * simple and extended query protocols.
 */

/*
 * Capture LSN on the primary after backend cleanup. Returns
 * NOT_OK_RESPONSE only if the server connection is broken and cannot be
 * reused.
 */
od_retcode_t od_rwr_capture_lsn(od_client_t *client, od_server_t *server);

/* Prepare an internal WAIT FOR LSN Query iovec, when one is pending. */
int od_rwr_wait_query_init(od_client_t *client, uint32_t timeout_ms,
			   struct iovec wait_iov[2]);

/* Consume the internal WAIT FOR LSN response without forwarding it. */
od_frontend_status_t od_rwr_wait_query_complete(od_client_t *client);
