#include "clar_libgit2.h"
#include "posix.h"
#include "status.h"

static git_repository *g_repo;

void test_status_untracked__initialize(void)
{
	g_repo = cl_git_sandbox_init("empty_standard_repo");

	cl_git_mkfile("empty_standard_repo/file.txt", "untracked\n");
	cl_must_pass(p_mkdir("empty_standard_repo/dir", 0777));
	cl_git_mkfile("empty_standard_repo/dir/one.txt", "one\n");
	cl_git_mkfile("empty_standard_repo/dir/two.txt", "two\n");
}

void test_status_untracked__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

#define UNTRACKED_NONE   0
#define UNTRACKED_NORMAL 1
#define UNTRACKED_ALL    2

static void assert_untracked_status(git_status *status, int mode)
{
	const git_status_entry *entry;
	const char *expected_normal[] = { "dir/", "file.txt" };
	const char *expected_all[] = { "dir/one.txt", "dir/two.txt", "file.txt" };
	const char **expected;
	size_t expected_len, i;

	switch (mode) {
	case UNTRACKED_NONE:
		cl_assert_equal_sz(0, git_status_entrycount(status));
		return;
	case UNTRACKED_NORMAL:
		expected = expected_normal;
		expected_len = ARRAY_SIZE(expected_normal);
		break;
	default:
		expected = expected_all;
		expected_len = ARRAY_SIZE(expected_all);
		break;
	}

	cl_assert_equal_sz(expected_len, git_status_entrycount(status));

	for (i = 0; i < expected_len; i++) {
		cl_assert((entry = git_status_byindex(status, i)) != NULL);
		cl_assert_equal_i(GIT_STATUS_WORKDIR_NEW, entry->status);
		cl_assert_equal_s(expected[i],
			entry->index_to_workdir->new_file.path);
	}
}

static void assert_untracked(unsigned int flags, int mode)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;

	opts.flags = flags;

	cl_git_pass(git_status_workdir(&status, g_repo, &opts));
	assert_untracked_status(status, mode);
	git_status_free(status);
}

static void assert_legacy_untracked(unsigned int flags, int mode)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;

	opts.flags = flags;

	cl_git_pass(git_status__list_new(&status, g_repo, &opts));
	assert_untracked_status(status, mode);
	git_status_free(status);
}

void test_status_untracked__default_is_normal(void)
{
	assert_untracked(0, UNTRACKED_NORMAL);
}

void test_status_untracked__null_options_is_normal(void)
{
	git_status *status;

	cl_git_pass(git_status_workdir(&status, g_repo, NULL));
	assert_untracked_status(status, UNTRACKED_NORMAL);
	git_status_free(status);
}

void test_status_untracked__explicit(void)
{
	assert_untracked(GIT_STATUS_EXCLUDE_UNTRACKED, UNTRACKED_NONE);
	assert_untracked(GIT_STATUS_INCLUDE_UNTRACKED, UNTRACKED_NORMAL);
	assert_untracked(GIT_STATUS_INCLUDE_UNTRACKED |
		GIT_STATUS_RECURSE_UNTRACKED_DIRS, UNTRACKED_ALL);
}

void test_status_untracked__recurse_implies_include(void)
{
	assert_untracked(GIT_STATUS_RECURSE_UNTRACKED_DIRS, UNTRACKED_ALL);
}

void test_status_untracked__exclude_overrides_recurse(void)
{
	assert_untracked(GIT_STATUS_EXCLUDE_UNTRACKED |
		GIT_STATUS_RECURSE_UNTRACKED_DIRS, UNTRACKED_NONE);
}

void test_status_untracked__include_and_exclude_fails(void)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;

	opts.flags = GIT_STATUS_INCLUDE_UNTRACKED | GIT_STATUS_EXCLUDE_UNTRACKED;
	cl_git_fail(git_status_workdir(&status, g_repo, &opts));
}

void test_status_untracked__default_obeys_config(void)
{
	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "no");
	assert_untracked(0, UNTRACKED_NONE);

	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "normal");
	assert_untracked(0, UNTRACKED_NORMAL);

	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "all");
	assert_untracked(0, UNTRACKED_ALL);
}

void test_status_untracked__default_obeys_boolean_config(void)
{
	cl_repo_set_bool(g_repo, "status.showUntrackedFiles", false);
	assert_untracked(0, UNTRACKED_NONE);

	cl_repo_set_bool(g_repo, "status.showUntrackedFiles", true);
	assert_untracked(0, UNTRACKED_NORMAL);
}

void test_status_untracked__default_fails_on_invalid_config(void)
{
	git_status *status;

	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "invalid");
	cl_git_fail(git_status_workdir(&status, g_repo, NULL));
}

void test_status_untracked__explicit_ignores_config(void)
{
	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "invalid");

	assert_untracked(GIT_STATUS_EXCLUDE_UNTRACKED, UNTRACKED_NONE);
	assert_untracked(GIT_STATUS_INCLUDE_UNTRACKED, UNTRACKED_NORMAL);
	assert_untracked(GIT_STATUS_RECURSE_UNTRACKED_DIRS, UNTRACKED_ALL);

	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "all");
	assert_untracked(GIT_STATUS_INCLUDE_UNTRACKED, UNTRACKED_NORMAL);

	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "no");
	assert_untracked(GIT_STATUS_INCLUDE_UNTRACKED, UNTRACKED_NORMAL);
}

void test_status_untracked__legacy_ignores_config(void)
{
	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "all");

	assert_legacy_untracked(0, UNTRACKED_NONE);
	assert_legacy_untracked(GIT_STATUS_EXCLUDE_UNTRACKED, UNTRACKED_NONE);
	assert_legacy_untracked(GIT_STATUS_INCLUDE_UNTRACKED,
		UNTRACKED_NORMAL);

	cl_repo_set_string(g_repo, "status.showUntrackedFiles", "no");

	assert_legacy_untracked(GIT_STATUS_INCLUDE_UNTRACKED |
		GIT_STATUS_RECURSE_UNTRACKED_DIRS, UNTRACKED_ALL);
}

void test_status_untracked__legacy_recurse_requires_include(void)
{
	assert_legacy_untracked(GIT_STATUS_RECURSE_UNTRACKED_DIRS,
		UNTRACKED_NONE);
}

void test_status_untracked__legacy_include_and_exclude_fails(void)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;

	opts.flags = GIT_STATUS_INCLUDE_UNTRACKED |
	             GIT_STATUS_EXCLUDE_UNTRACKED;
	cl_git_fail(git_status__list_new(&status, g_repo, &opts));
}
