#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <machinarium/machinarium.h>

typedef struct mm_net_ops {
	/* Create the socket and return 0 once it is connected and attached.
	 * On failure the backend cleans up the socket and its registration. */
	int (*connect)(mm_io_t *, struct sockaddr *, uint32_t time_ms);
	/* Take ownership of the fd. Return -1 with errno set on failure. */
	int (*close)(mm_io_t *);
} mm_net_ops_t;

extern const mm_net_ops_t mm_net_native;
