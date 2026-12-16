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

static int mm_uring_loop_step(mm_poll_t *poll, int timeout)
{
	mm_uring_loop_t *loop = (mm_uring_loop_t *)poll;
	struct io_uring *ring = &loop->ring;

#ifdef MM_LIBURING_2_2
	/* liburing 2.2 can wait twice when submitting with a timeout.
	 * Submit now and let the next loop iteration recompute the timeout.
	 */
	if (timeout > 0 && io_uring_sq_ready(ring)) {
		timeout = 0;
	}
#endif

	struct __kernel_timespec ts = { .tv_sec = timeout / 1000,
					.tv_nsec =
						(timeout % 1000) * 1000000L };
	struct io_uring_cqe *cqe;
	int rc = io_uring_submit_and_wait_timeout(
		ring, &cqe, timeout != 0, timeout > 0 ? &ts : NULL, NULL);
	if (rc < 0 && rc != -ETIME && rc != -EINTR && rc != -EAGAIN &&
	    rc != -EBUSY) {
		errno = -rc;
		return -1;
	}

	/* Leave CQEs arriving during dispatch for the next scheduler turn. */
	unsigned ready = io_uring_cq_ready(ring);
	unsigned head, count = 0;
	io_uring_for_each_cqe(ring, head, cqe)
	{
		if (count == ready) {
			break;
		}
		mm_uring_op_t *op = io_uring_cqe_get_data(cqe);
		if (op != NULL) {
			op->complete(op, cqe->res, cqe->flags);
		}
		count++;
	}
	io_uring_cq_advance(ring, count);
	return count;
}

mm_pollif_t mm_uring_if = { .name = "io_uring",
			    .create = mm_uring_loop_create,
			    .free = mm_uring_loop_free,
			    .shutdown = mm_uring_loop_shutdown,
			    .step = mm_uring_loop_step };
