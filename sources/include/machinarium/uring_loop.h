#pragma once

#include <stdbool.h>

#include <machinarium/list.h>
#include <machinarium/poll.h>

struct io_uring_sqe;
typedef struct mm_uring_op mm_uring_op_t;

/* Zero-initialize before first use and set both callbacks. Keep the operation
 * alive until its final CQE unless you unqueue it or shut down the loop.
 */
struct mm_uring_op {
	mm_list_t link;
	enum {
		MM_URING_OP_IDLE,
		MM_URING_OP_PENDING,
		MM_URING_OP_PREPARED, /* SQE still in the submission queue */
		MM_URING_OP_SUBMITTED /* kernel consumed the SQE */
	} state;
	void (*prepare)(mm_uring_op_t *, struct io_uring_sqe *);
	void (*complete)(mm_uring_op_t *, int result, unsigned flags);
};

/* Queue on the owning loop. In step(), prepare fills each SQE in FIFO order.
 * Return 0 on success or -1 with errno set on error. */
int mm_uring_queue(mm_poll_t *, mm_uring_op_t *);
/* Return true if the operation was removed before SQE preparation. */
bool mm_uring_unqueue(mm_uring_op_t *);

extern mm_pollif_t mm_uring_if;
