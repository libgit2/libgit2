#include "clar_libgit2.h"
#include "futils.h"
#include "index.h"
#include "git2/checkout.h"

/*
 * When checkout writes a file, any symlink among the file's leading path
 * components must be replaced with a real directory, otherwise the file
 * is written to the symlink's target (eg, outside of the working
 * directory, or into `.git/hooks`).  This matches git, which replaces
 * the symlink in `checkout -f`, `reset --hard` and `checkout <rev> --
 * <path>`, and refuses to overwrite an untracked symlink in a normal
 * (safe) checkout.
 */

#define REPO_PATH "empty_standard_repo"
#define OUTSIDE_PATH "outside"
#define EXPORT_PATH "realexport"
#define EXPORT_LINK "linkexport"

static git_repository *repo;
static git_tree *dir_tree;
static git_tree *link_tree;

static git_tree *create_tree(
	const char **paths,
	const unsigned int *modes,
	const char **contents,
	size_t count)
{
	git_index *index;
	git_index_entry entry;
	git_oid id;
	git_tree *tree;
	size_t i;

	cl_git_pass(git_index__new(&index, GIT_OID_SHA1));

	for (i = 0; i < count; i++) {
		memset(&entry, 0, sizeof(entry));
		entry.path = paths[i];
		entry.mode = modes[i];

		if (modes[i] == GIT_FILEMODE_COMMIT)
			cl_git_pass(git_oid__fromstr(&entry.id,
				"1111111111111111111111111111111111111111",
				GIT_OID_SHA1));
		else
			cl_git_pass(git_blob_create_from_buffer(&entry.id,
				repo, contents[i], strlen(contents[i])));

		cl_git_pass(git_index_add(index, &entry));
	}

	cl_git_pass(git_index_write_tree_to(&id, index, repo));
	cl_git_pass(git_tree_lookup(&tree, repo, &id));

	git_index_free(index);
	return tree;
}

static git_tree *create_tree1(
	const char *path,
	unsigned int mode,
	const char *content)
{
	return create_tree(&path, &mode, &content, 1);
}

void test_checkout_symlinkparents__initialize(void)
{
	if (!git_fs_path_supports_symlinks(clar_sandbox_path()))
		cl_skip();

	repo = cl_git_sandbox_init(REPO_PATH);
	cl_repo_set_bool(repo, "core.symlinks", 1);

	cl_must_pass(p_mkdir(OUTSIDE_PATH, 0777));

	dir_tree = create_tree1("h/post-checkout",
		GIT_FILEMODE_BLOB_EXECUTABLE, "#!/bin/sh\necho pwned\n");
	link_tree = create_tree1("h",
		GIT_FILEMODE_LINK, "../" OUTSIDE_PATH);
}

static void remove_link(const char *path)
{
	if (git_fs_path_islink(path))
		cl_must_pass(p_unlink(path));
}

void test_checkout_symlinkparents__cleanup(void)
{
	git_tree_free(dir_tree);
	git_tree_free(link_tree);
	dir_tree = NULL;
	link_tree = NULL;

	/* clar cannot remove dangling directory symlinks on Windows */
	remove_link(REPO_PATH "/h/lnk");
	remove_link(REPO_PATH "/h");
	remove_link(REPO_PATH "/d/h");
	remove_link(EXPORT_PATH "/h");
	remove_link(EXPORT_PATH "/d/h");
	remove_link(EXPORT_LINK);
	remove_link(REPO_PATH "/A");

	if (git_fs_path_exists(REPO_PATH "/case_probe"))
		cl_must_pass(p_unlink(REPO_PATH "/case_probe"));

	cl_git_sandbox_cleanup();
	cl_fixture_cleanup(OUTSIDE_PATH);
	cl_fixture_cleanup(EXPORT_PATH);
}

static void create_link_to(const char *path, const char *target)
{
	git_str fullpath = GIT_STR_INIT;

	cl_git_pass(git_str_joinpath(&fullpath, REPO_PATH, path));
	cl_must_pass(p_symlink(target, fullpath.ptr));

	git_str_dispose(&fullpath);
}

static void create_link(const char *path)
{
	create_link_to(path, "../" OUTSIDE_PATH);
}

static int checkout_tree_to(
	git_tree *tree,
	unsigned int strategy,
	const char *path,
	const char *target_directory)
{
	git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
	char *paths[1];

	opts.checkout_strategy = strategy;
	opts.target_directory = target_directory;

	if (path) {
		paths[0] = (char *)path;
		opts.paths.strings = paths;
		opts.paths.count = 1;
		opts.checkout_strategy |=
			GIT_CHECKOUT_DISABLE_PATHSPEC_MATCH;
	}

	return git_checkout_tree(repo, (git_object *)tree, &opts);
}

static int checkout_tree(
	git_tree *tree,
	unsigned int strategy,
	const char *path)
{
	return checkout_tree_to(tree, strategy, path, NULL);
}

static void assert_nothing_outside(void)
{
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/post-checkout"));
}

static void assert_replaced(void)
{
	assert_nothing_outside();
	cl_assert(!git_fs_path_islink(REPO_PATH "/h"));
	cl_assert(git_fs_path_isdir(REPO_PATH "/h"));
	cl_assert(git_fs_path_isfile(REPO_PATH "/h/post-checkout"));
}

static void assert_kept(void)
{
	assert_nothing_outside();
	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
}

void test_checkout_symlinkparents__untracked_safe_conflicts(void)
{
	create_link("h");

	cl_git_fail_with(GIT_ECONFLICT,
		checkout_tree(dir_tree, GIT_CHECKOUT_SAFE, NULL));
	assert_kept();
}

void test_checkout_symlinkparents__ignored_safe_conflicts(void)
{
	cl_git_mkfile(REPO_PATH "/.git/info/exclude", "h\n");
	create_link("h");

	cl_git_fail_with(GIT_ECONFLICT,
		checkout_tree(dir_tree, GIT_CHECKOUT_SAFE, NULL));
	assert_kept();
}

void test_checkout_symlinkparents__untracked_force(void)
{
	create_link("h");

	cl_git_pass(checkout_tree(dir_tree, GIT_CHECKOUT_FORCE, NULL));
	assert_replaced();
}

void test_checkout_symlinkparents__untracked_force_ignorecase(void)
{
	cl_repo_set_bool(repo, "core.ignorecase", 1);
	create_link("h");

	cl_git_pass(checkout_tree(dir_tree, GIT_CHECKOUT_FORCE, NULL));
	assert_replaced();
}

void test_checkout_symlinkparents__untracked_force_remove_untracked(void)
{
	create_link("h");

	cl_git_pass(checkout_tree(dir_tree,
		GIT_CHECKOUT_FORCE | GIT_CHECKOUT_REMOVE_UNTRACKED, NULL));
	assert_replaced();
}

void test_checkout_symlinkparents__untracked_safe_paths(void)
{
	create_link("h");

	cl_git_pass(checkout_tree(dir_tree, GIT_CHECKOUT_SAFE,
		"h/post-checkout"));
	assert_replaced();
}

void test_checkout_symlinkparents__untracked_force_paths(void)
{
	create_link("h");

	cl_git_pass(checkout_tree(dir_tree, GIT_CHECKOUT_FORCE,
		"h/post-checkout"));
	assert_replaced();
}

void test_checkout_symlinkparents__dont_remove_existing_force(void)
{
	create_link("h");

	cl_git_pass(checkout_tree(dir_tree,
		GIT_CHECKOUT_FORCE | GIT_CHECKOUT_DONT_REMOVE_EXISTING,
		NULL));
	assert_replaced();
}

void test_checkout_symlinkparents__dont_remove_existing_paths(void)
{
	create_link("h");

	cl_git_pass(checkout_tree(dir_tree,
		GIT_CHECKOUT_SAFE | GIT_CHECKOUT_DONT_REMOVE_EXISTING,
		"h/post-checkout"));
	assert_replaced();
}

void test_checkout_symlinkparents__untracked_nested(void)
{
	git_tree *tree = create_tree1("d/h/post-checkout",
		GIT_FILEMODE_BLOB, "nested\n");

	cl_must_pass(p_mkdir(REPO_PATH "/d", 0777));
	create_link_to("d/h", "../../" OUTSIDE_PATH);

	cl_git_pass(checkout_tree(tree, GIT_CHECKOUT_FORCE, NULL));
	assert_nothing_outside();
	cl_assert(!git_fs_path_islink(REPO_PATH "/d/h"));
	cl_assert_equal_file("nested\n", 0,
		REPO_PATH "/d/h/post-checkout");

	git_tree_free(tree);
}

void test_checkout_symlinkparents__symlink_under_untracked(void)
{
	git_tree *tree = create_tree1("h/lnk",
		GIT_FILEMODE_LINK, "target");

	create_link("h");

	cl_git_pass(checkout_tree(tree, GIT_CHECKOUT_FORCE, NULL));
	cl_assert(!git_fs_path_islink(OUTSIDE_PATH "/lnk"));
	cl_assert(!git_fs_path_islink(REPO_PATH "/h"));
	cl_assert(git_fs_path_islink(REPO_PATH "/h/lnk"));

	git_tree_free(tree);
}

void test_checkout_symlinkparents__gitlink_under_untracked(void)
{
	git_tree *tree = create_tree1("h/sub", GIT_FILEMODE_COMMIT, NULL);

	create_link("h");

	cl_git_pass(checkout_tree(tree, GIT_CHECKOUT_FORCE, NULL));
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/sub"));
	cl_assert(!git_fs_path_islink(REPO_PATH "/h"));
	cl_assert(git_fs_path_isdir(REPO_PATH "/h/sub"));

	git_tree_free(tree);
}

static void create_conflict(git_index *index, const char *path)
{
	git_index_entry ancestor, ours, theirs;

	memset(&ancestor, 0, sizeof(ancestor));
	memset(&ours, 0, sizeof(ours));
	memset(&theirs, 0, sizeof(theirs));

	ancestor.path = ours.path = theirs.path = path;
	ancestor.mode = ours.mode = theirs.mode = GIT_FILEMODE_BLOB;

	cl_git_pass(git_blob_create_from_buffer(&ancestor.id, repo,
		"a\nb\nc\nd\ne\n", 10));
	cl_git_pass(git_blob_create_from_buffer(&ours.id, repo,
		"A\nb\nc\nd\ne\n", 10));
	cl_git_pass(git_blob_create_from_buffer(&theirs.id, repo,
		"a\nb\nc\nd\nE\n", 10));

	cl_git_pass(git_index_conflict_add(index,
		&ancestor, &ours, &theirs));
}

void test_checkout_symlinkparents__conflict_under_untracked(void)
{
	git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
	git_index *index;

	cl_git_pass(git_repository_index(&index, repo));
	create_conflict(index, "h/f");
	cl_git_pass(git_index_write(index));

	create_link("h");

	opts.checkout_strategy =
		GIT_CHECKOUT_FORCE | GIT_CHECKOUT_ALLOW_CONFLICTS;
	cl_git_pass(git_checkout_index(repo, index, &opts));

	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/f"));
	cl_assert(!git_fs_path_islink(REPO_PATH "/h"));
	cl_assert(git_fs_path_isfile(REPO_PATH "/h/f"));

	git_index_free(index);
}

static void create_commit(git_oid *out, git_tree *tree, const char *ref)
{
	git_signature *sig;

	cl_git_pass(git_signature_new(&sig, "Test", "test@example.com",
		1234567890, 0));
	cl_git_pass(git_commit_create_v(out, repo, ref, sig, sig, NULL,
		"commit", tree, 0));
	git_signature_free(sig);
}

void test_checkout_symlinkparents__untracked_reset_hard(void)
{
	git_object *commit;
	git_oid id;

	create_commit(&id, dir_tree, NULL);
	cl_git_pass(git_object_lookup(&commit, repo, &id,
		GIT_OBJECT_COMMIT));

	create_link("h");

	cl_git_pass(git_reset(repo, commit, GIT_RESET_HARD, NULL));
	assert_replaced();

	git_object_free(commit);
}

static void checkout_tracked_link(void)
{
	git_oid id;

	create_commit(&id, link_tree, "HEAD");
	cl_git_pass(checkout_tree(link_tree, GIT_CHECKOUT_FORCE, NULL));
	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
}

static void assert_index_has_only_dir(void)
{
	git_index *index;
	const git_index_entry *entry;

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, true));

	cl_assert_equal_sz(1, git_index_entrycount(index));
	cl_assert((entry = git_index_get_byindex(index, 0)) != NULL);
	cl_assert_equal_s("h/post-checkout", entry->path);
	cl_assert_equal_i(GIT_FILEMODE_BLOB_EXECUTABLE, entry->mode);

	git_index_free(index);
}

void test_checkout_symlinkparents__tracked_typechange_safe(void)
{
	checkout_tracked_link();

	cl_git_pass(checkout_tree(dir_tree, GIT_CHECKOUT_SAFE, NULL));
	assert_replaced();
	assert_index_has_only_dir();
}

void test_checkout_symlinkparents__tracked_typechange_safe_paths(void)
{
	checkout_tracked_link();

	cl_git_pass(checkout_tree(dir_tree, GIT_CHECKOUT_SAFE,
		"h/post-checkout"));
	assert_replaced();
	assert_index_has_only_dir();
}

static void assert_export_replaced(const char *dir)
{
	git_str path = GIT_STR_INIT;

	assert_nothing_outside();
	cl_assert(!git_fs_path_exists(EXPORT_PATH "/" EXPORT_PATH));

	cl_git_pass(git_str_joinpath(&path, EXPORT_PATH, dir));
	cl_assert(!git_fs_path_islink(path.ptr));
	cl_assert(git_fs_path_isdir(path.ptr));

	cl_git_pass(git_str_joinpath(&path, path.ptr, "post-checkout"));
	cl_assert(git_fs_path_isfile(path.ptr));

	git_str_dispose(&path);
}

void test_checkout_symlinkparents__relative_target_directory(void)
{
	cl_must_pass(p_mkdir(EXPORT_PATH, 0777));
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, EXPORT_PATH "/h"));

	cl_git_pass(checkout_tree_to(dir_tree, GIT_CHECKOUT_FORCE, NULL,
		EXPORT_PATH));
	assert_export_replaced("h");
}

void test_checkout_symlinkparents__relative_target_directory_ignorecase(
	void)
{
	cl_repo_set_bool(repo, "core.ignorecase", 1);

	cl_must_pass(p_mkdir(EXPORT_PATH, 0777));
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, EXPORT_PATH "/h"));

	cl_git_pass(checkout_tree_to(dir_tree, GIT_CHECKOUT_FORCE, NULL,
		EXPORT_PATH));
	assert_export_replaced("h");
}

void test_checkout_symlinkparents__relative_target_directory_nested(void)
{
	git_tree *tree = create_tree1("d/h/post-checkout",
		GIT_FILEMODE_BLOB, "nested\n");

	cl_must_pass(p_mkdir(EXPORT_PATH, 0777));
	cl_must_pass(p_mkdir(EXPORT_PATH "/d", 0777));
	cl_must_pass(p_symlink("../../" OUTSIDE_PATH,
		EXPORT_PATH "/d/h"));

	cl_git_pass(checkout_tree_to(tree, GIT_CHECKOUT_FORCE, NULL,
		EXPORT_PATH));
	assert_export_replaced("d/h");

	git_tree_free(tree);
}

/* the target directory itself may be a symlink, as in git */
void test_checkout_symlinkparents__relative_target_directory_symlink(
	void)
{
	git_tree *tree = create_tree1("d/file",
		GIT_FILEMODE_BLOB, "file\n");

	cl_must_pass(p_mkdir(EXPORT_PATH, 0777));
	cl_must_pass(p_symlink(EXPORT_PATH, EXPORT_LINK));

	cl_git_pass(checkout_tree_to(tree, GIT_CHECKOUT_FORCE, NULL,
		EXPORT_LINK));
	cl_assert(git_fs_path_islink(EXPORT_LINK));
	cl_assert_equal_file("file\n", 0, EXPORT_PATH "/d/file");
	cl_assert(!git_fs_path_exists(EXPORT_PATH "/" EXPORT_LINK));

	git_tree_free(tree);
}

static bool filesystem_is_case_insensitive(void)
{
	bool icase;

	cl_git_mkfile(REPO_PATH "/case_probe", "");
	icase = git_fs_path_exists(REPO_PATH "/CASE_PROBE");
	cl_must_pass(p_unlink(REPO_PATH "/case_probe"));

	return icase;
}

/*
 * The files are written first, creating (and remembering) `a`; the
 * symlink `A` then replaces that directory, and the submodule `a/sub`
 * must not be created through it.
 */
void test_checkout_symlinkparents__case_alias_submodule(void)
{
	const char *paths[] = { "A", "a/file", "a/sub" };
	unsigned int modes[] = {
		GIT_FILEMODE_LINK, GIT_FILEMODE_BLOB, GIT_FILEMODE_COMMIT
	};
	const char *contents[] = { "../" OUTSIDE_PATH, "file\n", NULL };
	git_tree *tree;

	if (!filesystem_is_case_insensitive())
		cl_skip();

	cl_repo_set_bool(repo, "core.ignorecase", 1);

	tree = create_tree(paths, modes, contents, 3);

	cl_git_pass(checkout_tree(tree, GIT_CHECKOUT_SAFE, NULL));
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/sub"));
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/file"));
	cl_assert(!git_fs_path_islink(REPO_PATH "/a"));
	cl_assert(git_fs_path_isdir(REPO_PATH "/a/sub"));

	git_tree_free(tree);
}
