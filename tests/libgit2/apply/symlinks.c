#include "clar_libgit2.h"
#include "futils.h"

/*
 * Applying a patch to the working directory must not follow symbolic
 * links in the leading path components of the files being patched.
 * Otherwise, a repository that contains a symlink (eg `h -> .git/hooks`)
 * together with a patch that adds `h/post-checkout` will write outside
 * of the working directory (in this case, installing a hook).
 *
 * git (`git apply`) refuses these patches with "beyond a symbolic link".
 */

static git_repository *repo;

#define REPO_PATH "empty_standard_repo"
#define OUTSIDE_PATH "outside"

#define DIFF_ADD_HOOK \
	"diff --git a/h/post-checkout b/h/post-checkout\n" \
	"new file mode 100755\n" \
	"index 0000000..83e1ebb\n" \
	"--- /dev/null\n" \
	"+++ b/h/post-checkout\n" \
	"@@ -0,0 +1,2 @@\n" \
	"+#!/bin/sh\n" \
	"+echo pwned\n"

#define DIFF_ADD_OUTSIDE \
	"diff --git a/ext/planted.txt b/ext/planted.txt\n" \
	"new file mode 100644\n" \
	"index 0000000..3fb1d8b\n" \
	"--- /dev/null\n" \
	"+++ b/ext/planted.txt\n" \
	"@@ -0,0 +1 @@\n" \
	"+planted\n"

#define DIFF_MODIFY_OUTSIDE \
	"diff --git a/ext/secret.txt b/ext/secret.txt\n" \
	"index 1d6a8d1..4bd6dc2 100644\n" \
	"--- a/ext/secret.txt\n" \
	"+++ b/ext/secret.txt\n" \
	"@@ -1 +1 @@\n" \
	"-hunter2\n" \
	"+overwritten\n"

void test_apply_symlinks__initialize(void)
{
	if (!git_fs_path_supports_symlinks(clar_sandbox_path()))
		cl_skip();

	repo = cl_git_sandbox_init(REPO_PATH);
	cl_repo_set_bool(repo, "core.symlinks", 1);

	cl_must_pass(p_mkdir(REPO_PATH "/.git/hooks", 0777));
	cl_must_pass(p_mkdir(OUTSIDE_PATH, 0777));
}

static void remove_link(const char *path)
{
	if (git_fs_path_islink(path))
		cl_must_pass(p_unlink(path));
}

void test_apply_symlinks__cleanup(void)
{
	/* clar cannot remove dangling directory symlinks on Windows */
	remove_link(REPO_PATH "/h");
	remove_link(REPO_PATH "/ext");
	remove_link(REPO_PATH "/link");

	cl_git_sandbox_cleanup();
	cl_fixture_cleanup(OUTSIDE_PATH);
}

static void commit_symlink(const char *path)
{
	git_index *index;
	git_signature *sig;
	git_oid oid;

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_add_bypath(index, path));
	cl_git_pass(git_index_write(index));
	git_index_free(index);

	cl_git_pass(git_signature_new(&sig, "Test", "test@example.com", 1234567890, 0));
	cl_repo_commit_from_index(&oid, repo, sig, 0, "add symlink");
	git_signature_free(sig);
}

static int apply_buf(const char *patch, git_apply_location_t location, unsigned int flags)
{
	git_apply_options opts = GIT_APPLY_OPTIONS_INIT;
	git_diff *diff;
	int error;

	opts.flags = flags;

#ifdef GIT_EXPERIMENTAL_SHA256
	cl_git_pass(git_diff_from_buffer(&diff, patch, strlen(patch), NULL));
#else
	cl_git_pass(git_diff_from_buffer(&diff, patch, strlen(patch)));
#endif

	error = git_apply(repo, diff, location, &opts);
	git_diff_free(diff);

	return error;
}

void test_apply_symlinks__tracked_symlink_parent_into_gitdir(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail(apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

void test_apply_symlinks__untracked_symlink_parent_into_gitdir(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));

	cl_git_fail(apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

void test_apply_symlinks__tracked_symlink_parent_into_gitdir_both(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail(apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_BOTH, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

void test_apply_symlinks__symlink_parent_into_gitdir_ignorecase(void)
{
	cl_repo_set_bool(repo, "core.ignorecase", 1);

	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail(apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
}

void test_apply_symlinks__tracked_symlink_parent_outside_workdir(void)
{
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));
	commit_symlink("ext");

	cl_git_fail(apply_buf(DIFF_ADD_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/planted.txt"));
}

void test_apply_symlinks__untracked_symlink_parent_outside_workdir(void)
{
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));

	cl_git_fail(apply_buf(DIFF_ADD_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/planted.txt"));
}

/*
 * Note: this currently fails (as desired) only incidentally -- the
 * preimage is read through the symlink, but the subsequent checkout
 * reports a conflict since `ext/secret.txt` is not in the index.
 */
void test_apply_symlinks__modify_through_symlink_parent(void)
{
	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));
	commit_symlink("ext");

	cl_git_fail(apply_buf(DIFF_MODIFY_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert_equal_file("hunter2\n", 0, OUTSIDE_PATH "/secret.txt");
}

/*
 * In check mode nothing is written, but whether the preimage matches
 * reveals the contents of a file outside the working directory.
 */
void test_apply_symlinks__check_does_not_read_through_symlink_parent(void)
{
	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));
	commit_symlink("ext");

	cl_git_fail(apply_buf(DIFF_MODIFY_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR, GIT_APPLY_CHECK));
	cl_assert_equal_file("hunter2\n", 0, OUTSIDE_PATH "/secret.txt");
}

#define DIFF_MODIFY_LINK \
	"diff --git a/link b/link\n" \
	"index 1d6a8d1..4bd6dc2 100644\n" \
	"--- a/link\n" \
	"+++ b/link\n" \
	"@@ -1 +1 @@\n" \
	"-hunter2\n" \
	"+overwritten\n"

/*
 * A patch that treats a symlink as a regular file must not be applied
 * against the symlink's target.
 *
 * Note: like `modify_through_symlink_parent`, this currently fails (as
 * desired) only incidentally -- the preimage is read through the
 * symlink, but checkout reports a conflict on `link`.
 */
void test_apply_symlinks__modify_symlink_as_file(void)
{
	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH "/secret.txt", REPO_PATH "/link"));
	commit_symlink("link");

	cl_git_fail(apply_buf(DIFF_MODIFY_LINK, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert_equal_file("hunter2\n", 0, OUTSIDE_PATH "/secret.txt");
}

void test_apply_symlinks__check_does_not_read_through_final_symlink(void)
{
	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH "/secret.txt", REPO_PATH "/link"));
	commit_symlink("link");

	cl_git_fail(apply_buf(DIFF_MODIFY_LINK, GIT_APPLY_LOCATION_WORKDIR, GIT_APPLY_CHECK));
	cl_assert_equal_file("hunter2\n", 0, OUTSIDE_PATH "/secret.txt");
}

#define DIFF_RETARGET_LINK \
	"diff --git a/link b/link\n" \
	"index f79a655..002d2d5 120000\n" \
	"--- a/link\n" \
	"+++ b/link\n" \
	"@@ -1 +1 @@\n" \
	"-target-a\n" \
	"\\ No newline at end of file\n" \
	"+target-b\n" \
	"\\ No newline at end of file\n"

/* Patches to the symlink itself (its target) are still applied. */
void test_apply_symlinks__retarget_symlink(void)
{
	git_str target = GIT_STR_INIT;
	char buf[64];
	ssize_t len;

	cl_must_pass(p_symlink("target-a", REPO_PATH "/link"));
	commit_symlink("link");

	cl_git_pass(apply_buf(DIFF_RETARGET_LINK, GIT_APPLY_LOCATION_WORKDIR, GIT_APPLY_CHECK));
	cl_git_pass(apply_buf(DIFF_RETARGET_LINK, GIT_APPLY_LOCATION_WORKDIR, 0));

	cl_assert((len = p_readlink(REPO_PATH "/link", buf, sizeof(buf))) > 0);
	cl_git_pass(git_str_put(&target, buf, (size_t)len));
	cl_assert_equal_s("target-b", target.ptr);
	git_str_dispose(&target);
}
