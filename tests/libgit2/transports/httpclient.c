#include "clar_libgit2.h"
#include "git2/sys/stream.h"
#include "transports/httpclient.h"

#ifdef GIT_HTTP
static git_http_client *client;
static git_net_url url = GIT_NET_URL_INIT;
static git_http_response response;
static const char *reply;

static int stream_noop(git_stream *stream)
{
	GIT_UNUSED(stream);
	return 0;
}

static void stream_free(git_stream *stream)
{
	GIT_UNUSED(stream);
}

static ssize_t stream_read(git_stream *stream, void *buf, size_t size)
{
	size_t len = min(size, strlen(reply));

	GIT_UNUSED(stream);
	memcpy(buf, reply, len);
	reply += len;
	return (ssize_t)len;
}

static ssize_t stream_write(git_stream *stream, const char *buf, size_t len, int flags)
{
	GIT_UNUSED(stream);
	GIT_UNUSED(buf);
	GIT_UNUSED(flags);
	return (ssize_t)len;
}

static int stream_init(git_stream **out, const char *host, const char *port)
{
	static git_stream stream;

	GIT_UNUSED(host);
	GIT_UNUSED(port);
	stream.version = GIT_STREAM_VERSION;
	stream.connect = stream_noop;
	stream.read = stream_read;
	stream.write = stream_write;
	stream.close = stream_noop;
	stream.free = stream_free;
	*out = &stream;
	return 0;
}
#endif

void test_transports_httpclient__initialize(void)
{
#ifdef GIT_HTTP
	git_stream_registration registration = {0};

	registration.version = GIT_STREAM_VERSION;
	registration.init = stream_init;
	cl_git_pass(git_stream_register(GIT_STREAM_STANDARD, &registration));
	cl_git_pass(git_http_client_new(&client, NULL));
	cl_git_pass(git_net_url_parse(&url, "http://localhost/"));
#else
	cl_skip();
#endif
}

void test_transports_httpclient__cleanup(void)
{
#ifdef GIT_HTTP
	git_http_response_dispose(&response);
	git_net_url_dispose(&url);
	git_http_client_free(client);
	cl_git_pass(git_stream_register(GIT_STREAM_STANDARD, NULL));
#endif
}

void test_transports_httpclient__reads_final_response_after_early_hints(void)
{
#ifdef GIT_HTTP
	git_http_request request = {0};
	char body[3] = {0};

	reply = "HTTP/1.1 103 Early Hints\r\nLink: </style.css>; rel=preload\r\n\r\n"
	        "HTTP/1.1 103 Early Hints\r\nLink: </app.js>; rel=preload\r\n\r\n"
	        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
	request.method = GIT_HTTP_METHOD_GET;
	request.url = &url;

	cl_git_pass(git_http_client_send_request(client, &request));
	cl_assert(git_http_client_read_response(&response, client) >= 0);
	cl_assert_equal_i(GIT_HTTP_STATUS_OK, response.status);
	cl_assert_equal_i(2, git_http_client_read_body(client, body, sizeof(body) - 1));
	cl_assert_equal_s("ok", body);
#endif
}

void test_transports_httpclient__waits_for_continue_after_early_hints(void)
{
#ifdef GIT_HTTP
	git_http_request request = {0};

	reply = "HTTP/1.1 103 Early Hints\r\nLink: </style.css>; rel=preload\r\n\r\n"
	        "HTTP/1.1 100 Continue\r\n\r\n";
	request.method = GIT_HTTP_METHOD_POST;
	request.url = &url;
	request.expect_continue = 1;
	request.content_length = 2;

	cl_git_pass(git_http_client_send_request(client, &request));
	cl_assert(!git_http_client_has_response(client));
	cl_git_pass(git_http_client_send_body(client, "ok", 2));

	reply = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
	cl_assert(git_http_client_read_response(&response, client) >= 0);
	cl_assert_equal_i(GIT_HTTP_STATUS_OK, response.status);
#endif
}
