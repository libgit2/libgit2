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

/*
 * git_lfs_error_callback_set() is not exposed through any public
 * libgit2_fork header (only linked with external linkage from
 * lfs_filter.c), so declare it locally here the same way embedders
 * such as OVMS do.
 */
typedef void (*git_lfs_error_cb)(
        const char *path, const char *oid, const char *message,
        void *payload);
extern void git_lfs_error_callback_set(git_lfs_error_cb cb, void *payload);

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

/* Set by blackhole_server() right after it accepts the client's
 * connection (i.e. once the request is genuinely blocked waiting for
 * a response that will never come), and read by the main thread to
 * know it is now safe to request cancellation without racing the
 * client thread's connection setup. */
static git_atomic32 blackhole_connection_accepted;

/* Set by the credentials-capturing server from its accept thread; only
 * ever written once per test before the client-side request completes,
 * and only read after joining that thread, so no extra locking is
 * needed. */
static char captured_authorization[512];

static void reset_captured_authorization(void)
{
	captured_authorization[0] = '\0';
}

/* Set by test_lfs_transfer_error_cb() (invoked synchronously from
 * within lfs_transfer() on the background client thread, before
 * git_thread_join() returns), and only read after that join completes,
 * so no extra locking is needed. */
static int transfer_error_cb_invoked;

static void test_lfs_transfer_error_cb(
        const char *path, const char *oid, const char *message,
        void *payload)
{
	GIT_UNUSED(path);
	GIT_UNUSED(oid);
	GIT_UNUSED(message);
	GIT_UNUSED(payload);
	transfer_error_cb_invoked = 1;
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
		git_atomic32_set(&blackhole_connection_accepted, 1);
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
		git_atomic32_set(&blackhole_connection_accepted, 1);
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
	transfer_error_cb_invoked = 0;
	git_atomic32_set(&blackhole_connection_accepted, 0);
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
	/* Always unregister: leaving a stale callback pointing at this
	 * test's stack frame would be observed (use-after-return) by any
	 * later LFS transfer failure elsewhere in the process. */
	git_lfs_error_callback_set(NULL, NULL);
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
 * Windows thread procedure internally.
 *
 * NOTE: lfs_transfer() (the actual network transfer) is wired as the
 * filter's `cleanup` callback, which libgit2 only invokes from
 * git_filter_list_free() - never from apply_to_buffer()/apply_to_data()
 * /stream_buffer(). So git_filter_list_apply_to_buffer() alone never
 * touches the network at all; it just runs lfs_insert_id() (the
 * `apply` stage), which parses the pointer file text and returns
 * almost instantly. To actually exercise (and be able to cancel) the
 * blocking network transfer, git_filter_list_free() must be called
 * from this same background thread, immediately after apply_to_buffer()
 * succeeds. */
static void *apply_smudge_in_background(void *param)
{
	struct smudge_thread_args *args = (struct smudge_thread_args *)param;
	git_buf out = GIT_BUF_INIT;

	args->result = git_filter_list_apply_to_buffer(
	        &out, args->fl, args->pointer, strlen(args->pointer));
	git_buf_dispose(&out);

	/* Triggers the filter's `cleanup` callback (lfs_transfer()),
	 * which performs the actual (blocking, cancellable) network
	 * download. */
	git_filter_list_free(args->fl);
	args->fl = NULL;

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
 * Both the filter-apply call AND the git_filter_list_free() call are
 * made on a background thread: lfs_transfer() (the actual network
 * transfer) is wired as the filter's `cleanup` callback, which
 * libgit2 only invokes from git_filter_list_free(), not from
 * apply_to_buffer(). Doing the free() on the main thread instead
 * would block it synchronously for the lifetime of the (blocked)
 * download, making it impossible to arm cancellation while the
 * request is in flight.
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

	git_lfs_error_callback_set(test_lfs_transfer_error_cb, NULL);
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

	/* Wait for the client to actually establish its connection to
	 * the blackhole server (i.e. for the request to genuinely be
	 * blocked waiting on a response) before requesting cancellation.
	 * A fixed sleep here would race under system load (e.g. when run
	 * as part of the full test suite, where scheduling the client
	 * thread can be delayed well past any short fixed duration),
	 * intermittently cancelling before the download is actually in
	 * flight and so never triggering the code path under test. Poll
	 * with a generous bound (10s) rather than hanging forever if the
	 * connection is never made for some other reason. */
	{
		int waited_ms = 0;
		while (!git_atomic32_get(&blackhole_connection_accepted) &&
		       waited_ms < 10000) {
#ifdef _WIN32
			Sleep(10);
#else
			usleep(10000);
#endif
			waited_ms += 10;
		}
		cl_assert_(git_atomic32_get(&blackhole_connection_accepted),
		        "timed out waiting for blackhole server to accept "
		        "the client connection");
	}

	git_lfs_cancel_set(1);

	/* If cancellation is not honored promptly, this call hangs for the
	 * lifetime of the test run rather than failing cleanly; that is an
	 * intentional trade-off shared with
	 * tests/libgit2/online/ssh_timeout.c's blackhole-server pattern, so
	 * a regression here surfaces as a hung/timed-out test run. */
	cl_git_pass(git_thread_join(&client_thread, NULL));

	/*
	 * NOTE: lfs_transfer() is registered as the filter's `cleanup`
	 * callback, which is declared `void` in libgit2's filter vtable;
	 * nothing it does (success, failure, or cancellation) can change
	 * git_filter_list_apply_to_buffer()'s own return value, since
	 * lfs_insert_id() (the actual `apply` callback) already returned
	 * success once the pointer file was parsed, before the network
	 * transfer even starts. So `args.result` is *always* 0 here and
	 * cannot be used to detect cancellation; the LFS transfer-error
	 * callback (registered above) is the only channel lfs_transfer()
	 * uses to report a failed/cancelled transfer synchronously back
	 * to the caller, so assert on that instead.
	 */
	cl_assert(transfer_error_cb_invoked);

	stop_local_server();
	git_lfs_cancel_set(0);
}

#endif /* GIT_LFS */
