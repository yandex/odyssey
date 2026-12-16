
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <errno.h>

#include <machinarium/machinarium.h>
#include <machinarium/io.h>
#include <machinarium/machine.h>

MACHINE_API int mm_io_connect(mm_io_t *io, struct sockaddr *sa,
			      uint32_t time_ms)
{
	mm_errno_set(0);

	if (mm_call_is_active(&io->call) || io->connected) {
		mm_errno_set(EINPROGRESS);
		return -1;
	}

	if (io->socket_ops->connect(io, sa, time_ms) == -1) {
		return -1;
	}

	assert(!io->call.timedout);
	io->connected = 1;
	return 0;
}

MACHINE_API int mm_io_connected(mm_io_t *obj)
{
	mm_io_t *io = mm_cast(mm_io_t *, obj);
	return io->connected;
}
