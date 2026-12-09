/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <stddef.h>

#include <machinarium/uring_loop.h>

/* No loop can be created until the backend implements polling. */
mm_pollif_t mm_uring_if = { .name = "io_uring", .create = NULL };
