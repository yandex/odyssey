
/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <odyssey.h>

#include <machinarium/machinarium.h>

#include <reset.h>
#include <server.h>
#include <route.h>
#include <backend.h>
#include <instance.h>
#include <global.h>
#include <query.h>
#include <cancel.h>
#include <stream.h>
#include <wait_event.h>
#include <rwr.h>

#define RESET_COMMENT "/* odyssey reset */"

int od_reset(od_server_t *server)
{
	od_instance_t *instance = server->global->instance;
	od_route_t *route = server->route;

	if (server->oom) {
		od_debug(&instance->logger, server->client, server,
			 "server in oom mode, closing and drop connection");
		od_instance_reset_reason_inc(instance, OD_RESET_REASON_OOM);
		goto drop;
	}

	if (server->cached_plan_broken) {
		od_debug(
			&instance->logger, server->client, server,
			"server has broken cached plan, closing and drop connection");
		od_instance_reset_reason_inc(
			instance, OD_RESET_REASON_CACHED_PLAN_BROKEN);
		goto drop;
	}

	/* server left in copy mode
	 * check that number of received CopyIn/CopyOut Responses 
	 * is equal to number received CopyDone msgs.
	 * it is indeed very strange situation if this numbers difference
	 * is more that 1 (in absolute value).
	 */
	if (server->copy_mode) {
		od_debug(&instance->logger, server->client, server,
			 "server left in copy, closing and drop connection");
		od_instance_reset_reason_inc(instance,
					     OD_RESET_REASON_COPY_MODE);
		goto drop;
	}

	if (server->msg_broken) {
		od_debug(
			&instance->logger, server->client, server,
			"server left with partly-read message, closing and drop connection");
		od_instance_reset_reason_inc(instance,
					     OD_RESET_REASON_MSG_BROKEN);
		goto drop;
	}

	if (server->xproto_mode) {
		/*
		 * Server is left in extended-query pipeline mode.
		 *
		 * Sending DISCARD ALL on such backend would fail with
		 * "DISCARD ALL cannot be executed within a pipeline",
		 * so the backend cannot be reused. Cancel outstanding
		 * queries to release the backend resources in pg, then
		 * drop the connection.
		 */
		if (route->rule->pool->cancel) {
			/*
			 * if query already completed on backend
			 * then cancel will do nothing, so it is ok to send
			 * cancel unconditionally
			 */
			int rc = od_cancel(server->global,
					   server->endpoint->storage,
					   od_server_pool_address(server),
					   &server->key, &server->id);
			if (rc == NOT_OK_RESPONSE) {
				goto error;
			}
		}

		od_debug(
			&instance->logger, server->client, server,
			"server left in extended-query pipeline, closing and drop connection");
		od_instance_reset_reason_inc(instance,
					     OD_RESET_REASON_XPROTO_MODE);
		goto drop;
	}

	/* support route rollback off */
	if (!route->rule->pool->rollback) {
		if (server->is_transaction) {
			od_debug(&instance->logger, server->client, server,
				 "in active transaction, closing");
			od_instance_reset_reason_inc(
				instance, OD_RESET_REASON_IN_TRANSACTION);
			goto drop;
		}
	}

	uint32_t reset_timeout_ms = UINT32_MAX;
	if (route->rule->pool->reset_timeout_ms > 0 &&
	    route->rule->pool->reset_timeout_ms < UINT32_MAX) {
		reset_timeout_ms =
			(uint32_t)route->rule->pool->reset_timeout_ms;
	}

	/*
	 * Server is not synchronized.
	 *
	 * Number of queries sent to server is not equal
	 * to the number of received replies.
	 * Send cancel and try wait for synchronized state
	 */
	if (!od_server_synchronized(server)) {
		if (!route->rule->pool->cancel) {
			od_debug(&instance->logger, server->client, server,
				 "server left in query, closing");
			od_instance_reset_reason_inc(
				instance, OD_RESET_REASON_LEFT_IN_QUERY);
			goto drop;
		}

		/*
		 * if query already completed on backend
		 * then cancel will do nothing, so it is ok to send
		 * cancel unconditionally
		 */
		int rc = od_cancel(server->global, server->endpoint->storage,
				   od_server_pool_address(server), &server->key,
				   &server->id);
		if (rc == NOT_OK_RESPONSE) {
			goto error;
		}

		od_frontend_status_t st = od_service_stream_server_until_rfq(
			server, 1 /* ignore_errors */, reset_timeout_ms,
			OD_WAIT_RESET_SERVER_READ);
		if (st != OD_OK) {
			od_debug(
				&instance->logger, server->client, server,
				"rfq waiting failed - closing, status = %d (%s)",
				st, od_frontend_status_to_str(st));
			od_instance_reset_reason_inc(
				instance, OD_RESET_REASON_RFQ_WAIT_FAILED);
			goto drop;
		}

		/* still not synchronized - give up */
		if (!od_server_synchronized(server)) {
			od_debug(
				&instance->logger, server->client, server,
				"sync failed, server left in query (sync_reply = %" PRIu64
				", sync_request = %" PRIu64 ") - closing",
				server->sync_reply, server->sync_request);
			od_instance_reset_reason_inc(
				instance, OD_RESET_REASON_SYNC_FAILED);
			goto drop;
		}
	}

	int rc;

	/* send rollback in case server has an active
	 * transaction running */
	if (route->rule->pool->rollback) {
		if (server->is_transaction) {
			char query_rlb[] = RESET_COMMENT "ROLLBACK";
			rc = od_backend_query(server, query_rlb, NULL,
					      sizeof(query_rlb),
					      reset_timeout_ms, NULL, NULL);
			if (rc == NOT_OK_RESPONSE) {
				goto error;
			}
			od_assert(!server->is_transaction);
		}
	}

	/* send DISCARD ALL */
	if (route->rule->pool->discard) {
		char query_discard[] = RESET_COMMENT "DISCARD ALL";
		rc = od_backend_query(server, query_discard, NULL,
				      sizeof(query_discard), reset_timeout_ms,
				      NULL, NULL);
		if (rc == NOT_OK_RESPONSE) {
			goto error;
		}
	}

	/* send smart discard */
	if (route->rule->pool->smart_discard &&
	    route->rule->pool->discard_query == NULL) {
		char query_discard[] = RESET_COMMENT
			"SET SESSION AUTHORIZATION DEFAULT;RESET ALL;CLOSE ALL;UNLISTEN *;SELECT pg_advisory_unlock_all();DISCARD PLANS;DISCARD SEQUENCES;DISCARD TEMP;";
		rc = od_backend_query(server, query_discard, NULL,
				      sizeof(query_discard), reset_timeout_ms,
				      NULL, NULL);
		if (rc == NOT_OK_RESPONSE) {
			goto error;
		}
	}
	if (route->rule->pool->discard_query != NULL) {
		rc = od_backend_query(
			server, route->rule->pool->discard_query, NULL,
			strlen(route->rule->pool->discard_query) + 1,
			reset_timeout_ms, NULL, NULL);
		if (rc == NOT_OK_RESPONSE) {
			goto error;
		}
	}

	/* evict reserved prepared statements over the configured limit */
	if (route->rule->pool->reserve_prepared_statement &&
	    route->rule->pool->server_pstmt_cache_size > 0 &&
	    od_server_pstmt_count(server) >
		    (size_t)route->rule->pool->server_pstmt_cache_size) {
		machine_msg_t *stream = machine_msg_create(0);
		if (stream == NULL) {
			goto error;
		}

		int evicted = od_server_pstmt_evict_overflow(
			server,
			(size_t)route->rule->pool->server_pstmt_cache_size,
			stream);
		if (evicted < 0) {
			machine_msg_free(stream);
			goto error;
		}

		if (evicted > 0) {
			machine_msg_t *sync = kiwi_fe_write_sync(stream);
			if (sync == NULL) {
				machine_msg_free(stream);
				goto error;
			}

			rc = od_io_write(&server->io, sync, reset_timeout_ms,
					 OD_WAIT_RESET_SERVER_WRITE);
			machine_msg_free(sync);
			if (rc != 0) {
				goto error;
			}

			od_server_sync_request(server, 1);

			od_frontend_status_t st =
				od_service_stream_server_until_rfq(
					server, 1 /* ignore_errors */,
					reset_timeout_ms,
					OD_WAIT_RESET_SERVER_READ);
			if (st != OD_OK) {
				goto error;
			}
		} else {
			machine_msg_free(stream);
		}
	}

	/* Capture after cleanup, before this backend can serve another client.
	 * Do not infer writes from SQL: functions, batches and extended queries
	 * can all advance WAL without being classified by the query parser. */
	if (od_rwr_capture_lsn(server->client, server) != OK_RESPONSE) {
		goto error;
	}

	if (od_readahead_unread(&server->io.readahead) > 0) {
		od_error(
			&instance->logger, server->client, server,
			"server left with some bytes in readahead after reset, closing and drop connection");
		goto error;
	}

	/* ready */
	return 1;
drop:
	return 0;
error:
	atomic_fetch_add_explicit(&instance->reset_errors, 1,
				  memory_order_relaxed);
	return -1;
}
