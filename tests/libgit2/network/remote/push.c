#include "clar_libgit2.h"
#include "git2/sys/commit.h"
#include "oid.h"

static git_remote *_remote;
static git_repository *_repo, *_dummy;

void test_network_remote_push__initialize(void)
{
	cl_fixture_sandbox("testrepo.git");
	git_repository_open(&_repo, "testrepo.git");

	/* We need a repository to have a remote */
	cl_git_pass(git_repository_init(&_dummy, "dummy.git", true));
	cl_git_pass(git_remote_create(&_remote, _dummy, "origin", cl_git_path_url("testrepo.git")));
}

void test_network_remote_push__cleanup(void)
{
	git_remote_free(_remote);
	_remote = NULL;

	git_repository_free(_repo);
	_repo = NULL;

	git_repository_free(_dummy);
	_dummy = NULL;

	cl_fixture_cleanup("testrepo.git");
	cl_fixture_cleanup("dummy.git");
}

static int negotiation_cb(const git_push_update **updates, size_t len, void *payload)
{
	const git_push_update *expected = payload;

	cl_assert_equal_i(1, len);
	cl_assert_equal_s(expected->src_refname, updates[0]->src_refname);
	cl_assert_equal_s(expected->dst_refname, updates[0]->dst_refname);
	cl_assert_equal_oid(&expected->src, &updates[0]->src);
	cl_assert_equal_oid(&expected->dst, &updates[0]->dst);

	return 0;
}

void test_network_remote_push__delete_notification(void)
{
	git_push_options opts = GIT_PUSH_OPTIONS_INIT;
	git_reference *ref;
	git_push_update expected;
	char *refspec = ":refs/heads/master";
	const git_strarray refspecs = {
		&refspec,
		1,
	};

	cl_git_pass(git_reference_lookup(&ref, _repo, "refs/heads/master"));

	expected.src_refname = "";
	expected.dst_refname = "refs/heads/master";
	git_oid_clear(&expected.dst, GIT_OID_SHA1);
	git_oid_cpy(&expected.src, git_reference_target(ref));

	opts.callbacks.push_negotiation = negotiation_cb;
	opts.callbacks.payload = &expected;
	cl_git_pass(git_remote_push(_remote, &refspecs, &opts));

	git_reference_free(ref);
	cl_git_fail_with(GIT_ENOTFOUND, git_reference_lookup(&ref, _repo, "refs/heads/master"));

}

static void create_dummy_commit(git_reference **out, git_repository *repo)
{
	git_index *index;
	git_oid tree_id, commit_id;
	git_signature *sig;

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_write_tree(&tree_id, index));
	git_index_free(index);

	cl_git_pass(git_signature_now(&sig, "Pusher Joe", "pjoe"));
	cl_git_pass(git_commit_create_from_ids(&commit_id, repo, NULL, sig, sig,
					       NULL, "Empty tree\n", &tree_id, 0, NULL));
	cl_git_pass(git_reference_create(out, repo, "refs/heads/empty-tree", &commit_id, true, "commit yo"));
	git_signature_free(sig);
}

void test_network_remote_push__create_notification(void)
{
	git_push_options opts = GIT_PUSH_OPTIONS_INIT;
	git_reference *ref;
	git_push_update expected;
	char *refspec = "refs/heads/empty-tree";
	const git_strarray refspecs = {
		&refspec,
		1,
	};

	create_dummy_commit(&ref, _dummy);

	expected.src_refname = "refs/heads/empty-tree";
	expected.dst_refname = "refs/heads/empty-tree";
	git_oid_cpy(&expected.dst, git_reference_target(ref));
	git_oid_clear(&expected.src, GIT_OID_SHA1);

	opts.callbacks.push_negotiation = negotiation_cb;
	opts.callbacks.payload = &expected;
	cl_git_pass(git_remote_push(_remote, &refspecs, &opts));

	git_reference_free(ref);
	cl_git_pass(git_reference_lookup(&ref, _repo, "refs/heads/empty-tree"));
	git_reference_free(ref);
}

struct push_counts {
	size_t negotiated;
	size_t reported;
	size_t rejected;
};

static int count_negotiation_cb(const git_push_update **updates, size_t len, void *payload)
{
	struct push_counts *counts = payload;
	size_t i;

	/* refs/heads/master is up to date in these tests */
	for (i = 0; i < len; i++)
		cl_assert(strcmp(updates[i]->dst_refname, "refs/heads/master") != 0);

	counts->negotiated += len;
	return 0;
}

static int count_update_reference_cb(const char *refname, const char *status, void *payload)
{
	struct push_counts *counts = payload;

	GIT_UNUSED(refname);

	counts->reported++;
	if (status)
		counts->rejected++;

	return 0;
}

/*
 * Give the local repository a master branch that is the same as the
 * remote's, and lock master in the remote so that pushing an update
 * to it fails.
 */
static void setup_up_to_date_master(git_oid *master_id)
{
	git_reference *ref;

	cl_git_pass(git_remote_fetch(_remote, NULL, NULL, NULL));
	cl_git_pass(git_reference_name_to_id(master_id, _repo, "refs/heads/master"));
	cl_git_pass(git_reference_create(&ref, _dummy, "refs/heads/master", master_id, false, NULL));
	git_reference_free(ref);

	cl_git_mkfile("testrepo.git/refs/heads/master.lock", "");
}

static void push_up_to_date_master(const char *refspec)
{
	git_push_options opts = GIT_PUSH_OPTIONS_INIT;
	struct push_counts counts = {0};
	git_oid master_id, tracking_id;
	const git_strarray refspecs = { (char **)&refspec, 1 };

	setup_up_to_date_master(&master_id);
	cl_git_pass(git_reference_remove(_dummy, "refs/remotes/origin/master"));

	opts.callbacks.push_negotiation = count_negotiation_cb;
	opts.callbacks.push_update_reference = count_update_reference_cb;
	opts.callbacks.payload = &counts;
	cl_git_pass(git_remote_push(_remote, &refspecs, &opts));

	cl_assert_equal_i(0, counts.negotiated);
	cl_assert_equal_i(1, counts.reported);
	cl_assert_equal_i(0, counts.rejected);

	/* The remote-tracking ref is updated as for a successful push */
	cl_git_pass(git_reference_name_to_id(&tracking_id, _dummy, "refs/remotes/origin/master"));
	cl_assert_equal_oid(&master_id, &tracking_id);
}

void test_network_remote_push__up_to_date_ref_is_not_sent(void)
{
	push_up_to_date_master("refs/heads/master");
}

void test_network_remote_push__forced_up_to_date_ref_is_not_sent(void)
{
	push_up_to_date_master("+refs/heads/master");
}

void test_network_remote_push__only_refs_that_are_not_up_to_date_are_sent(void)
{
	git_push_options opts = GIT_PUSH_OPTIONS_INIT;
	struct push_counts counts = {0};
	git_oid master_id, copy_id;
	char *refspec_strings[] = {
		"refs/heads/master",
		"refs/heads/master:refs/heads/master-copy",
	};
	const git_strarray refspecs = { refspec_strings, 2 };

	setup_up_to_date_master(&master_id);

	opts.callbacks.push_negotiation = count_negotiation_cb;
	opts.callbacks.push_update_reference = count_update_reference_cb;
	opts.callbacks.payload = &counts;
	cl_git_pass(git_remote_push(_remote, &refspecs, &opts));

	cl_assert_equal_i(1, counts.negotiated);
	cl_assert_equal_i(2, counts.reported);
	cl_assert_equal_i(0, counts.rejected);

	cl_git_pass(git_reference_name_to_id(&copy_id, _repo, "refs/heads/master-copy"));
	cl_assert_equal_oid(&master_id, &copy_id);
}

struct recorded_refnames {
	char *names[8];
	size_t count;
};

static int record_update_reference_cb(const char *refname, const char *status, void *payload)
{
	struct recorded_refnames *recorded = payload;

	cl_assert_equal_p(NULL, status);
	cl_assert(recorded->count < ARRAY_SIZE(recorded->names));
	recorded->names[recorded->count++] = git__strdup(refname);

	return 0;
}

void test_network_remote_push__up_to_date_ref_keeps_its_place(void)
{
	git_push_options opts = GIT_PUSH_OPTIONS_INIT;
	struct recorded_refnames recorded = {{0}};
	git_oid master_id;
	char *refspec_strings[] = {
		"refs/heads/master:refs/heads/zz",
		"refs/heads/master",
		"refs/heads/master:refs/heads/aa",
	};
	const git_strarray refspecs = { refspec_strings, 3 };
	size_t i;

	setup_up_to_date_master(&master_id);

	opts.callbacks.push_update_reference = record_update_reference_cb;
	opts.callbacks.payload = &recorded;
	cl_git_pass(git_remote_push(_remote, &refspecs, &opts));

	/* The local transport reports the refs in refspec order */
	cl_assert_equal_i(3, recorded.count);
	cl_assert_equal_s("refs/heads/zz", recorded.names[0]);
	cl_assert_equal_s("refs/heads/master", recorded.names[1]);
	cl_assert_equal_s("refs/heads/aa", recorded.names[2]);

	for (i = 0; i < recorded.count; i++)
		git__free(recorded.names[i]);
}
