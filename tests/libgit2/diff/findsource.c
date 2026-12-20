#include "clar_libgit2.h"
#include "diff_helpers.h"
#include "diff_tform.h"

/*
 * git_diff__find_similar_source: find the source of one file in a
 * diff, without pairing up every added and deleted file.  See
 * rename.c for a description of the "renames" repository.
 */

static git_repository *g_repo = NULL;

void test_diff_findsource__initialize(void)
{
	g_repo = cl_git_sandbox_init("renames");
	cl_repo_set_bool(g_repo, "core.autocrlf", false);
}

void test_diff_findsource__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

static git_diff *diff_trees(const char *old_rev, const char *new_rev)
{
	git_tree *old_tree, *new_tree;
	git_diff *diff;

	old_tree = resolve_commit_oid_to_tree(g_repo, old_rev);
	new_tree = resolve_commit_oid_to_tree(g_repo, new_rev);

	cl_git_pass(git_diff_tree_to_tree(&diff, g_repo,
		old_tree, new_tree, NULL));

	git_tree_free(old_tree);
	git_tree_free(new_tree);
	return diff;
}

static void find_source(
	git_diff *diff,
	const char *path,
	uint32_t flags,
	const char *expected_source,
	uint16_t min_similarity,
	uint16_t max_similarity)
{
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	size_t idx;
	uint16_t similarity;

	opts.flags = flags;

	cl_git_pass(git_diff__find_similar_source(&idx, &similarity,
		diff, path, &opts));
	cl_assert_equal_s(expected_source,
		git_diff_get_delta(diff, idx)->old_file.path);
	cl_assert(similarity >= min_similarity);
	cl_assert(similarity <= max_similarity);
}

/* serving.txt -> sixserving.txt, unchanged */
void test_diff_findsource__exact_rename(void)
{
	git_diff *diff = diff_trees("31e47d8", "2bc7f35");

	find_source(diff, "sixserving.txt", GIT_DIFF_FIND_RENAMES,
		"serving.txt", 100, 100);

	git_diff_free(diff);
}

/* sevencities.txt -> songof7cities.txt, with small changes */
void test_diff_findsource__inexact_rename(void)
{
	git_diff *diff = diff_trees("1c068de", "19dd32d");

	find_source(diff, "songof7cities.txt", GIT_DIFF_FIND_RENAMES,
		"sevencities.txt", 50, 99);

	git_diff_free(diff);
}

/* The inexact rename is not found when only exact matches are wanted. */
void test_diff_findsource__exact_match_only(void)
{
	git_diff *diff = diff_trees("1c068de", "19dd32d");
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	size_t idx;
	uint16_t similarity;

	opts.flags = GIT_DIFF_FIND_RENAMES | GIT_DIFF_FIND_EXACT_MATCH_ONLY;

	cl_git_fail_with(GIT_ENOTFOUND, git_diff__find_similar_source(
		&idx, &similarity, diff, "songof7cities.txt", &opts));

	git_diff_free(diff);
}

/*
 * sevencities.txt is unchanged and also copied to songofseven.txt:
 * that is a copy, found only when looking for copies of unmodified
 * files (which needs the unmodified files in the diff).
 */
void test_diff_findsource__copy_from_unmodified(void)
{
	git_tree *old_tree, *new_tree;
	git_diff_options diff_opts = GIT_DIFF_OPTIONS_INIT;
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	git_diff *diff;
	size_t idx;
	uint16_t similarity;

	old_tree = resolve_commit_oid_to_tree(g_repo, "31e47d8");
	new_tree = resolve_commit_oid_to_tree(g_repo, "2bc7f35");

	diff_opts.flags = GIT_DIFF_INCLUDE_UNMODIFIED;
	cl_git_pass(git_diff_tree_to_tree(&diff, g_repo,
		old_tree, new_tree, &diff_opts));

	opts.flags = GIT_DIFF_FIND_RENAMES;
	cl_git_fail_with(GIT_ENOTFOUND, git_diff__find_similar_source(
		&idx, &similarity, diff, "songofseven.txt", &opts));

	find_source(diff, "songofseven.txt",
		GIT_DIFF_FIND_COPIES | GIT_DIFF_FIND_COPIES_FROM_UNMODIFIED,
		"sevencities.txt", 100, 100);

	git_diff_free(diff);
	git_tree_free(old_tree);
	git_tree_free(new_tree);
}

void test_diff_findsource__not_a_target(void)
{
	git_diff *diff = diff_trees("1c068de", "19dd32d");
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	size_t idx;
	uint16_t similarity;

	opts.flags = GIT_DIFF_FIND_RENAMES;

	/* modified in place, not added */
	cl_git_fail_with(GIT_ENOTFOUND, git_diff__find_similar_source(
		&idx, &similarity, diff, "ikeepsix.txt", &opts));

	/* not in the diff at all */
	cl_git_fail_with(GIT_ENOTFOUND, git_diff__find_similar_source(
		&idx, &similarity, diff, "nonexistent.txt", &opts));

	git_diff_free(diff);
}

/*
 * For every rename git_diff_find_similar reports, the single-file
 * search finds the same source; and it leaves the diff as it was, so
 * that git_diff_find_similar still gives the same answer afterward.
 */
static void check_agrees_with_find_similar(const char *old_rev, const char *new_rev)
{
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	git_diff *expected = diff_trees(old_rev, new_rev);
	git_diff *actual = diff_trees(old_rev, new_rev);
	const git_diff_delta *expected_delta, *actual_delta;
	size_t source_idx, renames = 0, i;
	uint16_t similarity;

	opts.flags = GIT_DIFF_FIND_RENAMES;
	cl_git_pass(git_diff_find_similar(expected, &opts));

	for (i = 0; i < git_diff_num_deltas(expected); i++) {
		expected_delta = git_diff_get_delta(expected, i);

		if (expected_delta->status != GIT_DELTA_RENAMED)
			continue;

		renames++;

		cl_git_pass(git_diff__find_similar_source(&source_idx, &similarity,
			actual, expected_delta->new_file.path, &opts));
		cl_assert_equal_s(expected_delta->old_file.path,
			git_diff_get_delta(actual, source_idx)->old_file.path);
		cl_assert_equal_i(expected_delta->similarity, similarity);
	}

	cl_assert(renames > 0);

	/* The diff was not modified by the searches. */
	cl_git_pass(git_diff_find_similar(actual, &opts));
	cl_assert_equal_i(git_diff_num_deltas(expected), git_diff_num_deltas(actual));

	for (i = 0; i < git_diff_num_deltas(expected); i++) {
		expected_delta = git_diff_get_delta(expected, i);
		actual_delta = git_diff_get_delta(actual, i);

		cl_assert_equal_i(expected_delta->status, actual_delta->status);
		cl_assert_equal_s(expected_delta->old_file.path, actual_delta->old_file.path);
		cl_assert_equal_s(expected_delta->new_file.path, actual_delta->new_file.path);
		cl_assert_equal_i(expected_delta->similarity, actual_delta->similarity);
	}

	git_diff_free(expected);
	git_diff_free(actual);
}

void test_diff_findsource__agrees_with_find_similar(void)
{
	check_agrees_with_find_similar("31e47d8", "2bc7f35");
	check_agrees_with_find_similar("31e47d8", "1c068de");
	check_agrees_with_find_similar("1c068de", "19dd32d");
	check_agrees_with_find_similar("2bc7f35", "19dd32d");
	check_agrees_with_find_similar("31e47d8", "19dd32d");
	check_agrees_with_find_similar("31e47d8", "be053a1");
}
