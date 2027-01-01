#include "clar_libgit2.h"
#include "posix.h"
#include "reset_helpers.h"
#include "index/skip_worktree_helpers.h"
#include "path.h"

static git_repository *repo;
static git_object *target;

void test_reset_mixed__initialize(void)
{
	repo = cl_git_sandbox_init("attr");
	target = NULL;
}

void test_reset_mixed__cleanup(void)
{
	git_object_free(target);
	target = NULL;

	cl_git_sandbox_cleanup();
}

void test_reset_mixed__cannot_reset_in_a_bare_repository(void)
{
	git_repository *bare;

	cl_git_pass(git_repository_open(&bare, cl_fixture("testrepo.git")));
	cl_assert(git_repository_is_bare(bare) == true);

	cl_git_pass(git_revparse_single(&target, bare, KNOWN_COMMIT_IN_BARE_REPO));

	cl_assert_equal_i(GIT_EBAREREPO, git_reset(bare, target, GIT_RESET_MIXED, NULL));

	git_repository_free(bare);
}

void test_reset_mixed__resetting_refreshes_the_index_to_the_commit_tree(void)
{
	unsigned int status;

	cl_git_pass(git_status_file(&status, repo, "macro_bad"));
	cl_assert(status == GIT_STATUS_CURRENT);
	cl_git_pass(git_revparse_single(&target, repo, "605812a"));

	cl_git_pass(git_reset(repo, target, GIT_RESET_MIXED, NULL));

	cl_git_pass(git_status_file(&status, repo, "macro_bad"));
	cl_assert(status == GIT_STATUS_WORKDIR_NEW);
}

void test_reset_mixed__reflog_is_correct(void)
{
	git_str buf = GIT_STR_INIT;
	git_annotated_commit *annotated;
	const char *exp_msg = "commit: Updating test data so we can test inter-hunk-context";

	reflog_check(repo, "HEAD", 9, "yoram.harmelin@gmail.com", exp_msg);
	reflog_check(repo, "refs/heads/master", 9, "yoram.harmelin@gmail.com", exp_msg);

	/* Branch not moving, no reflog entry */
	cl_git_pass(git_revparse_single(&target, repo, "HEAD^{commit}"));
	cl_git_pass(git_reset(repo, target, GIT_RESET_MIXED, NULL));
	reflog_check(repo, "HEAD", 9, "yoram.harmelin@gmail.com", exp_msg);
	reflog_check(repo, "refs/heads/master", 9, "yoram.harmelin@gmail.com", exp_msg);

	git_object_free(target);
	target = NULL;

	/* Moved branch, expect id in message */
	cl_git_pass(git_revparse_single(&target, repo, "HEAD~^{commit}"));
	git_str_clear(&buf);
	cl_git_pass(git_str_printf(&buf, "reset: moving to %s", git_oid_tostr_s(git_object_id(target))));
	cl_git_pass(git_reset(repo, target, GIT_RESET_MIXED, NULL));
	reflog_check(repo, "HEAD", 10, NULL, git_str_cstr(&buf));
	reflog_check(repo, "refs/heads/master", 10, NULL, git_str_cstr(&buf));
	git_str_dispose(&buf);

	/* Moved branch, expect revspec in message */
	exp_msg = "reset: moving to HEAD~^{commit}";
	cl_git_pass(git_annotated_commit_from_revspec(&annotated, repo, "HEAD~^{commit}"));
	cl_git_pass(git_reset_from_annotated(repo, annotated, GIT_RESET_MIXED, NULL));
	reflog_check(repo, "HEAD", 11, NULL, exp_msg);
	reflog_check(repo, "refs/heads/master", 11, NULL, exp_msg);
	git_annotated_commit_free(annotated);
}

static void stage_skip_worktree(
	const char *path, const git_oid *id, bool remove_file)
{
	git_index *index;
	git_index_entry entry;
	git_str full = GIT_STR_INIT;

	cl_git_pass(git_repository_index(&index, repo));
	if (id) {
		memcpy(&entry, git_index_get_bypath(index, path, 0),
			sizeof(entry));
		git_oid_cpy(&entry.id, id);
		cl_git_pass(git_index_add(index, &entry));
	}
	set_skip_worktree(index, path, true);
	cl_git_pass(git_index_write(index));
	git_index_free(index);

	if (remove_file) {
		cl_git_pass(git_str_joinpath(&full,
			git_repository_workdir(repo), path));
		cl_must_pass(p_unlink(full.ptr));
		git_str_dispose(&full);
	}
}

static void assert_reset_keeps_skip_worktree_bit(void)
{
	git_oid other;
	unsigned int status;

	/* one entry that matches the target, one that doesn't */
	cl_git_pass(git_blob_create_from_buffer(&other, repo, "other\n", 6));
	stage_skip_worktree("macro_bad", NULL, true);
	stage_skip_worktree("root_test1", &other, false);

	cl_git_pass(git_revparse_single(&target, repo, "HEAD"));
	cl_git_pass(git_reset(repo, target, GIT_RESET_MIXED, NULL));

	assert_repo_index_entry(repo, "macro_bad",
		"5819a185d77b03325aaf87cafc771db36f6ddca7",
		GIT_FILEMODE_BLOB, true);
	assert_repo_index_entry(repo, "root_test1",
		"45141a79a77842c59a63229403220a4e4be74e3d",
		GIT_FILEMODE_BLOB, true);

	cl_git_pass(git_status_file(&status, repo, "macro_bad"));
	cl_assert_equal_i(GIT_STATUS_CURRENT, status);
}

void test_reset_mixed__keeps_skip_worktree_bit(void)
{
	assert_reset_keeps_skip_worktree_bit();
}

void test_reset_mixed__index_v4_keeps_skip_worktree_bit(void)
{
	git_index *index;

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_set_version(index, 4));
	cl_git_pass(git_index_write(index));
	git_index_free(index);

	assert_reset_keeps_skip_worktree_bit();
}
