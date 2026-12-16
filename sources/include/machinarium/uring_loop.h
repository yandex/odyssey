#pragma once

#include <machinarium/poll.h>

/* SQE user_data points to the operation until its final completion,
 * or is NULL if the caller needs no notification.
 */
typedef struct mm_uring_op mm_uring_op_t;

struct mm_uring_op {
	void (*complete)(mm_uring_op_t *, int result, unsigned flags);
};

extern mm_pollif_t mm_uring_if;
