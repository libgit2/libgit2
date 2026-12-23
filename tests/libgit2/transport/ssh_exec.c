#include "clar_libgit2.h"
#include "git2/sys/remote.h"
#include "git2/sys/transport.h"
#include "futils.h"


void test_transport_ssh_exec__reject_injection_username(void)
{
#ifndef GIT_SSH_EXEC
	cl_skip();
#else
	git_remote *remote;
	git_repository *repo;
	git_transport *transport;
	const char *url = "-oProxyCommand=git@somehost:somepath";
	git_remote_connect_options opts = GIT_REMOTE_CONNECT_OPTIONS_INIT;


	cl_git_pass(git_repository_init(&repo, "./transport-username", 0));
	cl_git_pass(git_remote_create(&remote, repo, "test",
				      cl_fixture("testrepo.git")));
	cl_git_pass(git_transport_new(&transport, remote, url));
	cl_git_fail_with(-1, transport->connect(transport, url,
						GIT_SERVICE_UPLOADPACK_LS, &opts));

	transport->free(transport);
	git_remote_free(remote);
	git_repository_free(repo);
#endif
}

void test_transport_ssh_exec__reject_injection_hostname(void)
{
#ifndef GIT_SSH_EXEC
	cl_skip();
#else
	git_remote *remote;
	git_repository *repo;
	git_transport *transport;
	const char *url = "-oProxyCommand=somehost:somepath-hostname";
	git_remote_connect_options opts = GIT_REMOTE_CONNECT_OPTIONS_INIT;


	cl_git_pass(git_repository_init(&repo, "./transport-hostname", 0));
	cl_git_pass(git_remote_create(&remote, repo, "test",
				      cl_fixture("testrepo.git")));
	cl_git_pass(git_transport_new(&transport, remote, url));
	cl_git_fail_with(-1, transport->connect(transport, url,
						GIT_SERVICE_UPLOADPACK_LS, &opts));

	transport->free(transport);
	git_remote_free(remote);
	git_repository_free(repo);
#endif
}

void test_transport_ssh_exec__reject_injection_path(void)
{
#ifndef GIT_SSH_EXEC
	cl_skip();
#else
	git_remote *remote;
	git_repository *repo;
	git_transport *transport;
	const char *url = "git@somehost:-somepath";
	git_remote_connect_options opts = GIT_REMOTE_CONNECT_OPTIONS_INIT;


	cl_git_pass(git_repository_init(&repo, "./transport-path", 0));
	cl_git_pass(git_remote_create(&remote, repo, "test",
				      cl_fixture("testrepo.git")));
	cl_git_pass(git_transport_new(&transport, remote, url));
	cl_git_fail_with(-1, transport->connect(transport, url,
						GIT_SERVICE_UPLOADPACK_LS, &opts));

	transport->free(transport);
	git_remote_free(remote);
	git_repository_free(repo);
#endif
}

void test_transport_ssh_exec__sshcommand_config_accepts_arguments(void)
{
#if !defined(GIT_SSH_EXEC) || defined(GIT_WIN32)
	cl_skip();
#else
	git_remote *remote;
	git_repository *repo;
	git_transport *transport;
	git_str actual = GIT_STR_INIT;
	char *orig_ssh_command = cl_getenv("GIT_SSH_COMMAND");
	char *orig_ssh = cl_getenv("GIT_SSH");
	const char *url = "git@somehost:some path;exit";
	git_remote_connect_options opts = GIT_REMOTE_CONNECT_OPTIONS_INIT;
	int error;

	cl_git_mkfile("fake-ssh.sh",
		"for arg; do echo \"$arg\"; done >fake-ssh.out\n");

	cl_git_pass(git_repository_init(&repo, "./transport-sshcommand", 0));
	cl_repo_set_string(repo, "core.sshcommand",
		"sh ./fake-ssh.sh -o 'Some Option=yes'");
	cl_git_pass(git_remote_create(&remote, repo, "test",
				      cl_fixture("testrepo.git")));
	cl_git_pass(git_transport_new(&transport, remote, url));

	cl_setenv("GIT_SSH_COMMAND", NULL);
	cl_setenv("GIT_SSH", NULL);

	/* The fake command exits without speaking the git protocol. */
	error = transport->connect(transport, url,
				   GIT_DIRECTION_FETCH, &opts);

	cl_setenv("GIT_SSH_COMMAND", orig_ssh_command);
	cl_setenv("GIT_SSH", orig_ssh);
	git__free(orig_ssh_command);
	git__free(orig_ssh);

	cl_git_fail(error);
	cl_git_pass(git_futils_readbuffer(&actual, "fake-ssh.out"));
	cl_assert_equal_s(
		"-o\nSome Option=yes\ngit@somehost\n"
		"git-upload-pack 'some path;exit'\n", actual.ptr);

	git_str_dispose(&actual);
	transport->free(transport);
	git_remote_free(remote);
	git_repository_free(repo);
	cl_must_pass(p_unlink("fake-ssh.sh"));
	cl_must_pass(p_unlink("fake-ssh.out"));
#endif
}
