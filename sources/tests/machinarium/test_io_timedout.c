
#include <errno.h>

#include <machinarium/machinarium.h>
#include <machinarium/machine.h>
#include <machinarium/io.h>
#include <tests/odyssey_test.h>

/*
 * An expired wait deadline and a transport error surface as the same
 * errno ETIMEDOUT: the error callback latches the kernel SO_ERROR on
 * the io and the BIO layer replays it on every read attempt; a read
 * that consumes the error before the error callback runs drops the
 * connected flag instead. The deadline is expired only on a live
 * connected io with nothing latched on it.
 */
static void test_timedout_discriminator(void *arg)
{
	(void)arg;

	mm_io_t *io = mm_io_create();
	test(io != NULL);

	/* expired wait deadline on a live connected socket */
	io->error = 0;
	io->connected = 1;
	mm_errno_set(ETIMEDOUT);
	test(machine_timedout(io) == 1);

	/* the error consumed by a read before the error callback ran:
	 * same errno, connected is dropped by the read path */
	io->error = 0;
	io->connected = 0;
	mm_errno_set(ETIMEDOUT);
	test(!machine_timedout(io));

	/* a latched transport error replays the same errno on every
	 * read attempt but is never an expired deadline */
	io->error = ETIMEDOUT;
	mm_errno_set(0);
	char buf[16];
	ssize_t rc = mm_io_read(io, buf, sizeof(buf));
	test(rc == -1);
	test(mm_errno_get() == ETIMEDOUT);
	test(!machine_timedout(io));

	/* other transport errors are not timeouts either */
	io->error = 0;
	io->connected = 1;
	mm_errno_set(ECONNRESET);
	test(!machine_timedout(io));

	/* cancellation is not a timeout */
	mm_errno_set(ECANCELED);
	test(!machine_timedout(io));

	mm_io_free(io);
}

static void test_cs(void *arg)
{
	(void)arg;
	test_timedout_discriminator(NULL);
}

void machinarium_test_io_timedout(void)
{
	machinarium_init();

	int id;
	id = machine_create("test", test_cs, NULL);
	test(id != -1);

	int rc;
	rc = machine_wait(id);
	test(rc != -1);

	machinarium_free();
}
