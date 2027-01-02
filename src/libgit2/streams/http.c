/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "streams/http.h"

#include "streams/networkframework.h"
#include "streams/registry.h"
#include "streams/socket.h"
#include "streams/tls.h"

#ifdef GIT_HTTPS_NETWORKFRAMEWORK

/* Returns 1 if the user registered their own stream, 0 if they did not. */
static int has_custom_stream(git_stream_t type)
{
	git_stream_registration custom = {0};
	int error;

	if ((error = git_stream_registry_lookup(&custom, type)) == GIT_ENOTFOUND)
		return 0;

	return error < 0 ? error : 1;
}

#endif

int git_http_stream_new(
	git_stream **out,
	int encrypted,
	const char *host,
	const char *port)
{
#ifdef GIT_HTTPS_NETWORKFRAMEWORK
	int custom;
#endif

	if (encrypted)
		return git_tls_stream_new(out, host, port);

#ifdef GIT_HTTPS_NETWORKFRAMEWORK
	if ((custom = has_custom_stream(GIT_STREAM_STANDARD)) < 0)
		return custom;

	if (!custom)
		return git_networkframework_plaintext_stream_new(out, host, port);
#endif

	return git_socket_stream_new(out, host, port);
}

int git_http_proxy_stream_new(
	git_stream **out,
	int encrypted,
	const char *host,
	const char *port)
{
#ifdef GIT_HTTPS_NETWORKFRAMEWORK
	int custom_standard, custom_tls;

	if ((custom_standard = has_custom_stream(GIT_STREAM_STANDARD)) < 0)
		return custom_standard;

	if ((custom_tls = has_custom_stream(GIT_STREAM_TLS)) < 0)
		return custom_tls;

	/*
	 * A custom TLS stream will do its own wrapping, and has no need for
	 * the proxy connection to be a Network.framework stream.
	 */
	if (!custom_tls && (encrypted || !custom_standard))
		return git_networkframework_proxy_stream_new(out, encrypted, host, port);
#endif

	if (encrypted)
		return git_tls_stream_new(out, host, port);

	return git_socket_stream_new(out, host, port);
}
