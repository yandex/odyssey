#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <signal.h>

#include <machinarium/fd.h>

typedef struct mm_pollif mm_pollif_t;
typedef struct mm_poll mm_poll_t;

typedef void (*mm_signal_cb_t)(void *arg, int signo);

struct mm_pollif {
	char *name;
	mm_poll_t *(*create)(void);
	void (*free)(mm_poll_t *);
	int (*shutdown)(mm_poll_t *);
	int (*step)(mm_poll_t *, int);
	int (*add)(mm_poll_t *poll, mm_fd_t *fd, mm_fd_callback_t on_read,
		   void *on_read_arg, mm_fd_callback_t on_write,
		   void *on_write_arg, mm_fd_callback_t on_err,
		   void *on_err_arg, mm_fd_callback_t on_close,
		   void *on_close_arg);
	int (*del)(mm_poll_t *, mm_fd_t *);

	/*
	 * install the signal watch: the backend delivers the signals
	 * of `set` to cb (cb_arg, signo) and discards the signals of
	 * `ignore`.
	 *
	 * contract:
	 *  - a registration replaces the previous one entirely
	 *  - the backend only ever blocks signals, never unblocks: a
	 *    signal that leaves the watched set stays blocked and is
	 *    never delivered with the default disposition behind the
	 *    signal manager
	 *  - the watched signals must stay blocked in every thread of
	 *    the process while they are watched (both signalfd and
	 *    kqueue observe only blocked signals)
	 *  - a signal pending at the time of registration is observed
	 *    as well and becomes readable as a usual signal event
	 *  - cb is called from the machine thread, inside poll step
	 */
	int (*sigset)(mm_poll_t *, sigset_t *set, sigset_t *ignore,
		      mm_signal_cb_t cb, void *arg);
};

struct mm_poll {
	mm_pollif_t *iface;
};
