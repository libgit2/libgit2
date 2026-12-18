#include "clar_libgit2.h"
#include "worktree_helpers.h"

#include "reflog.h"
#include "fs_path.h"
#include "repository.h"

#define COMMON_REPO "testrepo"
#define WORKTREE_REPO "testrepo-worktree"

#define REFLOG "refs/heads/testrepo-worktree"
#define REFLOG_MESSAGE "reflog message"

static worktree_fixture fixture =
	WORKTREE_FIXTURE_INIT(COMMON_REPO, WORKTREE_REPO);

void test_worktree_reflog__initialize(void)
{
	setup_fixture_worktree(&fixture);
}

void test_worktree_reflog__cleanup(void)
{
	cleanup_fixture_worktree(&fixture);
}

void test_worktree_reflog__read_worktree_HEAD(void)
{
	git_reflog *reflog;
	const git_reflog_entry *entry;

	cl_git_pass(git_reflog_read(&reflog, fixture.worktree, "HEAD"));
	cl_assert_equal_i(1, git_reflog_entrycount(reflog));

	entry = git_reflog_entry_byindex(reflog, 0);
	cl_assert(entry != NULL);
	cl_assert_equal_s("checkout: moving from 099fabac3a9ea935598528c27f866e34089c2eff to testrepo-worktree", git_reflog_entry_message(entry));

	git_reflog_free(reflog);
}

void test_worktree_reflog__read_parent_HEAD(void)
{
	git_reflog *reflog;

	cl_git_pass(git_reflog_read(&reflog, fixture.repo, "HEAD"));
	/* there is no logs/HEAD in the parent repo */
	cl_assert_equal_i(0, git_reflog_entrycount(reflog));

	git_reflog_free(reflog);
}

void test_worktree_reflog__read(void)
{
	git_reflog *reflog;
	const git_reflog_entry *entry;

	cl_git_pass(git_reflog_read(&reflog, fixture.worktree, REFLOG));
	cl_assert_equal_i(git_reflog_entrycount(reflog), 1);

	entry = git_reflog_entry_byindex(reflog, 0);
	cl_assert(entry != NULL);
	cl_assert_equal_s(git_reflog_entry_message(entry), "branch: Created from HEAD");

	git_reflog_free(reflog);
}

void test_worktree_reflog__append_then_read(void)
{
	git_reflog *reflog, *parent_reflog;
	const git_reflog_entry *entry;
	git_reference *head;
	git_signature *sig;
	const git_oid *oid;

	cl_git_pass(git_repository_head(&head, fixture.worktree));
	cl_assert((oid = git_reference_target(head)) != NULL);
	cl_git_pass(git_signature_now(&sig, "foo", "foo@bar"));

	cl_git_pass(git_reflog_read(&reflog, fixture.worktree, REFLOG));
	cl_git_pass(git_reflog_append(reflog, oid, sig, REFLOG_MESSAGE));
	git_reflog_write(reflog);

	cl_git_pass(git_reflog_read(&parent_reflog, fixture.repo, REFLOG));
	entry = git_reflog_entry_byindex(parent_reflog, 0);
	cl_assert(git_oid_cmp(oid, &entry->oid_old) == 0);
	cl_assert(git_oid_cmp(oid, &entry->oid_cur) == 0);

	git_reference_free(head);
	git_signature_free(sig);
	git_reflog_free(reflog);
	git_reflog_free(parent_reflog);
}

#define WORKTREE_REFLOG "refs/worktree/testref"

static void create_logged_worktree_ref(git_repository *repo)
{
	git_reference *head, *ref;
	git_config *config;

	cl_git_pass(git_repository_config(&config, repo));
	cl_git_pass(git_config_set_string(config, "core.logallrefupdates", "always"));
	git_repository__configmap_lookup_cache_clear(repo);

	cl_git_pass(git_repository_head(&head, repo));
	cl_git_pass(git_reference_create(&ref, repo, WORKTREE_REFLOG,
		git_reference_target(head), 0, REFLOG_MESSAGE));

	git_reference_free(ref);
	git_reference_free(head);
	git_config_free(config);
}

void test_worktree_reflog__per_worktree_ref_uses_gitdir(void)
{
	git_str worktree_path = GIT_STR_INIT, common_path = GIT_STR_INIT;

	if (!cl_repo_has_ref_format(fixture.worktree, "files"))
		cl_skip();

	create_logged_worktree_ref(fixture.worktree);

	cl_git_pass(git_str_joinpath(&worktree_path,
		git_repository_path(fixture.worktree), "logs/" WORKTREE_REFLOG));
	cl_git_pass(git_str_joinpath(&common_path,
		git_repository_commondir(fixture.worktree), "logs/" WORKTREE_REFLOG));

	cl_assert(git_fs_path_isfile(worktree_path.ptr));
	cl_assert(!git_fs_path_exists(common_path.ptr));

	git_str_dispose(&worktree_path);
	git_str_dispose(&common_path);
}

void test_worktree_reflog__per_worktree_ref_is_hidden_in_parent(void)
{
	git_reflog *reflog, *parent_reflog;
	const git_reflog_entry *entry;

	create_logged_worktree_ref(fixture.worktree);

	cl_git_pass(git_reflog_read(&reflog, fixture.worktree, WORKTREE_REFLOG));
	cl_assert_equal_i(1, git_reflog_entrycount(reflog));

	entry = git_reflog_entry_byindex(reflog, 0);
	cl_assert(entry != NULL);
	cl_assert_equal_s(REFLOG_MESSAGE, git_reflog_entry_message(entry));

	cl_git_pass(git_reflog_read(&parent_reflog, fixture.repo, WORKTREE_REFLOG));
	cl_assert_equal_i(0, git_reflog_entrycount(parent_reflog));

	git_reflog_free(reflog);
	git_reflog_free(parent_reflog);
}

void test_worktree_reflog__delete_per_worktree_ref_removes_log(void)
{
	git_str worktree_path = GIT_STR_INIT;

	if (!cl_repo_has_ref_format(fixture.worktree, "files"))
		cl_skip();

	create_logged_worktree_ref(fixture.worktree);

	cl_git_pass(git_str_joinpath(&worktree_path,
		git_repository_path(fixture.worktree), "logs/" WORKTREE_REFLOG));
	cl_assert(git_fs_path_isfile(worktree_path.ptr));

	cl_git_pass(git_reference_remove(fixture.worktree, WORKTREE_REFLOG));
	cl_assert(!git_fs_path_exists(worktree_path.ptr));

	git_str_dispose(&worktree_path);
}
