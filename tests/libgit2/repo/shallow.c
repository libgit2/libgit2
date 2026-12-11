#include "clar_libgit2.h"
#include "futils.h"

#include "git2/worktree.h"

static git_repository *g_repo;

void test_repo_shallow__initialize(void)
{
}

void test_repo_shallow__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

void test_repo_shallow__no_shallow_file(void)
{
	g_repo = cl_git_sandbox_init("testrepo.git");
	cl_assert_equal_i(0, git_repository_is_shallow(g_repo));
}

void test_repo_shallow__empty_shallow_file(void)
{
	g_repo = cl_git_sandbox_init("testrepo.git");
	cl_git_mkfile("testrepo.git/shallow", "");
	cl_assert_equal_i(0, git_repository_is_shallow(g_repo));
}

void test_repo_shallow__shallow_repo(void)
{
	g_repo = cl_git_sandbox_init("shallow.git");
	cl_assert_equal_i(1, git_repository_is_shallow(g_repo));
}

void test_repo_shallow__clears_errors(void)
{
	g_repo = cl_git_sandbox_init("testrepo.git");
	cl_assert_equal_i(0, git_repository_is_shallow(g_repo));
	cl_assert_equal_i(GIT_ERROR_NONE, git_error_last()->klass);
}

void test_repo_shallow__worktree_of_shallow_parent(void)
{
	git_worktree *wt;
	git_repository *wt_repo;
	git_str path = GIT_STR_INIT;

	g_repo = cl_git_sandbox_init("testrepo");

	/* any non-empty content marks the parent as shallow */
	cl_git_mkfile("testrepo/.git/shallow", "x");

	cl_git_pass(git_str_joinpath(&path, git_repository_workdir(g_repo), "../wt"));
	cl_git_pass(git_worktree_add(&wt, g_repo, "wt", path.ptr, NULL));
	cl_git_pass(git_repository_open_from_worktree(&wt_repo, wt));

	cl_assert_equal_i(1, git_repository_is_shallow(wt_repo));

	git_repository_free(wt_repo);
	git_worktree_free(wt);
	git_str_dispose(&path);
}

static size_t count_commits(git_repository *repo)
{
	git_revwalk *walk;
	git_oid oid;
	size_t count = 0;

	cl_git_pass(git_revwalk_new(&walk, repo));
	cl_git_pass(git_revwalk_push_head(walk));

	while (git_revwalk_next(&oid, walk) == 0)
		count++;

	git_revwalk_free(walk);
	return count;
}

void test_repo_shallow__follows_shallow_file_changes(void)
{
	git_oid head_id, parent_id;
	git_commit *head;
	git_str path = GIT_STR_INIT;
	char oid_str[GIT_OID_SHA1_HEXSIZE + 2];
	size_t full_count;

	g_repo = cl_git_sandbox_init("testrepo.git");

	/* the fixture ships a commit graph, which a revwalk prefers over the
	 * grafts; drop it so the walk reads the commits themselves
	 */
	p_unlink("testrepo.git/objects/info/commit-graph");

	full_count = count_commits(g_repo);
	cl_assert_(full_count > 1, "fixture must have more than one commit");

	cl_git_pass(git_reference_name_to_id(&head_id, g_repo, "HEAD"));
	cl_git_pass(git_commit_lookup(&head, g_repo, &head_id));
	cl_git_pass(git_oid_cpy(&parent_id, git_commit_parent_id(head, 0)));
	git_commit_free(head);

	git_oid_tostr(oid_str, sizeof(oid_str), &parent_id);
	git_str_puts(&path, oid_str);
	git_str_putc(&path, '\n');
	cl_git_mkfile("testrepo.git/shallow", path.ptr);

	/* a boundary that appears after the repository was opened */
	cl_assert_equal_i(1, git_repository_is_shallow(g_repo));
	/* the boundary removes everything below HEAD and its parent */
	cl_assert_equal_sz(2, count_commits(g_repo));

	/* and the same boundary going away again, on the same open handle */
	cl_git_mkfile("testrepo.git/shallow", "");

	cl_assert_equal_i(0, git_repository_is_shallow(g_repo));
	cl_assert_equal_sz(full_count, count_commits(g_repo));

	git_str_dispose(&path);
}
