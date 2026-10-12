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
#include "trace.h"
#include "git2/transport.h"
#include "streams/socket.h"

/* Set via git_libgit2_opts(GIT_OPT_SET_SERVER_CONNECT_TIMEOUT, ...); see socket.c. */
extern int git_socket_stream__connect_timeout;

typedef struct {
	git_stream parent;
	nw_connection_t connection;
	dispatch_queue_t queue;

	/*
	 * Result of the verify block that ran during the TLS handshake. We
	 * always let the handshake itself succeed (see nf_verify below) and
	 * surface an untrusted certificate as GIT_ECERTIFICATE from connect(),
	 * so that the normal libgit2 certificate_check callback gets a chance
	 * to override the decision, just like the other TLS backends do.
	 */
	int cert_invalid;
	CFDataRef der_data;
	git_cert_x509 cert_info;
} networkframework_stream;

static int nf_error_set(nw_error_t error, const char *action)
{
	if (!error) {
		git_error_set(GIT_ERROR_NET, "unknown network error during %s", action);
		return -1;
	}

	switch (nw_error_get_error_domain(error)) {
	case nw_error_domain_posix:
		git_error_set(GIT_ERROR_OS, "network error during %s: %s",
			action, strerror(nw_error_get_error_code(error)));
		break;
	case nw_error_domain_dns:
		git_error_set(GIT_ERROR_NET, "dns error during %s: %d",
			action, nw_error_get_error_code(error));
		break;
	case nw_error_domain_tls:
		git_error_set(GIT_ERROR_SSL, "tls error during %s: %d",
			action, nw_error_get_error_code(error));
		break;
	default:
		git_error_set(GIT_ERROR_NET, "network error during %s", action);
	}

	return -1;
}

/*
 * Called by Network.framework on our connection's queue during the TLS
 * handshake. We capture the leaf certificate (for git_stream_certificate)
 * and whether the OS considers the chain trustworthy, but we always
 * complete the handshake successfully: the actual accept/reject decision
 * is deferred to connect()'s return value and the caller's
 * certificate_check callback, matching the other stream backends.
 */
static void nf_verify(
	networkframework_stream *st,
	sec_protocol_metadata_t metadata,
	sec_trust_t trust_ref,
	sec_protocol_verify_complete_t complete)
{
	SecTrustRef trust = sec_trust_copy_ref(trust_ref);
	CFErrorRef cferror = NULL;

	GIT_UNUSED(metadata);

	if (!trust) {
		st->cert_invalid = 1;
		complete(true);
		return;
	}

	st->cert_invalid = !SecTrustEvaluateWithError(trust, &cferror);

	if (cferror)
		CFRelease(cferror);

	if (!st->der_data) {
		CFArrayRef chain = SecTrustCopyCertificateChain(trust);

		if (chain && CFArrayGetCount(chain) > 0) {
			SecCertificateRef cert =
				(SecCertificateRef)CFArrayGetValueAtIndex(chain, 0);
			st->der_data = SecCertificateCopyData(cert);
		}

		if (chain)
			CFRelease(chain);
	}

	CFRelease(trust);

	complete(true);
}

static int nf_connect(git_stream *stream)
{
	networkframework_stream *st = (networkframework_stream *) stream;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);
	__block nw_connection_state_t final_state = nw_connection_state_invalid;
	__block nw_error_t final_error = NULL;
	dispatch_time_t deadline;
	int connect_timeout_ms;
	long timed_out;
	int error;

	nw_connection_set_state_changed_handler(st->connection,
		^(nw_connection_state_t state, nw_error_t error) {
			/*
			 * Note that nw_connection_state_waiting is not a
			 * terminal state: Network.framework will sit there
			 * retrying indefinitely (eg. if a proxy keeps
			 * rejecting our credentials), without ever reaching
			 * ready/failed on its own. That's why we can't just
			 * wait forever below.
			 */
			if (state == nw_connection_state_ready ||
			    state == nw_connection_state_failed ||
			    state == nw_connection_state_cancelled) {
				final_state = state;

				if (error)
					final_error = nw_retain(error);

				dispatch_semaphore_signal(sem);
			}
		});

	nw_connection_start(st->connection);

	/* Same "0 means use the ~75s system default" convention as git_stream. */
	connect_timeout_ms = st->parent.connect_timeout > 0 ? st->parent.connect_timeout : 75000;
	deadline = dispatch_time(DISPATCH_TIME_NOW, (int64_t)connect_timeout_ms * NSEC_PER_MSEC);

	timed_out = dispatch_semaphore_wait(sem, deadline);

	if (timed_out) {
		/*
		 * Cancel and wait (unbounded this time) for the guaranteed
		 * terminal "cancelled" state. Our handler above closes over
		 * this function's stack; we must not return - and let that
		 * stack go away - until we're certain it can't fire again.
		 */
		nw_connection_cancel(st->connection);
		dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
	}

	dispatch_release(sem);

	/*
	 * Our handler has already fired (we only get here after the
	 * semaphore signals); detach it so a later asynchronous state
	 * change can't call back into this stream after it's been freed.
	 */
	nw_connection_set_state_changed_handler(st->connection, NULL);

	if (timed_out) {
		if (final_error)
			nw_release(final_error);

		git_error_set(GIT_ERROR_NET, "failed to connect: operation timed out");
		return GIT_TIMEOUT;
	}

	if (final_state != nw_connection_state_ready) {
		error = nf_error_set(final_error, "connect");

		if (final_error)
			nw_release(final_error);

		return error;
	}

	return st->cert_invalid ? GIT_ECERTIFICATE : 0;
}

static int nf_certificate(git_cert **out, git_stream *stream)
{
	networkframework_stream *st = (networkframework_stream *) stream;

	if (!st->der_data) {
		git_error_set(GIT_ERROR_SSL, "the server certificate is not available");
		return -1;
	}

	st->cert_info.parent.cert_type = GIT_CERT_X509;
	st->cert_info.data = (void *) CFDataGetBytePtr(st->der_data);
	st->cert_info.len = (size_t) CFDataGetLength(st->der_data);

	*out = (git_cert *) &st->cert_info;
	return 0;
}

static ssize_t nf_write(git_stream *stream, const char *data, size_t len, int flags)
{
	networkframework_stream *st = (networkframework_stream *) stream;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);
	dispatch_data_t content;
	__block nw_error_t final_error = NULL;
	size_t data_len;
	int error;

	GIT_UNUSED(flags);

	data_len = min(len, SSIZE_MAX);
	content = dispatch_data_create(data, data_len, st->queue, DISPATCH_DATA_DESTRUCTOR_DEFAULT);

	nw_connection_send(st->connection, content, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, false,
		^(nw_error_t send_error) {
			if (send_error)
				final_error = nw_retain(send_error);

			dispatch_semaphore_signal(sem);
		});

	dispatch_release(content);
	dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
	dispatch_release(sem);

	if (final_error) {
		error = nf_error_set(final_error, "write");
		nw_release(final_error);
		return error;
	}

	GIT_ASSERT(data_len < SSIZE_MAX);
	return (ssize_t) data_len;
}

static ssize_t nf_read(git_stream *stream, void *data, size_t len)
{
	networkframework_stream *st = (networkframework_stream *) stream;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);
	__block nw_error_t final_error = NULL;
	__block size_t received_len = 0;
	uint32_t max_len;
	int error;

	max_len = (uint32_t) min(len, (size_t)UINT32_MAX);

	nw_connection_receive(st->connection, 1, max_len,
		^(dispatch_data_t content,
		  nw_content_context_t context,
		  bool is_complete,
		  nw_error_t recv_error) {
			GIT_UNUSED(context);
			GIT_UNUSED(is_complete);

			if (content) {
				received_len = dispatch_data_get_size(content);

				if (received_len > 0) {
					dispatch_data_apply(content,
						^(dispatch_data_t region, size_t offset, const void *buffer, size_t size) {
							GIT_UNUSED(region);
							memcpy((char *)data + offset, buffer, size);
							return (bool)true;
						});
				}
			}

			if (recv_error)
				final_error = nw_retain(recv_error);

			dispatch_semaphore_signal(sem);
		});

	dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
	dispatch_release(sem);

	if (final_error) {
		error = nf_error_set(final_error, "read");
		nw_release(final_error);
		return error;
	}

	GIT_ASSERT(received_len <= SSIZE_MAX);
	return (ssize_t) received_len;
}

static int nf_close(git_stream *stream)
{
	networkframework_stream *st = (networkframework_stream *) stream;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);

	/* Send a "write close" (TCP FIN) to shut down gracefully. */
	nw_connection_send(st->connection, NULL, NW_CONNECTION_FINAL_MESSAGE_CONTEXT, true,
		^(nw_error_t error) {
			GIT_UNUSED(error);
			dispatch_semaphore_signal(sem);
		});

	dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
	dispatch_release(sem);

	nw_connection_cancel(st->connection);

	return 0;
}

static void nf_free(git_stream *stream)
{
	networkframework_stream *st = (networkframework_stream *) stream;

	if (st->connection)
		nw_release(st->connection);
	if (st->queue)
		dispatch_release(st->queue);
	if (st->der_data)
		CFRelease(st->der_data);

	git__free(st);
}

/*
 * Attach an HTTP CONNECT proxy configuration to `parameters`, so that the
 * connection we're about to create tunnels through the proxy itself
 * instead of talking to `host`/`port` directly. This is only available
 * from macOS 14.0 / iOS 17.0 (nw_proxy_config_create_http_connect and
 * friends), which is why callers must check
 * git_networkframework_stream_proxy_supported() first; we still check
 * availability again here defensively.
 */
static int nf_apply_proxy(
	nw_parameters_t parameters,
	const char *proxy_host,
	const char *proxy_port,
	const char *proxy_username,
	const char *proxy_password)
{
	if (__builtin_available(macOS 14.0, iOS 17.0, watchOS 10.0, tvOS 17.0, *)) {
		nw_endpoint_t proxy_endpoint;
		nw_proxy_config_t proxy_config;
		nw_privacy_context_t privacy_context;

		proxy_endpoint = nw_endpoint_create_host(proxy_host, proxy_port);

		if (!proxy_endpoint) {
			git_error_set(GIT_ERROR_NET, "failed to create proxy endpoint for '%s:%s'", proxy_host, proxy_port);
			return -1;
		}

		proxy_config = nw_proxy_config_create_http_connect(proxy_endpoint, NULL);
		nw_release(proxy_endpoint);

		if (!proxy_config) {
			git_error_set(GIT_ERROR_NET, "failed to create proxy configuration");
			return -1;
		}

		if (proxy_username)
			nw_proxy_config_set_username_and_password(proxy_config, proxy_username, proxy_password);

		privacy_context = nw_privacy_context_create("org.libgit2.networkframework.proxy");

		if (!privacy_context) {
			nw_release(proxy_config);
			git_error_set(GIT_ERROR_NET, "failed to create privacy context");
			return -1;
		}

		nw_privacy_context_add_proxy(privacy_context, proxy_config);
		nw_parameters_set_privacy_context(parameters, privacy_context);

		nw_release(proxy_config);
		nw_release(privacy_context);

		return 0;
	}

	git_error_set(GIT_ERROR_SSL, "connecting through a proxy requires macOS 14.0 or later");
	return -1;
}

static int nf_new(
	git_stream **out,
	const char *host,
	const char *port,
	const char *proxy_host,
	const char *proxy_port,
	const char *proxy_username,
	const char *proxy_password)
{
	networkframework_stream *st;
	nw_endpoint_t endpoint = NULL;
	nw_parameters_t parameters = NULL;
	__block networkframework_stream *block_st;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(host);
	GIT_ASSERT_ARG(port);

	st = git__calloc(1, sizeof(networkframework_stream));
	GIT_ERROR_CHECK_ALLOC(st);
	block_st = st;

	st->queue = dispatch_queue_create("org.libgit2.networkframework", DISPATCH_QUEUE_SERIAL);

	if (!st->queue) {
		git_error_set(GIT_ERROR_NET, "failed to create dispatch queue");
		git__free(st);
		return -1;
	}

	parameters = nw_parameters_create_secure_tcp(
		^(nw_protocol_options_t tls_options) {
			sec_protocol_options_t sec_options = nw_tls_copy_sec_protocol_options(tls_options);

			sec_protocol_options_set_min_tls_protocol_version(sec_options, tls_protocol_version_TLSv12);
			sec_protocol_options_set_tls_server_name(sec_options, host);
			sec_protocol_options_set_verify_block(sec_options,
				^(sec_protocol_metadata_t metadata, sec_trust_t trust_ref, sec_protocol_verify_complete_t complete) {
					nf_verify(block_st, metadata, trust_ref, complete);
				}, block_st->queue);

			sec_release(sec_options);
		},
		NW_PARAMETERS_DEFAULT_CONFIGURATION);

	if (!parameters) {
		git_error_set(GIT_ERROR_NET, "failed to create network parameters");
		goto on_error;
	}

	if (proxy_host && nf_apply_proxy(parameters, proxy_host, proxy_port, proxy_username, proxy_password) < 0)
		goto on_error;

	endpoint = nw_endpoint_create_host(host, port);

	if (!endpoint) {
		git_error_set(GIT_ERROR_NET, "failed to create network endpoint for '%s:%s'", host, port);
		goto on_error;
	}

	st->connection = nw_connection_create(endpoint, parameters);

	if (!st->connection) {
		git_error_set(GIT_ERROR_NET, "failed to create network framework connection");
		goto on_error;
	}

	nw_connection_set_queue(st->connection, st->queue);

	nw_release(endpoint);
	nw_release(parameters);

	st->parent.version = GIT_STREAM_VERSION;
	st->parent.encrypted = 1;
	st->parent.proxy_support = 0;
	st->parent.connect_timeout = git_socket_stream__connect_timeout;
	st->parent.connect = nf_connect;
	st->parent.certificate = nf_certificate;
	st->parent.read = nf_read;
	st->parent.write = nf_write;
	st->parent.close = nf_close;
	st->parent.free = nf_free;

	*out = (git_stream *) st;
	return 0;

on_error:
	if (endpoint)
		nw_release(endpoint);
	if (parameters)
		nw_release(parameters);

	dispatch_release(st->queue);
	git__free(st);
	return -1;
}

int git_networkframework_stream_new(git_stream **out, const char *host, const char *port)
{
	return nf_new(out, host, port, NULL, NULL, NULL, NULL);
}

int git_networkframework_stream_proxy_supported(const char *proxy_scheme)
{
	/*
	 * We tunnel through the proxy ourselves via nw_proxy_config_create_
	 * http_connect(), which only speaks plaintext HTTP to the proxy
	 * itself (TLS is still used for the connection to the ultimate
	 * destination, after the tunnel is established). An HTTPS proxy
	 * would need its own TLS options and its own certificate
	 * verification/callback, which this entry point doesn't plumb
	 * through, so we don't claim to support it here.
	 */
	if (!proxy_scheme || strcmp(proxy_scheme, "http") != 0)
		return 0;

	if (__builtin_available(macOS 14.0, iOS 17.0, watchOS 10.0, tvOS 17.0, *))
		return 1;

	return 0;
}

int git_networkframework_stream_new_with_proxy(
	git_stream **out,
	const char *host,
	const char *port,
	const char *proxy_host,
	const char *proxy_port,
	const char *proxy_username,
	const char *proxy_password)
{
	GIT_ASSERT_ARG(proxy_host);
	GIT_ASSERT_ARG(proxy_port);

	return nf_new(out, host, port, proxy_host, proxy_port, proxy_username, proxy_password);
}

int git_networkframework_stream_wrap(
	git_stream **out,
	git_stream *in,
	const char *host)
{
	GIT_UNUSED(out);
	GIT_UNUSED(in);
	GIT_UNUSED(host);

	/*
	 * Network.framework's nw_connection owns its own socket (created
	 * from an nw_endpoint_t); there is no public API to layer its TLS
	 * implementation on top of an already-connected, arbitrary byte
	 * stream. HTTPS-over-proxy is handled separately (see
	 * git_networkframework_stream_new_with_proxy) by letting
	 * Network.framework tunnel through the proxy itself rather than
	 * wrapping TLS around a tunnel libgit2 built by hand; this entry
	 * point remains unsupported for the (rarer) case of a custom stream
	 * registration wrapping a non-Network.framework transport.
	 */
	git_error_set(GIT_ERROR_SSL,
		"the networkframework TLS backend does not support wrapping an existing stream");
	return -1;
}

#endif
