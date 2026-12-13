#include "clar_libgit2.h"
#include "futils.h"
#include "reader.h"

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

static bool path_lexists(const char *path)
{
	struct stat st;

	return (p_lstat(path, &st) == 0);
}

void test_apply_symlinks__cleanup(void)
{
	/* clar cannot remove dangling directory symlinks on Windows */
	remove_link(REPO_PATH "/h");
	remove_link(REPO_PATH "/h2");
	remove_link(REPO_PATH "/c");
	remove_link(REPO_PATH "/d");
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

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

void test_apply_symlinks__untracked_symlink_parent_into_gitdir(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

void test_apply_symlinks__tracked_symlink_parent_into_gitdir_both(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_BOTH, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

void test_apply_symlinks__symlink_parent_into_gitdir_ignorecase(void)
{
	cl_repo_set_bool(repo, "core.ignorecase", 1);

	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
}

void test_apply_symlinks__tracked_symlink_parent_outside_workdir(void)
{
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));
	commit_symlink("ext");

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_ADD_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/planted.txt"));
}

void test_apply_symlinks__untracked_symlink_parent_outside_workdir(void)
{
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_ADD_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/planted.txt"));
}

void test_apply_symlinks__modify_through_symlink_parent(void)
{
	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));
	commit_symlink("ext");

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_MODIFY_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR, 0));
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

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_MODIFY_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR,
			GIT_APPLY_CHECK));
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
 */
void test_apply_symlinks__modify_symlink_as_file(void)
{
	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH "/secret.txt",
		REPO_PATH "/link"));
	commit_symlink("link");

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_MODIFY_LINK, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert_equal_file("hunter2\n", 0, OUTSIDE_PATH "/secret.txt");
}

void test_apply_symlinks__check_does_not_read_through_final_symlink(void)
{
	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH "/secret.txt",
		REPO_PATH "/link"));
	commit_symlink("link");

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_MODIFY_LINK, GIT_APPLY_LOCATION_WORKDIR,
			GIT_APPLY_CHECK));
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

void test_apply_symlinks__check_rejects_add_beyond_symlink(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(DIFF_ADD_HOOK,
		GIT_APPLY_LOCATION_WORKDIR, GIT_APPLY_CHECK));
	cl_assert(strstr(git_error_last()->message,
		"beyond a symbolic link") != NULL);
}

#define DIFF_RENAME_OUTSIDE \
	"diff --git a/file.txt b/ext/file.txt\n" \
	"similarity index 100%\n" \
	"rename from file.txt\n" \
	"rename to ext/file.txt\n"

void test_apply_symlinks__rename_into_symlink_parent(void)
{
	cl_git_mkfile(REPO_PATH "/file.txt", "hello\n");
	commit_symlink("file.txt");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));
	commit_symlink("ext");

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_RENAME_OUTSIDE, GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(OUTSIDE_PATH "/file.txt"));
	cl_assert_equal_file("hello\n", 0, REPO_PATH "/file.txt");
}

void test_apply_symlinks__tracked_symlink_parent_index(void)
{
	git_index *index;

	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL,
		apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_INDEX, 0));

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, 1));
	cl_assert(git_index_get_bypath(index, "h/post-checkout", 0) == NULL);
	git_index_free(index);
}

/* Like `git apply --cached`, only the index is consulted. */
void test_apply_symlinks__untracked_symlink_parent_index(void)
{
	git_index *index;

	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));

	cl_git_pass(apply_buf(DIFF_ADD_HOOK, GIT_APPLY_LOCATION_INDEX, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, 1));
	cl_assert(git_index_get_bypath(index, "h/post-checkout", 0) != NULL);
	git_index_free(index);
}

#define DIFF_ADD_LINK \
	"diff --git a/h b/h\n" \
	"new file mode 120000\n" \
	"index 0000000..6f1d4f6\n" \
	"--- /dev/null\n" \
	"+++ b/h\n" \
	"@@ -0,0 +1 @@\n" \
	"+.git/hooks\n" \
	"\\ No newline at end of file\n"

#define DIFF_ADD_LINK_AND_HOOK DIFF_ADD_LINK DIFF_ADD_HOOK

void test_apply_symlinks__symlink_parent_created_by_patch(void)
{
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(DIFF_ADD_LINK_AND_HOOK,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(!git_fs_path_exists(REPO_PATH "/h"));
}

#define DIFF_REPLACE_LINK_WITH_DIR \
	"diff --git a/h b/h\n" \
	"deleted file mode 120000\n" \
	"index 6f1d4f6..0000000\n" \
	"--- a/h\n" \
	"+++ /dev/null\n" \
	"@@ -1 +0,0 @@\n" \
	"-.git/hooks\n" \
	"\\ No newline at end of file\n" \
	DIFF_ADD_HOOK

/* A symlink that the patch removes is not an obstacle, as in git. */
void test_apply_symlinks__symlink_parent_removed_by_patch(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_pass(apply_buf(DIFF_REPLACE_LINK_WITH_DIR,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_islink(REPO_PATH "/h"));
	cl_assert(git_fs_path_isfile(REPO_PATH "/h/post-checkout"));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

#define DIFF_ADD_HOOK_UPPER \
	"diff --git a/H/post-checkout b/H/post-checkout\n" \
	"new file mode 100755\n" \
	"index 0000000..83e1ebb\n" \
	"--- /dev/null\n" \
	"+++ b/H/post-checkout\n" \
	"@@ -0,0 +1,2 @@\n" \
	"+#!/bin/sh\n" \
	"+echo pwned\n"

#define DIFF_ADD_UPPER_LINK \
	"diff --git a/H b/H\n" \
	"new file mode 120000\n" \
	"index 0000000..6f1d4f6\n" \
	"--- /dev/null\n" \
	"+++ b/H\n" \
	"@@ -0,0 +1 @@\n" \
	"+.git/hooks\n" \
	"\\ No newline at end of file\n"

#define DIFF_DELETE_LINK \
	"diff --git a/h b/h\n" \
	"deleted file mode 120000\n" \
	"index 6f1d4f6..0000000\n" \
	"--- a/h\n" \
	"+++ /dev/null\n" \
	"@@ -1 +0,0 @@\n" \
	"-.git/hooks\n" \
	"\\ No newline at end of file\n"

void test_apply_symlinks__symlink_parent_created_by_patch_ignorecase(void)
{
	cl_repo_set_bool(repo, "core.ignorecase", 1);

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_ADD_UPPER_LINK DIFF_ADD_HOOK,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

void test_apply_symlinks__symlink_parent_recreated_by_patch_ignorecase(void)
{
	cl_repo_set_bool(repo, "core.ignorecase", 1);

	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_DELETE_LINK DIFF_ADD_UPPER_LINK DIFF_ADD_HOOK,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
}

void test_apply_symlinks__tracked_symlink_parent_index_ignorecase(void)
{
	git_index *index;

	cl_repo_set_bool(repo, "core.ignorecase", 1);

	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(DIFF_ADD_HOOK_UPPER,
		GIT_APPLY_LOCATION_INDEX, 0));

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, 1));
	cl_assert(git_index_get_bypath(index, "H/post-checkout", 0) == NULL);
	git_index_free(index);
}

#define DIFF_LINK_TO_FILE_MODE \
	"diff --git a/h b/h\n" \
	"old mode 120000\n" \
	"new mode 100644\n"

/* As in git, only a delete or a rename removes a symlink. */
void test_apply_symlinks__symlink_parent_mode_change(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_LINK_TO_FILE_MODE DIFF_ADD_HOOK,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
}

#define DIFF_COPY_LINK \
	"diff --git a/h b/c\n" \
	"similarity index 100%\n" \
	"copy from h\n" \
	"copy to c\n"

void test_apply_symlinks__symlink_parent_copied(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_COPY_LINK DIFF_ADD_HOOK,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
}

static int skip_deletes(const git_diff_delta *delta, void *payload)
{
	GIT_UNUSED(payload);
	return (delta->status == GIT_DELTA_DELETED) ? 1 : 0;
}

static int skip_link_adds(const git_diff_delta *delta, void *payload)
{
	GIT_UNUSED(payload);
	return (delta->status == GIT_DELTA_ADDED &&
		delta->new_file.mode == GIT_FILEMODE_LINK) ? 1 : 0;
}

static int apply_buf_skipping(
	const char *patch,
	git_apply_location_t location,
	git_apply_delta_cb skip_cb)
{
	git_apply_options opts = GIT_APPLY_OPTIONS_INIT;
	git_diff *diff;
	int error;

	opts.delta_cb = skip_cb;

#ifdef GIT_EXPERIMENTAL_SHA256
	cl_git_pass(git_diff_from_buffer(&diff, patch, strlen(patch), NULL));
#else
	cl_git_pass(git_diff_from_buffer(&diff, patch, strlen(patch)));
#endif

	error = git_apply(repo, diff, location, &opts);
	git_diff_free(diff);

	return error;
}

static int apply_buf_skipping_deletes(const char *patch)
{
	return apply_buf_skipping(patch,
		GIT_APPLY_LOCATION_WORKDIR, skip_deletes);
}

/* A symlink is not removed when the caller skips its deletion. */
void test_apply_symlinks__skipped_symlink_removal(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf_skipping_deletes(
		DIFF_DELETE_LINK DIFF_ADD_HOOK));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
}

void test_apply_symlinks__skipped_symlink_removal_after_add(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf_skipping_deletes(
		DIFF_ADD_HOOK DIFF_DELETE_LINK));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
}

void test_apply_symlinks__symlink_parent_created_by_patch_after_add(void)
{
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_ADD_HOOK DIFF_ADD_LINK,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(!git_fs_path_exists(REPO_PATH "/h"));
}

static void assert_skipped_symlink_addition(
	const char *patch,
	git_apply_location_t location)
{
	git_index *index;

	cl_git_pass(apply_buf_skipping(patch, location, skip_link_adds));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, 1));
	cl_assert(git_index_get_bypath(index, "h", 0) == NULL);

	cl_assert_equal_b(location != GIT_APPLY_LOCATION_WORKDIR,
		git_index_get_bypath(index, "h/post-checkout", 0) != NULL);

	if (location == GIT_APPLY_LOCATION_INDEX) {
		cl_assert(!git_fs_path_exists(REPO_PATH "/h"));
	} else {
		cl_assert(!git_fs_path_islink(REPO_PATH "/h"));
		cl_assert(git_fs_path_isfile(REPO_PATH "/h/post-checkout"));
	}

	git_index_free(index);
}

/* A symlink is not created when the caller skips its addition. */
void test_apply_symlinks__skipped_symlink_addition(void)
{
	assert_skipped_symlink_addition(DIFF_ADD_LINK_AND_HOOK,
		GIT_APPLY_LOCATION_WORKDIR);
}

void test_apply_symlinks__skipped_symlink_addition_after_add(void)
{
	assert_skipped_symlink_addition(DIFF_ADD_HOOK DIFF_ADD_LINK,
		GIT_APPLY_LOCATION_WORKDIR);
}

void test_apply_symlinks__skipped_symlink_addition_index(void)
{
	assert_skipped_symlink_addition(DIFF_ADD_LINK_AND_HOOK,
		GIT_APPLY_LOCATION_INDEX);
}

void test_apply_symlinks__skipped_symlink_addition_both(void)
{
	assert_skipped_symlink_addition(DIFF_ADD_HOOK DIFF_ADD_LINK,
		GIT_APPLY_LOCATION_BOTH);
}

#define DIFF_MODIFY_HOOK \
	"diff --git a/h/post-checkout b/h/post-checkout\n" \
	"index 83e1ebb..6a1b2c3 100755\n" \
	"--- a/h/post-checkout\n" \
	"+++ b/h/post-checkout\n" \
	"@@ -1,2 +1,2 @@\n" \
	" #!/bin/sh\n" \
	"-echo pwned\n" \
	"+echo changed\n"

static void assert_modified_after_link_removed(
	const char *patch,
	git_apply_location_t location)
{
	git_index *index;

	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_pass(apply_buf(patch, location, 0));
	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, 1));

	if (location == GIT_APPLY_LOCATION_WORKDIR) {
		cl_assert(git_index_get_bypath(index, "h", 0) != NULL);
	} else {
		cl_assert(git_index_get_bypath(index, "h", 0) == NULL);
		cl_assert(git_index_get_bypath(index,
			"h/post-checkout", 0) != NULL);
	}

	if (location == GIT_APPLY_LOCATION_INDEX) {
		cl_assert(git_fs_path_islink(REPO_PATH "/h"));
	} else {
		cl_assert(!git_fs_path_islink(REPO_PATH "/h"));
		cl_assert_equal_file("#!/bin/sh\necho changed\n", 0,
			REPO_PATH "/h/post-checkout");
	}

	git_index_free(index);
}

/*
 * As in git, a file that the patch adds beyond a symlink that it
 * removes can be modified by a later delta of the same patch.
 */
void test_apply_symlinks__modify_file_added_after_link_removed(void)
{
	assert_modified_after_link_removed(
		DIFF_DELETE_LINK DIFF_ADD_HOOK DIFF_MODIFY_HOOK,
		GIT_APPLY_LOCATION_WORKDIR);
}

void test_apply_symlinks__modify_file_added_before_link_removed(void)
{
	assert_modified_after_link_removed(
		DIFF_ADD_HOOK DIFF_DELETE_LINK DIFF_MODIFY_HOOK,
		GIT_APPLY_LOCATION_WORKDIR);
}

void test_apply_symlinks__modify_file_added_after_link_removed_index(void)
{
	assert_modified_after_link_removed(
		DIFF_DELETE_LINK DIFF_ADD_HOOK DIFF_MODIFY_HOOK,
		GIT_APPLY_LOCATION_INDEX);
}

void test_apply_symlinks__modify_file_added_after_link_removed_both(void)
{
	assert_modified_after_link_removed(
		DIFF_DELETE_LINK DIFF_ADD_HOOK DIFF_MODIFY_HOOK,
		GIT_APPLY_LOCATION_BOTH);
}

/* A file that the patch does not add is still read beyond the link. */
void test_apply_symlinks__modify_beyond_removed_link(void)
{
	cl_git_mkfile(REPO_PATH "/.git/hooks/post-checkout",
		"#!/bin/sh\necho pwned\n");
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_DELETE_LINK DIFF_MODIFY_HOOK,
		GIT_APPLY_LOCATION_WORKDIR, GIT_APPLY_CHECK));
	cl_assert(strstr(git_error_last()->message,
		"reading from 'h/post-checkout' beyond a symbolic") != NULL);

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_DELETE_LINK DIFF_MODIFY_HOOK,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_DELETE_LINK DIFF_MODIFY_HOOK,
		GIT_APPLY_LOCATION_BOTH, 0));

	cl_assert(git_fs_path_islink(REPO_PATH "/h"));
	cl_assert_equal_file("#!/bin/sh\necho pwned\n", 0,
		REPO_PATH "/.git/hooks/post-checkout");
}

#define DIFF_RENAME_LINK \
	"diff --git a/h b/h2\n" \
	"similarity index 100%\n" \
	"rename from h\n" \
	"rename to h2\n"

#define DIFF_ADD_RENAMED_HOOK \
	"diff --git a/h2/post-checkout b/h2/post-checkout\n" \
	"new file mode 100755\n" \
	"index 0000000..83e1ebb\n" \
	"--- /dev/null\n" \
	"+++ b/h2/post-checkout\n" \
	"@@ -0,0 +1,2 @@\n" \
	"+#!/bin/sh\n" \
	"+echo pwned\n"

static void assert_link(const char *path, const char *expected)
{
	git_str target = GIT_STR_INIT;
	char buf[64];
	ssize_t len;

	cl_assert(git_fs_path_islink(path));
	cl_assert((len = p_readlink(path, buf, sizeof(buf))) > 0);
	cl_git_pass(git_str_put(&target, buf, (size_t)len));
	cl_assert_equal_s(expected, target.ptr);
	git_str_dispose(&target);
}

static void assert_index_mode(const char *path, uint16_t mode)
{
	const git_index_entry *entry;
	git_index *index;

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, 1));

	entry = git_index_get_bypath(index, path, 0);

	if (mode) {
		cl_assert(entry != NULL);
		cl_assert_equal_i(mode, entry->mode);
	} else {
		cl_assert(entry == NULL);
	}

	git_index_free(index);
}

static void assert_symlink_renamed(git_apply_location_t location)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_pass(apply_buf(DIFF_RENAME_LINK, location, 0));

	if (location == GIT_APPLY_LOCATION_INDEX) {
		assert_link(REPO_PATH "/h", ".git/hooks");
		cl_assert(!path_lexists(REPO_PATH "/h2"));
	} else {
		cl_assert(!path_lexists(REPO_PATH "/h"));
		assert_link(REPO_PATH "/h2", ".git/hooks");
	}

	if (location == GIT_APPLY_LOCATION_WORKDIR) {
		assert_index_mode("h", GIT_FILEMODE_LINK);
		assert_index_mode("h2", 0);
	} else {
		assert_index_mode("h", 0);
		assert_index_mode("h2", GIT_FILEMODE_LINK);
	}
}

/* As in git, a rename without a mode keeps the file a symlink. */
void test_apply_symlinks__rename_symlink_without_mode(void)
{
	assert_symlink_renamed(GIT_APPLY_LOCATION_WORKDIR);
}

void test_apply_symlinks__rename_symlink_without_mode_index(void)
{
	assert_symlink_renamed(GIT_APPLY_LOCATION_INDEX);
}

void test_apply_symlinks__rename_symlink_without_mode_both(void)
{
	assert_symlink_renamed(GIT_APPLY_LOCATION_BOTH);
}

static void assert_rejected_beyond_renamed_link(
	const char *patch,
	const char *added,
	git_apply_location_t location)
{
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(patch, location, 0));
	cl_assert(strstr(git_error_last()->message,
		"beyond a symbolic link") != NULL);

	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	assert_link(REPO_PATH "/h", ".git/hooks");
	cl_assert(!path_lexists(REPO_PATH "/h2"));
	assert_index_mode("h", GIT_FILEMODE_LINK);
	assert_index_mode("h2", 0);
	assert_index_mode(added, 0);
}

static void assert_rejected_beyond_rename(const char *added,
	const char *rename_then_add, const char *add_then_rename)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	assert_rejected_beyond_renamed_link(rename_then_add, added,
		GIT_APPLY_LOCATION_WORKDIR);
	assert_rejected_beyond_renamed_link(rename_then_add, added,
		GIT_APPLY_LOCATION_INDEX);
	assert_rejected_beyond_renamed_link(rename_then_add, added,
		GIT_APPLY_LOCATION_BOTH);
	assert_rejected_beyond_renamed_link(add_then_rename, added,
		GIT_APPLY_LOCATION_WORKDIR);
	assert_rejected_beyond_renamed_link(add_then_rename, added,
		GIT_APPLY_LOCATION_INDEX);
	assert_rejected_beyond_renamed_link(add_then_rename, added,
		GIT_APPLY_LOCATION_BOTH);
}

/* The new name of a renamed symlink is a symlink in the postimage. */
void test_apply_symlinks__symlink_parent_renamed_by_patch(void)
{
	assert_rejected_beyond_rename("h2/post-checkout",
		DIFF_RENAME_LINK DIFF_ADD_RENAMED_HOOK,
		DIFF_ADD_RENAMED_HOOK DIFF_RENAME_LINK);
}

/*
 * As in git, a rename without a mode does not remove the symlink at
 * its old name.
 */
void test_apply_symlinks__symlink_parent_renamed_without_mode(void)
{
	assert_rejected_beyond_rename("h/post-checkout",
		DIFF_RENAME_LINK DIFF_ADD_HOOK,
		DIFF_ADD_HOOK DIFF_RENAME_LINK);
}

#define DIFF_ADD_COPIED_HOOK \
	"diff --git a/c/post-checkout b/c/post-checkout\n" \
	"new file mode 100755\n" \
	"index 0000000..83e1ebb\n" \
	"--- /dev/null\n" \
	"+++ b/c/post-checkout\n" \
	"@@ -0,0 +1,2 @@\n" \
	"+#!/bin/sh\n" \
	"+echo pwned\n"

void test_apply_symlinks__copy_symlink_without_mode(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_pass(apply_buf(DIFF_COPY_LINK, GIT_APPLY_LOCATION_INDEX, 0));
	assert_index_mode("h", GIT_FILEMODE_LINK);
	assert_index_mode("c", GIT_FILEMODE_LINK);
}

void test_apply_symlinks__symlink_parent_copied_by_patch(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_ADD_COPIED_HOOK DIFF_COPY_LINK,
		GIT_APPLY_LOCATION_WORKDIR, 0));
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(
		DIFF_COPY_LINK DIFF_ADD_COPIED_HOOK,
		GIT_APPLY_LOCATION_BOTH, 0));

	cl_assert(!git_fs_path_exists(REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(!path_lexists(REPO_PATH "/c"));
	assert_index_mode("c/post-checkout", 0);
}

#define DIFF_MODIFY_WITHOUT_MODE \
	"diff --git a/script b/script\n" \
	"index 9a3e1b0..f00c965\n" \
	"--- a/script\n" \
	"+++ b/script\n" \
	"@@ -1 +1 @@\n" \
	"-echo one\n" \
	"+echo two\n"

/* As in git, a modification without a mode keeps the preimage's mode. */
void test_apply_symlinks__modify_without_mode_keeps_mode(void)
{
	git_index *index;
	git_index_entry entry;

	cl_git_pass(git_repository_index(&index, repo));

	memset(&entry, 0, sizeof(entry));
	entry.path = "script";
	entry.mode = GIT_FILEMODE_BLOB_EXECUTABLE;
	cl_git_pass(git_index_add_from_buffer(index, &entry,
		"echo one\n", 9));
	cl_git_pass(git_index_write(index));
	git_index_free(index);

	cl_git_pass(apply_buf(DIFF_MODIFY_WITHOUT_MODE,
		GIT_APPLY_LOCATION_INDEX, 0));
	assert_index_mode("script", GIT_FILEMODE_BLOB_EXECUTABLE);
}

#define DIFF_MODIFY_TRAVERSAL \
	"diff --git a/../outside/secret.txt b/../outside/secret.txt\n" \
	"index 1d6a8d1..4bd6dc2 100644\n" \
	"--- a/../outside/secret.txt\n" \
	"+++ b/../outside/secret.txt\n" \
	"@@ -1 +1 @@\n" \
	"-hunter2\n" \
	"+overwritten\n"

static void assert_invalid_traversal(unsigned int flags)
{
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(DIFF_MODIFY_TRAVERSAL,
		GIT_APPLY_LOCATION_WORKDIR, flags));
	cl_assert(strstr(git_error_last()->message, "invalid path") != NULL);
}

/* Paths are rejected before reading, whether or not the file exists. */
void test_apply_symlinks__check_rejects_traversal_without_reading(void)
{
	assert_invalid_traversal(GIT_APPLY_CHECK);

	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	assert_invalid_traversal(GIT_APPLY_CHECK);
	assert_invalid_traversal(0);
	cl_assert_equal_file("hunter2\n", 0, OUTSIDE_PATH "/secret.txt");
}

void test_apply_symlinks__workdir_reader_rejects_symlink_parent(void)
{
	git_reader *reader;
	git_str buf = GIT_STR_INIT;
	git_oid id;
	git_filemode_t mode;

	cl_git_mkfile(OUTSIDE_PATH "/secret.txt", "hunter2\n");
	cl_must_pass(p_symlink("../" OUTSIDE_PATH, REPO_PATH "/ext"));

	cl_git_pass(git_reader_for_workdir(&reader, repo, false));
	cl_git_fail_with(GIT_EINVALID, git_reader_read(&buf, &id, &mode,
		reader, "ext/secret.txt"));
	cl_assert_equal_sz(0, buf.size);

	git_str_dispose(&buf);
	git_reader_free(reader);
}

static void assert_symlink_copied(git_apply_location_t location)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_pass(apply_buf(DIFF_COPY_LINK, location, 0));

	assert_link(REPO_PATH "/h", ".git/hooks");
	assert_index_mode("h", GIT_FILEMODE_LINK);

	if (location == GIT_APPLY_LOCATION_INDEX) {
		cl_assert(!path_lexists(REPO_PATH "/c"));
		assert_index_mode("c", GIT_FILEMODE_LINK);
	} else {
		assert_link(REPO_PATH "/c", ".git/hooks");

		if (location == GIT_APPLY_LOCATION_WORKDIR)
			assert_index_mode("c", 0);
		else
			assert_index_mode("c", GIT_FILEMODE_LINK);
	}
}

/* As in git, a copy leaves its source in place. */
void test_apply_symlinks__copy_symlink_keeps_source(void)
{
	assert_symlink_copied(GIT_APPLY_LOCATION_WORKDIR);
}

void test_apply_symlinks__copy_symlink_keeps_source_index(void)
{
	assert_symlink_copied(GIT_APPLY_LOCATION_INDEX);
}

void test_apply_symlinks__copy_symlink_keeps_source_both(void)
{
	assert_symlink_copied(GIT_APPLY_LOCATION_BOTH);
}

/* A later deletion of the copy source still removes it. */
void test_apply_symlinks__copy_symlink_then_delete_source(void)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_pass(apply_buf(DIFF_COPY_LINK DIFF_DELETE_LINK,
		GIT_APPLY_LOCATION_WORKDIR, 0));

	cl_assert(!path_lexists(REPO_PATH "/h"));
	assert_link(REPO_PATH "/c", ".git/hooks");
}

#define DIFF_RETARGET_H \
	"diff --git a/h b/h\n" \
	"index 6425c05..d09b807 120000\n" \
	"--- a/h\n" \
	"+++ b/h\n" \
	"@@ -1 +1 @@\n" \
	"-.git/hooks\n" \
	"\\ No newline at end of file\n" \
	"+../" OUTSIDE_PATH "\n" \
	"\\ No newline at end of file\n"

#define DIFF_REPLACE_LINK_WITH_FILE \
	DIFF_DELETE_LINK \
	"diff --git a/h b/h\n" \
	"new file mode 100644\n" \
	"index 0000000..a62f486\n" \
	"--- /dev/null\n" \
	"+++ b/h\n" \
	"@@ -0,0 +1 @@\n" \
	"+echo one\n"

#define DIFF_COPY_FROM_HOOK \
	"diff --git a/h/post-checkout b/leak\n" \
	"similarity index 100%\n" \
	"copy from h/post-checkout\n" \
	"copy to leak\n"

#define DIFF_ADD_DIR_LINK \
	"diff --git a/d b/d\n" \
	"new file mode 120000\n" \
	"index 0000000..6425c05\n" \
	"--- /dev/null\n" \
	"+++ b/d\n" \
	"@@ -0,0 +1 @@\n" \
	"+.git/hooks\n" \
	"\\ No newline at end of file\n"

#define DIFF_COPY_SCRIPT_BEYOND_LINK \
	"diff --git a/script b/d/post-checkout\n" \
	"similarity index 100%\n" \
	"copy from script\n" \
	"copy to d/post-checkout\n"

static void assert_index_target(const char *path, const char *expected)
{
	const git_index_entry *entry;
	git_index *index;
	git_blob *blob;

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, 1));

	cl_assert((entry = git_index_get_bypath(index, path, 0)) != NULL);
	cl_assert_equal_i(GIT_FILEMODE_LINK, entry->mode);
	cl_git_pass(git_blob_lookup(&blob, repo, &entry->id));
	cl_assert_equal_sz(strlen(expected), (size_t)git_blob_rawsize(blob));
	cl_assert(!memcmp(expected, git_blob_rawcontent(blob),
		strlen(expected)));

	git_blob_free(blob);
	git_index_free(index);
}

static void assert_copied_after_delete(git_apply_location_t location)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_pass(apply_buf(DIFF_DELETE_LINK DIFF_COPY_LINK,
		location, 0));

	if (location == GIT_APPLY_LOCATION_INDEX) {
		assert_link(REPO_PATH "/h", ".git/hooks");
		cl_assert(!path_lexists(REPO_PATH "/c"));
		assert_index_mode("h", 0);
		assert_index_target("c", ".git/hooks");
	} else {
		cl_assert(!path_lexists(REPO_PATH "/h"));
		assert_link(REPO_PATH "/c", ".git/hooks");

		if (location == GIT_APPLY_LOCATION_WORKDIR) {
			assert_index_mode("h", GIT_FILEMODE_LINK);
			assert_index_mode("c", 0);
		} else {
			assert_index_mode("h", 0);
			assert_index_target("c", ".git/hooks");
		}
	}
}

/* A copy of a symlink that the patch deletes reads the original. */
void test_apply_symlinks__copy_symlink_after_delete_of_source(void)
{
	assert_copied_after_delete(GIT_APPLY_LOCATION_WORKDIR);
}

void test_apply_symlinks__copy_symlink_after_delete_of_source_index(void)
{
	assert_copied_after_delete(GIT_APPLY_LOCATION_INDEX);
}

void test_apply_symlinks__copy_symlink_after_delete_of_source_both(void)
{
	assert_copied_after_delete(GIT_APPLY_LOCATION_BOTH);
}

static void assert_symlink_copied_after_retarget(
	git_apply_location_t location)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	cl_git_pass(apply_buf(DIFF_RETARGET_H DIFF_COPY_LINK, location, 0));

	if (location == GIT_APPLY_LOCATION_INDEX) {
		assert_link(REPO_PATH "/h", ".git/hooks");
		cl_assert(!path_lexists(REPO_PATH "/c"));
	} else {
		assert_link(REPO_PATH "/h", "../" OUTSIDE_PATH);
		assert_link(REPO_PATH "/c", ".git/hooks");
	}

	if (location == GIT_APPLY_LOCATION_WORKDIR) {
		assert_index_target("h", ".git/hooks");
		assert_index_mode("c", 0);
	} else {
		assert_index_target("h", "../" OUTSIDE_PATH);
		assert_index_target("c", ".git/hooks");
	}
}

/* A copy of a symlink that the patch retargets reads the original. */
void test_apply_symlinks__copy_symlink_after_retarget_of_source(void)
{
	assert_symlink_copied_after_retarget(GIT_APPLY_LOCATION_WORKDIR);
}

void test_apply_symlinks__copy_symlink_after_retarget_of_source_index(void)
{
	assert_symlink_copied_after_retarget(GIT_APPLY_LOCATION_INDEX);
}

void test_apply_symlinks__copy_symlink_after_retarget_of_source_both(void)
{
	assert_symlink_copied_after_retarget(GIT_APPLY_LOCATION_BOTH);
}

static void assert_rejected_copy_beyond_link(
	const char *patch,
	git_apply_location_t location)
{
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(patch, location, 0));
	cl_assert(strstr(git_error_last()->message,
		"beyond a symbolic link") != NULL);

	cl_assert(!path_lexists(REPO_PATH "/leak"));
	assert_link(REPO_PATH "/h", ".git/hooks");
	assert_index_mode("h", GIT_FILEMODE_LINK);
	assert_index_mode("leak", 0);
}

static void assert_rejected_copy_from_beyond_link(const char *patch)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");
	cl_git_mkfile(REPO_PATH "/.git/hooks/post-checkout", "secret\n");

	assert_rejected_copy_beyond_link(patch, GIT_APPLY_LOCATION_WORKDIR);
	assert_rejected_copy_beyond_link(patch, GIT_APPLY_LOCATION_INDEX);
	assert_rejected_copy_beyond_link(patch, GIT_APPLY_LOCATION_BOTH);
}

/* A copy does not read through a symlink in the path of its source. */
void test_apply_symlinks__copy_source_beyond_symlink(void)
{
	assert_rejected_copy_from_beyond_link(DIFF_COPY_FROM_HOOK);
}

void test_apply_symlinks__copy_source_beyond_deleted_symlink(void)
{
	assert_rejected_copy_from_beyond_link(
		DIFF_DELETE_LINK DIFF_COPY_FROM_HOOK);
}

/*
 * The copy reads the file as it was before the patch, which is
 * beyond the symlink, and not the file that the patch adds in place
 * of the symlink.
 */
void test_apply_symlinks__copy_source_added_beyond_deleted_symlink(void)
{
	assert_rejected_copy_from_beyond_link(
		DIFF_DELETE_LINK DIFF_ADD_HOOK DIFF_COPY_FROM_HOOK);
}

static void assert_rejected_copy_to_beyond_added_link(
	const char *patch,
	git_apply_location_t location)
{
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(patch, location, 0));
	cl_assert(strstr(git_error_last()->message,
		"beyond a symbolic link") != NULL);

	cl_assert(!path_lexists(REPO_PATH "/d"));
	cl_assert(!git_fs_path_exists(
		REPO_PATH "/.git/hooks/post-checkout"));
	assert_index_mode("d", 0);
	assert_index_mode("d/post-checkout", 0);
}

static void assert_rejected_copy_to_beyond_added_links(const char *patch)
{
	cl_git_mkfile(REPO_PATH "/script", "echo one\n");
	commit_symlink("script");

	assert_rejected_copy_to_beyond_added_link(patch,
		GIT_APPLY_LOCATION_WORKDIR);
	assert_rejected_copy_to_beyond_added_link(patch,
		GIT_APPLY_LOCATION_INDEX);
	assert_rejected_copy_to_beyond_added_link(patch,
		GIT_APPLY_LOCATION_BOTH);
}

/* A copy does not write through a symlink that the patch adds. */
void test_apply_symlinks__copy_destination_beyond_added_symlink(void)
{
	assert_rejected_copy_to_beyond_added_links(
		DIFF_ADD_DIR_LINK DIFF_COPY_SCRIPT_BEYOND_LINK);
}

void test_apply_symlinks__copy_destination_beyond_symlink_added_later(void)
{
	assert_rejected_copy_to_beyond_added_links(
		DIFF_COPY_SCRIPT_BEYOND_LINK DIFF_ADD_DIR_LINK);
}

static void assert_rejected_add_beyond_copied_link(
	const char *patch,
	git_apply_location_t location)
{
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_buf(patch, location, 0));
	cl_assert(strstr(git_error_last()->message,
		"beyond a symbolic link") != NULL);

	cl_assert(!git_fs_path_exists(
		REPO_PATH "/.git/hooks/post-checkout"));
	cl_assert(!path_lexists(REPO_PATH "/c"));
	assert_index_mode("c", 0);
	assert_index_mode("c/post-checkout", 0);
}

static void assert_rejected_add_beyond_copied_links(const char *patch)
{
	cl_must_pass(p_symlink(".git/hooks", REPO_PATH "/h"));
	commit_symlink("h");

	assert_rejected_add_beyond_copied_link(patch,
		GIT_APPLY_LOCATION_WORKDIR);
	assert_rejected_add_beyond_copied_link(patch,
		GIT_APPLY_LOCATION_INDEX);
	assert_rejected_add_beyond_copied_link(patch,
		GIT_APPLY_LOCATION_BOTH);
}

/* The copy of a retargeted symlink is the original symlink. */
void test_apply_symlinks__copy_retargeted_symlink_is_symlink(void)
{
	assert_rejected_add_beyond_copied_links(
		DIFF_RETARGET_H DIFF_COPY_LINK DIFF_ADD_COPIED_HOOK);
}

/*
 * The copy of a symlink that the patch replaces with a file is the
 * original symlink, as in git, and keeps its mode.
 */
void test_apply_symlinks__copy_replaced_symlink_is_symlink(void)
{
	assert_rejected_add_beyond_copied_links(
		DIFF_REPLACE_LINK_WITH_FILE DIFF_COPY_LINK
		DIFF_ADD_COPIED_HOOK);
}
