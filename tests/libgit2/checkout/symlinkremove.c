#include "clar_libgit2.h"
#include "checkout_helpers.h"

#include "git2/checkout.h"
#include "futils.h"

static git_repository *g_repo;
static git_checkout_options g_opts;

void test_checkout_symlinkremove__initialize(void)
{
	g_repo = cl_git_sandbox_init("testrepo");

	GIT_INIT_STRUCTURE(&g_opts, GIT_CHECKOUT_OPTIONS_VERSION);
	g_opts.checkout_strategy = GIT_CHECKOUT_FORCE;

	if (!git_fs_path_supports_symlinks(clar_sandbox_path()))
		cl_skip();

	cl_git_pass(git_repository_detach_head(g_repo));
	cl_must_pass(p_mkdir("target", 0777));
}

void test_checkout_symlinkremove__cleanup(void)
{
	cl_git_sandbox_cleanup();

	if (git_fs_path_exists("target"))
		cl_git_pass(git_futils_rmdir_r("target", NULL,
			GIT_RMDIR_REMOVE_FILES));
}

static void reset_hard(const char *spec)
{
	git_object *obj;

	cl_git_pass(git_revparse_single(&obj, g_repo, spec));
	cl_git_pass(git_reset(g_repo, obj, GIT_RESET_HARD, NULL));
	git_object_free(obj);
}

static void checkout(const char *spec)
{
	git_object *obj;

	cl_git_pass(git_revparse_single(&obj, g_repo, spec));
	cl_git_pass(git_checkout_tree(g_repo, obj, &g_opts));
	git_object_free(obj);
}

static void assert_not_in_index(const char *path)
{
	git_index *index;

	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_read(index, false));
	cl_assert_equal_p(NULL, git_index_get_bypath(index, path, 0));
	git_index_free(index);
}

void test_checkout_symlinkremove__keeps_files_below_symlinked_parent(void)
{
	reset_hard("dir");

	cl_git_pass(git_futils_rmdir_r("testrepo/a", NULL,
		GIT_RMDIR_REMOVE_FILES));
	cl_git_mkfile("target/b.txt", "outside\n");
	cl_git_mkfile("target/unrelated.txt", "outside\n");
	cl_must_pass(p_symlink("../target", "testrepo/a"));

	checkout("master");

	cl_assert(git_fs_path_islink("testrepo/a"));
	cl_assert(git_fs_path_isfile("target/b.txt"));
	cl_assert(git_fs_path_isfile("target/unrelated.txt"));
	assert_not_in_index("a/b.txt");
}

void test_checkout_symlinkremove__keeps_dirs_below_symlinked_parent(void)
{
	reset_hard("dir");

	cl_git_pass(git_futils_rmdir_r("testrepo/a", NULL,
		GIT_RMDIR_REMOVE_FILES));
	cl_must_pass(p_mkdir("target/b.txt", 0777));
	cl_git_mkfile("target/b.txt/file.txt", "outside\n");
	cl_must_pass(p_symlink("../target", "testrepo/a"));

	checkout("master");

	cl_assert(git_fs_path_islink("testrepo/a"));
	cl_assert(git_fs_path_isfile("target/b.txt/file.txt"));
	assert_not_in_index("a/b.txt");
}

void test_checkout_symlinkremove__keeps_files_below_nested_symlink(void)
{
	reset_hard("subtrees");

	cl_git_pass(git_futils_rmdir_r("testrepo/ab/de", NULL,
		GIT_RMDIR_REMOVE_FILES));
	cl_must_pass(p_mkdir("target/fgh", 0777));
	cl_git_mkfile("target/2.txt", "outside\n");
	cl_git_mkfile("target/fgh/1.txt", "outside\n");
	cl_must_pass(p_symlink("../../target", "testrepo/ab/de"));

	checkout("master");

	cl_assert(git_fs_path_islink("testrepo/ab/de"));
	cl_assert(git_fs_path_isfile("target/2.txt"));
	cl_assert(git_fs_path_isfile("target/fgh/1.txt"));
	cl_assert(!git_fs_path_exists("testrepo/ab/4.txt"));
	cl_assert(!git_fs_path_exists("testrepo/ab/c"));
	assert_not_in_index("ab/de/2.txt");
	assert_not_in_index("ab/de/fgh/1.txt");
	assert_not_in_index("ab/4.txt");
}

void test_checkout_symlinkremove__unlinks_removed_symlink(void)
{
	reset_hard("dir");

	cl_must_pass(p_unlink("testrepo/a/b.txt"));
	cl_must_pass(p_mkdir("target/b.txt", 0777));
	cl_git_mkfile("target/b.txt/file.txt", "outside\n");
	cl_must_pass(p_symlink("../../target/b.txt", "testrepo/a/b.txt"));

	checkout("master");

	cl_assert(!git_fs_path_exists("testrepo/a"));
	cl_assert(git_fs_path_isfile("target/b.txt/file.txt"));
	assert_not_in_index("a/b.txt");
}

void test_checkout_symlinkremove__removes_files_and_empty_parents(void)
{
	reset_hard("subtrees");

	checkout("master");

	cl_assert(!git_fs_path_exists("testrepo/ab"));
	cl_assert(git_fs_path_isfile("testrepo/README"));
}

void test_checkout_symlinkremove__keeps_files_on_hard_reset(void)
{
	reset_hard("dir");

	cl_git_pass(git_futils_rmdir_r("testrepo/a", NULL,
		GIT_RMDIR_REMOVE_FILES));
	cl_must_pass(p_mkdir("target/b.txt", 0777));
	cl_git_mkfile("target/b.txt/file.txt", "outside\n");
	cl_must_pass(p_symlink("../target", "testrepo/a"));

	reset_hard("master");

	cl_assert(git_fs_path_islink("testrepo/a"));
	cl_assert(git_fs_path_isfile("target/b.txt/file.txt"));
	assert_not_in_index("a/b.txt");
}
