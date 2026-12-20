#include "blame_helpers.h"

/*
 * Blame when a file's mode changes.  As in git, a change between a
 * regular file and a symlink makes it a new file, even when the blob is
 * identical; a change of the executable bit is an ordinary change.
 * Expected results were checked against `git blame`.
 */

static git_repository *g_repo;
static git_blame *g_blame;

void test_blame_typechange__initialize(void)
{
	cl_git_pass(git_repository_init(&g_repo, "blame_typechange", true));
	g_blame = NULL;
}

void test_blame_typechange__cleanup(void)
{
	git_blame_free(g_blame);
	git_repository_free(g_repo);
	cl_fixture_cleanup("blame_typechange");
}

static void blame_at(const git_oid *newest)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_oid_cpy(&opts.newest_commit, newest);
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
}

static void check_only_hunk(const git_oid *expected, size_t lines, bool boundary)
{
	const git_blame_hunk *hunk;

	cl_assert_equal_i(lines, git_blame_linecount(g_blame));
	cl_assert_equal_i(1, git_blame_hunkcount(g_blame));

	cl_assert((hunk = git_blame_hunk_byindex(g_blame, 0)) != NULL);
	cl_assert_equal_oid(expected, &hunk->final_commit_id);
	cl_assert_equal_i(lines, hunk->lines_in_hunk);
	cl_assert_equal_i(boundary, hunk->boundary);
}

/* The regular file has the symlink's target as its contents: same blob. */
void test_blame_typechange__symlink_to_regular_file(void)
{
	git_oid link, file;

	blame_commit_file(&link, g_repo, "target", GIT_FILEMODE_LINK, 100, NULL, 0);
	blame_commit_file(&file, g_repo, "target", GIT_FILEMODE_BLOB, 200, &link, 1);

	blame_at(&file);
	check_only_hunk(&file, 1, false);
}

void test_blame_typechange__regular_file_to_symlink(void)
{
	git_oid file, link;

	blame_commit_file(&file, g_repo, "target", GIT_FILEMODE_BLOB, 100, NULL, 0);
	blame_commit_file(&link, g_repo, "target", GIT_FILEMODE_LINK, 200, &file, 1);

	blame_at(&link);
	check_only_hunk(&link, 1, false);
}

void test_blame_typechange__executable_bit_is_not_a_new_file(void)
{
	git_oid plain, exec;

	blame_commit_file(&plain, g_repo, "a\nb\n", GIT_FILEMODE_BLOB, 100, NULL, 0);
	blame_commit_file(&exec, g_repo, "a\nb\n", GIT_FILEMODE_BLOB_EXECUTABLE, 200, &plain, 1);

	blame_at(&exec);
	check_only_hunk(&plain, 2, true);
}
