/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <liburing.h>

#include <machinarium/macro.h>
#include <machinarium/memory.h>
#include <machinarium/mm.h>
#include <machinarium/uring.h>
#include <machinarium/uring_loop.h>

typedef struct {
	mm_poll_t poll;
	struct io_uring ring;
	mm_list_t pending;
	mm_list_t prepared;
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
	mm_list_init(&loop->pending);
	mm_list_init(&loop->prepared);
	return &loop->poll;
}

int mm_uring_queue(mm_poll_t *poll, mm_uring_op_t *op)
{
	if (poll->iface != &mm_uring_if || op->prepare == NULL ||
	    op->complete == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (op->state != MM_URING_OP_IDLE) {
		errno = EBUSY;
		return -1;
	}

	mm_uring_loop_t *loop = (mm_uring_loop_t *)poll;
	op->state = MM_URING_OP_PENDING;
	mm_list_append(&loop->pending, &op->link);
	return 0;
}

bool mm_uring_unqueue(mm_uring_op_t *op)
{
	if (op->state != MM_URING_OP_PENDING) {
		return false;
	}
	mm_list_unlink(&op->link);
	op->state = MM_URING_OP_IDLE;
	return true;
}

static int mm_uring_loop_shutdown(mm_poll_t *poll)
{
	mm_uring_loop_t *loop = (mm_uring_loop_t *)poll;
	while (!mm_list_empty(&loop->pending)) {
		mm_uring_unqueue(mm_list_peek(loop->pending, mm_uring_op_t));
	}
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

	while (!mm_list_empty(&loop->pending)) {
		struct io_uring_sqe *sqe = io_uring_get_sqe(ring);
		if (sqe == NULL) {
			/* The next completion may depend on a deferred request. */
			timeout = 0;
			break;
		}

		mm_list_t *link = mm_list_pop(&loop->pending);
		mm_uring_op_t *op = mm_container_of(link, mm_uring_op_t, link);
		op->state = MM_URING_OP_PREPARED;
		mm_list_append(&loop->prepared, link);
		op->prepare(op, sqe);
		io_uring_sqe_set_data(sqe, op);
	}

	unsigned queued = io_uring_sq_ready(ring);
#ifdef MM_LIBURING_2_2
	/* liburing 2.2 can wait twice when submitting with a timeout.
	 * Submit now and let the next loop iteration recompute the timeout.
	 */
	if (timeout > 0 && queued) {
		timeout = 0;
	}
#endif

	struct __kernel_timespec ts = { .tv_sec = timeout / 1000,
					.tv_nsec =
						(timeout % 1000) * 1000000L };
	struct io_uring_cqe *cqe;
	int rc = io_uring_submit_and_wait_timeout(
		ring, &cqe, timeout != 0, timeout > 0 ? &ts : NULL, NULL);
	/* The kernel may consume only part of the SQ, even if the wait fails. */
	unsigned submitted = queued - io_uring_sq_ready(ring);
	for (unsigned i = 0; i < submitted; i++) {
		mm_list_t *link = mm_list_pop(&loop->prepared);
		mm_uring_op_t *op = mm_container_of(link, mm_uring_op_t, link);
		op->state = MM_URING_OP_SUBMITTED;
	}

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
			if (!(cqe->flags & IORING_CQE_F_MORE)) {
				op->state = MM_URING_OP_IDLE;
			}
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
