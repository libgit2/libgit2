/*
 * Tests are built with `GIT_DEPRECATE_HARD`; these tests exercise the
 * deprecated API so that we can ensure backward compatibility. They
 * can only do so when libgit2 itself was built with deprecated APIs.
 */
#undef GIT_DEPRECATE_HARD

#include "clar_libgit2.h"
#include "repository.h"
#include "index.h"
#include "futils.h"
#include "status.h"
#include "git2/sys/diff.h"
#include "../checkout/checkout_helpers.h"

#define GIT_STATUS_DEPRECATED_DEFAULTS \
	GIT_STATUS_INCLUDE_IGNORED | \
	GIT_STATUS_INCLUDE_UNTRACKED | \
	GIT_STATUS_RECURSE_UNTRACKED_DIRS
#define GIT_STATUS_DEPRECATED_UPDATE_INDEX (1u << 14)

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

void test_status_deprecated__initialize(void)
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

void test_status_deprecated__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

static size_t oid_calculations(git_status *status)
{
	git_diff_perfdata perf = GIT_DIFF_PERFDATA_INIT;

	cl_git_pass(git_status_get_perfdata(&perf, status));
	return perf.oid_calculations;
}

void test_status_deprecated__update_index_flag_updates_index(void)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	opts.flags = GIT_STATUS_DEPRECATED_DEFAULTS |
	             GIT_STATUS_DEPRECATED_UPDATE_INDEX;

	cl_git_pass(git_futils_readbuffer(&before, "status/.git/index"));
	cl_git_pass(git_status__list_new(&status, g_repo, &opts));
	cl_assert_equal_sz(5, oid_calculations(status));
	git_status_free(status);
	cl_git_pass(git_futils_readbuffer(&after, "status/.git/index"));

	cl_assert(git_str_cmp(&before, &after) != 0);

	/* the updated stat information means we needn't rehash */
	tick_index(g_index);

	opts.flags = GIT_STATUS_DEPRECATED_DEFAULTS;

	cl_git_pass(git_status__list_new(&status, g_repo, &opts));
	cl_assert_equal_sz(0, oid_calculations(status));
	git_status_free(status);

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_status_deprecated__options_are_unchanged(void)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	opts.flags = GIT_STATUS_DEPRECATED_DEFAULTS |
	             GIT_STATUS_DEPRECATED_UPDATE_INDEX;

	cl_git_pass(git_futils_readbuffer(&before, "status/.git/index"));
	cl_git_pass(git_status__list_new(&status, g_repo, &opts));
	cl_assert_equal_sz(5, oid_calculations(status));
	git_status_free(status);
	cl_git_pass(git_futils_readbuffer(&after, "status/.git/index"));

	cl_assert(git_str_cmp(&before, &after) != 0);

	/* the updated stat information means we needn't rehash */
	tick_index(g_index);

	opts.flags = GIT_STATUS_DEPRECATED_DEFAULTS;

	cl_git_pass(git_status__list_new(&status, g_repo, &opts));
	cl_assert_equal_sz(0, oid_calculations(status));
	git_status_free(status);

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_status_deprecated__no_refresh_flag_does_not_update_index(void)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status *status;
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	opts.flags = GIT_STATUS_DEPRECATED_DEFAULTS |
	             GIT_STATUS_OPT_NO_REFRESH;

	cl_git_pass(git_futils_readbuffer(&before, "status/.git/index"));
	cl_git_pass(git_status__list_new(&status, g_repo, &opts));
	cl_assert_equal_sz(5, oid_calculations(status));
	git_status_free(status);
	cl_git_pass(git_futils_readbuffer(&after, "status/.git/index"));

	cl_assert(git_str_cmp(&before, &after) == 0);

	git_str_dispose(&before);
	git_str_dispose(&after);
}
