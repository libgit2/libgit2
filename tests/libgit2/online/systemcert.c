#include "clar_libgit2.h"

#include "git2/clone.h"
#include "str.h"
#include "streams/openssl.h"

/*
 * OpenSSL only knows the certificates in its own default locations.
 * Hide those, like a build of OpenSSL that is not set up for the system.
 */

#define SYSTEM_CERT_URL "https://github.com/libgit2/TestGitRepository"

#define CUSTOM_CERT_DIR "certs"
#define CUSTOM_CERT_FILE "two.pem"

#ifdef GIT_HTTPS_OPENSSL
static git_repository *g_repo;
static char *orig_cert_file;
static char *orig_cert_dir;
#endif

void test_online_systemcert__initialize(void)
{
#ifdef GIT_HTTPS_OPENSSL
	g_repo = NULL;

	orig_cert_file = cl_getenv("SSL_CERT_FILE");
	orig_cert_dir = cl_getenv("SSL_CERT_DIR");

	cl_setenv("SSL_CERT_FILE", "/nonexistent");
	cl_setenv("SSL_CERT_DIR", "/nonexistent");

	cl_git_pass(git_openssl__reset_context());
#endif
}

void test_online_systemcert__cleanup(void)
{
#ifdef GIT_HTTPS_OPENSSL
	if (g_repo) {
		git_repository_free(g_repo);
		g_repo = NULL;
	}

	cl_fixture_cleanup("./cloned");
	cl_fixture_cleanup(CUSTOM_CERT_DIR);

	cl_setenv("SSL_CERT_FILE", orig_cert_file);
	cl_setenv("SSL_CERT_DIR", orig_cert_dir);

	git__free(orig_cert_file);
	git__free(orig_cert_dir);

	git_openssl__reset_context();
#endif
}

void test_online_systemcert__custom_location(void)
{
#ifdef GIT_HTTPS_OPENSSL
	git_str file = GIT_STR_INIT;

	cl_fixture_sandbox(CUSTOM_CERT_DIR);

	cl_git_pass(git_str_joinpath(&file, clar_sandbox_path(),
		CUSTOM_CERT_DIR "/" CUSTOM_CERT_FILE));
	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_SSL_CERT_LOCATIONS,
		file.ptr, NULL));

	cl_git_fail_with(GIT_ECERTIFICATE,
		git_clone(&g_repo, SYSTEM_CERT_URL, "./cloned", NULL));

	git_str_dispose(&file);
#endif
}

void test_online_systemcert__default(void)
{
#if defined(GIT_HTTPS_APPLE_SECTRUST)
	cl_git_pass(git_clone(&g_repo, SYSTEM_CERT_URL, "./cloned", NULL));
#elif defined(GIT_HTTPS_OPENSSL)
	cl_git_fail_with(GIT_ECERTIFICATE,
		git_clone(&g_repo, SYSTEM_CERT_URL, "./cloned", NULL));
#endif
}
