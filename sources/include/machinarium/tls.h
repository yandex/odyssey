#pragma once

/*
 * machinarium.
 *
 * cooperative multitasking engine.
 */

#include <stddef.h>
#include <stdint.h>

#include <openssl/ssl.h>

#include <machinarium/machinarium.h>

#include <machinarium/io.h>

int mm_tls_engine_init(void);
void mm_tls_engine_free(void);

int mm_tls_is_active(mm_io_t *io);
void mm_tls_init(mm_io_t *);
void mm_tls_free(mm_io_t *);
void mm_tls_error_reset(mm_io_t *);
int mm_tls_handshake(mm_io_t *, uint32_t);
int mm_tls_shutdown(mm_io_t *, uint32_t);
int mm_tls_write(mm_io_t *, const char *, int);
int mm_tls_writev(mm_io_t *, const struct iovec *, int);
int mm_tls_read_pending(mm_io_t *);
int mm_tls_read(mm_io_t *, char *, int);
int mm_tls_verify_common_name(mm_io_t *, char *);
int mm_tls_get_uri_san(mm_io_t *, char **uri);
SSL_CTX *mm_tls_get_context(mm_io_t *io, int is_client);
void mm_tls_ctx_free(struct mm_tls_ctx *);

int mm_tls_get_cert_hash(mm_io_t *io,
			 unsigned char (*cert_hash)[MM_CERT_HASH_LEN],
			 unsigned int *len);
