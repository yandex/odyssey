/*
 * Odyssey.
 *
 * Scalable PostgreSQL connection pooler.
 */

#include <odyssey.h>

#include <machinarium/io.h>

#include <misc.h>
#include <readahead.h>
#include <io.h>

static int write_do_duplex_step(od_io_t *io, int no_buf_fail)
{
	int rc = od_io_try_read_some(io);
	if (rc != 0) {
		int errno_ = mm_errno_get();
		if (errno_ == EWOULDBLOCK) {
			/* no data available, do nothing */
			return 0;
		}
		if (errno_ == ENOBUFS) {
			/*
			 * data is available, but there is no place in readahead for it
			 * this is possible full-duplex deadlock, but for now just ignore
			 */
			return no_buf_fail;
		}

		/* some error occurred - go out */
		return -1;
	}

	/* some data was read into readahead, that's good */
	return 0;
}

int od_io_write_raw(od_io_t *io, const void *buf, size_t size,
		    size_t *processed, uint32_t timeout_ms, int flags)
{
	*processed = 0;
	size_t total = 0;
	const char *pos = buf;
	int duplex = flags & OD_IO_WRITE_DUPLEX;

	mm_io_set_deadline(io->io, timeout_ms);
	while (total < size) {
		int rc = mm_io_write(io->io, pos, size - total,
				     NULL /* TODO: processed */);
		if (rc > 0) {
			total += (size_t)rc;
			*processed = total;
			pos += rc;

			if (duplex && mm_io_read_ready(io->io)) {
				rc = write_do_duplex_step(io, 0);
				if (rc != 0) {
					return -1;
				}
			}
			continue;
		}

		int errno_ = machine_errno();
		if (machine_errno_retryable(errno_)) {
			if (duplex && !mm_io_want_write(io->io)) {
				/*
				 * only after not WANT_WRITE because if TLS is enabled
				 * we must retry SSL_write with exact same arguments
				 * after SSL_WANT_WRITE
				 */
				rc = write_do_duplex_step(io, 1);
				if (rc != 0) {
					return -1;
				}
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
			continue;
		}

		/* error or unexpected eof */
		return -1;
	}

	return 0;
}

/* breaks iovec arg */
static struct iovec iov_advance(struct iovec *iovec, int cnt, ssize_t size)
{
	while (cnt > 0) {
		if (iovec->iov_len > (size_t)size) {
			iovec->iov_base = (char *)iovec->iov_base + size;
			iovec->iov_len -= size;
			break;
		}

		size -= iovec->iov_len;
		++iovec;
		--cnt;
	}

	struct iovec ret;
	ret.iov_base = iovec;
	ret.iov_len = cnt;

	return ret;
}

static int od_io_writev_impl(od_io_t *io, struct iovec *iov, int iovcnt,
			     uint32_t timeout_ms, int flags)
{
	int duplex = flags & OD_IO_WRITE_DUPLEX;
	mm_io_set_deadline(io->io, timeout_ms);
	while (iovcnt > 0) {
		size_t processed = 0;
		ssize_t rc = mm_io_writev(io->io, iov, iovcnt, &processed);

		/*
		 * Advance the scatter-gather vector by the number of consumed
		 * input bytes. For the socket/TLS paths and for streaming
		 * compression on success, rc itself is that number. For
		 * compression, *processed is additionally set by the compressor
		 * on partial-progress errors (rc <= 0) and holds the bytes
		 * already accepted; those must not be resent on retry. This
		 * additive accounting mirrors mm_io_write_msg_no_free()
		 * which uses mm_io_write() the same way.
		 */
		size_t consumed = processed + (rc > 0 ? (size_t)rc : 0);
		if (consumed > 0) {
			struct iovec a = iov_advance(iov, iovcnt, consumed);
			iov = a.iov_base;
			iovcnt = a.iov_len;
		}

		if (rc > 0) {
			if (duplex && mm_io_read_ready(io->io)) {
				rc = write_do_duplex_step(io, 0);
				if (rc != 0) {
					return -1;
				}
			}
			continue;
		}

		int errno_ = machine_errno();
		if (machine_errno_retryable(errno_)) {
			if (duplex && !mm_io_want_write(io->io)) {
				rc = write_do_duplex_step(io, 1);
				if (rc != 0) {
					return -1;
				}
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
			continue;
		}

		/* error or unexpected eof */
		return -1;
	}

	return 0;
}

int od_io_writev(od_io_t *io, struct iovec *iov, int iovcnt,
		 uint32_t timeout_ms, int flags, od_wait_event_t write_event)
{
	od_wait_event_start(write_event);
	int rc = od_io_writev_impl(io, iov, iovcnt, timeout_ms, flags);
	od_wait_event_end(write_event);
	return rc;
}

/*
 * Block until at least one more byte arrives into the readahead,
 * including over the unread tail.  When the readahead is full the
 * refill reports ENOBUFS and the call returns immediately with it -
 * the caller must drain the buffered bytes first.  Must be called
 * only after od_readahead_enable() on this io.
 */
int od_io_read_some(od_io_t *io, uint32_t timeout_ms)
{
	od_readahead_t *readahead = &io->readahead;
	od_assert(readahead->size > 0);

	mm_io_set_deadline(io->io, timeout_ms);
	while (1) {
		ssize_t rc = od_readahead_fill(readahead);
		if (rc > 0) {
			return 0;
		}

		int errno_ = machine_errno();
		if (machine_errno_retryable(errno_)) {
			rc = mm_io_wait_deadline(io->io);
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

/*
 * A single attempt to have some data available in the readahead
 * without waiting.  Must be called only after od_readahead_enable()
 * on this io.
 */
int od_io_try_read_some(od_io_t *io)
{
	od_readahead_t *readahead = &io->readahead;
	od_assert(readahead->size > 0);

	/*
	 * the compacting refill is safe here: the duplex step runs on
	 * the io being written to, while a held peeked view (if any)
	 * sits on the peer io being read from; the refill reclaims
	 * the drained front space and captures the pending bytes, the
	 * same capture the old vrb ring did
	 */
	ssize_t rc = od_readahead_fill(readahead);
	if (rc > 0) {
		return 0;
	}

	int errno_ = machine_errno();
	if (errno_ == ENOBUFS) {
		/*
		 * the compacting refill reports ENOBUFS only when the
		 * buffered bytes occupy the whole area: the readahead
		 * is full (unread == size) and the transport holds
		 * more data - that is the duplex-deadlock condition;
		 * otherwise the write path must keep waiting, the
		 * caller drains the captured data
		 */
		if (mm_io_buf_below_pending(io->io) == 0) {
			mm_errno_set(EWOULDBLOCK);
		}
		return -1;
	}
	if (machine_errno_retryable(errno_)) {
		mm_errno_set(EWOULDBLOCK);
		return -1;
	}

	/* error or unexpected eof */
	return -1;
}

int od_io_write_flush(od_io_t *io, uint32_t timeout_ms)
{
	const uint8_t flush[] = { KIWI_FE_FLUSH, 0, 0, 0, sizeof(uint32_t) };
	od_assert(sizeof(flush) == 5);
	size_t unused;
	return od_io_write_raw(io, flush, sizeof(flush), &unused, timeout_ms,
			       0);
}
