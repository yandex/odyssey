/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 *
 * Console command parser AST helpers.
 */

#include <odyssey.h>
#include <stdio.h>
#include <console/ast.h>
#include <util.h>

od_console_node_t *od_console_node_alloc(od_linear_alloc_t *al,
					 od_console_node_tag_t type,
					 size_t size)
{
	od_console_node_t *n =
		od_linear_alloc_alloc(al, size, OD_LINEAR_ALLOC_ZERO);
	if (n == NULL) {
		return NULL;
	}
	n->type = type;
	return n;
}

void od_console_node_free(od_console_node_t *node)
{
	(void)node;
}

int od_console_node_print(const od_console_node_t *node, char *buf,
			  size_t buflen)
{
	if (node == NULL) {
		return snprintf(buf, buflen, "(null)");
	}

	switch (node->type) {
	case OD_CONSOLE_NODE_TYPE_SHOW_STMT: {
		const od_console_show_stmt_t *n =
			(const od_console_show_stmt_t *)node;
		if (n->arg) {
			return snprintf(buf, buflen, "(show %s %s)",
					n->name ? n->name : "", n->arg);
		}
		return snprintf(buf, buflen, "(show %s)",
				n->name ? n->name : "");
	}

	case OD_CONSOLE_NODE_TYPE_KILL_CLIENT_STMT: {
		const od_console_kill_client_stmt_t *n =
			(const od_console_kill_client_stmt_t *)node;
		return snprintf(buf, buflen, "(kill-client %s)", n->id);
	}

	case OD_CONSOLE_NODE_TYPE_LOAD_STMT: {
		const od_console_load_stmt_t *n =
			(const od_console_load_stmt_t *)node;
		return snprintf(buf, buflen, "(load %s)",
				n->name ? n->name : "");
	}

	case OD_CONSOLE_NODE_TYPE_RELOAD_STMT:
		return snprintf(buf, buflen, "(reload)");

	case OD_CONSOLE_NODE_TYPE_PAUSE_STMT:
		return snprintf(buf, buflen, "(pause)");

	case OD_CONSOLE_NODE_TYPE_RESUME_STMT:
		return snprintf(buf, buflen, "(resume)");

	case OD_CONSOLE_NODE_TYPE_SET_STMT: {
		const od_console_set_stmt_t *n =
			(const od_console_set_stmt_t *)node;
		if (n->value) {
			return snprintf(buf, buflen, "(set %s=%s)",
					n->key ? n->key : "", n->value);
		}
		return snprintf(buf, buflen, "(set %s=default)",
				n->key ? n->key : "");
	}

	case OD_CONSOLE_NODE_TYPE_DROP_STMT: {
		const od_console_drop_stmt_t *n =
			(const od_console_drop_stmt_t *)node;
		switch (n->target) {
		case OD_CONSOLE_DROP_SERVERS:
			if (n->storage != NULL) {
				return snprintf(buf, buflen,
						"(drop servers %s)",
						n->storage);
			}
			return snprintf(buf, buflen, "(drop servers)");
		}
		return snprintf(buf, buflen, "(drop unknown)");
	}

	case OD_CONSOLE_NODE_TYPE_GC_STMT:
		return snprintf(buf, buflen, "(gc)");

	case OD_CONSOLE_NODE_TYPE_ALTER_SYSTEM_STMT: {
		const od_console_alter_system_stmt_t *n =
			(const od_console_alter_system_stmt_t *)node;
		switch (n->action) {
		case OD_CONSOLE_ALTER_SYSTEM_SET:
			return snprintf(buf, buflen, "(alter system set %s=%s)",
					n->key ? n->key : "",
					n->value ? n->value : "");
		case OD_CONSOLE_ALTER_SYSTEM_RESET:
			return snprintf(buf, buflen, "(alter system reset %s)",
					n->key ? n->key : "");
		case OD_CONSOLE_ALTER_SYSTEM_RESET_ALL:
			return snprintf(buf, buflen,
					"(alter system reset all)");
		}
		return snprintf(buf, buflen, "(alter system unknown)");
	}

	default:
		return snprintf(buf, buflen, "(unknown:%d)", (int)node->type);
	}
}
