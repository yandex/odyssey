
#include <machinarium/machinarium.h>
#include <machinarium/bio.h>
#include <tests/odyssey_test.h>

#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static mm_io_t *connected_client;
static int created_fd = -1;

static int client_create(int domain, int type, int protocol)
{
	created_fd = mm_socket_native.create(domain, type, protocol);
	return created_fd;
}

static int client_connect(mm_io_t *io, struct sockaddr *sa, uint32_t time_ms)
{
	test(io->fd == -1);
	connected_client = io;
	return mm_socket_native.connect(io, sa, time_ms);
}

static int client_close(mm_io_t *io)
{
	test(io == connected_client);
	test(io->fd >= 0);
	connected_client = NULL;
	return mm_socket_native.close(io);
}

static const mm_socket_ops_t client_ops = {
	.bio = &mm_bio_socket_methods,
	.create = client_create,
	.connect = client_connect,
	.close = client_close,
};

static void server(void *arg)
{
	(void)arg;
	mm_io_t *server = mm_io_create();
	test(server != NULL);

	struct sockaddr_in sa;
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = inet_addr("127.0.0.1");
	sa.sin_port = htons(7778);
	int rc;
	rc = mm_io_bind(server, (struct sockaddr *)&sa,
			MM_BINDWITH_SO_REUSEADDR);
	test(rc == 0);

	mm_io_t *client;
	rc = mm_io_accept(server, &client, 16, 1, UINT32_MAX);
	test(rc == 0);

	machine_msg_t *msg;
	msg = machine_msg_create(0);
	test(msg != NULL);
	char text[] = "hello world";
	rc = machine_msg_write(msg, text, sizeof(text));
	test(rc == 0);

	rc = mm_io_write_msg(client, msg, UINT32_MAX);
	test(rc == 0);

	rc = mm_io_close(client);
	test(rc == 0);
	mm_io_free(client);

	rc = mm_io_close(server);
	test(rc == 0);
	mm_io_free(server);
}

static void client(void *arg)
{
	(void)arg;
	mm_io_t *client = mm_io_create();
	test(client != NULL);
	client->socket_ops = &client_ops;

	struct sockaddr_in sa;
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = inet_addr("127.0.0.1");
	sa.sin_port = htons(7778);
	int rc;
	rc = mm_io_connect(client, (struct sockaddr *)&sa, UINT32_MAX);
	test(rc == 0);
	test(connected_client == client);
	test(client->fd == created_fd);

	machine_msg_t *msg;
	msg = mm_io_read_msg(client, 12, UINT32_MAX);
	test(msg != NULL);
	test(memcmp(machine_msg_data(msg), "hello world", 12) == 0);
	machine_msg_free(msg);

	msg = mm_io_read_msg(client, 1, UINT32_MAX);
	/* eof */
	test(msg == NULL);

	rc = mm_io_close(client);
	test(rc == 0);
	test(connected_client == NULL);
	test(client->fd == -1);
	mm_io_free(client);
}

static void test_cs(void *arg)
{
	(void)arg;
	int rc;
	rc = machine_coroutine_create(server, NULL);
	test(rc != -1);

	rc = machine_coroutine_create(client, NULL);
	test(rc != -1);
}

void machinarium_test_client_server0(void)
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
