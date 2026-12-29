
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <liburing.h>
#include <string.h>

#include <machinarium/bio.h>
#include <machinarium/machine.h>
#include <machinarium/memory.h>
#include <machinarium/uring_loop.h>

typedef struct {
	mm_uring_op_t recv;
	mm_uring_op_t cancel;
	mm_poll_t *owner;
	mm_bio_t *bio;
	struct io_uring_sqe *sqe; /* valid only while recv is PREPARED */
	int result; /* -EAGAIN while waiting for the next chunk */
	int offset;
	/* A reader may release its buffer on timeout before the CQE arrives. */
	char buf[4096];
} mm_bio_recv_t;

static void mm_bio_recv_prepare(mm_uring_op_t *op, struct io_uring_sqe *sqe)
{
	mm_bio_recv_t *rx = mm_container_of(op, mm_bio_recv_t, recv);
	rx->sqe = sqe;
	io_uring_prep_recv(sqe, rx->bio->io->fd, rx->buf, sizeof(rx->buf), 0);
}

static void mm_bio_recv_complete(mm_uring_op_t *op, int result, unsigned flags)
{
	(void)flags;
	mm_bio_recv_t *rx = mm_container_of(op, mm_bio_recv_t, recv);
	if (rx->bio == NULL) {
		mm_uring_unqueue(&rx->cancel);
		if (rx->cancel.state == MM_URING_OP_IDLE) {
			mm_free(rx);
		}
		return;
	}
	rx->result = result;
	rx->offset = 0;
	mm_io_t *io = rx->bio->io;
	io->read_ready = 1;
	io->handle.last_event = MM_R;
	mm_cond_signal(&io->cond);
}

static void mm_bio_cancel_prepare(mm_uring_op_t *op, struct io_uring_sqe *sqe)
{
	mm_bio_recv_t *rx = mm_container_of(op, mm_bio_recv_t, cancel);
	io_uring_prep_cancel(sqe, &rx->recv, 0);
}

static void mm_bio_cancel_complete(mm_uring_op_t *op, int result,
				   unsigned flags)
{
	(void)result;
	(void)flags;
	mm_bio_recv_t *rx = mm_container_of(op, mm_bio_recv_t, cancel);
	/* The recv and cancel CQEs can arrive in either order. */
	if (rx->recv.state == MM_URING_OP_IDLE) {
		mm_free(rx);
	}
}

static mm_bio_recv_t *mm_bio_recv_create(mm_bio_t *bio)
{
	mm_poll_t *owner = mm_self->loop.poll;
	if (owner == NULL || owner->iface != &mm_uring_if) {
		mm_errno_set(ENOTSUP);
		return NULL;
	}
	mm_bio_recv_t *rx = mm_calloc(1, sizeof(*rx));
	if (rx == NULL) {
		return NULL;
	}
	rx->recv.prepare = mm_bio_recv_prepare;
	rx->recv.complete = mm_bio_recv_complete;
	rx->cancel.prepare = mm_bio_cancel_prepare;
	rx->cancel.complete = mm_bio_cancel_complete;
	rx->owner = owner;
	rx->bio = bio;
	rx->result = -EAGAIN;
	bio->state = rx;
	return rx;
}

static int mm_bio_uring_not_implemented(mm_bio_t *bio)
{
	(void)bio;
	mm_errno_set(ENOSYS);
	return -1;
}

static ssize_t mm_bio_uring_read(mm_bio_t *bio, void *buf, size_t size)
{
	mm_errno_set(0);
	if (size == 0) {
		return 0;
	}
	mm_io_t *io = bio->io;
	if (io->fd == -1) {
		mm_errno_set(EBADF);
		return -1;
	}
	mm_bio_recv_t *rx = bio->state;
	if (rx != NULL && rx->owner != mm_self->loop.poll) {
		mm_errno_set(EXDEV);
		return -1;
	}
	if (rx != NULL && rx->result > 0) {
		size_t left = rx->result - rx->offset;
		if (size > left) {
			size = left;
		}
		memcpy(buf, rx->buf + rx->offset, size);
		rx->offset += size;
		if (rx->offset == rx->result) {
			rx->result = -EAGAIN;
		}
		return size;
	}

	io->read_ready = 0;
	if (io->error) {
		mm_errno_set(io->error);
		return -1;
	}
	if (rx == NULL) {
		rx = mm_bio_recv_create(bio);
		if (rx == NULL) {
			return -1;
		}
	} else if (!machine_errno_retryable(-rx->result)) {
		io->connected = 0;
		mm_errno_set(-rx->result);
		return rx->result == 0 ? 0 : -1;
	}
	if (rx->recv.state == MM_URING_OP_IDLE &&
	    mm_uring_queue(rx->owner, &rx->recv) == -1) {
		mm_errno_set(errno);
		return -1;
	}
	mm_errno_set(EAGAIN);
	return -1;
}

static int mm_bio_uring_read_pending(mm_bio_t *bio)
{
	mm_bio_recv_t *rx = bio->state;
	if (rx != NULL && rx->owner != mm_self->loop.poll) {
		mm_errno_set(EXDEV);
		return -1;
	}
	if (rx == NULL || rx->result <= 0) {
		return 0;
	}
	return rx->result - rx->offset;
}

static ssize_t mm_bio_uring_write_error(mm_bio_t *bio, size_t *processed)
{
	if (processed) {
		*processed = 0;
	}
	return mm_bio_uring_not_implemented(bio);
}

static ssize_t mm_bio_uring_write(mm_bio_t *bio, const void *buf, size_t size,
				  size_t *processed)
{
	(void)buf;
	(void)size;
	return mm_bio_uring_write_error(bio, processed);
}

static ssize_t mm_bio_uring_writev(mm_bio_t *bio, const struct iovec *iov,
				   int iovcnt, size_t *processed)
{
	(void)iov;
	(void)iovcnt;
	return mm_bio_uring_write_error(bio, processed);
}

static int mm_bio_uring_shutdown(mm_bio_t *bio, uint32_t timeout)
{
	(void)timeout;
	return mm_bio_uring_not_implemented(bio);
}

static int mm_bio_uring_want(mm_bio_t *bio)
{
	(void)bio;
	return 0;
}

static const char *mm_bio_uring_error(mm_bio_t *bio)
{
	return mm_bio_socket_methods.error(bio);
}

static void mm_bio_uring_free(mm_bio_t *bio)
{
	mm_bio_recv_t *rx = bio->state;
	if (rx == NULL) {
		return;
	}
	bio->state = NULL;
	rx->bio = NULL;
	mm_uring_unqueue(&rx->recv);
	if (rx->recv.state == MM_URING_OP_IDLE) {
		mm_free(rx);
		return;
	}
	if (rx->recv.state == MM_URING_OP_PREPARED) {
		/* Keep the SQ slot but drop the fd before it can be reused. */
		io_uring_prep_nop(rx->sqe);
		io_uring_sqe_set_data(rx->sqe, &rx->recv);
		return;
	}
	mm_uring_queue(rx->owner, &rx->cancel);
}

const mm_bio_methods_t mm_bio_socket_uring_methods = {
	.name = "uring socket",
	.read = mm_bio_uring_read,
	.write = mm_bio_uring_write,
	.writev = mm_bio_uring_writev,
	.flush = mm_bio_uring_not_implemented,
	.read_pending = mm_bio_uring_read_pending,
	.write_pending = mm_bio_uring_not_implemented,
	.shutdown = mm_bio_uring_shutdown,
	.want = mm_bio_uring_want,
	.error = mm_bio_uring_error,
	.free = mm_bio_uring_free,
};
