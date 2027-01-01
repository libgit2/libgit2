/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "streams/networkframework.h"

#ifdef GIT_HTTPS_NETWORKFRAMEWORK

#include <dispatch/dispatch.h>
#include <Network/Network.h>
#include <Security/Security.h>
#include <CoreFoundation/CoreFoundation.h>

#include "common.h"
#include "git2/transport.h"
#include "streams/socket.h"

/* Used when there is no connect timeout; similar to the system default. */
#define NF_DEFAULT_CONNECT_TIMEOUT 75000

/* Use the same keepalive idle time as the socket stream, in seconds. */
#define NF_KEEPALIVE_IDLE 60

/*
 * The most data to send at once. A timeout applies to each write, so
 * this keeps a slow (but working) connection from timing out.
 */
#define NF_MAX_WRITE (128 * 1024)

extern int git_socket_stream__connect_timeout;
extern int git_socket_stream__timeout;

typedef struct {
	unsigned int is_set : 1;
	nw_error_domain_t domain;
	int code;
} nf_error;

typedef struct {
	/* Set only when the certificate was verified and is trusted. */
	int valid;
	CFDataRef der_data;
} nf_certificate;

/*
 * The state for an `nw_connection_t`. Callbacks can arrive after we have
 * stopped waiting for them (because of a timeout) and even after the
 * stream was freed, so this is reference counted, and each outstanding
 * callback has its own reference.
 *
 * A connection to a proxy has a "framer" at the top of its protocol stack.
 * TLS can only be added to a connection that is not yet "ready", so the
 * framer withholds that. We exchange plaintext with the proxy by reading
 * and writing through the framer. `git_networkframework_stream_wrap` then
 * puts TLS above the framer and lets the connection become ready.
 *
 * Network.framework does not tell a framer that the peer has closed the
 * connection until the connection is ready or is torn down. If a proxy hangs
 * up without responding, then we will not notice until the read times out or
 * the system resets the connection, which takes about a minute.
 */
typedef struct {
	/*
	 * Callbacks run on other threads even when libgit2 is built without
	 * thread support, where `git_atomic32` is not atomic. Use the
	 * compiler's atomic functions for this and `framer_started`.
	 */
	int refcount;

	nw_connection_t connection;
	dispatch_queue_t queue;

	/* The TLS certificate for the connection, and for the tunnel in it. */
	nf_certificate certificate;
	nf_certificate tunnel_certificate;

	/* These are only used by the caller's thread. */
	unsigned int started : 1,
	             closed : 1,
	             read_pending : 1;
	size_t read_offset;

	/* These are only used on the queue. */
	nw_framer_t framer;
	int framer_closed;
	int framer_read_pending;
	int connect_pending;

	/* This is only used by the framer's callbacks. */
	int framer_read_wanted;

	/* Set the first time that a framer starts. */
	int framer_started;

	/* Results; the semaphore is signaled after they have been set. */
	dispatch_semaphore_t connect_done;
	nf_error connect_error;

	dispatch_semaphore_t read_done;
	dispatch_data_t read_content;
	nf_error read_error;

	dispatch_semaphore_t write_done;
	nf_error write_error;
} nf_connection;

typedef struct {
	git_stream parent;
	nf_connection *conn;
	nf_certificate *certificate;
	git_cert_x509 cert_info;

	/* This is a connection to a proxy; use the framer. */
	unsigned int framed : 1,
	/* This is the TLS stream on top of a proxy connection. */
	             wrapped : 1;
	char *host;
} networkframework_stream;

static void nf_connection_free(nf_connection *conn)
{
	if (conn->connection)
		nw_release(conn->connection);
	if (conn->framer)
		nw_release(conn->framer);
	if (conn->queue)
		dispatch_release(conn->queue);
	if (conn->connect_done)
		dispatch_release(conn->connect_done);
	if (conn->read_done)
		dispatch_release(conn->read_done);
	if (conn->write_done)
		dispatch_release(conn->write_done);
	if (conn->read_content)
		dispatch_release(conn->read_content);
	if (conn->certificate.der_data)
		CFRelease(conn->certificate.der_data);
	if (conn->tunnel_certificate.der_data)
		CFRelease(conn->tunnel_certificate.der_data);

	git__free(conn);
}

GIT_INLINE(void) nf_connection_retain(nf_connection *conn)
{
	__atomic_add_fetch(&conn->refcount, 1, __ATOMIC_SEQ_CST);
}

GIT_INLINE(void) nf_connection_release(nf_connection *conn)
{
	if (__atomic_sub_fetch(&conn->refcount, 1, __ATOMIC_SEQ_CST) == 0)
		nf_connection_free(conn);
}

static void nf_error_save(nf_error *out, nw_error_t error)
{
	out->is_set = 1;
	out->domain = error ? nw_error_get_error_domain(error) : nw_error_domain_invalid;
	out->code = error ? nw_error_get_error_code(error) : 0;
}

static int nf_error_set(nf_error *error, const char *action)
{
	CFStringRef message;
	char message_str[256];

	switch (error->domain) {
	case nw_error_domain_posix:
		git_error_set(GIT_ERROR_NET, "network error during %s: %s",
			action, strerror(error->code));
		break;
	case nw_error_domain_dns:
		git_error_set(GIT_ERROR_NET, "dns error during %s: %d",
			action, error->code);
		break;
	case nw_error_domain_tls:
		message = SecCopyErrorMessageString(error->code, NULL);

		if (message && CFStringGetCString(message, message_str,
				sizeof(message_str), kCFStringEncodingUTF8))
			git_error_set(GIT_ERROR_SSL, "tls error during %s: %s",
				action, message_str);
		else
			git_error_set(GIT_ERROR_SSL, "tls error during %s: %d",
				action, error->code);

		if (message)
			CFRelease(message);
		break;
	default:
		git_error_set(GIT_ERROR_NET, "connection closed during %s", action);
	}

	return -1;
}

/* Returns nonzero if the timeout (in milliseconds, 0 for none) elapsed. */
static int nf_wait(dispatch_semaphore_t semaphore, int timeout)
{
	dispatch_time_t deadline = DISPATCH_TIME_FOREVER;

	if (timeout > 0)
		deadline = dispatch_time(DISPATCH_TIME_NOW,
			(int64_t)timeout * NSEC_PER_MSEC);

	return dispatch_semaphore_wait(semaphore, deadline) != 0;
}

static void nf_connection_close(nf_connection *conn)
{
	if (conn->started && !conn->closed)
		nw_connection_cancel(conn->connection);

	conn->closed = 1;
}

/*
 * Called during the TLS handshake. We keep the certificate and whether it
 * is trusted, but we always let the handshake succeed: `connect` returns
 * GIT_ECERTIFICATE for an untrusted certificate, so that the caller's
 * certificate check callback can make the decision.
 */
static void nf_verify(
	nf_certificate *certificate,
	sec_protocol_metadata_t metadata,
	sec_trust_t trust_ref,
	sec_protocol_verify_complete_t complete)
{
	SecTrustRef trust = sec_trust_copy_ref(trust_ref);

	certificate->valid = trust && SecTrustEvaluateWithError(trust, NULL);

	if (trust)
		CFRelease(trust);

	/* The first certificate in the chain is the server's. */
	sec_protocol_metadata_access_peer_certificate_chain(metadata,
		^(sec_certificate_t certificate_ref) {
			SecCertificateRef cert;

			if (certificate->der_data)
				return;

			if ((cert = sec_certificate_copy_ref(certificate_ref)) != NULL) {
				certificate->der_data = SecCertificateCopyData(cert);
				CFRelease(cert);
			}
		});

	complete(true);
}

static void nf_configure_tls(
	nw_protocol_options_t tls_options,
	nf_connection *conn,
	nf_certificate *certificate,
	const char *host)
{
	sec_protocol_options_t options = nw_tls_copy_sec_protocol_options(tls_options);

	sec_protocol_options_set_min_tls_protocol_version(options, tls_protocol_version_TLSv12);
	sec_protocol_options_set_tls_server_name(options, host);

	/* The verify block is not called for a resumed session. */
	sec_protocol_options_set_tls_resumption_enabled(options, false);

	sec_protocol_options_set_verify_block(options,
		^(sec_protocol_metadata_t metadata,
		  sec_trust_t trust_ref,
		  sec_protocol_verify_complete_t complete) {
			nf_verify(certificate, metadata, trust_ref, complete);
		}, conn->queue);

	sec_release(options);
}

/* Called on the queue. */
static void nf_finish_connect(nf_connection *conn, int success, nw_error_t error)
{
	if (!conn->connect_pending)
		return;

	conn->connect_pending = 0;

	if (!success)
		nf_error_save(&conn->connect_error, error);

	dispatch_semaphore_signal(conn->connect_done);
}

/* Called on the queue; takes ownership of the content. */
static void nf_finish_framer_read(nf_connection *conn, dispatch_data_t content)
{
	if (!conn->framer_read_pending) {
		if (content)
			dispatch_release(content);
		return;
	}

	conn->framer_read_pending = 0;
	conn->read_content = content;
	dispatch_semaphore_signal(conn->read_done);
}

/* Called by the framer, when data was requested or has arrived. */
static void nf_framer_read(nf_connection *conn, nw_framer_t framer)
{
	__block dispatch_data_t content = NULL;
	__block int eof = 0;

	if (!conn->framer_read_wanted)
		return;

	nw_framer_parse_input(framer, 1, SSIZE_MAX, NULL,
		^size_t(uint8_t *buffer, size_t buffer_len, bool is_complete) {
			if (buffer && buffer_len) {
				content = dispatch_data_create(buffer, buffer_len,
					NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
				return buffer_len;
			}

			eof = is_complete;
			return 0;
		});

	if (!content && !eof)
		return;

	conn->framer_read_wanted = 0;

	nf_connection_retain(conn);
	dispatch_async(conn->queue, ^{
		nf_finish_framer_read(conn, content);
		nf_connection_release(conn);
	});
}

static nw_framer_start_result_t nf_framer_start(nf_connection *conn, nw_framer_t framer)
{
	nw_framer_set_output_handler(framer,
		^(nw_framer_t output_framer, nw_framer_message_t message, size_t len, bool is_complete) {
			GIT_UNUSED(output_framer);
			GIT_UNUSED(message);
			GIT_UNUSED(len);
			GIT_UNUSED(is_complete);
		});

	/*
	 * Since the connection does not become ready, Network.framework may
	 * try the host's other addresses, or try to reconnect, and start
	 * another framer. We only ever use the first.
	 */
	if (__atomic_add_fetch(&conn->framer_started, 1, __ATOMIC_SEQ_CST) != 1) {
		nw_framer_set_input_handler(framer, ^size_t(nw_framer_t input_framer) {
			GIT_UNUSED(input_framer);
			return 0;
		});

		return nw_framer_start_result_will_mark_ready;
	}

	/* This is released by the cleanup handler. */
	nf_connection_retain(conn);

	nw_framer_set_input_handler(framer, ^size_t(nw_framer_t input_framer) {
		nf_framer_read(conn, input_framer);
		return 0;
	});

	nw_framer_set_cleanup_handler(framer, ^(nw_framer_t cleanup_framer) {
		GIT_UNUSED(cleanup_framer);

		dispatch_async(conn->queue, ^{
			conn->framer_closed = 1;
			nf_finish_connect(conn, 0, NULL);
			nf_finish_framer_read(conn, NULL);
			nf_connection_release(conn);
		});
	});

	nw_retain(framer);
	nf_connection_retain(conn);

	dispatch_async(conn->queue, ^{
		conn->framer = framer;
		nf_finish_connect(conn, 1, NULL);
		nf_connection_release(conn);
	});

	return nw_framer_start_result_will_mark_ready;
}

static void nf_start(nf_connection *conn)
{
	conn->started = 1;
	conn->connect_pending = 1;

	/* This is released when the connection has been cancelled. */
	nf_connection_retain(conn);

	nw_connection_set_state_changed_handler(conn->connection,
		^(nw_connection_state_t state, nw_error_t error) {
			switch (state) {
			case nw_connection_state_ready:
				nf_finish_connect(conn, 1, NULL);
				break;

			/*
			 * When "waiting", the connection could not be made, and
			 * Network.framework will try again when the network
			 * changes. Report the failure instead.
			 */
			case nw_connection_state_waiting:
			case nw_connection_state_failed:
				nf_finish_connect(conn, 0, error);
				break;

			/* There are no more callbacks after this. */
			case nw_connection_state_cancelled:
				nf_finish_connect(conn, 0, error);
				nf_connection_release(conn);
				break;

			default:
				break;
			}
		});

	nw_connection_start(conn->connection);
}

static void nf_start_tunnel(nf_connection *conn, const char *host)
{
	dispatch_sync(conn->queue, ^{
		nw_protocol_options_t tls_options;
		nw_framer_t framer = conn->framer;

		conn->connect_pending = 1;

		if (conn->framer_closed) {
			nf_finish_connect(conn, 0, NULL);
			return;
		}

		tls_options = nw_tls_create_options();
		nf_configure_tls(tls_options, conn, &conn->tunnel_certificate, host);

		nf_connection_retain(conn);

		nw_framer_async(framer, ^{
			if (nw_framer_prepend_application_protocol(framer, tls_options)) {
				nw_framer_pass_through_input(framer);
				nw_framer_pass_through_output(framer);
				nw_framer_mark_ready(framer);
				nf_connection_release(conn);
			} else {
				dispatch_async(conn->queue, ^{
					nf_finish_connect(conn, 0, NULL);
					nf_connection_release(conn);
				});
			}

			nw_release(tls_options);
		});
	});
}

static int nf_connect(git_stream *stream)
{
	networkframework_stream *st = (networkframework_stream *) stream;
	nf_connection *conn = st->conn;
	int timeout = st->parent.connect_timeout;

	if (conn->closed || conn->started != st->wrapped) {
		git_error_set(GIT_ERROR_NET, "the connection cannot be started");
		return -1;
	}

	if (st->wrapped) {
		/* Any plaintext that we have buffered would be lost. */
		if (conn->read_pending || conn->read_content) {
			git_error_set(GIT_ERROR_NET, "unexpected data from proxy");
			return -1;
		}

		nf_start_tunnel(conn, st->host);
	} else {
		nf_start(conn);
	}

	if (timeout <= 0)
		timeout = NF_DEFAULT_CONNECT_TIMEOUT;

	if (nf_wait(conn->connect_done, timeout)) {
		nf_connection_close(conn);

		git_error_set(GIT_ERROR_NET, "failed to connect to %s: Operation timed out", st->host);
		return GIT_TIMEOUT;
	}

	if (conn->connect_error.is_set) {
		nf_connection_close(conn);
		return nf_error_set(&conn->connect_error, "connect");
	}

	if (st->parent.encrypted && !st->certificate->valid) {
		git_error_set(GIT_ERROR_SSL, "untrusted connection error");
		return GIT_ECERTIFICATE;
	}

	return 0;
}

static int nf_certificate_get(git_cert **out, git_stream *stream)
{
	networkframework_stream *st = (networkframework_stream *) stream;

	if (!st->certificate->der_data) {
		git_error_set(GIT_ERROR_SSL, "the server certificate is not available");
		return -1;
	}

	st->cert_info.parent.cert_type = GIT_CERT_X509;
	st->cert_info.data = (void *) CFDataGetBytePtr(st->certificate->der_data);
	st->cert_info.len = (size_t) CFDataGetLength(st->certificate->der_data);

	*out = (git_cert *) &st->cert_info;
	return 0;
}

static int nf_ensure_open(nf_connection *conn)
{
	if (conn->started && !conn->closed)
		return 0;

	git_error_set(GIT_ERROR_NET, "the connection is not open");
	return -1;
}

static ssize_t nf_write(git_stream *stream, const char *data, size_t len, int flags)
{
	networkframework_stream *st = (networkframework_stream *) stream;
	nf_connection *conn = st->conn;
	dispatch_data_t content;

	GIT_ASSERT(flags == 0);
	GIT_UNUSED(flags);

	if (nf_ensure_open(conn) < 0)
		return -1;

	len = min(len, NF_MAX_WRITE);

	/* This copies the data. */
	content = dispatch_data_create(data, len, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
	nf_connection_retain(conn);

	nw_connection_send(conn->connection, content, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, false,
		^(nw_error_t error) {
			if (error)
				nf_error_save(&conn->write_error, error);

			dispatch_semaphore_signal(conn->write_done);
			nf_connection_release(conn);
		});

	dispatch_release(content);

	if (nf_wait(conn->write_done, st->parent.timeout)) {
		/* We can't know how much was sent, so this is unrecoverable. */
		nf_connection_close(conn);

		git_error_set(GIT_ERROR_NET, "could not write to %s: timed out", st->host);
		return GIT_TIMEOUT;
	}

	if (conn->write_error.is_set)
		return nf_error_set(&conn->write_error, "write");

	return (ssize_t) len;
}

/*
 * Write plaintext to a proxy. There is no notification when a framer has
 * sent its data, so this does not wait; a failure will be reported when
 * reading the response.
 */
static ssize_t nf_framer_write(git_stream *stream, const char *data, size_t len, int flags)
{
	networkframework_stream *st = (networkframework_stream *) stream;
	nf_connection *conn = st->conn;
	dispatch_data_t content;

	GIT_ASSERT(flags == 0);
	GIT_UNUSED(flags);

	if (nf_ensure_open(conn) < 0)
		return -1;

	len = min(len, NF_MAX_WRITE);
	content = dispatch_data_create(data, len, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);

	dispatch_sync(conn->queue, ^{
		nw_framer_t framer = conn->framer;

		if (conn->framer_closed) {
			dispatch_release(content);
			return;
		}

		nw_framer_async(framer, ^{
			nw_framer_write_output_data(framer, content);
			dispatch_release(content);
		});
	});

	return (ssize_t) len;
}

static void nf_start_read(nf_connection *conn, size_t len)
{
	uint32_t max_len = (uint32_t) min(len, (size_t)UINT32_MAX);

	nf_connection_retain(conn);

	nw_connection_receive(conn->connection, 1, max_len,
		^(dispatch_data_t content,
		  nw_content_context_t context,
		  bool is_complete,
		  nw_error_t error) {
			GIT_UNUSED(context);
			GIT_UNUSED(is_complete);

			if (content && dispatch_data_get_size(content)) {
				dispatch_retain(content);
				conn->read_content = content;
			}

			/* ENODATA means that we have already read everything. */
			if (error &&
			    (nw_error_get_error_domain(error) != nw_error_domain_posix ||
			     nw_error_get_error_code(error) != ENODATA))
				nf_error_save(&conn->read_error, error);

			dispatch_semaphore_signal(conn->read_done);
			nf_connection_release(conn);
		});
}

static void nf_start_framer_read(nf_connection *conn)
{
	dispatch_sync(conn->queue, ^{
		nw_framer_t framer = conn->framer;

		conn->framer_read_pending = 1;

		if (conn->framer_closed) {
			nf_finish_framer_read(conn, NULL);
			return;
		}

		nf_connection_retain(conn);

		nw_framer_async(framer, ^{
			conn->framer_read_wanted = 1;
			nf_framer_read(conn, framer);
			nf_connection_release(conn);
		});
	});
}

static ssize_t nf_read(git_stream *stream, void *data, size_t len)
{
	networkframework_stream *st = (networkframework_stream *) stream;
	nf_connection *conn = st->conn;
	dispatch_data_t chunk;
	size_t remaining;

	if (nf_ensure_open(conn) < 0)
		return -1;

	if (!len)
		return 0;

	/*
	 * A read that timed out is still pending; resume waiting for it. Its
	 * results can't be examined until then.
	 */
	if (conn->read_pending || (!conn->read_content && !conn->read_error.is_set)) {
		if (!conn->read_pending) {
			conn->read_pending = 1;

			if (st->framed)
				nf_start_framer_read(conn);
			else
				nf_start_read(conn, len);
		}

		if (nf_wait(conn->read_done, st->parent.timeout)) {
			git_error_set(GIT_ERROR_NET, "could not read from %s: timed out", st->host);
			return GIT_TIMEOUT;
		}

		conn->read_pending = 0;
	}

	if (!conn->read_content)
		return conn->read_error.is_set ? nf_error_set(&conn->read_error, "read") : 0;

	remaining = dispatch_data_get_size(conn->read_content) - conn->read_offset;
	len = min(min(len, remaining), SSIZE_MAX);

	chunk = dispatch_data_create_subrange(conn->read_content, conn->read_offset, len);
	dispatch_data_apply(chunk,
		^bool(dispatch_data_t region, size_t offset, const void *buffer, size_t buffer_len) {
			GIT_UNUSED(region);
			memcpy((char *)data + offset, buffer, buffer_len);
			return true;
		});
	dispatch_release(chunk);

	conn->read_offset += len;

	if (len == remaining) {
		dispatch_release(conn->read_content);
		conn->read_content = NULL;
		conn->read_offset = 0;
	}

	return (ssize_t) len;
}

static int nf_close(git_stream *stream)
{
	networkframework_stream *st = (networkframework_stream *) stream;

	nf_connection_close(st->conn);
	return 0;
}

static void nf_free(git_stream *stream)
{
	networkframework_stream *st = (networkframework_stream *) stream;

	/* The proxy's stream owns the connection for a wrapped stream. */
	if (!st->wrapped)
		nf_connection_close(st->conn);

	nf_connection_release(st->conn);
	git__free(st->host);
	git__free(st);
}

static int nf_connection_new(
	nf_connection **out,
	const char *host,
	const char *port,
	int encrypted,
	int proxy)
{
	nf_connection *conn;
	nw_endpoint_t endpoint = NULL;
	nw_parameters_t parameters = NULL;
	nw_protocol_stack_t stack;
	nw_protocol_definition_t framer_definition;
	nw_protocol_options_t framer_options;

	conn = git__calloc(1, sizeof(nf_connection));
	GIT_ERROR_CHECK_ALLOC(conn);

	nf_connection_retain(conn);

	conn->queue = dispatch_queue_create("org.libgit2.networkframework", DISPATCH_QUEUE_SERIAL);
	conn->connect_done = dispatch_semaphore_create(0);
	conn->read_done = dispatch_semaphore_create(0);
	conn->write_done = dispatch_semaphore_create(0);

	if (!conn->queue || !conn->connect_done || !conn->read_done || !conn->write_done) {
		git_error_set(GIT_ERROR_NET, "failed to create dispatch queue");
		goto on_error;
	}

	parameters = nw_parameters_create_secure_tcp(
		encrypted ? ^(nw_protocol_options_t tls_options) {
			nf_configure_tls(tls_options, conn, &conn->certificate, host);
		} : NW_PARAMETERS_DISABLE_PROTOCOL,
		^(nw_protocol_options_t tcp_options) {
			nw_tcp_options_set_enable_keepalive(tcp_options, true);
			nw_tcp_options_set_keepalive_idle_time(tcp_options, NF_KEEPALIVE_IDLE);
		});
	endpoint = nw_endpoint_create_host(host, port);

	if (!parameters || !endpoint) {
		git_error_set(GIT_ERROR_NET, "failed to create network endpoint for '%s:%s'", host, port);
		goto on_error;
	}

	/* We handle proxies ourselves, don't use the system configuration. */
	nw_parameters_set_prefer_no_proxy(parameters, true);

	if (proxy) {
		framer_definition = nw_framer_create_definition("org.libgit2.proxy",
			NW_FRAMER_CREATE_FLAGS_DEFAULT,
			^nw_framer_start_result_t(nw_framer_t framer) {
				return nf_framer_start(conn, framer);
			});
		framer_options = nw_framer_create_options(framer_definition);
		stack = nw_parameters_copy_default_protocol_stack(parameters);

		nw_protocol_stack_prepend_application_protocol(stack, framer_options);

		nw_release(stack);
		nw_release(framer_options);
		nw_release(framer_definition);
	}

	conn->connection = nw_connection_create(endpoint, parameters);

	if (!conn->connection) {
		git_error_set(GIT_ERROR_NET, "failed to create network framework connection");
		goto on_error;
	}

	nw_connection_set_queue(conn->connection, conn->queue);

	nw_release(endpoint);
	nw_release(parameters);

	*out = conn;
	return 0;

on_error:
	if (endpoint)
		nw_release(endpoint);
	if (parameters)
		nw_release(parameters);

	nf_connection_release(conn);
	return -1;
}

static int nf_stream_alloc(
	networkframework_stream **out,
	const char *host,
	int encrypted)
{
	networkframework_stream *st;

	st = git__calloc(1, sizeof(networkframework_stream));
	GIT_ERROR_CHECK_ALLOC(st);

	st->host = git__strdup(host);
	GIT_ERROR_CHECK_ALLOC(st->host);

	st->parent.version = GIT_STREAM_VERSION;
	st->parent.encrypted = !!encrypted;
	st->parent.timeout = git_socket_stream__timeout;
	st->parent.connect_timeout = git_socket_stream__connect_timeout;
	st->parent.connect = nf_connect;
	st->parent.certificate = nf_certificate_get;
	st->parent.read = nf_read;
	st->parent.write = nf_write;
	st->parent.close = nf_close;
	st->parent.free = nf_free;

	*out = st;
	return 0;
}

static int nf_stream_new(
	git_stream **out,
	const char *host,
	const char *port,
	int encrypted,
	int proxy)
{
	networkframework_stream *st;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(host);
	GIT_ASSERT_ARG(port);

	if (nf_stream_alloc(&st, host, encrypted) < 0)
		return -1;

	if (nf_connection_new(&st->conn, host, port, encrypted, proxy) < 0) {
		git__free(st->host);
		git__free(st);
		return -1;
	}

	st->certificate = &st->conn->certificate;

	if (proxy) {
		st->framed = 1;
		st->parent.write = nf_framer_write;
	}

	*out = (git_stream *) st;
	return 0;
}

int git_networkframework_stream_new(git_stream **out, const char *host, const char *port)
{
	return nf_stream_new(out, host, port, 1, 0);
}

int git_networkframework_plaintext_stream_new(
	git_stream **out,
	const char *host,
	const char *port)
{
	return nf_stream_new(out, host, port, 0, 0);
}

int git_networkframework_proxy_stream_new(
	git_stream **out,
	int encrypted,
	const char *host,
	const char *port)
{
	return nf_stream_new(out, host, port, encrypted, 1);
}

int git_networkframework_stream_wrap(
	git_stream **out,
	git_stream *in,
	const char *host)
{
	networkframework_stream *proxy = (networkframework_stream *) in;
	networkframework_stream *st;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(in);
	GIT_ASSERT_ARG(host);

	/*
	 * An `nw_connection_t` always creates its own socket, so there is no
	 * way to use it with some other type of stream.
	 */
	if (in->free != nf_free || !proxy->framed) {
		git_error_set(GIT_ERROR_SSL,
			"the networkframework TLS backend can only wrap its own proxy streams");
		return -1;
	}

	if (nf_stream_alloc(&st, host, 1) < 0)
		return -1;

	nf_connection_retain(proxy->conn);

	st->conn = proxy->conn;
	st->certificate = &proxy->conn->tunnel_certificate;
	st->wrapped = 1;
	st->parent.timeout = in->timeout;
	st->parent.connect_timeout = in->connect_timeout;

	*out = (git_stream *) st;
	return 0;
}

#endif
