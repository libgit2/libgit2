/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "git2/errors.h"

#include "common.h"
#include "streams/registry.h"
#include "streams/tls.h"
#include "streams/mbedtls.h"
#include "streams/openssl.h"
#include "streams/stransport.h"
#include "streams/networkframework.h"
#include "streams/schannel.h"

int git_tls_stream_new(git_stream **out, const char *host, const char *port)
{
	int (*init)(git_stream **, const char *, const char *) = NULL;
	git_stream_registration custom = {0};
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(host);
	GIT_ASSERT_ARG(port);

	if ((error = git_stream_registry_lookup(&custom, GIT_STREAM_TLS)) == 0) {
		init = custom.init;
	} else if (error == GIT_ENOTFOUND) {
#if defined(GIT_HTTPS_SECURETRANSPORT)
		init = git_stransport_stream_new;
#elif defined(GIT_HTTPS_NETWORKFRAMEWORK)
		init = git_networkframework_stream_new;
#elif defined(GIT_HTTPS_OPENSSL) || \
      defined(GIT_HTTPS_OPENSSL_DYNAMIC)
		init = git_openssl_stream_new;
#elif defined(GIT_HTTPS_MBEDTLS)
		init = git_mbedtls_stream_new;
#elif defined(GIT_HTTPS_SCHANNEL)
		init = git_schannel_stream_new;
#endif
	} else {
		return error;
	}

	if (!init) {
		git_error_set(GIT_ERROR_SSL, "there is no TLS stream available");
		return -1;
	}

	return init(out, host, port);
}

int git_tls_stream_wrap(git_stream **out, git_stream *in, const char *host)
{
	int (*wrap)(git_stream **, git_stream *, const char *) = NULL;
	git_stream_registration custom = {0};

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(in);

	if (git_stream_registry_lookup(&custom, GIT_STREAM_TLS) == 0) {
		wrap = custom.wrap;
	} else {
#if defined(GIT_HTTPS_SECURETRANSPORT)
		wrap = git_stransport_stream_wrap;
#elif defined(GIT_HTTPS_NETWORKFRAMEWORK)
		wrap = git_networkframework_stream_wrap;
#elif defined(GIT_HTTPS_OPENSSL) || \
      defined(GIT_HTTPS_OPENSSL_DYNAMIC)
		wrap = git_openssl_stream_wrap;
#elif defined(GIT_HTTPS_MBEDTLS)
		wrap = git_mbedtls_stream_wrap;
#elif defined(GIT_HTTPS_SCHANNEL)
		wrap = git_schannel_stream_wrap;
#endif
	}

	if (!wrap) {
		git_error_set(GIT_ERROR_SSL, "there is no TLS stream available");
		return -1;
	}

	return wrap(out, in, host);
}

int git_tls_stream_proxy_supported(const char *proxy_scheme)
{
	git_stream_registration custom = {0};

	/*
	 * A custom registered TLS stream may not know how to tunnel through
	 * a proxy itself; always fall back to the usual tunnel-and-wrap
	 * approach for those.
	 */
	if (git_stream_registry_lookup(&custom, GIT_STREAM_TLS) == 0)
		return 0;

#if defined(GIT_HTTPS_NETWORKFRAMEWORK)
	return git_networkframework_stream_proxy_supported(proxy_scheme);
#else
	GIT_UNUSED(proxy_scheme);
	return 0;
#endif
}

int git_tls_stream_new_with_proxy(
	git_stream **out,
	const char *host,
	const char *port,
	const char *proxy_host,
	const char *proxy_port,
	const char *proxy_username,
	const char *proxy_password)
{
#if defined(GIT_HTTPS_NETWORKFRAMEWORK)
	return git_networkframework_stream_new_with_proxy(
		out, host, port, proxy_host, proxy_port, proxy_username, proxy_password);
#else
	GIT_UNUSED(out);
	GIT_UNUSED(host);
	GIT_UNUSED(port);
	GIT_UNUSED(proxy_host);
	GIT_UNUSED(proxy_port);
	GIT_UNUSED(proxy_username);
	GIT_UNUSED(proxy_password);

	git_error_set(GIT_ERROR_SSL,
		"the configured TLS backend does not support connecting through a proxy directly");
	return -1;
#endif
}
