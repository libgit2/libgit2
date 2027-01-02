#include "blame_helpers.h"

/*
 * git_blame_options.oldest_commit, as git's "oldest..newest": every
 * commit the oldest can reach is a boundary, not only the oldest
 * itself.  The expected results were checked against git on the same
 * history.
 */

static git_repository *g_repo;
static git_blame *g_blame;

void test_blame_range__initialize(void)
{
	cl_git_pass(git_repository_init(&g_repo, "blame_range", true));
	g_blame = NULL;
}

void test_blame_range__cleanup(void)
{
	git_blame_free(g_blame);
	git_repository_free(g_repo);
	cl_fixture_cleanup("blame_range");
}

static void check_line(
	size_t line,
	const git_oid *commit,
	bool boundary)
{
	const git_blame_hunk *hunk = git_blame_hunk_byline(g_blame, line);

	cl_assert(hunk);
	cl_assert_equal_oid(commit, &hunk->final_commit_id);
	cl_assert_equal_i(boundary, hunk->boundary);
}

/*
 * Y:  f = 1
 * Z:  f = 1 keep
 * O:  f = 1            (deletes keep; the oldest commit)
 * S:  f = 1 keep side  (a side branch from Z)
 * M:  merge of O and S, f = 1 keep side
 *
 * M's file is S's, so S takes every line, and passes "1" and "keep" to
 * Z.  O can reach Z, so Z is a boundary: the walk stops there and does
 * not go on to Y, though Z is not O.
 */
void test_blame_range__boundary_is_any_commit_oldest_reaches(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_oid y, z, o, s, m, parents[2];

	blame_commit_file(&y, g_repo, "1\n", 0, 1000000000, NULL, 0);
	blame_commit_file(&z, g_repo, "1\nkeep\n", 0, 1000000100, &y, 1);
	blame_commit_file(&o, g_repo, "1\n", 0, 1000000200, &z, 1);
	blame_commit_file(&s, g_repo, "1\nkeep\nside\n", 0, 1000000300, &z, 1);

	git_oid_cpy(&parents[0], &o);
	git_oid_cpy(&parents[1], &s);
	blame_commit_file(&m, g_repo, "1\nkeep\nside\n", 0, 1000000400, parents, 2);

	git_oid_cpy(&opts.newest_commit, &m);
	git_oid_cpy(&opts.oldest_commit, &o);
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));

	check_line(1, &z, true);
	check_line(2, &z, true);
	check_line(3, &s, false);

	/* Without an oldest commit, the walk goes on to the root. */
	git_blame_free(g_blame);
	git_oid_clear(&opts.oldest_commit, GIT_OID_SHA1);
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));

	check_line(1, &y, true);
	check_line(2, &z, false);
	check_line(3, &s, false);
}

/* The buffer's own changes are never a boundary, even if HEAD is. */
void test_blame_range__buffer_with_newest_as_oldest(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	const char *buffer = "1\n2\nnew\n";
	git_oid first, second, uncommitted;

	blame_commit_file(&first, g_repo, "1\n", 0, 1000000000, NULL, 0);
	blame_commit_file(&second, g_repo, "1\n2\n", 0, 1000000100, &first, 1);
	git_oid_clear(&uncommitted, GIT_OID_SHA1);

	git_oid_cpy(&opts.newest_commit, &second);
	git_oid_cpy(&opts.oldest_commit, &second);
	cl_git_pass(git_blame_file_from_buffer(&g_blame, g_repo, "f",
		buffer, strlen(buffer), &opts));

	check_line(1, &second, true);
	check_line(2, &second, true);
	check_line(3, &uncommitted, false);
}

/* A root can still be a boundary if the oldest commit can reach it. */
void test_blame_range__root_is_not_a_boundary(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_oid first, second;

	blame_commit_file(&first, g_repo, "1\n", 0, 1000000000, NULL, 0);
	blame_commit_file(&second, g_repo, "1\n2\n", 0, 1000000100, &first, 1);

	opts.flags = GIT_BLAME_ROOT_NOT_BOUNDARY;
	git_oid_cpy(&opts.newest_commit, &second);
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));

	check_line(1, &first, false);
	check_line(2, &second, false);

	git_blame_free(g_blame);
	git_oid_cpy(&opts.oldest_commit, &first);
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));

	check_line(1, &first, true);
	check_line(2, &second, false);
}

static void blame_ranges(
	const git_oid *newest,
	const git_blame_line_range *ranges,
	size_t ranges_len)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_blame_free(g_blame);
	g_blame = NULL;

	git_oid_cpy(&opts.newest_commit, newest);
	opts.ranges = ranges;
	opts.ranges_len = ranges_len;

	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
}

static void check_hunk(size_t idx, const git_oid *commit, size_t start, size_t count)
{
	const git_blame_hunk *hunk = git_blame_hunk_byindex(g_blame, idx);

	cl_assert(hunk);
	cl_assert_equal_oid(commit, &hunk->final_commit_id);
	cl_assert_equal_sz(start, hunk->final_start_line_number);
	cl_assert_equal_sz(count, hunk->lines_in_hunk);
}

void test_blame_range__line_ranges(void)
{
	git_blame_line_range separate[] = { { 5, 6 }, { 1, 2 } };
	git_blame_line_range overlapping[] = { { 3, 4 }, { 1, 5 }, { 2, 2 } };
	git_blame_line_range touching[] = { { 1, 2 }, { 3, 4 } };
	git_blame_line_range open[] = { { 6, 6 }, { 5, 0 }, { 1, 1 } };
	git_oid first, second;

	blame_commit_file(&first, g_repo, "1\n2\n3\n4\n5\n", 0, 1000000000, NULL, 0);
	blame_commit_file(&second, g_repo, "1\n2\n3\n4\n5\n6\n7\n", 0,
		1000000100, &first, 1);

	blame_ranges(&second, separate, 2);
	cl_assert_equal_sz(3, git_blame_hunkcount(g_blame));
	check_hunk(0, &first, 1, 2);
	check_hunk(1, &first, 5, 1);
	check_hunk(2, &second, 6, 1);
	cl_assert_equal_sz(7, git_blame_linecount(g_blame));
	cl_assert_equal_p(NULL, git_blame_hunk_byline(g_blame, 3));

	blame_ranges(&second, overlapping, 3);
	cl_assert_equal_sz(1, git_blame_hunkcount(g_blame));
	check_hunk(0, &first, 1, 5);

	blame_ranges(&second, touching, 2);
	cl_assert_equal_sz(1, git_blame_hunkcount(g_blame));
	check_hunk(0, &first, 1, 4);

	blame_ranges(&second, open, 3);
	cl_assert_equal_sz(3, git_blame_hunkcount(g_blame));
	check_hunk(0, &first, 1, 1);
	check_hunk(1, &first, 5, 1);
	check_hunk(2, &second, 6, 2);
}

void test_blame_range__invalid_line_ranges(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_blame_line_range range = { 3, 0 };
	git_oid first;

	blame_commit_file(&first, g_repo, "1\n2\n", 0, 1000000000, NULL, 0);

	git_oid_cpy(&opts.newest_commit, &first);
	opts.ranges = &range;
	opts.ranges_len = 1;

	cl_git_fail_with(GIT_EINVALID, git_blame_file(&g_blame, g_repo, "f", &opts));
	cl_assert_equal_s("file f has only 2 lines", git_error_last()->message);

	range.start = 0;
	cl_git_fail_with(GIT_EINVALID, git_blame_file(&g_blame, g_repo, "f", &opts));

	range.start = 2;
	range.end = 1;
	cl_git_fail_with(GIT_EINVALID, git_blame_file(&g_blame, g_repo, "f", &opts));

	range.end = 2;
	opts.max_line = 2;
	cl_git_fail_with(GIT_EINVALID, git_blame_file(&g_blame, g_repo, "f", &opts));
}

/* Looking for moved lines blames the buffer again, but only in the ranges. */
void test_blame_range__update_with_moves(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_blame_line_range range = { 2, 3 };
	const char *original = "1\n2\n3\n4\n";
	const char *shorter = "1\n";
	git_blame *update;
	git_oid first;
	size_t i;

	blame_commit_file(&first, g_repo, original, 0, 1000000000, NULL, 0);
	git_oid_cpy(&opts.newest_commit, &first);
	opts.flags = GIT_BLAME_TRACK_COPIES_SAME_FILE;

	for (i = 0; i < 2; i++) {
		opts.ranges = i ? &range : NULL;
		opts.ranges_len = i;
		opts.min_line = i ? 0 : 2;
		opts.max_line = i ? 0 : 3;

		git_blame_free(g_blame);
		cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
		cl_assert_equal_sz(1, git_blame_hunkcount(g_blame));
		check_hunk(0, &first, 2, 2);

		cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
			original, strlen(original)));
		git_blame_free(g_blame);
		g_blame = update;
		cl_assert_equal_sz(1, git_blame_hunkcount(g_blame));
		check_hunk(0, &first, 2, 2);

		/* None of the lines are in the ranges. */
		cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
			shorter, strlen(shorter)));
		git_blame_free(g_blame);
		g_blame = update;
		cl_assert_equal_sz(0, git_blame_hunkcount(g_blame));
	}
}

/* Lines that leave the ranges are forgotten, even if they come back. */
void test_blame_range__update_again(void)
{
	git_blame_line_range range = { 2, 2 };
	const char *original = "1\n2\n3\n";
	const char *buffer = "new\n1\n2\n3\n";
	const git_blame_hunk *hunk;
	git_blame *update;
	git_oid first;

	blame_commit_file(&first, g_repo, original, 0, 1000000000, NULL, 0);
	blame_ranges(&first, &range, 1);
	check_hunk(0, &first, 2, 1);

	cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
		buffer, strlen(buffer)));
	git_blame_free(g_blame);
	g_blame = update;

	cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
		original, strlen(original)));
	git_blame_free(g_blame);
	g_blame = update;

	cl_assert_equal_sz(1, git_blame_hunkcount(g_blame));
	hunk = git_blame_hunk_byline(g_blame, 2);
	cl_assert_equal_i(GIT_BLAME_HUNK_UNBLAMED, hunk->status);
	cl_assert_equal_p(NULL, hunk->final_signature);
}

/* The new blame has the lines with the same numbers. */
void test_blame_range__update_line_ranges(void)
{
	git_blame_line_range ranges[] = { { 1, 1 }, { 4, 5 } };
	const char *buffer = "1\nnew\n2\n3\n4\n5\n";
	const char *shorter = "1\n2\n";
	const git_blame_hunk *hunk;
	git_oid first;
	git_blame *base;

	blame_commit_file(&first, g_repo, "1\n2\n3\n4\n5\n", 0, 1000000000, NULL, 0);
	blame_ranges(&first, ranges, 2);
	memset(ranges, 0, sizeof(ranges));

	base = g_blame;
	cl_git_pass(git_blame_update_from_buffer(&g_blame, base, buffer, strlen(buffer)));

	cl_assert_equal_sz(3, git_blame_hunkcount(g_blame));
	check_hunk(0, &first, 1, 1);

	/* Line 4 was line 3, which was not blamed. */
	hunk = git_blame_hunk_byline(g_blame, 4);
	cl_assert_equal_i(GIT_BLAME_HUNK_UNBLAMED, hunk->status);
	check_hunk(2, &first, 5, 1);
	cl_assert_equal_p(NULL, git_blame_hunk_byline(g_blame, 2));

	git_blame_free(g_blame);
	cl_git_pass(git_blame_update_from_buffer(&g_blame, base, shorter, strlen(shorter)));
	cl_assert_equal_sz(1, git_blame_hunkcount(g_blame));
	check_hunk(0, &first, 1, 1);

	git_blame_free(base);
}

/* The newest and oldest commits can be tags. */
void test_blame_range__tagged_commits(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_oid first, second, third;
	git_object *commit;
	git_signature *tagger;

	blame_commit_file(&first, g_repo, "1\n", 0, 1000000000, NULL, 0);
	blame_commit_file(&second, g_repo, "1\n2\n", 0, 1000000100, &first, 1);
	blame_commit_file(&third, g_repo, "1\n2\n3\n", 0, 1000000200, &second, 1);

	cl_git_pass(git_signature_new(&tagger, "a", "a@example.com", 1000000300, 0));

	cl_git_pass(git_object_lookup(&commit, g_repo, &second, GIT_OBJECT_COMMIT));
	cl_git_pass(git_tag_create(&opts.oldest_commit, g_repo, "oldest",
		commit, tagger, "oldest", false));
	git_object_free(commit);

	cl_git_pass(git_object_lookup(&commit, g_repo, &third, GIT_OBJECT_COMMIT));
	cl_git_pass(git_tag_create(&opts.newest_commit, g_repo, "newest",
		commit, tagger, "newest", false));

	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
	check_line(1, &second, true);
	check_line(2, &second, true);
	check_line(3, &third, false);

	/* A tree is not a commit. */
	git_oid_cpy(&opts.newest_commit, git_commit_tree_id((git_commit *)commit));
	git_blame_free(g_blame);
	g_blame = NULL;
	cl_git_fail(git_blame_file(&g_blame, g_repo, "f", &opts));

	git_signature_free(tagger);
	git_object_free(commit);
}

/*
 * A and B are branches from R, and M merges them. Everything that either
 * of the oldest commits can reach is a boundary.
 */
void test_blame_range__several_oldest_commits(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	const char *buffer = "new\n1\na\nb\nm\n";
	git_oid r, a, b, m, parents[2], oldest[2];
	git_blame *update;

	blame_commit_file(&r, g_repo, "1\n", 0, 1000000000, NULL, 0);
	blame_commit_file(&a, g_repo, "1\na\n", 0, 1000000100, &r, 1);
	blame_commit_file(&b, g_repo, "1\nb\n", 0, 1000000200, &r, 1);

	git_oid_cpy(&parents[0], &a);
	git_oid_cpy(&parents[1], &b);
	blame_commit_file(&m, g_repo, "1\na\nb\nm\n", 0, 1000000300, parents, 2);

	git_oid_cpy(&oldest[0], &a);
	git_oid_cpy(&oldest[1], &b);

	opts.flags = GIT_BLAME_TRACK_COPIES_SAME_FILE;
	git_oid_cpy(&opts.newest_commit, &m);
	opts.oldest_commits = oldest;
	opts.oldest_commits_len = 1;
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
	check_line(2, &a, true);
	check_line(3, &b, false);

	git_blame_free(g_blame);
	opts.oldest_commits_len = 2;
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
	check_line(2, &a, true);
	check_line(3, &b, true);
	check_line(4, &m, false);

	/* An update that blames again doesn't need the caller's ids. */
	memset(oldest, 0, sizeof(oldest));
	cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
		buffer, strlen(buffer)));
	git_blame_free(g_blame);
	g_blame = update;
	check_line(3, &a, true);
	check_line(4, &b, true);
	check_line(5, &m, false);

	git_oid_cpy(&opts.oldest_commit, &a);
	cl_git_fail_with(GIT_EINVALID, git_blame_file(&update, g_repo, "f", &opts));
}
