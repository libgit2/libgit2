#include "clar_libgit2.h"
#include "refspec.h"
#include "remote.h"

static git_remote *g_remote;
static git_repository *g_repo_a, *g_repo_b;

void test_network_remote_defaultbranch__initialize(void)
{
	git_repository_init_options opts = GIT_REPOSITORY_INIT_OPTIONS_INIT;

	g_repo_a = cl_git_sandbox_init("testrepo.git");
	opts.flags = GIT_REPOSITORY_INIT_MKPATH | GIT_REPOSITORY_INIT_BARE;
	if (cl_repo_has_ref_format(g_repo_a, "reftable"))
		opts.refdb_type = GIT_REFDB_REFTABLE;
	cl_git_pass(git_repository_init_ext(&g_repo_b, "repo-b.git", &opts));
	cl_git_pass(git_remote_create(&g_remote, g_repo_b, "origin", git_repository_path(g_repo_a)));
}

void test_network_remote_defaultbranch__cleanup(void)
{
	git_remote_free(g_remote);
	git_repository_free(g_repo_b);

	cl_git_sandbox_cleanup();
	cl_fixture_cleanup("repo-b.git");
}

static void assert_remote_head(const char *name, const char *target)
{
	git_reference *head;

	cl_git_pass(git_reference_lookup(&head, g_repo_b, name));
	cl_assert_equal_i(GIT_REFERENCE_SYMBOLIC, git_reference_type(head));
	cl_assert_equal_s(target, git_reference_symbolic_target(head));
	git_reference_free(head);
}

void test_network_remote_defaultbranch__set_head_after_fetch(void)
{
	git_reference *head;

	cl_git_pass(git_repository_set_head(g_repo_a, "refs/heads/not-good"));
	cl_git_pass(git_remote_fetch(g_remote, NULL, NULL, NULL));
	cl_assert(!git_remote_connected(g_remote));
	cl_git_fail_with(GIT_ENOTFOUND,
		git_reference_lookup(&head, g_repo_b, "refs/remotes/origin/HEAD"));

	cl_git_pass(git_remote_set_head(g_remote, NULL));
	assert_remote_head("refs/remotes/origin/HEAD", "refs/remotes/origin/not-good");
	cl_assert(git_repository_head_unborn(g_repo_b));
	cl_assert_equal_i(0, git_reference_has_log(g_repo_b, "refs/remotes/origin/HEAD"));
}

void test_network_remote_defaultbranch__set_head_writes_reflog(void)
{
	git_reflog *log;
	const git_reflog_entry *entry;
	git_oid master, br2;

	cl_repo_set_bool(g_repo_b, "core.logallrefupdates", true);
	cl_git_pass(git_remote_fetch(g_remote, NULL, NULL, NULL));
	cl_git_pass(git_reference_name_to_id(&master, g_repo_b, "refs/remotes/origin/master"));
	cl_git_pass(git_reference_name_to_id(&br2, g_repo_b, "refs/remotes/origin/br2"));

	cl_git_pass(git_remote_set_head(g_remote, NULL));
	cl_git_pass(git_remote_set_head(g_remote, "br2"));
	cl_git_fail_with(GIT_ENOTFOUND, git_remote_set_head(g_remote, "missing"));

	cl_git_pass(git_reflog_read(&log, g_repo_b, "refs/remotes/origin/HEAD"));
	cl_assert_equal_i(2, git_reflog_entrycount(log));

	entry = git_reflog_entry_byindex(log, 1);
	cl_assert_equal_s("remote set-head", git_reflog_entry_message(entry));
	cl_assert(git_oid_is_zero(git_reflog_entry_id_old(entry)));
	cl_assert_equal_oid(&master, git_reflog_entry_id_new(entry));

	entry = git_reflog_entry_byindex(log, 0);
	cl_assert_equal_s("remote set-head", git_reflog_entry_message(entry));
	cl_assert_equal_oid(&master, git_reflog_entry_id_old(entry));
	cl_assert_equal_oid(&br2, git_reflog_entry_id_new(entry));
	git_reflog_free(log);
}

void test_network_remote_defaultbranch__set_head_offline(void)
{
	git_remote *offline;

	cl_git_pass(git_remote_fetch(g_remote, NULL, NULL, NULL));
	cl_git_pass(git_remote_lookup(&offline, g_repo_b, "origin"));
	cl_git_fail(git_remote_set_head(offline, NULL));

	cl_git_pass(git_remote_set_head(offline, "master"));
	assert_remote_head("refs/remotes/origin/HEAD", "refs/remotes/origin/master");
	cl_git_pass(git_remote_set_head(offline, "not-good"));
	assert_remote_head("refs/remotes/origin/HEAD", "refs/remotes/origin/not-good");
	git_remote_free(offline);
}

void test_network_remote_defaultbranch__set_head_preserves_previous_target(void)
{
	cl_git_pass(git_remote_fetch(g_remote, NULL, NULL, NULL));
	cl_git_pass(git_remote_set_head(g_remote, "master"));
	cl_git_fail_with(GIT_ENOTFOUND, git_remote_set_head(g_remote, "missing"));
	cl_git_fail_with(GIT_EINVALIDSPEC, git_remote_set_head(g_remote, "bad..name"));
	cl_git_fail_with(GIT_EINVALIDSPEC, git_remote_set_head(g_remote, "HEAD"));
	assert_remote_head("refs/remotes/origin/HEAD", "refs/remotes/origin/master");
}

void test_network_remote_defaultbranch__set_head_needs_local_target(void)
{
	git_reference *head;

	cl_git_pass(git_remote_connect(g_remote, GIT_DIRECTION_FETCH, NULL, NULL, NULL));
	cl_git_fail_with(GIT_ENOTFOUND, git_remote_set_head(g_remote, NULL));
	cl_assert(git_remote_connected(g_remote));
	cl_git_fail_with(GIT_ENOTFOUND,
		git_reference_lookup(&head, g_repo_b, "refs/remotes/origin/HEAD"));
}

void test_network_remote_defaultbranch__set_head_uses_fetch_mapping(void)
{
	git_remote *remote;

	cl_git_pass(git_remote_create_with_fetchspec(&remote, g_repo_b, "other",
		git_repository_path(g_repo_a), "+refs/heads/master:refs/remotes/other/main"));
	cl_git_pass(git_remote_fetch(remote, NULL, NULL, NULL));
	cl_git_pass(git_remote_set_head(remote, NULL));
	cl_git_fail_with(GIT_EINVALIDSPEC, git_remote_set_head(remote, "not-good"));
	assert_remote_head("refs/remotes/other/HEAD", "refs/remotes/other/main");
	git_remote_free(remote);
}

void test_network_remote_defaultbranch__set_head_needs_named_remote(void)
{
	git_remote *remote;

	cl_git_pass(git_remote_create_anonymous(&remote, g_repo_b,
		git_repository_path(g_repo_a)));
	cl_git_fail_with(GIT_EINVALID, git_remote_set_head(remote, "master"));
	git_remote_free(remote);
}

void test_network_remote_defaultbranch__set_head_needs_fetch_destination(void)
{
	git_remote *remote;

	cl_git_pass(git_remote_create_with_fetchspec(&remote, g_repo_b, "other",
		git_repository_path(g_repo_a), "refs/heads/master"));
	cl_git_fail_with(GIT_EINVALIDSPEC, git_remote_set_head(remote, "master"));
	git_remote_free(remote);
}

void test_network_remote_defaultbranch__set_head_rejects_symbolic_target(void)
{
	git_reference *link;

	cl_git_pass(git_remote_fetch(g_remote, NULL, NULL, NULL));
	cl_git_pass(git_remote_set_head(g_remote, "master"));
	cl_git_pass(git_reference_symbolic_create(&link, g_repo_b,
		"refs/remotes/origin/link", "refs/remotes/origin/HEAD", false, NULL));
	git_reference_free(link);

	cl_git_fail_with(GIT_EINVALIDSPEC, git_remote_set_head(g_remote, "link"));
	assert_remote_head("refs/remotes/origin/HEAD", "refs/remotes/origin/master");
}

void test_network_remote_defaultbranch__set_head_rejects_self_reference(void)
{
	git_remote *remote;

	cl_git_pass(git_remote_create_with_fetchspec(&remote, g_repo_b, "other",
		git_repository_path(g_repo_a), "+refs/heads/master:refs/remotes/other/HEAD"));
	cl_git_pass(git_remote_fetch(remote, NULL, NULL, NULL));
	cl_git_fail_with(GIT_EINVALIDSPEC, git_remote_set_head(remote, "master"));
	git_remote_free(remote);
}

static void assert_default_branch(const char *should)
{
	git_buf name = GIT_BUF_INIT;

	cl_git_pass(git_remote_connect(g_remote, GIT_DIRECTION_FETCH, NULL, NULL, NULL));
	cl_git_pass(git_remote_default_branch(&name, g_remote));
	cl_assert_equal_s(should, name.ptr);
	git_buf_dispose(&name);
}

void test_network_remote_defaultbranch__master(void)
{
	assert_default_branch("refs/heads/master");
}

void test_network_remote_defaultbranch__master_does_not_win(void)
{
	cl_git_pass(git_repository_set_head(g_repo_a, "refs/heads/not-good"));
	assert_default_branch("refs/heads/not-good");
}

void test_network_remote_defaultbranch__master_on_detached(void)
{
	cl_git_pass(git_repository_detach_head(g_repo_a));
	assert_default_branch("refs/heads/master");
}

void test_network_remote_defaultbranch__no_default_branch(void)
{
	git_remote *remote_b;
	const git_remote_head **heads;
	size_t len;
	git_buf buf = GIT_BUF_INIT;

	cl_git_pass(git_remote_create(&remote_b, g_repo_b, "self", git_repository_path(g_repo_b)));
	cl_git_pass(git_remote_connect(remote_b, GIT_DIRECTION_FETCH, NULL, NULL, NULL));
	cl_git_pass(git_remote_ls(&heads, &len, remote_b));
	cl_assert_equal_i(0, len);

	cl_git_fail_with(GIT_ENOTFOUND, git_remote_default_branch(&buf, remote_b));
	cl_git_fail_with(GIT_ENOTFOUND, git_remote_set_head(remote_b, NULL));

	git_remote_free(remote_b);
}

void test_network_remote_defaultbranch__detached_sharing_nonbranch_id(void)
{
	git_oid id, id_cloned;
	git_reference *ref;
	git_buf buf = GIT_BUF_INIT;
	git_repository *cloned_repo;

	cl_git_pass(git_reference_name_to_id(&id, g_repo_a, "HEAD"));
	cl_git_pass(git_repository_detach_head(g_repo_a));
	cl_git_pass(git_reference_remove(g_repo_a, "refs/heads/master"));
	cl_git_pass(git_reference_remove(g_repo_a, "refs/heads/not-good"));
	cl_git_pass(git_reference_create(&ref, g_repo_a, "refs/foo/bar", &id, 1, NULL));
	git_reference_free(ref);

	cl_git_pass(git_remote_connect(g_remote, GIT_DIRECTION_FETCH, NULL, NULL, NULL));
	cl_git_fail_with(GIT_ENOTFOUND, git_remote_default_branch(&buf, g_remote));

	cl_git_pass(git_clone(&cloned_repo, git_repository_path(g_repo_a), "./local-detached", NULL));

	cl_assert(git_repository_head_detached(cloned_repo));
	cl_git_pass(git_reference_name_to_id(&id_cloned, g_repo_a, "HEAD"));
	cl_assert(git_oid_equal(&id, &id_cloned));

	git_repository_free(cloned_repo);
}

void test_network_remote_defaultbranch__unborn_HEAD_with_branches(void)
{
	git_reference *ref;
	git_repository *cloned_repo;

	cl_git_pass(git_reference_symbolic_create(&ref, g_repo_a, "HEAD", "refs/heads/i-dont-exist", 1, NULL));
	git_reference_free(ref);

	cl_git_pass(git_clone(&cloned_repo, git_repository_path(g_repo_a), "./semi-empty", NULL));

	cl_assert(git_repository_head_unborn(cloned_repo));

	git_repository_free(cloned_repo);
}
