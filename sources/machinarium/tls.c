
/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <openssl/crypto.h>
#include <openssl/engine.h>
#include <openssl/conf.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>

#include <machinarium/machinarium.h>
#include <machinarium/tls.h>
#include <machinarium/mm.h>
#include <machinarium/memory.h>
#include <machinarium/io.h>
#include <machinarium/bio.h>
#include <machinarium/iov.h>
#include <machinarium/machine.h>
#include <machinarium/util.h>

#ifdef OD_ENABLE_SSL_KEYLOG
#include <fcntl.h>
#include <unistd.h>
#endif

/* OpenSSL before 1.1 exposes BIO fields directly. */
#if !USE_BORINGSSL && (OPENSSL_VERSION_NUMBER < 0x10100000L)
#define BIO_get_data(bio) ((bio)->ptr)
#define BIO_set_data(bio, data) ((bio)->ptr = (data))
#define BIO_set_init(bio, value) ((bio)->init = (value))
#define ASN1_STRING_get0_data(s) ASN1_STRING_data((ASN1_STRING *)(s))
#endif

static int mm_tls_bio_read(BIO *bio, char *buf, int size)
{
	mm_bio_t *transport = BIO_get_data(bio);
	BIO_clear_retry_flags(bio);
	if (size == 0) {
		return 0;
	}
	int rc = mm_bio_read(transport, buf, size);
	transport->io->tls_read_eof = rc == 0;
	errno = rc < 0 ? mm_errno_get() : 0;
	if (rc < 0 && machine_errno_retryable(errno)) {
		BIO_set_retry_read(bio);
	}
	return rc;
}

static int mm_tls_bio_write(BIO *bio, const char *buf, int size)
{
	mm_bio_t *transport = BIO_get_data(bio);
	BIO_clear_retry_flags(bio);
	int rc = mm_bio_write(transport, buf, size, NULL);
	errno = rc < 0 ? mm_errno_get() : 0;
	if (rc < 0 && machine_errno_retryable(errno)) {
		BIO_set_retry_write(bio);
	}
	return rc;
}

static long mm_tls_bio_ctrl(BIO *bio, int cmd, long num, void *ptr)
{
	(void)num;
	(void)ptr;
	switch (cmd) {
	case BIO_CTRL_FLUSH:
		/* The socket transport holds no buffered ciphertext. */
		return 1;
	case BIO_CTRL_EOF: {
		mm_bio_t *transport = BIO_get_data(bio);
		return transport->io->tls_read_eof;
	}
	default:
		return 0;
	}
}

#if !USE_BORINGSSL && (OPENSSL_VERSION_NUMBER < 0x10100000L)

static BIO_METHOD mm_tls_bio_legacy = {
	.type = BIO_TYPE_NONE,
	.name = "Machinarium transport",
	.bread = mm_tls_bio_read,
	.bwrite = mm_tls_bio_write,
	.ctrl = mm_tls_bio_ctrl,
};
static BIO_METHOD *mm_tls_bio_method = &mm_tls_bio_legacy;

static pthread_mutex_t *mm_tls_locks = NULL;

static void mm_tls_lock_thread_id(CRYPTO_THREADID *tid)
{
	CRYPTO_THREADID_set_numeric(tid, (unsigned long)pthread_self());
}

static void mm_tls_lock_callback(int mode, int type, const char *file, int line)
{
	(void)file;
	(void)line;
	if (mode & CRYPTO_LOCK) {
		pthread_mutex_lock(&mm_tls_locks[type]);
	} else {
		pthread_mutex_unlock(&mm_tls_locks[type]);
	}
}

static void mm_tls_lock_init(void)
{
	int size = CRYPTO_num_locks() * sizeof(pthread_mutex_t);
	mm_tls_locks = OPENSSL_malloc(size);
	if (mm_tls_locks == NULL) {
		abort();
		return;
	}
	int i = 0;
	for (; i < CRYPTO_num_locks(); i++) {
		pthread_mutex_init(&mm_tls_locks[i], NULL);
	}
	CRYPTO_THREADID_set_callback(mm_tls_lock_thread_id);
	CRYPTO_set_locking_callback(mm_tls_lock_callback);
}

static void mm_tls_lock_free(void)
{
	CRYPTO_set_locking_callback(NULL);
	int i = 0;
	for (; i < CRYPTO_num_locks(); i++) {
		pthread_mutex_destroy(&mm_tls_locks[i]);
	}
	OPENSSL_free(mm_tls_locks);
}

#else

static BIO_METHOD *mm_tls_bio_method;

#endif

int mm_tls_engine_init(void)
{
#ifdef MM_MEM_PROF
	CRYPTO_set_mem_functions(mm_malloc_crypto, mm_realloc_crypto,
				 mm_free_crypto);
#endif
	SSL_library_init();
	SSL_load_error_strings();
#if !USE_BORINGSSL && (OPENSSL_VERSION_NUMBER < 0x10100000L)
	mm_tls_lock_init();
#else
	mm_tls_bio_method =
		BIO_meth_new(BIO_TYPE_NONE, "Machinarium transport");
	if (!mm_tls_bio_method ||
	    !BIO_meth_set_read(mm_tls_bio_method, mm_tls_bio_read) ||
	    !BIO_meth_set_write(mm_tls_bio_method, mm_tls_bio_write) ||
	    !BIO_meth_set_ctrl(mm_tls_bio_method, mm_tls_bio_ctrl)) {
		return -1;
	}
#endif
	return 0;
}

void mm_tls_engine_free(void)
{
#if !USE_BORINGSSL && (OPENSSL_VERSION_NUMBER < 0x10100000L)
	mm_tls_lock_free();
	ERR_remove_state(getpid());
#else
	BIO_meth_free(mm_tls_bio_method);
	mm_tls_bio_method = NULL;
#endif
	/*
	SSL_COMP_free_compression_methods();
	*/
	/*FIPS_mode_set(0);*/
#if !USE_BORINGSSL
	ENGINE_cleanup();

#ifndef OPENSSL_IS_AWSLC
	CONF_modules_unload(1);
#endif

#endif /* !USE_BORINGSSL */

#ifndef OPENSSL_IS_AWSLC
	EVP_cleanup();
	CRYPTO_cleanup_all_ex_data();
#endif
	ERR_free_strings();
}

void mm_tls_init(mm_io_t *io)
{
	(void)io;
}

void mm_tls_free(mm_io_t *io)
{
	if (io->tls_ssl) {
		SSL_free(io->tls_ssl);
	}
}

void mm_tls_error_reset(mm_io_t *io)
{
	mm_errno_set(0);
	io->tls_error = 0;
	io->tls_error_msg[0] = 0;
}

static inline char *mm_tls_strerror(int error)
{
	switch (error) {
	case SSL_ERROR_NONE:
		return "SSL_ERROR_NONE";
	case SSL_ERROR_SSL:
		return "SSL_ERROR_SSL";
	case SSL_ERROR_WANT_CONNECT:
		return "SSL_ERROR_CONNECT";
	case SSL_ERROR_WANT_ACCEPT:
		return "SSL_ERROR_ACCEPT";
	case SSL_ERROR_WANT_READ:
		return "SSL_ERROR_WANT_READ";
	case SSL_ERROR_WANT_WRITE:
		return "SSL_ERROR_WANT_WRITE";
	case SSL_ERROR_WANT_X509_LOOKUP:
		return "SSL_ERROR_WANT_X509_LOOKUP";
	case SSL_ERROR_SYSCALL:
		return "SSL_ERROR_SYSCALL";
	case SSL_ERROR_ZERO_RETURN:
		return "SSL_ERROR_ZERO_RETURN";
	}
	return "SSL_ERROR unknown";
}

static inline void mm_tls_error(mm_io_t *io, char *fmt, ...)
{
	unsigned int error_peek;
	error_peek = ERR_get_error();

	/* error message */
	va_list args;
	va_start(args, fmt);
	int len = 0;
	len = mm_vsnprintf(io->tls_error_msg, sizeof(io->tls_error_msg), fmt,
			   args);
	va_end(args);
	if (error_peek > 0) {
		len += mm_snprintf(io->tls_error_msg + len,
				   sizeof(io->tls_error_msg) - len, ": %s",
				   ERR_error_string(error_peek, NULL));
	}
	io->tls_error = 1;

	if (errno == 0) {
		errno = EIO;
	}
}

static inline void mm_tls_io_error(mm_io_t *io, int ssl_rc, char *fmt, ...)
{
	/*
	 * Use OpenSSL error description or strerror if needed
	 * See https://docs.openssl.org/master/man3/SSL_get_error/#return-values
	 */

	unsigned int error;
	error = SSL_get_error(io->tls_ssl, ssl_rc);
	unsigned int error_peek;
	char *error_str;
	error_str = "unknown error";
	error_peek = ERR_get_error();
	if (error_peek > 0) {
		error_str = ERR_error_string(error_peek, NULL);
	} else if (ssl_rc == 0) {
		error_str = "unexpected EOF (connection reset)";
	} else if (ssl_rc < 0) {
		int errno_ = mm_errno_get();
		if (errno_ != 0) {
			error_str = strerror(errno_);
		} else {
			error_str =
				"no bio underlying error (client closed the connection?)";
		}
	}

	/* error message */
	va_list args;
	va_start(args, fmt);
	int len = 0;
	len = mm_vsnprintf(io->tls_error_msg, sizeof(io->tls_error_msg), fmt,
			   args);
	va_end(args);
	len += mm_snprintf(io->tls_error_msg + len,
			   sizeof(io->tls_error_msg) - len, ": %s: %s",
			   mm_tls_strerror(error), error_str);
	io->tls_error = 1;

	if (errno == 0) {
		errno = EIO;
	}
}

#ifdef OD_ENABLE_SSL_KEYLOG
static void keylog_cb(const SSL *ssl, const char *line)
{
	(void)ssl;

	static FILE *file = NULL;
	static int failed = 0;
	static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;

	pthread_mutex_lock(&mu);

	if (failed) {
		goto to_return;
	}

	if (file == NULL) {
		const char *path = getenv("SSLKEYLOGFILE");
		if (path == NULL || path[0] == '\0') {
			failed = 1;
			goto to_return;
		}

		int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (fd == -1) {
			failed = 1;
			goto to_return;
		}

		file = fdopen(fd, "a");

		file = fopen(path, "a");
		if (file == NULL) {
			failed = 1;
			goto to_return;
		}
	}

	fprintf(file, "%s\n", line);
	fflush(file);

to_return:
	pthread_mutex_unlock(&mu);
}
#endif /* OD_ENABLE_SSL_KEYLOG */

static atomic_uint_fast64_t mm_tls_cache_epoch = 0;

void machine_tls_cache_invalidate(void)
{
	atomic_fetch_add_explicit(&mm_tls_cache_epoch, 1, memory_order_relaxed);
}

void mm_tls_ctx_free(mm_tls_ctx_t *ctx_container)
{
	if (ctx_container->protocols) {
		mm_free(ctx_container->protocols);
	}
	if (ctx_container->cert_file) {
		mm_free(ctx_container->cert_file);
	}
	if (ctx_container->key_file) {
		mm_free(ctx_container->key_file);
	}
	if (ctx_container->ca_file) {
		mm_free(ctx_container->ca_file);
	}
	if (ctx_container->ca_path) {
		mm_free(ctx_container->ca_path);
	}
	if (ctx_container->tls_ctx) {
		SSL_CTX_free(ctx_container->tls_ctx);
	}
	mm_free(ctx_container);
}

static inline int mm_tls_str_match(const char *a, const char *b)
{
	if (a == NULL || b == NULL) {
		return a == b;
	}
	return strcmp(a, b) == 0;
}

static inline int mm_tls_opts_match(const mm_tls_ctx_t *entry,
				    const mm_tls_t *tls)
{
	return entry->verify == tls->verify &&
	       mm_tls_str_match(entry->protocols, tls->protocols) &&
	       mm_tls_str_match(entry->cert_file, tls->cert_file) &&
	       mm_tls_str_match(entry->key_file, tls->key_file) &&
	       mm_tls_str_match(entry->ca_file, tls->ca_file) &&
	       mm_tls_str_match(entry->ca_path, tls->ca_path);
}

SSL_CTX *mm_tls_get_context(mm_io_t *io, int is_client)
{
	mm_tls_ctx_t **ctx_list;
	if (is_client) {
		ctx_list = &mm_self->client_tls_ctx;
	} else {
		ctx_list = &mm_self->server_tls_ctx;
	}

	uint64_t epoch =
		atomic_load_explicit(&mm_tls_cache_epoch, memory_order_relaxed);

	mm_tls_ctx_t *prev = NULL;
	mm_tls_ctx_t *it = *ctx_list;
	while (it != NULL) {
		mm_tls_ctx_t *next = it->next;

		if (it->epoch != epoch) {
			if (prev) {
				prev->next = next;
			} else {
				*ctx_list = next;
			}
			mm_tls_ctx_free(it);
			it = next;
			continue;
		}

		if (mm_tls_opts_match(it, io->tls)) {
			return it->tls_ctx;
		}

		prev = it;
		it = next;
	}
	/* Cached context not found - we must create ctx */

	SSL_CTX *ctx;
	const SSL_METHOD *ssl_method = NULL;
	if (is_client) {
		ssl_method = SSLv23_client_method();
	} else {
		ssl_method = SSLv23_server_method();
	}
	ctx = SSL_CTX_new(ssl_method);
	if (ctx == NULL) {
		return NULL;
	}

#ifdef OD_ENABLE_SSL_KEYLOG
	SSL_CTX_set_keylog_callback(ctx, keylog_cb);
#endif

	SSL_CTX_set_options(ctx, SSL_OP_NO_SSLv2);
	SSL_CTX_set_options(ctx, SSL_OP_NO_SSLv3);

	SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE);
	SSL_CTX_set_mode(ctx, SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
	SSL_CTX_set_mode(ctx, SSL_MODE_RELEASE_BUFFERS);

	/* verify mode */
	int verify = 0;
	switch (io->tls->verify) {
	case MM_TLS_NONE:
		verify = SSL_VERIFY_NONE;
		break;
	case MM_TLS_PEER:
		verify = SSL_VERIFY_PEER;
		break;
	case MM_TLS_PEER_STRICT:
		verify = SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT;
		break;
	}
	SSL_CTX_set_verify(ctx, verify, NULL);
	SSL_CTX_set_verify_depth(ctx, 6);

	/* cert file */
	int rc;
	if (io->tls->cert_file) {
		rc = SSL_CTX_use_certificate_chain_file(ctx,
							io->tls->cert_file);
		if (!rc) {
			mm_tls_error(io,
				     "SSL_CTX_use_certificate_chain_file()");
			goto error;
		}
	}
	/* key file */
	if (io->tls->key_file) {
		rc = SSL_CTX_use_PrivateKey_file(ctx, io->tls->key_file,
						 SSL_FILETYPE_PEM);
		if (rc != 1) {
			mm_tls_error(io, "SSL_CTX_use_PrivateKey_file()");
			goto error;
		}
	}
	if (io->tls->cert_file && io->tls->key_file) {
		rc = SSL_CTX_check_private_key(ctx);
		if (rc != 1) {
			mm_tls_error(io, "SSL_CTX_check_private_key()");
			goto error;
		}
	}

	/* ca file and ca_path */
	if (io->tls->ca_file || io->tls->ca_path) {
		rc = SSL_CTX_load_verify_locations(ctx, io->tls->ca_file,
						   io->tls->ca_path);
		if (rc != 1) {
			mm_tls_error(io, "SSL_CTX_load_verify_locations()");
			goto error;
		}
	}

	/* ocsp */

	/* set ciphers */
	const char cipher_list[] = "ALL:!aNULL:!eNULL";
	rc = SSL_CTX_set_cipher_list(ctx, cipher_list);
	if (rc != 1) {
		mm_tls_error(io, "SSL_CTX_set_cipher_list()");
		goto error;
	}
	if (!is_client) {
		unsigned char sid[SSL_MAX_SSL_SESSION_ID_LENGTH];
		if (!RAND_bytes(sid, sizeof(sid))) {
			mm_tls_error(io, "failed to generate session id");
			goto error;
		}
		if (!SSL_CTX_set_session_id_context(ctx, sid, sizeof(sid))) {
			mm_tls_error(io, "failed to set session id context");
			goto error;
		}

		SSL_CTX_set_options(ctx, SSL_OP_CIPHER_SERVER_PREFERENCE);
	}

	/*
	 * Place new ctx on top of the cache, keyed by TLS options
	 * content. The originating mm_tls_t object may be freed with
	 * its connection, the copies below keep the cache valid.
	 */
	mm_tls_ctx_t *ctx_container = mm_malloc(sizeof(*ctx_container));
	if (ctx_container == NULL) {
		goto error;
	}
	memset(ctx_container, 0, sizeof(*ctx_container));
	ctx_container->verify = io->tls->verify;
	ctx_container->epoch = epoch;
	ctx_container->tls_ctx = ctx;

	int dup_rc = 0;
	if (io->tls->protocols) {
		ctx_container->protocols = mm_strdup(io->tls->protocols);
		dup_rc = ctx_container->protocols == NULL;
	}
	if (!dup_rc && io->tls->cert_file) {
		ctx_container->cert_file = mm_strdup(io->tls->cert_file);
		dup_rc = ctx_container->cert_file == NULL;
	}
	if (!dup_rc && io->tls->key_file) {
		ctx_container->key_file = mm_strdup(io->tls->key_file);
		dup_rc = ctx_container->key_file == NULL;
	}
	if (!dup_rc && io->tls->ca_file) {
		ctx_container->ca_file = mm_strdup(io->tls->ca_file);
		dup_rc = ctx_container->ca_file == NULL;
	}
	if (!dup_rc && io->tls->ca_path) {
		ctx_container->ca_path = mm_strdup(io->tls->ca_path);
		dup_rc = ctx_container->ca_path == NULL;
	}
	if (dup_rc) {
		mm_errno_set(ENOMEM);
		mm_tls_ctx_free(ctx_container);
		return NULL;
	}

	ctx_container->next = *ctx_list;
	*ctx_list = ctx_container;

	return ctx;
error:
	if (ctx) {
		SSL_CTX_free(ctx);
	}
	return NULL;
}

static int mm_tls_prepare(mm_io_t *io, int is_client)
{
	SSL *ssl = NULL;
	int rc;

	SSL_CTX *ctx = mm_tls_get_context(io, is_client);
	if (ctx == NULL) {
		goto error;
	}

	ssl = SSL_new(ctx);
	if (ssl == NULL) {
		mm_tls_error(io, "SSL_new()");
		goto error;
	}

	/* set server name */
	if (io->tls->server) {
		rc = SSL_set_tlsext_host_name(ssl, io->tls->server);
		if (rc != 1) {
			mm_tls_error(io, "SSL_set_tlsext_host_name()");
			goto error;
		}
	}

	/* SSL owns one shared BIO. It borrows the layer immediately below TLS;
	 * the Machinarium IO retains ownership of the socket. */
	BIO *bio = BIO_new(mm_tls_bio_method);
	if (bio == NULL) {
		mm_errno_set(ENOMEM);
		goto error;
	}
	BIO_set_data(bio, io->bio_slots[MM_BIO_TLS].next);
	BIO_set_init(bio, 1);
	SSL_set_bio(ssl, bio, bio);

	io->tls_ssl = ssl;
	return 0;
error:
	if (ssl) {
		SSL_free(ssl);
	}
	return -1;
}

static inline int mm_tls_verify_name(char *cert_name, const char *name)
{
	const char *cert_domain, *domain, *next_dot;
	if (strcasecmp(cert_name, name) == 0) {
		return 0;
	}

	/* wildcard match */
	if (cert_name[0] != '*') {
		return -1;
	}

	/*
	 * valid wildcards:
	 * - "*.domain.tld"
	 * - "*.sub.domain.tld"
	 * - etc.
	 * reject "*.tld".
	 * no attempt to prevent the use of eg. "*.co.uk".
	 */
	cert_domain = &cert_name[1];
	/* disallow "*"  */
	if (cert_domain[0] == '\0') {
		return -1;
	}
	/* disallow "*foo" */
	if (cert_domain[0] != '.') {
		return -1;
	}
	/* disallow "*.." */
	if (cert_domain[1] == '.') {
		return -1;
	}

	next_dot = strchr(&cert_domain[1], '.');
	/* disallow "*.bar" */
	if (next_dot == NULL) {
		return -1;
	}
	/* disallow "*.bar.." */
	if (next_dot[1] == '.') {
		return -1;
	}

	domain = strchr(name, '.');
	/* no wildcard match against a name with no host part. */
	if (name[0] == '.') {
		return -1;
	}
	/* no wildcard match against a name with no domain part. */
	if (domain == NULL || strlen(domain) == 1) {
		return -1;
	}

	if (strcasecmp(cert_domain, domain) == 0) {
		return 0;
	}

	return -1;
}

int mm_tls_verify_common_name(mm_io_t *io, char *name)
{
	X509 *cert = NULL;
#if !USE_BORINGSSL && (OPENSSL_VERSION_NUMBER >= 0x40000000)
	const X509_NAME *subject_name = NULL;
#else
	X509_NAME *subject_name = NULL;
#endif
	const X509_NAME_ENTRY *entry = NULL;
	const ASN1_STRING *cn_asn1 = NULL;
	unsigned char *common_name = NULL;
	int common_name_len = 0;
	int idx;

	cert = SSL_get_peer_certificate(io->tls_ssl);
	if (cert == NULL) {
		mm_tls_error(io, "SSL_get_peer_certificate()");
		return -1;
	}
	subject_name = X509_get_subject_name(cert);
	if (subject_name == NULL) {
		mm_tls_error(io, "X509_get_subject_name()");
		goto error;
	}
	idx = X509_NAME_get_index_by_NID(subject_name, NID_commonName, -1);
	if (idx < 0) {
		mm_tls_error(io, "X509_NAME_get_index_by_NID()");
		goto error;
	}
	entry = X509_NAME_get_entry(subject_name, idx);
	if (entry == NULL) {
		mm_tls_error(io, "X509_NAME_get_entry()");
		goto error;
	}
	cn_asn1 = X509_NAME_ENTRY_get_data(entry);
	if (cn_asn1 == NULL) {
		mm_tls_error(io, "X509_NAME_ENTRY_get_data()");
		goto error;
	}
	common_name_len = ASN1_STRING_to_UTF8(&common_name, cn_asn1);
	if (common_name_len < 0 || common_name == NULL) {
		mm_tls_error(io, "ASN1_STRING_to_UTF8()");
		goto error;
	}
	/* validate name */
	if (common_name_len != (int)strlen((char *)common_name)) {
		mm_tls_error(
			io,
			"NUL byte in Common Name field, probably a malicious "
			"server certificate");
		goto error;
	}
	if (mm_tls_verify_name((char *)common_name, name) == -1) {
		mm_tls_error(io, "bad common name: %s (expected %s)",
			     common_name, name);
		goto error;
	}
	X509_free(cert);
	OPENSSL_free(common_name);
	return 0;

error:
	X509_free(cert);
	if (common_name) {
		OPENSSL_free(common_name);
	}
	return -1;
}

int mm_tls_get_uri_san(mm_io_t *io, char **uri)
{
	X509 *cert = NULL;
	GENERAL_NAMES *names = NULL;
	GENERAL_NAME *name = NULL;
	const ASN1_STRING *uri_san = NULL;
	const unsigned char *uri_data = NULL;
	char *copy = NULL;
	int uri_len = 0;
	int uri_count = 0;
	int uri_idx = -1;
	int i;

	mm_tls_error_reset(io);

	*uri = NULL;

	cert = SSL_get_peer_certificate(io->tls_ssl);
	if (cert == NULL) {
		mm_tls_error(io, "SSL_get_peer_certificate()");
		return -1;
	}
	names = X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
	if (names == NULL) {
		mm_tls_error(io, "TLS certificate has no URI SAN");
		goto error;
	}
	for (i = 0; i < sk_GENERAL_NAME_num(names); i++) {
		name = sk_GENERAL_NAME_value(names, i);
		if (name->type != GEN_URI) {
			continue;
		}
		uri_count++;
		uri_idx = i;
	}
	if (uri_count == 0) {
		mm_tls_error(io, "TLS certificate has no URI SAN");
		goto error;
	}
	if (uri_count > 1) {
		mm_tls_error(io, "TLS certificate has more than one URI SAN");
		goto error;
	}
	name = sk_GENERAL_NAME_value(names, uri_idx);
	uri_san = name->d.uniformResourceIdentifier;
	uri_len = ASN1_STRING_length(uri_san);
	uri_data = ASN1_STRING_get0_data(uri_san);
	if (uri_data == NULL || uri_len < 0) {
		mm_tls_error(io, "ASN1_STRING_get0_data()");
		goto error;
	}
	if (memchr(uri_data, '\0', (size_t)uri_len) != NULL) {
		mm_tls_error(io, "NUL byte in URI SAN, probably a malicious "
				 "peer certificate");
		goto error;
	}
	copy = mm_malloc((size_t)uri_len + 1);
	if (copy == NULL) {
		mm_tls_error(io, "mm_malloc()");
		goto error;
	}
	memcpy(copy, uri_data, (size_t)uri_len);
	copy[uri_len] = 0;

	GENERAL_NAMES_free(names);
	X509_free(cert);

	*uri = copy;
	return 0;

error:
	if (names) {
		GENERAL_NAMES_free(names);
	}
	X509_free(cert);
	if (copy) {
		mm_free(copy);
	}
	return -1;
}

int mm_tls_handshake(mm_io_t *io, uint32_t timeout)
{
	mm_tls_error_reset(io);

	int is_client = !io->accepted;
	int rc;
	rc = mm_tls_prepare(io, is_client);
	if (rc == -1) {
		return -1;
	}

	mm_io_set_deadline(io, timeout);
	while (1) {
		if (io->accepted) {
			rc = SSL_accept(io->tls_ssl);
		} else {
			rc = SSL_connect(io->tls_ssl);
		}

		if (rc > 0) {
			/* success */
			break;
		}

		int error = SSL_get_error(io->tls_ssl, rc);
		if (error == SSL_ERROR_WANT_READ ||
		    error == SSL_ERROR_WANT_WRITE) {
			rc = mm_io_wait_deadline(io);
			if (rc == -1) {
				return -1;
			}
			continue;
		}

		if (is_client) {
			mm_tls_io_error(io, rc, "SSL_connect()");
		} else {
			mm_tls_io_error(io, rc, "SSL_accept()");
		}
		return -1;
	}

	if (is_client) {
		if (io->tls->server) {
			rc = mm_tls_verify_common_name(io, io->tls->server);
			if (rc == -1) {
				return -1;
			}
		}

		long verify_result = SSL_get_verify_result(io->tls_ssl);
		if (verify_result != X509_V_OK) {
			mm_tls_error(
				io, "SSL_get_verify_result(): %ld (%s)",
				verify_result,
				X509_verify_cert_error_string(verify_result));
			return -1;
		}
	}
	return 0;
}

int mm_tls_shutdown(mm_io_t *io, uint32_t timeout)
{
	if (io->tls_ssl == NULL) {
		return 0;
	}
	mm_tls_error_reset(io);
	mm_io_set_deadline(io, timeout);
	for (;;) {
		ERR_clear_error();
		int rc = SSL_shutdown(io->tls_ssl);
		/* Zero means close_notify was sent. Do not wait for the peer's reply. */
		if (rc >= 0) {
			return 0;
		}
		int error = SSL_get_error(io->tls_ssl, rc);
		if (error == SSL_ERROR_WANT_READ ||
		    error == SSL_ERROR_WANT_WRITE) {
			if (mm_io_wait_deadline(io) == -1) {
				return -1;
			}
			continue;
		}
		mm_tls_io_error(io, rc, "SSL_shutdown()");
		return -1;
	}
}

int mm_tls_write(mm_io_t *io, const char *buf, int size)
{
	mm_tls_error_reset(io);

	io->want = 0;

	int rc;
	rc = SSL_write(io->tls_ssl, buf, size);
	if (rc > 0) {
		return rc;
	}
	int error = SSL_get_error(io->tls_ssl, rc);
	if (error == SSL_ERROR_WANT_READ) {
		io->want |= MM_IO_WANT_READ;
		errno = EAGAIN;
		return -1;
	}
	if (error == SSL_ERROR_WANT_WRITE) {
		io->want |= MM_IO_WANT_WRITE;
		errno = EAGAIN;
		return -1;
	}

	mm_tls_io_error(io, rc, "SSL_write()");
	return -1;
}

int mm_tls_writev(mm_io_t *io, const struct iovec *iov, int n)
{
	/*
	 * https://docs.openssl.org/1.1.1/man3/SSL_write/#notes
	 *
	 * odyssey uses SSL_MODE_ENABLE_PARTIAL_WRITE, to be sure
	 * no tls write will block the worker thread for long time
	 * 
	 * in case of attemting write large packet, extra malloc
	 * for buffer and bytes copies will be performed, so we
	 * must truncate the write size up to maximum partial block
	 * write size, which is 16KB according to OpenSSL docs
	 */
#define OPENSSL_MAX_PARTIAL_BLOCK_SIZE (16 * 1024)

	mm_tls_error_reset(io);

	int size = mm_iov_size_of(iov, n);
	if (size > OPENSSL_MAX_PARTIAL_BLOCK_SIZE) {
		size = OPENSSL_MAX_PARTIAL_BLOCK_SIZE;
	}

	static MM_THREAD_LOCAL char buffer[OPENSSL_MAX_PARTIAL_BLOCK_SIZE];
	mm_iovncpy(buffer, iov, size, n);

	io->want = 0;

	int rc;
	rc = SSL_write(io->tls_ssl, buffer, size);
	if (rc > 0) {
		return rc;
	}
	int error = SSL_get_error(io->tls_ssl, rc);
	if (error == SSL_ERROR_WANT_READ) {
		io->want |= MM_IO_WANT_READ;
		errno = EAGAIN;
		return -1;
	}
	if (error == SSL_ERROR_WANT_WRITE) {
		io->want |= MM_IO_WANT_WRITE;
		errno = EAGAIN;
		return -1;
	}

	mm_tls_io_error(io, rc, "SSL_write()");
	return -1;
}

int mm_tls_get_cert_hash(mm_io_t *io,
			 unsigned char (*cert_hash)[MM_CERT_HASH_LEN],
			 unsigned int *len)
{
	mm_tls_error_reset(io);

	X509 *server_cert;
	const EVP_MD *algo_type = NULL; /* size for SHA-512 */
	int algo_nid;

	*len = 0;
	server_cert = SSL_get_certificate(io->tls_ssl);
	if (server_cert == NULL) {
		return -1;
	}

	/*
	 * Get the signature algorithm of the certificate to determine the hash
	 * algorithm to use for the result.
	 */
	if (!OBJ_find_sigid_algs(X509_get_signature_nid(server_cert), &algo_nid,
				 NULL)) {
		mm_tls_error(io, "OBJ_find_sigid_algs(X509_get_signature_nid)");
		/*
		elog(ERROR, "could not determine server certificate signature algorithm");*/
		return -1;
	}

	/*
	 * The TLS server's certificate bytes need to be hashed with SHA-256 if
	 * its signature algorithm is MD5 or SHA-1 as per RFC 5929
	 * (https://tools.ietf.org/html/rfc5929#section-4.1).  If something else
	 * is used, the same hash as the signature algorithm is used.
	 */
	switch (algo_nid) {
	case NID_md5:
	case NID_sha1:
		algo_type = EVP_sha256();
		break;
	default:
		algo_type = EVP_get_digestbynid(algo_nid);
		if (algo_type == NULL) {
			mm_tls_error(io, "OBJ_nid2sn(algo_nid)");
			/*
				elog(ERROR, "could not find digest for NID %s",
					 OBJ_nid2sn(algo_nid));
					 */
			return -1;
		}

		break;
	}

	/* generate and save the certificate hash */
	if (!X509_digest(server_cert, algo_type, *cert_hash, len)) {
		mm_tls_error(io, "X509_digest()");
		/* 
		elog(ERROR, "could not generate server certificate hash"); */
		return -1;
	}
	return 0;
}

int mm_tls_read_pending(mm_io_t *io)
{
	return SSL_pending(io->tls_ssl);
}

int mm_tls_read(mm_io_t *io, char *buf, int size)
{
	mm_tls_error_reset(io);

	io->want = 0;

	int rc;
	rc = SSL_read(io->tls_ssl, buf, size);
	if (rc > 0) {
		return rc;
	}
	int error = SSL_get_error(io->tls_ssl, rc);
	if (error == SSL_ERROR_WANT_READ) {
		io->want |= MM_IO_WANT_READ;
		errno = EAGAIN;
		return -1;
	}
	if (error == SSL_ERROR_WANT_WRITE) {
		io->want |= MM_IO_WANT_WRITE;
		errno = EAGAIN;
		return -1;
	}

	if (error == SSL_ERROR_ZERO_RETURN) {
		return 0;
	}
	mm_tls_io_error(io, rc, "SSL_read()");
	return -1;
}
