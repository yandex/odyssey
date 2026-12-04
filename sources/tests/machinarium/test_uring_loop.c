#include <dirent.h>
#include <liburing.h>
#include <machinarium/bio.h>
#include <machinarium/eventfd.h>
#include <machinarium/machine.h>
#include <machinarium/uring_loop.h>
#include <tests/odyssey_test.h>

static mm_io_t *attach_reader(int fd)
{
	mm_io_t *io = mm_io_create();
	test(io != NULL);
	io->is_unix_socket = 1;
	test(mm_io_socket_set(io, fd) == 0);
	io->connected = 1;
	test(mm_io_attach_uring(io) == 0);
	return io;
}

static void timed_reader(void *arg)
{
	mm_io_t *io = arg;
	test(machine_read(io, 1, 10) == NULL);
	test(machine_errno() == ETIMEDOUT);
}

static void foreign_reader(void *arg)
{
	mm_io_t *io = arg;
	char byte;
	test(machine_read_raw(io, &byte, 1) == -1);
	test(machine_errno() == EXDEV);
	test(mm_io_wait(io, 0) == MM_COND_WAIT_FAIL);
	test(machine_errno() == EXDEV);
	test(mm_io_close(io) == -1);
	test(machine_errno() == EXDEV);
}

struct writer {
	int fd;
	mm_eventfd_t ready;
};

static void wake_writer(void *arg)
{
	struct writer *writer = arg;
	test(mm_eventfd_write(&writer->ready, 2000) == 0);
}

static void send_bytes(void *arg)
{
	struct writer *writer = arg;
	test(machine_coroutine_create(wake_writer, writer) >= 0);
	test(mm_eventfd_read(&writer->ready, 2000) == 0);
	test(write(writer->fd, "ab", 2) == 2);
}

static void read_after_timeout(void *arg)
{
	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	int64_t first = machine_coroutine_create(timed_reader, io);
	test(first >= 0);
	test(machine_join(first) == 0);
	int64_t foreign = machine_create("foreign", foreign_reader, io);
	test(foreign >= 0);
	test(machine_wait_nb(foreign) == 0);

	/* The second reader parks before the other coroutines get to run.
	 * An eventfd wakes the writer; its socket write completes the RECV. */
	struct writer writer = { .fd = fd[1] };
	test(mm_eventfd_init(&writer.ready) == 0);
	test(mm_eventfd_attach(&writer.ready) == 0);
	test(machine_coroutine_create(send_bytes, &writer) >= 0);
	for (char expected = 'a'; expected <= 'b'; expected++) {
		machine_msg_t *msg = machine_read(io, 1, 2000);
		test(msg != NULL);
		test(*(char *)machine_msg_data(msg) == expected);
		machine_msg_free(msg);
	}
	mm_eventfd_destroy(&writer.ready);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
}

static void foreign_refill(void *arg)
{
	mm_io_t *io = arg;
	test(mm_io_buf_try_refill(io) == -1);
	test(machine_errno() == EXDEV);
	test(mm_io_buf_peek(io).iov_base == NULL);
	mm_io_buf_peek_commit(io, 1);
	test(machine_errno() == EXDEV);

	mm_io_t *local = mm_io_create();
	test(local != NULL);
	/* A RECV completion must never signal a waiter on this machine. */
	mm_io_set_peer(local, io);
	test(machine_errno() == EXDEV && !io->cond.propagate);
	mm_io_remove_peer(local, io);
	mm_io_free(local);
}

static void buffered_read_owner(void *arg)
{
	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	test(mm_io_buf_enable(io, 0, 8) == 0);
	test(write(fd[1], "abc", 3) == 3);
	machine_msg_t *msg = machine_read(io, 1, 2000);
	test(msg != NULL && *(char *)machine_msg_data(msg) == 'a');
	machine_msg_free(msg);
	struct iovec before = mm_io_buf_peek(io);
	test(before.iov_len == 2);
	test(mm_io_detach(io) == -1 && machine_errno() == EBUSY);
	/* A condition with no stable owner cannot receive loop completions. */
	mm_io_t *unbound = mm_io_create();
	test(unbound != NULL);
	mm_io_set_peer(unbound, io);
	test(machine_errno() == ENOTSUP && !io->cond.propagate);
	mm_io_free(unbound);

	int64_t foreign = machine_create("foreign refill", foreign_refill, io);
	test(foreign >= 0);
	/* Keep this ring idle during the foreign probe. */
	test(machine_wait(foreign) == 0);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	test(owner->outstanding == 0 && mm_list_empty(&owner->deferred));
	struct iovec after = mm_io_buf_peek(io);
	test(after.iov_base == before.iov_base && after.iov_len == 2);
	test(write(fd[1], "d", 1) == 1);
	msg = machine_read(io, 3, 2000);
	test(msg != NULL && memcmp(machine_msg_data(msg), "bcd", 3) == 0);
	machine_msg_free(msg);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
}

static void read_deferred(void *arg)
{
	/* Fill the 32-entry SQ in one coroutine turn. These peers stay silent
	 * until the last reader has received its byte. */
	enum { SILENT_SOCKETS = 32 };
	mm_io_t *silent[SILENT_SOCKETS];
	int peers[SILENT_SOCKETS];
	char byte;
	for (int i = 0; i < SILENT_SOCKETS; i++) {
		int pair[2];
		test(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0,
				pair) == 0);
		silent[i] = attach_reader(pair[0]);
		peers[i] = pair[1];
		test(machine_read_raw(silent[i], &byte, 1) == -1);
		test(machine_errno() == EWOULDBLOCK);
	}

	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	test(mm_io_buf_enable(io, 0, 8) == 0);
	test(machine_read_raw(io, &byte, 1) == -1);
	test(machine_errno() == EWOULDBLOCK);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	test(owner != NULL && !mm_list_empty(&owner->deferred));
	/* Detach can withdraw the deferred RECV while the SQ is still full. */
	test(mm_io_detach(io) == 0);
	test(mm_list_empty(&owner->deferred));
	test(mm_io_attach_uring(io) == 0);
	test(machine_read_raw(io, &byte, 1) == -1);
	test(machine_errno() == EWOULDBLOCK);
	/* A due timer makes the loop poll with zero timeout before resuming
	 * this coroutine. Space from the first submit must be used now. */
	machine_sleep(0);
	test(mm_list_empty(&owner->deferred));
	test(write(fd[1], "xy", 2) == 2);
	/* The loop has not delivered the RECV completion yet. */
	test(machine_read_pending(io) == 0);
	machine_msg_t *msg = machine_read(io, 1, 500);
	test(msg != NULL && *(char *)machine_msg_data(msg) == 'x');
	machine_msg_free(msg);
	test(mm_io_buf_peek(io).iov_len == 1);

	/* Closing the silent readers fills the SQ with their cancellations. */
	for (int i = 0; i < SILENT_SOCKETS; i++) {
		test(mm_io_close(silent[i]) == 0);
		mm_io_free(silent[i]);
		test(close(peers[i]) == 0);
	}
	test(mm_io_buf_try_refill(io) == -1 && machine_errno() == EWOULDBLOCK);
	test(!mm_list_empty(&owner->deferred));
	test(mm_io_detach(io) == -1 && machine_errno() == EBUSY);
	/* 'y' is buffered. The deferred RECV must still wake us for 'z'. */
	test(write(fd[1], "z", 1) == 1);
	test(mm_io_wait(io, 500) == MM_COND_WAIT_OK);
	msg = machine_read(io, 2, 500);
	test(msg != NULL && memcmp(machine_msg_data(msg), "yz", 2) == 0);
	machine_msg_free(msg);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
}

static void close_pending(void *arg)
{
	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	timed_reader(io);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
}

static void detach_with_waiter(void *arg)
{
	mm_io_t *io = arg;
	test(mm_io_detach(io) == -1 && machine_errno() == EBUSY);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	/* Only the reader's RECV is in flight. */
	test(owner->outstanding == 1 && mm_list_empty(&owner->deferred));
}

static void detach_after_timeout(void *arg)
{
	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	/* The helper runs once this reader parks in machine_read(). */
	test(machine_coroutine_create(detach_with_waiter, io) >= 0);
	timed_reader(io);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	test(owner->outstanding == 1 && io_uring_sq_ready(owner->ring) == 0);
	test(mm_io_detach(io) == -1 && machine_errno() == EBUSY);

	uint64_t deadline = machine_time_ms() + 2000;
	do {
		machine_sleep(0);
		if (mm_io_detach(io) == 0) {
			break;
		}
		test(machine_errno() == EBUSY);
		test(machine_time_ms() < deadline);
	} while (1);

	test(owner->outstanding == 0 && mm_io_connected(io));
	char byte;
	test(write(fd[1], "x", 1) == 1);
	test(machine_read_raw(io, &byte, 1) == 1 && byte == 'x');
	test(mm_io_close(io) == 0);
	mm_io_free(io);
}

struct open_socket {
	int fd;
	mm_io_t *io;
};

static void stop_with_open_socket(void *arg)
{
	struct open_socket *socket = arg;
	socket->io = attach_reader(socket->fd);
	timed_reader(socket->io);
}

static void reclaim_after_stop(void *arg)
{
	int *fd = arg;
	struct open_socket socket = { .fd = fd[0] };
	int64_t id = mm_machine_create_uring("stopping", stop_with_open_socket,
					     &socket);
	test(id >= 0);
	test(machine_wait_nb(id) == 0);
	char byte;
	test(machine_read_raw(socket.io, &byte, 1) == -1);
	test(machine_errno() == ECANCELED);
	test(mm_io_close(socket.io) == 0);
	mm_io_free(socket.io);
}

static void run_machine(machine_coroutine_t entry)
{
	int fd[2];
	test(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, fd) == 0);
	int64_t id = mm_machine_create_uring("uring-loop", entry, fd);
	test(id >= 0);
	/* Bound teardown too. A stalled cancellation cannot rely on peer EOF. */
	alarm(10);
	test(machine_wait(id) == 0);
	alarm(0);
	test(close(fd[1]) == 0);
}

static int count_open_fds(void)
{
	DIR *dir = opendir("/proc/self/fd");
	test(dir != NULL);
	int count = 0;
	while (readdir(dir) != NULL) {
		count++;
	}
	test(closedir(dir) == 0);
	return count;
}

static void invalidate_shutdown_cancel(void *arg)
{
	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	timed_reader(io);
	struct io_uring *ring = mm_uring_poll_owner(mm_self->loop.poll)->ring;
	test(io_uring_sq_ready(ring) == 0);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
	test(io_uring_sq_ready(ring) == 1);
	/* Only the close's CANCEL is staged. The loop submits it during
	 * shutdown; unknown flags make the kernel complete it with EINVAL. */
	struct io_uring_sq *sq = &ring->sq;
	struct io_uring_sqe *cancel =
		&sq->sqes[(sq->sqe_tail - 1) & *sq->kring_mask];
	test(cancel->opcode == IORING_OP_ASYNC_CANCEL);
	cancel->cancel_flags = UINT32_MAX;
}

static void shutdown_cancel_error(void)
{
	int before = count_open_fds();
	int fd[2];
	test(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, fd) == 0);
	int64_t id = mm_machine_create_uring("failed cancel",
					     invalidate_shutdown_cancel, fd);
	test(id >= 0);
	alarm(10);
	test(machine_wait(id) == 0);
	alarm(0);
	char byte;
	test(read(fd[1], &byte, 1) == 0);
	test(close(fd[1]) == 0);
	test(count_open_fds() == before);
}

void machinarium_test_uring_loop(void)
{
	test(machinarium_init() == 0);
	run_machine(read_after_timeout);
	run_machine(buffered_read_owner);
	run_machine(close_pending);
	run_machine(detach_after_timeout);
	run_machine(reclaim_after_stop);
	run_machine(read_deferred);
	shutdown_cancel_error();
	machinarium_free();
}
