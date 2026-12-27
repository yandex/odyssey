#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <machinarium/build.h>

#define MM_IO_URING_QUEUE_DEPTH_DEFAULT 32
#define MM_IO_URING_QUEUE_DEPTH_MAX 32768

/* Check required kernel capabilities using a temporary ring. No I/O is queued.
 * Return 0 on support, otherwise -1 with errno. ENOTSUP means missing build or
 * kernel support; permission and resource errors preserve their errno.
 */
int mm_uring_probe(void);

#ifdef HAVE_IO_URING
struct io_uring;

/* Create a ring and check its feature flags. Only mm_uring_probe() checks
 * opcode support. Return 0 on success or -1 with errno. Call mm_uring_free()
 * only after a successful initialization.
 */
int mm_uring_init(struct io_uring *ring, unsigned entries);
void mm_uring_free(struct io_uring *ring);
#endif
