/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <unistd.h>

#include <machinarium/bio.h>
#include <machinarium/machine.h>
#include <machinarium/socket.h>

static int mm_connect_native(mm_io_t *io, struct sockaddr *sa, uint32_t time_ms)
{
	if (mm_io_socket(io, sa) == -1) {
		goto error;
	}

	int rc = mm_socket_connect(io->fd, sa);
	if (rc == -1 && errno != EINPROGRESS) {
		mm_errno_set(errno);
		goto error;
	}
	if (mm_io_attach(io) == -1) {
		goto error;
	}
	if (rc == 0) {
		return 0;
	}

	if (mm_io_wait(io, time_ms) == -1) {
		mm_io_detach(io);
		goto error;
	}
	rc = mm_socket_error(io->handle.fd);
	if (rc != 0) {
		mm_loop_delete(&mm_self->loop, &io->handle);
		mm_errno_set(rc);
		goto error;
	}
	return 0;

error:
	if (io->fd != -1) {
		close(io->fd);
		io->fd = -1;
	}
	io->handle.fd = -1;
	io->attached = 0;
	return -1;
}

static int mm_close_native(mm_io_t *io)
{
	return close(io->fd);
}

const mm_socket_ops_t mm_socket_native = {
	.bio = &mm_bio_socket_methods,
	.create = mm_socket,
	.connect = mm_connect_native,
	.close = mm_close_native,
};

#ifdef HAVE_IO_URING
static int mm_close_uring(mm_io_t *io)
{
	mm_bio_free(&io->bio_slots[MM_BIO_SOCKET]);
	return mm_close_native(io);
}

const mm_socket_ops_t mm_socket_uring = {
	.bio = &mm_bio_socket_uring_methods,
	.create = mm_socket,
	.connect = mm_connect_native,
	.close = mm_close_uring,
};
#endif
