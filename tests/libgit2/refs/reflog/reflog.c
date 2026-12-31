#include "clar_libgit2.h"

#include "futils.h"
#include "git2/reflog.h"
#include "reflog.h"

static const char *new_ref = "refs/heads/test-reflog";
static const char *current_master_tip = "a65fedf39aefe402d3bb6e24df4d4f5fe4547750";
#define commit_msg "commit: bla bla"

static git_repository *g_repo;


/* helpers */
static void assert_signature(const git_signature *expected, const git_signature *actual)
{
	cl_assert(actual);
	cl_assert_equal_s(expected->name, actual->name);
	cl_assert_equal_s(expected->email, actual->email);
	cl_assert(expected->when.offset == actual->when.offset);
	cl_assert(expected->when.time == actual->when.time);
}


/* Fixture setup and teardown */
void test_refs_reflog_reflog__initialize(void)
{
	g_repo = cl_git_sandbox_init("testrepo.git");
}

void test_refs_reflog_reflog__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

static void assert_appends(const git_signature *committer, const git_oid *oid)
{
	git_repository *repo2;
	git_reference *lookedup_ref;
	git_reflog *reflog;
	const git_reflog_entry *entry;

	/* Reopen a new instance of the repository */
	cl_git_pass(git_repository_open(&repo2, "testrepo.git"));

	/* Lookup the previously created branch */
	cl_git_pass(git_reference_lookup(&lookedup_ref, repo2, new_ref));

	/* Read and parse the reflog for this branch */
	cl_git_pass(git_reflog_read(&reflog, repo2, new_ref));
	cl_assert_equal_i(3, (int)git_reflog_entrycount(reflog));

	/* The first one was the creation of the branch */
	entry = git_reflog_entry_byindex(reflog, 2);
	cl_assert(git_oid_streq(&entry->oid_old, GIT_OID_SHA1_HEXZERO) == 0);

	entry = git_reflog_entry_byindex(reflog, 1);
	assert_signature(committer, entry->committer);
	cl_assert(git_oid_cmp(oid, &entry->oid_old) == 0);
	cl_assert(git_oid_cmp(oid, &entry->oid_cur) == 0);
	cl_assert(entry->msg == NULL);

	entry = git_reflog_entry_byindex(reflog, 0);
	assert_signature(committer, entry->committer);
	cl_assert(git_oid_cmp(oid, &entry->oid_cur) == 0);
	cl_assert_equal_s(commit_msg, entry->msg);

	git_reflog_free(reflog);
	git_repository_free(repo2);

	git_reference_free(lookedup_ref);
}

void test_refs_reflog_reflog__append_then_read(void)
{
	/* write a reflog for a given reference and ensure it can be read back */
	git_reference *ref;
	git_oid oid;
	git_signature *committer;
	git_reflog *reflog;

	/* Create a new branch pointing at the HEAD */
	git_oid_from_string(&oid, current_master_tip, GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, new_ref, &oid, 0, NULL));
	git_reference_free(ref);

	cl_git_pass(git_signature_now(&committer, "foo", "foo@bar"));

	cl_git_pass(git_reflog_read(&reflog, g_repo, new_ref));
	cl_git_pass(git_reflog_append(reflog, &oid, committer, NULL));
	cl_git_pass(git_reflog_append(reflog, &oid, committer, commit_msg "\n"));
	cl_git_pass(git_reflog_write(reflog));

	assert_appends(committer, &oid);

	git_reflog_free(reflog);
	git_signature_free(committer);
}

void test_refs_reflog_reflog__renaming_the_reference_moves_the_reflog(void)
{
	git_reference *master, *new_master;
	git_str master_log_path = GIT_STR_INIT, moved_log_path = GIT_STR_INIT;

	git_str_joinpath(&master_log_path, git_repository_path(g_repo), GIT_REFLOG_DIR);
	git_str_puts(&moved_log_path, git_str_cstr(&master_log_path));
	git_str_joinpath(&master_log_path, git_str_cstr(&master_log_path), "refs/heads/master");
	git_str_joinpath(&moved_log_path, git_str_cstr(&moved_log_path), "refs/moved");

	if (cl_repo_has_ref_format(g_repo, "files")) {
		cl_assert_equal_i(true, git_fs_path_isfile(git_str_cstr(&master_log_path)));
		cl_assert_equal_i(false, git_fs_path_isfile(git_str_cstr(&moved_log_path)));
	}

	cl_git_pass(git_reference_lookup(&master, g_repo, "refs/heads/master"));
	cl_git_pass(git_reference_rename(&new_master, master, "refs/moved", 0, NULL));
	git_reference_free(master);

	if (cl_repo_has_ref_format(g_repo, "files")) {
		cl_assert_equal_i(false, git_fs_path_isfile(git_str_cstr(&master_log_path)));
		cl_assert_equal_i(true, git_fs_path_isfile(git_str_cstr(&moved_log_path)));
	}

	git_reference_free(new_master);
	git_str_dispose(&moved_log_path);
	git_str_dispose(&master_log_path);
}

void test_refs_reflog_reflog__deleting_the_reference_deletes_the_reflog(void)
{
	git_reference *master;
	git_str master_log_path = GIT_STR_INIT;

	git_str_joinpath(&master_log_path, git_repository_path(g_repo), GIT_REFLOG_DIR);
	git_str_joinpath(&master_log_path, git_str_cstr(&master_log_path), "refs/heads/master");

	if (cl_repo_has_ref_format(g_repo, "files"))
		cl_assert_equal_i(true, git_fs_path_isfile(git_str_cstr(&master_log_path)));

	cl_git_pass(git_reference_lookup(&master, g_repo, "refs/heads/master"));
	cl_git_pass(git_reference_delete(master));
	git_reference_free(master);

	if (cl_repo_has_ref_format(g_repo, "files"))
		cl_assert_equal_i(false, git_fs_path_isfile(git_str_cstr(&master_log_path)));
	git_str_dispose(&master_log_path);
}

void test_refs_reflog_reflog__removes_empty_reflog_dir(void)
{
	git_reference *ref;
	git_str log_path = GIT_STR_INIT;
	git_oid id;

	/* Create a new branch pointing at the HEAD */
	git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/heads/new-dir/new-head", &id, 0, NULL));

	git_str_joinpath(&log_path, git_repository_path(g_repo), GIT_REFLOG_DIR);
	git_str_joinpath(&log_path, git_str_cstr(&log_path), "refs/heads/new-dir/new-head");

	if (cl_repo_has_ref_format(g_repo, "files"))
		cl_assert_equal_i(true, git_fs_path_isfile(git_str_cstr(&log_path)));

	cl_git_pass(git_reference_delete(ref));
	git_reference_free(ref);

	/* new ref creation should succeed since new-dir is empty */
	git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/heads/new-dir", &id, 0, NULL));
	git_reference_free(ref);

	git_str_dispose(&log_path);
}

void test_refs_reflog_reflog__fails_gracefully_on_nonempty_reflog_dir(void)
{
	git_reference *ref;
	git_str log_path = GIT_STR_INIT;
	git_oid id;

	/* Create a new branch pointing at the HEAD */
	git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/heads/new-dir/new-head", &id, 0, NULL));
	git_reference_free(ref);

	git_str_joinpath(&log_path, git_repository_path(g_repo), GIT_REFLOG_DIR);
	git_str_joinpath(&log_path, git_str_cstr(&log_path), "refs/heads/new-dir/new-head");

	if (cl_repo_has_ref_format(g_repo, "files")) {
		cl_assert_equal_i(true, git_fs_path_isfile(git_str_cstr(&log_path)));

		/* delete the ref manually, leave the reflog */
		cl_must_pass(p_unlink("testrepo.git/refs/heads/new-dir/new-head"));
	}

	/* new ref creation should fail since new-dir contains reflogs still */
	git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1);
	cl_git_fail_with(GIT_EDIRECTORY, git_reference_create(&ref, g_repo, "refs/heads/new-dir", &id, 0, NULL));
	git_reference_free(ref);

	git_str_dispose(&log_path);
}

static void assert_has_reflog(bool expected_result, const char *name)
{
	cl_assert_equal_i(expected_result, git_reference_has_log(g_repo, name));
}

void test_refs_reflog_reflog__reference_has_reflog(void)
{
	assert_has_reflog(true, "HEAD");
	assert_has_reflog(true, "refs/heads/master");
	assert_has_reflog(false, "refs/heads/subtrees");
}

void test_refs_reflog_reflog__reading_the_reflog_from_a_reference_with_no_log_returns_an_empty_one(void)
{
	git_reflog *reflog;
	const char *refname = "refs/heads/subtrees";
	git_str subtrees_log_path = GIT_STR_INIT;

	git_str_join_n(&subtrees_log_path, '/', 3, git_repository_path(g_repo), GIT_REFLOG_DIR, refname);

	if (cl_repo_has_ref_format(g_repo, "files"))
		cl_assert_equal_i(false, git_fs_path_isfile(git_str_cstr(&subtrees_log_path)));

	cl_git_pass(git_reflog_read(&reflog, g_repo, refname));

	cl_assert_equal_i(0, (int)git_reflog_entrycount(reflog));

	git_reflog_free(reflog);
	git_str_dispose(&subtrees_log_path);
}

void test_refs_reflog_reflog__reading_a_reflog_with_invalid_format_succeeds(void)
{
	git_reflog *reflog;
	const char *refname = "refs/heads/newline";
	const char *refmessage =
		"Reflog*message with a newline and enough content after it to pass the GIT_REFLOG_SIZE_MIN check inside reflog_parse.";
	const git_reflog_entry *entry;
	git_reference *ref;
	git_oid id;
	git_str logpath = GIT_STR_INIT, logcontents = GIT_STR_INIT;
	char *star;

	if (!cl_repo_has_ref_format(g_repo, "files"))
		cl_skip();

	/* Create a new branch. */
	cl_git_pass(git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1));
	cl_git_pass(git_reference_create(&ref, g_repo, refname, &id, 1, refmessage));

	/*
	 * Corrupt the branch reflog by introducing a newline inside the reflog message.
	 * We do this by replacing '*' with '\n'
	 */
	cl_git_pass(git_str_join_n(&logpath, '/', 3, git_repository_path(g_repo), GIT_REFLOG_DIR, refname));
	cl_git_pass(git_futils_readbuffer(&logcontents, git_str_cstr(&logpath)));
	cl_assert((star = strchr(logcontents.ptr, '*')) != NULL);
	*star = '\n';
	cl_git_rewritefile(git_str_cstr(&logpath), git_str_cstr(&logcontents));

	/*
	 * Confirm that the file was rewritten successfully
	 * and now contains a '\n' in the expected location
	 */
	cl_git_pass(git_futils_readbuffer(&logcontents, git_str_cstr(&logpath)));
	cl_assert(strstr(git_str_cstr(&logcontents), "Reflog\nmessage") != NULL);

	cl_git_pass(git_reflog_read(&reflog, g_repo, refname));
	cl_assert(entry = git_reflog_entry_byindex(reflog, 0));
	cl_assert_equal_s(git_reflog_entry_message(entry), "Reflog");

	git_reference_free(ref);
	git_reflog_free(reflog);
	git_str_dispose(&logpath);
	git_str_dispose(&logcontents);
}

void test_refs_reflog_reflog__cannot_write_a_moved_reflog(void)
{
	git_reference *master, *new_master;
	git_str master_log_path = GIT_STR_INIT, moved_log_path = GIT_STR_INIT;
	git_reflog *reflog;

	if (!cl_repo_has_ref_format(g_repo, "files"))
		cl_skip();

	cl_git_pass(git_reference_lookup(&master, g_repo, "refs/heads/master"));
	cl_git_pass(git_reflog_read(&reflog, g_repo, "refs/heads/master"));

	cl_git_pass(git_reflog_write(reflog));

	cl_git_pass(git_reference_rename(&new_master, master, "refs/moved", 0, NULL));
	git_reference_free(master);

	cl_git_fail(git_reflog_write(reflog));

	git_reflog_free(reflog);
	git_reference_free(new_master);
	git_str_dispose(&moved_log_path);
	git_str_dispose(&master_log_path);
}

void test_refs_reflog_reflog__renaming_with_an_invalid_name_returns_EINVALIDSPEC(void)
{
	cl_assert_equal_i(GIT_EINVALIDSPEC,
			  git_reflog_rename(g_repo, "refs/heads/master", "refs/heads/Inv@{id"));
}

void test_refs_reflog_reflog__write_only_std_locations(void)
{
	git_reference *ref;
	git_oid id;

	git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1);

	cl_git_pass(git_reference_create(&ref, g_repo, "refs/heads/foo", &id, 1, NULL));
	git_reference_free(ref);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/tags/foo", &id, 1, NULL));
	git_reference_free(ref);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/notes/foo", &id, 1, NULL));
	git_reference_free(ref);

	assert_has_reflog(true, "refs/heads/foo");
	assert_has_reflog(false, "refs/tags/foo");
	assert_has_reflog(true, "refs/notes/foo");

}

void test_refs_reflog_reflog__write_when_explicitly_active(void)
{
	git_reference *ref;
	git_oid id;

	git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1);

	cl_git_pass(git_reference_ensure_log(g_repo, "refs/tags/foo"));

	cl_git_pass(git_reference_create(&ref, g_repo, "refs/tags/foo", &id, 1, NULL));
	git_reference_free(ref);
	assert_has_reflog(true, "refs/tags/foo");
}

void test_refs_reflog_reflog__append_to_HEAD_when_changing_current_branch(void)
{
	size_t nlogs, nlogs_after;
	git_reference *ref;
	git_reflog *log;
	git_oid id;

	cl_git_pass(git_reflog_read(&log, g_repo, "HEAD"));
	nlogs = git_reflog_entrycount(log);
	git_reflog_free(log);

	/* Move it back */
	git_oid_from_string(&id, "be3563ae3f795b2b4353bcce3a527ad0a4f7f644", GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/heads/master", &id, 1, NULL));
	git_reference_free(ref);

	cl_git_pass(git_reflog_read(&log, g_repo, "HEAD"));
	nlogs_after = git_reflog_entrycount(log);
	git_reflog_free(log);

	cl_assert_equal_i(nlogs_after, nlogs + 1);
}

void test_refs_reflog_reflog__do_not_append_when_no_update(void)
{
	size_t nlogs, nlogs_after;
	git_reference *ref, *ref2;
	git_reflog *log;

	cl_git_pass(git_reflog_read(&log, g_repo, "HEAD"));
	nlogs = git_reflog_entrycount(log);
	git_reflog_free(log);

	cl_git_pass(git_reference_lookup(&ref, g_repo, "refs/heads/master"));
	cl_git_pass(git_reference_create(&ref2, g_repo, "refs/heads/master",
					 git_reference_target(ref), 1, NULL));

	git_reference_free(ref);
	git_reference_free(ref2);

	cl_git_pass(git_reflog_read(&log, g_repo, "HEAD"));
	nlogs_after = git_reflog_entrycount(log);
	git_reflog_free(log);

	cl_assert_equal_i(nlogs_after, nlogs);
}

static void assert_no_reflog_update(void)
{
	size_t nlogs, nlogs_after;
	size_t nlogs_master, nlogs_master_after;
	git_reference *ref;
	git_reflog *log;
	git_oid id;

	cl_git_pass(git_reflog_read(&log, g_repo, "HEAD"));
	nlogs = git_reflog_entrycount(log);
	git_reflog_free(log);

	cl_git_pass(git_reflog_read(&log, g_repo, "refs/heads/master"));
	nlogs_master = git_reflog_entrycount(log);
	git_reflog_free(log);

	/* Move it back */
	git_oid_from_string(&id, "be3563ae3f795b2b4353bcce3a527ad0a4f7f644", GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/heads/master", &id, 1, NULL));
	git_reference_free(ref);

	cl_git_pass(git_reflog_read(&log, g_repo, "HEAD"));
	nlogs_after = git_reflog_entrycount(log);
	git_reflog_free(log);

	cl_assert_equal_i(nlogs_after, nlogs);

	cl_git_pass(git_reflog_read(&log, g_repo, "refs/heads/master"));
	nlogs_master_after = git_reflog_entrycount(log);
	git_reflog_free(log);

	cl_assert_equal_i(nlogs_after, nlogs);
	cl_assert_equal_i(nlogs_master_after, nlogs_master);

}

void test_refs_reflog_reflog__logallrefupdates_bare_set_false(void)
{
	git_config *config;

	cl_git_pass(git_repository_config(&config, g_repo));
	cl_git_pass(git_config_set_bool(config, "core.logallrefupdates", false));
	git_config_free(config);

	assert_no_reflog_update();
}

void test_refs_reflog_reflog__logallrefupdates_bare_set_always(void)
{
	git_config *config;
	git_reference *ref;
	git_reflog *log;
	git_oid id;

	cl_git_pass(git_repository_config(&config, g_repo));
	cl_git_pass(git_config_set_string(config, "core.logallrefupdates", "always"));
	git_config_free(config);

	git_oid_from_string(&id, "be3563ae3f795b2b4353bcce3a527ad0a4f7f644", GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/bork", &id, 1, "message"));

	cl_git_pass(git_reflog_read(&log, g_repo, "refs/bork"));
	cl_assert_equal_i(1, git_reflog_entrycount(log));
	cl_assert_equal_s("message", git_reflog_entry_byindex(log, 0)->msg);

	git_reflog_free(log);
	git_reference_free(ref);
}

void test_refs_reflog_reflog__logallrefupdates_bare_unset(void)
{
	git_config *config;

	cl_git_pass(git_repository_config(&config, g_repo));
	cl_git_pass(git_config_delete_entry(config, "core.logallrefupdates"));
	git_config_free(config);

	assert_no_reflog_update();
}

void test_refs_reflog_reflog__logallrefupdates_nonbare_set_false(void)
{
	git_config *config;

	cl_git_sandbox_cleanup();
	g_repo = cl_git_sandbox_init("testrepo");


	cl_git_pass(git_repository_config(&config, g_repo));
	cl_git_pass(git_config_set_bool(config, "core.logallrefupdates", false));
	git_config_free(config);

	assert_no_reflog_update();
}

static int count_stashes_cb(
	size_t index,
	const char *message,
	const git_oid *id,
	void *payload)
{
	size_t *count = payload;

	GIT_UNUSED(message);
	GIT_UNUSED(id);

	cl_assert_equal_sz(*count, index);
	(*count)++;
	return 0;
}

static void assert_stash_count(size_t expected)
{
	size_t count = 0;

	cl_git_pass(git_stash_foreach(g_repo, count_stashes_cb, &count));
	cl_assert_equal_sz(expected, count);
}

/* The stash is only in a reflog that isn't written unless it exists */
void test_refs_reflog_reflog__ensure_log_for_stash(void)
{
	git_signature *who;
	git_reflog *reflog;
	git_oid first, second;

	cl_git_sandbox_cleanup();
	g_repo = cl_git_sandbox_init("testrepo2");

	cl_assert_equal_i(0, git_reference_has_log(g_repo, "refs/stash"));
	cl_git_pass(git_reference_ensure_log(g_repo, "refs/stash"));
	cl_assert_equal_i(1, git_reference_has_log(g_repo, "refs/stash"));
	cl_git_pass(git_reference_ensure_log(g_repo, "refs/stash"));

	cl_git_pass(git_reflog_read(&reflog, g_repo, "refs/stash"));
	cl_assert_equal_i(0, git_reflog_entrycount(reflog));
	git_reflog_free(reflog);

	cl_git_pass(git_signature_new(&who, "foo", "foo@bar", 987654321, 0));

	cl_git_rewritefile("testrepo2/README", "first\n");
	cl_git_pass(git_stash_save(&first, g_repo, who, "first", 0));
	assert_stash_count(1);

	cl_git_rewritefile("testrepo2/README", "second\n");
	cl_git_pass(git_stash_save(&second, g_repo, who, "second", 0));
	assert_stash_count(2);

	cl_git_pass(git_reflog_read(&reflog, g_repo, "refs/stash"));
	cl_assert_equal_oid(&second,
		git_reflog_entry_id_new(git_reflog_entry_byindex(reflog, 0)));
	cl_assert_equal_oid(&first,
		git_reflog_entry_id_new(git_reflog_entry_byindex(reflog, 1)));
	cl_assert_equal_s("On master: second",
		git_reflog_entry_message(git_reflog_entry_byindex(reflog, 0)));
	git_reflog_free(reflog);

	git_signature_free(who);
}

/* Rewriting an old reflog must not affect the order of later updates */
void test_refs_reflog_reflog__rewrite_keeps_order_of_other_logs(void)
{
	const char *messages[] = { "one", "two", "three", "four", "five", "six" };
	git_reference *ref, *old;
	git_reflog *reflog;
	git_oid ids[2];
	size_t i;

	git_oid_from_string(&ids[0], current_master_tip, GIT_OID_SHA1);
	git_oid_from_string(&ids[1], "be3563ae3f795b2b4353bcce3a527ad0a4f7f644", GIT_OID_SHA1);

	cl_git_pass(git_reference_create(&old, g_repo, "refs/heads/old", &ids[0], 0, "old"));

	for (i = 0; i < ARRAY_SIZE(messages); i++) {
		if (i == ARRAY_SIZE(messages) - 1) {
			cl_git_pass(git_reflog_read(&reflog, g_repo, "refs/heads/old"));
			cl_git_pass(git_reflog_write(reflog));
			git_reflog_free(reflog);
		}

		cl_git_pass(git_reference_create(&ref, g_repo, "refs/heads/new", &ids[i % 2], 1, messages[i]));
		git_reference_free(ref);
	}

	cl_git_pass(git_reflog_read(&reflog, g_repo, "refs/heads/new"));
	cl_assert_equal_sz(ARRAY_SIZE(messages), git_reflog_entrycount(reflog));

	for (i = 0; i < ARRAY_SIZE(messages); i++)
		cl_assert_equal_s(messages[ARRAY_SIZE(messages) - 1 - i],
			git_reflog_entry_message(git_reflog_entry_byindex(reflog, i)));

	git_reflog_free(reflog);
	git_reference_free(old);
}

void test_refs_reflog_reflog__delete(void)
{
	const char *name = "refs/heads/new";
	git_reference *ref;
	git_reflog *reflog;
	git_oid first, second;

	git_oid_from_string(&first, current_master_tip, GIT_OID_SHA1);
	git_oid_from_string(&second, "be3563ae3f795b2b4353bcce3a527ad0a4f7f644", GIT_OID_SHA1);

	cl_git_pass(git_reference_create(&ref, g_repo, name, &first, 0, "one"));
	git_reference_free(ref);
	cl_git_pass(git_reference_create(&ref, g_repo, name, &second, 1, "two"));
	git_reference_free(ref);
	cl_assert_equal_i(1, git_reference_has_log(g_repo, name));

	cl_git_pass(git_reflog_delete(g_repo, name));
	cl_assert_equal_i(0, git_reference_has_log(g_repo, name));

	/* the reference and other reflogs are unaffected */
	cl_git_pass(git_reference_lookup(&ref, g_repo, name));
	cl_assert_equal_oid(&second, git_reference_target(ref));
	git_reference_free(ref);
	cl_assert_equal_i(1, git_reference_has_log(g_repo, "HEAD"));

	/* the reflog starts over with the next update */
	cl_git_pass(git_reference_create(&ref, g_repo, name, &first, 1, "three"));
	git_reference_free(ref);
	cl_git_pass(git_reflog_read(&reflog, g_repo, name));
	cl_assert_equal_sz(1, git_reflog_entrycount(reflog));
	cl_assert_equal_s("three", git_reflog_entry_message(git_reflog_entry_byindex(reflog, 0)));
	git_reflog_free(reflog);
}

void test_refs_reflog_reflog__delete_nonexistent(void)
{
	cl_assert_equal_i(0, git_reference_has_log(g_repo, "refs/heads/nonexistent"));
	cl_git_pass(git_reflog_delete(g_repo, "refs/heads/nonexistent"));
}

static void create_with_log(const char *name, const char *first, const char *second)
{
	git_reference *ref;
	git_oid id;

	git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, name, &id, 0, first));
	git_reference_free(ref);

	git_oid_from_string(&id, "be3563ae3f795b2b4353bcce3a527ad0a4f7f644", GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, name, &id, 1, second));
	git_reference_free(ref);
}

static void assert_log_messages(const char *name, const char *first, const char *second)
{
	git_reflog *reflog;

	cl_git_pass(git_reflog_read(&reflog, g_repo, name));
	cl_assert_equal_sz(2, git_reflog_entrycount(reflog));
	cl_assert_equal_s(second, git_reflog_entry_message(git_reflog_entry_byindex(reflog, 0)));
	cl_assert_equal_s(first, git_reflog_entry_message(git_reflog_entry_byindex(reflog, 1)));
	git_reflog_free(reflog);
}

void test_refs_reflog_reflog__rename(void)
{
	create_with_log("refs/heads/one", "one", "two");

	cl_git_pass(git_reflog_rename(g_repo, "refs/heads/one", "refs/heads/renamed"));
	cl_assert_equal_i(0, git_reference_has_log(g_repo, "refs/heads/one"));
	assert_log_messages("refs/heads/renamed", "one", "two");

	/* renaming to the same name changes nothing */
	cl_git_pass(git_reflog_rename(g_repo, "refs/heads/renamed", "refs/heads/renamed"));
	assert_log_messages("refs/heads/renamed", "one", "two");

	/* other references can still be updated */
	create_with_log("refs/heads/other", "three", "four");
	assert_log_messages("refs/heads/other", "three", "four");
}

void test_refs_reflog_reflog__rename_replaces_existing(void)
{
	create_with_log("refs/heads/one", "one", "two");
	create_with_log("refs/heads/two", "three", "four");

	cl_git_pass(git_reflog_rename(g_repo, "refs/heads/one", "refs/heads/two"));
	cl_assert_equal_i(0, git_reference_has_log(g_repo, "refs/heads/one"));
	assert_log_messages("refs/heads/two", "one", "two");
}

/* Updating the current branch logs to HEAD at the same time */
void test_refs_reflog_reflog__rename_replaces_simultaneous_entries(void)
{
	git_reference *head, *ref;
	git_reflog *reflog;
	git_oid id;

	cl_git_pass(git_reference_symbolic_create(&head, g_repo, "HEAD", "refs/heads/current", 1, NULL));
	git_reference_free(head);

	create_with_log("refs/heads/current", "one", "two");
	cl_git_pass(git_reflog_rename(g_repo, "HEAD", "refs/heads/backup"));

	git_oid_from_string(&id, current_master_tip, GIT_OID_SHA1);
	cl_git_pass(git_reference_create(&ref, g_repo, "refs/heads/current", &id, 1, "three"));
	git_reference_free(ref);

	/* HEAD only has "three", which has the same index as the branch's */
	cl_git_pass(git_reflog_rename(g_repo, "refs/heads/current", "HEAD"));
	cl_assert_equal_i(0, git_reference_has_log(g_repo, "refs/heads/current"));

	cl_git_pass(git_reflog_read(&reflog, g_repo, "HEAD"));
	cl_assert_equal_sz(3, git_reflog_entrycount(reflog));
	cl_assert_equal_s("three", git_reflog_entry_message(git_reflog_entry_byindex(reflog, 0)));
	cl_assert_equal_s("one", git_reflog_entry_message(git_reflog_entry_byindex(reflog, 2)));
	git_reflog_free(reflog);
}

void test_refs_reflog_reflog__rename_nonexistent(void)
{
	cl_git_fail_with(GIT_ENOTFOUND,
		git_reflog_rename(g_repo, "refs/heads/nonexistent", "refs/heads/renamed"));
	cl_assert_equal_i(0, git_reference_has_log(g_repo, "refs/heads/renamed"));

	/* the repository is not left locked */
	create_with_log("refs/heads/one", "one", "two");
}
