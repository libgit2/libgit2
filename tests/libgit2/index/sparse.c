#include "clar_libgit2.h"

static git_index *_index;

void test_index_sparse__cleanup(void)
{
	git_index_free(_index);
	_index = NULL;
	cl_git_sandbox_cleanup();
}

void test_index_sparse__expands_sparse_directories(void)
{
	git_repository *repo = cl_git_sandbox_init("sparse-index");
	const git_index_entry *entry;

	cl_git_pass(git_repository_index(&_index, repo));

	/* The fixture has two materialized files and two sparse directories;
	 * their trees contain three more files to expand. */
	cl_assert_equal_i(5, git_index_entrycount(_index));

	entry = git_index_get_bypath(
		_index, "src/dir2/nested/file2-nested.txt", 0);
	cl_assert(entry != NULL);
	cl_assert_equal_i(GIT_FILEMODE_BLOB, entry->mode);
	cl_assert((entry->flags_extended & GIT_INDEX_ENTRY_SKIP_WORKTREE) != 0);
	cl_assert(git_index_get_bypath(_index, "src/dir2/", 0) == NULL);

	entry = git_index_get_bypath(_index, "src/dir3/file3.txt", 0);
	cl_assert(entry != NULL);
	cl_assert((entry->flags_extended & GIT_INDEX_ENTRY_SKIP_WORKTREE) != 0);
	cl_assert(git_index_get_bypath(_index, "src/dir3/", 0) == NULL);

	entry = git_index_get_bypath(_index, "src/dir1/file1.txt", 0);
	cl_assert(entry != NULL);
	cl_assert_equal_i(0,
		entry->flags_extended & GIT_INDEX_ENTRY_SKIP_WORKTREE);
}

void test_index_sparse__reload_preserves_case_insensitive_map(void)
{
	git_repository *repo = cl_git_sandbox_init("sparse-index");
	const git_index_entry *entry;

	cl_git_pass(git_repository_index(&_index, repo));
	cl_git_pass(git_index_set_caps(_index, GIT_INDEX_CAPABILITY_IGNORE_CASE));
	cl_git_pass(git_index_read(_index, true));

	entry = git_index_get_bypath(
		_index, "SRC/DIR2/NESTED/FILE2-NESTED.TXT", 0);
	cl_assert(entry != NULL);
}
