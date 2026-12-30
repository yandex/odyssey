
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>
#include <signal.h>
#include <unistd.h>

#include <machinarium/machinarium.h>
#include <machinarium/signal_mgr.h>
#include <machinarium/machine.h>

#if defined(__linux__)
/* the signal is consumed when it is read from the signalfd */
static void mm_signalmgr_consume(int signo)
{
	(void)signo;
}
#else
/* EVFILT_SIGNAL only observes the generation: on macOS the signal
 * stays pending (sigpending() does not even report it), so it must
 * be consumed via sigwait() - it returns without blocking */
static void mm_signalmgr_consume(int signo)
{
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, signo);
	int got = 0;
	sigwait(&mask, &got);
	(void)got;
}
#endif

static int mm_signalmgr_pending_pop(mm_signalmgr_t *mgr)
{
	int signo;
	for (signo = 1; signo < NSIG; signo++) {
		if (sigismember(&mgr->pending, signo)) {
			sigdelset(&mgr->pending, signo);
			return signo;
		}
	}
	return 0;
}

static void mm_signalmgr_cb(void *arg, int signo)
{
	mm_signalmgr_t *mgr = arg;

	sigaddset(&mgr->pending, signo);

	/* do one-time wakeup and detach all readers */
	mm_list_t *i, *n;
	mm_list_foreach_safe (&mgr->readers, i, n) {
		mm_signalrd_t *reader;
		reader = mm_container_of(i, mm_signalrd_t, link);
		mm_scheduler_wakeup(&mm_self->scheduler,
				    reader->call.coroutine);
		mm_list_unlink(&reader->link);
	}
}

int mm_signalmgr_init(mm_signalmgr_t *mgr, mm_loop_t *loop)
{
	mm_list_init(&mgr->readers);
	mgr->loop = loop;
	sigemptyset(&mgr->pending);
	return 0;
}

void mm_signalmgr_free(mm_signalmgr_t *mgr, mm_loop_t *loop)
{
	if (loop->poll->iface->sigset != NULL) {
		loop->poll->iface->sigset(loop->poll, NULL, NULL, NULL, NULL);
	}
	sigemptyset(&mgr->pending);
}

int mm_signalmgr_set(mm_signalmgr_t *mgr, sigset_t *set, sigset_t *ignore)
{
	/*
	 * drop the signals observed for the previous registration:
	 * they must not be handed out to the new subscribers; on the
	 * kqueue platforms they are also consumed here so that they
	 * never get delivered with the default disposition later
	 */
	int signo;
	while ((signo = mm_signalmgr_pending_pop(mgr)) != 0) {
		mm_signalmgr_consume(signo);
	}

	mm_loop_t *loop = mgr->loop;
	if (loop->poll->iface->sigset == NULL) {
		errno = ENOSYS;
		return -1;
	}
	return loop->poll->iface->sigset(loop->poll, set, ignore,
					 mm_signalmgr_cb, mgr);
}

int mm_signalmgr_wait(mm_signalmgr_t *mgr, uint32_t time_ms)
{
	while (1) {
		mm_errno_set(0);

		/* a signal may have arrived while nobody was waiting */
		int signo = mm_signalmgr_pending_pop(mgr);
		if (signo != 0) {
			mm_signalmgr_consume(signo);
			return signo;
		}

		mm_signalrd_t reader;
		mm_list_init(&reader.link);
		mm_list_append(&mgr->readers, &reader.link);

		mm_call(&reader.call, MM_CALL_SIGNAL, time_ms);

		if (reader.call.status != 0) {
			/* timedout or cancel */
			if (!reader.signal) {
				mm_list_unlink(&reader.link);
			}
			return -1;
		}
	}

	abort();
}

MACHINE_API int machine_signal_init(sigset_t *set, sigset_t *ignore)
{
	return mm_signalmgr_set(&mm_self->signal_mgr, set, ignore);
}

MACHINE_API int machine_signal_wait(uint32_t time_ms)
{
	return mm_signalmgr_wait(&mm_self->signal_mgr, time_ms);
}
