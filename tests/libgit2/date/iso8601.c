#include "clar_libgit2.h"

#include "date.h"

static void assert_iso8601(const char *expected, git_time_t time, int offset)
{
	git_str buf = GIT_STR_INIT;

	cl_git_pass(git_date_iso8601_fmt(&buf, time, offset));
	cl_assert_equal_s(expected, buf.ptr);

	git_str_dispose(&buf);
}

static void assert_offset(const char *expected, int offset, char sign)
{
	git_str buf = GIT_STR_INIT;

	cl_git_pass(git_date_offset_fmt(&buf, offset, sign));
	cl_assert_equal_s(expected, buf.ptr);

	git_str_dispose(&buf);
}

void test_date_iso8601__format(void)
{
	assert_iso8601("2014-04-09 08:21:03 +0000", 1397031663, 0);
	assert_iso8601("2014-04-09 10:21:03 +0200", 1397031663, 120);
	assert_iso8601("2014-04-09 06:21:03 -0200", 1397031663, -120);
	assert_iso8601("2014-04-09 04:51:03 -0330", 1397031663, -210);
	assert_iso8601("1970-01-01 00:00:00 +0000", 0, 0);
}

void test_date_iso8601__format_offset(void)
{
	assert_offset("+0530", 330, '+');
	assert_offset("-0330", -210, '-');
	assert_offset("-0030", -30, '-');
	assert_offset("+0000", 0, '+');
	assert_offset("+0000", 0, 0);
	assert_offset("-0000", 0, '-');
}
