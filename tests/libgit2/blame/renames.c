#include "blame_helpers.h"

static git_repository *g_repo;
static git_blame *g_blame;

void test_blame_renames__initialize(void)
{
	g_repo = cl_git_sandbox_init("empty_standard_repo");
	g_blame = NULL;
}

void test_blame_renames__cleanup(void)
{
	git_blame_free(g_blame);
	cl_git_sandbox_cleanup();
}

/* Create a commit whose tree contains only `path`. */
static void commit_file(
	git_oid *out,
	const char *path,
	const char *content,
	git_time_t time,
	const git_oid *parent_id)
{
	git_tree_update update = {
		GIT_TREE_UPDATE_UPSERT, GIT_OID_SHA1_ZERO, GIT_FILEMODE_BLOB, path
	};
	git_signature *sig;
	git_commit *parent = NULL;
	git_tree *tree;
	git_oid tree_id;

	cl_git_pass(git_blob_create_from_buffer(&update.id, g_repo,
		content, strlen(content)));
	cl_git_pass(git_tree_create_updated(&tree_id, g_repo, NULL, 1, &update));
	cl_git_pass(git_tree_lookup(&tree, g_repo, &tree_id));

	if (parent_id)
		cl_git_pass(git_commit_lookup(&parent, g_repo, parent_id));

	cl_git_pass(git_signature_new(&sig, "t", "t@example.com", time, 0));
	cl_git_pass(git_commit_create(out, g_repo, NULL, sig, sig, NULL,
		"commit", tree, parent ? 1 : 0, (const git_commit **)&parent));

	git_signature_free(sig);
	git_commit_free(parent);
	git_tree_free(tree);
}

static void blame_at(const char *path, const git_oid *newest)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;

	git_oid_cpy(&opts.newest_commit, newest);
	cl_git_pass(git_blame_file(&g_blame, g_repo, path, &opts));
}

static void check_line(size_t lineno, const git_oid *id, const char *path)
{
	const git_blame_hunk *hunk = git_blame_hunk_byline(g_blame, lineno);

	cl_assert(hunk);
	cl_assert_equal_oid(id, &hunk->final_commit_id);
	cl_assert_equal_s(path, hunk->orig_path);
}

/* Lines on either side of a rename report the path they had at the time. */
void test_blame_renames__orig_path_on_both_sides(void)
{
	git_oid a, b, c, d;

	commit_file(&a, "old.txt",
		"line one\nline two\nline three\nline four\nline five\n",
		1000, NULL);
	commit_file(&b, "old.txt",
		"line one\nchanged in b\nline three\nline four\nline five\n",
		2000, &a);
	/* rename and edit in the same commit */
	commit_file(&c, "new.txt",
		"line one\nchanged in b\nchanged in c\nline four\nline five\n",
		3000, &b);
	commit_file(&d, "new.txt",
		"line one\nchanged in b\nchanged in c\nchanged in d\nline five\n",
		4000, &c);

	blame_at("new.txt", &d);

	check_line(1, &a, "old.txt");
	check_line(2, &b, "old.txt");
	check_line(3, &c, "new.txt");
	check_line(4, &d, "new.txt");
	check_line(5, &a, "old.txt");
}

/* Follow a file through more than one rename, including an exact one. */
void test_blame_renames__multiple_renames(void)
{
	git_oid a, b, c;

	commit_file(&a, "first.txt",
		"line one\nline two\nline three\nline four\nline five\n",
		1000, NULL);
	commit_file(&b, "second.txt",
		"line one\nchanged in b\nline three\nline four\nline five\n",
		2000, &a);
	/* exact rename: nothing is attributed to this commit */
	commit_file(&c, "third.txt",
		"line one\nchanged in b\nline three\nline four\nline five\n",
		3000, &b);

	blame_at("third.txt", &c);

	check_line(1, &a, "first.txt");
	check_line(2, &b, "second.txt");
	check_line(3, &a, "first.txt");
	check_line(5, &a, "first.txt");
}

/* The parent has a directory where the file is now: not an error. */
void test_blame_renames__directory_becomes_file(void)
{
	git_oid a, b;

	commit_file(&a, "path/other.txt",
		"nothing\nin common\nwith the new file\n", 1000, NULL);
	commit_file(&b, "path", "line one\nline two\nline three\n", 2000, &a);

	blame_at("path", &b);

	check_line(1, &b, "path");
	check_line(2, &b, "path");
	check_line(3, &b, "path");
}

/* A file renamed over the directory that held it is still followed. */
void test_blame_renames__file_replaces_its_directory(void)
{
	git_oid a, b;

	commit_file(&a, "path/file.txt",
		"line one\nline two\nline three\nline four\nline five\n",
		1000, NULL);
	commit_file(&b, "path",
		"line one\nchanged in b\nline three\nline four\nline five\n",
		2000, &a);

	blame_at("path", &b);

	check_line(1, &a, "path/file.txt");
	check_line(2, &b, "path");
	check_line(3, &a, "path/file.txt");
}

void test_blame_renames__cannot_blame_directory(void)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_oid a;

	commit_file(&a, "path/file.txt", "line one\n", 1000, NULL);

	git_oid_cpy(&opts.newest_commit, &a);
	cl_git_fail_with(GIT_EINVALIDSPEC,
		git_blame_file(&g_blame, g_repo, "path", &opts));
}
