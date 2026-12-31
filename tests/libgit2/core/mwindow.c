#include "clar_libgit2.h"
#include "mwindow.h"

static void init_window(git_mwindow *win, off64_t offset, size_t len)
{
	memset(win, 0, sizeof(*win));
	win->offset = offset;
	win->window_map.len = len;
}

void test_core_mwindow__contains_rejects_overflowing_range(void)
{
	git_mwindow win;

	init_window(&win, 0, 4 * 1024 * 1024);

	/* An offset whose end wraps around cannot be inside the window. */
	cl_assert_equal_i(0, git_mwindow_contains(&win, INT64_MAX - 3, 8));
	cl_assert_equal_i(0, git_mwindow_contains(&win, INT64_MAX, 1));

	/* Neither can a negative length, nor a negative offset. */
	cl_assert_equal_i(0, git_mwindow_contains(&win, 1024, -1));
	cl_assert_equal_i(0, git_mwindow_contains(&win, -1, 8));

	/* Regular lookups are unaffected. */
	cl_assert_equal_i(1, git_mwindow_contains(&win, 0, 20));
	cl_assert_equal_i(1, git_mwindow_contains(&win, 1024, 4096));
	cl_assert_equal_i(0, git_mwindow_contains(&win, 1024, 8 * 1024 * 1024));

	init_window(&win, 4096, 65536);

	cl_assert_equal_i(1, git_mwindow_contains(&win, 4096, 8));
	cl_assert_equal_i(1, git_mwindow_contains(&win, 4096 + 65536 - 8, 8));
	cl_assert_equal_i(0, git_mwindow_contains(&win, 4096 + 65536 - 7, 8));
	cl_assert_equal_i(0, git_mwindow_contains(&win, 4095, 8));

	/* A window whose end would wrap cannot contain anything either. */
	init_window(&win, INT64_MAX - 1024, 4096);
	cl_assert_equal_i(0, git_mwindow_contains(&win, INT64_MAX - 1024, 8));
}
