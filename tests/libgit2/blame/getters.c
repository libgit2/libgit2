#include "clar_libgit2.h"

#include "blame.h"

git_blame *g_blame;

void test_blame_getters__initialize(void)
{
	size_t i;
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	struct {
		size_t lines_in_hunk;
		size_t final_start_line_number;
		const char *orig_path;
	} hunks[] = {
		{ 3,  1, "a" },
		{ 3,  4, "b" },
		{ 3,  7, "c" },
		{ 3, 10, "d" },
		{ 3, 13, "e" },
	};

	g_blame = git_blame__alloc(NULL, opts, "");
	cl_assert(g_blame);

	for (i = 0; i < 5; i++) {
		git_blame_hunk *h = git_array_alloc(g_blame->hunks);
		cl_assert(h);
		memset(h, 0, sizeof(*h));
		h->lines_in_hunk           = hunks[i].lines_in_hunk;
		h->final_start_line_number = hunks[i].final_start_line_number;
		h->orig_path               = hunks[i].orig_path;
		/* Update line_count so byline lookups work */
		g_blame->line_count += hunks[i].lines_in_hunk;
	}
}

void test_blame_getters__cleanup(void)
{
	git_blame_free(g_blame);
}


void test_blame_getters__byindex(void)
{
	const git_blame_hunk *h = git_blame_hunk_byindex(g_blame, 2);
	cl_assert(h);
	cl_assert_equal_s(h->orig_path, "c");

	h = git_blame_hunk_byindex(g_blame, 95);
	cl_assert_equal_p(h, NULL);
}

void test_blame_getters__byline(void)
{
	const git_blame_hunk *h = git_blame_hunk_byline(g_blame, 5);
	cl_assert(h);
	cl_assert_equal_s(h->orig_path, "b");

	h = git_blame_hunk_byline(g_blame, 95);
	cl_assert_equal_p(h, NULL);
}
