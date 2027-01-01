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

/** Create a TLS stream. */
extern int git_networkframework_stream_new(git_stream **out, const char *host, const char *port);

/** Create a plaintext stream; this cannot be wrapped. */
extern int git_networkframework_plaintext_stream_new(
	git_stream **out,
	const char *host,
	const char *port);

/**
 * Create a stream to a proxy, optionally using TLS to talk to the proxy
 * itself. Once a tunnel has been established, this can be given to
 * `git_networkframework_stream_wrap`.
 */
extern int git_networkframework_proxy_stream_new(
	git_stream **out,
	int encrypted,
	const char *host,
	const char *port);

/**
 * Add TLS on top of an existing stream, which must have been created by
 * `git_networkframework_proxy_stream_new`; Network.framework cannot use
 * any other type of stream.
 */
extern int git_networkframework_stream_wrap(git_stream **out, git_stream *in, const char *host);

#endif

#endif
