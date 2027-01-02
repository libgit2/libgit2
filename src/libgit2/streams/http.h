/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_streams_http_h__
#define INCLUDE_streams_http_h__

#include "common.h"

#include "git2/sys/stream.h"

/**
 * Create a stream to an HTTP server. This differs from
 * `git_socket_stream_new` in that the result is not necessarily backed
 * by a socket that the caller can access.
 */
extern int git_http_stream_new(
	git_stream **out,
	int encrypted,
	const char *host,
	const char *port);

/**
 * Create a stream to an HTTP proxy. The result can be given to
 * `git_tls_stream_wrap` after a tunnel has been established.
 */
extern int git_http_proxy_stream_new(
	git_stream **out,
	int encrypted,
	const char *host,
	const char *port);

#endif
