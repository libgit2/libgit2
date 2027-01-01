#include "clar_libgit2.h"
#include "posix.h"
#include "str.h"

void test_diff_sparse__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

void test_diff_sparse__missing_skip_worktree_entries_are_not_deleted(void)
{
	git_repository *repo = cl_git_sandbox_init("sparse-index");
	git_diff *diff = NULL;

	cl_git_pass(git_diff_index_to_workdir(&diff, repo, NULL, NULL));
	cl_assert_equal_i(0, git_diff_num_deltas(diff));

	git_diff_free(diff);
}

void test_diff_sparse__real_deletions_are_still_reported(void)
{
	git_repository *repo = cl_git_sandbox_init("sparse-index");
	git_diff *diff = NULL;
	git_str path = GIT_STR_INIT;
	const git_diff_delta *delta;

	cl_git_pass(git_str_joinpath(
		&path, git_repository_workdir(repo), "src/dir1/file1.txt"));
	cl_git_pass(p_unlink(git_str_cstr(&path)));
	git_str_dispose(&path);

	cl_git_pass(git_diff_index_to_workdir(&diff, repo, NULL, NULL));
	cl_assert_equal_i(1, git_diff_num_deltas(diff));

	delta = git_diff_get_delta(diff, 0);
	cl_assert(delta != NULL);
	cl_assert_equal_i(GIT_DELTA_DELETED, delta->status);
	cl_assert_equal_s("src/dir1/file1.txt", delta->old_file.path);

	git_diff_free(diff);
}
