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

static void assert_ensures_utf8(const char *expected, const char *text)
{
	git_str_clear(&buf);
	cl_git_pass(git_encoding_ensure_utf8(&buf, text, strlen(text)));
	cl_assert_equal_s(expected, buf.ptr);
}

void test_convert__ensure_utf8(void)
{
	assert_ensures_utf8("", "");
	assert_ensures_utf8("hello", "hello");
	assert_ensures_utf8("caf\xc3\xa9 \xf0\x90\x8d\x88", "caf\xc3\xa9 \xf0\x90\x8d\x88");

	/* Latin-1, also when it's mixed with UTF-8 */
	assert_ensures_utf8("caf\xc3\xa9", "caf\xe9");
	assert_ensures_utf8("\xc2\x80\xc3\xbf", "\x80\xff");
	assert_ensures_utf8("\xc3\xa9 \xc3\xa9", "\xc3\xa9 \xe9");

	/* A character that isn't finished, and one that's too long */
	assert_ensures_utf8("\xc3\xa2\xc2\x82", "\xe2\x82");
	assert_ensures_utf8("\xc3\x80\xc2\xaf", "\xc0\xaf");
}

#ifdef GIT_I18N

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
#ifdef GIT_I18N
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
#ifdef GIT_I18N
	assert_converts("caf\xe9", "caf\xc3\xa9", "ISO-8859-1", "UTF-8");

	/* This ends by returning to ASCII */
	assert_converts("\x1b$B4A\x1b(B", "\xe6\xbc\xa2", "ISO-2022-JP", "UTF-8");
#else
	cl_skip();
#endif
}

void test_convert__appends(void)
{
#ifdef GIT_I18N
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
#ifdef GIT_I18N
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
#ifdef GIT_I18N
	assert_invalid("two \xff\xff", "UTF-8", "EUC-JP");

	/* This ends in the middle of a character */
	assert_invalid("two \x8a", "UTF-8", "Shift_JIS");

	/* The converter still works after a failure */
	assert_converts("\xe6\xbc\xa2", "\x8a\xbf", "UTF-8", "Shift_JIS");

	/* Windows cannot check this encoding for invalid text */
# ifndef GIT_I18N_WIN32
	assert_invalid("\x1b$B4", "UTF-8", "ISO-2022-JP");
# endif
	assert_converts("4A", "4A", "UTF-8", "ISO-2022-JP");
#else
	cl_skip();
#endif
}

void test_convert__missing_characters(void)
{
#ifdef GIT_I18N
	assert_invalid("caf\xc3\xa9", "US-ASCII", "UTF-8");
	assert_invalid("\xe2\x82\xac", "ISO-8859-1", "UTF-8");

	/* These aren't converted to a character that only looks similar */
	assert_invalid("\xef\xbd\x81", "ISO-8859-1", "UTF-8");

	/* The converter still works after a failure */
	assert_converts("caf\xe9", "caf\xc3\xa9", "ISO-8859-1", "UTF-8");
# ifdef GIT_I18N_WIN32
	assert_invalid("caf\xe9", "UTF-8", "US-ASCII");
# endif
#else
	cl_skip();
#endif
}

/* Some versions of iconv lose the text before a missing character */
void test_convert__does_not_lose_text(void)
{
#ifdef GIT_I18N
	const char *text = "hello \xe2\x82\xac bye";
	git_str converted = GIT_STR_INIT;
	int error;

	error = git_encoding_convert(&converted, &converter,
		text, strlen(text), "GB18030", "UTF-8");

	if (error) {
		cl_assert_equal_i(GIT_EINVALID, error);
		cl_assert_equal_sz(0, converted.size);
	} else {
		assert_converts(text, converted.ptr, "UTF-8", "GB18030");
	}

	git_str_dispose(&converted);
#else
	cl_skip();
#endif
}

#ifdef GIT_I18N

/* Missing characters are either replaced or invalid, but nothing else is lost */
static void assert_displays(
	const char *before,
	const char *after,
	const char *text,
	const char *to)
{
	int error;

	git_str_clear(&buf);
	error = git_encoding_convert_for_display(&buf, &converter,
		text, strlen(text), to, "UTF-8");

	if (error) {
		cl_assert_equal_i(GIT_EINVALID, error);
		cl_assert_equal_sz(0, buf.size);
		return;
	}

	cl_assert(buf.size > strlen(before) + strlen(after));
	cl_assert_equal_i(0, git__prefixcmp(buf.ptr, before));
	cl_assert_equal_i(0, git__suffixcmp(buf.ptr, after));
}

#endif

void test_convert__for_display(void)
{
#ifdef GIT_I18N
	const char *japanese = "a \xe6\xbc\xa2 b";

	assert_displays("hello ", " bye", "hello \xe2\x82\xac bye", "GB18030");
	assert_displays("caf", " bye", "caf\xc3\xa9 bye", "KOI8-R");
	assert_displays("caf", " bye", "caf\xc3\xa9 bye", "US-ASCII");

	/* This is the same when every character exists */
	git_str_clear(&buf);
	cl_git_pass(git_encoding_convert_for_display(&buf, &converter,
		japanese, strlen(japanese), "ISO-2022-JP", "UTF-8"));
	cl_assert_equal_s("a \x1b$B4A\x1b(B b", buf.ptr);

	/* Invalid text is never shown */
	git_str_clear(&buf);
	cl_git_fail_with(GIT_EINVALID, git_encoding_convert_for_display(&buf,
		&converter, "caf\xe9 bye", 8, "KOI8-R", "UTF-8"));
	cl_assert_equal_sz(0, buf.size);
#else
	cl_skip();
#endif
}

void test_convert__code_pages(void)
{
#ifdef GIT_I18N_WIN32
	assert_converts("\xe2\x82\xac", "\x80", "UTF-8", "windows-1252");
	assert_converts("\xe2\x82\xac", "\x80", "UTF-8", "CP1252");
	assert_converts("\xc3\xa9", "\x82", "UTF-8", "IBM437");
	assert_converts("caf\xc3\xa9", "caf\xe9", "UTF-8", "ISO8859-1");
	assert_converts("\xe6\xb1\x89", "\xba\xba", "UTF-8", "GBK");
	assert_converts("\xe6\xb1\x89", "\xba\xba", "UTF-8", "GB18030");
	assert_converts("\xe6\xbc\xa2", "\xb4\xc1", "UTF-8", "EUC-JP");
	assert_converts("\xb4\xc1", "\xe6\xbc\xa2", "EUC-JP", "UTF-8");

	cl_git_fail_with(GIT_ENOTSUPPORTED, git_encoding_convert(&buf,
		&converter, "a", 1, "UTF-8", "cp"));
	cl_git_fail_with(GIT_ENOTSUPPORTED, git_encoding_convert(&buf,
		&converter, "a", 1, "UTF-8", "cp1252x"));
	cl_git_fail_with(GIT_ENOTSUPPORTED, git_encoding_convert(&buf,
		&converter, "a", 1, "UTF-8", "ISO-8859-99"));
#else
	cl_skip();
#endif
}
