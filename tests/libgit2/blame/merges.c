#include "blame_helpers.h"

/*
 * Blame across merges.  Each test builds its history in a scratch
 * repository so that the topology and commit times are explicit.
 * Expected results were checked against `git blame` on equivalent
 * repositories.
 */

static git_repository *g_repo;
static git_blame *g_blame;

void test_blame_merges__initialize(void)
{
	cl_git_pass(git_repository_init(&g_repo, "blame_merges", true));
	g_blame = NULL;
}

void test_blame_merges__cleanup(void)
{
	git_blame_free(g_blame);
	git_repository_free(g_repo);
	cl_fixture_cleanup("blame_merges");
}

/* Create a commit whose tree holds a single file `f` with `content`. */
static void commit_file(
	git_oid *out,
	const char *content,
	int64_t time,
	const git_oid *parent_ids,
	size_t parent_count)
{
	git_treebuilder *tb;
	git_oid blob_id, tree_id;
	git_tree *tree;
	git_signature *sig;
	const git_commit *parents[2] = { NULL, NULL };
	git_commit *owned[2] = { NULL, NULL };
	size_t i;

	cl_assert(parent_count <= 2);

	cl_git_pass(git_blob_create_from_buffer(&blob_id, g_repo,
		content, strlen(content)));
	cl_git_pass(git_treebuilder_new(&tb, g_repo, NULL));
	cl_git_pass(git_treebuilder_insert(NULL, tb, "f", &blob_id,
		GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&tree_id, tb));
	git_treebuilder_free(tb);
	cl_git_pass(git_tree_lookup(&tree, g_repo, &tree_id));

	for (i = 0; i < parent_count; i++) {
		cl_git_pass(git_commit_lookup(&owned[i], g_repo, &parent_ids[i]));
		parents[i] = owned[i];
	}

	cl_git_pass(git_signature_new(&sig, "t", "t@example.com", time, 0));
	cl_git_pass(git_commit_create(out, g_repo, NULL, sig, sig, NULL,
		"commit", tree, parent_count, parents));

	git_signature_free(sig);
	git_tree_free(tree);
	for (i = 0; i < parent_count; i++)
		git_commit_free(owned[i]);
}

static void blame_at(const git_oid *newest, uint32_t flags)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_oid_cpy(&opts.newest_commit, newest);
	opts.flags = flags;

	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
}

static void check_line(size_t lineno, const git_oid *expected)
{
	const git_blame_hunk *hunk = git_blame_hunk_byline(g_blame, lineno);

	cl_assert(hunk);
	cl_assert_equal_oid(expected, &hunk->final_commit_id);
	cl_assert_equal_s("f", hunk->orig_path);
}

/*
 * X - Z
 *  \    \
 *   Y -- M
 *
 * `x2` reaches X only through Y (Z changed it), and `x1` reaches X
 * through both.  Z is older than Y, so a traversal that finishes X
 * before visiting Y loses `x2`.
 */
void test_blame_merges__lines_reach_ancestor_through_both_parents(void)
{
	git_oid x, y, z, m, parents[2];

	commit_file(&x, "x1\nx2\n", 800, NULL, 0);
	commit_file(&z, "x1\nz2\n", 900, &x, 1);
	commit_file(&y, "x1\nx2\ny\n", 1100, &x, 1);
	git_oid_cpy(&parents[0], &y);
	git_oid_cpy(&parents[1], &z);
	commit_file(&m, "x1\nx2\ny\nz2\n", 1200, parents, 2);

	blame_at(&m, 0);

	cl_assert_equal_i(4, git_blame_linecount(g_blame));
	check_line(1, &x);
	check_line(2, &x);
	check_line(3, &y);
	check_line(4, &z);
}

/* Lines the merge resolution introduces belong to the merge. */
void test_blame_merges__lines_added_by_merge(void)
{
	git_oid b, side, mainline, m, parents[2];

	commit_file(&b, "a\nb\nc\n", 100, NULL, 0);
	commit_file(&side, "a\nb\nc\nside\n", 200, &b, 1);
	commit_file(&mainline, "mainline\na\nb\nc\n", 300, &b, 1);
	git_oid_cpy(&parents[0], &mainline);
	git_oid_cpy(&parents[1], &side);
	commit_file(&m, "mainline\na\nEVIL\nb\nc\nside\n", 400, parents, 2);

	blame_at(&m, 0);

	cl_assert_equal_i(6, git_blame_linecount(g_blame));
	check_line(1, &mainline);
	check_line(2, &b);
	check_line(3, &m);
	check_line(4, &b);
	check_line(5, &b);
	check_line(6, &side);
}

/*
 * A line present in both parents is passed to the first parent, even
 * when the second parent is newer.
 */
void test_blame_merges__line_in_both_parents_goes_to_first(void)
{
	git_oid b, p1, p2, m, parents[2];

	commit_file(&b, "a\n", 100, NULL, 0);
	commit_file(&p1, "a\nc\nx\n", 200, &b, 1);
	commit_file(&p2, "a\nc\ny\n", 300, &b, 1);
	git_oid_cpy(&parents[0], &p1);
	git_oid_cpy(&parents[1], &p2);
	commit_file(&m, "a\nc\nx\ny\n", 400, parents, 2);

	blame_at(&m, 0);

	check_line(1, &b);
	check_line(2, &p1);
	check_line(3, &p1);
	check_line(4, &p2);
}

/*
 * When the merge result is identical to one parent, everything is
 * passed to that parent, even if an earlier parent also has the lines.
 */
void test_blame_merges__identical_to_second_parent(void)
{
	git_oid b, p1, p2, m, parents[2];

	commit_file(&b, "a\n", 100, NULL, 0);
	commit_file(&p1, "a\nL\n", 200, &b, 1);
	commit_file(&p2, "a\nL\nc\n", 300, &b, 1);
	git_oid_cpy(&parents[0], &p1);
	git_oid_cpy(&parents[1], &p2);
	commit_file(&m, "a\nL\nc\n", 400, parents, 2);

	blame_at(&m, 0);

	check_line(1, &b);
	check_line(2, &p2);
	check_line(3, &p2);
}

/*
 * Z has a commit time earlier than its parent X.  A traversal by commit
 * time will finish X (reached through Y) before Z hands `x1` to it.
 */
void test_blame_merges__clock_skew(void)
{
	git_oid x, y, z, m, parents[2];

	commit_file(&x, "x1\nx2\n", 1000, NULL, 0);
	commit_file(&z, "x1\nx2\nz\n", 500, &x, 1);
	commit_file(&y, "y1\nx2\ny\n", 1100, &x, 1);
	git_oid_cpy(&parents[0], &y);
	git_oid_cpy(&parents[1], &z);
	commit_file(&m, "x1\nx2\ny\nz\n", 1200, parents, 2);

	blame_at(&m, 0);

	check_line(1, &x);
	check_line(2, &x);
	check_line(3, &y);
	check_line(4, &z);
}

/* With GIT_BLAME_FIRST_PARENT, lines from the second parent belong to the merge. */
void test_blame_merges__first_parent(void)
{
	git_oid x, y, z, m, parents[2];

	commit_file(&x, "x1\nx2\n", 800, NULL, 0);
	commit_file(&z, "x1\nz2\n", 900, &x, 1);
	commit_file(&y, "x1\nx2\ny\n", 1100, &x, 1);
	git_oid_cpy(&parents[0], &y);
	git_oid_cpy(&parents[1], &z);
	commit_file(&m, "x1\nx2\ny\nz2\n", 1200, parents, 2);

	blame_at(&m, GIT_BLAME_FIRST_PARENT);

	check_line(1, &x);
	check_line(2, &x);
	check_line(3, &y);
	check_line(4, &m);
}
