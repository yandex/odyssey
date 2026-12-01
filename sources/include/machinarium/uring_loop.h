#pragma once

#include <machinarium/bio.h>
#include <machinarium/poll.h>

#ifdef HAVE_IO_URING
extern mm_pollif_t mm_uring_if;
mm_bio_uring_t *mm_uring_poll_owner(mm_poll_t *);
#endif
