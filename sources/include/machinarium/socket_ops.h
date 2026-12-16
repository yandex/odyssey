#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <machinarium/build.h>
#include <machinarium/machinarium.h>

typedef struct mm_socket_ops {
	const struct mm_bio_methods *bio;
	/* Return a socket fd or -1 with errno set. */
	int (*create)(int domain, int type, int protocol);
	/* Create the socket and return 0 once it is connected and attached.
	 * On failure the backend cleans up the socket and its registration. */
	int (*connect)(mm_io_t *, struct sockaddr *, uint32_t time_ms);
	/* Take ownership of the fd. Return -1 with errno set on failure. */
	int (*close)(mm_io_t *);
} mm_socket_ops_t;

extern const mm_socket_ops_t mm_socket_native;
#ifdef HAVE_IO_URING
extern const mm_socket_ops_t mm_socket_uring;
#endif
