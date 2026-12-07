#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <openssl/ssl.h>

#include <machinarium/machinarium.h>

#include <machinarium/build.h>
#include <machinarium/fd.h>
#include <machinarium/cond.h>
#include <machinarium/tls.h>

typedef struct mm_tls mm_tls_t;
typedef struct mm_tls_ctx mm_tls_ctx_t;
typedef struct mm_bio mm_bio_t;
typedef struct mm_bio_methods mm_bio_methods_t;

struct mm_bio {
	const mm_bio_methods_t *methods;
	mm_bio_t *next;
	mm_io_t *io;
	void *state;
};

enum { MM_BIO_SOCKET, MM_BIO_TLS, MM_BIO_ZPQ, MM_BIO_BUF, MM_BIO_MAX };

typedef enum { MM_TLS_NONE, MM_TLS_PEER, MM_TLS_PEER_STRICT } mm_tlsverify_t;

struct mm_tls {
	mm_tlsverify_t verify;
	char *server;
	char *protocols;
	char *ca_path;
	char *ca_file;
	char *cert_file;
	char *key_file;
};

struct mm_tls_ctx {
	mm_tlsverify_t verify;
	char *protocols;
	char *cert_file;
	char *key_file;
	char *ca_file;
	char *ca_path;
	uint64_t epoch;
	SSL_CTX *tls_ctx;
	mm_tls_ctx_t *next;
};

enum {
	MM_IO_WANT_READ = 1 << 0,
	MM_IO_WANT_WRITE = 1 << 1,
};

enum { MM_IO_DETACHED, MM_IO_ATTACHED_POLL, MM_IO_ATTACHED_RECV };

struct mm_io {
	int fd;
	mm_fd_t handle;
	int attached;
#ifdef HAVE_IO_URING
	mm_machine_t *recv_machine;
	/* Only RECV completions signal this condition. It has no peers. */
	mm_cond_t recv_cond;
#endif
	int is_unix_socket;
	int is_eventfd;
	int opt_nodelay;
	int opt_cloexec;
	/* tcp keepalive */
	int opt_keepalive;
	int opt_keepalive_delay;
	int opt_keepalive_interval;
	int opt_keepalive_probes;
	int opt_keepalive_usr_timeout;
	/* tls */
	mm_tls_t *tls;
	SSL *tls_ssl;
	int tls_read_eof;
	int tls_error;
	char tls_error_msg[128];
	/* connect */
	int connected;
	/* accept */
	int accepted;
	int accept_listen;
	/* io */
	mm_cond_t cond;
	int errored;
	int error;
	mm_call_t call;
	/* transport layer stack, top layer first */
	mm_bio_t bio_slots[MM_BIO_MAX];
	mm_bio_t *bio;

	uint64_t deadline_ms;

	int want;
	int read_ready;
};

/* The ring owner handles RECV, cancellation and waiters. Upper BIOs can
 * serve buffered data directly. Callers synchronize handoff after detach. */
static inline int mm_io_check_owner(mm_io_t *io)
{
#ifdef HAVE_IO_URING
	if (mm_unlikely(io->recv_machine && io->recv_machine != mm_self)) {
		mm_errno_set(EXDEV);
		return -1;
	}
#else
	(void)io;
#endif
	return 0;
}

static inline int mm_io_check_peer(mm_io_t *io)
{
#ifdef HAVE_IO_URING
	if (mm_unlikely(io->recv_machine)) {
		mm_errno_set(io->recv_machine == mm_self ? ENOTSUP : EXDEV);
		return -1;
	}
#else
	(void)io;
#endif
	return 0;
}

mm_io_t *mm_io_create(void);
void mm_io_free(mm_io_t *);

int mm_io_socket_set(mm_io_t *, int);
int mm_io_socket(mm_io_t *, struct sockaddr *);
ssize_t mm_io_write(mm_io_t *, const void *, size_t, size_t *processed);
ssize_t mm_io_writev(mm_io_t *, const struct iovec *, int, size_t *processed);
ssize_t mm_io_read(mm_io_t *, void *, size_t);

/*
 * Message-level operations: raw reads/writes wrapped into a
 * retry-and-wait loop with a timeout.
 *
 * mm_io_read_msg reads exactly size bytes into a freshly allocated
 * message and returns it, or NULL on error/timeout/eof.
 *
 * mm_io_write_msg writes the whole message and frees it.
 * mm_io_write_msg_no_free leaves the message intact.
 */
machine_msg_t *mm_io_read_msg(mm_io_t *, size_t, uint32_t time_ms);
int mm_io_write_msg(mm_io_t *, machine_msg_t *, uint32_t time_ms);
int mm_io_write_msg_no_free(mm_io_t *, machine_msg_t *, uint32_t time_ms);
int mm_io_format_socket_addr(mm_io_t *, char *, size_t);
int mm_io_read_pending(mm_io_t *);
int mm_io_write_pending(mm_io_t *);

void mm_io_set_peer(mm_io_t *io, mm_io_t *peer);
void mm_io_remove_peer(mm_io_t *io, mm_io_t *peer);
int mm_io_wait(mm_io_t *io, uint32_t timeout_ms);

int mm_io_verify(mm_io_t *, char *common_name);
int mm_io_format_socket_addr(mm_io_t *io, char *buf, size_t buflen);

int mm_io_attach(mm_io_t *);
#ifdef HAVE_IO_URING
int mm_io_attach_uring(mm_io_t *);
#endif
int mm_io_detach(mm_io_t *);
int mm_io_is_tls(mm_io_t *);
char *mm_io_error(mm_io_t *);
int mm_io_fd(mm_io_t *);
int mm_io_set_nodelay(mm_io_t *, int enable);
int mm_io_set_keepalive(mm_io_t *, int enable, int delay, int interval,
			int probes, int usr_timeout);
int mm_io_set_nolinger(mm_io_t *io, int enable);
int mm_io_advice_keepalive_usr_timeout(int delay, int interval, int probes);
/*
 * The layer must be attached last, after the
 * TLS/compression layers, so that it stays on top of the stack.
 */
int mm_io_buf_enable(mm_io_t *, size_t write_size, size_t read_size);
int mm_io_buf_disable(mm_io_t *);

struct iovec mm_io_buf_peek(mm_io_t *);
void mm_io_buf_peek_commit(mm_io_t *, size_t);
ssize_t mm_io_buf_try_refill(mm_io_t *);
/* read pending of the stack below the buf layer */
int mm_io_buf_below_pending(mm_io_t *);

/*
 * A single flush attempt: return 0 when the stack is drained, -1 with
 * EAGAIN on a stall. Waiting is up to the caller.
 */
int mm_io_flush(mm_io_t *);
int mm_io_set_tls(mm_io_t *, machine_tls_t *, uint32_t);
int mm_io_set_compression(mm_io_t *, char algorithm);
int mm_io_connect(mm_io_t *, struct sockaddr *, uint32_t time_ms);
int mm_io_connected(mm_io_t *);
int mm_io_bind(mm_io_t *, struct sockaddr *, int);
int mm_io_accept(mm_io_t *, mm_io_t **, int backlog, int attach,
		 uint32_t time_ms);
int mm_io_close(mm_io_t *);
int mm_io_shutdown(mm_io_t *, uint32_t timeout);
int mm_io_set_tls(mm_io_t *obj, machine_tls_t *tls, uint32_t timeout);

int mm_io_last_event(mm_io_t *io);
int mm_io_want_read(mm_io_t *io);
int mm_io_want_write(mm_io_t *io);
int mm_io_read_ready(mm_io_t *io);

/* now + timeout_ms */
void mm_io_set_deadline(mm_io_t *io, uint32_t timeout_ms);
int mm_io_wait_deadline(mm_io_t *io);

int mm_io_poll(mm_io_t *io);
