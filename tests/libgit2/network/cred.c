#include "clar_libgit2.h"

#include "git2/cred_helpers.h"
#include "git2/sys/credential.h"

void test_network_cred__stock_userpass_validates_args(void)
{
	git_credential_userpass_payload payload = {0};

	cl_git_fail(git_credential_userpass(NULL, NULL, NULL, 0, NULL));

	payload.username = "user";
	cl_git_fail(git_credential_userpass(NULL, NULL, NULL, 0, &payload));

	payload.username = NULL;
	payload.username = "pass";
	cl_git_fail(git_credential_userpass(NULL, NULL, NULL, 0, &payload));
}

void test_network_cred__stock_userpass_validates_that_method_is_allowed(void)
{
	git_credential *cred;
	git_credential_userpass_payload payload = {"user", "pass"};

	cl_git_fail(git_credential_userpass(&cred, NULL, NULL, 0, &payload));
	cl_git_pass(git_credential_userpass(&cred, NULL, NULL, GIT_CREDENTIAL_USERPASS_PLAINTEXT, &payload));
	git_credential_free(cred);
}

void test_network_cred__stock_userpass_properly_handles_username_in_url(void)
{
	git_credential *cred;
	git_credential_userpass_payload payload = {"alice", "password"};

	cl_git_pass(git_credential_userpass(&cred, NULL, NULL, GIT_CREDENTIAL_USERPASS_PLAINTEXT, &payload));
	cl_assert_equal_s("alice", git_credential_get_username(cred));
	git_credential_free(cred);

	cl_git_pass(git_credential_userpass(&cred, NULL, "bob", GIT_CREDENTIAL_USERPASS_PLAINTEXT, &payload));
	cl_assert_equal_s("alice", git_credential_get_username(cred));
	git_credential_free(cred);

	payload.username = NULL;
	cl_git_pass(git_credential_userpass(&cred, NULL, "bob", GIT_CREDENTIAL_USERPASS_PLAINTEXT, &payload));
	cl_assert_equal_s("bob", git_credential_get_username(cred));
	git_credential_free(cred);
}

static int ssh_sk_sign_cb(
	LIBSSH2_SESSION *session,
	LIBSSH2_SK_SIG_INFO *sig_info,
	const unsigned char *data, size_t data_len,
	int algorithm, uint8_t flags,
	const char *application,
	const unsigned char *key_handle, size_t handle_len,
	void **abstract)
{
	GIT_UNUSED(session);
	GIT_UNUSED(sig_info);
	GIT_UNUSED(data);
	GIT_UNUSED(data_len);
	GIT_UNUSED(algorithm);
	GIT_UNUSED(flags);
	GIT_UNUSED(application);
	GIT_UNUSED(key_handle);
	GIT_UNUSED(handle_len);
	GIT_UNUSED(abstract);

	return -1;
}

void test_network_cred__ssh_sk(void)
{
	git_credential *cred = NULL;

#ifdef GIT_SSH_LIBSSH2_SK_CREDENTIALS
	git_credential_ssh_sk *sk;
	int payload;

	cl_git_pass(git_credential_ssh_sk_new(&cred, "alice", NULL,
		"private", NULL, ssh_sk_sign_cb, &payload));
	cl_assert_equal_i(GIT_CREDENTIAL_SSH_SK, cred->credtype);
	cl_assert_equal_s("alice", git_credential_get_username(cred));

	sk = (git_credential_ssh_sk *)cred;
	cl_assert_equal_p(NULL, sk->publickey);
	cl_assert_equal_s("private", sk->privatekey);
	cl_assert_equal_p(NULL, sk->passphrase);
	cl_assert(sk->sign_callback == ssh_sk_sign_cb);
	cl_assert_equal_p(&payload, sk->payload);
	git_credential_free(cred);

	cl_git_pass(git_credential_ssh_sk_new(&cred, "alice", "public",
		"private", "passphrase", ssh_sk_sign_cb, NULL));

	sk = (git_credential_ssh_sk *)cred;
	cl_assert_equal_s("public", sk->publickey);
	cl_assert_equal_s("private", sk->privatekey);
	cl_assert_equal_s("passphrase", sk->passphrase);
	git_credential_free(cred);
#else
	cl_git_fail(git_credential_ssh_sk_new(&cred, "alice", NULL,
		"private", NULL, ssh_sk_sign_cb, NULL));
	cl_assert_equal_p(NULL, cred);
#endif
}
