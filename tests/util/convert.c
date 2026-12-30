#include "clar_libgit2.h"
#include "encoding.h"

static git_encoding_converter converter;
static git_str buf = GIT_STR_INIT;

void test_convert__cleanup(void)
{
	git_encoding_converter_dispose(&converter);
	git_str_dispose(&buf);
}

void test_convert__encoding_names(void)
{
	cl_assert(git_encoding_equal("UTF-8", "utf-8"));
	cl_assert(git_encoding_equal("UTF-8", "utf8"));
	cl_assert(git_encoding_equal("utf16", "UTF-16"));
	cl_assert(git_encoding_equal("ISO-8859-1", "iso-8859-1"));

	cl_assert(!git_encoding_equal("UTF-8", "UTF-16"));
	cl_assert(!git_encoding_equal("UTF-8", "ISO-8859-1"));
	cl_assert(!git_encoding_equal("UTF-8", ""));
	cl_assert(!git_encoding_equal("ISO-8859-1", "ISO8859-1"));
}

void test_convert__unknown_encoding(void)
{
	cl_git_fail_with(GIT_ENOTSUPPORTED, git_encoding_convert(&buf,
		&converter, "a", 1, "UTF-8", "not-an-encoding"));
	cl_git_fail_with(GIT_ENOTSUPPORTED, git_encoding_convert(&buf,
		&converter, "a", 1, "not-an-encoding", "UTF-8"));
	cl_assert_equal_sz(0, buf.size);
}

#ifdef GIT_I18N_ICONV

static void assert_converts(
	const char *expected,
	const char *text,
	const char *to,
	const char *from)
{
	git_str_clear(&buf);
	cl_git_pass(git_encoding_convert(&buf, &converter,
		text, strlen(text), to, from));
	cl_assert_equal_s(expected, buf.ptr);
	cl_assert_equal_sz(strlen(expected), buf.size);
}

static void assert_invalid(
	const char *text,
	const char *to,
	const char *from)
{
	git_str_clear(&buf);
	cl_git_pass(git_str_puts(&buf, "one"));
	cl_git_fail_with(GIT_EINVALID, git_encoding_convert(&buf, &converter,
		text, strlen(text), to, from));
	cl_assert_equal_s("one", buf.ptr);
	cl_assert_equal_sz(3, buf.size);
}

#endif

void test_convert__to_utf8(void)
{
#ifdef GIT_I18N_ICONV
	assert_converts("caf\xc3\xa9", "caf\xe9", "UTF-8", "ISO-8859-1");
	assert_converts("caf\xc3\xa9", "caf\xe9", "UTF-8", "ISO-8859-1");
	assert_converts("caf\xc3\xa9", "caf\xe9", "utf8", "latin-1");
	assert_converts("\xe6\xbc\xa2", "\x8a\xbf", "UTF-8", "Shift_JIS");
	assert_converts("ascii", "ascii", "UTF-8", "ISO-8859-1");
	assert_converts("", "", "UTF-8", "ISO-8859-1");
#else
	cl_skip();
#endif
}

void test_convert__from_utf8(void)
{
#ifdef GIT_I18N_ICONV
	assert_converts("caf\xe9", "caf\xc3\xa9", "ISO-8859-1", "UTF-8");

	/* This ends by returning to ASCII */
	assert_converts("\x1b$B4A\x1b(B", "\xe6\xbc\xa2", "ISO-2022-JP", "UTF-8");
#else
	cl_skip();
#endif
}

void test_convert__appends(void)
{
#ifdef GIT_I18N_ICONV
	cl_git_pass(git_str_puts(&buf, "one "));
	cl_git_pass(git_encoding_convert(&buf, &converter,
		"\xe9", 1, "UTF-8", "ISO-8859-1"));
	cl_assert_equal_s("one \xc3\xa9", buf.ptr);
#else
	cl_skip();
#endif
}

/* The converted text is much longer, so it doesn't fit at first */
void test_convert__grows(void)
{
#ifdef GIT_I18N_ICONV
	char text[5000];
	size_t i;

	memset(text, 0xa4, sizeof(text));
	cl_git_pass(git_encoding_convert(&buf, &converter,
		text, sizeof(text), "UTF-8", "ISO-8859-15"));
	cl_assert_equal_sz(sizeof(text) * 3, buf.size);

	for (i = 0; i < buf.size; i += 3)
		cl_assert(!memcmp(buf.ptr + i, "\xe2\x82\xac", 3));
#else
	cl_skip();
#endif
}

void test_convert__invalid_text(void)
{
#ifdef GIT_I18N_ICONV
	assert_invalid("two \xff\xff", "UTF-8", "EUC-JP");

	/* This ends in the middle of a character */
	assert_invalid("two \x8a", "UTF-8", "Shift_JIS");

	/* The converter still works after a failure */
	assert_converts("\xe6\xbc\xa2", "\x8a\xbf", "UTF-8", "Shift_JIS");
	assert_invalid("\x1b$B4", "UTF-8", "ISO-2022-JP");
	assert_converts("4A", "4A", "UTF-8", "ISO-2022-JP");
#else
	cl_skip();
#endif
}
