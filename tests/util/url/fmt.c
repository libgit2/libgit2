#include "clar_libgit2.h"
#include "net.h"

static git_net_url url;
static git_str buf;

void test_url_fmt__initialize(void)
{
	memset(&url, 0, sizeof(url));
	git_str_init(&buf, 0);
}

void test_url_fmt__cleanup(void)
{
	git_net_url_dispose(&url);
	git_str_dispose(&buf);
}

static void assert_roundtrip(const char *given, const char *expected)
{
	git_net_url reparsed = GIT_NET_URL_INIT;

	git_net_url_dispose(&url);
	git_str_clear(&buf);

	cl_git_pass(git_net_url_parse(&url, given));
	cl_git_pass(git_net_url_fmt(&buf, &url));
	cl_assert_equal_s(expected, buf.ptr);

	cl_git_pass(git_net_url_parse(&reparsed, buf.ptr));
	cl_assert_equal_s(url.host, reparsed.host);
	cl_assert_equal_s(url.username, reparsed.username);
	cl_assert_equal_s(url.password, reparsed.password);
	cl_assert_equal_s(url.path, reparsed.path);
	cl_assert_equal_s(url.query, reparsed.query);

	git_net_url_dispose(&reparsed);
}

void test_url_fmt__simple(void)
{
	assert_roundtrip("https://example.com/repo.git",
		"https://example.com/repo.git");
	assert_roundtrip("https://user@example.com:8443/repo.git",
		"https://user@example.com:8443/repo.git");
	assert_roundtrip("https://user:pass@example.com/repo.git",
		"https://user:pass@example.com/repo.git");
}

void test_url_fmt__userinfo_subdelims_are_not_encoded(void)
{
	assert_roundtrip("https://a-b.c_d~e@example.com/",
		"https://a-b.c_d~e@example.com/");
}

void test_url_fmt__userinfo_delimiters_are_encoded(void)
{
	/* a decoded `@` must not change which part is the host */
	assert_roundtrip("http://attacker%40internal.example:x@example.com/r.git",
		"http://attacker%40internal.example:x@example.com/r.git");
	cl_assert_equal_s("example.com", url.host);

	assert_roundtrip("https://us%3aer:p%40ss%3a%2f%3f%23%25@example.com/",
		"https://us%3Aer:p%40ss%3A%2F%3F%23%25@example.com/");
	cl_assert_equal_s("us:er", url.username);
	cl_assert_equal_s("p@ss:/?#%", url.password);

	assert_roundtrip("https://user%20name:pass%c3%a9@example.com/",
		"https://user%20name:pass%C3%A9@example.com/");
}

void test_url_fmt__google_style_username_is_encoded(void)
{
	cl_git_pass(git_net_url_parse(&url,
		"ssh://my.email.address@gmail.com@source.developers.google.com:2022/p/r"));
	cl_git_pass(git_net_url_fmt(&buf, &url));
	cl_assert_equal_s(
		"ssh://my.email.address%40gmail.com@source.developers.google.com:2022/p/r",
		buf.ptr);
}

void test_url_fmt__query_is_preserved(void)
{
	assert_roundtrip("https://example.com/r.git?a=b%26c&d=%3d%20e",
		"https://example.com/r.git?a=b%26c&d=%3d%20e");
	cl_assert_equal_s("a=b%26c&d=%3d%20e", url.query);

	cl_git_pass(git_str_sets(&buf, ""));
	cl_git_pass(git_net_url_fmt_path(&buf, &url));
	cl_assert_equal_s("/r.git?a=b%26c&d=%3d%20e", buf.ptr);
}
