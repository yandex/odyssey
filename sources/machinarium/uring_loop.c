/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <fcntl.h>
#include <liburing.h>
#include <poll.h>

#include <machinarium/uring_loop.h>
#include <machinarium/memory.h>

typedef struct {
	mm_poll_t poll;
	struct io_uring ring;
	mm_bio_uring_t bio;
	mm_list_t watches;
} mm_uring_loop_t;

/* A service fd can be deleted and reused before its poll CQE arrives. */
typedef struct mm_uring_watch {
	mm_list_t link;
	mm_fd_t *handle;
	mm_uring_op_t poll_op;
	mm_uring_op_t cancel_op;
	int fd;
	unsigned outstanding;
	bool cancelling;
} mm_uring_watch_t;

mm_bio_uring_t *mm_uring_poll_owner(mm_poll_t *poll)
{
	if (poll->iface != &mm_uring_if) {
		return NULL;
	}
	return &((mm_uring_loop_t *)poll)->bio;
}

static mm_poll_t *mm_uring_create(void)
{
	mm_uring_loop_t *loop = mm_calloc(1, sizeof(*loop));
	if (!loop) {
		return NULL;
	}
	struct io_uring_params params = { 0 };
	int rc = io_uring_queue_init_params(32, &loop->ring, &params);
	if (rc < 0) {
		mm_free(loop);
		errno = -rc;
		return NULL;
	}
	unsigned required = IORING_FEAT_NODROP | IORING_FEAT_EXT_ARG;
	if ((params.features & required) != required) {
		io_uring_queue_exit(&loop->ring);
		mm_free(loop);
		errno = ENOTSUP;
		return NULL;
	}
	loop->poll.iface = &mm_uring_if;
	mm_list_init(&loop->watches);
	mm_bio_uring_init(&loop->bio, &loop->ring);
	return &loop->poll;
}

static int mm_uring_add(mm_poll_t *poll, mm_fd_t *fd, mm_fd_callback_t on_read,
			void *arg, mm_fd_callback_t on_write, void *write_arg,
			mm_fd_callback_t on_err, void *err_arg,
			mm_fd_callback_t on_close, void *close_arg)
{
	(void)write_arg;
	(void)err_arg;
	(void)close_arg;
	if (!on_read || on_write || on_err || on_close) {
		errno = ENOTSUP;
		return -1;
	}
	if (fd->mask) {
		errno = EEXIST;
		return -1;
	}
	mm_uring_watch_t *watch = mm_calloc(1, sizeof(*watch));
	if (!watch) {
		return -1;
	}
	watch->fd = fcntl(fd->fd, F_DUPFD_CLOEXEC, 0);
	if (watch->fd == -1) {
		mm_free(watch);
		return -1;
	}
	mm_uring_loop_t *loop = (mm_uring_loop_t *)poll;
	watch->handle = fd;
	watch->poll_op =
		(mm_uring_op_t){ .kind = MM_URING_POLL, .owner.watch = watch };
	watch->cancel_op = (mm_uring_op_t){ .kind = MM_URING_POLL_CANCEL,
					    .owner.watch = watch };
	fd->on_read = on_read;
	fd->on_read_arg = arg;
	fd->mask = MM_R;
	mm_list_append(&loop->watches, &watch->link);
	return 0;
}

static void mm_uring_watch_free(mm_uring_watch_t *watch)
{
	mm_list_unlink(&watch->link);
	close(watch->fd);
	mm_free(watch);
}

static void mm_uring_watch_detach(mm_uring_watch_t *watch)
{
	watch->handle = NULL;
	if (!watch->outstanding) {
		mm_uring_watch_free(watch);
	}
}

static int mm_uring_del(mm_poll_t *poll, mm_fd_t *fd)
{
	mm_uring_loop_t *loop = (mm_uring_loop_t *)poll;
	mm_list_t *i;
	mm_list_foreach (&loop->watches, i) {
		mm_uring_watch_t *watch =
			mm_container_of(i, mm_uring_watch_t, link);
		if (watch->handle == fd) {
			fd->mask = 0;
			fd->on_read = NULL;
			fd->on_read_arg = NULL;
			mm_uring_watch_detach(watch);
			return 0;
		}
	}
	errno = ENOENT;
	return -1;
}

static void mm_uring_prepare_watches(mm_uring_loop_t *loop)
{
	mm_list_t *i;
	mm_list_foreach (&loop->watches, i) {
		mm_uring_watch_t *watch =
			mm_container_of(i, mm_uring_watch_t, link);
		if ((watch->handle && watch->outstanding) ||
		    watch->cancelling) {
			continue;
		}
		struct io_uring_sqe *sqe = io_uring_get_sqe(&loop->ring);
		if (sqe == NULL) {
			return;
		}
		if (watch->handle) {
			io_uring_prep_poll_multishot(sqe, watch->fd, POLLIN);
			io_uring_sqe_set_data(sqe, &watch->poll_op);
		} else {
			io_uring_prep_cancel(sqe, &watch->poll_op, 0);
			io_uring_sqe_set_data(sqe, &watch->cancel_op);
			watch->cancelling = true;
		}
		watch->outstanding++;
	}
}

static int mm_uring_dispatch(struct io_uring_cqe *cqe)
{
	const mm_uring_op_t *op = io_uring_cqe_get_data(cqe);
	switch (op->kind) {
	case MM_URING_RECV:
	case MM_URING_RECV_CANCEL:
		mm_bio_socket_uring_complete(cqe);
		return 0;
	case MM_URING_POLL:
	case MM_URING_POLL_CANCEL:
		break;
	default:
		abort();
	}
	mm_uring_watch_t *watch = op->owner.watch;
	if (!(cqe->flags & IORING_CQE_F_MORE)) {
		watch->outstanding--;
	}
	if (!watch->handle) {
		if (!watch->outstanding) {
			mm_uring_watch_free(watch);
		} else if (op->kind == MM_URING_POLL_CANCEL && cqe->res < 0 &&
			   cqe->res != -ENOENT && cqe->res != -EALREADY) {
			watch->cancelling = false;
		}
		return 0;
	}
	if (cqe->res < 0) {
		errno = cqe->res == -EINVAL ? ENOTSUP : -cqe->res;
		return -1;
	}
	watch->handle->last_event = MM_R;
	watch->handle->on_read(watch->handle);
	return 0;
}

static int mm_uring_step(mm_poll_t *poll, int timeout)
{
	mm_uring_loop_t *loop = (mm_uring_loop_t *)poll;
	struct io_uring *ring = &loop->ring;
	for (;;) {
		mm_uring_prepare_watches(loop);
		mm_bio_uring_prepare(&loop->bio);
		if (!io_uring_sq_ready(ring)) {
			break;
		}
		int rc = io_uring_submit(ring);
		if (rc == -EBUSY || rc == -EAGAIN || rc == -EINTR || rc == 0) {
			/* Reap available CQEs and retry submission next step. */
			timeout = 0;
			break;
		}
		if (rc < 0) {
			errno = -rc;
			return -1;
		}
		/* Even a partial submit may make room for a deferred RECV. */
	}
	/* Bound each drain so service notifications cannot starve the scheduler. */
	struct io_uring_cqe *cqes[32];
	int rc;
	if (timeout == 0) {
		rc = io_uring_peek_cqe(ring, &cqes[0]);
	} else if (timeout < 0) {
		rc = io_uring_wait_cqe(ring, &cqes[0]);
	} else {
		struct __kernel_timespec ts = { .tv_sec = timeout / 1000,
						.tv_nsec = (timeout % 1000) *
							   1000000L };
		rc = io_uring_wait_cqe_timeout(ring, &cqes[0], &ts);
	}
	if (rc == -EAGAIN || rc == -EINTR || rc == -ETIME) {
		return 0;
	}
	if (rc < 0) {
		errno = -rc;
		return -1;
	}
	unsigned count = io_uring_peek_batch_cqe(ring, cqes,
						 sizeof(cqes) / sizeof(*cqes));
	for (unsigned i = 0; i < count; i++) {
		rc = mm_uring_dispatch(cqes[i]);
		io_uring_cqe_seen(ring, cqes[i]);
		if (rc < 0) {
			return -1;
		}
	}
	return count;
}

static int mm_uring_shutdown(mm_poll_t *poll)
{
	mm_uring_loop_t *loop = (mm_uring_loop_t *)poll;
	mm_list_t *i, *next;
	mm_list_foreach_safe (&loop->watches, i, next) {
		mm_uring_watch_detach(
			mm_container_of(i, mm_uring_watch_t, link));
	}
	mm_bio_uring_shutdown(&loop->bio);
	while (!mm_list_empty(&loop->watches) || loop->bio.outstanding) {
		if (mm_uring_step(poll, -1) == -1) {
			return -1;
		}
	}
	io_uring_queue_exit(&loop->ring);
	return 0;
}

static void mm_uring_free(mm_poll_t *poll)
{
	mm_free(poll);
}

mm_pollif_t mm_uring_if = { .name = "io_uring",
			    .create = mm_uring_create,
			    .free = mm_uring_free,
			    .shutdown = mm_uring_shutdown,
			    .step = mm_uring_step,
			    .add = mm_uring_add,
			    .del = mm_uring_del };
