#pragma once

#include <machinarium/bio.h>
#include <machinarium/poll.h>

#ifdef HAVE_IO_URING
/* SQE user_data points to an operation embedded in its owner. */
typedef struct {
	enum {
		MM_URING_RECV,
		MM_URING_RECV_CANCEL,
		MM_URING_POLL,
		MM_URING_POLL_CANCEL
	} kind;
	union {
		struct mm_bio_recv *recv;
		struct mm_uring_watch *watch;
	} owner;
} mm_uring_op_t;

extern mm_pollif_t mm_uring_if;
mm_bio_uring_t *mm_uring_poll_owner(mm_poll_t *);
#endif
