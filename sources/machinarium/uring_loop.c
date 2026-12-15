/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <liburing.h>

#include <machinarium/memory.h>
#include <machinarium/mm.h>
#include <machinarium/uring.h>
#include <machinarium/uring_loop.h>

typedef struct {
	mm_poll_t poll;
	struct io_uring ring;
} mm_uring_loop_t;

static mm_poll_t *mm_uring_loop_create(void)
{
	mm_uring_loop_t *loop = mm_malloc(sizeof(*loop));
	if (loop == NULL) {
		return NULL;
	}
	unsigned depth = machinarium.config.io_uring_queue_depth;
	if (mm_uring_init(&loop->ring, depth) == -1) {
		int error = errno;
		mm_free(loop);
		errno = error;
		return NULL;
	}
	loop->poll.iface = &mm_uring_if;
	return &loop->poll;
}

static int mm_uring_loop_shutdown(mm_poll_t *poll)
{
	mm_uring_loop_t *loop = (mm_uring_loop_t *)poll;
	mm_uring_free(&loop->ring);
	return 0;
}

static void mm_uring_loop_free(mm_poll_t *poll)
{
	mm_free(poll);
}

mm_pollif_t mm_uring_if = { .name = "io_uring",
			    .create = mm_uring_loop_create,
			    .free = mm_uring_loop_free,
			    .shutdown = mm_uring_loop_shutdown };
