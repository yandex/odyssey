/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <fcntl.h>
#include <liburing.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

#include <machinarium/bio.h>
#include <machinarium/memory.h>

typedef struct mm_uring_socket mm_uring_socket_t;

/* The SQE and any CANCEL targeting it use the address of this operation. */
typedef struct {
	enum { MM_URING_RECV, MM_URING_RECV_CANCEL } kind;
	mm_uring_socket_t *socket;
} mm_uring_op_t;

typedef struct {
	mm_uring_op_t op;
	mm_list_t link; /* on owner->deferred until prepare acquires an SQE */
	enum { OP_IDLE, OP_DEFERRED, OP_IN_FLIGHT } state;
} mm_bio_request_t;

struct mm_uring_socket {
	mm_bio_uring_t *owner;
	mm_bio_request_t read_req;
	mm_bio_request_t cancel_req;
	mm_io_t *io;
	int fd;
	bool ready;
	int result;
	int offset;
	char buf[4096];
};

void mm_bio_uring_init(mm_bio_uring_t *owner, struct io_uring *ring)
{
	owner->ring = ring;
	mm_list_init(&owner->deferred);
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
		mm_uring_socket_t *socket = req->op.socket;
		switch (req->op.kind) {
		case MM_URING_RECV:
			io_uring_prep_recv(sqe, socket->fd, socket->buf,
					   sizeof(socket->buf), 0);
			break;
		case MM_URING_RECV_CANCEL:
			io_uring_prep_cancel(sqe, &socket->read_req.op, 0);
			break;
		}
		io_uring_sqe_set_data(sqe, &req->op);
		req->state = OP_IN_FLIGHT;
	}
}

static void mm_bio_request_queue(mm_bio_request_t *req)
{
	assert(req->state == OP_IDLE);
	req->state = OP_DEFERRED;
	mm_list_append(&req->op.socket->owner->deferred, &req->link);
}

static void mm_bio_request_unqueue(mm_bio_request_t *req)
{
	if (req->state == OP_DEFERRED) {
		mm_list_unlink(&req->link);
		req->state = OP_IDLE;
	}
}

static int mm_bio_recv_pending(mm_bio_t *bio)
{
	mm_uring_socket_t *recv = bio->state;
	return recv->ready && recv->result > 0 ? recv->result - recv->offset :
						 0;
}

static ssize_t mm_bio_recv_read(mm_bio_t *bio, void *buf, size_t size)
{
	mm_uring_socket_t *recv = bio->state;
	mm_io_t *io = bio->io;
	mm_errno_set(0);
	if (size == 0) {
		return 0;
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

static void mm_bio_uring_socket_maybe_free(mm_uring_socket_t *socket)
{
	/* A prepared CANCEL can still target read_req.op after the RECV CQE. */
	if (!socket->io && socket->read_req.state == OP_IDLE &&
	    socket->cancel_req.state == OP_IDLE) {
		close(socket->fd);
		mm_free(socket);
	}
}

static void mm_bio_recv_complete(mm_uring_socket_t *socket, int result)
{
	/* A deferred cancellation no longer has a target. */
	mm_bio_request_unqueue(&socket->cancel_req);
	if (!socket->io) {
		return;
	}
	socket->result = result;
	socket->offset = 0;
	socket->ready = !machine_errno_retryable(-result);
	socket->io->read_ready = 1;
	mm_cond_signal(&socket->io->cond);
}

void mm_bio_socket_uring_complete(const struct io_uring_cqe *cqe)
{
	mm_uring_op_t *op = io_uring_cqe_get_data(cqe);
	mm_bio_request_t *req = mm_container_of(op, mm_bio_request_t, op);
	mm_uring_socket_t *socket = op->socket;
	assert(req->state == OP_IN_FLIGHT);
	req->state = OP_IDLE;
	switch (op->kind) {
	case MM_URING_RECV:
		mm_bio_recv_complete(socket, cqe->res);
		break;
	case MM_URING_RECV_CANCEL:
		if (socket->read_req.state == OP_IN_FLIGHT && cqe->res < 0 &&
		    cqe->res != -ENOENT && cqe->res != -EALREADY) {
			/* The rejected cancel did not wake the original RECV. */
			mm_bio_request_queue(req);
		}
		break;
	}
	mm_bio_uring_socket_maybe_free(socket);
}

static void mm_bio_uring_socket_free(mm_bio_t *bio)
{
	mm_uring_socket_t *socket = bio->state;
	mm_bio_init(bio, &mm_bio_socket_methods, bio->io, NULL);
	socket->io = NULL;
	mm_bio_request_unqueue(&socket->read_req);
	if (socket->read_req.state == OP_IN_FLIGHT) {
		mm_bio_request_queue(&socket->cancel_req);
	}
	mm_bio_uring_socket_maybe_free(socket);
}

static ssize_t mm_bio_unsupported_write(size_t *processed)
{
	if (processed) {
		*processed = 0;
	}
	mm_errno_set(ENOSYS);
	return -1;
}

static ssize_t mm_bio_uring_socket_write(mm_bio_t *bio, const void *buf,
					 size_t size, size_t *processed)
{
	(void)bio;
	(void)buf;
	(void)size;
	return mm_bio_unsupported_write(processed);
}

static ssize_t mm_bio_uring_socket_writev(mm_bio_t *bio,
					  const struct iovec *iov, int count,
					  size_t *processed)
{
	(void)bio;
	(void)iov;
	(void)count;
	return mm_bio_unsupported_write(processed);
}

static int mm_bio_uring_socket_shutdown(mm_bio_t *bio, uint32_t timeout)
{
	(void)bio;
	(void)timeout;
	mm_errno_set(ENOSYS);
	return -1;
}

static int mm_bio_uring_socket_write_pending(mm_bio_t *bio)
{
	(void)bio;
	return 0;
}

static int mm_bio_uring_socket_want(mm_bio_t *bio)
{
	(void)bio;
	return 0;
}

static const char *mm_bio_uring_socket_error(mm_bio_t *bio)
{
	return mm_bio_socket_methods.error(bio);
}

static const mm_bio_methods_t mm_bio_uring_socket_methods = {
	.name = "uring socket",
	.read = mm_bio_recv_read,
	.write = mm_bio_uring_socket_write,
	.writev = mm_bio_uring_socket_writev,
	.read_pending = mm_bio_recv_pending,
	.write_pending = mm_bio_uring_socket_write_pending,
	.shutdown = mm_bio_uring_socket_shutdown,
	.want = mm_bio_uring_socket_want,
	.error = mm_bio_uring_socket_error,
	.free = mm_bio_uring_socket_free,
};

int mm_bio_socket_uring_attach(mm_io_t *io, mm_bio_uring_t *owner)
{
	mm_bio_t *bio = &io->bio_slots[MM_BIO_SOCKET];
	if (bio->methods != &mm_bio_socket_methods) {
		mm_errno_set(EINPROGRESS);
		return -1;
	}
	mm_uring_socket_t *socket = mm_calloc(1, sizeof(*socket));
	if (socket == NULL) {
		return -1;
	}
	/* A prepared SQE names its fd by number until submission. */
	socket->fd = fcntl(io->fd, F_DUPFD_CLOEXEC, 0);
	if (socket->fd == -1) {
		mm_errno_set(errno);
		mm_free(socket);
		return -1;
	}
	socket->io = io;
	socket->owner = owner;
	socket->read_req.op =
		(mm_uring_op_t){ .kind = MM_URING_RECV, .socket = socket };
	socket->cancel_req.op = (mm_uring_op_t){ .kind = MM_URING_RECV_CANCEL,
						 .socket = socket };
	mm_bio_init(bio, &mm_bio_uring_socket_methods, io, socket);
	return 0;
}
