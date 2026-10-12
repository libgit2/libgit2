/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_streams_tls_h__
#define INCLUDE_streams_tls_h__

#include "common.h"

#include "git2/sys/stream.h"

/**
 * Create a TLS stream with the most appropriate backend available for
 * the current platform, whether that's SecureTransport on macOS,
 * OpenSSL or mbedTLS on other Unixes, or something else entirely.
 */
extern int git_tls_stream_new(git_stream **out, const char *host, const char *port);

/**
 * Create a TLS stream on top of an existing insecure stream, using
 * the most appropriate backend available for the current platform.
 *
 * This allows us to create a CONNECT stream on top of a proxy;
 * using SecureTransport on macOS, OpenSSL or mbedTLS on other
 * Unixes, or something else entirely.
 */
extern int git_tls_stream_wrap(git_stream **out, git_stream *in, const char *host);

/**
 * Returns non-zero if the selected TLS backend can establish a connection
 * through an HTTP CONNECT proxy itself, given a proxy with the given
 * scheme ("http" or "https"). When this returns non-zero, callers should
 * prefer git_tls_stream_new_with_proxy() over manually tunneling a
 * connection through the proxy and calling git_tls_stream_wrap() on the
 * result.
 */
extern int git_tls_stream_proxy_supported(const char *proxy_scheme);

/**
 * Like git_tls_stream_new, but connects to `host`:`port` through the
 * given HTTP CONNECT proxy. Only valid when git_tls_stream_proxy_supported()
 * returns non-zero for the proxy's scheme. `proxy_username` and
 * `proxy_password` may be NULL.
 */
extern int git_tls_stream_new_with_proxy(
	git_stream **out,
	const char *host,
	const char *port,
	const char *proxy_host,
	const char *proxy_port,
	const char *proxy_username,
	const char *proxy_password);

#endif
