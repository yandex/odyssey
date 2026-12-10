#include <dirent.h>
#include <liburing.h>
#include <machinarium/bio.h>
#include <machinarium/machine.h>
#include <machinarium/uring_loop.h>
#include <tests/odyssey_test.h>

enum { RING_SIZE = 8 };

struct peer {
	struct io_uring ring;
	mm_bio_uring_t owner;
	mm_io_t *io;
	int writer;
};

static mm_io_t *create_pair(int *writer)
{
	int fd[2];
	test(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, fd) == 0);
	*writer = fd[1];
	mm_io_t *io = mm_io_create();
	test(io != NULL);
	io->is_unix_socket = 1;
	test(mm_io_socket_set(io, fd[0]) == 0);
	io->connected = 1;
	return io;
}

static mm_io_t *open_pair(struct peer *p, int *writer)
{
	mm_io_t *io = create_pair(writer);
	test(mm_bio_socket_uring_attach(io, &p->owner) == 0);
	return io;
}

static void expect_blocked(mm_io_t *io)
{
	char byte;
	test(mm_io_read(io, &byte, 1) == -1);
	test(machine_errno() == EWOULDBLOCK);
}

static void submit_bio(mm_bio_uring_t *owner, int expected)
{
	mm_bio_uring_prepare(owner);
	test(io_uring_submit(owner->ring) == expected);
}

static void expect_no_queued_bio(mm_bio_uring_t *owner)
{
	test(mm_list_empty(&owner->deferred));
	test(io_uring_sq_ready(owner->ring) == 0);
}

static void first_reader(void *arg)
{
	struct peer *p = arg;
	expect_blocked(p->io);
	expect_blocked(p->io);
	submit_bio(&p->owner, 1);
	test(mm_cond_wait(&p->io->cond, 1) == MM_COND_WAIT_FAIL);
	test(machine_errno() == ETIMEDOUT);
}

static struct io_uring_cqe *wait_cqe(struct io_uring *ring)
{
	struct __kernel_timespec timeout = { .tv_sec = 2 };
	struct io_uring_cqe *cqe;
	errno = -io_uring_wait_cqe_timeout(ring, &cqe, &timeout);
	test(errno == 0);
	return cqe;
}

static void complete_bio(struct io_uring *ring, int expected)
{
	struct io_uring_cqe *cqe = wait_cqe(ring);
	test(cqe->res == expected);
	mm_bio_socket_uring_complete(cqe);
	io_uring_cqe_seen(ring, cqe);
}

static void complete(struct peer *p, int expected)
{
	complete_bio(&p->ring, expected);
}

static void finish_input(void *arg)
{
	struct peer *p = arg;
	test(shutdown(p->writer, SHUT_WR) == 0);
	complete(p, 0);
}

static void test_timeout(struct peer *p)
{
	p->io = open_pair(p, &p->writer);
	int64_t id = machine_coroutine_create(first_reader, p);
	test(id >= 0);
	test(machine_join(id) == 0);
	/* sqe_tail counts acquired SQEs, including ones already submitted. */
	test(p->ring.sq.sqe_tail == 1);
	expect_blocked(p->io);
	test(p->ring.sq.sqe_tail == 1);
	expect_no_queued_bio(&p->owner);
	test(write(p->writer, "ab", 2) == 2);
	complete(p, 2);
	char byte;
	test(mm_io_read_pending(p->io) == 2);
	test(mm_io_read(p->io, &byte, 1) == 1 && byte == 'a');
	test(mm_io_read_pending(p->io) == 1);
	test(mm_io_read(p->io, &byte, 1) == 1 && byte == 'b');
	test(mm_io_read_pending(p->io) == 0);
	test(p->ring.sq.sqe_tail == 1);
	expect_no_queued_bio(&p->owner);

	expect_blocked(p->io);
	submit_bio(&p->owner, 1);
	test(machine_coroutine_create(finish_input, p) >= 0);
	/* The CQE wakes a live reader even with no socket in the poll loop. */
	test(mm_cond_wait(&p->io->cond, 2000) == MM_COND_WAIT_OK);
	test(mm_io_read(p->io, &byte, 1) == 0);
	test(mm_io_read(p->io, &byte, 1) == 0);
	expect_no_queued_bio(&p->owner);
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);
	test(close(p->writer) == 0);
}

/* Exercise both delivery orders with real CQEs, independent of kernel order. */
static void complete_cancel(struct io_uring *ring, int recv_result,
			    int cancel_result, int cancel_first)
{
	struct __kernel_timespec timeout = { .tv_sec = 2 };
	struct io_uring_cqe *cqes[2];
	errno = -io_uring_wait_cqes(ring, cqes, 2, &timeout, NULL);
	test(errno == 0);
	test(io_uring_peek_batch_cqe(ring, cqes, 2) == 2);
	int cancel = cqes[0]->res == cancel_result ? 0 : 1;
	test(cqes[cancel]->res == cancel_result);
	test(cqes[1 - cancel]->res == recv_result);
	int first = cancel_first ? cancel : 1 - cancel;
	mm_bio_socket_uring_complete(cqes[first]);
	mm_bio_socket_uring_complete(cqes[1 - first]);
	io_uring_cq_advance(ring, 2);
}

static void test_close(struct peer *p, int submit_first)
{
	p->io = open_pair(p, &p->writer);
	expect_blocked(p->io);
	test(!mm_list_empty(&p->owner.deferred));
	test(io_uring_sq_ready(&p->ring) == 0);
	if (submit_first) {
		submit_bio(&p->owner, 1);
	}
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);
	if (submit_first) {
		/* The peer stays open and silent until the original RECV is reaped. */
		submit_bio(&p->owner, 1);
		complete_cancel(&p->ring, -ECANCELED, 0, 1);
	}
	/* Closing before prepare withdraws RECV without acquiring any SQE. */
	expect_no_queued_bio(&p->owner);
	test(p->owner.outstanding == 0);
	test(close(p->writer) == 0);
}

static void test_free(struct peer *p, int receive_first)
{
	p->io = open_pair(p, &p->writer);
	int saved = p->io->fd;
	expect_blocked(p->io);
	submit_bio(&p->owner, 1);
	if (receive_first) {
		/* Leave the completed RECV undispatched until after free. */
		test(write(p->writer, "a", 1) == 1);
		test(wait_cqe(&p->ring)->res == 1);
	}
	mm_io_free(p->io);
	char byte;
	test(write(saved, "x", 1) == 1);
	test(read(p->writer, &byte, 1) == 1 && byte == 'x');
	submit_bio(&p->owner, 1);
	if (receive_first) {
		complete_cancel(&p->ring, 1, -ENOENT, 0);
	} else {
		complete_cancel(&p->ring, -ECANCELED, 0, 1);
	}
	test(write(p->writer, "y", 1) == 1);
	test(read(saved, &byte, 1) == 1 && byte == 'y');
	test(close(saved) == 0);
	test(close(p->writer) == 0);
}

static void test_full_sq(struct peer *p)
{
	/* This RECV completes before its cancellation can acquire an SQE. */
	int writer;
	mm_io_t *completed = open_pair(p, &writer);
	expect_blocked(completed);
	submit_bio(&p->owner, 1);
	test(write(writer, "x", 1) == 1);
	test(wait_cqe(&p->ring)->res == 1);

	mm_io_t *readers[RING_SIZE + 1];
	int writers[RING_SIZE + 1];
	for (int i = 0; i <= RING_SIZE; i++) {
		readers[i] = open_pair(p, &writers[i]);
		expect_blocked(readers[i]);
	}
	expect_blocked(readers[RING_SIZE]);
	mm_bio_uring_prepare(&p->owner);
	test(io_uring_sq_ready(&p->ring) == RING_SIZE);
	int dropped_writer;
	mm_io_t *dropped = open_pair(p, &dropped_writer);
	expect_blocked(dropped);
	/* Drop one waiting RECV, then reap a RECV with a waiting cancel. */
	test(mm_io_close(dropped) == 0);
	mm_io_free(dropped);
	test(close(dropped_writer) == 0);
	test(mm_io_close(completed) == 0);
	mm_io_free(completed);
	complete(p, 1);
	test(close(writer) == 0);
	/* This CANCEL must wait for SQ space while its peer stays silent. */
	test(mm_io_close(readers[0]) == 0);
	mm_io_free(readers[0]);
	test(io_uring_submit(&p->ring) == RING_SIZE);
	test(io_uring_cq_ready(&p->ring) == 0);
	/* Prepare the ninth RECV and the first reader's CANCEL together. */
	submit_bio(&p->owner, 2);
	complete_cancel(&p->ring, -ECANCELED, 0, 0);
	test(close(writers[0]) == 0);
	for (int i = 1; i <= RING_SIZE; i++) {
		char sent = 'a' + i;
		test(write(writers[i], &sent, 1) == 1);
		complete(p, 1);
		char byte;
		test(mm_io_read(readers[i], &byte, 1) == 1 && byte == sent);
		test(mm_io_close(readers[i]) == 0);
		mm_io_free(readers[i]);
		test(close(writers[i]) == 0);
	}
}

static void test_recv_error(struct peer *p)
{
	p->io = open_pair(p, &p->writer);
	expect_blocked(p->io);
	submit_bio(&p->owner, 1);
	/* Closing a UNIX stream with unread input resets its peer. */
	test(write(p->io->fd, "x", 1) == 1);
	test(close(p->writer) == 0);
	complete(p, -ECONNRESET);
	char byte;
	test(mm_io_read(p->io, &byte, 1) == -1);
	test(machine_errno() == ECONNRESET);
	expect_no_queued_bio(&p->owner);
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);
}

static void test_read_ready(struct peer *p)
{
	static const char sent[2][4096] = { "first", "second" };
	char chunk[sizeof(sent[0])];
	p->io = open_pair(p, &p->writer);
	expect_blocked(p->io);
	test(write(p->writer, sent, sizeof(sent)) == sizeof(sent));
	for (int i = 0; i < 2; i++) {
		submit_bio(&p->owner, 1);
		complete(p, sizeof(chunk));
		test(mm_io_read_ready(p->io));
		test(mm_io_read(p->io, chunk, sizeof(chunk)) == sizeof(chunk));
		test(memcmp(chunk, sent[i], sizeof(chunk)) == 0);
		/* A readiness-driven reader must be able to arm the next RECV. */
		test(mm_io_read_ready(p->io));
		expect_blocked(p->io);
		test(!mm_io_read_ready(p->io));
	}
	submit_bio(&p->owner, 1);
	test(shutdown(p->writer, SHUT_WR) == 0);
	complete(p, 0);
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);
	test(close(p->writer) == 0);
}

static void test_cached_error(struct peer *p, int with_data)
{
	p->io = open_pair(p, &p->writer);
	expect_blocked(p->io);
	submit_bio(&p->owner, 1);
	p->io->error = ECONNRESET;
	char byte;
	if (with_data) {
		test(write(p->writer, "ab", 2) == 2);
		complete(p, 2);
		test(mm_io_read(p->io, &byte, 1) == 1 && byte == 'a');
		test(mm_io_read(p->io, &byte, 1) == 1 && byte == 'b');
	} else {
		test(shutdown(p->writer, SHUT_WR) == 0);
		complete(p, 0);
	}
	test(mm_io_read(p->io, &byte, 1) == -1);
	test(machine_errno() == ECONNRESET);
	expect_no_queued_bio(&p->owner);
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);
	test(close(p->writer) == 0);
}

static void expect_busy_detach(mm_io_t *io)
{
	test(mm_io_detach(io) == -1);
	test(machine_errno() == EBUSY);
}

static void deliver_recv(void *arg)
{
	mm_bio_socket_uring_complete(arg);
}

static void test_detach_read_wins(mm_bio_uring_t *owner, int cancel_first)
{
	int writer;
	mm_io_t *io = create_pair(&writer);
	test(mm_io_attach_uring(io) == 0);
	struct io_uring *ring = owner->ring;

	expect_blocked(io);
	submit_bio(owner, 1);
	test(write(writer, "abcdefghijkl", 12) == 12);
	/* The kernel has consumed the bytes, but the BIO still owns a pending RECV. */
	struct io_uring_cqe received = *wait_cqe(ring);
	test(received.res == 12);
	io_uring_cq_advance(ring, 1);
	expect_busy_detach(io);
	expect_busy_detach(io);
	expect_blocked(io);
	submit_bio(owner, 1);
	/* Hold CANCEL outside the ring so the loop cannot deliver it while
	 * mm_io_read_msg() is waiting for the original RECV. */
	struct io_uring_cqe cancelled = *wait_cqe(ring);
	test(cancelled.res == -ENOENT);
	io_uring_cq_advance(ring, 1);
	if (cancel_first) {
		mm_bio_socket_uring_complete(&cancelled);
		expect_busy_detach(io);
	}
	/* The delivery coroutine runs when mm_io_read_msg parks. */
	test(machine_coroutine_create(deliver_recv, &received) >= 0);
	machine_msg_t *msg = mm_io_read_msg(io, 5, 1000);
	test(!machine_timedout());
	test(msg != NULL && !memcmp(machine_msg_data(msg), "abcde", 5));
	machine_msg_free(msg);
	char buf[12];
	expect_busy_detach(io);
	test(mm_io_read(io, buf, sizeof(buf)) == 7 &&
	     !memcmp(buf, "fghijkl", 7));
	if (!cancel_first) {
		expect_busy_detach(io);
		expect_blocked(io);
		mm_bio_socket_uring_complete(&cancelled);
	}
	test(mm_io_detach(io) == 0);
	test(io_uring_sq_ready(ring) == 0 && owner->outstanding == 0);

	test(mm_io_attach_uring(io) == 0);
	expect_blocked(io);
	test(write(writer, "N", 1) == 1);
	submit_bio(owner, 1);
	complete_bio(ring, 1);
	test(mm_io_read(io, buf, sizeof(buf)) == 1 && buf[0] == 'N');
	test(mm_io_detach(io) == 0);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
	test(close(writer) == 0);
}

static void test_close_during_detach(mm_bio_uring_t *owner)
{
	int writer;
	mm_io_t *io = create_pair(&writer);
	test(mm_io_attach_uring(io) == 0);
	/* A prepared RECV needs cancellation. Closing during detach must share it. */
	expect_blocked(io);
	mm_bio_uring_prepare(owner);
	expect_busy_detach(io);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
	submit_bio(owner, 2);
	complete_cancel(owner->ring, -ECANCELED, 0, 1);
	test(close(writer) == 0);
}

static void test_detach_preserves_error(mm_bio_uring_t *owner)
{
	struct io_uring *ring = owner->ring;
	int writer;
	mm_io_t *io = create_pair(&writer);
	test(mm_io_attach_uring(io) == 0);
	/* Failure of the linked CLOSE cancels RECV before detach requests
	 * its own cancellation. That read error belongs to the socket BIO. */
	struct io_uring_sqe *sqe = io_uring_get_sqe(ring);
	test(sqe != NULL);
	io_uring_prep_close(sqe, -1);
	sqe->flags |= IOSQE_IO_LINK;
	expect_blocked(io);
	submit_bio(owner, 2);
	for (int i = 0; i < 2; i++) {
		struct io_uring_cqe *cqe = wait_cqe(ring);
		if (cqe->res == -ECANCELED) {
			expect_busy_detach(io);
			mm_bio_uring_prepare(owner);
			mm_bio_socket_uring_complete(cqe);
		} else {
			test(cqe->res == -EBADF);
		}
		io_uring_cqe_seen(ring, cqe);
	}
	submit_bio(owner, 1);
	complete_bio(ring, -ENOENT);
	test(mm_io_detach(io) == 0);
	char byte;
	test(mm_io_read(io, &byte, 1) == -1 && machine_errno() == ECANCELED);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
	test(close(writer) == 0);
}

static void test_detach(void *arg)
{
	(void)arg;
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	test_detach_read_wins(owner, 1);
	test_detach_read_wins(owner, 0);
	test_close_during_detach(owner);
	test_detach_preserves_error(owner);
}

static void test_socket_bio(void *arg)
{
	(void)arg;
	struct peer p;
	errno = -io_uring_queue_init(RING_SIZE, &p.ring, 0);
	test(errno == 0);
	mm_bio_uring_init(&p.owner, &p.ring);
	test_timeout(&p);
	test_close(&p, 1);
	test_close(&p, 0);
	test_free(&p, 0);
	test_free(&p, 1);
	test_full_sq(&p);
	test_recv_error(&p);
	test_read_ready(&p);
	test_cached_error(&p, 0);
	test_cached_error(&p, 1);
	mm_bio_uring_prepare(&p.owner);
	test(io_uring_sq_ready(&p.ring) == 0);
	test(io_uring_cq_ready(&p.ring) == 0);
	io_uring_queue_exit(&p.ring);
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
	mm_io_t *io = create_pair(arg);
	test(mm_io_attach_uring(io) == 0);
	test(mm_io_read_msg(io, 1, 10) == NULL && machine_errno() == ETIMEDOUT);
	mm_bio_uring_t *owner = mm_uring_poll_owner(mm_self->loop.poll);
	struct io_uring *ring = owner->ring;
	test(owner->outstanding == 1 && io_uring_sq_ready(ring) == 0);
	test(mm_io_close(io) == 0);
	mm_io_free(io);
	/* Prepare the shutdown CANCEL here solely to inject invalid flags
	 * before the loop submits it and handles its EINVAL completion. */
	mm_bio_uring_prepare(owner);
	test(io_uring_sq_ready(ring) == 1);
	struct io_uring_sq *sq = &ring->sq;
	struct io_uring_sqe *cancel =
		&sq->sqes[(sq->sqe_tail - 1) & *sq->kring_mask];
	test(cancel->opcode == IORING_OP_ASYNC_CANCEL);
	cancel->cancel_flags = UINT32_MAX;
}

static void shutdown_cancel_error(void)
{
	int before = count_open_fds();
	int peer;
	int64_t id = mm_machine_create_uring("failed cancel",
					     invalidate_shutdown_cancel, &peer);
	test(id >= 0);
	alarm(10);
	test(machine_wait(id) == 0);
	alarm(0);
	char byte;
	test(read(peer, &byte, 1) == 0);
	test(close(peer) == 0);
	test(count_open_fds() == before);
}

void machinarium_test_uring_socket_bio(void)
{
	test(machinarium_init() == 0);
	int64_t id = machine_create("uring", test_socket_bio, NULL);
	test(id >= 0);
	test(machine_wait(id) == 0);
	id = mm_machine_create_uring("detach", test_detach, NULL);
	test(id >= 0);
	test(machine_wait(id) == 0);
	shutdown_cancel_error();
	machinarium_free();
}
