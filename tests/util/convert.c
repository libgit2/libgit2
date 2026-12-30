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

/* Some versions of iconv replace these with a "?" */
void test_convert__missing_characters(void)
{
#ifdef GIT_I18N_WIN32
	assert_invalid("caf\xc3\xa9", "US-ASCII", "UTF-8");
	assert_invalid("\xe2\x82\xac", "ISO-8859-1", "UTF-8");

	/* These aren't converted to a character that only looks similar */
	assert_invalid("\xef\xbd\x81", "ISO-8859-1", "UTF-8");
	assert_invalid("caf\xe9", "UTF-8", "US-ASCII");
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

static void assert_utf(
	const char *utf8,
	size_t utf8_len,
	const char *utf,
	size_t utf_len,
	size_t unit_size,
	bool big_endian)
{
	git_str_clear(&buf);
	cl_git_pass(git_encoding_utf_to_utf8(&buf,
		utf, utf_len, unit_size, big_endian));
	cl_assert_equal_i(utf8_len, buf.size);
	cl_assert(!memcmp(utf8, buf.ptr, utf8_len));

	git_str_clear(&buf);
	cl_git_pass(git_encoding_utf8_to_utf(&buf,
		utf8, utf8_len, unit_size, big_endian));
	cl_assert_equal_i(utf_len, buf.size);
	cl_assert(!memcmp(utf, buf.ptr, utf_len));
}

void test_convert__utf16(void)
{
	assert_utf("a", 1, "a\0", 2, 2, false);
	assert_utf("a", 1, "\0a", 2, 2, true);
	assert_utf("a\0b", 3, "a\0\0\0b\0", 6, 2, false);
	assert_utf("\xc3\xa9\xe2\x82\xac", 5, "\0\xe9\x20\xac", 4, 2, true);

	/* The first and last characters that need two units */
	assert_utf("\xf0\x90\x80\x80", 4, "\xd8\x00\xdc\x00", 4, 2, true);
	assert_utf("\xf4\x8f\xbf\xbf", 4, "\xff\xdb\xff\xdf", 4, 2, false);

	/* Byte order marks and noncharacters aren't special here */
	assert_utf("\xef\xbb\xbf\xef\xbf\xbf", 6, "\xfe\xff\xff\xff", 4, 2, true);
}

void test_convert__utf32(void)
{
	assert_utf("a", 1, "a\0\0\0", 4, 4, false);
	assert_utf("a", 1, "\0\0\0a", 4, 4, true);
	assert_utf("\xf0\x9f\x98\x80", 4, "\0\x01\xf6\0", 4, 4, true);
	assert_utf("\xf4\x8f\xbf\xbf", 4, "\xff\xff\x10\0", 4, 4, false);
}

static void assert_invalid_utf(
	const char *text,
	size_t len,
	size_t unit_size,
	bool big_endian)
{
	git_str_clear(&buf);
	cl_git_pass(git_str_puts(&buf, "before"));
	cl_git_fail_with(GIT_EINVALID, git_encoding_utf_to_utf8(&buf,
		text, len, unit_size, big_endian));
	cl_assert_equal_s("before", buf.ptr);
}

void test_convert__invalid_utf(void)
{
	/* An incomplete unit */
	assert_invalid_utf("\0a\0", 3, 2, true);
	assert_invalid_utf("\0\0\0a\0\0", 6, 4, true);

	/* Surrogates that aren't a pair */
	assert_invalid_utf("\0a\xd8\x3d", 4, 2, true);
	assert_invalid_utf("\xd8\x3d\0a", 4, 2, true);
	assert_invalid_utf("\xd8\x3d\xd8\x3d", 4, 2, true);
	assert_invalid_utf("\xde\x00\xd8\x3d", 4, 2, true);
	assert_invalid_utf("\0\0\xd8\x3d", 4, 4, true);

	/* Beyond the last character */
	assert_invalid_utf("\0\x11\0\0", 4, 4, true);
	assert_invalid_utf("\xff\xff\xff\xff", 4, 4, true);
}

static void assert_invalid_utf8(const char *text, size_t len)
{
	git_str_clear(&buf);
	cl_git_pass(git_str_puts(&buf, "before"));
	cl_git_fail_with(GIT_EINVALID,
		git_encoding_utf8_to_utf(&buf, text, len, 2, true));
	cl_assert_equal_s("before", buf.ptr);
}

void test_convert__invalid_utf8_to_utf(void)
{
	/* A lone continuation byte, and bytes that are never valid */
	assert_invalid_utf8("a\x80", 2);
	assert_invalid_utf8("a\xff", 2);

	/* Incomplete; the length must stop us, and not the next byte */
	assert_invalid_utf8("a\xe2\x82\xac", 3);
	assert_invalid_utf8("\xc3" "a", 2);

	/* Longer than necessary */
	assert_invalid_utf8("\xc0\x80", 2);
	assert_invalid_utf8("\xe0\x80\x80", 3);
	assert_invalid_utf8("\xf0\x80\x80\x80", 4);

	/* A surrogate, and beyond the last character */
	assert_invalid_utf8("\xed\xa0\x80", 3);
	assert_invalid_utf8("\xf4\x90\x80\x80", 4);
}
