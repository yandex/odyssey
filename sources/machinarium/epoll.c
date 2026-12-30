
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <assert.h>
#include <string.h>
#include <errno.h>

#include <unistd.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>

#include <machinarium/machinarium.h>
#include <machinarium/epoll.h>
#include <machinarium/memory.h>

typedef struct mm_epoll_t mm_epoll_t;

struct mm_epoll_t {
	mm_poll_t poll;
	int fd;
	struct epoll_event *list;
	int size;
	int count;

	struct {
		int fd;
		mm_signal_cb_t cb;
		void *cb_arg;
	} signal;
};

static int init_signalfd(mm_epoll_t *epoll)
{
	epoll->signal.cb = NULL;
	epoll->signal.cb_arg = NULL;

	sigset_t mask;
	sigemptyset(&mask);
	epoll->signal.fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
	if (epoll->signal.fd == -1) {
		return -1;
	}

	struct epoll_event ev;
	ev.events = EPOLLET | EPOLLIN | EPOLLRDHUP;
	assert(epoll->count < epoll->size);
	ev.data.ptr = (void *)(&epoll->signal);

	if (epoll_ctl(epoll->fd, EPOLL_CTL_ADD, epoll->signal.fd, &ev) != -1) {
		epoll->count++;
	} else {
		close(epoll->signal.fd);
		return -1;
	}

	return 0;
}

static mm_poll_t *mm_epoll_create(void)
{
	mm_epoll_t *epoll;
	epoll = mm_malloc(sizeof(mm_epoll_t));
	if (epoll == NULL) {
		return NULL;
	}
	epoll->poll.iface = &mm_epoll_if;
	epoll->count = 0;
	epoll->size = 1024;
	int size = sizeof(struct epoll_event) * epoll->size;
	epoll->list = mm_malloc(size);
	if (epoll->list == NULL) {
		mm_free(epoll);
		return NULL;
	}
	memset(epoll->list, 0, size);
	epoll->fd = epoll_create1(EPOLL_CLOEXEC);
	if (epoll->fd == -1) {
		mm_free(epoll->list);
		mm_free(epoll);
		return NULL;
	}

	if (init_signalfd(epoll)) {
		close(epoll->fd);
		mm_free(epoll->list);
		mm_free(epoll);
		return NULL;
	}

	return &epoll->poll;
}

static void mm_epoll_free(mm_poll_t *poll)
{
	mm_epoll_t *epoll = (mm_epoll_t *)poll;
	if (epoll->list) {
		mm_free(epoll->list);
	}
	mm_free(poll);
}

static int mm_epoll_shutdown(mm_poll_t *poll)
{
	mm_epoll_t *epoll = (mm_epoll_t *)poll;
	if (epoll->fd != -1) {
		close(epoll->fd);
		epoll->fd = -1;
	}
	if (epoll->signal.fd != -1) {
		close(epoll->signal.fd);
		epoll->signal.fd = -1;
	}
	return 0;
}

static inline int mm_epoll_is_read_event(const struct epoll_event *ev)
{
	return ev->events & EPOLLIN;
}

static inline int mm_epoll_is_write_event(const struct epoll_event *ev)
{
	return ev->events & EPOLLOUT;
}

static inline int mm_epoll_is_err_event(const struct epoll_event *ev)
{
	return ev->events & EPOLLERR;
}

static inline int mm_epoll_is_close_event(const struct epoll_event *ev)
{
	return ev->events & EPOLLHUP || ev->events & EPOLLRDHUP;
}

static inline int drain_signals(mm_epoll_t *epoll)
{
	while (1) {
		struct signalfd_siginfo si;
		int rc = read(epoll->signal.fd, &si, sizeof(si));
		if (rc != sizeof(si)) {
			if (errno == EINTR) {
				continue;
			}
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				break;
			}

			return 1;
		}

		if (epoll->signal.cb != NULL) {
			epoll->signal.cb(epoll->signal.cb_arg, si.ssi_signo);
		}
	}

	return 0;
}

static int mm_epoll_step(mm_poll_t *poll, int timeout)
{
	mm_epoll_t *epoll = (mm_epoll_t *)poll;
	if (epoll->count == 0) {
		/* the signalfd keeps epoll->count >= 1, so step never sees an empty poll */
		return 0;
	}
	int count;
	count = epoll_wait(epoll->fd, epoll->list, epoll->count, timeout);
	if (count <= 0) {
		return 0;
	}
	int i = 0;
	while (i < count) {
		struct epoll_event *ev = &epoll->list[i];

		/* see init_signalfd */
		if (ev->data.ptr == (void *)(&epoll->signal)) {
			if (drain_signals(epoll) != 0) {
				return -1;
			}
			++i;
			continue;
		}

		mm_fd_t *fd = ev->data.ptr;

		fd->last_event = 0;

		if (mm_epoll_is_err_event(ev) && (fd->mask & MM_ERR)) {
			fd->last_event |= MM_ERR;
			assert(fd->on_err);
			fd->on_err(fd);
		}

		if (mm_epoll_is_close_event(ev) && (fd->mask & MM_CLOSE)) {
			fd->last_event |= MM_CLOSE;
			assert(fd->on_close);
			fd->on_close(fd);
		}

		if (mm_epoll_is_read_event(ev) && (fd->mask & MM_R)) {
			fd->last_event |= MM_R;
			assert(fd->on_read);
			fd->on_read(fd);
		}

		if (mm_epoll_is_write_event(ev) && (fd->mask & MM_W)) {
			fd->last_event |= MM_W;
			assert(fd->on_write);
			fd->on_write(fd);
		}

		i++;
	}
	return count;
}

static inline int mm_epoll_modify(mm_poll_t *poll, mm_fd_t *fd, int mask)
{
	if (fd->mask == mask) {
		return 0;
	}
	mm_epoll_t *epoll = (mm_epoll_t *)poll;
	struct epoll_event ev;
	int rc;

	ev.events = EPOLLET;
	if (mask & MM_R) {
		ev.events |= (EPOLLIN | EPOLLRDHUP);
	}
	if (mask & MM_W) {
		ev.events |= EPOLLOUT;
	}
	ev.data.ptr = fd;
	if (fd->mask == 0) {
		mm_epoll_t *epoll = (mm_epoll_t *)poll;
		if ((epoll->count + 1) > epoll->size) {
			int size = epoll->size * 2;
			void *ptr = mm_realloc(
				epoll->list, sizeof(struct epoll_event) * size);
			if (ptr == NULL) {
				return -1;
			}
			epoll->list = ptr;
			epoll->size = size;
		}

		rc = epoll_ctl(epoll->fd, EPOLL_CTL_ADD, fd->fd, &ev);
		if (rc != -1) {
			epoll->count++;
		}
	} else if (mask == 0) {
		rc = epoll_ctl(epoll->fd, EPOLL_CTL_DEL, fd->fd, &ev);
		if (rc != -1) {
			epoll->count--;
		}
	} else {
		rc = epoll_ctl(epoll->fd, EPOLL_CTL_MOD, fd->fd, &ev);
	}
	if (rc == -1) {
		return -1;
	}
	fd->mask = mask;
	return 0;
}

static int mm_epoll_add(mm_poll_t *poll, mm_fd_t *fd, mm_fd_callback_t on_read,
			void *on_read_arg, mm_fd_callback_t on_write,
			void *on_write_arg, mm_fd_callback_t on_err,
			void *on_err_arg, mm_fd_callback_t on_close,
			void *on_close_arg)
{
	fd->on_read = on_read;
	fd->on_read_arg = on_read_arg;
	fd->on_write = on_write;
	fd->on_write_arg = on_write_arg;
	fd->on_err = on_err;
	fd->on_err_arg = on_err_arg;
	fd->on_close = on_close;
	fd->on_close_arg = on_close_arg;

	int mask = 0;
	if (fd->on_read != NULL) {
		mask |= MM_R;
	}
	if (fd->on_write != NULL) {
		mask |= MM_W;
	}
	if (fd->on_err != NULL) {
		mask |= MM_ERR;
	}
	if (fd->on_close != NULL) {
		mask |= MM_CLOSE;
	}

	return mm_epoll_modify(poll, fd, mask);
}

static int mm_epoll_del(mm_poll_t *poll, mm_fd_t *fd)
{
	fd->on_read = NULL;
	fd->on_read_arg = NULL;
	fd->on_write = NULL;
	fd->on_write_arg = NULL;

	return mm_epoll_modify(poll, fd, 0);
}

static int mm_epoll_sigset(mm_poll_t *poll, sigset_t *set, sigset_t *ignore,
			   mm_signal_cb_t cb, void *arg)
{
	mm_epoll_t *epoll = (mm_epoll_t *)poll;

	if (ignore) {
		for (int signo = 1; signo < NSIG; ++signo) {
			if (sigismember(ignore, signo)) {
				signal(signo, SIG_IGN);
			}
		}
	}

	sigset_t mask;
	sigemptyset(&mask);
	if (set) {
		for (int signo = 1; signo < NSIG; ++signo) {
			if (!sigismember(set, signo)) {
				continue;
			}
			if (ignore && sigismember(ignore, signo)) {
				continue;
			}
			if (signo == SIGKILL || signo == SIGSTOP) {
				continue;
			}
			sigaddset(&mask, signo);
		}
	}

	/*
	 * bind the filter before touching the thread signal mask: a
	 * signal already pending stays pending (it is blocked) and
	 * becomes readable through the fd, so nothing gets delivered
	 * with the default disposition
	 */
	if (signalfd(epoll->signal.fd, &mask, 0) == -1) {
		return -1;
	}

	/*
	 * signalfd delivers only blocked signals, so block what we
	 * watch; never unblock: a signal that leaves the watched set
	 * stays blocked, so it can never be delivered with the
	 * default disposition behind the signal manager
	 */
	if (set) {
		pthread_sigmask(SIG_BLOCK, set, NULL);
	}
	if (ignore) {
		pthread_sigmask(SIG_BLOCK, ignore, NULL);
	}

	epoll->signal.cb = cb;
	epoll->signal.cb_arg = arg;

	return 0;
}

mm_pollif_t mm_epoll_if = { .name = "epoll",
			    .create = mm_epoll_create,
			    .free = mm_epoll_free,
			    .shutdown = mm_epoll_shutdown,
			    .step = mm_epoll_step,
			    .add = mm_epoll_add,
			    .del = mm_epoll_del,
			    .sigset = mm_epoll_sigset };
