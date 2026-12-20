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
		diff, path, &opts, 0));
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
		&idx, &similarity, diff, "songof7cities.txt", &opts, 0));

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
		&idx, &similarity, diff, "songofseven.txt", &opts, 0));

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
		&idx, &similarity, diff, "ikeepsix.txt", &opts, 0));

	/* not in the diff at all */
	cl_git_fail_with(GIT_ENOTFOUND, git_diff__find_similar_source(
		&idx, &similarity, diff, "nonexistent.txt", &opts, 0));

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
			actual, expected_delta->new_file.path, &opts, 0));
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

/*
 * GIT_DIFF_FIND_SOURCE_BASENAME: git's rename detection tries a source
 * with the same file name first, and takes it if it is close enough,
 * even if another source is more similar.
 */

typedef struct {
	const char *path; /* "name" or "dir/name" */
	const char *content;
} tree_file;

static void build_tree(git_oid *out, const tree_file *files, size_t count)
{
	git_treebuilder *root, *sub;
	git_oid blob_id, sub_id;
	const char *dir = NULL, *slash;
	char dir_name[64];
	size_t dir_len, i;

	cl_git_pass(git_treebuilder_new(&root, g_repo, NULL));
	cl_git_pass(git_treebuilder_new(&sub, g_repo, NULL));

	for (i = 0; i < count; i++) {
		slash = strchr(files[i].path, '/');

		cl_git_pass(git_blob_create_from_buffer(&blob_id, g_repo,
			files[i].content, strlen(files[i].content)));

		if (slash) {
			/* one subdirectory is enough for these tests */
			cl_assert(!dir || strncmp(dir, files[i].path,
				(size_t)(slash - files[i].path)) == 0);
			dir = files[i].path;
			cl_git_pass(git_treebuilder_insert(NULL, sub, slash + 1,
				&blob_id, GIT_FILEMODE_BLOB));
		} else {
			cl_git_pass(git_treebuilder_insert(NULL, root,
				files[i].path, &blob_id, GIT_FILEMODE_BLOB));
		}
	}

	if (dir) {
		dir_len = (size_t)(strchr(dir, '/') - dir);

		cl_assert(dir_len < sizeof(dir_name));
		memcpy(dir_name, dir, dir_len);
		dir_name[dir_len] = '\0';

		cl_git_pass(git_treebuilder_write(&sub_id, sub));
		cl_git_pass(git_treebuilder_insert(NULL, root, dir_name,
			&sub_id, GIT_FILEMODE_TREE));
	}

	cl_git_pass(git_treebuilder_write(out, root));
	git_treebuilder_free(sub);
	git_treebuilder_free(root);
}

static git_diff *diff_files(
	const tree_file *old_files, size_t old_count,
	const tree_file *new_files, size_t new_count)
{
	git_oid old_id, new_id;
	git_tree *old_tree, *new_tree;
	git_diff *diff;

	build_tree(&old_id, old_files, old_count);
	build_tree(&new_id, new_files, new_count);

	cl_git_pass(git_tree_lookup(&old_tree, g_repo, &old_id));
	cl_git_pass(git_tree_lookup(&new_tree, g_repo, &new_id));
	cl_git_pass(git_diff_tree_to_tree(&diff, g_repo,
		old_tree, new_tree, NULL));

	git_tree_free(old_tree);
	git_tree_free(new_tree);
	return diff;
}

static const char *source_of(
	git_diff *diff, const char *path, uint32_t find_flags,
	unsigned int flags, uint16_t *similarity)
{
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	size_t source_idx;

	opts.flags = find_flags;

	cl_git_pass(git_diff__find_similar_source(&source_idx, similarity,
		diff, path, &opts, flags));
	return git_diff_get_delta(diff, source_idx)->old_file.path;
}

#define LINES(a, b, c, d) \
	"line one\nline two\nline three\nline four\nline five\n" \
	"line six\nline seven\nline eight\nline nine\nline ten\n" \
	"line eleven\nline twelve\nline thirteen\nline fourteen\n" \
	"line fifteen\nline sixteen\n" a "\n" b "\n" c "\n" d "\n"

static const char *target = LINES("alpha", "beta", "gamma", "delta");
static const char *closest = LINES("alpha", "beta", "gamma", "DELTA");
static const char *similar = LINES("alpha", "BETA", "GAMMA", "DELTA");

void test_diff_findsource__basename_wins_over_closer_source(void)
{
	tree_file old_files[] = {
		{ "closest.txt", NULL }, { "old/name.txt", NULL } };
	tree_file new_files[] = { { "name.txt", NULL } };
	git_diff *diff;
	uint16_t closest_score, name_score;

	old_files[0].content = closest;
	old_files[1].content = similar;
	new_files[0].content = target;

	diff = diff_files(old_files, 2, new_files, 1);

	/* Without the hint, the most similar source wins... */
	cl_assert_equal_s("closest.txt", source_of(diff, "name.txt",
		GIT_DIFF_FIND_RENAMES, 0, &closest_score));

	/* ...with it, the one with the same name, if it is close enough. */
	cl_assert_equal_s("old/name.txt", source_of(diff, "name.txt",
		GIT_DIFF_FIND_RENAMES, GIT_DIFF_FIND_SOURCE_BASENAME,
		&name_score));

	cl_assert(name_score < closest_score);
	cl_assert(name_score >= 75);

	git_diff_free(diff);
}

/* Below halfway from the threshold to identical: search as usual. */
void test_diff_findsource__basename_not_close_enough(void)
{
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	tree_file old_files[] = {
		{ "closest.txt", NULL }, { "old/name.txt", NULL } };
	tree_file new_files[] = { { "name.txt", NULL } };
	git_diff *diff;
	uint16_t score;
	size_t source_idx;

	old_files[0].content = closest;
	old_files[1].content = similar;
	new_files[0].content = target;

	diff = diff_files(old_files, 2, new_files, 1);

	/* old/name.txt scores at least 75 above; with a threshold of 90
	 * it needs 95 to be taken without looking at the others. */
	opts.flags = GIT_DIFF_FIND_RENAMES;
	opts.rename_threshold = 90;

	cl_git_pass(git_diff__find_similar_source(&source_idx, &score, diff,
		"name.txt", &opts, 0));
	cl_assert_equal_s("closest.txt",
		git_diff_get_delta(diff, source_idx)->old_file.path);

	cl_git_pass(git_diff__find_similar_source(&source_idx, &score, diff,
		"name.txt", &opts, GIT_DIFF_FIND_SOURCE_BASENAME));
	cl_assert_equal_s("closest.txt",
		git_diff_get_delta(diff, source_idx)->old_file.path);

	git_diff_free(diff);
}

/*
 * Two sources with the target's name (name.txt and old/name.txt): we do
 * not know which to prefer, so neither is.
 */
void test_diff_findsource__basename_not_unique(void)
{
	tree_file old_files[] = {
		{ "closest.txt", NULL }, { "name.txt", NULL },
		{ "old/name.txt", NULL } };
	tree_file new_files[] = { { "new/name.txt", NULL } };
	git_diff *diff;
	uint16_t score;

	old_files[0].content = closest;
	old_files[1].content = similar;
	old_files[2].content = similar;
	new_files[0].content = target;

	diff = diff_files(old_files, 3, new_files, 1);

	cl_assert_equal_s("closest.txt", source_of(diff, "new/name.txt",
		GIT_DIFF_FIND_RENAMES, GIT_DIFF_FIND_SOURCE_BASENAME, &score));

	git_diff_free(diff);
}

/* Looking for copies: no shortcut, as in git. */
void test_diff_findsource__basename_not_for_copies(void)
{
	tree_file old_files[] = {
		{ "closest.txt", NULL }, { "old/name.txt", NULL } };
	tree_file new_files[] = { { "name.txt", NULL } };
	git_diff *diff;
	uint16_t score;

	old_files[0].content = closest;
	old_files[1].content = similar;
	new_files[0].content = target;

	diff = diff_files(old_files, 2, new_files, 1);

	cl_assert_equal_s("closest.txt", source_of(diff, "name.txt",
		GIT_DIFF_FIND_RENAMES | GIT_DIFF_FIND_COPIES,
		GIT_DIFF_FIND_SOURCE_BASENAME, &score));

	git_diff_free(diff);
}

static void check_score(
	const char *old_rev,
	const char *new_rev,
	const char *path,
	const char *expected_source,
	uint16_t expected_score)
{
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	git_diff *diff = diff_trees(old_rev, new_rev);
	size_t source_idx;
	uint16_t similarity;

	opts.flags = GIT_DIFF_FIND_RENAMES;
	opts.rename_threshold = 1;

	cl_git_pass(git_diff__find_similar_source(&source_idx, &similarity,
		diff, path, &opts, 0));
	cl_assert_equal_s(expected_source,
		git_diff_get_delta(diff, source_idx)->old_file.path);
	cl_assert_equal_i(expected_score, similarity);

	git_diff_free(diff);
}

/* The expected scores are from `git diff -M1%`. */
void test_diff_findsource__scores_like_core_git(void)
{
	check_score("1c068de", "19dd32d", "songof7cities.txt", "sevencities.txt", 82);
	check_score("1c068de", "19dd32d", "untimely.txt", "songofseven.txt", 96);
	check_score("31e47d8", "19dd32d", "ikeepsix.txt", "serving.txt", 88);
	check_score("31e47d8", "be053a1", "sixserving.txt", "sevencities.txt", 82);

	/* Both sources score 1%: the first in path order is used. */
	check_score("2bc7f35", "19dd32d", "untimely.txt", "sevencities.txt", 1);
}
