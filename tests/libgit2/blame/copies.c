#include "blame_helpers.h"

/*
 * Lines moved within a file and copied from other files: the
 * GIT_BLAME_TRACK_COPIES_* flags, which are git blame's -M, -C, -C -C
 * and -C -C -C.  Each test builds its history in a scratch repository;
 * the expected results were checked against `git blame` on the same
 * histories.
 */

static git_repository *g_repo;
static git_blame *g_blame;

void test_blame_copies__initialize(void)
{
	cl_git_pass(git_repository_init(&g_repo, "blame_copies", true));
	g_blame = NULL;
}

void test_blame_copies__cleanup(void)
{
	git_blame_free(g_blame);
	git_repository_free(g_repo);
	cl_fixture_cleanup("blame_copies");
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

static void commit2(
	git_oid *out,
	const char *f, const char *g,
	int64_t time,
	const git_oid *parent)
{
	blame_file files[2];
	size_t count = 0;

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

	blame_commit_files(out, g_repo, files, count, time,
		parent, parent ? 1 : 0);
}

static void blame_at(
	const git_oid *newest,
	uint32_t flags,
	uint16_t min_match,
	uint16_t min_copy)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_blame_free(g_blame);
	g_blame = NULL;

	git_oid_cpy(&opts.newest_commit, newest);
	opts.flags = flags;
	opts.min_match_characters = min_match;
	opts.min_copy_characters = min_copy;

	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
}

/* Lines `first` to `last` (1-based) came from `path` at `commit`. */
static void check_lines(
	size_t first, size_t last,
	const git_oid *commit, const char *path, size_t orig_first)
{
	const git_blame_hunk *hunk;
	size_t i;

	for (i = first; i <= last; i++) {
		hunk = git_blame_hunk_byline(g_blame, i);

		cl_assert(hunk);
		cl_assert_equal_oid(commit, &hunk->final_commit_id);
		cl_assert_equal_s(path, hunk->orig_path);
		cl_assert_equal_i(orig_first + (i - first),
			hunk->orig_start_line_number +
			(i - hunk->final_start_line_number));
	}
}

/*
 * A:  f = X Y
 * B:  f = Y X
 *
 * The diff finds Y unchanged and X added; -M finds X moved.
 */
void test_blame_copies__moved_within_file(void)
{
	git_oid a, b;

	commit2(&a, X Y, NULL, 1000000000, NULL);
	commit2(&b, Y X, NULL, 1000000100, &a);

	blame_at(&b, 0, 0, 0);
	check_lines(1, 4, &a, "f", 5);
	check_lines(5, 8, &b, "f", 5);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_FILE, 0, 0);
	check_lines(1, 4, &a, "f", 5);
	check_lines(5, 8, &a, "f", 1);
}

/*
 * A move must score more than min_match_characters (one more than
 * the number of alphanumeric characters it covers): X scores 78.
 */
void test_blame_copies__moves_need_enough_characters(void)
{
	git_oid a, b;

	commit2(&a, X Y, NULL, 1000000000, NULL);
	commit2(&b, Y X, NULL, 1000000100, &a);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_FILE, 80, 0);
	check_lines(5, 8, &b, "f", 5);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_FILE, 70, 0);
	check_lines(5, 8, &a, "f", 1);

	/* Only the bound for moves decides, as git's -M<num> and -C<num>. */
	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 80, 10);
	check_lines(5, 8, &b, "f", 5);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 70, 90);
	check_lines(5, 8, &a, "f", 1);
}

/*
 * A:  f = SMALL,    g = X
 * B:  f = SMALL X,  g = Y
 *
 * X was copied from g, which B also modified: -C finds it, -M does not.
 */
void test_blame_copies__copied_from_modified_file(void)
{
	git_oid a, b;

	commit2(&a, SMALL, X, 1000000000, NULL);
	commit2(&b, SMALL X, Y, 1000000100, &a);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_FILE, 0, 0);
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 5, &b, "f", 2);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 0, 0);
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 5, &a, "g", 1);
}

/*
 * A:  g = X
 * B:  f = SMALL X (new),  g = X
 *
 * g is unchanged, so only -C -C looks in it, and only because f is new.
 */
void test_blame_copies__copied_into_new_file(void)
{
	git_oid a, b;

	commit2(&a, NULL, X, 1000000000, NULL);
	commit2(&b, SMALL X, X, 1000000100, &a);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 0, 0);
	check_lines(1, 5, &b, "f", 1);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES, 0, 0);
	check_lines(1, 1, &b, "f", 1);
	check_lines(2, 5, &a, "g", 1);
}

/*
 * A:  f = SMALL,    g = X
 * B:  f = SMALL X,  g = X
 *
 * f is not new, so -C -C does not look in the unchanged g; -C -C -C does.
 */
void test_blame_copies__copied_into_existing_file(void)
{
	git_oid a, b;

	commit2(&a, SMALL, X, 1000000000, NULL);
	commit2(&b, SMALL X, X, 1000000100, &a);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES, 0, 0);
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 5, &b, "f", 2);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES, 0, 0);
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 5, &a, "g", 1);
}

/*
 * Copies need more than moves by default (as in git: 40 characters,
 * against 20): these two lines score 27, so are not taken to be a copy
 * unless min_copy_characters is lowered.  As in git, the bound for
 * moves (-M<num>) does not change the bound for copies (-C<num>).
 */
void test_blame_copies__small_copies_need_lower_threshold(void)
{
	git_oid a, b;

#define BIG "int unrelated_function_name(void);\n"
#define SM "int small_value;\nint other_value;\n"

	commit2(&a, BIG, SM, 1000000000, NULL);
	commit2(&b, BIG SM, "x", 1000000100, &a);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 0, 0);
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 3, &b, "f", 2);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 20, 0);
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 3, &b, "f", 2);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 0, 20);
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 3, &a, "g", 1);

#undef BIG
#undef SM
}

/*
 * A:  f = X,       g = FILL Y
 * B:  f = X Y,     g = FILL
 *
 * With -C, lines 1-4 come from f and lines 5-8 from g, both in A and at
 * consecutive original line numbers: they are still two hunks, as in
 * git, because they came from different files.
 */
#define FILL "one\ntwo\nthree\nfour\n"

void test_blame_copies__hunks_split_by_source_file(void)
{
	git_oid a, b;

	commit2(&a, X, FILL Y, 1000000000, NULL);
	commit2(&b, X Y, FILL, 1000000100, &a);

	blame_at(&b, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 0, 0);
	check_lines(1, 4, &a, "f", 1);
	check_lines(5, 8, &a, "g", 5);
	cl_assert_equal_i(2, git_blame_hunkcount(g_blame));
}

/*
 * A:       f = X Y,          g = FILL
 * buffer:  f = Y X FILL SMALL
 *
 * Uncommitted lines can be moved and copied, too: X was moved, and FILL
 * was copied from g, which is unchanged.
 */
void test_blame_copies__from_buffer(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	const git_blame_hunk *hunk;
	const char *buffer = Y X FILL SMALL;
	git_oid a;

	commit2(&a, X Y, FILL, 1000000000, NULL);

	git_oid_cpy(&opts.newest_commit, &a);
	opts.flags = GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES;
	opts.min_copy_characters = 10;

	cl_git_pass(git_blame_file_from_buffer(&g_blame, g_repo, "f",
		buffer, strlen(buffer), &opts));
	check_lines(1, 4, &a, "f", 5);
	check_lines(5, 8, &a, "f", 1);
	check_lines(9, 12, &a, "g", 1);

	hunk = git_blame_hunk_byline(g_blame, 13);
	cl_assert(hunk);
	cl_assert_equal_i(GIT_BLAME_HUNK_UNCOMMITTED, hunk->status);
}

/*
 * A:   f = Y SMALL Y,  g = X
 * P2:  f = Y SMALL Y,  g = X   (the same tree, another commit)
 * M:   f = Y X Y,      g = SMALL
 *
 * Both parents of the merge have the same file, so only the first is used.
 */
void test_blame_copies__merge_of_identical_parents(void)
{
	blame_file files[2] = {{0}};
	git_oid a, p2, m, parents[2];

	commit2(&a, Y SMALL Y, X, 1000000000, NULL);
	commit2(&p2, Y SMALL Y, X, 1000000100, &a);
	git_oid_cpy(&parents[0], &a);
	git_oid_cpy(&parents[1], &p2);

	files[0].path = "f";
	files[0].content = Y X Y;
	files[1].path = "g";
	files[1].content = SMALL;
	blame_commit_files(&m, g_repo, files, 2, 1000000200, parents, 2);

	blame_at(&m, GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, 0, 0);
	check_lines(1, 4, &a, "f", 1);
	check_lines(5, 8, &a, "g", 1);
	check_lines(9, 12, &a, "f", 6);
}
