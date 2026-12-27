
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>

#include <machinarium/bio.h>
#include <machinarium/machine.h>

static int mm_bio_uring_not_implemented(mm_bio_t *bio)
{
	(void)bio;
	mm_errno_set(ENOSYS);
	return -1;
}

static ssize_t mm_bio_uring_read(mm_bio_t *bio, void *buf, size_t size)
{
	(void)buf;
	(void)size;
	return mm_bio_uring_not_implemented(bio);
}

static ssize_t mm_bio_uring_write_error(mm_bio_t *bio, size_t *processed)
{
	if (processed) {
		*processed = 0;
	}
	return mm_bio_uring_not_implemented(bio);
}

static ssize_t mm_bio_uring_write(mm_bio_t *bio, const void *buf, size_t size,
				  size_t *processed)
{
	(void)buf;
	(void)size;
	return mm_bio_uring_write_error(bio, processed);
}

static ssize_t mm_bio_uring_writev(mm_bio_t *bio, const struct iovec *iov,
				   int iovcnt, size_t *processed)
{
	(void)iov;
	(void)iovcnt;
	return mm_bio_uring_write_error(bio, processed);
}

static int mm_bio_uring_shutdown(mm_bio_t *bio, uint32_t timeout)
{
	(void)timeout;
	return mm_bio_uring_not_implemented(bio);
}

static int mm_bio_uring_want(mm_bio_t *bio)
{
	(void)bio;
	return 0;
}

static const char *mm_bio_uring_error(mm_bio_t *bio)
{
	return mm_bio_socket_methods.error(bio);
}

static void mm_bio_uring_free(mm_bio_t *bio)
{
	(void)bio;
}

const mm_bio_methods_t mm_bio_socket_uring_methods = {
	.name = "uring socket",
	.read = mm_bio_uring_read,
	.write = mm_bio_uring_write,
	.writev = mm_bio_uring_writev,
	.flush = mm_bio_uring_not_implemented,
	.read_pending = mm_bio_uring_not_implemented,
	.write_pending = mm_bio_uring_not_implemented,
	.shutdown = mm_bio_uring_shutdown,
	.want = mm_bio_uring_want,
	.error = mm_bio_uring_error,
	.free = mm_bio_uring_free,
};
