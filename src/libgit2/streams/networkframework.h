/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_streams_networkframework_h__
#define INCLUDE_streams_networkframework_h__

#include "common.h"

#include "git2/sys/stream.h"

#ifdef GIT_HTTPS_NETWORKFRAMEWORK

extern int git_networkframework_stream_new(git_stream **out, const char *host, const char *port);
extern int git_networkframework_stream_wrap(git_stream **out, git_stream *in, const char *host);

/*
 * Returns non-zero if this backend can establish a connection through an
 * HTTP CONNECT proxy itself (ie. without the caller tunneling the
 * connection manually and wrapping TLS around the result).
 */
extern int git_networkframework_stream_proxy_supported(const char *proxy_scheme);

/*
 * Like git_networkframework_stream_new, but connects to `host`:`port`
 * through the given HTTP CONNECT proxy. Only valid when
 * git_networkframework_stream_proxy_supported() returns non-zero for the
 * proxy's scheme. `proxy_username`/`proxy_password` may be NULL.
 */
extern int git_networkframework_stream_new_with_proxy(
	git_stream **out,
	const char *host,
	const char *port,
	const char *proxy_host,
	const char *proxy_port,
	const char *proxy_username,
	const char *proxy_password);

#endif

#endif
