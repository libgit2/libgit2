#include "clar_libgit2.h"
#include "utf8.h"

void test_utf8__char_length(void)
{
	cl_assert_equal_i(0, git_utf8_char_length("", 0));
	cl_assert_equal_i(1, git_utf8_char_length("$", 1));
	cl_assert_equal_i(5, git_utf8_char_length("abcde", 5));
	cl_assert_equal_i(1, git_utf8_char_length("\xc2\xa2", 2));
	cl_assert_equal_i(2, git_utf8_char_length("\x24\xc2\xa2", 3));
	cl_assert_equal_i(1, git_utf8_char_length("\xf0\x90\x8d\x88", 4));

	/* uncontinued character counted as single characters */
	cl_assert_equal_i(2, git_utf8_char_length("\x24\xc2", 2));
	cl_assert_equal_i(3, git_utf8_char_length("\x24\xc2\xc2\xa2", 4));

	/* invalid characters are counted as single characters */
	cl_assert_equal_i(4, git_utf8_char_length("\x24\xc0\xc0\x34", 4));
	cl_assert_equal_i(4, git_utf8_char_length("\x24\xf5\xfd\xc2", 4));
}

void test_utf8__width(void)
{
	cl_assert_equal_sz(0, git_utf8_width("", 0));
	cl_assert_equal_sz(5, git_utf8_width("abcde", 5));
	cl_assert_equal_sz(3, git_utf8_width("abcde", 3));
	cl_assert_equal_sz(1, git_utf8_width("\xc2\xa2", 2));

	/* control characters have no width */
	cl_assert_equal_sz(2, git_utf8_width("a\tb", 3));

	/* "e" and a combining acute accent */
	cl_assert_equal_sz(1, git_utf8_width("e\xcc\x81", 3));

	/* wide characters: U+65E5, U+672C, and U+1F600 */
	cl_assert_equal_sz(4, git_utf8_width("\xe6\x97\xa5\xe6\x9c\xac", 6));
	cl_assert_equal_sz(2, git_utf8_width("\xf0\x9f\x98\x80", 4));

	/* invalid and truncated bytes take one column each */
	cl_assert_equal_sz(4, git_utf8_width("\x24\xc0\xc0\x34", 4));
	cl_assert_equal_sz(3, git_utf8_width("a\xe6\x97", 3));
}
