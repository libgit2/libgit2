#include "blame_helpers.h"

/*
 * A hunk's previous_commit_id and previous_path: what its commit's
 * version of the file was compared with, as `git blame --porcelain`
 * reports in its "previous" lines.  The expected results were checked
 * against git on the same histories.
 */

static git_repository *g_repo;
static git_blame *g_blame;

void test_blame_previous__initialize(void)
{
	cl_git_pass(git_repository_init(&g_repo, "blame_previous", true));
	g_blame = NULL;
}

void test_blame_previous__cleanup(void)
{
	git_blame_free(g_blame);
	git_repository_free(g_repo);
	cl_fixture_cleanup("blame_previous");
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

#define FILL "one\ntwo\nthree\nfour\n"

static void commit(
	git_oid *out,
	const char *path1, const char *content1,
	const char *path2, const char *content2,
	int64_t time,
	const git_oid *parents,
	size_t parent_count)
{
	blame_file files[2];
	size_t count = 0;

	if (path1) {
		files[count].path = path1;
		files[count].content = content1;
		files[count].mode = 0;
		count++;
	}

	if (path2) {
		files[count].path = path2;
		files[count].content = content2;
		files[count].mode = 0;
		count++;
	}

	blame_commit_files(out, g_repo, files, count, time,
		parents, parent_count);
}

static void blame_at(const git_oid *newest, const char *path, uint32_t flags)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_blame_free(g_blame);
	g_blame = NULL;

	git_oid_cpy(&opts.newest_commit, newest);
	opts.flags = flags;

	cl_git_pass(git_blame_file(&g_blame, g_repo, path, &opts));
}

static void check_previous(
	git_blame *blame,
	size_t line,
	const git_oid *commit,
	const git_oid *previous,
	const char *previous_path)
{
	const git_blame_hunk *hunk = git_blame_hunk_byline(blame, line);

	cl_assert(hunk);

	/* No commit: the line is not committed. */
	if (commit)
		cl_assert_equal_oid(commit, &hunk->final_commit_id);
	else
		cl_assert(git_oid_is_zero(&hunk->final_commit_id));

	if (previous) {
		cl_assert_equal_oid(previous, &hunk->previous_commit_id);
		cl_assert_equal_s(previous_path, hunk->previous_path);
	} else {
		cl_assert(git_oid_is_zero(&hunk->previous_commit_id));
		cl_assert_equal_p(NULL, hunk->previous_path);
	}
}

/*
 * Z:  old = X,           g = FILL
 * A:  old = X,           g = FILL Y
 * B:  f = X Y (renamed), g = FILL
 *
 * Z is the root: its lines have no previous.  B's lines were compared
 * with old in A.  With -C, Y is found in A's g, which was compared with
 * g in Z.
 */
void test_blame_previous__linear_rename_and_copy(void)
{
	git_oid z, a, b;

	commit(&z, "old", X, "g", FILL, 1000000000, NULL, 0);
	commit(&a, "old", X, "g", FILL Y, 1000000100, &z, 1);
	commit(&b, "f", X Y, "g", FILL, 1000000200, &a, 1);

	blame_at(&b, "f", 0);
	check_previous(g_blame, 1, &z, NULL, NULL);
	check_previous(g_blame, 5, &b, &a, "old");

	blame_at(&b, "f", GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES);
	check_previous(g_blame, 1, &z, NULL, NULL);
	check_previous(g_blame, 5, &a, &z, "g");
}

/*
 * Z:  g = base
 * S:  (child of Z) adds f = one two
 * M1: (child of Z) changes g
 * M:  merge of M1 and S, f = one two three
 *
 * S added f, so its lines have no previous.  M's first parent has no f:
 * its line was compared with f in S, the second parent.
 */
void test_blame_previous__merge_first_parent_lacks_file(void)
{
	git_oid z, s, m1, m, parents[2];

	commit(&z, "g", "base\n", NULL, NULL, 1000000000, NULL, 0);
	commit(&s, "f", "one\ntwo\n", "g", "base\n", 1000000100, &z, 1);
	commit(&m1, "g", "base2\n", NULL, NULL, 1000000200, &z, 1);

	git_oid_cpy(&parents[0], &m1);
	git_oid_cpy(&parents[1], &s);
	commit(&m, "f", "one\ntwo\nthree\n", "g", "base2\n", 1000000300, parents, 2);

	blame_at(&m, "f", 0);
	check_previous(g_blame, 1, &s, NULL, NULL);
	check_previous(g_blame, 3, &m, &s, "f");
}

/*
 * Lines that are not committed were compared with the file in the
 * commit the blame started from; committed lines keep their own.
 */
void test_blame_previous__buffer(void)
{
	git_blame *buffer_blame;
	git_oid a, b;

	commit(&a, "f", "one\n", NULL, NULL, 1000000000, NULL, 0);
	commit(&b, "f", "one\ntwo\n", NULL, NULL, 1000000100, &a, 1);

	blame_at(&b, "f", 0);
	cl_git_pass(git_blame_update_from_buffer(&buffer_blame, g_blame,
		"one\ntwo\nthree\n", 14));

	check_previous(buffer_blame, 1, &a, NULL, NULL);
	check_previous(buffer_blame, 2, &b, &a, "f");
	check_previous(buffer_blame, 3, NULL, &b, "f");

	git_blame_free(buffer_blame);
}
