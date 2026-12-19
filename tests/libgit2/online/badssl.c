#include "clar_libgit2.h"

#include "git2/clone.h"

static git_repository *g_repo;

#ifdef GIT_HTTPS
static bool g_has_ssl = true;
#else
static bool g_has_ssl = false;
#endif

static int cert_check_assert_invalid(git_cert *cert, int valid, const char* host, void *payload)
{
	GIT_UNUSED(cert); GIT_UNUSED(host); GIT_UNUSED(payload);

	cl_assert_equal_i(0, valid);

	return GIT_ECERTIFICATE;
}

/*
 * badssl.com sometimes drops a connection before sending its certificate,
 * which says nothing about how the certificate is treated.
 * Especially when the connection offer a large TLS key share (like ML-KEM key)
 * Let's just retry for now.
 */
static int clone_with_retries(const char *url, const git_clone_options *opts)
{
	int error = 0, i;

	for (i = 0; i < 10; i++) {
		error = git_clone(&g_repo, url, "./fake", opts);

		if (!error || error == GIT_ECERTIFICATE)
			break;
	}

	return error;
}

void test_online_badssl__expired(void)
{
	git_clone_options opts = GIT_CLONE_OPTIONS_INIT;
	opts.fetch_opts.callbacks.certificate_check = cert_check_assert_invalid;

	if (!g_has_ssl)
		cl_skip();

	cl_git_fail_with(GIT_ECERTIFICATE,
			 clone_with_retries("https://expired.badssl.com/fake.git", NULL));

	cl_git_fail_with(GIT_ECERTIFICATE,
			 clone_with_retries("https://expired.badssl.com/fake.git", &opts));
}

void test_online_badssl__wrong_host(void)
{
	git_clone_options opts = GIT_CLONE_OPTIONS_INIT;
	opts.fetch_opts.callbacks.certificate_check = cert_check_assert_invalid;

	if (!g_has_ssl)
		cl_skip();

	cl_git_fail_with(GIT_ECERTIFICATE,
			 clone_with_retries("https://wrong.host.badssl.com/fake.git", NULL));
	cl_git_fail_with(GIT_ECERTIFICATE,
			 clone_with_retries("https://wrong.host.badssl.com/fake.git", &opts));
}

void test_online_badssl__self_signed(void)
{
	git_clone_options opts = GIT_CLONE_OPTIONS_INIT;
	opts.fetch_opts.callbacks.certificate_check = cert_check_assert_invalid;

	if (!g_has_ssl)
		cl_skip();

	cl_git_fail_with(GIT_ECERTIFICATE,
			 clone_with_retries("https://self-signed.badssl.com/fake.git", NULL));
	cl_git_fail_with(GIT_ECERTIFICATE,
			 clone_with_retries("https://self-signed.badssl.com/fake.git", &opts));
}

void test_online_badssl__old_cipher(void)
{
	git_clone_options opts = GIT_CLONE_OPTIONS_INIT;
	opts.fetch_opts.callbacks.certificate_check = cert_check_assert_invalid;

	if (!g_has_ssl)
		cl_skip();

	cl_git_fail(git_clone(&g_repo, "https://rc4.badssl.com/fake.git", "./fake", NULL));
	cl_git_fail(git_clone(&g_repo, "https://rc4.badssl.com/fake.git", "./fake", &opts));
}

void test_online_badssl__sslv3(void)
{
	if (!g_has_ssl)
		cl_skip();

	cl_git_fail(git_clone(&g_repo, "https://mailserv.baehal.com/fake.git", "./fake", NULL));
}
