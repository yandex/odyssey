
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <sys/poll.h>

#include <machinarium/machinarium.h>
#include <machinarium/io.h>
#include <machinarium/bio.h>
#include <machinarium/machine.h>
#include <machinarium/mm.h>
#include <machinarium/tls.h>
#include <machinarium/socket.h>
#ifdef HAVE_IO_URING
#include <machinarium/uring_loop.h>
#endif

static void mm_io_on_read_cb(mm_fd_t *handle)
{
	mm_io_t *io = handle->on_read_arg;
	io->read_ready = 1;
	mm_cond_signal(&io->cond);
}

static void mm_io_on_write_cb(mm_fd_t *handle)
{
	mm_io_t *io = handle->on_write_arg;
	mm_cond_signal(&io->cond);
}

static void mm_io_on_err_cb(mm_fd_t *handle)
{
	mm_io_t *io = handle->on_write_arg;

	mm_cond_signal(&io->cond);

	io->errored = 1;
	/* SO_ERROR is cleared when read. Repeated error notifications must not
	 * erase the error already consumed by an earlier callback. */
	int error = mm_socket_error(handle->fd);
	if (error != 0) {
		io->error = error;
	}
	io->connected = 0;
}

static void mm_io_on_close_cb(mm_fd_t *handle)
{
	mm_io_t *io = handle->on_write_arg;

	mm_cond_signal(&io->cond);

	io->connected = 0;
}

MACHINE_API machine_tls_t *machine_tls_create(void)
{
	mm_errno_set(0);
	mm_tls_t *tls;
	tls = mm_malloc(sizeof(*tls));
	if (tls == NULL) {
		mm_errno_set(ENOMEM);
		return NULL;
	}
	tls->verify = MM_TLS_NONE;
	tls->server = NULL;
	tls->protocols = NULL;
	tls->ca_path = NULL;
	tls->ca_file = NULL;
	tls->cert_file = NULL;
	tls->key_file = NULL;
	return (machine_tls_t *)tls;
}

MACHINE_API void machine_tls_free(machine_tls_t *obj)
{
	mm_tls_t *tls = mm_cast(mm_tls_t *, obj);
	mm_errno_set(0);
	if (tls->protocols) {
		mm_free(tls->protocols);
	}
	if (tls->server) {
		mm_free(tls->server);
	}
	if (tls->ca_path) {
		mm_free(tls->ca_path);
	}
	if (tls->ca_file) {
		mm_free(tls->ca_file);
	}
	if (tls->cert_file) {
		mm_free(tls->cert_file);
	}
	if (tls->key_file) {
		mm_free(tls->key_file);
	}
	mm_free(tls);
}

MACHINE_API int machine_tls_set_verify(machine_tls_t *obj, char *mode)
{
	mm_tls_t *tls = mm_cast(mm_tls_t *, obj);
	if (strcasecmp(mode, "none") == 0) {
		tls->verify = MM_TLS_NONE;
	} else if (strcasecmp(mode, "peer") == 0) {
		tls->verify = MM_TLS_PEER;
	} else if (strcasecmp(mode, "peer_strict") == 0) {
		tls->verify = MM_TLS_PEER_STRICT;
	} else {
		return -1;
	}
	return 0;
}

MACHINE_API int machine_tls_set_ca_file(machine_tls_t *obj, char *path)
{
	mm_tls_t *tls = mm_cast(mm_tls_t *, obj);
	mm_errno_set(0);
	char *string = mm_strdup(path);
	if (string == NULL) {
		mm_errno_set(ENOMEM);
		return -1;
	}
	if (tls->ca_file) {
		mm_free(tls->ca_file);
	}
	tls->ca_file = string;
	return 0;
}

MACHINE_API int machine_tls_set_cert_file(machine_tls_t *obj, char *path)
{
	mm_tls_t *tls = mm_cast(mm_tls_t *, obj);
	mm_errno_set(0);
	char *string = mm_strdup(path);
	if (string == NULL) {
		mm_errno_set(ENOMEM);
		return -1;
	}
	if (tls->cert_file) {
		mm_free(tls->cert_file);
	}
	tls->cert_file = string;
	return 0;
}

MACHINE_API int machine_tls_set_key_file(machine_tls_t *obj, char *path)
{
	mm_tls_t *tls = mm_cast(mm_tls_t *, obj);
	mm_errno_set(0);
	char *string = mm_strdup(path);
	if (string == NULL) {
		mm_errno_set(ENOMEM);
		return -1;
	}
	if (tls->key_file) {
		mm_free(tls->key_file);
	}
	tls->key_file = string;
	return 0;
}

/*
 * the buf layer must stay on top of the stack: buffering
 * ciphertext or pre-compression bytes would corrupt the wire order
 */
static inline int mm_io_buf_is_top(mm_io_t *io)
{
	return io->bio == &io->bio_slots[MM_BIO_BUF];
}

int mm_io_set_tls(mm_io_t *io, machine_tls_t *tls, uint32_t timeout)
{
	if (io->tls) {
		mm_errno_set(EINPROGRESS);
		return -1;
	}
	if (mm_io_buf_is_top(io)) {
		/*
		 * the buf layer must stay on top of the stack,
		 * attach the buf after the TLS setup
		 */
		mm_errno_set(EINPROGRESS);
		return -1;
	}
	if (io->bio == &io->bio_slots[MM_BIO_ZPQ]) {
		/* Compression must process plaintext above TLS. */
		mm_errno_set(EINPROGRESS);
		return -1;
	}
	io->tls = mm_cast(mm_tls_t *, tls);
	mm_bio_t *tls_bio = &io->bio_slots[MM_BIO_TLS];
	mm_bio_init(tls_bio, &mm_bio_tls_methods, io, NULL);
	mm_bio_push(&io->bio, tls_bio);
	int rc;
	rc = mm_tls_handshake(io, timeout);
	if (rc == -1) {
		/* the layer stays in the stack: while the handshake is
		 * incomplete the layer is transparent (delegates to the
		 * lower layer), this also keeps the TLS error text
		 * reachable through mm_io_error() */
		return -1;
	}
	return 0;
}

int mm_io_is_tls(mm_io_t *io)
{
	return io->tls != NULL;
}

int mm_io_set_compression(mm_io_t *io, char algorithm)
{
	return mm_bio_zpq_attach(io, algorithm);
}

int mm_io_buf_enable(mm_io_t *io, size_t write_size, size_t read_size)
{
	return mm_bio_buf_attach(io, write_size, read_size);
}

int mm_io_buf_disable(mm_io_t *io)
{
	if (!mm_io_buf_is_top(io)) {
		mm_errno_set(EINVAL);
		return -1;
	}
	mm_bio_t *slot = &io->bio_slots[MM_BIO_BUF];
	int pending = mm_io_write_pending(io);
	if (pending == 0) {
		pending = mm_io_read_pending(io);
	}
	if (pending < 0) {
		return -1;
	}
	if (pending > 0) {
		mm_errno_set(EINPROGRESS);
		return -1;
	}
	/* pop the layer, then release its state */
	io->bio = slot->next;
	mm_bio_free(slot);
	slot->methods = NULL;
	slot->next = NULL;
	slot->state = NULL;
	return 0;
}

/*
 * A single flush attempt: return 0 when the stack is drained,
 * -1 with EAGAIN on a stall. Waiting is up to the caller.
 */
int mm_io_flush(mm_io_t *io)
{
	mm_errno_set(0);
	int rc = mm_bio_flush(io->bio);
	if (rc == -1 && mm_errno_get() == 0) {
		/* the layer failed without setting an errno */
		mm_errno_set(EAGAIN);
	}
	return rc;
}

mm_io_t *mm_io_create(void)
{
	mm_errno_set(0);
	mm_io_t *io = mm_malloc(sizeof(*io));
	if (io == NULL) {
		mm_errno_set(ENOMEM);
		return NULL;
	}
	memset(io, 0, sizeof(*io));
	io->fd = -1;
	mm_cond_init(&io->cond);
	mm_tls_init(io);
	const mm_bio_methods_t *methods = &mm_bio_socket_methods;
#ifdef HAVE_IO_URING
	if (machinarium.config.io_method == MM_IO_METHOD_IO_URING) {
		methods = &mm_bio_socket_uring_methods;
	}
#endif
	mm_bio_init(&io->bio_slots[MM_BIO_SOCKET], methods, io, NULL);
	io->bio = &io->bio_slots[MM_BIO_SOCKET];
	return io;
}

MACHINE_API void mm_io_free(mm_io_t *obj)
{
	mm_io_t *io = mm_cast(mm_io_t *, obj);
	if (mm_io_check_owner(io) == -1) {
		return;
	}
	mm_errno_set(0);
	mm_bio_free_chain(io->bio);
	mm_tls_free(io);
	mm_free(io);
}

char *mm_io_error(mm_io_t *io)
{
	const char *error = mm_bio_error(io->bio);
	if (error != NULL) {
		return (char *)error;
	}
	int errno_ = mm_errno_get();
	if (errno_) {
		return strerror(errno_);
	}
	errno_ = errno;
	if (errno_) {
		return strerror(errno_);
	}
	return NULL;
}

int mm_io_fd(mm_io_t *io)
{
	return io->fd;
}

int mm_io_set_nodelay(mm_io_t *io, int enable)
{
	mm_errno_set(0);
	io->opt_nodelay = enable;
	if (io->fd != -1) {
		int rc;
		rc = mm_socket_set_nodelay(io->fd, enable);
		if (rc == -1) {
			mm_errno_set(errno);
			return -1;
		}
	}
	return 0;
}

int mm_io_set_nolinger(mm_io_t *io, int enable)
{
	mm_errno_set(0);

	int rc;
	rc = mm_socket_set_nolinger(io->fd, enable);
	if (rc == -1) {
		mm_errno_set(errno);
		return -1;
	}

	return 0;
}

int mm_io_set_keepalive(mm_io_t *io, int enable, int delay, int interval,
			int probes, int usr_timeout)
{
	mm_errno_set(0);
	io->opt_keepalive = enable;
	io->opt_keepalive_delay = delay;
	io->opt_keepalive_interval = interval;
	io->opt_keepalive_probes = probes;
	io->opt_keepalive_usr_timeout = usr_timeout;
	if (io->fd != -1) {
		int rc;
		rc = mm_socket_set_keepalive(io->fd, enable, delay, interval,
					     probes, usr_timeout);
		if (rc == -1) {
			mm_errno_set(errno);
			return -1;
		}
	}
	return 0;
}

int mm_io_advice_keepalive_usr_timeout(int delay, int interval, int probes)
{
	return mm_socket_advice_keepalive_usr_timeout(delay, interval, probes);
}

#ifdef HAVE_IO_URING
int mm_io_attach_uring(mm_io_t *io)
{
	mm_errno_set(0);
	if (io->attached || !io->connected) {
		mm_errno_set(io->attached ? EINPROGRESS : ENOTCONN);
		return -1;
	}
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	if (owner == NULL) {
		mm_errno_set(ENOTSUP);
		return -1;
	}
	if (!mm_list_empty(&io->cond.awaiters) || io->cond.propagate) {
		mm_errno_set(EBUSY);
		return -1;
	}
	if (mm_bio_socket_uring_attach(io, owner) == -1) {
		return -1;
	}
	mm_cond_init(&io->recv_cond);
	io->recv_machine = mm_self;
	io->attached = MM_IO_ATTACHED_RECV;
	return 0;
}
#endif

int mm_io_attach(mm_io_t *io)
{
	mm_errno_set(0);
	if (io->attached) {
		mm_errno_set(EINPROGRESS);
		return -1;
	}
	int rc;
	rc = mm_loop_add(&mm_self->loop, &io->handle, mm_io_on_read_cb, io,
			 mm_io_on_write_cb, io, mm_io_on_err_cb, io,
			 mm_io_on_close_cb, io);
	if (rc == -1) {
		mm_errno_set(errno);
		return -1;
	}
	io->attached = MM_IO_ATTACHED_POLL;
	return 0;
}

int mm_io_detach(mm_io_t *io)
{
	if (mm_io_check_owner(io) == -1) {
		return -1;
	}
	mm_errno_set(0);
#ifdef HAVE_IO_URING
	if (io->attached == MM_IO_ATTACHED_RECV) {
		return mm_bio_socket_uring_detach(io);
	}
#endif
	if (!io->attached) {
		mm_errno_set(ENOTCONN);
		return -1;
	}
	int rc;
	rc = mm_loop_delete(&mm_self->loop, &io->handle);
	if (rc == -1) {
		mm_errno_set(errno);
		return -1;
	}
	io->attached = 0;
	return 0;
}

int mm_io_verify(mm_io_t *io, char *common_name)
{
	mm_errno_set(0);
	if (io->tls == NULL) {
		mm_errno_set(EINVAL);
		return -1;
	}
	int rc;
	rc = mm_tls_verify_common_name(io, common_name);
	return rc;
}

int mm_io_socket_set(mm_io_t *io, int fd)
{
	io->fd = fd;
	int rc;
	rc = mm_socket_set_nosigpipe(io->fd, 1);
	if (rc == -1) {
		mm_errno_set(errno);
		return -1;
	}
	if (!io->is_unix_socket) {
		if (io->opt_nodelay) {
			rc = mm_socket_set_nodelay(io->fd, 1);
			if (rc == -1) {
				mm_errno_set(errno);
				return -1;
			}
		}
		if (io->opt_keepalive) {
			rc = mm_socket_set_keepalive(
				io->fd, 1, io->opt_keepalive_delay,
				io->opt_keepalive_interval,
				io->opt_keepalive_probes,
				io->opt_keepalive_usr_timeout);
			if (rc == -1) {
				mm_errno_set(errno);
				return -1;
			}
		}
	}
	io->handle.fd = io->fd;
	return 0;
}

int mm_io_socket(mm_io_t *io, struct sockaddr *sa)
{
	if (sa->sa_family == AF_UNIX) {
		io->is_unix_socket = 1;
	}
	int fd;
#if defined(SOCK_NONBLOCK)
	fd = mm_socket(sa->sa_family, SOCK_STREAM | SOCK_NONBLOCK, 0);
#else
	fd = mm_socket(sa->sa_family, SOCK_STREAM, 0);
	if (fd != -1) {
		if (mm_socket_set_nonblock(fd, 1) == -1) {
			int err = errno;
			close(fd);
			errno = err;
			fd = -1;
		}
	}
#endif
	if (fd == -1) {
		mm_errno_set(errno);
		return -1;
	}
	return mm_io_socket_set(io, fd);
}

ssize_t mm_io_write(mm_io_t *io, const void *buf, size_t size,
		    size_t *processed)
{
	return mm_bio_write(io->bio, buf, size, processed);
}

ssize_t mm_io_writev(mm_io_t *io, const struct iovec *iov, int iovcnt,
		     size_t *processed)
{
	mm_errno_set(0);
	if (processed) {
		*processed = 0;
	}

	int iov_to_write = iovcnt;
	if (iov_to_write > IOV_MAX) {
		iov_to_write = IOV_MAX;
	}

	return mm_bio_writev(io->bio, iov, iov_to_write, processed);
}

int mm_io_write_pending(mm_io_t *io)
{
	return mm_bio_write_pending(io->bio);
}

ssize_t mm_io_read(mm_io_t *io, void *buf, size_t size)
{
	/* A buffered BIO can consume a prefix before reaching the socket. */
	if (mm_io_check_owner(io) == -1) {
		return -1;
	}
	return mm_bio_read(io->bio, buf, size);
}

int mm_io_read_pending(mm_io_t *io)
{
	return mm_bio_read_pending(io->bio);
}

static inline int read_msg_to(mm_io_t *io, machine_msg_t *msg, size_t size,
			      uint32_t time_ms)
{
	mm_errno_set(0);

	if (!io->attached) {
		mm_errno_set(ENOTCONN);
		return -1;
	}

	int rc;
	int offset = machine_msg_size(msg);
	rc = machine_msg_write(msg, NULL, size);
	if (rc == -1) {
		return -1;
	}

	char *dest = (char *)machine_msg_data(msg) + offset;
	size_t total = 0;
	while (total != size) {
		int rc = mm_io_read(io, dest + total, size - total);
		if (rc > 0) {
			total += rc;
			continue;
		}

		/* error or eof */
		if (rc == -1) {
			int errno_ = machine_errno();
			if (machine_errno_retryable(errno_)) {
				rc = mm_io_wait(io, time_ms);
				if (rc == -1) {
					return -1;
				}
				continue;
			}
		}

		return -1;
	}

	return 0;
}

machine_msg_t *mm_io_read_msg(mm_io_t *io, size_t size, uint32_t time_ms)
{
	mm_errno_set(0);
	machine_msg_t *msg = machine_msg_create(0);
	if (msg == NULL) {
		return NULL;
	}
	int rc = read_msg_to(io, msg, size, time_ms);
	if (rc == -1) {
		machine_msg_free(msg);
		return NULL;
	}
	return msg;
}

int mm_io_write_msg_no_free(mm_io_t *io, machine_msg_t *msg, uint32_t time_ms)
{
	mm_errno_set(0);

	if (!io->attached) {
		mm_errno_set(ENOTCONN);
		goto error;
	}

	int total = 0;
	char *src = machine_msg_data(msg);
	int size = machine_msg_size(msg);
	while (total != size) {
		/* when using compression, some data may be processed
		 * despite the non-positive return code */
		size_t processed = 0;
		int rc = mm_io_write(io, src + total, size - total, &processed);
		total += processed;

		if (rc > 0) {
			total += rc;
			continue;
		}

		/* error or eof */
		if (rc == -1) {
			int errno_ = machine_errno();
			if (machine_errno_retryable(errno_)) {
				rc = mm_io_wait(io, time_ms);
				if (rc == -1) {
					goto error;
				}
				continue;
			}
		}

		goto error;
	}

	return 0;
error:
	return -1;
}

int mm_io_write_msg(mm_io_t *io, machine_msg_t *msg, uint32_t time_ms)
{
	int rc = mm_io_write_msg_no_free(io, msg, time_ms);
	machine_msg_free(msg);
	return rc;
}

static inline int format_inet_socket_addr(struct sockaddr *sa, socklen_t sa_len,
					  char *buf, size_t buflen)
{
	static MM_THREAD_LOCAL char host[NI_MAXHOST];
	static MM_THREAD_LOCAL char serv[NI_MAXSERV];
	int rc = getnameinfo(sa, sa_len, host, sizeof(host), serv, sizeof(serv),
			     NI_NUMERICHOST | NI_NUMERICSERV);
	if (rc != 0) {
		snprintf(buf, buflen, "getnameinfo error: %s",
			 gai_strerror(rc));
		return -1;
	}

	if (sa->sa_family == AF_INET6) {
		snprintf(buf, buflen, "[%s]:%s", host, serv);
	} else {
		snprintf(buf, buflen, "%s:%s", host, serv);
	}

	return 0;
}

static inline int format_unix_socket_addr(char *buf, size_t buflen)
{
	/* TODO: implement unix sock name formatting */
	snprintf(buf, buflen, "unix");

	return 0;
}

int mm_io_format_socket_addr(mm_io_t *io, char *buf, size_t buflen)
{
	struct sockaddr_storage sa;
	socklen_t sa_len = sizeof(sa);

	if (getsockname(io->handle.fd, (struct sockaddr *)&sa, &sa_len) < 0) {
		return -1;
	}

	if (sa.ss_family == AF_INET || sa.ss_family == AF_INET6) {
		return format_inet_socket_addr((struct sockaddr *)&sa, sa_len,
					       buf, buflen);
	} else if (sa.ss_family == AF_UNIX) {
		return format_unix_socket_addr(buf, buflen);
	}

	snprintf(buf, buflen, "(unknown family %d)", sa.ss_family);
	return -1;
}

int mm_io_wait(mm_io_t *io, uint32_t timeout_ms)
{
	if (mm_io_check_owner(io) == -1) {
		return -1;
	}
	if (mm_unlikely(!io->attached)) {
		abort();
	}
#ifdef HAVE_IO_URING
	if (io->recv_machine) {
		return mm_cond_wait(&io->recv_cond, timeout_ms);
	}
#endif
	return mm_cond_wait(&io->cond, timeout_ms);
}

void mm_io_set_peer(mm_io_t *io, mm_io_t *peer)
{
	if (mm_io_check_peer(io) == -1 || mm_io_check_peer(peer) == -1) {
		return;
	}
	if (mm_unlikely(peer->cond.propagate != NULL)) {
		abort();
	}

	mm_cond_propagate(&peer->cond, &io->cond);
}

void mm_io_remove_peer(mm_io_t *io, mm_io_t *peer)
{
	if (mm_unlikely(peer->cond.propagate != &io->cond)) {
		if (mm_io_check_peer(io) == -1 ||
		    mm_io_check_peer(peer) == -1) {
			return;
		}
		abort();
	}

	mm_cond_propagate(&peer->cond, NULL);
}

int mm_tls_is_active(mm_io_t *io)
{
	return io->tls_ssl != NULL;
}

int mm_io_last_event(mm_io_t *io)
{
	return io->handle.last_event;
}

void mm_io_set_deadline(mm_io_t *io, uint32_t timeout_ms)
{
	uint64_t now_ms = machine_time_ms();
	uint64_t deadline_ms;

	if (timeout_ms != UINT32_MAX) {
		if (now_ms > UINT64_MAX - timeout_ms) {
			deadline_ms = UINT64_MAX;
		} else {
			deadline_ms = now_ms + timeout_ms;
		}
	} else {
		deadline_ms = UINT64_MAX;
	}

	io->deadline_ms = deadline_ms;
}

static uint32_t mm_io_deadline_left_ms(mm_io_t *io)
{
	assert(io->deadline_ms > 0);

	uint64_t now_ms = machine_time_ms();
	if (now_ms >= io->deadline_ms) {
		return 0;
	}

	if (io->deadline_ms != UINT64_MAX) {
		if (io->deadline_ms - now_ms >= UINT32_MAX) {
			return UINT32_MAX;
		}
		return (uint32_t)(io->deadline_ms - now_ms);
	}
	return UINT32_MAX;
}

int mm_io_wait_deadline(mm_io_t *io)
{
	uint32_t left_ms = mm_io_deadline_left_ms(io);
	if (left_ms == 0) {
		mm_errno_set(ETIMEDOUT);
		return MM_COND_WAIT_FAIL;
	}
	return mm_io_wait(io, left_ms);
}

int mm_io_poll(mm_io_t *io)
{
	/* no need to check OUT - we call write before awaiting anyway.
	 * POLLIN is also checked: dispatch the read callback and report
	 * MM_R to the caller, same as the event loop does for EPOLLIN.
	 * Returns the events mask or -1. */

	if (!io->attached) {
		mm_errno_set(ENOTCONN);
		return -1;
	}

	mm_fd_t *fd = &io->handle;

	struct pollfd pfd;
	memset(&pfd, 0, sizeof(struct pollfd));
	pfd.fd = fd->fd;
#if defined(POLLRDHUP)
	pfd.events = POLLERR | POLLHUP | POLLRDHUP | POLLIN;
#else
	pfd.events = POLLERR | POLLHUP | POLLIN;
#endif

	int rc = poll(&pfd, 1, 0);
	if (rc < 0) {
		mm_errno_set(errno);
		return rc;
	}

	if (rc == 0) {
		/* no events, ok */
		return 0;
	}

	assert(rc == 1);

	int events = pfd.revents;
	int mask = 0;
	if (events & POLLIN) {
		mask |= MM_R;
	}
	if (events & POLLERR) {
		mask |= MM_ERR;
	}

#if defined(POLLRDHUP)
	if (events & POLLHUP || events & POLLRDHUP) {
		mask |= MM_CLOSE;
	}
#else
	if (events & POLLHUP) {
		mask |= MM_CLOSE;
	}
#endif

	if ((events & POLLERR) && fd->mask & MM_ERR) {
		fd->on_err(&io->handle);
	}

#if defined(POLLRDHUP)
	if ((events & POLLHUP || events & POLLRDHUP) && fd->mask & MM_CLOSE) {
		fd->on_close(&io->handle);
	}
#else
	if ((events & POLLHUP) && fd->mask & MM_CLOSE) {
		fd->on_close(&io->handle);
	}
#endif

	if ((events & POLLIN) && fd->mask & MM_R) {
		fd->on_read(&io->handle);
	}

	return mask;
}

int mm_io_shutdown(mm_io_t *io, uint32_t timeout)
{
	if (mm_io_check_owner(io) == -1) {
		return -1;
	}
	mm_errno_set(0);
	return mm_bio_shutdown(io->bio, timeout);
}

int mm_io_want_read(mm_io_t *io)
{
	return mm_bio_want(io->bio) & MM_IO_WANT_READ;
}

int mm_io_want_write(mm_io_t *io)
{
	return mm_bio_want(io->bio) & MM_IO_WANT_WRITE;
}

int mm_io_read_ready(mm_io_t *io)
{
	return io->read_ready;
}
