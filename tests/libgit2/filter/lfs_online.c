#include "clar_libgit2.h"
#include "posix.h"
#include "filter.h"
#include "git2/sys/filter.h"
#include "thread.h"

#ifndef _WIN32
# include <sys/socket.h>
# include <netinet/in.h>
# include <arpa/inet.h>
# include <pthread.h>
# include <unistd.h>
#else
# include <winsock2.h>
# include <ws2tcpip.h>
#endif

#ifdef GIT_LFS

/*
 * This suite exercises the LFS filter's cURL requests against a local,
 * loopback-only (127.0.0.1) TCP server. It does not touch the real
 * network or any external LFS/Hugging Face service, so it is hermetic
 * and safe to run unconditionally (unlike tests/libgit2/online, which
 * targets real remote hosts). The server plumbing mirrors the
 * "blackhole" pattern already used by
 * tests/libgit2/online/ssh_timeout.c.
 */

static git_repository *g_repo = NULL;

#ifdef _WIN32
static SOCKET server_socket = INVALID_SOCKET;
#else
static int server_socket = -1;
#endif
static int server_port = 0;
#ifndef _WIN32
static pthread_t server_thread;
#else
static HANDLE server_thread;
#endif
static git_atomic32 server_running;

/* Set by the credentials-capturing server from its accept thread; only
 * ever written once per test before the client-side request completes,
 * and only read after joining that thread, so no extra locking is
 * needed. */
static char captured_authorization[512];

static void reset_captured_authorization(void)
{
	captured_authorization[0] = '\0';
}

static int start_local_server(void)
{
	struct sockaddr_in addr;
#ifdef _WIN32
	int addr_len = sizeof(addr);
#else
	socklen_t addr_len = sizeof(addr);
#endif
	int opt = 1;

#ifdef _WIN32
	WSADATA wsa_data;
	WSAStartup(MAKEWORD(2, 2), &wsa_data);
#endif

	server_socket = socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
	if (server_socket == INVALID_SOCKET)
		return -1;
#else
	if (server_socket < 0)
		return -1;
#endif

#ifdef _WIN32
	setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR,
	        (const char *)&opt, sizeof(opt));
#else
	setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR,
	        &opt, sizeof(opt));
#endif

	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = inet_addr("127.0.0.1");
	addr.sin_port = 0; /* let the OS choose a free port */

	if (bind(server_socket, (struct sockaddr *)&addr, sizeof(addr)) < 0)
		goto on_error;

	if (listen(server_socket, 5) < 0)
		goto on_error;

	if (getsockname(server_socket, (struct sockaddr *)&addr, &addr_len) < 0)
		goto on_error;
	server_port = ntohs(addr.sin_port);

	return 0;

on_error:
#ifdef _WIN32
	closesocket(server_socket);
	server_socket = INVALID_SOCKET;
#else
	close(server_socket);
	server_socket = -1;
#endif
	return -1;
}

static void stop_local_server(void)
{
	git_atomic32_set(&server_running, 0);

#ifdef _WIN32
	if (server_socket != INVALID_SOCKET) {
		closesocket(server_socket);
		if (server_thread)
			WaitForSingleObject(server_thread, INFINITE);
		server_socket = INVALID_SOCKET;
	}
	WSACleanup();
#else
	if (server_socket >= 0) {
		close(server_socket);
		pthread_join(server_thread, NULL);
		server_socket = -1;
	}
#endif
}

/*
 * Accepts exactly one connection, reads until the end of the request
 * headers (or the buffer is exhausted), extracts the "Authorization"
 * header line (if any) into captured_authorization, replies with a
 * minimal Git LFS batch response containing no actions (equivalent to
 * "object already present on the server"), then closes the connection.
 *
 * lfs_upload_object() treats a batch response with no "upload" action
 * as a successful no-op, so the clean-direction filter application that
 * triggers this request is expected to succeed either way; this server
 * exists purely to observe what the client sent, not to implement the
 * real Git LFS protocol.
 */
#ifdef _WIN32
static DWORD WINAPI credentials_capture_server(LPVOID param)
#else
static void *credentials_capture_server(void *param)
#endif
{
	static const char body[] = "{}";
	char response[256];
	char request[4096];
	int request_len = 0;
#ifdef _WIN32
	SOCKET client_socket;
#else
	int client_socket;
#endif
	struct sockaddr_in client_addr;
#ifdef _WIN32
	int client_len = sizeof(client_addr);
#else
	socklen_t client_len = sizeof(client_addr);
#endif

	GIT_UNUSED(param);

	git_atomic32_set(&server_running, 1);

	client_socket = accept(server_socket,
	        (struct sockaddr *)&client_addr, &client_len);
#ifdef _WIN32
	if (client_socket == INVALID_SOCKET)
		return 0;
#else
	if (client_socket < 0)
		return NULL;
#endif

	/* Best-effort read of the request headers; the client always sends
	 * them before any body, and our canned response does not depend on
	 * the body, so a single recv() of a generously sized buffer is
	 * sufficient for the JSON batch POST this test issues. */
	request_len = recv(client_socket, request, sizeof(request) - 1, 0);
	if (request_len > 0) {
		char *auth = request;
		request[request_len] = '\0';
		auth = strstr(request, "Authorization:");
		if (auth) {
			char *line_end = strstr(auth, "\r\n");
			size_t len = line_end ? (size_t)(line_end - auth)
			                       : strlen(auth);
			if (len >= sizeof(captured_authorization))
				len = sizeof(captured_authorization) - 1;
			memcpy(captured_authorization, auth, len);
			captured_authorization[len] = '\0';
		}
	}

	snprintf(response, sizeof(response),
	        "HTTP/1.1 200 OK\r\n"
	        "Content-Type: application/vnd.git-lfs+json\r\n"
	        "Content-Length: %d\r\n"
	        "Connection: close\r\n"
	        "\r\n"
	        "%s",
	        (int)strlen(body), body);
	send(client_socket, response, (int)strlen(response), 0);

#ifdef _WIN32
	closesocket(client_socket);
	return 0;
#else
	close(client_socket);
	return NULL;
#endif
}

/* Accepts connections but never responds, so any request made against
 * it blocks until the client gives up (timeout) or is cancelled. */
#ifdef _WIN32
static DWORD WINAPI blackhole_server(LPVOID param)
#else
static void *blackhole_server(void *param)
#endif
{
#ifdef _WIN32
	SOCKET client_socket;
#else
	int client_socket;
#endif
	struct sockaddr_in client_addr;
#ifdef _WIN32
	int client_len = sizeof(client_addr);
#else
	socklen_t client_len = sizeof(client_addr);
#endif

	GIT_UNUSED(param);

	git_atomic32_set(&server_running, 1);

	while (git_atomic32_get(&server_running)) {
#ifdef _WIN32
		client_socket = accept(server_socket,
		        (struct sockaddr *)&client_addr, &client_len);
		if (client_socket == INVALID_SOCKET)
			break;
		/* Never reply; keep the connection open until the test
		 * tears the server down. */
		while (git_atomic32_get(&server_running))
			Sleep(50);
		closesocket(client_socket);
#else
		client_socket = accept(server_socket,
		        (struct sockaddr *)&client_addr, &client_len);
		if (client_socket < 0)
			break;
		while (git_atomic32_get(&server_running))
			usleep(50000);
		close(client_socket);
#endif
	}

#ifdef _WIN32
	return 0;
#else
	return NULL;
#endif
}

void test_filter_lfs_online__initialize(void)
{
	g_repo = cl_git_sandbox_init("empty_standard_repo");
	git_lfs_cancel_set(0);
	git_lfs_credentials_clear();
	reset_captured_authorization();
	server_socket =
#ifdef _WIN32
	        INVALID_SOCKET;
#else
	        -1;
#endif
	server_port = 0;
}

void test_filter_lfs_online__cleanup(void)
{
	stop_local_server();
	git_lfs_cancel_set(0);
	git_lfs_credentials_clear();
	cl_git_sandbox_cleanup();
	g_repo = NULL;
}

static git_filter *lfs_filter_or_skip(void)
{
	git_filter *lfs = git_filter_lookup(GIT_FILTER_LFS);
	if (!lfs)
		cl_skip();
	return lfs;
}

static void set_origin_to_local_server(const char *path)
{
	git_remote *remote = NULL;
	char url[128];
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/%s", server_port, path);

	cl_git_pass(git_remote_create(&remote, g_repo, "origin", url));
	git_remote_free(remote);
}

/* Regression/behavior test for lfs_apply_credentials(): when credentials
 * have been configured via git_lfs_credentials_set(), the LFS batch
 * request issued by the clean-direction (upload-attempt) filter stage
 * must carry them as an HTTP Basic "Authorization" header. */
void test_filter_lfs_online__credentials_sent_as_basic_auth_header(void)
{
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	const char *in = "hello world\n";
	char expected_prefix[] = "Authorization: Basic ";

	cl_git_pass(start_local_server());
#ifdef _WIN32
	server_thread = CreateThread(
	        NULL, 0, credentials_capture_server, NULL, 0, NULL);
	cl_assert(server_thread != NULL);
#else
	cl_git_pass(pthread_create(
	        &server_thread, NULL, credentials_capture_server, NULL));
#endif

	set_origin_to_local_server("credentials-test.git");
	git_lfs_credentials_set("alice", "s3cr3t");

	cl_git_pass(git_filter_list_new(&fl, g_repo, GIT_FILTER_TO_ODB, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));
	cl_git_pass(git_filter_list_apply_to_buffer(&out, fl, in, strlen(in)));
	git_filter_list_free(fl);
	git_buf_dispose(&out);

	stop_local_server();

	cl_assert_(captured_authorization[0] != '\0',
	        "server did not observe an Authorization header");
	cl_assert_(git__strncmp(
	                   captured_authorization, expected_prefix,
	                   strlen(expected_prefix)) == 0,
	        captured_authorization);

	git_lfs_credentials_clear();
}

/* Companion negative-control test: with no credentials configured, the
 * same request must NOT carry an Authorization header. */
void test_filter_lfs_online__no_credentials_means_no_auth_header(void)
{
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	const char *in = "hello world\n";

	cl_git_pass(start_local_server());
#ifdef _WIN32
	server_thread = CreateThread(
	        NULL, 0, credentials_capture_server, NULL, 0, NULL);
	cl_assert(server_thread != NULL);
#else
	cl_git_pass(pthread_create(
	        &server_thread, NULL, credentials_capture_server, NULL));
#endif

	set_origin_to_local_server("no-credentials-test.git");
	git_lfs_credentials_clear();

	cl_git_pass(git_filter_list_new(&fl, g_repo, GIT_FILTER_TO_ODB, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));
	cl_git_pass(git_filter_list_apply_to_buffer(&out, fl, in, strlen(in)));
	git_filter_list_free(fl);
	git_buf_dispose(&out);

	stop_local_server();

	cl_assert_equal_s("", captured_authorization);
}

struct smudge_thread_args {
	git_filter_list *fl;
	const char *pointer;
	int result;
};

/* Must match git_thread_create()'s portable void *(*)(void *) signature
 * on every platform; the win32 git_thread shim wraps this into a real
 * Windows thread procedure internally. */
static void *apply_smudge_in_background(void *param)
{
	struct smudge_thread_args *args = (struct smudge_thread_args *)param;
	git_buf out = GIT_BUF_INIT;

	args->result = git_filter_list_apply_to_buffer(
	        &out, args->fl, args->pointer, strlen(args->pointer));
	git_buf_dispose(&out);

	return NULL;
}

/*
 * Regression test for cancellation while a smudge/download request is
 * blocked waiting on the network: lfs_transfer()'s cURL handles arm
 * CURLOPT_XFERINFOFUNCTION (with CURLOPT_NOPROGRESS disabled), which
 * polls git_lfs_cancel_get() and aborts the transfer once set, even
 * when no bytes have moved yet. Before that wiring exists/regresses,
 * this request would instead block until CURLOPT_LOW_SPEED_TIME (30s)
 * or an OS-level connection timeout.
 *
 * The filter apply call is made on a background thread because
 * lfs_transfer() runs synchronously as part of it (see the "cleanup"
 * stage) and would otherwise block this test's only thread, making it
 * impossible to arm cancellation while the request is in flight.
 */
void test_filter_lfs_online__smudge_cancellation_interrupts_blocked_download(void)
{
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	const char *pointer =
	        "version https://git-lfs.github.com/spec/v1\n"
	        "oid sha256:0000000000000000000000000000000000000000000000000000000000000000\n"
	        "size 12\n";
	struct smudge_thread_args args = { 0 };
	git_thread client_thread;

	cl_git_pass(start_local_server());
#ifdef _WIN32
	server_thread = CreateThread(NULL, 0, blackhole_server, NULL, 0, NULL);
	cl_assert(server_thread != NULL);
#else
	cl_git_pass(pthread_create(&server_thread, NULL, blackhole_server, NULL));
#endif

	set_origin_to_local_server("blackhole-test.git");

	cl_git_pass(git_filter_list_new(&fl, g_repo, GIT_FILTER_TO_WORKTREE, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	args.fl = fl;
	args.pointer = pointer;
	args.result = 0;

	cl_git_pass(git_thread_create(
	        &client_thread, apply_smudge_in_background, &args));

	/* Give the client time to connect and start blocking on the
	 * blackhole server's (non-)response before requesting
	 * cancellation. */
#ifdef _WIN32
	Sleep(300);
#else
	usleep(300000);
#endif
	git_lfs_cancel_set(1);

	/* If cancellation is not honored promptly, this call hangs for the
	 * lifetime of the test run rather than failing cleanly; that is an
	 * intentional trade-off shared with
	 * tests/libgit2/online/ssh_timeout.c's blackhole-server pattern, so
	 * a regression here surfaces as a hung/timed-out test run. */
	cl_git_pass(git_thread_join(&client_thread, NULL));

	cl_assert(args.result != 0);

	git_filter_list_free(fl);
	stop_local_server();
	git_lfs_cancel_set(0);
}

#endif /* GIT_LFS */
