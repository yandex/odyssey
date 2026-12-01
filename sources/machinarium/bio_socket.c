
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

/* Each prepared SQE holds its own reference until its CQE is dispatched. */
typedef struct {
	mm_bio_recv_t *recv;
} mm_bio_recv_op_t;

struct mm_bio_recv {
	mm_bio_uring_t *owner;
	mm_list_t link;
	mm_list_t socket_link;
	mm_bio_recv_op_t read_op;
	mm_bio_recv_op_t cancel_op;
	mm_io_t *io;
	int fd;
	enum { RECV_IDLE, RECV_WAIT_SQ, RECV_PENDING, RECV_READY } state;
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
		mm_bio_recv_t *recv = mm_container_of(
			mm_list_pop(&owner->deferred), mm_bio_recv_t, link);
		mm_bio_recv_op_t *op;
		if (recv->io) {
			io_uring_prep_recv(sqe, recv->fd, recv->buf,
					   sizeof(recv->buf), 0);
			op = &recv->read_op;
		} else {
			io_uring_prep_cancel(sqe, &recv->read_op, 0);
			op = &recv->cancel_op;
		}
		owner->outstanding++;
		op->recv = recv;
		io_uring_sqe_set_data(sqe, op);
		recv->state = RECV_PENDING;
	}
}

static void mm_bio_recv_queue(mm_bio_recv_t *recv)
{
	recv->state = RECV_WAIT_SQ;
	mm_list_append(&recv->owner->deferred, &recv->link);
	mm_bio_uring_prepare(recv->owner);
}

static int mm_bio_recv_pending(mm_bio_t *bio)
{
	mm_bio_recv_t *recv = bio->state;
	return recv->state == RECV_READY && recv->result > 0 ?
		       recv->result - recv->offset :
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
	if (recv->state == RECV_READY) {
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
			recv->state = RECV_IDLE;
		}
		return size;
	}
	if (io->error) {
		mm_errno_set(io->error);
		return -1;
	}
	if (recv->state == RECV_IDLE) {
		mm_bio_recv_queue(recv);
	}
	io->read_ready = 0;
	mm_errno_set(EWOULDBLOCK);
	return -1;
}

static void mm_bio_recv_destroy(mm_bio_recv_t *recv)
{
	assert(!recv->read_op.recv && !recv->cancel_op.recv);
	if (recv->state == RECV_WAIT_SQ) {
		mm_list_unlink(&recv->link);
	}
	close(recv->fd);
	mm_free(recv);
}

void mm_bio_socket_uring_complete(const struct io_uring_cqe *cqe)
{
	mm_bio_recv_op_t *op = io_uring_cqe_get_data(cqe);
	mm_bio_recv_t *recv = op->recv;
	recv->owner->outstanding--;
	op->recv = NULL;
	if (recv->io == NULL) {
		if (op == &recv->cancel_op && recv->read_op.recv &&
		    cqe->res < 0 && cqe->res != -ENOENT &&
		    cqe->res != -EALREADY) {
			/* The rejected cancel did not wake the original RECV. */
			mm_bio_recv_queue(recv);
			return;
		}
		/* CANCEL targets the address of read_op. Keep it unique until
		 * both CQEs arrive, even if RECV wins the race with CANCEL. */
		if (!recv->read_op.recv && !recv->cancel_op.recv) {
			mm_bio_recv_destroy(recv);
		}
		return;
	}
	recv->result = cqe->res;
	recv->offset = 0;
	recv->state =
		machine_errno_retryable(-cqe->res) ? RECV_IDLE : RECV_READY;
	recv->io->read_ready = 1;
	mm_io_t *io = recv->io;
	mm_cond_signal(io->recv_machine ? &io->recv_cond : &io->cond);
}

static void mm_bio_recv_free(mm_bio_t *bio)
{
	mm_bio_recv_t *recv = bio->state;
	mm_list_unlink(&recv->socket_link);
	if (bio->io->attached == MM_IO_ATTACHED_RECV) {
		bio->io->attached = MM_IO_DETACHED;
		bio->io->recv_machine = NULL;
	}
	mm_bio_init(bio, &mm_bio_socket_methods, bio->io, NULL);
	if (recv->state == RECV_PENDING) {
		recv->io = NULL;
		mm_bio_recv_queue(recv);
		return;
	}
	mm_bio_recv_destroy(recv);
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
