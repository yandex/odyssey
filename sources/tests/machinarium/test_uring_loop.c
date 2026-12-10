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
	test(mm_io_read_msg(io, 1, 10) == NULL);
	test(machine_errno() == ETIMEDOUT);
}

static void foreign_reader(void *arg)
{
	mm_io_t *io = arg;
	char byte;
	test(mm_io_read(io, &byte, 1) == -1);
	test(machine_errno() == EXDEV);
	test(mm_io_wait(io, 0) == MM_COND_WAIT_FAIL);
	test(machine_errno() == EXDEV);
	test(mm_io_detach(io) == -1 && machine_errno() == EXDEV);
	test(mm_io_close(io) == -1);
	test(machine_errno() == EXDEV);
	mm_errno_set(0);
	mm_io_free(io);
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
	/* Keep the owner loop idle so a stray CANCEL stays visible. */
	test(machine_wait(foreign) == 0);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	test(owner->outstanding == 1 && mm_list_empty(&owner->deferred));
	test(mm_list_empty(&io->recv_cond.awaiters));

	/* The second reader parks before the other coroutines get to run.
	 * An eventfd wakes the writer; its socket write completes the RECV. */
	struct writer writer = { .fd = fd[1] };
	test(mm_eventfd_init(&writer.ready) == 0);
	test(mm_eventfd_attach(&writer.ready) == 0);
	test(machine_coroutine_create(send_bytes, &writer) >= 0);
	for (char expected = 'a'; expected <= 'b'; expected++) {
		machine_msg_t *msg = mm_io_read_msg(io, 1, 2000);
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
	test(mm_io_buf_disable(io) == -1 && machine_errno() == EXDEV);
	test(mm_io_buf_below_pending(io) == -1 && machine_errno() == EXDEV);
	test(mm_io_buf_try_refill(io) == -1);
	test(machine_errno() == EXDEV);

	mm_io_t *local = mm_io_create();
	test(local != NULL);
	/* A RECV completion must never signal a waiter on this machine. */
	mm_io_set_peer(local, io);
	test(machine_errno() == EXDEV && !io->cond.propagate);
	mm_io_remove_peer(local, io);
	mm_io_free(local);
}

static void foreign_read_msg(void *arg)
{
	test(mm_io_read_msg(arg, 3, 2000) == NULL && machine_errno() == EXDEV);
}

static void buffered_read_owner(void *arg)
{
	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	test(mm_io_buf_enable(io, 0, 8) == 0);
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
	test(io->bio == &io->bio_slots[MM_BIO_BUF]);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	test(owner->outstanding == 0 && mm_list_empty(&owner->deferred));
	test(write(fd[1], "abc", 3) == 3);
	machine_msg_t *msg = mm_io_read_msg(io, 1, 2000);
	test(msg != NULL && *(char *)machine_msg_data(msg) == 'a');
	machine_msg_free(msg);
	test(mm_io_buf_peek(io).iov_len == 2);
	/* B asks for one byte more than the buffered "bc". */
	foreign = machine_create("foreign read", foreign_read_msg, io);
	test(foreign >= 0 && machine_wait(foreign) == 0);
	test(mm_io_buf_peek(io).iov_len == 2);
	test(mm_io_detach(io) == -1 && machine_errno() == EBUSY);
	msg = mm_io_read_msg(io, 2, 2000);
	test(msg != NULL && memcmp(machine_msg_data(msg), "bc", 2) == 0);
	machine_msg_free(msg);
	test(mm_io_buf_disable(io) == 0);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
}

static void read_deferred(void *arg)
{
	/* Queue more requests than the 32-entry SQ can fit in one batch.
	 * These peers stay silent until the last reader receives its byte. */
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
		test(mm_io_read(silent[i], &byte, 1) == -1);
		test(machine_errno() == EWOULDBLOCK);
	}

	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	test(mm_io_buf_enable(io, 0, 8) == 0);
	test(mm_io_read(io, &byte, 1) == -1);
	test(machine_errno() == EWOULDBLOCK);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	test(owner->outstanding == 0 && !mm_list_empty(&owner->deferred));
	/* A due timer makes the loop poll with zero timeout before resuming
	 * this coroutine. Space from the first submit must be used now. */
	machine_sleep(0);
	test(owner->outstanding == SILENT_SOCKETS + 1 &&
	     mm_list_empty(&owner->deferred));
	test(write(fd[1], "xy", 2) == 2);
	/* The loop has not delivered the RECV completion yet. */
	test(mm_io_read_pending(io) == 0);
	machine_msg_t *msg = mm_io_read_msg(io, 1, 500);
	test(msg != NULL && *(char *)machine_msg_data(msg) == 'x');
	machine_msg_free(msg);
	test(mm_io_buf_peek(io).iov_len == 1);

	/* Queue a full batch of cancellations ahead of the next RECV. */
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
	msg = mm_io_read_msg(io, 2, 500);
	test(msg != NULL && memcmp(machine_msg_data(msg), "yz", 2) == 0);
	machine_msg_free(msg);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
}

static void detach_before_step(void *arg)
{
	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	unsigned tail = owner->ring->sq.sqe_tail;
	test(io_uring_sq_space_left(owner->ring) > 0);
	char byte;
	for (int i = 0; i < 2; i++) {
		test(mm_io_read(io, &byte, 1) == -1 &&
		     machine_errno() == EWOULDBLOCK);
	}
	test(!mm_list_empty(&owner->deferred) &&
	     owner->deferred.next == owner->deferred.prev);
	test(owner->ring->sq.sqe_tail == tail && owner->outstanding == 0);
	test(mm_io_detach(io) == 0);
	test(mm_list_empty(&owner->deferred) &&
	     owner->ring->sq.sqe_tail == tail);

	test(write(fd[1], "x", 1) == 1);
	machine_sleep(0);
	test(mm_io_read(io, &byte, 1) == 1 && byte == 'x');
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
	/* The waiter keeps its RECV queued until the loop runs. */
	test(owner->outstanding == 0 && !mm_list_empty(&owner->deferred));
}

static void detach_after_timeout(void *arg)
{
	int *fd = arg;
	mm_io_t *io = attach_reader(fd[0]);
	/* The helper runs once this reader parks in mm_io_read_msg(). */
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
	test(mm_io_read(io, &byte, 1) == 1 && byte == 'x');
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
	test(mm_io_read(socket.io, &byte, 1) == -1);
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

void machinarium_test_uring_loop(void)
{
	test(machinarium_init() == 0);
	run_machine(read_after_timeout);
	run_machine(detach_before_step);
	run_machine(buffered_read_owner);
	run_machine(close_pending);
	run_machine(detach_after_timeout);
	run_machine(reclaim_after_stop);
	run_machine(read_deferred);
	machinarium_free();
}
