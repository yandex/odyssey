#pragma once

/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <kiwi/kiwi.h>

#include <machinarium/fd.h>
#include <machinarium/io.h>

#include <readahead.h>
#include <wait_event.h>

typedef struct od_io od_io_t;

struct od_io {
	od_readahead_t readahead;
	mm_io_t *io;
};

static inline void od_io_init(od_io_t *io)
{
	io->io = NULL;
	od_readahead_init(&io->readahead);
}

static inline void od_io_free(od_io_t *io)
{
	od_readahead_free(&io->readahead);
}

static inline char *od_io_error(od_io_t *io)
{
	return mm_io_error(io->io);
}

/*
 * Must be called after the tls/compression
 */
int od_readahead_enable(od_io_t *io, int write_size, int readahead);

static inline int od_io_prepare(od_io_t *io, mm_io_t *io_obj)
{
	io->readahead.io = io_obj;
	io->io = io_obj;

	return 0;
}

static inline int od_io_close(od_io_t *io)
{
	if (io->io == NULL) {
		return -1;
	}
	mm_io_t *io_obj = io->io;
	io->io = NULL;
	io->readahead.io = NULL;
	int rc = mm_io_close(io_obj);
	mm_io_free(io_obj);
	return rc;
}

static inline int od_io_attach(od_io_t *io)
{
	return mm_io_attach(io->io);
}

/* Before the pool uses uring reads, od_router_create_idle_server() and
 * od_router_detach() must handle EBUSY before returning the backend to the
 * pool. Protocol synchronization remains a separate condition for reuse. */
static inline int od_io_detach(od_io_t *io)
{
	return mm_io_detach(io->io);
}

static inline int od_io_poll(od_io_t *io)
{
	return mm_io_poll(io->io);
}

static inline void od_io_set_peer(od_io_t *io, od_io_t *peer)
{
	mm_io_set_peer((mm_io_t *)io->io, (mm_io_t *)peer->io);
}

static inline void od_io_remove_peer(od_io_t *io, od_io_t *peer)
{
	mm_io_remove_peer((mm_io_t *)io->io, (mm_io_t *)peer->io);
}

static inline int od_io_read(od_io_t *io, char *dest, int size,
			     uint32_t time_ms)
{
	if (size <= 0) {
		return 0;
	}

	int pos = 0;
	for (;;) {
		int nread = (int)machine_read_raw(io->io, dest + pos,
						  (size_t)(size - pos));
		if (nread > 0) {
			pos += nread;
			if (pos == size) {
				return 0;
			}
			continue;
		}

		/* retry using read condition wait */
		int errno_ = machine_errno();
		if (machine_errno_retryable(errno_)) {
			/*
			 * the deadline is per wait, like the previous
			 * readahead-based loop did: a partially read
			 * message gets a full timeout to continue, a
			 * timeout edge must not desync the message
			 * framing
			 */
			mm_io_set_deadline(io->io, time_ms);
			int rc = mm_io_wait_deadline(io->io);
			if (rc == MM_COND_WAIT_FAIL) {
				/* io wait will set errno to ETIMEDOUT or ECANCELLED */
				return -1;
			}
			if (rc == MM_COND_WAIT_OK_PROPAGATED) {
				mm_errno_set(EAGAIN);
				return -1;
			}
			continue;
		}
		/* error or unexpected eof */
		return -1;
	}
}

static inline int od_io_has_instant_data(od_io_t *io)
{
	char probe[64];
	return machine_read_raw(io->io, probe, sizeof(probe)) > 0;
}

static inline machine_msg_t *od_read_startup(od_io_t *io, uint32_t time_ms)
{
	uint32_t header;
	int rc;
	rc = od_io_read(io, (char *)&header, sizeof(header), time_ms);
	if (rc == -1) {
		return NULL;
	}

	/* pre-validate startup header size, actual header parsing will be done by
	 * kiwi_be_read_startup() */
	uint32_t size;
	rc = kiwi_validate_startup_header((char *)&header, sizeof(header),
					  &size);
	if (rc == -1) {
		return NULL;
	}

	machine_msg_t *msg;
	msg = machine_msg_create(sizeof(header) + size + 1 /* for extra 0 */);
	if (msg == NULL) {
		return NULL;
	}

	char *dest;
	dest = machine_msg_data(msg);
	memcpy(dest, &header, sizeof(header));
	dest += sizeof(header);
	/* zero-terminate for possible not terminated strings */
	dest[size] = '\0';

	rc = od_io_read(io, dest, size, time_ms);
	if (rc == -1) {
		machine_msg_free(msg);
		return NULL;
	}

	return msg;
}

typedef enum {
	OD_READ_FE,
	OD_READ_BE,
} od_read_msg_type_t;

static inline machine_msg_t *od_read(od_io_t *io, uint32_t time_ms,
				     od_read_msg_type_t type)
{
	kiwi_header_t header;
	int rc;
	rc = od_io_read(io, (char *)&header, sizeof(header), time_ms);
	if (rc == -1) {
		return NULL;
	}

	/* pre-validate packet header */
	uint32_t size;
	if (type == OD_READ_FE) {
		rc = kiwi_validate_fe_header((char *)&header, sizeof(header),
					     &size);
	} else if (type == OD_READ_BE) {
		rc = kiwi_validate_be_header((char *)&header, sizeof(header),
					     &size);
	} else {
		abort();
	}
	if (rc == -1) {
		return NULL;
	}
	size -= sizeof(uint32_t);

	machine_msg_t *msg;
	msg = machine_msg_create(sizeof(header) + size);
	if (msg == NULL) {
		return NULL;
	}

	char *dest;
	dest = machine_msg_data(msg);
	memcpy(dest, &header, sizeof(header));
	dest += sizeof(header);

	rc = od_io_read(io, dest, size, time_ms);
	if (rc == -1) {
		machine_msg_free(msg);
		return NULL;
	}

	return msg;
}

static inline int od_write(od_io_t *io, machine_msg_t *msg)
{
	return machine_write(io->io, msg, UINT32_MAX);
}

static inline int od_write2(od_io_t *io, machine_msg_t *msg,
			    uint32_t timeout_ms)
{
	return machine_write(io->io, msg, timeout_ms);
}

int od_io_read_some(od_io_t *io, uint32_t timeout_ms);

int od_io_try_read_some(od_io_t *io);

/*
 * Note: this function do not frees msg
 */
static inline int od_io_write(od_io_t *io, machine_msg_t *msg,
			      uint32_t timeout_ms, od_wait_event_t write_event)
{
	od_wait_event_start(write_event);
	int rc = machine_write_no_free(io->io, msg, timeout_ms);
	od_wait_event_end(write_event);
	return rc;
}

/*
 * A protocol message send is a flush point: push the buffered data
 * downstream before returning. Mirrors od_io_write_raw: the
 * machinarium flush is a single attempt, the wait lives here.
 */
static inline int od_io_flush(od_io_t *io, uint32_t time_ms)
{
	mm_io_set_deadline(io->io, time_ms);
	int rc;
	while ((rc = mm_io_flush(io->io)) == -1) {
		int errno_ = machine_errno();
		if (!machine_errno_retryable(errno_)) {
			return -1;
		}

		rc = mm_io_wait_deadline(io->io);
		if (rc == MM_COND_WAIT_FAIL) {
			/* io wait will set errno to ETIMEDOUT or ECANCELLED */
			return -1;
		}
		if (rc == MM_COND_WAIT_OK_PROPAGATED) {
			mm_errno_set(EAGAIN);
			return -1;
		}
	}
	return rc;
}

static inline int od_io_connected(od_io_t *io)
{
	return mm_io_connected(io->io);
}

enum {
	OD_IO_WRITE_DUPLEX = 1 << 0,
};
int od_io_write_raw(od_io_t *io, const void *buf, size_t size,
		    size_t *processed, uint32_t timeout_ms, int flags);

/* breaks iovec arg */
int od_io_writev(od_io_t *io, struct iovec *iov, int iovcnt,
		 uint32_t timeout_ms, int flags);

static inline int od_io_last_event(od_io_t *io)
{
	return mm_io_last_event(io->io);
}

int od_io_write_flush(od_io_t *io, uint32_t timeout_ms);
