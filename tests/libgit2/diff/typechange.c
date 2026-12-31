#include "clar_libgit2.h"
#include "diff_helpers.h"

static git_repository *repo;
static git_tree *old_tree, *new_tree;
static git_diff *diff;
static git_patch *patch;
static git_diff_stats *stats;

void test_diff_typechange__cleanup(void)
{
	git_diff_stats_free(stats); stats = NULL;
	git_patch_free(patch); patch = NULL;
	git_diff_free(diff); diff = NULL;
	git_tree_free(old_tree); old_tree = NULL;
	git_tree_free(new_tree); new_tree = NULL;
	cl_git_sandbox_cleanup();
}

static void create_tree(
	git_tree **out,
	const char *path,
	const git_oid *id,
	git_filemode_t mode)
{
	git_treebuilder *builder;
	git_oid tree_id;

	cl_git_pass(git_treebuilder_new(&builder, repo, NULL));
	cl_git_pass(git_treebuilder_insert(NULL, builder, path, id, mode));
	cl_git_pass(git_treebuilder_write(&tree_id, builder));
	git_treebuilder_free(builder);

	cl_git_pass(git_tree_lookup(out, repo, &tree_id));
}

static void create_diff(
	const git_oid *old_id,
	git_filemode_t old_mode,
	const git_oid *new_id,
	git_filemode_t new_mode,
	unsigned int flags)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;

	opts.flags = GIT_DIFF_INCLUDE_TYPECHANGE | flags;
	create_tree(&old_tree, "file", old_id, old_mode);
	create_tree(&new_tree, "file", new_id, new_mode);
	cl_git_pass(git_diff_tree_to_tree(&diff, repo,
		old_tree, new_tree, &opts));
}

/* Do not count end-of-file newline markers as added or deleted lines. */
static int typechange_line_cb(
	const git_diff_delta *delta,
	const git_diff_hunk *hunk,
	const git_diff_line *line,
	void *payload)
{
	if (line->origin == GIT_DIFF_LINE_ADDITION ||
	    line->origin == GIT_DIFF_LINE_DELETION)
		return diff_line_cb(delta, hunk, line, payload);

	return 0;
}

static void check_text_typechange(
	git_filemode_t old_mode,
	git_filemode_t new_mode,
	int additions,
	int deletions)
{
	const git_diff_delta *delta;
	diff_expects expect = {0};
	size_t adds, dels;

	cl_assert_equal_sz(1, git_diff_num_deltas(diff));
	delta = git_diff_get_delta(diff, 0);
	cl_assert_equal_i(GIT_DELTA_TYPECHANGE, delta->status);
	cl_assert_equal_i(old_mode, delta->old_file.mode);
	cl_assert_equal_i(new_mode, delta->new_file.mode);

	cl_git_pass(git_diff_get_stats(&stats, diff));
	cl_assert_equal_sz(1, git_diff_stats_files_changed(stats));
	cl_assert_equal_sz((size_t)additions,
		git_diff_stats_insertions(stats));
	cl_assert_equal_sz((size_t)deletions,
		git_diff_stats_deletions(stats));

	cl_git_pass(git_patch_from_diff(&patch, diff, 0));
	cl_assert_equal_i(GIT_DELTA_TYPECHANGE,
		git_patch_get_delta(patch)->status);
	cl_assert_equal_sz(additions || deletions ? 1 : 0,
		git_patch_num_hunks(patch));
	cl_git_pass(git_patch_line_stats(NULL, &adds, &dels, patch));
	cl_assert_equal_sz((size_t)additions, adds);
	cl_assert_equal_sz((size_t)deletions, dels);

	cl_git_pass(git_diff_foreach(diff, diff_file_cb, diff_binary_cb,
		diff_hunk_cb, typechange_line_cb, &expect));
	cl_assert_equal_i(1, expect.files);
	cl_assert_equal_i(1, expect.file_status[GIT_DELTA_TYPECHANGE]);
	cl_assert_equal_i(0, expect.files_binary);
	cl_assert_equal_i(additions, expect.line_adds);
	cl_assert_equal_i(deletions, expect.line_dels);
}

static void check_symlink_typechange(bool reverse)
{
	git_oid link_id, file_id;
	const char *link = "common\nold\n";
	const char *file = "common\nnew\nextra\n";

	repo = cl_git_sandbox_init("empty_standard_repo");
	cl_git_pass(git_blob_create_from_buffer(&link_id, repo,
		link, strlen(link)));
	cl_git_pass(git_blob_create_from_buffer(&file_id, repo,
		file, strlen(file)));

	/* Count the actual differences, not a full deletion and addition. */
	create_diff(&link_id, GIT_FILEMODE_LINK, &file_id, GIT_FILEMODE_BLOB,
		reverse ? GIT_DIFF_REVERSE : 0);

	if (reverse)
		check_text_typechange(GIT_FILEMODE_BLOB, GIT_FILEMODE_LINK,
			1, 2);
	else
		check_text_typechange(GIT_FILEMODE_LINK, GIT_FILEMODE_BLOB,
			2, 1);
}

void test_diff_typechange__symlink_to_file(void)
{
	check_symlink_typechange(false);
}

void test_diff_typechange__file_to_symlink(void)
{
	check_symlink_typechange(true);
}

void test_diff_typechange__symlink_to_workdir_file(void)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_oid id;

	repo = cl_git_sandbox_init("empty_standard_repo");
	cl_repo_set_bool(repo, "core.symlinks", true);
	cl_git_pass(git_blob_create_from_buffer(&id, repo, "target", 6));
	create_tree(&old_tree, "file", &id, GIT_FILEMODE_LINK);
	cl_git_mkfile("empty_standard_repo/file", "one\ntwo\n");

	opts.flags = GIT_DIFF_INCLUDE_TYPECHANGE;
	cl_git_pass(git_diff_tree_to_workdir(&diff, repo, old_tree, &opts));
	check_text_typechange(GIT_FILEMODE_LINK, GIT_FILEMODE_BLOB, 2, 1);
}

void test_diff_typechange__identical_contents(void)
{
	git_oid id;

	repo = cl_git_sandbox_init("empty_standard_repo");
	cl_git_pass(git_blob_create_from_buffer(&id, repo, "target", 6));
	create_diff(&id, GIT_FILEMODE_LINK, &id, GIT_FILEMODE_BLOB, 0);
	check_text_typechange(GIT_FILEMODE_LINK, GIT_FILEMODE_BLOB, 0, 0);
}

static void check_gitlink_typechange(
	const char *sandbox,
	const char *gitlink,
	bool reverse)
{
	git_oid link_id, file_id;

	repo = cl_git_sandbox_init(sandbox);
	/* Gitlinks may refer to commits that are not in this repository. */
	cl_git_pass(git_oid_from_string(&link_id, gitlink,
		git_repository_oid_type(repo)));
	cl_git_pass(git_blob_create_from_buffer(&file_id, repo,
		"one\ntwo\n", 8));
	create_diff(&link_id, GIT_FILEMODE_COMMIT, &file_id, GIT_FILEMODE_BLOB,
		reverse ? GIT_DIFF_REVERSE : 0);

	if (reverse)
		check_text_typechange(GIT_FILEMODE_BLOB, GIT_FILEMODE_COMMIT,
			1, 2);
	else
		check_text_typechange(GIT_FILEMODE_COMMIT, GIT_FILEMODE_BLOB,
			2, 1);
}

void test_diff_typechange__gitlink_to_file(void)
{
	git_buf buf = GIT_BUF_INIT;

	check_gitlink_typechange("empty_standard_repo",
		"1111111111111111111111111111111111111111", false);

	cl_git_pass(git_diff_stats_to_buf(&buf, stats,
		GIT_DIFF_STATS_FULL | GIT_DIFF_STATS_INCLUDE_SUMMARY, 0));
	cl_assert_equal_s(" file | 3 ++-\n"
		" 1 file changed, 2 insertions(+), 1 deletion(-)\n"
		" mode change 160000 => 100644 file\n", buf.ptr);
	git_buf_dispose(&buf);
}

void test_diff_typechange__file_to_gitlink(void)
{
	check_gitlink_typechange("empty_standard_repo",
		"1111111111111111111111111111111111111111", true);
}

void test_diff_typechange__gitlink_to_file_sha256(void)
{
	check_gitlink_typechange("testrepo_256.git",
		"11111111111111111111111111111111"
		"11111111111111111111111111111111", false);
}

void test_diff_typechange__file_to_gitlink_sha256(void)
{
	check_gitlink_typechange("testrepo_256.git",
		"11111111111111111111111111111111"
		"11111111111111111111111111111111", true);
}

void test_diff_typechange__binary_file(void)
{
	git_oid link_id, file_id;
	const git_diff_delta *delta;
	diff_expects expect = {0};
	git_buf buf = GIT_BUF_INIT;

	repo = cl_git_sandbox_init("empty_standard_repo");
	cl_git_pass(git_blob_create_from_buffer(&link_id, repo, "target", 6));
	cl_git_pass(git_blob_create_from_buffer(&file_id, repo,
		"abc\0def\n", 8));
	create_diff(&link_id, GIT_FILEMODE_LINK, &file_id,
		GIT_FILEMODE_BLOB, 0);

	cl_git_pass(git_diff_get_stats(&stats, diff));
	cl_assert_equal_sz(1, git_diff_stats_files_changed(stats));
	cl_assert_equal_sz(0, git_diff_stats_insertions(stats));
	cl_assert_equal_sz(0, git_diff_stats_deletions(stats));
	delta = git_diff_get_delta(diff, 0);
	cl_assert(delta->flags & GIT_DIFF_FLAG_BINARY);
	cl_git_pass(git_diff_stats_to_buf(&buf, stats, GIT_DIFF_STATS_FULL, 0));
	cl_assert_equal_s(" file | Bin 6 -> 8 bytes\n"
		" 1 file changed, 0 insertions(+), 0 deletions(-)\n", buf.ptr);
	git_buf_dispose(&buf);

	cl_git_pass(git_diff_foreach(diff, diff_file_cb, diff_binary_cb,
		diff_hunk_cb, diff_line_cb, &expect));
	cl_assert_equal_i(1, expect.files);
	cl_assert_equal_i(1, expect.file_status[GIT_DELTA_TYPECHANGE]);
	cl_assert_equal_i(1, expect.files_binary);
	cl_assert_equal_i(0, expect.hunks);
}

static void check_tree_typechange(bool reverse)
{
	git_oid id, tree_id;
	git_tree *subtree;
	const git_diff_delta *delta;

	repo = cl_git_sandbox_init("empty_standard_repo");
	cl_git_pass(git_blob_create_from_buffer(&id, repo, "file\n", 5));
	create_tree(&subtree, "child", &id, GIT_FILEMODE_BLOB);
	git_oid_cpy(&tree_id, git_tree_id(subtree));
	git_tree_free(subtree);

	if (reverse)
		create_diff(&tree_id, GIT_FILEMODE_TREE, &id, GIT_FILEMODE_BLOB,
			GIT_DIFF_INCLUDE_TYPECHANGE_TREES);
	else
		create_diff(&id, GIT_FILEMODE_BLOB, &tree_id, GIT_FILEMODE_TREE,
			GIT_DIFF_INCLUDE_TYPECHANGE_TREES);
	cl_assert_equal_sz(2, git_diff_num_deltas(diff));
	delta = git_diff_get_delta(diff, 0);
	cl_assert_equal_i(GIT_DELTA_TYPECHANGE, delta->status);
	cl_assert_equal_i(GIT_FILEMODE_TREE,
		reverse ? delta->old_file.mode : delta->new_file.mode);
	cl_git_pass(git_patch_from_diff(&patch, diff, 0));
	cl_assert_equal_sz(0, git_patch_num_hunks(patch));
	cl_git_pass(git_diff_get_stats(&stats, diff));
}

void test_diff_typechange__file_to_tree(void)
{
	check_tree_typechange(false);
}

void test_diff_typechange__tree_to_file(void)
{
	check_tree_typechange(true);
}
