#include "clar_libgit2.h"
#include "str.h"

static int eval_count;

static void *counted_ptr(void *p)
{
	eval_count++;
	return p;
}

static int counted_err(int code)
{
	eval_count++;
	return code;
}

static int helper_alloc_goto(void *p, bool *cleaned)
{
	int err = -1;

	*cleaned = false;
	GIT_ERROR_CHECK_ALLOC_GOTO(counted_ptr(p), cleanup);
	err = 0;

cleanup:
	*cleaned = true;
	return err;
}

static int helper_alloc_err_goto(void *p, bool *cleaned)
{
	int err = 0;

	*cleaned = false;
	GIT_ERROR_CHECK_ALLOC_ERR_GOTO(counted_ptr(p), err, cleanup);

cleanup:
	*cleaned = true;
	return err;
}

static int helper_alloc_str_goto(git_str *buf, bool *cleaned)
{
	int err = 0;

	*cleaned = false;
	GIT_ERROR_CHECK_ALLOC_STR_GOTO(buf, err, cleanup);

cleanup:
	*cleaned = true;
	return err;
}

static int helper_error_goto(int code, bool *cleaned)
{
	int err = 0;

	*cleaned = false;
	GIT_ERROR_CHECK_ERROR_GOTO(err, counted_err(code), cleanup);

cleanup:
	*cleaned = true;
	return err;
}

void test_checkgoto__macros(void)
{
	int dummy = 1;
	bool cleaned = false;
	git_str ok_buf = GIT_STR_INIT;
	git_str oom_buf = GIT_STR_INIT;

	eval_count = 0;
	cl_assert_equal_i(0, helper_alloc_goto(&dummy, &cleaned));
	cl_assert(cleaned);
	cl_assert_equal_i(1, eval_count);

	eval_count = 0;
	cl_assert_equal_i(-1, helper_alloc_goto(NULL, &cleaned));
	cl_assert(cleaned);
	cl_assert_equal_i(1, eval_count);

	eval_count = 0;
	cl_assert_equal_i(0, helper_alloc_err_goto(&dummy, &cleaned));
	cl_assert(cleaned);
	cl_assert_equal_i(1, eval_count);

	eval_count = 0;
	cl_assert_equal_i(-1, helper_alloc_err_goto(NULL, &cleaned));
	cl_assert(cleaned);
	cl_assert_equal_i(1, eval_count);

	oom_buf.ptr = git_str__oom;
	cl_assert_equal_i(0, helper_alloc_str_goto(&ok_buf, &cleaned));
	cl_assert(cleaned);
	cl_assert_equal_i(-1, helper_alloc_str_goto(&oom_buf, &cleaned));
	cl_assert(cleaned);
	cl_assert_equal_i(-1, helper_alloc_str_goto(NULL, &cleaned));
	cl_assert(cleaned);

	eval_count = 0;
	cl_assert_equal_i(0, helper_error_goto(0, &cleaned));
	cl_assert(cleaned);
	cl_assert_equal_i(1, eval_count);

	eval_count = 0;
	cl_assert_equal_i(GIT_ENOTFOUND, helper_error_goto(GIT_ENOTFOUND, &cleaned));
	cl_assert(cleaned);
	cl_assert_equal_i(1, eval_count);
}
