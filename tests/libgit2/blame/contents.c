#include "blame_helpers.h"
#include "git2/sys/repository.h"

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

/* git_blame_update_from_buffer finds moves when the base blame looked for them. */
void test_blame_contents__buffer_finds_moves(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_blame *base;
	git_oid a;

	commit2(&a, X Y, NULL);

	git_oid_cpy(&opts.newest_commit, &a);
	opts.flags = GIT_BLAME_TRACK_COPIES_SAME_FILE;

	cl_git_pass(git_blame_file(&base, g_repo, "f", &opts));
	cl_git_pass(git_blame_update_from_buffer(&g_blame, base, Y X, strlen(Y X)));
	git_blame_free(base);

	check_lines(1, 4, &a, "f", 5);
	check_lines(5, 8, &a, "f", 1);
}

/* `git mv f h`: as in git, uncommitted renames are followed. */
void test_blame_contents__staged_rename(void)
{
	git_blame *update;
	git_index *index;
	git_oid a;

	commit2(&a, X Y, NULL);
	stage("h", X Y);

	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_remove(index, "f", 0));
	cl_git_pass(git_index_write(index));
	git_index_free(index);

	cl_git_pass(blame_contents("h", &a, 0, X Y SMALL));
	check_lines(1, 8, &a, "f", 1);
	check_uncommitted(9, 9, &a, "f");

	/* An update keeps the path that the file was renamed from. */
	cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
		SMALL X Y, strlen(SMALL X Y)));
	git_blame_free(g_blame);
	g_blame = update;

	check_uncommitted(1, 1, &a, "f");
	check_lines(2, 9, &a, "f", 1);
}

/* New lines in a new file have no previous commit after an update, either. */
void test_blame_contents__update_staged_new_file(void)
{
	git_blame *update;
	git_oid a;

	commit2(&a, NULL, X);
	stage("h", SMALL);

	cl_git_pass(blame_contents("h", &a, 0, SMALL));
	cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
		SMALL Y, strlen(SMALL Y)));
	git_blame_free(g_blame);
	g_blame = update;

	check_uncommitted(1, 5, NULL, NULL);
}

/* As in git, a conflicted file is tracked, but is not a source of copies. */
void test_blame_contents__conflicts(void)
{
	git_index *index;
	git_index_entry ours, theirs;
	git_oid a;

	commit2(&a, SMALL, X);
	stage("g", Y);

	cl_git_pass(git_repository_index(&index, g_repo));
	memcpy(&ours, git_index_get_bypath(index, "g", 0), sizeof(ours));
	ours.path = "g";
	memcpy(&theirs, &ours, sizeof(theirs));
	cl_git_pass(git_index_conflict_add(index, NULL, &ours, &theirs));
	ours.path = theirs.path = "h";
	cl_git_pass(git_index_conflict_add(index, NULL, &ours, &theirs));
	cl_git_pass(git_index_write(index));
	git_index_free(index);

	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES, SMALL X));
	check_lines(1, 1, &a, "f", 1);
	check_uncommitted(2, 5, &a, "f");

	cl_git_pass(blame_contents("h", &a, 0, Y));
	check_uncommitted(1, 4, NULL, NULL);
}

/* A bare repository usually has no index file: that is an empty index. */
void test_blame_contents__bare_repository(void)
{
	git_oid a;

	commit2(&a, SMALL, X);
	cl_git_pass(git_repository_set_bare(g_repo));

	/* Reopen the repository, since it has the index in memory. */
	git_repository_free(g_repo);
	cl_must_pass(p_unlink("blame_contents/.git/index"));
	cl_git_pass(git_repository_open(&g_repo, "blame_contents/.git"));
	cl_assert(git_repository_is_bare(g_repo));

	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, SMALL X));
	check_lines(1, 1, &a, "f", 1);
	check_lines(2, 5, &a, "g", 1);

	cl_git_fail_with(GIT_ENOTFOUND, blame_contents("h", &a, 0, SMALL));
}

/* Like core git, use the index of a bare repository that has one. */
void test_blame_contents__bare_repository_with_index(void)
{
	git_oid a;

	commit2(&a, SMALL, X);
	stage("h", SMALL);
	cl_git_pass(git_repository_set_bare(g_repo));

	/* g is unchanged in the index, so -C does not look in it. */
	cl_git_pass(blame_contents("f", &a,
		GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES, SMALL X));
	check_lines(1, 1, &a, "f", 1);
	check_uncommitted(2, 5, &a, "f");

	cl_git_pass(blame_contents("h", &a, 0, SMALL));
	check_uncommitted(1, 1, NULL, NULL);
}

/* git_blame_update_from_buffer never describes uncommitted lines. */
void test_blame_contents__update_from_buffer_uncommitted_has_no_signature(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	const git_blame_hunk *hunk;
	git_blame *base;
	git_oid a;

	commit2(&a, X, NULL);

	git_oid_cpy(&opts.newest_commit, &a);
	opts.flags = GIT_BLAME_TRACK_COPIES_SAME_FILE;
	cl_git_pass(git_blame_file(&base, g_repo, "f", &opts));

	cl_git_pass(git_blame_update_from_buffer(&g_blame, base, X SMALL, strlen(X SMALL)));
	hunk = git_blame_hunk_byline(g_blame, 5);
	cl_assert_equal_i(GIT_BLAME_HUNK_UNCOMMITTED, hunk->status);
	git_blame_free(g_blame);

	cl_git_pass(git_blame_update_from_buffer(&g_blame, base,
		X SMALL, strlen(X SMALL)));
	hunk = git_blame_hunk_byline(g_blame, 5);
	cl_assert_equal_s("Not Committed Yet", hunk->final_signature->name);
	git_blame_free(base);
}

#ifdef CLAR_DEPRECATED_FUNCTIONS
/* Tests are built without the declarations of deprecated functions. */
GIT_EXTERN(int) git_blame_buffer(
	git_blame **out,
	git_blame *base,
	const char *buffer,
	size_t buffer_len);
#endif

/* The deprecated git_blame_buffer never describes uncommitted lines. */
void test_blame_contents__buffer_uncommitted_has_no_signature(void)
{
#ifndef CLAR_DEPRECATED_FUNCTIONS
	cl_skip();
#else
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	const git_blame_hunk *hunk;
	git_blame *base;
	git_oid a;

	commit2(&a, X, NULL);

	git_oid_cpy(&opts.newest_commit, &a);
	opts.flags = GIT_BLAME_TRACK_COPIES_SAME_FILE;
	cl_git_pass(git_blame_file(&base, g_repo, "f", &opts));

	cl_git_pass(git_blame_buffer(&g_blame, base, X SMALL, strlen(X SMALL)));
	hunk = git_blame_hunk_byline(g_blame, 5);
	cl_assert_equal_i(GIT_BLAME_HUNK_UNCOMMITTED, hunk->status);
	cl_assert(hunk->final_signature == NULL);
	git_blame_free(g_blame);

	cl_git_pass(git_blame_update_from_buffer(&g_blame, base,
		X SMALL, strlen(X SMALL)));
	hunk = git_blame_hunk_byline(g_blame, 5);
	cl_assert_equal_s("Not Committed Yet", hunk->final_signature->name);
	git_blame_free(base);
#endif
}

/* With no newest commit, git_blame_file blames the working directory. */
static int blame_workdir(const char *path, uint32_t flags)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_blame_free(g_blame);
	g_blame = NULL;

	opts.flags = flags;
	return git_blame_file(&g_blame, g_repo, path, &opts);
}

/* Blame `path` as it is committed in `newest`. */
static int blame_contents_committed(const char *path, const git_oid *newest)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_blame_free(g_blame);
	g_blame = NULL;

	git_oid_cpy(&opts.newest_commit, newest);
	return git_blame_file(&g_blame, g_repo, path, &opts);
}

/* A commit of `f` that is checked out: HEAD, the index and the file. */
static void commit_checkout(git_oid *out, const char *f)
{
	commit2(out, f, NULL);
	cl_git_pass(git_repository_set_head_detached(g_repo, out));
	cl_git_mkfile("blame_contents/f", f);
}

/*
 * HEAD:     f = X
 * workdir:  f = SMALL X
 */
void test_blame_contents__workdir_changes_are_uncommitted(void)
{
	const git_blame_hunk *hunk;
	git_oid a;

	commit_checkout(&a, X);
	cl_git_rewritefile("blame_contents/f", SMALL X);

	cl_git_pass(blame_workdir("f", 0));
	cl_assert_equal_i(5, git_blame_linecount(g_blame));
	check_uncommitted(1, 1, &a, "f");
	check_lines(2, 5, &a, "f", 1);

	hunk = git_blame_hunk_byline(g_blame, 1);
	cl_assert_equal_s("Not Committed Yet", hunk->final_signature->name);
	cl_assert_equal_s("Version of f from f", hunk->summary);
}

/* Moves in the working directory are found, as in contents given. */
void test_blame_contents__workdir_finds_moves(void)
{
	git_oid a;

	commit_checkout(&a, X Y);
	cl_git_rewritefile("blame_contents/f", Y X);

	cl_git_pass(blame_workdir("f", GIT_BLAME_TRACK_COPIES_SAME_FILE));
	check_lines(1, 4, &a, "f", 5);
	check_lines(5, 8, &a, "f", 1);
}

/* An unchanged file has nothing uncommitted. */
void test_blame_contents__workdir_unchanged(void)
{
	git_oid a;

	commit_checkout(&a, X);

	cl_git_pass(blame_workdir("f", 0));
	cl_assert_equal_i(1, git_blame_hunkcount(g_blame));
	check_lines(1, 4, &a, "f", 1);
}

/* The file is read as it would be added: here, with CRLF made LF. */
void test_blame_contents__workdir_is_filtered(void)
{
	git_oid a;

	commit_checkout(&a, "one\ntwo\n");
	cl_repo_set_string(g_repo, "core.autocrlf", "true");
	cl_git_rewritefile("blame_contents/f", "one\r\ntwo\r\n");

	cl_git_pass(blame_workdir("f", 0));
	cl_assert_equal_i(1, git_blame_hunkcount(g_blame));
	check_lines(1, 2, &a, "f", 1);
}

/* A file that is not in the working directory cannot be blamed. */
void test_blame_contents__workdir_missing_file(void)
{
	git_oid a;

	commit_checkout(&a, X);
	cl_must_pass(p_unlink("blame_contents/f"));

	cl_git_fail_with(GIT_ENOTFOUND, blame_workdir("f", 0));
}

/* With a newest commit, only what is committed is blamed. */
void test_blame_contents__newest_commit_ignores_workdir(void)
{
	git_oid a;

	commit_checkout(&a, X);
	cl_git_rewritefile("blame_contents/f", SMALL X);

	cl_git_pass(blame_contents_committed("f", &a));
	cl_assert_equal_i(4, git_blame_linecount(g_blame));
	check_lines(1, 4, &a, "f", 1);

	/* As with no contents given to git_blame_file_from_buffer. */
	git_blame_free(g_blame);
	g_blame = NULL;
	cl_git_pass(git_blame_file_from_buffer(&g_blame, g_repo, "f",
		NULL, 0, NULL));
	cl_assert_equal_i(4, git_blame_linecount(g_blame));
	check_lines(1, 4, &a, "f", 1);
}

/* HEAD and the index have `f` as a symlink, but it's a regular file on disk. */
static void commit_link(git_oid *out, const char *contents)
{
	git_index *index;
	git_index_entry entry = {{0}};
	git_oid tree_id;
	git_tree *tree;
	git_signature *signature;

	entry.path = "f";
	entry.mode = GIT_FILEMODE_LINK;

	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_add_from_buffer(index, &entry, "target", 6));
	cl_git_pass(git_index_write(index));
	cl_git_pass(git_index_write_tree(&tree_id, index));
	cl_git_pass(git_tree_lookup(&tree, g_repo, &tree_id));
	cl_git_pass(git_signature_new(&signature, "T", "t@example.com", 1000000000, 0));
	cl_git_pass(git_commit_create(out, g_repo, "HEAD", signature, signature,
		NULL, "link", tree, 0, NULL));

	cl_git_mkfile("blame_contents/f", contents);

	git_signature_free(signature);
	git_tree_free(tree);
	git_index_free(index);
}

/* Like core git, a file that replaces a symlink is new, even if it matches. */
void test_blame_contents__workdir_type_change(void)
{
	git_index *index;
	git_oid a;

	cl_repo_set_bool(g_repo, "core.symlinks", true);
	commit_link(&a, "target");

	cl_git_pass(blame_workdir("f", 0));
	check_uncommitted(1, 1, NULL, NULL);

	/* It doesn't need to be in the index, since it's in the commit. */
	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_remove_bypath(index, "f"));
	cl_git_pass(git_index_write(index));
	cl_git_pass(blame_workdir("f", 0));
	check_uncommitted(1, 1, NULL, NULL);

	git_index_free(index);
}

/*
 * Without support for symlinks, they're checked out as regular files. Core
 * git blames these as new files.
 */
void test_blame_contents__workdir_unsupported_symlink(void)
{
	git_oid a;

	cl_repo_set_bool(g_repo, "core.symlinks", false);
	commit_link(&a, "target");

	cl_git_pass(blame_workdir("f", 0));
	cl_assert_equal_i(1, git_blame_hunkcount(g_blame));
	check_lines(1, 1, &a, "f", 1);

	cl_git_rewritefile("blame_contents/f", "elsewhere");
	cl_git_pass(blame_workdir("f", 0));
	check_uncommitted(1, 1, &a, "f");
}

/* The index knows that the file isn't a symlink any more. */
void test_blame_contents__workdir_unsupported_symlink_type_change(void)
{
	git_index *index;
	git_index_entry entry = {{0}};
	git_oid a;

	cl_repo_set_bool(g_repo, "core.symlinks", false);
	commit_link(&a, "target");

	entry.path = "f";
	entry.mode = GIT_FILEMODE_BLOB;

	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_remove_bypath(index, "f"));
	cl_git_pass(git_index_add_from_buffer(index, &entry, "target", 6));
	cl_git_pass(git_index_write(index));

	cl_git_pass(blame_workdir("f", 0));
	check_uncommitted(1, 1, NULL, NULL);

	git_index_free(index);
}

/* A file that is only in the working directory can't be blamed. */
void test_blame_contents__workdir_untracked_file(void)
{
	git_oid a;

	commit_checkout(&a, X);
	cl_git_mkfile("blame_contents/h", Y);

	cl_git_fail_with(GIT_ENOTFOUND, blame_workdir("h", 0));
}

/*
 * During a merge, lines can also come from the commit that is being merged.
 *
 * base:   f = X
 * HEAD:   f = SMALL X
 * merged: f = X Y,  g = Y
 */
static void start_merge(git_oid *base, git_oid *head, git_oid *merged)
{
	blame_file files[2] = {{ "f", X Y, 0 }, { "g", Y, 0 }};
	char id[GIT_OID_MAX_HEXSIZE + 1];

	blame_commit_file(base, g_repo, X, 0, 1000000000, NULL, 0);
	blame_commit_file(head, g_repo, SMALL X, 0, 1000000100, base, 1);
	blame_commit_files(merged, g_repo, files, 2, 1000000200, base, 1);

	cl_git_pass(git_repository_set_head_detached(g_repo, head));
	stage("f", SMALL X Y);
	stage("g", Y);

	git_oid_tostr(id, sizeof(id), merged);
	cl_git_mkfile("blame_contents/.git/MERGE_HEAD", id);
	cl_git_append2file("blame_contents/.git/MERGE_HEAD", "\n");
}

void test_blame_contents__merge(void)
{
	git_blame *update;
	git_oid base, head, merged;

	start_merge(&base, &head, &merged);
	cl_git_mkfile("blame_contents/f", SMALL X Y "new\n");

	cl_git_pass(blame_workdir("f", 0));
	check_lines(1, 1, &head, "f", 1);
	check_lines(2, 5, &base, "f", 1);
	check_lines(6, 9, &merged, "f", 5);
	check_uncommitted(10, 10, &head, "f");

	cl_git_pass(blame_workdir("f", GIT_BLAME_FIRST_PARENT));
	check_lines(1, 1, &head, "f", 1);
	check_uncommitted(6, 10, &head, "f");

	/* The merged file is not in HEAD. */
	cl_git_mkfile("blame_contents/g", Y "new\n");
	cl_git_pass(blame_workdir("g", 0));
	check_lines(1, 4, &merged, "g", 1);
	check_uncommitted(5, 5, &merged, "g");

	cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
		SMALL Y, strlen(SMALL Y)));
	git_blame_free(g_blame);
	g_blame = update;
	check_uncommitted(1, 1, &merged, "g");
	check_lines(2, 5, &merged, "g", 1);
}

/* The commits being merged are not boundaries, but their ancestors may be. */
void test_blame_contents__merge_with_oldest_commit(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_oid base, head, merged;

	start_merge(&base, &head, &merged);
	cl_git_mkfile("blame_contents/f", SMALL X Y);

	git_oid_cpy(&opts.oldest_commit, &base);
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));
	check_lines(6, 9, &merged, "f", 5);

	cl_assert_equal_i(0, git_blame_hunk_byline(g_blame, 1)->boundary);
	cl_assert_equal_i(1, git_blame_hunk_byline(g_blame, 2)->boundary);
	cl_assert_equal_i(0, git_blame_hunk_byline(g_blame, 6)->boundary);
}

#define CRLF_LINES "one\r\ntwo\r\n"

/* Contents are in their working directory form, unless filters are disabled. */
void test_blame_contents__filter_contents(void)
{
	git_oid base;
	const git_blame_line *line;

	commit2(&base, "one\ntwo\n", NULL);
	cl_git_mkfile("blame_contents/.gitattributes", "f text\n");

	cl_git_pass(blame_contents("f", &base,
		GIT_BLAME_DISABLE_FILTERS, CRLF_LINES "new\r\n"));
	check_uncommitted(1, 3, &base, "f");

	cl_git_pass(blame_contents("f", &base, 0, CRLF_LINES "new\r\n"));
	check_lines(1, 2, &base, "f", 1);
	check_uncommitted(3, 3, &base, "f");

	cl_assert((line = git_blame_line_byindex(g_blame, 1)) != NULL);
	cl_assert_equal_sz(3, line->len);

	cl_git_pass(blame_contents("f", &base, 0, ""));
	cl_assert_equal_sz(0, git_blame_linecount(g_blame));
}

/* Blaming doesn't write the contents, so an unsafe conversion is no error. */
void test_blame_contents__filter_contents_with_safecrlf(void)
{
	git_oid base;

	commit2(&base, "one\ntwo\n", NULL);
	cl_repo_set_bool(g_repo, "core.autocrlf", true);
	cl_repo_set_bool(g_repo, "core.safecrlf", true);

	cl_git_pass(blame_contents("f", &base, 0, "one\r\ntwo\n"));
	check_lines(1, 2, &base, "f", 1);
}

/* An update filters its buffer, unless its base has filters disabled. */
void test_blame_contents__filter_updated_contents(void)
{
	git_blame *update;
	git_oid base;
	uint32_t flags[] = { 0, GIT_BLAME_TRACK_COPIES_SAME_FILE };
	size_t i;

	commit_checkout(&base, "one\ntwo\n");
	cl_git_mkfile("blame_contents/.gitattributes", "f text\n");
	cl_git_mkfile("blame_contents/f", CRLF_LINES);

	for (i = 0; i < ARRAY_SIZE(flags); i++) {
		cl_git_pass(blame_workdir("f", flags[i]));
		check_lines(1, 2, &base, "f", 1);

		cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
			"new\r\n" CRLF_LINES, strlen("new\r\n" CRLF_LINES)));
		git_blame_free(g_blame);
		g_blame = update;

		check_uncommitted(1, 1, &base, "f");
		check_lines(2, 3, &base, "f", 1);

		cl_git_pass(blame_workdir("f", flags[i] | GIT_BLAME_DISABLE_FILTERS));
		cl_git_pass(git_blame_update_from_buffer(&update, g_blame,
			CRLF_LINES, strlen(CRLF_LINES)));
		git_blame_free(g_blame);
		g_blame = update;

		check_uncommitted(1, 2, &base, "f");
	}
}

void test_blame_contents__from_disk(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	const git_blame_hunk *hunk;
	git_oid base;

	commit_checkout(&base, "one\ntwo\n");
	cl_git_mkfile("blame_contents/.gitattributes", "f text\n");
	cl_git_mkfile("blame_contents_disk", CRLF_LINES "new\r\n");

	cl_git_pass(git_blame_file_from_disk(&g_blame, g_repo, "f",
		"blame_contents_disk", NULL));
	check_lines(1, 2, &base, "f", 1);
	check_uncommitted(3, 3, &base, "f");

	hunk = git_blame_hunk_byline(g_blame, 3);
	cl_assert_equal_s("External file (--contents)", hunk->final_signature->name);
	cl_assert_equal_s("Version of f from blame_contents_disk", hunk->summary);
	git_blame_free(g_blame);
	g_blame = NULL;

	opts.contents_source = "a name";
	cl_git_pass(git_blame_file_from_disk(&g_blame, g_repo, "f",
		"blame_contents_disk", &opts));
	hunk = git_blame_hunk_byline(g_blame, 3);
	cl_assert_equal_s("Version of f from a name", hunk->summary);
	git_blame_free(g_blame);
	g_blame = NULL;

	opts.flags = GIT_BLAME_DISABLE_FILTERS;
	cl_git_pass(git_blame_file_from_disk(&g_blame, g_repo, "f",
		"blame_contents_disk", &opts));
	check_uncommitted(1, 3, &base, "f");

	cl_must_pass(p_unlink("blame_contents_disk"));
}

void test_blame_contents__from_empty_or_missing_disk_file(void)
{
	git_oid base;

	commit_checkout(&base, "one\ntwo\n");
	cl_git_mkfile("blame_contents/empty", "");

	cl_git_pass(git_blame_file_from_disk(&g_blame, g_repo, "f",
		"blame_contents/empty", NULL));
	cl_assert_equal_sz(0, git_blame_linecount(g_blame));
	git_blame_free(g_blame);
	g_blame = NULL;

	cl_git_fail_with(GIT_ENOTFOUND, git_blame_file_from_disk(&g_blame,
		g_repo, "f", "blame_contents/missing", NULL));
}

void test_blame_contents__workdir_with_safecrlf(void)
{
	git_oid base;

	commit_checkout(&base, "one\ntwo\n");
	cl_repo_set_bool(g_repo, "core.autocrlf", true);
	cl_repo_set_bool(g_repo, "core.safecrlf", true);
	cl_git_mkfile("blame_contents/f", "one\r\ntwo\nnew\n");

	cl_git_pass(blame_workdir("f", 0));
	check_lines(1, 2, &base, "f", 1);
	check_uncommitted(3, 3, &base, "f");
}
