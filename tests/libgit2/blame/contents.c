#include "blame_helpers.h"

/*
 * Blaming contents that are not committed, as git blames a working
 * copy: the contents are a commit of their own, whose parent is the
 * newest commit and whose tree is the index.  Lines can be found moved
 * within the parent's file or copied from its other files.  The
 * expected results were checked against `git blame` on the same
 * repositories.
 */

static git_repository *g_repo;
static git_blame *g_blame;
static git_oid g_zero;

void test_blame_contents__initialize(void)
{
	cl_git_pass(git_repository_init(&g_repo, "blame_contents", false));
	git_oid_clear(&g_zero, GIT_OID_SHA1);
	g_blame = NULL;
}

void test_blame_contents__cleanup(void)
{
	git_blame_free(g_blame);
	git_repository_free(g_repo);
	cl_fixture_cleanup("blame_contents");
}

#define X \
	"int copied_function(int first_argument)\n" \
	"{\n" \
	"\treturn first_argument * another_value + something_else;\n" \
	"}\n"

#define Y \
	"int moved_function(int some_argument)\n" \
	"{\n" \
	"\treturn some_argument - subtracted_value + added_value;\n" \
	"}\n"

#define SMALL "int x;\n"

/* A commit of `f` and `g` (either may be NULL), also put in the index. */
static void commit2(git_oid *out, const char *f, const char *g)
{
	blame_file files[2];
	size_t count = 0;
	git_commit *commit;
	git_tree *tree;
	git_index *index;

	if (f) {
		files[count].path = "f";
		files[count].content = f;
		files[count].mode = 0;
		count++;
	}

	if (g) {
		files[count].path = "g";
		files[count].content = g;
		files[count].mode = 0;
		count++;
	}

	blame_commit_files(out, g_repo, files, count, 1000000000, NULL, 0);

	cl_git_pass(git_commit_lookup(&commit, g_repo, out));
	cl_git_pass(git_commit_tree(&tree, commit));
	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_read_tree(index, tree));
	cl_git_pass(git_index_write(index));

	git_index_free(index);
	git_tree_free(tree);
	git_commit_free(commit);
}

/* Put `content` in the index at `path`, as `git add` would. */
static void stage(const char *path, const char *content)
{
	git_index *index;
	git_index_entry entry = {{0}};

	entry.path = path;
	entry.mode = GIT_FILEMODE_BLOB;

	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_add_from_buffer(index, &entry,
		content, strlen(content)));
	cl_git_pass(git_index_write(index));
	git_index_free(index);
}

static int blame_contents(
	const char *path,
	const git_oid *newest,
	uint32_t flags,
	const char *contents)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_blame_free(g_blame);
	g_blame = NULL;

	git_oid_cpy(&opts.newest_commit, newest);
	opts.flags = flags;

	return git_blame_file_from_buffer(&g_blame, g_repo, path,
		contents, strlen(contents), &opts);
}

/* Lines `first` to `last` (1-based) came from `path` at `commit`. */
static void check_lines(
	size_t first, size_t last,
	const git_oid *commit, const char *path, size_t orig_first)
{
	size_t i;

	for (i = first; i <= last; i++) {
		const git_blame_hunk *hunk = git_blame_hunk_byline(g_blame, i);

		cl_assert(hunk);
		cl_assert_equal_oid(commit, &hunk->final_commit_id);
		cl_assert_equal_s(path, hunk->orig_path);
		cl_assert_equal_i(orig_first + (i - first),
			hunk->orig_start_line_number +
			(i - hunk->final_start_line_number));
	}
}

/* Lines `first` to `last` are not committed; `previous` is as given. */
static void check_uncommitted(
	size_t first, size_t last,
	const git_oid *previous, const char *previous_path)
{
	size_t i;

	for (i = first; i <= last; i++) {
		const git_blame_hunk *hunk = git_blame_hunk_byline(g_blame, i);

		cl_assert(hunk);
		cl_assert_equal_oid(&g_zero, &hunk->final_commit_id);

		if (previous) {
			cl_assert_equal_oid(previous, &hunk->previous_commit_id);
			cl_assert_equal_s(previous_path, hunk->previous_path);
		} else {
			cl_assert(hunk->previous_path == NULL);
		}
	}
}

/*
 * HEAD:      f = X Y
 * contents:  f = Y X
 *
 * The diff finds Y unchanged and X added; -M finds X moved.
 */
void test_blame_contents__moved_within_file(void)
{
	git_oid a;

	commit2(&a, X Y, NULL);

	cl_git_pass(blame_contents("f", &a, 0, Y X));
	check_lines(1, 4, &a, "f", 5);
	check_uncommitted(5, 8, &a, "f");

	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_SAME_FILE, Y X));
	check_lines(1, 4, &a, "f", 5);
	check_lines(5, 8, &a, "f", 1);
}

/*
 * HEAD:      f = SMALL,  g = X
 * contents:  f = SMALL X
 *
 * g is unchanged in the index, so only -C -C -C looks in it.
 */
void test_blame_contents__copied_from_unchanged_file(void)
{
	git_oid a;

	commit2(&a, SMALL, X);

	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, SMALL X));
	check_lines(1, 1, &a, "f", 1);
	check_uncommitted(2, 5, &a, "f");

	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES, SMALL X));
	check_uncommitted(2, 5, &a, "f");

	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES, SMALL X));
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 5, &a, "g", 1);
}

/*
 * HEAD:      f = SMALL,  g = X
 * index:     g = Y
 * contents:  f = SMALL X
 *
 * g is changed in the index, so -C looks in it.
 */
void test_blame_contents__copied_from_staged_file(void)
{
	git_oid a;

	commit2(&a, SMALL, X);
	stage("g", Y);

	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_SAME_FILE, SMALL X));
	check_uncommitted(2, 5, &a, "f");

	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, SMALL X));
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 5, &a, "g", 1);
}

/*
 * HEAD:      g = X
 * index:     h = SMALL
 * contents:  h = SMALL X
 *
 * h is not in HEAD: every line is uncommitted, with no previous,
 * unless -C -C finds X in g, as it does for a new file.
 */
void test_blame_contents__staged_new_file(void)
{
	git_oid a;

	commit2(&a, NULL, X);
	stage("h", SMALL);

	cl_git_pass(blame_contents("h", &a, 0, SMALL X));
	check_uncommitted(1, 5, NULL, NULL);

	cl_git_pass(blame_contents("h", &a,
		GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, SMALL X));
	check_uncommitted(1, 5, NULL, NULL);

	cl_git_pass(blame_contents("h", &a,
		GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES, SMALL X));
	check_uncommitted(1, 1, NULL, NULL);
	check_lines(2, 5, &a, "g", 1);
}

/* A path in neither HEAD nor the index cannot be blamed, as in git. */
void test_blame_contents__unknown_path(void)
{
	git_oid a;

	commit2(&a, NULL, X);

	cl_git_fail_with(GIT_ENOTFOUND,
		blame_contents("h", &a, 0, SMALL X));
}

/* git_blame_buffer finds moves when the base blame looked for them. */
void test_blame_contents__buffer_finds_moves(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_blame *base;
	git_oid a;

	commit2(&a, X Y, NULL);

	git_oid_cpy(&opts.newest_commit, &a);
	opts.flags = GIT_BLAME_TRACK_COPIES_SAME_FILE;

	cl_git_pass(git_blame_file(&base, g_repo, "f", &opts));
	cl_git_pass(git_blame_buffer(&g_blame, base, Y X, strlen(Y X)));
	git_blame_free(base);

	check_lines(1, 4, &a, "f", 5);
	check_lines(5, 8, &a, "f", 1);
}
