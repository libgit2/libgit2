#include "clar_libgit2.h"
#include "futils.h"

static git_repository *repo;

void test_refs_unicode__initialize(void)
{
	repo = cl_git_sandbox_init("testrepo.git");
}

void test_refs_unicode__cleanup(void)
{
	cl_git_sandbox_cleanup();
	repo = NULL;
}

void test_refs_unicode__create_and_lookup(void)
{
	git_reference *ref0, *ref1, *ref2;
	git_repository *repo2;

	const char *REFNAME = "refs/heads/" "\303\205" "ngstr" "\303\266" "m";
	const char *master = "refs/heads/master";

	/* Create the reference */
	cl_git_pass(git_reference_lookup(&ref0, repo, master));
	cl_git_pass(git_reference_create(
		&ref1, repo, REFNAME, git_reference_target(ref0), 0, NULL));
	cl_assert_equal_s(REFNAME, git_reference_name(ref1));
	git_reference_free(ref0);

	/* Lookup the reference in a different instance of the repository */
	cl_git_pass(git_repository_open(&repo2, "testrepo.git"));

	cl_git_pass(git_reference_lookup(&ref2, repo2, REFNAME));
	cl_assert_equal_oid(git_reference_target(ref1), git_reference_target(ref2));
	cl_assert_equal_s(REFNAME, git_reference_name(ref2));
	git_reference_free(ref2);

#if defined(GIT_I18N_ICONV) && defined(__APPLE__)
	/* Lookup reference by decomposed unicode name */

#define REFNAME_DECOMPOSED "refs/heads/" "A" "\314\212" "ngstro" "\314\210" "m"

	cl_git_pass(git_reference_lookup(&ref2, repo2, REFNAME_DECOMPOSED));
	cl_assert_equal_oid(git_reference_target(ref1), git_reference_target(ref2));
	cl_assert_equal_s(REFNAME, git_reference_name(ref2));
	git_reference_free(ref2);
#endif

	/* Cleanup */

	git_reference_free(ref1);
	git_repository_free(repo2);
}

void test_refs_unicode__reftable_non_ascii_path(void)
{
	const char *path = "reftable-b\xc3\xbc" "cher.git";
	git_repository_init_options init_opts = GIT_REPOSITORY_INIT_OPTIONS_INIT;
	git_repository *rt_repo = NULL, *rt_repo2 = NULL;
	git_reference *ref = NULL, *head = NULL;
	git_oid blob_id, lookup_id;

	init_opts.flags = GIT_REPOSITORY_INIT_MKPATH | GIT_REPOSITORY_INIT_BARE;
	init_opts.initial_head = "main";
	init_opts.refdb_type = GIT_REFDB_REFTABLE;

	cl_git_pass(git_repository_init_ext(&rt_repo, path, &init_opts));
	cl_git_pass(git_blob_create_from_buffer(&blob_id, rt_repo, "x", 1));
	cl_git_pass(git_reference_create(&ref, rt_repo, "refs/heads/main", &blob_id, 1, NULL));
	git_reference_free(ref);
	ref = NULL;
	git_repository_free(rt_repo);
	rt_repo = NULL;

	/* Reopen and verify HEAD resolves before writing another reference */
	cl_git_pass(git_repository_open(&rt_repo2, path));
	cl_git_pass(git_reference_name_to_id(&lookup_id, rt_repo2, "HEAD"));
	cl_assert_equal_oid(&blob_id, &lookup_id);

	/* Writing a new reference must preserve existing references */
	cl_git_pass(git_reference_create(&ref, rt_repo2, "refs/tags/one", &blob_id, 0, NULL));
	git_reference_free(ref);
	ref = NULL;
	git_repository_free(rt_repo2);
	rt_repo2 = NULL;

	cl_git_pass(git_repository_open(&rt_repo2, path));
	cl_git_pass(git_reference_lookup(&head, rt_repo2, "refs/heads/main"));
	cl_assert_equal_oid(&blob_id, git_reference_target(head));
	cl_git_pass(git_reference_lookup(&ref, rt_repo2, "refs/tags/one"));
	cl_assert_equal_oid(&blob_id, git_reference_target(ref));

	git_reference_free(head);
	git_reference_free(ref);
	git_repository_free(rt_repo2);
	cl_git_pass(git_futils_rmdir_r(path, NULL, GIT_RMDIR_REMOVE_FILES));
}
