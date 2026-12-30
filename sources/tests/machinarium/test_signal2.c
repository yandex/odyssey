
/*
 * machinarium tests.
 *
 * A signal delivered before machine_signal_init() must not kill the
 * process: it stays pending (the signal is blocked everywhere) and
 * is returned by the signal manager once it is initialized.
 */

#include <machinarium/machinarium.h>
#include <tests/odyssey_test.h>

#include <unistd.h>
#include <signal.h>

static void coroutine(void *arg) __attribute__((unused));

static void coroutine(void *arg)
{
	(void)arg;

	sigset_t mask;
	sigset_t ignore;
	sigemptyset(&mask);
	sigemptyset(&ignore);
	sigaddset(&mask, SIGTERM);

	int rc;
	rc = machine_signal_init(&mask, &ignore);
	test(rc == 0);

	/* SIGTERM was sent before the signal manager was initialized */
	rc = machine_signal_wait(UINT32_MAX);
	test(rc == SIGTERM);
}

void machinarium_test_signal2(void)
{
#if defined(__APPLE__)
	/*
	 * macOS/XNU pins a blocked signal to the pending queue of the
	 * first thread it picks at the moment of delivery, so a signal
	 * delivered before machine_signal_init() can not be consumed
	 * by the signal manager from another thread (the knote does not
	 * fire for the already pending signals either). the signal
	 * stays blocked and harmless - it is simply not delivered
	 */
	return;
#else
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGTERM);
	sigprocmask(SIG_BLOCK, &mask, NULL);

	/* deliver the signal before any machine_signal_init() */
	int rc;
	rc = kill(getpid(), SIGTERM);
	test(rc == 0);

	machinarium_init();

	int id;
	id = machine_create("test", coroutine, NULL);
	test(id != -1);

	rc = machine_wait(id);
	test(rc != -1);

	machinarium_free();

	sigprocmask(SIG_UNBLOCK, &mask, NULL);
#endif
}
