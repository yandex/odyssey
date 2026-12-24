#include <machinarium/machinarium.h>
#include <machinarium/io.h>
#include <machinarium/bio.h>
#include <machinarium/socket.h>
#include <machinarium/tls.h>
#include <machinarium/memory.h>
#include <tests/odyssey_test.h>

static void server_handshake(void *arg)
{
	mm_io_t *io = arg;
	test(mm_tls_handshake(io, 5000) == 0);
}

static void test_uri_san(void *arg)
{
	(void)arg;

	char *uri;
	mm_io_t *plain = mm_io_create();
	test(plain != NULL);
	uri = NULL;
	test(mm_io_get_uri_san(plain, &uri) == -1);
	mm_io_free(plain);

	struct {
		const char *cert;
		const char *ca;
		const char *uri;
		const char *error;
	} cases[] = {
		{ "./machinarium/client-spiffe.crt",
		  "./machinarium/ca-spiffe.crt",
		  "spiffe://odyssey-test/ns/test/sa/spiffe", NULL },
		{ "./machinarium/client-2uri.crt",
		  "./machinarium/ca-spiffe.crt", NULL,
		  "TLS certificate has more than one URI SAN" },
		{ "./machinarium/client-uri-dns.crt",
		  "./machinarium/ca-spiffe.crt",
		  "spiffe://odyssey-test/ns/test/sa/spiffe", NULL },
		{ "./machinarium/client-nosan.crt",
		  "./machinarium/ca-spiffe.crt", NULL,
		  "TLS certificate has no URI SAN" },
		{ "./machinarium/client.crt", "./machinarium/ca.crt", NULL,
		  "TLS certificate has no URI SAN" },
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		char *cert = (char *)cases[i].cert;
		char *ca = (char *)cases[i].ca;
		machine_tls_t *server_tls = machine_tls_create();
		machine_tls_t *client_tls = machine_tls_create();
		test(server_tls != NULL);
		test(client_tls != NULL);
		test(machine_tls_set_verify(server_tls, "peer_strict") == 0);
		test(machine_tls_set_ca_file(server_tls, ca) == 0);
		test(machine_tls_set_cert_file(
			     server_tls, "./machinarium/server.crt") == 0);
		test(machine_tls_set_key_file(server_tls,
					      "./machinarium/server.key") == 0);
		test(machine_tls_set_verify(client_tls, "none") == 0);
		test(machine_tls_set_ca_file(client_tls,
					     "./machinarium/ca.crt") == 0);
		test(machine_tls_set_cert_file(client_tls, cert) == 0);
		test(machine_tls_set_key_file(client_tls,
					      "./machinarium/client.key") == 0);

		int fds[2];
		test(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
		mm_io_t *server = mm_io_create();
		mm_io_t *client = mm_io_create();
		test(server != NULL);
		test(client != NULL);

		server->is_unix_socket = 1;
		client->is_unix_socket = 1;
		test(mm_io_socket_set(server, fds[0]) == 0);
		test(mm_io_socket_set(client, fds[1]) == 0);
		test(mm_socket_set_nonblock(fds[0], 1) == 0);
		test(mm_socket_set_nonblock(fds[1], 1) == 0);
		test(mm_io_attach(server) == 0);
		test(mm_io_attach(client) == 0);
		/* the test drives mm_tls_handshake directly, bypassing
		 * mm_io_set_tls, so install the TLS layer manually */
		mm_bio_init(&server->bio_slots[MM_BIO_TLS], &mm_bio_tls_methods,
			    server, NULL);
		mm_bio_push(&server->bio, &server->bio_slots[MM_BIO_TLS]);
		mm_bio_init(&client->bio_slots[MM_BIO_TLS], &mm_bio_tls_methods,
			    client, NULL);
		mm_bio_push(&client->bio, &client->bio_slots[MM_BIO_TLS]);
		server->accepted = 1;
		server->connected = 1;
		client->connected = 1;
		server->tls = (mm_tls_t *)server_tls;
		client->tls = (mm_tls_t *)client_tls;

		int id = machine_coroutine_create(server_handshake, server);
		test(id != -1);
		test(mm_tls_handshake(client, 5000) == 0);
		test(machine_join(id) == 0);

		uri = NULL;
		test(mm_io_verify(server, "wrong.example.com") == -1);
		test(server->tls_error == 1);

		uri = NULL;
		int rc = mm_io_get_uri_san(server, &uri);
		if (cases[i].uri != NULL) {
			test(rc == 0);
			test(uri != NULL);
			test(strcmp(uri, cases[i].uri) == 0);
			mm_free(uri);
		} else {
			test(rc == -1);
			test(uri == NULL);
			test(server->tls_error == 1);
			test(strstr(mm_io_error(server), cases[i].error) !=
			     NULL);
		}

		test(mm_io_close(client) == 0);
		test(mm_io_close(server) == 0);
		mm_io_free(client);
		mm_io_free(server);
		machine_tls_free(client_tls);
		machine_tls_free(server_tls);
	}
}

void machinarium_test_tls_uri_san(void)
{
	test(machinarium_init() == 0);
	int id = machine_create("test", test_uri_san, NULL);
	test(id != -1);
	test(machine_wait(id) == 0);
	machinarium_free();
}
