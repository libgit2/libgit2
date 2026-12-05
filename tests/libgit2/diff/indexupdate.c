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

void test_diff_indexupdate__initialize(void)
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

void test_diff_indexupdate__cleanup(void)
{
	cl_setenv("GIT_OPTIONAL_LOCKS", NULL);
	cl_git_sandbox_cleanup();
}

static size_t diff_with(git_repository *repo, git_index_update_t mode)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_diff_perfdata perf = GIT_DIFF_PERFDATA_INIT;
	git_diff *diff;

	opts.flags = GIT_DIFF_INCLUDE_IGNORED | GIT_DIFF_INCLUDE_UNTRACKED;
	opts.update_index = mode;

	cl_git_pass(git_diff_index_to_workdir(&diff, repo, NULL, &opts));
	cl_git_pass(git_diff_get_perfdata(&perf, diff));
	git_diff_free(diff);

	return perf.oid_calculations;
}

static void read_index_file(git_str *out)
{
	git_str_clear(out);
	cl_git_pass(git_futils_readbuffer(out, "status/.git/index"));
}

static void assert_index_updated(git_repository *repo, git_index_update_t mode, bool expected)
{
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	read_index_file(&before);
	cl_assert_equal_sz(5, diff_with(repo, mode));
	read_index_file(&after);

	if (expected)
		cl_assert(git_str_cmp(&before, &after) != 0);
	else
		cl_assert(git_str_cmp(&before, &after) == 0);

	/* the index on disk tells us whether we need to rehash files */
	tick_index(g_index);
	cl_assert_equal_sz(expected ? 0 : 5,
		diff_with(g_repo, GIT_INDEX_UPDATE_NONE));

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_diff_indexupdate__default_is_best_effort(void)
{
	assert_index_updated(g_repo, GIT_INDEX_UPDATE_DEFAULT, true);
}

void test_diff_indexupdate__none(void)
{
	assert_index_updated(g_repo, GIT_INDEX_UPDATE_NONE, false);
}

void test_diff_indexupdate__best_effort(void)
{
	assert_index_updated(g_repo, GIT_INDEX_UPDATE_BEST_EFFORT, true);
}

void test_diff_indexupdate__required(void)
{
	assert_index_updated(g_repo, GIT_INDEX_UPDATE_REQUIRED, true);
}

void test_diff_indexupdate__invalid_option(void)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_diff *diff;

	opts.update_index = (git_index_update_t)42;
	cl_git_fail(git_diff_index_to_workdir(&diff, g_repo, NULL, &opts));
}

void test_diff_indexupdate__best_effort_ignores_locked_index(void)
{
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	cl_git_mkfile("status/.git/index.lock", "locked");

	read_index_file(&before);
	diff_with(g_repo, GIT_INDEX_UPDATE_DEFAULT);
	diff_with(g_repo, GIT_INDEX_UPDATE_BEST_EFFORT);
	read_index_file(&after);

	cl_assert(git_str_cmp(&before, &after) == 0);
	cl_assert(!git_index_is_dirty(g_index));

	cl_must_pass(p_unlink("status/.git/index.lock"));

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_diff_indexupdate__required_fails_on_locked_index(void)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_diff *diff;

	cl_git_mkfile("status/.git/index.lock", "locked");

	opts.update_index = GIT_INDEX_UPDATE_REQUIRED;
	cl_git_fail_with(GIT_ELOCKED,
		git_diff_index_to_workdir(&diff, g_repo, NULL, &opts));

	cl_must_pass(p_unlink("status/.git/index.lock"));
}

void test_diff_indexupdate__best_effort_does_not_write_unsaved_changes(void)
{
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	cl_git_pass(git_index_remove_bypath(g_index, "current_file"));
	cl_assert(git_index_is_dirty(g_index));

	read_index_file(&before);
	diff_with(g_repo, GIT_INDEX_UPDATE_DEFAULT);
	read_index_file(&after);

	cl_assert(git_str_cmp(&before, &after) == 0);
	cl_assert(git_index_is_dirty(g_index));
	cl_assert_equal_p(NULL, git_index_get_bypath(g_index, "current_file", 0));

	git_str_dispose(&before);
	git_str_dispose(&after);
}

static int modify_index_cb(
	const git_diff *diff,
	const char *old_path,
	const char *new_path,
	void *payload)
{
	git_str *contents = payload;
	git_repository *other;
	git_index *index;

	GIT_UNUSED(diff);
	GIT_UNUSED(old_path);
	GIT_UNUSED(new_path);

	if (contents->size)
		return 0;

	/* another writer updates the index while the diff is running */
	cl_git_pass(git_repository_open(&other, "status"));
	cl_git_pass(git_repository_index(&index, other));
	cl_git_pass(git_index_remove_bypath(index, "current_file"));
	cl_git_pass(git_index_write(index));
	git_index_free(index);
	git_repository_free(other);

	read_index_file(contents);
	return 0;
}

void test_diff_indexupdate__best_effort_does_not_overwrite_modified_index(void)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_str expected = GIT_STR_INIT, actual = GIT_STR_INIT;
	git_diff *diff;

	opts.progress_cb = modify_index_cb;
	opts.payload = &expected;

	cl_git_pass(git_diff_index_to_workdir(&diff, g_repo, NULL, &opts));
	git_diff_free(diff);

	cl_assert(expected.size > 0);
	read_index_file(&actual);
	cl_assert(git_str_cmp(&expected, &actual) == 0);

	cl_assert(!git_index_is_dirty(g_index));

	git_str_dispose(&expected);
	git_str_dispose(&actual);
}

void test_diff_indexupdate__optional_locks_requires_open_from_env(void)
{
	cl_setenv("GIT_OPTIONAL_LOCKS", "0");

	/* the environment is ignored unless the repo is opened from env */
	assert_index_updated(g_repo, GIT_INDEX_UPDATE_DEFAULT, true);
}

void test_diff_indexupdate__optional_locks_disables_default(void)
{
	git_repository *repo;

	cl_setenv("GIT_OPTIONAL_LOCKS", "0");
	cl_git_pass(git_repository_open_ext(&repo, "status",
		GIT_REPOSITORY_OPEN_FROM_ENV, NULL));

	assert_index_updated(repo, GIT_INDEX_UPDATE_DEFAULT, false);

	git_repository_free(repo);
}

void test_diff_indexupdate__optional_locks_does_not_override_explicit(void)
{
	git_repository *repo;

	cl_setenv("GIT_OPTIONAL_LOCKS", "0");
	cl_git_pass(git_repository_open_ext(&repo, "status",
		GIT_REPOSITORY_OPEN_FROM_ENV, NULL));

	assert_index_updated(repo, GIT_INDEX_UPDATE_BEST_EFFORT, true);

	git_repository_free(repo);
}

void test_diff_indexupdate__optional_locks_true_value(void)
{
	git_repository *repo;

	cl_setenv("GIT_OPTIONAL_LOCKS", "true");
	cl_git_pass(git_repository_open_ext(&repo, "status",
		GIT_REPOSITORY_OPEN_FROM_ENV, NULL));

	assert_index_updated(repo, GIT_INDEX_UPDATE_DEFAULT, true);

	git_repository_free(repo);
}

static void assert_index_file_unchanged_by(void (*fn)(void))
{
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	read_index_file(&before);
	fn();
	read_index_file(&after);

	cl_assert(git_str_cmp(&before, &after) == 0);

	git_str_dispose(&before);
	git_str_dispose(&after);
}

void test_diff_indexupdate__tree_to_workdir_with_index_updates(void)
{
	git_tree *head;
	git_diff *diff;
	git_str before = GIT_STR_INIT, after = GIT_STR_INIT;

	cl_git_pass(git_repository_head_tree(&head, g_repo));

	read_index_file(&before);
	cl_git_pass(git_diff_tree_to_workdir_with_index(&diff, g_repo, head, NULL));
	read_index_file(&after);

	cl_assert(git_str_cmp(&before, &after) != 0);

	tick_index(g_index);
	cl_assert_equal_sz(0, diff_with(g_repo, GIT_INDEX_UPDATE_NONE));

	git_diff_free(diff);
	git_tree_free(head);
	git_str_dispose(&before);
	git_str_dispose(&after);
}

static void tree_to_workdir(git_index_update_t mode)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_tree *head;
	git_diff *diff;

	opts.update_index = mode;

	cl_git_pass(git_repository_head_tree(&head, g_repo));
	cl_git_pass(git_diff_tree_to_workdir(&diff, g_repo, head, &opts));

	git_diff_free(diff);
	git_tree_free(head);
}

static void tree_to_workdir_default(void)
{
	tree_to_workdir(GIT_INDEX_UPDATE_DEFAULT);
}

static void tree_to_workdir_required(void)
{
	tree_to_workdir(GIT_INDEX_UPDATE_REQUIRED);
}

void test_diff_indexupdate__tree_to_workdir_does_not_update(void)
{
	/* there's no index in a tree to workdir diff, even if required */
	assert_index_file_unchanged_by(tree_to_workdir_default);
	assert_index_file_unchanged_by(tree_to_workdir_required);
	cl_assert(!git_index_is_dirty(g_index));
}

static void tree_to_index(void)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_tree *head;
	git_diff *diff;

	opts.update_index = GIT_INDEX_UPDATE_REQUIRED;

	cl_git_pass(git_repository_head_tree(&head, g_repo));
	cl_git_pass(git_diff_tree_to_index(&diff, g_repo, head, NULL, &opts));

	git_diff_free(diff);
	git_tree_free(head);
}

void test_diff_indexupdate__tree_to_index_does_not_update(void)
{
	assert_index_file_unchanged_by(tree_to_index);
	cl_assert(!git_index_is_dirty(g_index));
}

#ifndef GIT_DEPRECATE_HARD
static void status_default(void)
{
	git_status_list *status;

	cl_git_pass(git_status_list_new(&status, g_repo, NULL));
	git_status_list_free(status);
}
#endif

void test_diff_indexupdate__status_tries_to_update_by_default(void)
{
#ifdef GIT_DEPRECATE_HARD
	cl_skip();
#else
	assert_index_file_unchanged_by(status_default);
	cl_assert(!git_index_is_dirty(g_index));
#endif
}

void test_diff_indexupdate__status_update_index_flag_updates(void)
{
#ifdef GIT_DEPRECATE_HARD
	cl_skip();
#else
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status_list *status;

	opts.flags = GIT_STATUS_OPT_DEFAULTS | GIT_STATUS_OPT_UPDATE_INDEX;
	cl_git_pass(git_status_list_new(&status, g_repo, &opts));
	git_status_list_free(status);

	tick_index(g_index);
	cl_assert_equal_sz(0, diff_with(g_repo, GIT_INDEX_UPDATE_NONE));
#endif
}

void test_diff_indexupdate__status_update_index_flag_is_required(void)
{
#ifdef GIT_DEPRECATE_HARD
	cl_skip();
#else
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	git_status_list *status;

	cl_git_mkfile("status/.git/index.lock", "locked");

	opts.flags = GIT_STATUS_OPT_DEFAULTS | GIT_STATUS_OPT_UPDATE_INDEX;
	cl_git_fail_with(GIT_ELOCKED,
		git_status_list_new(&status, g_repo, &opts));

	cl_must_pass(p_unlink("status/.git/index.lock"));
#endif
}

void test_diff_indexupdate__updates_given_index_not_repository_index(void)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_str repo_before = GIT_STR_INIT, repo_after = GIT_STR_INIT,
	        other_before = GIT_STR_INIT, other_after = GIT_STR_INIT;
	git_index *other;
	git_diff *diff;

	cl_git_pass(git_futils_cp("status/.git/index",
		"status/.git/other_index", 0644));
	cl_git_pass(git_index_open(&other, "status/.git/other_index"));
	tick_index(other);

	read_index_file(&repo_before);
	cl_git_pass(git_futils_readbuffer(&other_before, "status/.git/other_index"));

	cl_git_pass(git_diff_index_to_workdir(&diff, g_repo, other, &opts));
	git_diff_free(diff);

	read_index_file(&repo_after);
	cl_git_pass(git_futils_readbuffer(&other_after, "status/.git/other_index"));

	/* the index that was diffed was updated, the repository's was not */
	cl_assert(git_str_cmp(&other_before, &other_after) != 0);
	cl_assert(git_str_cmp(&repo_before, &repo_after) == 0);
	cl_assert(!git_index_is_dirty(other));
	cl_assert(!git_index_is_dirty(g_index));

	git_index_free(other);
	git_str_dispose(&repo_before);
	git_str_dispose(&repo_after);
	git_str_dispose(&other_before);
	git_str_dispose(&other_after);
}

static git_index *in_memory_index(void)
{
	git_index *index;
	git_tree *head;

	cl_git_pass(git_index_new(&index));
	cl_git_pass(git_repository_head_tree(&head, g_repo));
	cl_git_pass(git_index_read_tree(index, head));
	git_tree_free(head);

	return index;
}

void test_diff_indexupdate__best_effort_skips_in_memory_index(void)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_index *index = in_memory_index();
	const git_index_entry *entry;
	git_diff *diff;

	cl_git_pass(git_diff_index_to_workdir(&diff, g_repo, index, &opts));
	git_diff_free(diff);

	opts.update_index = GIT_INDEX_UPDATE_BEST_EFFORT;
	cl_git_pass(git_diff_index_to_workdir(&diff, g_repo, index, &opts));
	git_diff_free(diff);

	/* entries read from a tree have no stat data; it was not refreshed */
	cl_assert((entry = git_index_get_bypath(index, "current_file", 0)) != NULL);
	cl_assert_equal_i(0, entry->mtime.seconds);
	cl_assert_equal_i(0, entry->file_size);

	git_index_free(index);
}

void test_diff_indexupdate__required_fails_on_in_memory_index(void)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_index *index = in_memory_index();
	git_diff *diff;

	opts.update_index = GIT_INDEX_UPDATE_REQUIRED;
	cl_git_fail(git_diff_index_to_workdir(&diff, g_repo, index, &opts));

	git_index_free(index);
}

void test_diff_indexupdate__unparseable_optional_locks_is_ignored(void)
{
	git_repository *repo;

	cl_setenv("GIT_OPTIONAL_LOCKS", "not-a-boolean");
	cl_git_pass(git_repository_open_ext(&repo, "status",
		GIT_REPOSITORY_OPEN_FROM_ENV, NULL));

	assert_index_updated(repo, GIT_INDEX_UPDATE_DEFAULT, true);

	git_repository_free(repo);
}

static void add_all(void)
{
	git_index *index;

	/* operate on a separate index object so that we can see if anything
	 * other than our own explicit write touches the file on disk */
	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_update_all(index, NULL, NULL, NULL));
	git_index_free(index);
}

void test_diff_indexupdate__index_update_all_does_not_write_index(void)
{
	assert_index_file_unchanged_by(add_all);
}
