
#include <errno.h>

#include <machinarium/machinarium.h>
#include <machinarium/machine.h>
#include <machinarium/io.h>
#include <tests/odyssey_test.h>

/*
 * An expired wait deadline and a latched transport error surface as
 * the same errno ETIMEDOUT: the error callback latches the kernel
 * SO_ERROR on the io and the BIO layer replays it on every read
 * attempt. The deadline is expired only when nothing is latched on
 * the io.
 */
static void test_timedout_discriminator(void *arg)
{
	(void)arg;

	mm_io_t *io = mm_io_create();
	test(io != NULL);

	/* expired wait deadline on a live socket */
	io->error = 0;
	mm_errno_set(ETIMEDOUT);
	test(machine_timedout(io) == 1);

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
