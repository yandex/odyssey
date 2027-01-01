#include <odyssey.h>

#include <kiwi/kiwi.h>

#include <pstmt.h>
#include <analyze.h>
#include <server.h>
#include <client.h>
#include <global.h>
#include <instance.h>
#include <backend.h>
#include <route.h>
#include <rules.h>
#include <stream.h>
#include <relay.h>
#include <xplan.h>
#include <misc.h>
#include <util.h>
#include <worker.h>
#include <wait_event.h>
#include <rwr.h>

/* max plan entries sent without a heap-allocated iovec array */
#define OD_XPLAN_IOVEC_INLINE_MAX 32

static inline kiwi_be_type_t msg_be_type(machine_msg_t *msg)
{
	kiwi_be_type_t type = *(uint8_t *)machine_msg_data(msg);

	return type;
}

static inline kiwi_fe_type_t msg_fe_type(machine_msg_t *msg)
{
	kiwi_fe_type_t type = *(uint8_t *)machine_msg_data(msg);

	return type;
}

static const char *plan_entry_type_str(od_xplan_entry_type_t type)
{
	switch (type) {
	case OD_XPLAN_FORWARD:
		return "OD_XPLAN_FORWARD";
	case OD_XPLAN_PARSE:
		return "OD_XPLAN_PARSE";
	case OD_XPLAN_PARSE_SHADOW:
		return "OD_XPLAN_PARSE_SHADOW";
	case OD_XPLAN_VIRTUAL_ERROR_RESPONSE:
		return "OD_XPLAN_VIRTUAL_ERROR_RESPONSE";
	case OD_XPLAN_VIRTUAL_CLOSE_COMPLETE:
		return "OD_XPLAN_VIRTUAL_CLOSE_COMPLETE";
	case OD_XPLAN_VIRTUAL_PARSE_COMPLETE:
		return "OD_XPLAN_VIRTUAL_PARSE_COMPLETE";
	case OD_XPLAN_VIRTUAL_COMMAND_COMPLETE:
		return "OD_XPLAN_VIRTUAL_COMMAND_COMPLETE";
	case OD_XPLAN_HIDDEN_CLOSE:
		return "OD_XPLAN_HIDDEN_CLOSE";
	case OD_XPLAN_PARSE_ENSURE:
		return "OD_XPLAN_PARSE_ENSURE";
	case OD_XPLAN_DEFERRED_BEGIN:
		return "OD_XPLAN_DEFERRED_BEGIN";
	default:
		od_abort();
	}
}

static machine_msg_t *plan_entry_backend_msg(od_xplan_entry_t *entry)
{
	switch (entry->type) {
	case OD_XPLAN_FORWARD:
		if (entry->srvmsg != NULL) {
			return entry->srvmsg;
		} else if (entry->clmsg != NULL) {
			return entry->clmsg;
		} else {
			od_abort();
		}
		break;
	case OD_XPLAN_PARSE:
	case OD_XPLAN_PARSE_SHADOW:
	case OD_XPLAN_HIDDEN_CLOSE:
	case OD_XPLAN_PARSE_ENSURE:
		if (entry->srvmsg != NULL) {
			return entry->srvmsg;
		}
		od_abort();
		break;
	case OD_XPLAN_DEFERRED_BEGIN:
		return entry->clmsg;
	case OD_XPLAN_VIRTUAL_ERROR_RESPONSE:
	case OD_XPLAN_VIRTUAL_PARSE_COMPLETE:
	case OD_XPLAN_VIRTUAL_CLOSE_COMPLETE:
	case OD_XPLAN_VIRTUAL_COMMAND_COMPLETE:
		return NULL;
	default:
		od_abort();
	}
}

static const char *plan_delta_type_str(od_xplan_delta_type_t type)
{
	switch (type) {
	case OD_XPLAN_DELTA_NONE:
		return "OD_XPLAN_DELTA_NONE";
	case OD_XPLAN_DELTA_ADD_BOTH:
		return "OD_XPLAN_DELTA_ADD_BOTH";
	case OD_XPLAN_DELTA_ADD_CLIENT_ONLY:
		return "OD_XPLAN_DELTA_ADD_CLIENT_ONLY";
	case OD_XPLAN_DELTA_ADD_SERVER_ONLY:
		return "OD_XPLAN_DELTA_ADD_SERVER_ONLY";
	case OD_XPLAN_DELTA_REMOVE_SERVER_ONLY:
		return "OD_XPLAN_DELTA_REMOVE_SERVER_ONLY";
	case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY:
		return "OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY";
	case OD_XPLAN_DELTA_REMOVE_ALL:
		return "OD_XPLAN_DELTA_REMOVE_ALL";
	case OD_XPLAN_DELTA_REMOVE_CLIENT_ALL:
		return "OD_XPLAN_DELTA_REMOVE_CLIENT_ALL";
	case OD_XPLAN_DELTA_ADD_PORTAL:
		return "OD_XPLAN_DELTA_ADD_PORTAL";
	case OD_XPLAN_DELTA_REMOVE_PORTAL:
		return "OD_XPLAN_DELTA_REMOVE_PORTAL";
	case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME:
		return "OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME";
	default:
		od_abort();
	}
}

static int plan_delta_description(od_xplan_delta_t *delta, char *out,
				  size_t max)
{
	char *pos = out;
	char *end = out + max;

	pos += od_snprintf(pos, end - pos,
			   "type=%s, client_pstmt='%s', pstmt=%s",
			   plan_delta_type_str(delta->type),
			   delta->client_pstmt ? delta->client_pstmt : "(null)",
			   delta->pstmt ? delta->pstmt->name : "(null)");

	if (delta->portal_name) {
		pos += od_snprintf(pos, end - pos, ", portal='%s'",
				   delta->portal_name);
	}

	return pos - out;
}

static int plan_entry_description(od_xplan_entry_t *entry, char *out,
				  size_t max)
{
	char *pos = out;
	char *end = out + max;
	pos += od_snprintf(pos, end - pos, "[");

	pos += od_snprintf(pos, end - pos, "%s",
			   plan_entry_type_str(entry->type));

	machine_msg_t *bmsg = plan_entry_backend_msg(entry);
	if (bmsg != NULL) {
		pos += od_snprintf(pos, end - pos, ", bmsg=%c",
				   msg_fe_type(bmsg));
	}

	pos += od_snprintf(pos, end - pos, ", delta=(");
	pos += plan_delta_description(&entry->delta, pos, end - pos);
	pos += od_snprintf(pos, end - pos, ")]");

	return pos - out;
}

static inline machine_msg_t *pstmt_already_exists_msg(const char *name)
{
	char buf[OD_QRY_MAX_SZ];
	int len = od_snprintf(buf, sizeof(buf),
			      "prepared statement \"%s\" already exists", name);

	return kiwi_be_write_error(NULL, KIWI_DUPLICATE_PSTATEMENT, buf, len);
}

static void plan_entry_destroy(void *a)
{
	od_xplan_entry_t *entry = a;

	/* entry->clmsg is owned by xbuf, no free */

	machine_msg_free_safe(entry->srvmsg);
	machine_msg_free_safe(entry->vresp);

	/*
	 * no need to destroy delta:
	 * - client name points into clmsg (owned by xbuf)
	 * - pstmt points to the global hashmap
	 *
	 * exception: for OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME the
	 * client_pstmt is an owned NUL-terminated copy (see plan_execute),
	 * free it here
	 */
	if (entry->delta.type == OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME) {
		od_free((void *)entry->delta.client_pstmt);
	}

	if (entry->delta.pstmt != NULL) {
		od_pstmt_unref(entry->delta.pstmt);
	}

	memset(entry, 0, sizeof(od_xplan_entry_t));
}

static void entry_init_internal(od_xplan_entry_t *e, od_xplan_entry_type_t type,
				machine_msg_t *clmsg, machine_msg_t *srvmsg,
				machine_msg_t *vresp,
				od_xplan_delta_type_t delta_type,
				const char *client_pstmt, od_pstmt_t *pstmt,
				const char *portal_name)
{
	memset(e, 0, sizeof(od_xplan_entry_t));

	e->type = type;
	e->clmsg = clmsg;
	e->srvmsg = srvmsg;
	e->vresp = vresp;

	e->delta.type = delta_type;
	e->delta.client_pstmt = client_pstmt;
	e->delta.pstmt = pstmt;
	e->delta.portal_name = portal_name;

	if (client_pstmt != NULL) {
		e->delta.client_pstmt_hash = od_hm_name_hash(
			client_pstmt, (uint32_t)strlen(client_pstmt) + 1);
	}
	if (portal_name != NULL) {
		e->delta.portal_name_hash = od_hm_name_hash(
			portal_name, (uint32_t)strlen(portal_name) + 1);
	}

	if (e->delta.pstmt != NULL) {
		od_pstmt_ref(e->delta.pstmt);
	}
}

static void entry_init_fwd(od_xplan_entry_t *e, machine_msg_t *original,
			   machine_msg_t *rewritten,
			   od_xplan_delta_type_t delta_type,
			   const char *client_pstmt, od_pstmt_t *pstmt)
{
	entry_init_internal(e, OD_XPLAN_FORWARD, original, rewritten, NULL,
			    delta_type, client_pstmt, pstmt, NULL);
}

static void entry_init_fwd_no_delta(od_xplan_entry_t *e,
				    machine_msg_t *original,
				    machine_msg_t *rewritten)
{
	entry_init_fwd(e, original, rewritten, OD_XPLAN_DELTA_NONE, NULL, NULL);
}

static void entry_init_parse(od_xplan_entry_t *e, const char *client_pstmt,
			     od_pstmt_t *pstmt, machine_msg_t *original,
			     machine_msg_t *rewritten)
{
	entry_init_internal(e, OD_XPLAN_PARSE, original, rewritten, NULL,
			    OD_XPLAN_DELTA_ADD_BOTH, client_pstmt, pstmt, NULL);
}

static void entry_init_parse_shadow(od_xplan_entry_t *e, od_pstmt_t *pstmt,
				    machine_msg_t *original,
				    machine_msg_t *inserted_parse)
{
	entry_init_internal(e, OD_XPLAN_PARSE_SHADOW, original, inserted_parse,
			    NULL, OD_XPLAN_DELTA_ADD_SERVER_ONLY, NULL, pstmt,
			    NULL);
}

static void entry_init_hidden_close(od_xplan_entry_t *e, od_pstmt_t *pstmt,
				    machine_msg_t *inserted_close)
{
	entry_init_internal(e, OD_XPLAN_HIDDEN_CLOSE, NULL, inserted_close,
			    NULL, OD_XPLAN_DELTA_REMOVE_SERVER_ONLY, NULL,
			    pstmt, NULL);
}

static void entry_init_parse_ensure(od_xplan_entry_t *e, od_pstmt_t *pstmt,
				    machine_msg_t *original,
				    machine_msg_t *inserted_parse)
{
	entry_init_internal(e, OD_XPLAN_PARSE_ENSURE, original, inserted_parse,
			    NULL, OD_XPLAN_DELTA_ADD_SERVER_ONLY, NULL, pstmt,
			    NULL);
}

static void entry_init_virtual_error_response(od_xplan_entry_t *e,
					      machine_msg_t *original,
					      machine_msg_t *msg)
{
	entry_init_internal(e, OD_XPLAN_VIRTUAL_ERROR_RESPONSE, original, NULL,
			    msg, OD_XPLAN_DELTA_NONE, NULL, NULL, NULL);
}

static void entry_init_virtual_parse_complete(od_xplan_entry_t *e,
					      const char *client_pstmt,
					      od_pstmt_t *pstmt,
					      machine_msg_t *original)
{
	entry_init_internal(e, OD_XPLAN_VIRTUAL_PARSE_COMPLETE, original, NULL,
			    NULL /* no virtual msg - const seq of bytes */,
			    OD_XPLAN_DELTA_ADD_CLIENT_ONLY, client_pstmt, pstmt,
			    NULL);
}

static void entry_init_virtual_close_complete(od_xplan_entry_t *e,
					      const char *client_pstmt,
					      machine_msg_t *original)
{
	entry_init_internal(e, OD_XPLAN_VIRTUAL_CLOSE_COMPLETE, original, NULL,
			    NULL /* no virtual msg - const seq of bytes */,
			    OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY, client_pstmt,
			    NULL, NULL);
}

static void entry_init_deferred_begin(od_xplan_entry_t *e, machine_msg_t *begin)
{
	od_assert(msg_fe_type(begin) == KIWI_FE_QUERY);

	entry_init_internal(e, OD_XPLAN_DEFERRED_BEGIN, begin, NULL, NULL,
			    OD_XPLAN_DELTA_NONE, NULL, NULL, NULL);
}

/*
 * Forward (e.g. Bind) that also adds a portal -> pstmt mapping on client.
 */
static void entry_init_fwd_portal(od_xplan_entry_t *e, machine_msg_t *original,
				  machine_msg_t *rewritten,
				  const char *portal_name, od_pstmt_t *pstmt)
{
	entry_init_internal(e, OD_XPLAN_FORWARD, original, rewritten, NULL,
			    OD_XPLAN_DELTA_ADD_PORTAL, NULL, pstmt,
			    portal_name);
}

/*
 * Virtual CommandComplete for a virtualized Execute (DEALLOCATE).
 * Combines multiple deltas:
 * - REMOVE_CLIENT_ALL for DEALLOCATE ALL
 * - REMOVE_CLIENT_ONLY_BY_NAME for DEALLOCATE name
 *
 * DISCARD ALL is NOT virtualized (forwarded to server), so it never
 * goes through this path.
 *
 * vcc_data/vcc_len is a pre-built CommandComplete wire packet,
 * points to a static array, not owned.
 */
static void entry_init_virtual_command_complete(
	od_xplan_entry_t *e, machine_msg_t *original,
	od_xplan_delta_type_t delta_type, const char *client_pstmt,
	const char *portal_name, const uint8_t *vcc_data, size_t vcc_len)
{
	entry_init_internal(e, OD_XPLAN_VIRTUAL_COMMAND_COMPLETE, original,
			    NULL, NULL, delta_type, client_pstmt, NULL,
			    portal_name);
	e->vcc_data = vcc_data;
	e->vcc_len = vcc_len;
}

static int xplan_append(od_xplan_t *xp, const od_xplan_entry_t *e)
{
	return mm_vector_append(&xp->entries, e);
}

static inline od_frontend_status_t
xplan_append_fwd(od_xplan_t *xp, machine_msg_t *original,
		 machine_msg_t *rewritten, od_xplan_delta_type_t delta_type,
		 const char *client_pstmt, od_pstmt_t *pstmt)
{
	od_xplan_entry_t e;
	entry_init_fwd(&e, original, rewritten, delta_type, client_pstmt,
		       pstmt);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_fwd_no_delta(od_xplan_t *xp, machine_msg_t *original,
			  machine_msg_t *rewritten)
{
	od_xplan_entry_t e;
	entry_init_fwd_no_delta(&e, original, rewritten);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

/*
 * forward an Execute (or similar) with OD_XPLAN_DELTA_NONE, but attach
 * pstmt so that delta_apply can inspect pstmt->query_ctx after the
 * server replies (e.g. to clear backend_pin on UNLISTEN *).
 */
static inline od_frontend_status_t
xplan_append_fwd_with_pstmt(od_xplan_t *xp, machine_msg_t *original,
			    od_pstmt_t *pstmt)
{
	od_xplan_entry_t e;
	entry_init_fwd(&e, original, NULL /* no rewrite */, OD_XPLAN_DELTA_NONE,
		       NULL, pstmt);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_parse(od_xplan_t *xp, const char *client_pstmt, od_pstmt_t *pstmt,
		   machine_msg_t *original, machine_msg_t *rewritten)
{
	od_xplan_entry_t e;
	entry_init_parse(&e, client_pstmt, pstmt, original, rewritten);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_parse_shadow(od_xplan_t *xp, od_pstmt_t *pstmt,
			  machine_msg_t *original,
			  machine_msg_t *inserted_parse)
{
	od_xplan_entry_t e;
	entry_init_parse_shadow(&e, pstmt, original, inserted_parse);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_parse_ensure(od_xplan_t *xp, od_pstmt_t *pstmt,
			  machine_msg_t *original,
			  machine_msg_t *inserted_parse)
{
	od_xplan_entry_t e;
	entry_init_parse_ensure(&e, pstmt, original, inserted_parse);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t xplan_append_hidden_close(od_xplan_t *xp,
							     od_pstmt_t *pstmt)
{
	machine_msg_t *cmsg =
		kiwi_fe_write_close(NULL, KIWI_FE_CLOSE_PREPARED_STATEMENT,
				    (char *)pstmt->name,
				    (int)strlen(pstmt->name) + 1);
	if (cmsg == NULL) {
		return OD_EOOM;
	}

	od_xplan_entry_t e;
	entry_init_hidden_close(&e, pstmt, cmsg);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		machine_msg_free(cmsg);
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_virtual_error_response(od_xplan_t *xp, machine_msg_t *original,
				    machine_msg_t *msg)
{
	od_xplan_entry_t e;
	entry_init_virtual_error_response(&e, original, msg);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_virtual_parse_complete(od_xplan_t *xp, const char *client_pstmt,
				    od_pstmt_t *pstmt, machine_msg_t *original)
{
	od_xplan_entry_t e;
	entry_init_virtual_parse_complete(&e, client_pstmt, pstmt, original);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_virtual_close_complete(od_xplan_t *xp, const char *client_pstmt,
				    machine_msg_t *original)
{
	od_xplan_entry_t e;
	entry_init_virtual_close_complete(&e, client_pstmt, original);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_deferred_begin(od_xplan_t *xp, machine_msg_t *begin)
{
	od_xplan_entry_t e;
	entry_init_deferred_begin(&e, begin);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t
xplan_append_fwd_portal(od_xplan_t *xp, machine_msg_t *original,
			machine_msg_t *rewritten, const char *portal_name,
			od_pstmt_t *pstmt)
{
	od_xplan_entry_t e;
	entry_init_fwd_portal(&e, original, rewritten, portal_name, pstmt);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

static inline od_frontend_status_t xplan_append_virtual_command_complete(
	od_xplan_t *xp, machine_msg_t *original,
	od_xplan_delta_type_t delta_type, const char *client_pstmt,
	const char *portal_name, const uint8_t *vcc_data, size_t vcc_len)
{
	od_xplan_entry_t e;
	entry_init_virtual_command_complete(&e, original, delta_type,
					    client_pstmt, portal_name, vcc_data,
					    vcc_len);

	int rc = xplan_append(xp, &e);
	if (rc != 0) {
		return OD_EOOM;
	}

	return OD_OK;
}

void od_xplan_init(od_xplan_t *xp)
{
	memset(xp, 0, sizeof(od_xplan_t));

	mm_vector_init(&xp->entries, sizeof(od_xplan_entry_t),
		       plan_entry_destroy);
}

void od_xplan_destroy(od_xplan_t *xp)
{
	od_xplan_clear(xp);

	mm_vector_destroy(&xp->entries);
}

void od_xplan_clear(od_xplan_t *xp)
{
	/* TODO: do not ignore error? */
	mm_vector_clear(&xp->entries);
	mm_vector_shrink_to_fit(&xp->entries);
	xp->errored = 0;
}

static od_pstmt_t *plan_client_get_pstmt(od_xplan_t *xp, od_client_t *client,
					 const char *pstmt_name,
					 mm_hash_t pstmt_name_hash)
{
	/*
	 * searching from newest state to oldest,
	 * this means to search from tail to head of the plan deltas
	 * and then on commited pstmts hashmap
	 *
	 * should not ref the returned pstmt because
	 * it is already referenced by client or some plan entry
	 */

	for (int i = (int)mm_vector_size(&xp->entries) - 1; i >= 0; --i) {
		od_xplan_entry_t *e = mm_vector_get(&xp->entries, (size_t)i);
		od_xplan_delta_t *delta = &e->delta;

		switch (delta->type) {
		case OD_XPLAN_DELTA_ADD_SERVER_ONLY:
		case OD_XPLAN_DELTA_REMOVE_SERVER_ONLY:
		case OD_XPLAN_DELTA_NONE:
		case OD_XPLAN_DELTA_ADD_PORTAL:
		case OD_XPLAN_DELTA_REMOVE_PORTAL:
			/* non-client pstmts op */
			break;

		case OD_XPLAN_DELTA_ADD_CLIENT_ONLY:
			/* fallthrough */
		case OD_XPLAN_DELTA_ADD_BOTH:
			if (delta->client_pstmt_hash == pstmt_name_hash &&
			    strcmp(pstmt_name, delta->client_pstmt) == 0) {
				/* found adding of the pstmt */
				return delta->pstmt;
			}
			break;

		case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY:
			if (delta->client_pstmt_hash == pstmt_name_hash &&
			    strcmp(pstmt_name, delta->client_pstmt) == 0) {
				/* found removing of the pstmt */
				return NULL;
			}
			break;

		case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME:
			if (delta->client_pstmt_hash == pstmt_name_hash &&
			    strcmp(pstmt_name, delta->client_pstmt) == 0) {
				/* found removing of the pstmt */
				return NULL;
			}
			break;

		case OD_XPLAN_DELTA_REMOVE_ALL:
		case OD_XPLAN_DELTA_REMOVE_CLIENT_ALL:
			/* all pstmts was removed, including this */
			return NULL;

		default:
			od_abort();
		}
	}

	return od_client_get_pstmt_hash(client, pstmt_name, pstmt_name_hash);
}

static od_pstmt_t *plan_client_get_portal(od_xplan_t *xp, od_client_t *client,
					  const char *portal_name,
					  mm_hash_t portal_name_hash)
{
	/*
	 * searching from newest state to oldest,
	 * this means to search from tail to head of the plan deltas
	 * and then on commited portals hashmap
	 *
	 * should not ref the returned pstmt because
	 * it is already referenced by client or some plan entry
	 */

	for (int i = (int)mm_vector_size(&xp->entries) - 1; i >= 0; --i) {
		od_xplan_entry_t *e = mm_vector_get(&xp->entries, (size_t)i);
		od_xplan_delta_t *delta = &e->delta;

		switch (delta->type) {
		case OD_XPLAN_DELTA_ADD_SERVER_ONLY:
		case OD_XPLAN_DELTA_REMOVE_SERVER_ONLY:
		case OD_XPLAN_DELTA_NONE:
		case OD_XPLAN_DELTA_ADD_BOTH:
		case OD_XPLAN_DELTA_ADD_CLIENT_ONLY:
		case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY:
		case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME:
			/* non-portal op */
			break;

		case OD_XPLAN_DELTA_ADD_PORTAL:
			if (delta->portal_name_hash == portal_name_hash &&
			    strcmp(portal_name, delta->portal_name) == 0) {
				/* found portal -> pstmt mapping */
				return delta->pstmt;
			}
			break;

		case OD_XPLAN_DELTA_REMOVE_PORTAL:
			if (delta->portal_name_hash == portal_name_hash &&
			    strcmp(portal_name, delta->portal_name) == 0) {
				/* found removing of the portal */
				return NULL;
			}
			break;

		case OD_XPLAN_DELTA_REMOVE_ALL:
		case OD_XPLAN_DELTA_REMOVE_CLIENT_ALL:
			/* all portals was removed, including this */
			return NULL;

		default:
			od_abort();
		}
	}

	return od_client_get_portal_hash(client, portal_name, portal_name_hash);
}

static int plan_client_pstmt_exists(od_xplan_t *xp, od_client_t *client,
				    const char *pstmt_name,
				    mm_hash_t pstmt_name_hash)
{
	return plan_client_get_pstmt(xp, client, pstmt_name, pstmt_name_hash) !=
	       NULL;
}

static int plan_server_has_pstmt(od_xplan_t *xp, od_server_t *server,
				 const od_pstmt_t *pstmt)
{
	/*
	 * searching from newest state to oldest,
	 * this means to search from tail to head of the plan deltas
	 * and then on commited pstmts hashmap
	 */

	for (int i = (int)mm_vector_size(&xp->entries) - 1; i >= 0; --i) {
		od_xplan_entry_t *e = mm_vector_get(&xp->entries, (size_t)i);
		od_xplan_delta_t *delta = &e->delta;

		switch (delta->type) {
		case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY:
		case OD_XPLAN_DELTA_ADD_CLIENT_ONLY:
		case OD_XPLAN_DELTA_NONE:
		case OD_XPLAN_DELTA_ADD_PORTAL:
		case OD_XPLAN_DELTA_REMOVE_PORTAL:
		case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME:
		case OD_XPLAN_DELTA_REMOVE_CLIENT_ALL:
			/* non-server pstmts op */
			break;

		case OD_XPLAN_DELTA_REMOVE_SERVER_ONLY:
			/*
			 * the hidden Close is always planned right
			 * before the real Parse re-registering the
			 * same pstmt, so the adding delta below is
			 * found first; nothing to do here
			 */
			break;

		case OD_XPLAN_DELTA_ADD_SERVER_ONLY:
			/* fallthrough */
		case OD_XPLAN_DELTA_ADD_BOTH:
			/* XXX: check by pointers comparison? */
			if (strcmp(pstmt->name, delta->pstmt->name) == 0) {
				/* found adding of the pstmt */
				return 1;
			}
			break;

		case OD_XPLAN_DELTA_REMOVE_ALL:
			/* all pstmts was removed, including this */
			return 0;

		default:
			od_abort();
		}
	}

	return od_server_has_pstmt(server, pstmt);
}

static inline od_frontend_status_t
plan_predeploy_pstmt_impl(od_xplan_t *xp, od_server_t *server,
			  machine_msg_t *clmsg, od_pstmt_t *pstmt, int err_fwd)
{
	if (plan_server_has_pstmt(xp, server, pstmt)) {
		return OD_OK;
	}

	machine_msg_t *pmsg = od_pstmt_parse_of(pstmt);
	if (pmsg == NULL) {
		return OD_EOOM;
	}

	if (err_fwd) {
		return xplan_append_parse_ensure(xp, pstmt, clmsg, pmsg);
	}

	return xplan_append_parse_shadow(xp, pstmt, clmsg, pmsg);
}

static inline od_frontend_status_t plan_predeploy_pstmt(od_xplan_t *xp,
							od_server_t *server,
							machine_msg_t *clmsg,
							od_pstmt_t *pstmt)
{
	return plan_predeploy_pstmt_impl(xp, server, clmsg, pstmt, 0);
}

static od_frontend_status_t plan_parse(od_relay_t *relay, od_xplan_t *xp,
				       od_xbuf_msg_t *m)
{
	od_client_t *client = relay->client;
	od_server_t *server = client->server;
	od_instance_t *instance = client->global->instance;
	od_frontend_status_t st;

	machine_msg_t *msg = m->msg;
	uint32_t pstmt_name_len;
	char *pstmt_name = od_pstmt_name_from_parse_len(msg, &pstmt_name_len);
	if (pstmt_name == NULL) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}
	mm_hash_t pstmt_name_hash = od_hm_name_hash(pstmt_name, pstmt_name_len);

	od_pstmt_desc_t desc = od_pstmt_desc_from_parse(msg);
	if (desc.data == NULL) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}

	/*
	 * special case for unnamed stmt - it should not be check for duplication
	 * because PG allows to do smth like
	 * Parse(""), Parse(""), Parse("")
	 * without getting any error about pstmt already exists
	 */
	if (pstmt_name[0] != '\0' &&
	    plan_client_pstmt_exists(xp, client, pstmt_name, pstmt_name_hash)) {
		machine_msg_t *vresp = pstmt_already_exists_msg(pstmt_name);
		if (vresp == NULL) {
			return OD_EOOM;
		}

		return xplan_append_virtual_error_response(xp, msg, vresp);
	}

	od_global_pstmt_map_t *global_pstmts =
		od_instance_get_pstmts_map(instance);
	od_linear_alloc_t *arena = od_worker_get_local_linear_alloc();
	od_pstmt_t *pstmt = od_pstmt_create_or_get(
		global_pstmts, desc, arena, &instance->config.query_parsing);
	if (pstmt == NULL) {
		return OD_EOOM;
	}
	/* we now hold the ref to pstmt */

	od_query_ctx_t parsed_ctx = { 0 };
	const od_query_ctx_t *ctx = od_sql_parse_for_analysis(
		client, desc.data, strlen(desc.data), pstmt, &parsed_ctx);
	machine_msg_t *error = NULL;
	st = OD_OK;
	if (ctx != NULL) {
		st = od_sql_analyze(client, ctx, &error);
	}
	od_query_ctx_reset(&parsed_ctx);
	if (st != OD_OK) {
		od_pstmt_unref(pstmt);
		if (st == OD_SKIP) {
			return xplan_append_virtual_error_response(xp, msg,
								   error);
		}
		return st;
	}

	if (plan_server_has_pstmt(xp, server, pstmt)) {
		if (server->is_error_tx) {
			/*
			 * PostgreSQL accepts a Parse only for transaction
			 * exit statements and rejects everything else with
			 * 25P02, so a virtual ParseComplete would hide the
			 * real backend answer, see:
			 * https://github.com/postgres/postgres/blob/REL_18_6/src/backend/tcop/postgres.c#L1491
			 * https://github.com/postgres/postgres/blob/REL_18_6/src/backend/tcop/postgres.c#L1741
			 * https://github.com/postgres/postgres/blob/REL_18_6/src/backend/tcop/postgres.c#L2248
			 *
			 * deregister the statement with an hidden Close (it
			 * also makes the duplicate check unreachable, since
			 * the re-parse runs under the same cached name) and
			 * fall through to the real Parse: the backend itself
			 * answers ParseComplete or 25P02
			 */
			st = xplan_append_hidden_close(xp, pstmt);
			if (st != OD_OK) {
				od_pstmt_unref(pstmt);
				return st;
			}
		} else {
			/*
			 * note: xplan entry will hold the ref
			 */
			st = xplan_append_virtual_parse_complete(xp, pstmt_name,
								 pstmt, msg);
			od_pstmt_unref(pstmt);
			return st;
		}
	}

	{
		machine_msg_t *pmsg = od_pstmt_parse_of(pstmt);
		if (pmsg != NULL) {
			/*
			 * note: xplan entry will hold the ref
			 */
			st = xplan_append_parse(xp, pstmt_name, pstmt, msg,
						pmsg);
		} else {
			st = OD_EOOM;
		}
	}

	od_pstmt_unref(pstmt);

	return st;
}

static od_frontend_status_t plan_describe(od_relay_t *relay, od_xplan_t *xp,
					  od_xbuf_msg_t *m)
{
	od_client_t *client = relay->client;
	od_server_t *server = client->server;

	machine_msg_t *msg = m->msg;
	char *data = machine_msg_data(msg);
	int size = machine_msg_size(msg);

	uint32_t pstmt_name_len;
	char *pstmt_name;
	int rc;
	kiwi_fe_describe_type_t type;
	rc = kiwi_be_read_describe(data, size, &pstmt_name, &pstmt_name_len,
				   &type);
	if (rc == -1) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}
	if (type == KIWI_FE_DESCRIBE_PORTAL) {
		/* skip this, we only need to rewrite statement */
		return xplan_append_fwd_no_delta(xp, msg,
						 NULL /* no rewrite */);
	}

	/*
	 * note: pstmt was returned without ref holded because
	 * it already belongs to client or some xplan entry
	 */
	od_pstmt_t *pstmt = plan_client_get_pstmt(
		xp, client, pstmt_name,
		od_hm_name_hash(pstmt_name, pstmt_name_len));
	if (pstmt == NULL) {
		/*
		 * the client never parsed this pstmt in its session, and
		 * the backend only knows odyssey_pstmt_N names - forward
		 * the original message unmodified and let the server produce
		 * the appropriate ErrorResponse
		 */
		xp->errored = 1;
		return xplan_append_fwd_no_delta(xp, msg,
						 NULL /* no rewrite */);
	}

	/* will create xplan entry with ref if needed */
	od_frontend_status_t st = plan_predeploy_pstmt(xp, server, msg, pstmt);
	if (st != OD_OK) {
		return st;
	}

	/* will create copy of name for pstmt, so no ref needed */
	machine_msg_t *dmsg = od_pstmt_describe_of(pstmt);
	if (dmsg == NULL) {
		return OD_EOOM;
	}

	/* additional ref to pstmt will be created */
	return xplan_append_fwd_no_delta(xp, msg, dmsg);
}

static od_frontend_status_t plan_close(od_relay_t *relay, od_xplan_t *xp,
				       od_xbuf_msg_t *m)
{
	/* close pstmt only on client side */
	(void)relay;

	machine_msg_t *msg = m->msg;
	char *data = machine_msg_data(msg);
	int size = machine_msg_size(msg);

	char *pstmt_name = NULL;
	uint32_t unused;
	kiwi_fe_close_type_t type;
	if (kiwi_be_read_close(data, size, &pstmt_name, &unused, &type) != 0) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}

	if (type == KIWI_FE_CLOSE_PORTAL) {
		/*
		 * close portal: forward Close to the server (so the server
		 * destroys its own portal) and remove the portal -> pstmt
		 * mapping from the client. the server replies with CloseComplete
		 * which is proxied to the client.
		 *
		 * srvmsg is NULL so plan_entry_backend_msg returns clmsg (the
		 * original message owned by xbuf) - no double free on cleanup.
		 */
		od_xplan_entry_t e;
		entry_init_internal(&e, OD_XPLAN_FORWARD, msg,
				    NULL /* srvmsg: return the original
					  * clmsg, no double free */
				    ,
				    NULL, OD_XPLAN_DELTA_REMOVE_PORTAL, NULL,
				    NULL, pstmt_name);
		int rc = xplan_append(xp, &e);
		if (rc != 0) {
			return OD_EOOM;
		}
		return OD_OK;
	} else if (type == KIWI_FE_CLOSE_PREPARED_STATEMENT) {
		return xplan_append_virtual_close_complete(xp, pstmt_name, msg);
	}

	/* let the pg format the correct error */
	return xplan_append_fwd_no_delta(xp, msg, NULL /* no rewrite */);
}

static inline machine_msg_t *rewrite_bind_msg(char *data, int size,
					      int opname_start_offset,
					      int operator_name_len,
					      const char *opname, int opnamelen)
{
	machine_msg_t *msg =
		machine_msg_create(size - operator_name_len + opnamelen);
	if (msg == NULL) {
		return msg;
	}

	char *rewrite_data = machine_msg_data(msg);

	/* packet header */
	memcpy(rewrite_data, data, opname_start_offset);
	/* prefix for opname */
	memcpy(rewrite_data + opname_start_offset, opname, opnamelen);
	/* rest of msg */
	memcpy(rewrite_data + opname_start_offset + opnamelen,
	       data + opname_start_offset + operator_name_len,
	       size - opname_start_offset - operator_name_len);
	/* set proper size to package */
	kiwi_header_set_size((kiwi_header_t *)rewrite_data,
			     size - operator_name_len + opnamelen);

	return msg;
}

static od_frontend_status_t plan_bind(od_relay_t *relay, od_xplan_t *xp,
				      od_xbuf_msg_t *m)
{
	od_client_t *client = relay->client;
	od_server_t *server = client->server;

	machine_msg_t *msg = m->msg;
	char *data = machine_msg_data(msg);
	int size = machine_msg_size(msg);

	uint32_t pstmt_name_len;
	char *pstmt_name;
	uint32_t portal_name_len;
	char *portal_name;
	int rc;
	rc = kiwi_be_read_bind_names(data, size, &portal_name, &portal_name_len,
				     &pstmt_name, &pstmt_name_len);
	if (rc == -1) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}

	/* no ref to pstmt: already owned by client map or some plan entry */
	od_pstmt_t *pstmt = plan_client_get_pstmt(
		xp, client, pstmt_name,
		od_hm_name_hash(pstmt_name, pstmt_name_len));
	if (pstmt == NULL) {
		/*
		 * the client never parsed this pstmt in its session, and
		 * the backend only knows odyssey_pstmt_N names - forward
		 * the original Bind unmodified and let the server produce
		 * the appropriate ErrorResponse (and the real ReadyForQuery
		 * tx status)
		 */
		xp->errored = 1;
		return xplan_append_fwd_no_delta(xp, msg,
						 NULL /* no rewrite */);
	}

	int pstmt_start_offset = kiwi_be_bind_opname_offset(data, size);
	if (pstmt_start_offset < 0) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}

	/* predeploy will create ref to pstmt if needed */
	od_frontend_status_t st = plan_predeploy_pstmt(xp, server, msg, pstmt);
	if (st != OD_OK) {
		return st;
	}

	machine_msg_t *bmsg =
		rewrite_bind_msg(data, size, pstmt_start_offset, pstmt_name_len,
				 pstmt->name, strlen(pstmt->name) + 1);
	if (bmsg == NULL) {
		return OD_EOOM;
	}

	/*
	 * forward the Bind and add portal -> pstmt mapping on client.
	 *
	 * the ref on pstmt created on plan entry
	 */
	return xplan_append_fwd_portal(xp, msg, bmsg, portal_name, pstmt);
}

static od_frontend_status_t plan_execute(od_relay_t *relay, od_xplan_t *xp,
					 od_xbuf_msg_t *m)
{
	static const uint8_t cc_deallocate[] = { 'C', 0,   0,	0,   15,  'D',
						 'E', 'A', 'L', 'L', 'O', 'C',
						 'A', 'T', 'E', 0 };

	static const uint8_t cc_deallocate_all[] = { 'C', 0,   0,   0,	 19,
						     'D', 'E', 'A', 'L', 'L',
						     'O', 'C', 'A', 'T', 'E',
						     ' ', 'A', 'L', 'L', 0 };

	od_client_t *client = relay->client;
	od_server_t *server = client->server;
	od_instance_t *instance = client->global->instance;

	machine_msg_t *msg = m->msg;
	char *data = machine_msg_data(msg);
	int size = machine_msg_size(msg);

	uint32_t portal_name_len;
	char *portal_name;
	int rc = kiwi_be_read_execute(data, size, &portal_name,
				      &portal_name_len);
	if (rc == -1) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}

	/*
	 * no ref was created on pstmt
	 * it is already holded by client map or some plan entry
	 */
	od_pstmt_t *pstmt = plan_client_get_portal(
		xp, client, portal_name,
		od_hm_name_hash(portal_name, portal_name_len));
	if (pstmt == NULL) {
		/*
		 * portal not found - just forward, let the server
		 * produce the appropriate ErrorResponse
		 */
		xp->errored = 1;
		return xplan_append_fwd_no_delta(xp, msg,
						 NULL /* no rewrite */);
	}

	/*
	 * detect virtualizable commands via the cached query_ctx flags
	 * (parsed once at pstmt creation time in od_pstmt_create_or_get).
	 * this avoids re-parsing the query text on every Execute.
	 *
	 * DISCARD ALL is NOT virtualized: it resets much more than just
	 * prepared statements (temp tables, sequences, listen/notify,
	 * session variables, advisory locks) and must run on the server.
	 * it is forwarded and REMOVE_ALL delta clears both hashmaps after
	 * the server replies (matching simple-protocol process_discard).
	 *
	 * DEALLOCATE ALL / DEALLOCATE name ARE virtualized (not sent to server):
	 * only the client hashmap is cleared; the server keeps its
	 * odyssey_pstmt_N entries (reused on next Bind).
	 *
	 * UNLISTEN * and other non-virtualized commands are forwarded with
	 * the pstmt attached (OD_XPLAN_DELTA_NONE); delta_apply inspects
	 * pstmt->query_ctx after success to apply side effects (e.g. clearing
	 * backend_pin on UNLISTEN *).
	 */
	const od_query_ctx_t *qctx = &pstmt->query_ctx;
	if (od_query_ctx_has(qctx, OD_QUERY_CTX_IS_DISCARD_ALL)) {
		od_debug(&instance->logger, client, server,
			 "DISCARD ALL detected via portal, invalidate caches");

		return xplan_append_fwd(
			xp, msg, NULL, OD_XPLAN_DELTA_REMOVE_ALL, NULL,
			NULL /* can not to pass the pstmt - it will not be used */);
	}

	if (od_query_ctx_has(qctx, OD_QUERY_CTX_IS_DEALLOCATE_ALL)) {
		od_debug(
			&instance->logger, client, server,
			"DEALLOCATE ALL detected via portal, invalidate client caches");
		return xplan_append_virtual_command_complete(
			xp, msg, OD_XPLAN_DELTA_REMOVE_CLIENT_ALL, NULL, NULL,
			cc_deallocate_all, sizeof(cc_deallocate_all));
	}

	/* DEALLOCATE name */
	if (od_query_ctx_has(qctx, OD_QUERY_CTX_HAS_DEALLOCATE_NAME)) {
		od_debug(&instance->logger, client, server,
			 "DEALLOCATE '%s' detected via portal", qctx->s1);
		/*
		 * TODO: PG returns ERROR 26000 if the statement does not
		 * exist; we always report success, same as
		 * process_vdeallocate() in the simple path.
		 *
		 * s1 (the deallocate name) is stored inplace in
		 * od_pstmt_t.query_ctx. The client_pstmt delta field is
		 * passed to hashmap operations (strcmp/strlen), so make an
		 * owned NUL-terminated copy. It is freed in
		 * plan_entry_destroy.
		 */
		char *dealloc_name_z = od_strdup(qctx->s1);
		if (dealloc_name_z == NULL) {
			return OD_EOOM;
		}
		od_frontend_status_t st = xplan_append_virtual_command_complete(
			xp, msg, OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME,
			dealloc_name_z, NULL, cc_deallocate,
			sizeof(cc_deallocate));
		if (st != OD_OK) {
			od_free(dealloc_name_z);
		}
		return st;
	}

	/*
	 * not a virtualized command (DISCARD ALL / DEALLOCATE) — forward to
	 * the server. pass pstmt so that delta_apply can inspect the cached
	 * query_ctx flags (e.g. is_unlisten_all to clear backend_pin after
	 * successful execution).
	 */
	return xplan_append_fwd_with_pstmt(xp, msg, pstmt);
}

static od_frontend_status_t plan_flush(od_relay_t *relay, od_xplan_t *xp,
				       od_xbuf_msg_t *m)
{
	(void)relay;

	return xplan_append_fwd_no_delta(xp, m->msg, NULL /* no rewrite */);
}

static od_frontend_status_t plan_sync(od_relay_t *relay, od_xplan_t *xp,
				      od_xbuf_msg_t *m)
{
	(void)relay;

	return xplan_append_fwd_no_delta(xp, m->msg, NULL /* no rewrite */);
}

static od_frontend_status_t
plan_deferred_begin(od_relay_t *relay, od_xplan_t *xp, od_xbuf_msg_t *m)
{
	(void)relay;

	return xplan_append_deferred_begin(xp, m->msg);
}

static od_frontend_status_t plan_simple(od_xplan_t *xp, od_relay_t *relay)
{
	od_relay_xbuf_t *xbuf = &relay->xbuf;

	/* if no prepared statements must be preserved - just send all as it is from xbuf */
	size_t count = mm_vector_size(&xbuf->msgs);

	for (size_t i = 0; i < count; ++i) {
		od_xbuf_msg_t *m = mm_vector_get(&xbuf->msgs, i);

		od_frontend_status_t status;

		if (i == 0 && m->is_deferred_begin) {
			/* deferred begin plan entry is always at the beggining */
			status = xplan_append_deferred_begin(xp, m->msg);
		} else {
			status = xplan_append_fwd_no_delta(xp, m->msg, NULL);
		}

		if (status != OD_OK) {
			return status;
		}
	}

	return OD_OK;
}

static od_frontend_status_t
plan_error_tx_bind(od_xplan_t *xp, od_client_t *client, machine_msg_t *msg)
{
	char *data = machine_msg_data(msg);
	int size = machine_msg_size(msg);

	char *portal_name, *pstmt_name;
	uint32_t portal_name_len, pstmt_name_len;
	if (kiwi_be_read_bind_names(data, size, &portal_name, &portal_name_len,
				    &pstmt_name, &pstmt_name_len) != 0) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}
	(void)portal_name;
	(void)portal_name_len;

	od_server_t *server = client->server;

	/*
	 * include pending Parse deltas earlier in this batch: PostgreSQL
	 * accepts a Parse for transaction exit statements such as ROLLBACK
	 * even while the transaction is failed
	 */
	od_pstmt_t *pstmt = plan_client_get_pstmt(
		xp, client, pstmt_name,
		od_hm_name_hash(pstmt_name, pstmt_name_len));
	if (pstmt == NULL) {
		/*
		 * unknown to this client session - forward the original
		 * Bind unmodified and let the backend produce the
		 * appropriate ErrorResponse
		 */
		return xplan_append_fwd_no_delta(xp, msg,
						 NULL /* no rewrite */);
	}

	int pstmt_start_offset = kiwi_be_bind_opname_offset(data, size);
	if (pstmt_start_offset < 0) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}

	/*
	 * the backend may not know the statement: a fresh backend after a
	 * switch, or the registration destroyed by the hidden Close of
	 * a failed  re-parse. re-registration is decided by the backend
	 * itself: a transaction exit statement re-registers and the Bind
	 * runs, everything else is rejected with 25P02 forwarded to the
	 * client
	 */
	od_frontend_status_t st =
		plan_predeploy_pstmt_impl(xp, server, msg, pstmt, 1);
	if (st != OD_OK) {
		return st;
	}

	machine_msg_t *bmsg =
		rewrite_bind_msg(data, size, pstmt_start_offset, pstmt_name_len,
				 pstmt->name, strlen(pstmt->name) + 1);
	if (bmsg == NULL) {
		return OD_EOOM;
	}

	return xplan_append_fwd_no_delta(xp, msg, bmsg);
}

static od_frontend_status_t
plan_error_tx_describe(od_xplan_t *xp, od_client_t *client, machine_msg_t *msg)
{
	char *data = machine_msg_data(msg);
	int size = machine_msg_size(msg);

	char *pstmt_name;
	uint32_t pstmt_name_len;
	kiwi_fe_describe_type_t type;
	if (kiwi_be_read_describe(data, size, &pstmt_name, &pstmt_name_len,
				  &type) != 0) {
		return OD_ECLIENT_PROTOCOL_ERROR;
	}

	if (type == KIWI_FE_DESCRIBE_PORTAL) {
		/* skip this, we only need to rewrite statement */
		return xplan_append_fwd_no_delta(xp, msg,
						 NULL /* no rewrite */);
	}

	od_server_t *server = client->server;

	/* include pending Parse deltas, see plan_error_tx_bind */
	od_pstmt_t *pstmt = plan_client_get_pstmt(
		xp, client, pstmt_name,
		od_hm_name_hash(pstmt_name, pstmt_name_len));
	if (pstmt == NULL) {
		return xplan_append_fwd_no_delta(xp, msg,
						 NULL /* no rewrite */);
	}

	/* ensure the backend knows the statement, see plan_error_tx_bind */
	od_frontend_status_t st =
		plan_predeploy_pstmt_impl(xp, server, msg, pstmt, 1);
	if (st != OD_OK) {
		return st;
	}

	/* will create copy of name for pstmt, so no ref needed */
	machine_msg_t *dmsg = od_pstmt_describe_of(pstmt);
	if (dmsg == NULL) {
		return OD_EOOM;
	}

	return xplan_append_fwd_no_delta(xp, msg, dmsg);
}

static od_frontend_status_t plan_error_tx(od_xplan_t *xp, od_relay_t *relay)
{
	od_client_t *client = relay->client;
	od_relay_xbuf_t *xbuf = &relay->xbuf;

	size_t count = mm_vector_size(&xbuf->msgs);

	/* handle Flush/Sync out of cycle */
	--count;

	for (size_t i = 0; i < count; ++i) {
		od_xbuf_msg_t *m = mm_vector_get(&xbuf->msgs, i);
		machine_msg_t *msg = m->msg;

		od_frontend_status_t status;

		if (i == 0 && m->is_deferred_begin) {
			/* deferred begin plan entry is always at the beggining */
			status = xplan_append_deferred_begin(xp, msg);
		} else {
			switch (msg_fe_type(msg)) {
			case KIWI_FE_PARSE:
				status = plan_parse(relay, xp, m);
				break;
			case KIWI_FE_BIND:
				status = plan_error_tx_bind(xp, client, msg);
				break;
			case KIWI_FE_DESCRIBE:
				status =
					plan_error_tx_describe(xp, client, msg);
				break;
			case KIWI_FE_CLOSE:
				status = plan_close(relay, xp, m);
				break;
			default:
				status = xplan_append_fwd_no_delta(xp, msg,
								   NULL);
				break;
			}
		}

		if (status != OD_OK) {
			return status;
		}

		if (mm_vector_size(&xp->entries) == 0) {
			continue;
		}

		od_xplan_entry_t *last = mm_vector_back(&xp->entries);
		if (last->type == OD_XPLAN_VIRTUAL_ERROR_RESPONSE ||
		    xp->errored) {
			/*
			 * last planned was (or will be) an error response -
			 * now skip all until flush/sync (which is last in
			 * xbuf), the backend discards them anyway
			 */
			break;
		}
	}

	od_xbuf_msg_t *last = mm_vector_back(&xbuf->msgs);
	od_assert(msg_fe_type(last->msg) == KIWI_FE_FLUSH ||
		  msg_fe_type(last->msg) == KIWI_FE_SYNC);
	return xplan_append_fwd_no_delta(xp, last->msg, NULL /* no rewrite */);
}

static od_frontend_status_t plan_with_pstmt_support(od_xplan_t *xp,
						    od_relay_t *relay)
{
	od_frontend_status_t status = OD_OK;
	od_relay_xbuf_t *xbuf = &relay->xbuf;
	size_t count = mm_vector_size(&xbuf->msgs);

	if (od_unlikely(count == 0)) {
		od_abort();
	}

	/* handle Flush/Sync out of cycle */
	--count;

	for (size_t i = 0; i < count; ++i) {
		od_xbuf_msg_t *m = mm_vector_get(&xbuf->msgs, i);
		kiwi_fe_type_t type = msg_fe_type(m->msg);

		switch (type) {
		case KIWI_FE_QUERY:
			if (od_unlikely(i != 0 || !m->is_deferred_begin)) {
				/* deferred begin must always be at the begginig of the plan */
				od_abort();
			}
			status = plan_deferred_begin(relay, xp, m);
			break;

		case KIWI_FE_PARSE:
			status = plan_parse(relay, xp, m);
			break;

		case KIWI_FE_DESCRIBE:
			status = plan_describe(relay, xp, m);
			break;

		case KIWI_FE_CLOSE:
			status = plan_close(relay, xp, m);
			break;

		case KIWI_FE_BIND:
			status = plan_bind(relay, xp, m);
			break;

		case KIWI_FE_EXECUTE:
			status = plan_execute(relay, xp, m);
			break;

		default:
			od_abort();
		}

		if (status != OD_OK) {
			return status;
		}

		if (mm_vector_size(&xp->entries) == 0) {
			continue;
		}

		od_xplan_entry_t *last = mm_vector_back(&xp->entries);
		if (last->type == OD_XPLAN_VIRTUAL_ERROR_RESPONSE ||
		    xp->errored) {
			/*
			 * last planned was (or will be) an error response -
			 * now skip all until flush/sync (which is last in
			 * xbuf), the backend discards them anyway
			 */
			break;
		}
	}

	od_xbuf_msg_t *last = mm_vector_back(&xbuf->msgs);
	kiwi_fe_type_t type = msg_fe_type(last->msg);
	switch (type) {
	case KIWI_FE_FLUSH:
		status = plan_flush(relay, xp, last);
		break;
	case KIWI_FE_SYNC:
		status = plan_sync(relay, xp, last);
		break;
	default:
		od_abort();
	}

	return status;
}

od_frontend_status_t od_xplan_make_from_xbuf(od_xplan_t *xp, od_relay_t *relay)
{
	od_client_t *client = relay->client;
	od_server_t *server = client->server;
	od_relay_xbuf_t *xbuf = &relay->xbuf;

	od_assert(mm_vector_size(&xbuf->msgs) > 0);

	if (server->xproto_err) {
		/*
		 * if is in xproto err state - nothing should be planned
		 * (after error all messages is skipped until Sync)
		 *
		 * so, plan only one forward for the last msg - Flush/Sync
		 */

		od_xbuf_msg_t *last = mm_vector_back(&xbuf->msgs);
		od_assert(msg_fe_type(last->msg) == KIWI_FE_FLUSH ||
			  msg_fe_type(last->msg) == KIWI_FE_SYNC);

		return xplan_append_fwd_no_delta(xp, last->msg, NULL);
	}

	od_route_t *route = client->route;
	od_rule_t *rule = route->rule;
	int reserve_prepared = rule->pool->reserve_prepared_statement;

	if (server->is_error_tx) {
		if (!reserve_prepared) {
			return plan_simple(xp, relay);
		}

		/*
		 * the backend is in a failed transaction: it will reject
		 * all commands until ROLLBACK anyway, so there is no point
		 * in full planning - forward everything as-is and let the
		 * backend produce the real errors (25P02) and the real
		 * ReadyForQuery tx status.
		 *
		 * but pstmt names still must be rewritten: the backend
		 * knows only odyssey_pstmt_N names, and unlike the rest of
		 * the commands Bind and Describe Statement perform the
		 * statement lookup even in a failed transaction - client
		 * names would fail with 26000 (invalid_sql_statement_name)
		 * instead of 25P02
		 */
		return plan_error_tx(xp, relay);
	}

	if (!reserve_prepared) {
		return plan_simple(xp, relay);
	}

	return plan_with_pstmt_support(xp, relay);
}

static od_frontend_status_t
delta_apply(od_xplan_delta_t *delta, od_client_t *client, od_server_t *server)
{
	od_xplan_delta_type_t type = delta->type;

	/*
	 * UNLISTEN * is forwarded (not virtualized) — the server must
	 * actually drop the subscription. after success, clear the
	 * LISTEN-origin backend_pin, matching simple-protocol
	 * process_unlisten.
	 */
	if (delta->pstmt != NULL &&
	    od_query_ctx_has(&delta->pstmt->query_ctx,
			     OD_QUERY_CTX_IS_UNLISTEN_ALL) &&
	    client->backend_pin_listen) {
		client->backend_pin = 0;
		client->backend_pin_listen = 0;
	}

	if (type == OD_XPLAN_DELTA_ADD_BOTH ||
	    type == OD_XPLAN_DELTA_ADD_CLIENT_ONLY) {
		int rc = od_client_add_pstmt(client, delta->client_pstmt,
					     delta->pstmt);
		if (rc == -1) {
			return OD_EOOM;
		}
	}

	if (type == OD_XPLAN_DELTA_ADD_BOTH ||
	    type == OD_XPLAN_DELTA_ADD_SERVER_ONLY) {
		int rc = od_server_add_pstmt(server, delta->pstmt);
		if (rc == -1) {
			return OD_EOOM;
		}
	}

	switch (type) {
	case OD_XPLAN_DELTA_NONE:
		break;
	case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY:
		od_client_remove_pstmt_hash(client, delta->client_pstmt,
					    delta->client_pstmt_hash);
		break;
	case OD_XPLAN_DELTA_REMOVE_SERVER_ONLY:
		od_server_remove_pstmt(server, delta->pstmt);
		break;
	case OD_XPLAN_DELTA_REMOVE_CLIENT_ONLY_BY_NAME:
		od_client_remove_pstmt_hash(client, delta->client_pstmt,
					    delta->client_pstmt_hash);
		break;
	case OD_XPLAN_DELTA_ADD_PORTAL:
		od_client_add_portal_hash(client, delta->portal_name,
					  delta->portal_name_hash,
					  delta->pstmt);
		break;
	case OD_XPLAN_DELTA_REMOVE_PORTAL:
		od_client_remove_portal_hash(client, delta->portal_name,
					     delta->portal_name_hash);
		break;
	case OD_XPLAN_DELTA_REMOVE_ALL:
		od_client_pstmts_clear(client);
		od_client_portals_clear(client);
		od_server_pstmts_clear(server);
		break;
	case OD_XPLAN_DELTA_REMOVE_CLIENT_ALL:
		od_client_pstmts_clear(client);
		od_client_portals_clear(client);
		break;

	case OD_XPLAN_DELTA_ADD_BOTH:
	case OD_XPLAN_DELTA_ADD_CLIENT_ONLY:
	case OD_XPLAN_DELTA_ADD_SERVER_ONLY:
		/* already handled */
		break;

	default:
		od_abort();
	}

	return OD_OK;
}

static size_t prepare_send_iovecs(od_xplan_t *xp, struct iovec *iovecs)
{
	size_t nentries = mm_vector_size(&xp->entries);
	size_t written = 0;
	int errored = 0;

	for (size_t i = 0; i < nentries; ++i) {
		od_xplan_entry_t *e = mm_vector_get(&xp->entries, i);

		if (errored && i != nentries - 1) {
			/* when virtual error met, skip all until Flush/Sync */
			continue;
		}

		if (e->type == OD_XPLAN_VIRTUAL_ERROR_RESPONSE) {
			errored = 1;
			continue;
		}

		machine_msg_t *msg = plan_entry_backend_msg(e);
		if (msg != NULL) {
			iovecs[written++] = machine_msg_iovec(msg);
		}
	}

	return written;
}

static od_frontend_status_t run_virtual_error(od_xplan_entry_t *error,
					      od_client_t *client,
					      uint32_t timeout_ms)
{
	int rc = od_io_write(&client->io, error->vresp, timeout_ms,
			     OD_WAIT_QUERY_CLIENT_WRITE);
	if (rc != 0) {
		return OD_ECLIENT_WRITE;
	}

	return OD_OK;
}

static od_frontend_status_t run_virtual_parse_complete(od_xplan_entry_t *pc,
						       od_client_t *client,
						       uint32_t timeout_ms)
{
	(void)pc;

	static const uint8_t bytes[] = { KIWI_BE_PARSE_COMPLETE, 0, 0, 0, 4 };
	od_assert(sizeof(bytes) == 5);

	size_t unused;
	int rc = od_io_write_raw(&client->io, bytes, sizeof(bytes), &unused,
				 timeout_ms, 0);
	if (rc != 0) {
		return OD_ECLIENT_WRITE;
	}

	return OD_OK;
}

static od_frontend_status_t run_virtual_close_complete(od_xplan_entry_t *cc,
						       od_client_t *client,
						       uint32_t timeout_ms)
{
	(void)cc;

	static const uint8_t bytes[] = { KIWI_BE_CLOSE_COMPLETE, 0, 0, 0, 4 };
	od_assert(sizeof(bytes) == 5);

	size_t unused;
	int rc = od_io_write_raw(&client->io, bytes, sizeof(bytes), &unused,
				 timeout_ms, 0);
	if (rc != 0) {
		return OD_ECLIENT_WRITE;
	}

	return OD_OK;
}

static od_frontend_status_t run_virtual_command_complete(od_xplan_entry_t *cc,
							 od_client_t *client,
							 uint32_t timeout_ms)
{
	od_assert(cc->vcc_data != NULL && cc->vcc_len > 0);

	size_t unused;
	int rc = od_io_write_raw(&client->io, cc->vcc_data, cc->vcc_len,
				 &unused, timeout_ms, 0);
	if (rc != 0) {
		return OD_ECLIENT_WRITE;
	}

	return OD_OK;
}

static od_frontend_status_t run_parse_shadow(od_xplan_entry_t *ps,
					     od_client_t *client,
					     od_server_t *server,
					     uint32_t timeout_ms)
{
	(void)ps;

	od_instance_t *instance = client->global->instance;

	machine_msg_t *msg = od_read(&server->io, timeout_ms, OD_READ_BE);
	if (msg == NULL) {
		return OD_ESERVER_READ;
	}

	od_frontend_status_t status;

	kiwi_be_type_t type = msg_be_type(msg);
	switch (type) {
	case KIWI_BE_PARSE_COMPLETE:
		/* drop response - client should not see PC from shadow parse */
		status = OD_OK;
		break;
	case KIWI_BE_ERROR_RESPONSE:
		/*
		 * the statement can not be prepared on this backend anymore
		 * (e.g. its table was dropped): the client gets the error
		 * instead of the response to its Bind/Describe, and the
		 * backend skips everything until Sync
		 */
		od_backend_error(server, machine_msg_data(msg),
				 machine_msg_size(msg));
		server->xproto_err = 1;
		status = OD_OK;
		if (od_io_write(&client->io, msg, timeout_ms,
				OD_WAIT_QUERY_CLIENT_WRITE) != 0) {
			status = OD_ECLIENT_WRITE;
		}
		break;
	default:
		od_error(
			&instance->logger, client, server,
			"run_parse_shadow: unexpected msg type from server '%c'",
			type);
		status = OD_ESERVER_READ;
		break;
	}

	machine_msg_free(msg);

	return status;
}

static od_frontend_status_t run_hidden_close(od_xplan_entry_t *ps,
					     od_client_t *client,
					     od_server_t *server,
					     uint32_t timeout_ms)
{
	(void)ps;

	od_instance_t *instance = client->global->instance;

	machine_msg_t *msg = od_read(&server->io, timeout_ms, OD_READ_BE);
	if (msg == NULL) {
		return OD_ESERVER_READ;
	}

	od_frontend_status_t status;

	kiwi_be_type_t type = msg_be_type(msg);
	switch (type) {
	case KIWI_BE_CLOSE_COMPLETE:
		/*
		 * drop the response - the client did not send Close, the
		 * delta is applied by the common plan gates
		 */
		status = OD_OK;
		break;
	case KIWI_BE_ERROR_RESPONSE:
		/*
		 * an hidden Close is not expected to fail (PostgreSQL
		 * answers CloseComplete even for unknown names), handle
		 * it only as a safety net: the book is not updated and
		 * the connection is torn down
		 */
		od_backend_error(server, machine_msg_data(msg),
				 machine_msg_size(msg));
		od_error(&instance->logger, client, server,
			 "run_hidden_close: ErrorResponse met");
		status = OD_ESERVER_READ;
		break;
	default:
		od_error(
			&instance->logger, client, server,
			"run_hidden_close: unexpected msg type from server '%c'",
			type);
		status = OD_ESERVER_READ;
		break;
	}

	machine_msg_free(msg);

	return status;
}

static od_frontend_status_t run_parse_ensure(od_xplan_entry_t *ps,
					     od_client_t *client,
					     od_server_t *server,
					     uint32_t timeout_ms)
{
	(void)ps;

	od_instance_t *instance = client->global->instance;

	machine_msg_t *msg = od_read(&server->io, timeout_ms, OD_READ_BE);
	if (msg == NULL) {
		return OD_ESERVER_READ;
	}

	char *data = machine_msg_data(msg);
	int size = machine_msg_size(msg);

	kiwi_be_type_t type = msg_be_type(msg);
	switch (type) {
	case KIWI_BE_PARSE_COMPLETE:
		/* drop response - client should not see PC from shadow parse */
		machine_msg_free(msg);
		return OD_OK;
	case KIWI_BE_ERROR_RESPONSE:
		/*
		 * the backend rejected the inserted Parse (a regular
		 * statement in a failed transaction is rejected with
		 * 25P02). the error is the real answer of the following
		 * Bind/Describe - forward it to the client and skip the
		 * rest of the batch until Sync, just like the backend
		 * discards its own input
		 */
		server->xproto_err = 1;
		od_backend_error(server, data, size);
		if (od_write(&client->io, msg) != 0) {
			return OD_ECLIENT_WRITE;
		}
		return OD_OK;
	default:
		od_error(
			&instance->logger, client, server,
			"run_parse_ensure: unexpected msg type from server '%c'",
			type);
		machine_msg_free(msg);
		return OD_ESERVER_READ;
	}
}

static od_frontend_status_t run_deferred_begin(od_xplan_entry_t *ps,
					       od_client_t *client,
					       od_server_t *server,
					       uint32_t timeout_ms)
{
	(void)ps;

	/*
	 * read until RFQ
	 * do not resend CommandComplete and RFQ to client
	 */

	int rc;
	int done = 0;
	int failed = 0;
	machine_msg_t *msg = NULL;

	while (!done) {
		msg = od_read(&server->io, timeout_ms, OD_READ_BE);
		if (msg == NULL) {
			return OD_ESERVER_READ;
		}

		char *data = machine_msg_data(msg);
		int size = machine_msg_size(msg);
		kiwi_be_type_t type = *data;
		od_instance_t *instance = client->global->instance;

		if (instance->config.log_debug) {
			if (type == KIWI_BE_COMMAND_COMPLETE) {
				const char *command_tag =
					data + sizeof(kiwi_header_t);
				od_debug(&instance->logger, client, server,
					 "%s - %s",
					 kiwi_be_type_to_string(type),
					 command_tag);
			} else {
				od_debug(&instance->logger, client, server,
					 "%s", kiwi_be_type_to_string(type));
			}
		}

		switch (type) {
		case KIWI_BE_READY_FOR_QUERY:
			done = 1;
			/* fallthrough */
		case KIWI_BE_COMMAND_COMPLETE:
			machine_msg_free(msg);
			break;
		case KIWI_BE_PARAMETER_STATUS:
			rc = od_backend_update_parameter(server, data, size, 0);
			if (rc == -1) {
				machine_msg_free(msg);
				od_gerror(client, server,
					  "can't update parameter");
				return OD_ESERVER_READ;
			}
			/* fallthrough */
		default:
			if (type == KIWI_BE_ERROR_RESPONSE) {
				od_backend_error(server, data, size);
				failed = 1;
			}
			rc = od_write2(&client->io, msg, timeout_ms);
			if (rc != 0) {
				return OD_ECLIENT_READ;
			}
			break;
		}
	}

	return failed ? OD_SKIP : OD_OK;
}

static void process_discard(od_client_t *client, od_server_t *server)
{
	od_route_t *route = client->route;
	od_instance_t *instance = client->global->instance;

	if (!route->rule->pool->reserve_prepared_statement) {
		return;
	}

	if (od_query_ctx_has(&client->query_ctx, OD_QUERY_CTX_IS_DISCARD_ALL)) {
		od_debug(&instance->logger, client, server,
			 "DISCARD ALL detected, invalidate caches");

		od_client_pstmts_clear(client);
		od_client_portals_clear(client);
		if (server != NULL) {
			od_server_pstmts_clear(server);
		}
	}
}

static inline void process_unlisten(od_client_t *client, od_server_t *server)
{
	od_route_t *route = client->route;
	od_instance_t *instance = client->global->instance;

	if (!route->rule->pool->pin_on_listen) {
		return;
	}

	if (od_query_ctx_has(&client->query_ctx,
			     OD_QUERY_CTX_IS_UNLISTEN_ALL) &&
	    client->backend_pin_listen) {
		od_debug(&instance->logger, client, server,
			 "UNLISTEN ALL detected, unpin client");

		client->backend_pin = 0;
		client->backend_pin_listen = 0;
	}
}

static od_frontend_status_t proxy_until_command_complete(od_client_t *client,
							 od_server_t *server,
							 uint32_t timeout_ms)
{
	int rc;
	int done = 0;
	machine_msg_t *msg = NULL;

	while (!done) {
		msg = od_read(&server->io, timeout_ms, OD_READ_BE);
		if (msg == NULL) {
			return OD_ESERVER_READ;
		}

		char *data = machine_msg_data(msg);
		int size = machine_msg_size(msg);
		kiwi_be_type_t type = *data;
		od_instance_t *instance = client->global->instance;

		if (instance->config.log_debug) {
			if (type == KIWI_BE_COMMAND_COMPLETE) {
				const char *command_tag =
					data + sizeof(kiwi_header_t);
				od_debug(&instance->logger, client, server,
					 "%s - %s",
					 kiwi_be_type_to_string(type),
					 command_tag);
			} else {
				od_debug(&instance->logger, client, server,
					 "%s", kiwi_be_type_to_string(type));
			}
		}

		switch (type) {
		case KIWI_BE_COMMAND_COMPLETE:
			done = 1;
			machine_msg_free(msg);
			break;
		case KIWI_BE_ERROR_RESPONSE:
			/* Failed BEGIN has no CommandComplete; leave RFQ to the stream. */
			od_backend_error(server, data, size);
			rc = od_write(&client->io, msg);
			return rc == 0 ? OD_OK : OD_ECLIENT_WRITE;
		case KIWI_BE_PARAMETER_STATUS:
			rc = od_backend_update_parameter(server, data, size, 0);
			if (rc == -1) {
				machine_msg_free(msg);
				od_gerror(client, server,
					  "can't update parameter");
				return OD_ESERVER_READ;
			}
			/* fallthrough */
		default:
			rc = od_write(&client->io, msg);
			if (rc != 0) {
				return OD_ECLIENT_READ;
			}
			break;
		}
	}

	return OD_OK;
}

static od_frontend_status_t
od_write_query_to_server(od_client_t *client, od_server_t *server,
			 machine_msg_t *msg, od_virtual_portal_t *portal,
			 uint32_t timeout_ms)
{
	struct iovec *iov = portal->query_iov + OD_VIRTUAL_QUERY_IOV_PREFIX;
	int iovcnt = (int)portal->query_iov_count;
	int rewritten = od_portal_has_query(portal);
	kiwi_header_t rwr_header;
	char rwr_query[OD_RWR_WAIT_QUERY_SIZE];
	struct iovec rwr_iov[] = {
		{ .iov_base = &rwr_header },
		{ .iov_base = rwr_query },
	};
	if (!rewritten) {
		iov[0] = machine_msg_iovec(msg);
		iovcnt = 1;
	} else if (od_query_ctx_has(&client->query_ctx, OD_QUERY_CTX_IS_SET)) {
		timeout_ms = UINT32_MAX;
	}
	int rwr_wait = od_rwr_wait_query_init(client, timeout_ms, rwr_iov);

	kiwi_header_t header;
	if (rewritten || client->pending_begin != NULL) {
		size_t body_size = portal->query_body_size;
		if (!rewritten) {
			/* The combined Query replaces the original header. */
			iov[0].iov_base = kiwi_header_data(iov[0].iov_base);
			iov[0].iov_len -= sizeof(header);
			body_size = iov[0].iov_len;
		}

		if (client->pending_begin != NULL) {
			/* End trailing line comments before separating statements. */
			static char separator[] = "\n;";
			iov -= 2;
			iov[0].iov_base = client->pending_begin;
			iov[0].iov_len = strlen(client->pending_begin);
			iov[1].iov_base = separator;
			iov[1].iov_len = sizeof(separator) - 1;
			body_size += iov[0].iov_len + iov[1].iov_len;
			iovcnt += 2;
		}

		if (body_size > UINT32_MAX - sizeof(header)) {
			return OD_ECLIENT_PROTOCOL_ERROR;
		}
		header.type = KIWI_FE_QUERY;
		kiwi_header_set_size(&header, sizeof(header) + body_size);
		--iov;
		iov[0].iov_base = &header;
		iov[0].iov_len = sizeof(header);
		iovcnt++;
	}

	if (rwr_wait) {
		iov -= 2;
		iov[0] = rwr_iov[0];
		iov[1] = rwr_iov[1];
		iovcnt += 2;
	}
	int rc = od_io_writev(&server->io, iov, iovcnt, timeout_ms, 0,
			      OD_WAIT_QUERY_SERVER_WRITE);
	if (rc != 0) {
		return OD_ESERVER_WRITE;
	}
	od_server_sync_request(server, rwr_wait ? 2 : 1);
	if (rwr_wait) {
		od_frontend_status_t status =
			od_rwr_wait_query_complete(client);
		if (status != OD_OK) {
			return status;
		}
	}
	return OD_OK;
}

od_frontend_status_t run_query_no_plan(machine_msg_t *msg,
				       od_virtual_portal_t *portal,
				       od_client_t *client, od_server_t *server,
				       od_frontend_status_t status,
				       uint32_t timeout_ms)
{
	if (status == OD_SKIP) {
		if (!od_portal_has_query(portal)) {
			return od_virtual_portal_write_reply(client, portal);
		}
	} else if (status != OD_OK) {
		return status;
	}
	if (server == NULL) {
		return OD_ATTACH;
	}

	status = od_write_query_to_server(client, server, msg, portal,
					  timeout_ms);
	if (status != OD_OK) {
		return status;
	}

	od_stat_query_start(&server->stats_state);
	uint64_t errors_before = server->error_responses;
	if (client->pending_begin != NULL) {
		/* BEGIN was acknowledged virtually; consume its real completion. */
		status = proxy_until_command_complete(client, server,
						      timeout_ms);
		if (status != OD_OK) {
			return status;
		}
		od_client_pending_begin_clear(client);
	}

	status = od_stream_server_until_rfq(server, timeout_ms,
					    OD_WAIT_STREAM_SERVER_READ);
	if (status == OD_COPY_IN_RECEIVED) {
		machine_msg_t *add =
			od_relay_get_copy_additional(&client->relay);
		od_assert(add == NULL);
		status = od_stream_copy_to_server(client, server, add,
						  timeout_ms);
	}

	if (status == OD_OK && server->error_responses == errors_before) {
		/* Failed DISCARD ALL or UNLISTEN * must preserve client state. */
		process_discard(client, server);
		process_unlisten(client, server);
	}
	return status;
}

static od_frontend_status_t run_parse(od_xplan_entry_t *ps, od_client_t *client,
				      od_server_t *server, uint32_t timeout_ms)
{
	(void)ps;
	(void)client;

	return od_stream_server_exact_completes(server,
						1 /* one complete for parse */,
						timeout_ms,
						OD_WAIT_STREAM_SERVER_READ);
}

static od_frontend_status_t run_forward(od_xplan_entry_t *e,
					od_client_t *client,
					od_server_t *server,
					uint32_t timeout_ms, int *copy_in_met)
{
	od_assert(e->type == OD_XPLAN_FORWARD);
	(void)e;

	od_frontend_status_t status = od_stream_server_exact_completes(
		server, 1, timeout_ms, OD_WAIT_STREAM_SERVER_READ);

	if (status == OD_COPY_IN_RECEIVED) {
		machine_msg_t *add =
			od_relay_get_copy_additional(&client->relay);

		status = od_stream_copy_to_server(client, server, add,
						  timeout_ms);
		od_relay_set_copy_additional(&client->relay, NULL);

		if (status == OD_OK) {
			int rc = od_io_write_flush(&server->io, timeout_ms);
			if (rc != 0) {
				status = OD_ESERVER_WRITE;
			}
		}

		*copy_in_met = 1;
	}

	return status;
}

static od_frontend_status_t run_plan_impl(od_xplan_t *xp, od_relay_t *relay,
					  size_t max_responses,
					  uint32_t timeout_ms)
{
	/* TODO: use this to check correctness */
	(void)max_responses;

	od_client_t *client = relay->client;
	od_instance_t *instance = client->global->instance;
	od_rule_t *rule = client->route->rule;
	od_server_t *server = client->server;
	od_frontend_status_t status = OD_OK;

	/*
	 * almost most of plan entries leads to exactly one 'response':
	 * Parse	-> ErrorResponse | ParseComplete
	 * Bind		-> ErrorResponse | BindComplete
	 * Close	-> ErrorResponse | CloseComplete (responded virtually)
	 * Execute	-> DataRow* + ErrorResponse | CommandComplete | EmptyQueryResponse | PortalSuspended
	 * Describe	-> ParameterDescription* + RowDescription | NoData
	 * Sync		-> ReadyForQuery
	 *
	 * individually:
	 * Flush	-> <no response>
	 * Deferred BEGIN -> already replayed before sending this batch;
	 * no response awaiting from server
	 */

	od_stat_query_start(&server->stats_state);

	if (!server->xproto_mode) {
		/* this is first run of xproto buf after last sync */
		od_server_sync_request(server, 1);
	}

	/*
	 * we are now running the server in xproto mode
	 * this flag will be set to 0 on ReadyForQuery
	 */
	server->xproto_mode = 1;

	size_t count = mm_vector_size(&xp->entries);
	od_assert(count > 0);

	/*
	 * the backend ignores Flush and Sync received during copy-in
	 * mode, so if a copy-in was handled in this batch, the
	 * terminating Sync (if any) will never be followed by RFQ
	 * and must not be awaited
	 */
	int copy_in_met = 0;

	for (size_t i = 0; i < count - 1; ++i) {
		if (server->xproto_err) {
			/* if error is met, skip all until Flush/Sync */
			continue;
		}

		od_xplan_entry_t *entry = mm_vector_get(&xp->entries, i);

		switch (entry->type) {
		case OD_XPLAN_DEFERRED_BEGIN:
			/* Already replayed before sending the extended batch. */
			break;
		case OD_XPLAN_PARSE:
			status = run_parse(entry, client, server, timeout_ms);
			break;
		case OD_XPLAN_PARSE_SHADOW:
			status = run_parse_shadow(entry, client, server,
						  timeout_ms);
			break;
		case OD_XPLAN_PARSE_ENSURE:
			status = run_parse_ensure(entry, client, server,
						  timeout_ms);
			break;
		case OD_XPLAN_HIDDEN_CLOSE:
			status = run_hidden_close(entry, client, server,
						  timeout_ms);
			break;
		case OD_XPLAN_VIRTUAL_ERROR_RESPONSE:
			server->xproto_err = 1;

			status = run_virtual_error(entry, client, timeout_ms);
			break;
		case OD_XPLAN_VIRTUAL_PARSE_COMPLETE:
			status = run_virtual_parse_complete(entry, client,
							    timeout_ms);
			break;
		case OD_XPLAN_VIRTUAL_CLOSE_COMPLETE:
			status = run_virtual_close_complete(entry, client,
							    timeout_ms);
			break;
		case OD_XPLAN_VIRTUAL_COMMAND_COMPLETE:
			status = run_virtual_command_complete(entry, client,
							      timeout_ms);
			break;
		case OD_XPLAN_FORWARD:
			status = run_forward(entry, client, server, timeout_ms,
					     &copy_in_met);
			break;
		default:
			od_abort();
		}

		if (status == OD_OK && !server->xproto_err) {
			status = delta_apply(&entry->delta, client, server);
		}

		if (instance->config.log_debug || rule->log_debug) {
			char buf[256];
			plan_entry_description(entry, buf, sizeof(buf));
			od_debug(&instance->logger, client, server,
				 "%s entry finished with status %s", buf,
				 od_frontend_status_to_str(status));
		}

		if (status != OD_OK) {
			return status;
		}
	}

	od_xbuf_msg_t *last = mm_vector_back(&relay->xbuf.msgs);
	switch (msg_fe_type(last->msg)) {
	case KIWI_FE_FLUSH:
		/* nothing to do */
		break;
	case KIWI_FE_SYNC:
		if (copy_in_met) {
			/*
			 * in case some msgs like:
			 * Bind Execute(COPY FROM) Sync(ignored) CopyData CopyData
			 *
			 * we must not expect the response for this sync
			 */
			break;
		}

		status = od_stream_server_sync(server, timeout_ms,
					       OD_WAIT_STREAM_SERVER_READ);
		break;
	default:
		od_abort();
	}

	return status;
}

static od_frontend_status_t
send_buf_and_run_plan(od_xplan_t *xp, od_relay_t *relay, struct iovec *iovecs,
		      size_t niovecs, uint32_t timeout_ms)
{
	od_client_t *client = relay->client;
	od_server_t *server = client->server;
	od_xplan_entry_t *first = mm_vector_get(&xp->entries, 0);
	if (first->type == OD_XPLAN_DEFERRED_BEGIN) {
		/* A rejected BEGIN must not let the batch run outside a transaction. */
		od_assert(niovecs > 1);
		int rc = od_io_writev(&server->io, iovecs, 1, timeout_ms, 0,
				      OD_WAIT_QUERY_SERVER_WRITE);
		if (rc == -1) {
			return OD_ESERVER_WRITE;
		}

		od_frontend_status_t status =
			run_deferred_begin(first, client, server, timeout_ms);
		if (status == OD_SKIP) {
			/* Only Flush/Sync may be sent after the error. */
			server->xproto_err = 1;
			iovecs += niovecs - 1;
			niovecs = 1;
		} else if (status == OD_OK) {
			iovecs++;
			niovecs--;
		} else {
			return status;
		}
	}

	int rc = od_io_writev(&server->io, iovecs, niovecs, timeout_ms, 0,
			      OD_WAIT_QUERY_SERVER_WRITE);
	if (rc == -1) {
		return OD_ESERVER_WRITE;
	}

	/*
	 * use niovecs because it shows real number of how much responses we are awaiting
	 * (some might have been skipped after virtual error response)
	 */
	return run_plan_impl(xp, relay, niovecs, timeout_ms);
}

static inline void log_plan_debug(od_instance_t *instance, od_xplan_t *xp,
				  od_client_t *client)
{
	char *msg = od_malloc(1024);
	if (msg == NULL) {
		return;
	}
	char *end = msg + 1024;
	char *pos = msg;

	size_t count = mm_vector_size(&xp->entries);
	pos += od_snprintf(pos, end - pos, "(");
	for (size_t i = 0; i < count; ++i) {
		od_xplan_entry_t *entry = mm_vector_get(&xp->entries, i);
		pos += plan_entry_description(entry, pos, end - pos);
	}

	pos += od_snprintf(pos, end - pos, ")");
	od_debug(&instance->logger, client, client->server, "xplan: %s", msg);

	od_free(msg);
}

static inline void log_srv_send_buf(od_instance_t *instance,
				    od_client_t *client,
				    const struct iovec *iovecs, size_t niovecs)
{
	char *msg = od_malloc(1024);
	if (msg == NULL) {
		return;
	}
	char *end = msg + 1024;
	char *pos = msg;

	pos += od_snprintf(pos, end - pos, "(");
	for (size_t i = 0; i < niovecs; ++i) {
		struct iovec vec = iovecs[i];
		pos += od_snprintf(pos, end - pos, "{msg=%c, len=%lu}",
				   *(const char *)vec.iov_base, vec.iov_len);
	}

	pos += od_snprintf(pos, end - pos, ")");
	od_debug(&instance->logger, client, client->server, "server buf: %s",
		 msg);

	od_free(msg);
}

static inline void log_xbuf(od_instance_t *instance, od_client_t *client,
			    od_relay_xbuf_t *xbuf)
{
	char *msg = od_malloc(1024);
	if (msg == NULL) {
		return;
	}
	char *end = msg + 1024;
	char *pos = msg;

	pos += od_snprintf(pos, end - pos, "(");
	od_xbuf_msg_t *m = mm_vector_get(&xbuf->msgs, 0);
	pos += od_snprintf(pos, end - pos, "%c", msg_fe_type(m->msg));

	size_t count = mm_vector_size(&xbuf->msgs);
	for (size_t i = 1; i < count; ++i) {
		m = mm_vector_get(&xbuf->msgs, i);
		pos += od_snprintf(pos, end - pos, ", %c", msg_fe_type(m->msg));
	}

	pos += od_snprintf(pos, end - pos, ")");
	od_debug(&instance->logger, client, client->server, "xbuf: %s", msg);

	od_free(msg);
}

od_frontend_status_t od_xplan_run(od_xplan_t *xp, od_relay_t *relay,
				  uint32_t timeout_ms)
{
	od_client_t *client = relay->client;
	od_rule_t *rule = client->route->rule;
	od_instance_t *instance = client->global->instance;

	size_t count = mm_vector_size(&xp->entries);
	od_assert(count > 0);

	/* most plans are small: avoid a heap round-trip per flush */
	struct iovec stack_iovecs[OD_XPLAN_IOVEC_INLINE_MAX];
	struct iovec *iovecs;
	if (count <= OD_XPLAN_IOVEC_INLINE_MAX) {
		iovecs = stack_iovecs;
	} else {
		iovecs = od_malloc(sizeof(struct iovec) * count);
		if (iovecs == NULL) {
			return OD_EOOM;
		}
	}

	size_t written = prepare_send_iovecs(xp, iovecs);

	if (instance->config.log_debug || rule->log_debug) {
		if (!mm_vector_empty(&relay->xbuf.msgs)) {
			log_xbuf(instance, client, &relay->xbuf);
		}
		log_plan_debug(instance, xp, client);
		log_srv_send_buf(instance, client, iovecs, written);
	}

	od_frontend_status_t status =
		send_buf_and_run_plan(xp, relay, iovecs, written, timeout_ms);

	if (iovecs != stack_iovecs) {
		od_free(iovecs);
	}

	return status;
}
