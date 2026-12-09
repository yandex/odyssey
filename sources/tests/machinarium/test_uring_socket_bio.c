#include <liburing.h>
#include <machinarium/bio.h>
#include <tests/odyssey_test.h>

enum { RING_SIZE = 8 };

struct peer {
	struct io_uring ring;
	mm_bio_uring_t owner;
	mm_io_t *io;
	int writer;
};

static mm_io_t *open_pair(struct peer *p, int *writer)
{
	int fd[2];
	test(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, fd) == 0);
	*writer = fd[1];
	mm_io_t *io = mm_io_create();
	test(io != NULL);
	io->is_unix_socket = 1;
	test(mm_io_socket_set(io, fd[0]) == 0);
	io->connected = 1;
	test(mm_bio_socket_uring_attach(io, &p->owner) == 0);
	return io;
}

static void expect_blocked(mm_io_t *io)
{
	char byte;
	test(mm_io_read(io, &byte, 1) == -1);
	test(machine_errno() == EWOULDBLOCK);
}

static void expect_read_only(struct peer *p)
{
	char byte = 'x';
	struct iovec iov = { .iov_base = &byte, .iov_len = 1 };
	size_t processed = 1;
	test(mm_io_write(p->io, &byte, 1, &processed) == -1 &&
	     machine_errno() == ENOSYS && processed == 0);
	processed = 1;
	test(mm_bio_writev(p->io->bio, &iov, 1, &processed) == -1 &&
	     machine_errno() == ENOSYS && processed == 0);
	test(mm_io_shutdown(p->io, 0) == -1 && machine_errno() == ENOSYS);
	test(mm_io_write_pending(p->io) == 0 && mm_io_flush(p->io) == 0);
	test(read(p->writer, &byte, 1) == -1 && errno == EAGAIN);
}

static void submit(struct peer *p, int count)
{
	mm_bio_uring_prepare(&p->owner);
	test(io_uring_submit(&p->ring) == count);
}

static void first_reader(void *arg)
{
	struct peer *p = arg;
	expect_blocked(p->io);
	expect_blocked(p->io);
	test(io_uring_sq_ready(&p->ring) == 0);
	submit(p, 1);
	test(mm_cond_wait(&p->io->cond, 1) == MM_COND_WAIT_FAIL);
	test(machine_errno() == ETIMEDOUT);
}

static struct io_uring_cqe *wait_cqe(struct peer *p)
{
	struct __kernel_timespec timeout = { .tv_sec = 2 };
	struct io_uring_cqe *cqe;
	errno = -io_uring_wait_cqe_timeout(&p->ring, &cqe, &timeout);
	test(errno == 0);
	return cqe;
}

static void complete(struct peer *p, int expected)
{
	struct io_uring_cqe *cqe = wait_cqe(p);
	test(cqe->res == expected);
	mm_bio_socket_uring_complete(cqe);
	io_uring_cqe_seen(&p->ring, cqe);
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
	expect_read_only(p);
	int64_t id = machine_coroutine_create(first_reader, p);
	test(id >= 0);
	test(machine_join(id) == 0);
	/* sqe_tail counts acquired SQEs, including ones already submitted. */
	test(p->ring.sq.sqe_tail == 1);
	expect_blocked(p->io);
	mm_bio_uring_prepare(&p->owner);
	test(p->ring.sq.sqe_tail == 1);
	test(io_uring_sq_ready(&p->ring) == 0);
	test(write(p->writer, "ab", 2) == 2);
	complete(p, 2);
	char byte;
	test(mm_io_read_pending(p->io) == 2);
	test(mm_io_read(p->io, &byte, 1) == 1 && byte == 'a');
	test(mm_io_read_pending(p->io) == 1);
	test(mm_io_read(p->io, &byte, 1) == 1 && byte == 'b');
	test(mm_io_read_pending(p->io) == 0);
	test(p->ring.sq.sqe_tail == 1);

	expect_blocked(p->io);
	submit(p, 1);
	test(machine_coroutine_create(finish_input, p) >= 0);
	/* The CQE wakes a live reader even with no socket in the poll loop. */
	test(mm_cond_wait(&p->io->cond, 2000) == MM_COND_WAIT_OK);
	test(mm_io_read(p->io, &byte, 1) == 0);
	test(mm_io_read(p->io, &byte, 1) == 0);
	test(io_uring_sq_ready(&p->ring) == 0);
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);
	test(close(p->writer) == 0);
}

/* Exercise both delivery orders with real CQEs, independent of kernel order. */
static void complete_cancel(struct peer *p, int recv_result, int cancel_result,
			    int cancel_first)
{
	struct __kernel_timespec timeout = { .tv_sec = 2 };
	struct io_uring_cqe *cqes[2];
	errno = -io_uring_wait_cqes(&p->ring, cqes, 2, &timeout, NULL);
	test(errno == 0);
	test(io_uring_peek_batch_cqe(&p->ring, cqes, 2) == 2);
	int cancel = cqes[0]->res == cancel_result ? 0 : 1;
	test(cqes[cancel]->res == cancel_result);
	test(cqes[1 - cancel]->res == recv_result);
	int first = cancel_first ? cancel : 1 - cancel;
	mm_bio_socket_uring_complete(cqes[first]);
	mm_bio_socket_uring_complete(cqes[1 - first]);
	io_uring_cq_advance(&p->ring, 2);
}

enum recv_stage { RECV_DEFERRED, RECV_PREPARED, RECV_SUBMITTED };

static void test_close(struct peer *p, enum recv_stage stage)
{
	p->io = open_pair(p, &p->writer);
	expect_blocked(p->io);
	if (stage != RECV_DEFERRED) {
		mm_bio_uring_prepare(&p->owner);
		test(io_uring_sq_ready(&p->ring) == 1);
		if (stage == RECV_SUBMITTED) {
			test(io_uring_submit(&p->ring) == 1);
		}
	}
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);
	if (stage == RECV_DEFERRED) {
		test(mm_list_empty(&p->owner.deferred));
		mm_bio_uring_prepare(&p->owner);
		test(io_uring_sq_ready(&p->ring) == 0);
	} else {
		submit(p, stage == RECV_SUBMITTED ? 1 : 2);
		/* The peer stays open and silent until the original RECV is reaped. */
		complete_cancel(p, -ECANCELED, 0, stage == RECV_SUBMITTED);
	}
	test(close(p->writer) == 0);
}

static void test_rejected_cancel(struct peer *p)
{
	p->io = open_pair(p, &p->writer);
	expect_blocked(p->io);
	submit(p, 1);
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);

	/* Reject the first CANCEL while its target waits on a silent peer. */
	mm_bio_uring_prepare(&p->owner);
	test(io_uring_sq_ready(&p->ring) == 1);
	struct io_uring_sq *sq = &p->ring.sq;
	struct io_uring_sqe *cancel =
		&sq->sqes[(sq->sqe_tail - 1) & *sq->kring_mask];
	test(cancel->opcode == IORING_OP_ASYNC_CANCEL);
	cancel->cancel_flags = UINT32_MAX;
	test(io_uring_submit(&p->ring) == 1);
	complete(p, -EINVAL);
	test(io_uring_sq_ready(&p->ring) == 0);
	char byte;
	test(read(p->writer, &byte, 1) == -1 && errno == EAGAIN);
	submit(p, 1);
	complete_cancel(p, -ECANCELED, 0, 1);
	test(read(p->writer, &byte, 1) == 0);
	test(close(p->writer) == 0);
}

static void test_free(struct peer *p, int receive_first)
{
	p->io = open_pair(p, &p->writer);
	int saved = p->io->fd;
	expect_blocked(p->io);
	submit(p, 1);
	if (receive_first) {
		/* Leave the completed RECV undispatched until after free. */
		test(write(p->writer, "a", 1) == 1);
		test(wait_cqe(p)->res == 1);
	}
	mm_io_free(p->io);
	char byte;
	test(write(saved, "x", 1) == 1);
	test(read(p->writer, &byte, 1) == 1 && byte == 'x');
	submit(p, 1);
	if (receive_first) {
		complete_cancel(p, 1, -ENOENT, 0);
	} else {
		complete_cancel(p, -ECANCELED, 0, 1);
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
	submit(p, 1);
	test(write(writer, "x", 1) == 1);
	test(wait_cqe(p)->res == 1);

	mm_io_t *readers[RING_SIZE + 1];
	int writers[RING_SIZE + 1];
	for (int i = 0; i < RING_SIZE; i++) {
		readers[i] = open_pair(p, &writers[i]);
		expect_blocked(readers[i]);
	}
	mm_bio_uring_prepare(&p->owner);
	test(io_uring_sq_ready(&p->ring) == RING_SIZE);
	readers[RING_SIZE] = open_pair(p, &writers[RING_SIZE]);
	expect_blocked(readers[RING_SIZE]);
	mm_bio_uring_prepare(&p->owner); /* ninth RECV must stay deferred */
	expect_blocked(readers[RING_SIZE]);
	int dropped_writer;
	mm_io_t *dropped = open_pair(p, &dropped_writer);
	expect_blocked(dropped);
	/* Drop one waiting RECV, then reap a RECV with a waiting cancel. */
	test(mm_io_close(dropped) == 0);
	mm_io_free(dropped);
	test(close(dropped_writer) == 0);
	test(mm_io_close(completed) == 0);
	mm_io_free(completed);
	mm_bio_uring_prepare(&p->owner); /* cancel still has no SQE */
	complete(p, 1);
	test(close(writer) == 0);
	test(io_uring_submit(&p->ring) == RING_SIZE);
	test(io_uring_cq_ready(&p->ring) == 0);
	/* SQ space alone allows the ninth RECV to be prepared and submitted. */
	submit(p, 1);
	for (int i = 0; i <= RING_SIZE; i++) {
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
	submit(p, 1);
	/* Closing a UNIX stream with unread input resets its peer. */
	test(write(p->io->fd, "x", 1) == 1);
	test(close(p->writer) == 0);
	complete(p, -ECONNRESET);
	char byte;
	test(mm_io_read(p->io, &byte, 1) == -1);
	test(machine_errno() == ECONNRESET);
	test(io_uring_sq_ready(&p->ring) == 0);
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
		submit(p, 1);
		complete(p, sizeof(chunk));
		test(mm_io_read_ready(p->io));
		test(mm_io_read(p->io, chunk, sizeof(chunk)) == sizeof(chunk));
		test(memcmp(chunk, sent[i], sizeof(chunk)) == 0);
		/* A readiness-driven reader must be able to arm the next RECV. */
		test(mm_io_read_ready(p->io));
		expect_blocked(p->io);
		test(!mm_io_read_ready(p->io));
	}
	submit(p, 1);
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
	submit(p, 1);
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
	test(io_uring_sq_ready(&p->ring) == 0);
	test(mm_io_close(p->io) == 0);
	mm_io_free(p->io);
	test(close(p->writer) == 0);
}

static void test_socket_bio(void *arg)
{
	(void)arg;
	struct peer p;
	errno = -io_uring_queue_init(RING_SIZE, &p.ring, 0);
	test(errno == 0);
	mm_bio_uring_init(&p.owner, &p.ring);
	test_timeout(&p);
	test_close(&p, RECV_DEFERRED);
	test_close(&p, RECV_PREPARED);
	test_close(&p, RECV_SUBMITTED);
	test_rejected_cancel(&p);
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

void machinarium_test_uring_socket_bio(void)
{
	test(machinarium_init() == 0);
	int64_t id = machine_create("uring", test_socket_bio, NULL);
	test(id >= 0);
	test(machine_wait(id) == 0);
	machinarium_free();
}
