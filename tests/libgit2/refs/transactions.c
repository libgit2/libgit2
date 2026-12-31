#include "clar_libgit2.h"
#include "git2/transaction.h"

static git_repository *g_repo;
static git_transaction *g_tx;

void test_refs_transactions__initialize(void)
{
   g_repo = cl_git_sandbox_init("testrepo");
   cl_git_pass(git_transaction_new(&g_tx, g_repo));
}

void test_refs_transactions__cleanup(void)
{
	git_transaction_free(g_tx);
	cl_git_sandbox_cleanup();
}

void test_refs_transactions__single_ref_oid(void)
{
	git_reference *ref;
	git_oid id;

	git_oid_from_string(&id, "a65fedf39aefe402d3bb6e24df4d4f5fe4547750", GIT_OID_SHA1);

	cl_git_pass(git_transaction_lock_ref(g_tx, "refs/heads/master"));
	cl_git_pass(git_transaction_set_target(g_tx, "refs/heads/master", &id, NULL, NULL));
	cl_git_pass(git_transaction_commit(g_tx));

	cl_git_pass(git_reference_lookup(&ref, g_repo, "refs/heads/master"));

	cl_assert(!git_oid_cmp(&id, git_reference_target(ref)));
	git_reference_free(ref);
}

void test_refs_transactions__single_ref_symbolic(void)
{
	git_reference *ref;

	cl_git_pass(git_transaction_lock_ref(g_tx, "HEAD"));
	cl_git_pass(git_transaction_set_symbolic_target(g_tx, "HEAD", "refs/heads/foo", NULL, NULL));
	cl_git_pass(git_transaction_commit(g_tx));

	cl_git_pass(git_reference_lookup(&ref, g_repo, "HEAD"));

	cl_assert_equal_s("refs/heads/foo", git_reference_symbolic_target(ref));
	git_reference_free(ref);
}

void test_refs_transactions__single_ref_mix_types(void)
{
	git_reference *ref;
	git_oid id;

	git_oid_from_string(&id, "a65fedf39aefe402d3bb6e24df4d4f5fe4547750", GIT_OID_SHA1);

	cl_git_pass(git_transaction_lock_ref(g_tx, "refs/heads/master"));
	cl_git_pass(git_transaction_lock_ref(g_tx, "HEAD"));
	cl_git_pass(git_transaction_set_symbolic_target(g_tx, "refs/heads/master", "refs/heads/foo", NULL, NULL));
	cl_git_pass(git_transaction_set_target(g_tx, "HEAD", &id, NULL, NULL));
	cl_git_pass(git_transaction_commit(g_tx));

	cl_git_pass(git_reference_lookup(&ref, g_repo, "refs/heads/master"));
	cl_assert_equal_s("refs/heads/foo", git_reference_symbolic_target(ref));
	git_reference_free(ref);

	cl_git_pass(git_reference_lookup(&ref, g_repo, "HEAD"));
	cl_assert(!git_oid_cmp(&id, git_reference_target(ref)));
	git_reference_free(ref);
}

void test_refs_transactions__single_ref_delete(void)
{
	git_reference *ref;

	cl_git_pass(git_transaction_lock_ref(g_tx, "refs/heads/master"));
	cl_git_pass(git_transaction_remove(g_tx, "refs/heads/master"));
	cl_git_pass(git_transaction_commit(g_tx));

	cl_git_fail_with(GIT_ENOTFOUND, git_reference_lookup(&ref, g_repo, "refs/heads/master"));
}

void test_refs_transactions__single_create(void)
{
	git_reference *ref;
	const char *name = "refs/heads/new-branch";
	git_oid id;

	cl_git_fail_with(GIT_ENOTFOUND, git_reference_lookup(&ref, g_repo, name));

	cl_git_pass(git_transaction_lock_ref(g_tx, name));

	git_oid_from_string(&id, "a65fedf39aefe402d3bb6e24df4d4f5fe4547750", GIT_OID_SHA1);
	cl_git_pass(git_transaction_set_target(g_tx, name, &id, NULL, NULL));
	cl_git_pass(git_transaction_commit(g_tx));

	cl_git_pass(git_reference_lookup(&ref, g_repo, name));
	cl_assert(!git_oid_cmp(&id, git_reference_target(ref)));
	git_reference_free(ref);
}

void test_refs_transactions__unlocked_set(void)
{
	git_oid id;

	cl_git_pass(git_transaction_lock_ref(g_tx, "refs/heads/master"));
	git_oid_from_string(&id, "a65fedf39aefe402d3bb6e24df4d4f5fe4547750", GIT_OID_SHA1);
	cl_git_fail_with(GIT_ENOTFOUND, git_transaction_set_target(g_tx, "refs/heads/foo", &id, NULL, NULL));
	cl_git_pass(git_transaction_commit(g_tx));
}

void test_refs_transactions__error_on_locking_locked_ref(void)
{
	git_oid id;
	git_transaction *g_tx_with_lock;
	git_repository *g_repo_with_locking_tx;
	const char *g_repo_path = git_repository_path(g_repo);
	
	/* prepare a separate transaction in another instance of testrepo and lock master */
	cl_git_pass(git_repository_open(&g_repo_with_locking_tx, g_repo_path));
	cl_git_pass(git_transaction_new(&g_tx_with_lock, g_repo_with_locking_tx));
	cl_git_pass(git_transaction_lock_ref(g_tx_with_lock, "refs/heads/master"));

	/* lock reference for set_target */
	cl_git_pass(git_oid_from_string(&id, "a65fedf39aefe402d3bb6e24df4d4f5fe4547750", GIT_OID_SHA1));
	cl_git_fail_with(GIT_ELOCKED, git_transaction_lock_ref(g_tx, "refs/heads/master"));
	cl_git_fail_with(GIT_ENOTFOUND, git_transaction_set_target(g_tx, "refs/heads/master", &id, NULL, NULL));

	git_transaction_free(g_tx_with_lock);
	git_repository_free(g_repo_with_locking_tx);
}

void test_refs_transactions__commit_unlocks_unmodified_ref(void)
{
	git_transaction *second_tx;

	cl_git_pass(git_transaction_new(&second_tx, g_repo));
	cl_git_pass(git_transaction_lock_ref(second_tx, "refs/heads/master"));
	cl_git_pass(git_transaction_commit(second_tx));

	/* a transaction must now be able to get the lock */
	cl_git_pass(git_transaction_lock_ref(g_tx, "refs/heads/master"));

	git_transaction_free(second_tx);
}

void test_refs_transactions__free_unlocks_unmodified_ref(void)
{
	git_transaction *second_tx;

	cl_git_pass(git_transaction_new(&second_tx, g_repo));
	cl_git_pass(git_transaction_lock_ref(second_tx, "refs/heads/master"));
	git_transaction_free(second_tx);

	/* a transaction must now be able to get the lock */
	cl_git_pass(git_transaction_lock_ref(g_tx, "refs/heads/master"));
}

void test_refs_transactions__error_on_locking_twice(void)
{
	cl_git_pass(git_transaction_lock_ref(g_tx, "refs/heads/master"));
	cl_git_fail_with(GIT_ELOCKED, git_transaction_lock_ref(g_tx, "refs/heads/master"));

	/* other references can still be locked */
	cl_git_pass(git_transaction_lock_ref(g_tx, "HEAD"));
	cl_git_pass(git_transaction_commit(g_tx));
}

void test_refs_transactions__free_discards_changes(void)
{
	git_transaction *tx;
	git_reference *ref;
	git_oid id;

	git_oid_from_string(&id, "a65fedf39aefe402d3bb6e24df4d4f5fe4547750", GIT_OID_SHA1);

	cl_git_pass(git_transaction_new(&tx, g_repo));
	cl_git_pass(git_transaction_lock_ref(tx, "refs/heads/new-branch"));
	cl_git_pass(git_transaction_set_target(tx, "refs/heads/new-branch", &id, NULL, NULL));
	git_transaction_free(tx);

	cl_git_fail_with(GIT_ENOTFOUND, git_reference_lookup(&ref, g_repo, "refs/heads/new-branch"));
}

void test_refs_transactions__set_reflog_and_target(void)
{
	const char *name = "refs/heads/master";
	git_reference *ref;
	git_reflog *reflog;
	git_signature *sig;
	git_oid first, second;

	git_oid_from_string(&first, "a65fedf39aefe402d3bb6e24df4d4f5fe4547750", GIT_OID_SHA1);
	git_oid_from_string(&second, "be3563ae3f795b2b4353bcce3a527ad0a4f7f644", GIT_OID_SHA1);
	cl_git_pass(git_signature_new(&sig, "foo", "foo@bar", 987654321, 0));

	cl_git_pass(git_reflog_read(&reflog, g_repo, name));
	while (git_reflog_entrycount(reflog))
		cl_git_pass(git_reflog_drop(reflog, 0, 0));
	cl_git_pass(git_reflog_append(reflog, &first, sig, "first"));
	cl_git_pass(git_reflog_append(reflog, &second, sig, "second"));

	cl_git_pass(git_transaction_lock_ref(g_tx, name));
	cl_git_pass(git_transaction_set_reflog(g_tx, name, reflog));
	cl_git_pass(git_transaction_set_target(g_tx, name, &second, sig, "not logged"));
	cl_git_pass(git_transaction_commit(g_tx));
	git_reflog_free(reflog);

	cl_git_pass(git_reference_lookup(&ref, g_repo, name));
	cl_assert_equal_oid(&second, git_reference_target(ref));
	git_reference_free(ref);

	cl_git_pass(git_reflog_read(&reflog, g_repo, name));
	cl_assert_equal_sz(2, git_reflog_entrycount(reflog));
	cl_assert_equal_s("second", git_reflog_entry_message(git_reflog_entry_byindex(reflog, 0)));
	cl_assert_equal_s("first", git_reflog_entry_message(git_reflog_entry_byindex(reflog, 1)));

	cl_git_pass(git_transaction_lock_ref(g_tx, name));
	cl_git_pass(git_transaction_set_reflog(g_tx, name, reflog));
	cl_git_pass(git_transaction_remove(g_tx, name));
	cl_git_pass(git_transaction_commit(g_tx));
	git_reflog_free(reflog);

	cl_git_fail_with(GIT_ENOTFOUND, git_reference_lookup(&ref, g_repo, name));

	/*
	 * Reftables remove the reflog with the reference, even when it was
	 * just set. The files backend keeps it when using a transaction.
	 */
	if (cl_repo_has_ref_format(g_repo, "reftable"))
		cl_assert_equal_i(0, git_reference_has_log(g_repo, name));

	git_signature_free(sig);
}
