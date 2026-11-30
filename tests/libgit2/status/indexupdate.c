#include "clar_libgit2.h"
#include "repository.h"
#include "index.h"
#include "futils.h"
#include "git2/sys/diff.h"
#include "../checkout/checkout_helpers.h"

static git_repository *g_repo;
static git_index *g_index;

static int touch_file(void *payload, git_str *path)
{
	struct stat st;
	struct p_timeval times[2];

	GIT_UNUSED(payload);
	if (git_fs_path_isdir(path->ptr))
		return 0;

	cl_must_pass(p_stat(path->ptr, &st));

	times[0].tv_sec = st.st_mtime + 3;
	times[0].tv_usec = 0;
	times[1].tv_sec = st.st_mtime + 3;
	times[1].tv_usec = 0;

	cl_must_pass(p_utimes(path->ptr, times));
	return 0;
}

void test_status_indexupdate__initialize(void)
{
	git_str path = GIT_STR_INIT;

	g_repo = cl_git_sandbox_init("status");

	/* touch all the files so the stat information is out of date */
	cl_git_pass(git_str_sets(&path, "status"));
	cl_git_pass(git_fs_path_direach(&path, 0, touch_file, NULL));
	git_str_dispose(&path);

	/* avoid recalculating racily-clean entries */
	cl_git_pass(git_repository_index__weakptr(&g_index, g_repo));
	tick_index(g_index);
}

void test_status_indexupdate__cleanup(void)
{
	cl_setenv("GIT_OPTIONAL_LOCKS", NULL);
	cl_git_sandbox_cleanup();
}

static size_t status_with(
	git_repository *repo,
	unsigned int flags,
	git_index_update_t mode)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_diff_perfdata perf = GIT_DIFF_PERFDATA_INIT;
	git_status *status;

	opts.flags = GIT_STATUS_INCLUDE_IGNORED |
	             GIT_STATUS_RECURSE_UNTRACKED_DIRS |
	             flags;
	opts.update_index = mode;

	cl_git_pass(git_status_workdir(&status, repo, &opts));
	cl_git_pass(git_status_get_perfdata(&perf, status));
	git_status_free(status);

	return perf.oid_calculations;
}

static void read_index_file(git_str *out)
{
	git_str_clear(out);
	cl_git_pass(git_futils_readbuffer(out, "status/.git/index"));
}

static void assert_index_updated(
	git_repository *repo,
	unsigned int flags,
	git_index_update_t mode,
	bool expected)
{
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	read_index_file(&before);
	cl_assert_equal_sz(5, status_with(repo, flags, mode));
	read_index_file(&after);

	if (expected)
		cl_assert(git_str_cmp(&before, &after) != 0);
	else
		cl_assert(git_str_cmp(&before, &after) == 0);

	/* the index on disk tells us whether we need to rehash files */
	tick_index(g_index);
	cl_assert_equal_sz(expected ? 0 : 5,
		status_with(g_repo, 0, GIT_INDEX_UPDATE_NONE));

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_status_indexupdate__default_is_best_effort(void)
{
	assert_index_updated(g_repo, 0, GIT_INDEX_UPDATE_DEFAULT, true);
}

void test_status_indexupdate__null_options_is_best_effort(void)
{
	git_status *status;
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	read_index_file(&before);
	cl_git_pass(git_status_workdir(&status, g_repo, NULL));
	git_status_free(status);
	read_index_file(&after);

	cl_assert(git_str_cmp(&before, &after) != 0);

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_status_indexupdate__none(void)
{
	assert_index_updated(g_repo, 0, GIT_INDEX_UPDATE_NONE, false);
}

void test_status_indexupdate__best_effort(void)
{
	assert_index_updated(g_repo, 0, GIT_INDEX_UPDATE_BEST_EFFORT, true);
}

void test_status_indexupdate__required(void)
{
	assert_index_updated(g_repo, 0, GIT_INDEX_UPDATE_REQUIRED, true);
}

void test_status_indexupdate__best_effort_ignores_locked_index(void)
{
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	cl_git_mkfile("status/.git/index.lock", "locked");

	read_index_file(&before);
	status_with(g_repo, 0, GIT_INDEX_UPDATE_DEFAULT);
	status_with(g_repo, 0, GIT_INDEX_UPDATE_BEST_EFFORT);
	read_index_file(&after);

	cl_assert(git_str_cmp(&before, &after) == 0);
	cl_assert(!git_index_is_dirty(g_index));

	cl_must_pass(p_unlink("status/.git/index.lock"));

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_status_indexupdate__required_fails_on_locked_index(void)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;

	cl_git_mkfile("status/.git/index.lock", "locked");

	opts.update_index = GIT_INDEX_UPDATE_REQUIRED;
	cl_git_fail_with(GIT_ELOCKED,
		git_status_workdir(&status, g_repo, &opts));

	cl_must_pass(p_unlink("status/.git/index.lock"));
}

void test_status_indexupdate__no_refresh_disables_default(void)
{
	assert_index_updated(g_repo, GIT_STATUS_NO_RELOAD_INDEX,
		GIT_INDEX_UPDATE_DEFAULT, false);
}

void test_status_indexupdate__no_refresh_conflicts_with_explicit_update(void)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;

	opts.flags = GIT_STATUS_NO_RELOAD_INDEX;

	opts.update_index = GIT_INDEX_UPDATE_BEST_EFFORT;
	cl_git_fail(git_status_workdir(&status, g_repo, &opts));

	opts.update_index = GIT_INDEX_UPDATE_REQUIRED;
	cl_git_fail(git_status_workdir(&status, g_repo, &opts));

	opts.update_index = GIT_INDEX_UPDATE_NONE;
	cl_git_pass(git_status_workdir(&status, g_repo, &opts));
	git_status_free(status);
}

void test_status_indexupdate__status_file_does_not_update(void)
{
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;
	unsigned int status;

	read_index_file(&before);
	cl_git_pass(git_status_file(&status, g_repo, "current_file"));
	read_index_file(&after);

	cl_assert(git_str_cmp(&before, &after) == 0);
	cl_assert(!git_index_is_dirty(g_index));

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_status_indexupdate__optional_locks_disables_default(void)
{
	git_repository *repo;

	cl_setenv("GIT_OPTIONAL_LOCKS", "0");
	cl_git_pass(git_repository_open_ext(&repo, "status",
		GIT_REPOSITORY_OPEN_FROM_ENV, NULL));

	assert_index_updated(repo, 0, GIT_INDEX_UPDATE_DEFAULT, false);

	git_repository_free(repo);
}

void test_status_indexupdate__optional_locks_does_not_override_explicit(void)
{
	git_repository *repo;

	cl_setenv("GIT_OPTIONAL_LOCKS", "0");
	cl_git_pass(git_repository_open_ext(&repo, "status",
		GIT_REPOSITORY_OPEN_FROM_ENV, NULL));

	assert_index_updated(repo, 0, GIT_INDEX_UPDATE_BEST_EFFORT, true);

	git_repository_free(repo);
}

void test_status_indexupdate__invalid_option(void)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;

	opts.update_index = (git_index_update_t)42;
	cl_git_fail(git_status_workdir(&status, g_repo, &opts));

	/* invalid even when the update would be disabled */
	opts.flags = GIT_STATUS_NO_RELOAD_INDEX;
	cl_git_fail(git_status_workdir(&status, g_repo, &opts));
}

static void describe_dirty(void)
{
	git_describe_result *result;
	git_describe_options opts = GIT_DESCRIBE_OPTIONS_INIT;

	opts.describe_strategy = GIT_DESCRIBE_ALL;
	cl_git_pass(git_describe_workdir(&result, g_repo, &opts));
	git_describe_result_free(result);
}

void test_status_indexupdate__describe_workdir_updates_index(void)
{
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	read_index_file(&before);
	describe_dirty();
	read_index_file(&after);

	cl_assert(git_str_cmp(&before, &after) != 0);

	git_str_dispose(&before);
	git_str_dispose(&after);
}

#ifndef GIT_DEPRECATE_HARD
static void assert_legacy_index_updated(
	unsigned int flags,
	git_index_update_t mode,
	bool expected)
{
	git_status_list_options opts = GIT_STATUS_LIST_OPTIONS_INIT;
	git_status *status;
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	opts.flags = GIT_STATUS_OPT_DEFAULTS | flags;
	opts.update_index = mode;

	read_index_file(&before);
	cl_git_pass(git_status_list_new(&status, g_repo, &opts));
	git_status_free(status);
	read_index_file(&after);

	if (expected)
		cl_assert(git_str_cmp(&before, &after) != 0);
	else
		cl_assert(git_str_cmp(&before, &after) == 0);

	git_str_dispose(&before);
	git_str_dispose(&after);
}
#endif

void test_status_indexupdate__legacy_default_is_best_effort(void)
{
#ifdef GIT_DEPRECATE_HARD
	cl_skip();
#else
	assert_legacy_index_updated(0, GIT_INDEX_UPDATE_DEFAULT, true);
#endif
}

void test_status_indexupdate__legacy_update_index_field(void)
{
#ifdef GIT_DEPRECATE_HARD
	cl_skip();
#else
	assert_legacy_index_updated(0, GIT_INDEX_UPDATE_NONE, false);
#endif
}

void test_status_indexupdate__legacy_update_index_field_required(void)
{
#ifdef GIT_DEPRECATE_HARD
	cl_skip();
#else
	assert_legacy_index_updated(0, GIT_INDEX_UPDATE_REQUIRED, true);
#endif
}

void test_status_indexupdate__legacy_update_index_flag(void)
{
#ifdef GIT_DEPRECATE_HARD
	cl_skip();
#else
	assert_legacy_index_updated(GIT_STATUS_OPT_UPDATE_INDEX,
		GIT_INDEX_UPDATE_DEFAULT, true);
#endif
}

void test_status_indexupdate__legacy_update_index_flag_and_field_fails(void)
{
#ifdef GIT_DEPRECATE_HARD
	cl_skip();
#else
	git_status_list_options opts = GIT_STATUS_LIST_OPTIONS_INIT;
	git_status *status;

	opts.flags = GIT_STATUS_OPT_UPDATE_INDEX;

	opts.update_index = GIT_INDEX_UPDATE_NONE;
	cl_git_fail(git_status_list_new(&status, g_repo, &opts));

	opts.update_index = GIT_INDEX_UPDATE_REQUIRED;
	cl_git_fail(git_status_list_new(&status, g_repo, &opts));
#endif
}
