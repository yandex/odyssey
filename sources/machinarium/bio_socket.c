
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <string.h>
#include <sys/socket.h>

#include <machinarium/machinarium.h>
#include <machinarium/io.h>
#include <machinarium/bio.h>
#include <machinarium/socket.h>

#ifdef HAVE_IO_URING
#include <fcntl.h>
#include <liburing.h>
#include <machinarium/memory.h>
#include <machinarium/uring_loop.h>
#endif

static ssize_t mm_bio_socket_read(mm_bio_t *bio, void *buf, size_t size)
{
	mm_io_t *io = bio->io;
	mm_errno_set(0);
	if (io->error) {
		mm_errno_set(io->error);
		return -1;
	}
	ssize_t rc;
	rc = mm_socket_read(io->fd, buf, size);

	if (rc > 0) {
		/* do not set read_ready to 0 - there can be more bytes in socket */
		return rc;
	}
	io->read_ready = 0;
	if (rc < 0) {
		int errno_ = errno;
		mm_errno_set(errno_);
		if (machine_errno_retryable(errno_)) {
			return -1;
		}
	}
	/* error or eof */
	io->connected = 0;
	return rc;
}

static ssize_t mm_bio_socket_write(mm_bio_t *bio, const void *buf, size_t size,
				   size_t *processed)
{
	(void)processed;
	mm_io_t *io = bio->io;
	mm_errno_set(0);
	ssize_t rc;
	rc = mm_socket_write(io->fd, buf, size);
	if (rc > 0) {
		return rc;
	}
	int errno_ = errno;
	mm_errno_set(errno_);
	if (machine_errno_retryable(errno_)) {
		return -1;
	}
	io->connected = 0;
	return -1;
}

static ssize_t mm_bio_socket_writev(mm_bio_t *bio, const struct iovec *iov,
				    int iovcnt, size_t *processed)
{
	(void)processed;
	mm_io_t *io = bio->io;
	ssize_t rc;
	rc = mm_socket_writev(io->fd, iov, iovcnt);
	if (rc > 0) {
		return rc;
	}
	int errno_ = errno;
	mm_errno_set(errno_);
	if (machine_errno_retryable(errno_)) {
		return -1;
	}
	io->connected = 0;
	return -1;
}

static int mm_bio_socket_read_pending(mm_bio_t *bio)
{
	mm_io_t *io = bio->io;
	return mm_socket_read_pending(io->fd);
}

static int mm_bio_socket_write_pending(mm_bio_t *bio)
{
	(void)bio;
	return 0;
}

static int mm_bio_socket_shutdown(mm_bio_t *bio, uint32_t timeout)
{
	(void)timeout;
	mm_io_t *io = bio->io;
	mm_errno_set(0);

	int rc = shutdown(io->fd, SHUT_RDWR);

	if (rc == -1) {
		return MM_NOTOK_RETCODE;
	}

	return MM_OK_RETCODE;
}

static int mm_bio_socket_want(mm_bio_t *bio)
{
	(void)bio;
	return 0;
}

static const char *mm_bio_socket_error(mm_bio_t *bio)
{
	mm_io_t *io = bio->io;
	if (io->error) {
		return strerror(io->error);
	}
	return NULL;
}

static void mm_bio_socket_free(mm_bio_t *bio)
{
	(void)bio;
}

const mm_bio_methods_t mm_bio_socket_methods = {
	.name = "socket",
	.read = mm_bio_socket_read,
	.write = mm_bio_socket_write,
	.writev = mm_bio_socket_writev,
	.read_pending = mm_bio_socket_read_pending,
	.write_pending = mm_bio_socket_write_pending,
	.shutdown = mm_bio_socket_shutdown,
	.want = mm_bio_socket_want,
	.error = mm_bio_socket_error,
	.free = mm_bio_socket_free,
};

#ifdef HAVE_IO_URING
typedef struct mm_bio_recv mm_bio_recv_t;

typedef struct {
	mm_uring_op_t op;
	mm_list_t link; /* on owner->deferred until the loop prepares its SQE */
	enum { OP_IDLE, OP_DEFERRED, OP_IN_FLIGHT } state;
} mm_bio_request_t;

struct mm_bio_recv {
	mm_bio_uring_t *owner;
	mm_list_t socket_link;
	mm_bio_request_t read_req;
	mm_bio_request_t cancel_req;
	mm_io_t *io;
	int fd;
	enum { CANCEL_NONE, CANCEL_REQUESTED, CANCEL_SUCCEEDED } cancel;
	bool ready;
	int result;
	int offset;
	char buf[4096];
};

void mm_bio_uring_init(mm_bio_uring_t *owner, struct io_uring *ring)
{
	owner->ring = ring;
	mm_list_init(&owner->deferred);
	mm_list_init(&owner->sockets);
	owner->outstanding = 0;
}

void mm_bio_uring_prepare(mm_bio_uring_t *owner)
{
	while (!mm_list_empty(&owner->deferred)) {
		struct io_uring_sqe *sqe = io_uring_get_sqe(owner->ring);
		if (sqe == NULL) {
			return;
		}
		mm_bio_request_t *req = mm_container_of(
			mm_list_pop(&owner->deferred), mm_bio_request_t, link);
		assert(req->state == OP_DEFERRED);
		mm_bio_recv_t *recv = req->op.owner.recv;
		if (req->op.kind == MM_URING_RECV) {
			io_uring_prep_recv(sqe, recv->fd, recv->buf,
					   sizeof(recv->buf), 0);
		} else {
			assert(req->op.kind == MM_URING_RECV_CANCEL);
			io_uring_prep_cancel(sqe, &recv->read_req.op, 0);
		}
		/* The prepared SQE holds a reference through its own CQE. */
		req->state = OP_IN_FLIGHT;
		owner->outstanding++;
		io_uring_sqe_set_data(sqe, &req->op);
	}
}

static void mm_bio_request_queue(mm_bio_request_t *req)
{
	assert(req->state == OP_IDLE);
	mm_bio_uring_t *owner = req->op.owner.recv->owner;
	req->state = OP_DEFERRED;
	mm_list_append(&owner->deferred, &req->link);
}

static void mm_bio_request_unqueue(mm_bio_request_t *req)
{
	if (req->state == OP_DEFERRED) {
		mm_list_unlink(&req->link);
		req->state = OP_IDLE;
	}
}

static void mm_bio_recv_cancel(mm_bio_recv_t *recv)
{
	mm_bio_request_unqueue(&recv->read_req);
	if (recv->read_req.state == OP_IN_FLIGHT &&
	    recv->cancel == CANCEL_NONE) {
		recv->cancel = CANCEL_REQUESTED;
		mm_bio_request_queue(&recv->cancel_req);
	}
}

static int mm_bio_recv_pending(mm_bio_t *bio)
{
	if (mm_io_check_owner(bio->io) == -1) {
		return -1;
	}
	mm_bio_recv_t *recv = bio->state;
	return recv->ready && recv->result > 0 ? recv->result - recv->offset :
						 0;
}

static ssize_t mm_bio_recv_read(mm_bio_t *bio, void *buf, size_t size)
{
	if (mm_io_check_owner(bio->io) == -1) {
		return -1;
	}
	mm_bio_recv_t *recv = bio->state;
	mm_io_t *io = bio->io;
	mm_errno_set(0);
	if (size == 0) {
		return 0;
	}
	/* Buffered bytes can be read while CANCEL still references the RECV operation. */
	if (recv->cancel != CANCEL_NONE && !mm_bio_recv_pending(bio)) {
		io->read_ready = 0;
		mm_errno_set(EWOULDBLOCK);
		return -1;
	}
	if (recv->ready) {
		if (recv->result <= 0) {
			int error =
				recv->result < 0 ? -recv->result : io->error;
			io->connected = 0;
			io->read_ready = 0;
			mm_errno_set(error);
			return error ? -1 : 0;
		}
		size_t left = recv->result - recv->offset;
		if (size > left) {
			size = left;
		}
		memcpy(buf, recv->buf + recv->offset, size);
		recv->offset += size;
		if (recv->offset == recv->result) {
			/* The socket may still contain more than this RECV read. */
			recv->ready = false;
		}
		return size;
	}
	if (io->error) {
		mm_errno_set(io->error);
		return -1;
	}
	if (recv->read_req.state == OP_IDLE) {
		mm_bio_request_queue(&recv->read_req);
	}
	io->read_ready = 0;
	mm_errno_set(EWOULDBLOCK);
	return -1;
}

static bool mm_bio_recv_has_outstanding_ops(const mm_bio_recv_t *recv)
{
	return recv->read_req.state != OP_IDLE ||
	       recv->cancel_req.state != OP_IDLE;
}

static void mm_bio_recv_destroy(mm_bio_recv_t *recv)
{
	assert(!mm_bio_recv_has_outstanding_ops(recv));
	close(recv->fd);
	mm_free(recv);
}

static void mm_bio_recv_wakeup(mm_io_t *io)
{
	io->read_ready = 1;
	mm_cond_signal(io->recv_machine ? &io->recv_cond : &io->cond);
}

static void mm_bio_recv_complete_read(mm_bio_recv_t *recv, int result)
{
	/* If CANCEL hasn't got an SQE yet, its target is already gone. */
	mm_bio_request_unqueue(&recv->cancel_req);
	recv->result = result;
	recv->offset = 0;
	recv->ready = !machine_errno_retryable(-result);

	/* The last CQE wakes waiters. Deliver bytes now if CANCEL is pending. */
	if (result > 0 && recv->io && recv->cancel_req.state == OP_IN_FLIGHT) {
		mm_bio_recv_wakeup(recv->io);
	}
}

static void mm_bio_recv_complete_cancel(mm_bio_recv_t *recv, int result)
{
	if (result == 0) {
		recv->cancel = CANCEL_SUCCEEDED;
	} else if (recv->read_req.state == OP_IN_FLIGHT && result < 0 &&
		   result != -ENOENT && result != -EALREADY) {
		/* The rejected cancel did not wake the original RECV. */
		mm_bio_request_queue(&recv->cancel_req);
	}
}

void mm_bio_socket_uring_complete(const struct io_uring_cqe *cqe)
{
	mm_uring_op_t *op = io_uring_cqe_get_data(cqe);
	mm_bio_request_t *req = mm_container_of(op, mm_bio_request_t, op);
	mm_bio_recv_t *recv = op->owner.recv;
	assert(req->state == OP_IN_FLIGHT);
	req->state = OP_IDLE;
	recv->owner->outstanding--;
	if (op->kind == MM_URING_RECV) {
		mm_bio_recv_complete_read(recv, cqe->res);
	} else {
		mm_bio_recv_complete_cancel(recv, cqe->res);
	}
	/* A prepared CANCEL still references read_req.op after RECV completes. */
	if (mm_bio_recv_has_outstanding_ops(recv)) {
		return;
	}
	if (!recv->io) {
		mm_bio_recv_destroy(recv);
		return;
	}
	if (recv->cancel == CANCEL_SUCCEEDED && recv->result == -ECANCELED) {
		recv->ready = false;
	}
	recv->cancel = CANCEL_NONE;
	mm_bio_recv_wakeup(recv->io);
}

static void mm_bio_recv_unbind(mm_bio_t *bio)
{
	mm_bio_recv_t *recv = bio->state;
	mm_list_unlink(&recv->socket_link);
	recv->io = NULL;
	if (bio->io->attached == MM_IO_ATTACHED_RECV) {
		bio->io->attached = MM_IO_DETACHED;
		bio->io->recv_machine = NULL;
	}
	mm_bio_init(bio, &mm_bio_socket_methods, bio->io, NULL);
}

static void mm_bio_recv_free(mm_bio_t *bio)
{
	mm_bio_recv_t *recv = bio->state;
	mm_bio_recv_unbind(bio);
	mm_bio_recv_cancel(recv);
	if (!mm_bio_recv_has_outstanding_ops(recv)) {
		mm_bio_recv_destroy(recv);
	}
}

int mm_bio_socket_uring_detach(mm_io_t *io)
{
	mm_bio_t *bio = &io->bio_slots[MM_BIO_SOCKET];
	mm_bio_recv_t *recv = bio->state;
	if (!mm_list_empty(&io->recv_cond.awaiters) ||
	    mm_io_read_pending(io) > 0) {
		mm_errno_set(EBUSY);
		return -1;
	}
	mm_bio_recv_cancel(recv);
	if (mm_bio_recv_has_outstanding_ops(recv)) {
		mm_errno_set(EBUSY);
		return -1;
	}
	/* The native BIO must still report a terminal RECV result. */
	if (recv->ready) {
		io->connected = 0;
		io->read_ready = 0;
		if (recv->result < 0) {
			io->error = -recv->result;
		}
	}
	mm_bio_recv_unbind(bio);
	mm_bio_recv_destroy(recv);
	return 0;
}

static const mm_bio_methods_t mm_bio_recv_methods = {
	.name = "uring socket",
	.read = mm_bio_recv_read,
	.write = mm_bio_socket_write,
	.writev = mm_bio_socket_writev,
	.read_pending = mm_bio_recv_pending,
	.write_pending = mm_bio_socket_write_pending,
	.shutdown = mm_bio_socket_shutdown,
	.want = mm_bio_socket_want,
	.error = mm_bio_socket_error,
	.free = mm_bio_recv_free,
};

int mm_bio_socket_uring_attach(mm_io_t *io, mm_bio_uring_t *owner)
{
	mm_bio_t *bio = &io->bio_slots[MM_BIO_SOCKET];
	if (bio->methods != &mm_bio_socket_methods) {
		mm_errno_set(EINPROGRESS);
		return -1;
	}
	mm_bio_recv_t *recv = mm_calloc(1, sizeof(*recv));
	if (recv == NULL) {
		return -1;
	}
	/* A prepared SQE names its fd by number until submission. */
	recv->fd = fcntl(io->fd, F_DUPFD_CLOEXEC, 0);
	if (recv->fd == -1) {
		mm_errno_set(errno);
		mm_free(recv);
		return -1;
	}
	recv->io = io;
	recv->owner = owner;
	recv->read_req.op =
		(mm_uring_op_t){ .kind = MM_URING_RECV, .owner.recv = recv };
	recv->cancel_req.op = (mm_uring_op_t){ .kind = MM_URING_RECV_CANCEL,
					       .owner.recv = recv };
	mm_list_append(&owner->sockets, &recv->socket_link);
	mm_bio_init(bio, &mm_bio_recv_methods, io, recv);
	return 0;
}

void mm_bio_uring_shutdown(mm_bio_uring_t *owner)
{
	/* A stopped machine may still own open sockets. Unlink their BIOs
	 * before draining, so a late CQE cannot wake a stopped coroutine. */
	while (!mm_list_empty(&owner->sockets)) {
		mm_bio_recv_t *recv = mm_container_of(
			owner->sockets.next, mm_bio_recv_t, socket_link);
		mm_io_t *io = recv->io;
		if (!io->error) {
			io->error = ECANCELED;
		}
		io->connected = 0;
		io->read_ready = 0;
		mm_cond_init(&io->recv_cond);
		mm_bio_free(&io->bio_slots[MM_BIO_SOCKET]);
	}
}
#endif
