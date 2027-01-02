#include "clar_libgit2.h"

#include "futils.h"
#include "git2/reflog.h"
#include "git2/refdb.h"
#include "reflog.h"
#include "refs.h"
#include "ref_helpers.h"

static const char *loose_tag_ref_name = "refs/tags/e90810b";

static git_repository *g_repo;

void test_refs_pack__initialize(void)
{
   g_repo = cl_git_sandbox_init("testrepo");
}

void test_refs_pack__cleanup(void)
{
   cl_git_sandbox_cleanup();
}

static void packall(void)
{
	git_refdb *refdb;

	cl_git_pass(git_repository_refdb(&refdb, g_repo));
	cl_git_pass(git_refdb_compress(refdb));
	git_refdb_free(refdb);
}

void test_refs_pack__empty(void)
{
	/* create a packfile for an empty folder */
	git_str temp_path = GIT_STR_INIT;

	if (!cl_repo_has_ref_format(g_repo, "files"))
		cl_skip();

	cl_git_pass(git_str_join_n(&temp_path, '/', 3, git_repository_path(g_repo), GIT_REFS_HEADS_DIR, "empty_dir"));
	cl_git_pass(git_futils_mkdir_r(temp_path.ptr, GIT_REFS_DIR_MODE));
	git_str_dispose(&temp_path);

	packall();
}

void test_refs_pack__loose(void)
{
	/* create a packfile from all the loose refs in a repo */
	git_reference *reference;
	git_str temp_path = GIT_STR_INIT;

	if (!cl_repo_has_ref_format(g_repo, "files"))
		cl_skip();

	/* Ensure a known loose ref can be looked up */
	cl_git_pass(git_reference_lookup(&reference, g_repo, loose_tag_ref_name));
	cl_assert(reference_is_packed(reference) == 0);
	cl_assert_equal_s(reference->name, loose_tag_ref_name);
	git_reference_free(reference);

	/*
	 * We are now trying to pack also a loose reference
	 * called `points_to_blob`, to make sure we can properly
	 * pack weak tags
	 */
	packall();

	/* Ensure the packed-refs file exists */
	cl_git_pass(git_str_joinpath(&temp_path, git_repository_path(g_repo), GIT_PACKEDREFS_FILE));
	cl_assert(git_fs_path_exists(temp_path.ptr));

	/* Ensure the known ref can still be looked up but is now packed */
	cl_git_pass(git_reference_lookup(&reference, g_repo, loose_tag_ref_name));
	cl_assert(reference_is_packed(reference));
	cl_assert_equal_s(reference->name, loose_tag_ref_name);

	/* Ensure the known ref has been removed from the loose folder structure */
	cl_git_pass(git_str_joinpath(&temp_path, git_repository_path(g_repo), loose_tag_ref_name));
	cl_assert(!git_fs_path_exists(temp_path.ptr));

	git_reference_free(reference);
	git_str_dispose(&temp_path);
}

void test_refs_pack__symbolic(void)
{
	/* create a packfile from loose refs skipping symbolic refs */
	int i;
	git_oid head;
	git_reference *ref;
	char name[128];

	cl_git_pass(git_reference_name_to_id(&head, g_repo, "HEAD"));

	/* make a bunch of references */

	for (i = 0; i < 100; ++i) {
		p_snprintf(name, sizeof(name), "refs/heads/symbolic-%03d", i);
		cl_git_pass(git_reference_symbolic_create(
			&ref, g_repo, name, "refs/heads/master", 0, NULL));
		git_reference_free(ref);

		p_snprintf(name, sizeof(name), "refs/heads/direct-%03d", i);
		cl_git_pass(git_reference_create(&ref, g_repo, name, &head, 0, NULL));
		git_reference_free(ref);
	}

	packall();
}

#if defined(GIT_THREADS) && !defined(GIT_WIN32)
#define CONCURRENT_THREADS 4
#define CONCURRENT_NREFS   50

struct compress_th_data {
	cl_git_thread_err error;
	int id;
	const char *path;
	git_oid oid;
};

static void *compress_worker(void *arg)
{
	struct compress_th_data *data = (struct compress_th_data *)arg;
	git_repository *repo = NULL;
	git_refdb *refdb = NULL;
	git_reference *ref = NULL;
	char name[64];
	int i, error;

	cl_git_thread_pass(data, git_repository_open(&repo, data->path));
	cl_git_thread_pass(data, git_repository_refdb(&refdb, repo));

	for (i = 0; i < CONCURRENT_NREFS; ++i) {
		p_snprintf(name, sizeof(name), "refs/heads/t%d-%02d", data->id, i);

		do {
			error = git_reference_create(&ref, repo, name, &data->oid, 0, NULL);
		} while (error == GIT_ELOCKED);
		cl_git_thread_pass(data, error);
		git_reference_free(ref);
		ref = NULL;

		do {
			error = git_refdb_compress(refdb);
		} while (error == GIT_ELOCKED || error == GIT_EMODIFIED);
		cl_git_thread_pass(data, error);
	}

	git_refdb_free(refdb);
	git_repository_free(repo);
	git_error_clear();
	return arg;
}

static void *delete_worker(void *arg)
{
	struct compress_th_data *data = (struct compress_th_data *)arg;
	git_repository *repo = NULL;
	git_reference *ref = NULL;
	char name[64];
	int i, error;

	cl_git_thread_pass(data, git_repository_open(&repo, data->path));

	for (i = data->id; i < CONCURRENT_NREFS; i += 2) {
		p_snprintf(name, sizeof(name), "refs/heads/del-%02d", i);
		cl_git_thread_pass(data, git_reference_lookup(&ref, repo, name));

		do {
			error = git_reference_delete(ref);
		} while (error == GIT_ELOCKED);
		cl_git_thread_pass(data, error);

		git_reference_free(ref);
		ref = NULL;
	}

	git_repository_free(repo);
	git_error_clear();
	return arg;
}
#endif

void test_refs_pack__concurrent_compress(void)
{
#if defined(GIT_THREADS) && !defined(GIT_WIN32)
	struct compress_th_data th_data[CONCURRENT_THREADS];
	git_thread th[CONCURRENT_THREADS];
	git_oid head;
	git_reference *ref;
	char name[64];
	int t, i;

	if (!cl_repo_has_ref_format(g_repo, "files"))
		cl_skip();

	cl_git_pass(git_reference_name_to_id(&head, g_repo, "HEAD"));
	memset(th_data, 0, sizeof(th_data));

	for (t = 0; t < CONCURRENT_THREADS; ++t) {
		th_data[t].id = t;
		th_data[t].path = git_repository_path(g_repo);
		git_oid_cpy(&th_data[t].oid, &head);
		cl_git_pass(git_thread_create(&th[t], compress_worker, &th_data[t]));
	}

	for (t = 0; t < CONCURRENT_THREADS; ++t) {
		cl_git_pass(git_thread_join(&th[t], NULL));
		cl_git_thread_check(&th_data[t]);
	}

	for (t = 0; t < CONCURRENT_THREADS; ++t) {
		for (i = 0; i < CONCURRENT_NREFS; ++i) {
			p_snprintf(name, sizeof(name), "refs/heads/t%d-%02d", t, i);
			cl_git_pass(git_reference_lookup(&ref, g_repo, name));
			cl_assert_equal_oid(&head, git_reference_target(ref));
			git_reference_free(ref);
		}
	}
#else
	cl_skip();
#endif
}

void test_refs_pack__concurrent_delete_and_compress(void)
{
#if defined(GIT_THREADS) && !defined(GIT_WIN32)
	struct compress_th_data th_data[CONCURRENT_THREADS];
	git_thread th[CONCURRENT_THREADS];
	git_oid head;
	git_reference *ref;
	char name[64];
	int t, i;

	if (!cl_repo_has_ref_format(g_repo, "files"))
		cl_skip();

	cl_git_pass(git_reference_name_to_id(&head, g_repo, "HEAD"));

	for (i = 0; i < CONCURRENT_NREFS; ++i) {
		p_snprintf(name, sizeof(name), "refs/heads/keep-%02d", i);
		cl_git_pass(git_reference_create(&ref, g_repo, name, &head, 0, NULL));
		git_reference_free(ref);
	}
	packall();

	for (i = 0; i < CONCURRENT_NREFS; ++i) {
		p_snprintf(name, sizeof(name), "refs/heads/del-%02d", i);
		cl_git_pass(git_reference_create(&ref, g_repo, name, &head, 0, NULL));
		git_reference_free(ref);
	}

	memset(th_data, 0, sizeof(th_data));

	for (t = 0; t < CONCURRENT_THREADS; ++t) {
		void *(*fn)(void *) = (t < 2) ? delete_worker : compress_worker;
		th_data[t].id = t;
		th_data[t].path = git_repository_path(g_repo);
		git_oid_cpy(&th_data[t].oid, &head);
		cl_git_pass(git_thread_create(&th[t], fn, &th_data[t]));
	}

	for (t = 0; t < CONCURRENT_THREADS; ++t) {
		cl_git_pass(git_thread_join(&th[t], NULL));
		cl_git_thread_check(&th_data[t]);
	}

	for (i = 0; i < CONCURRENT_NREFS; ++i) {
		p_snprintf(name, sizeof(name), "refs/heads/del-%02d", i);
		cl_git_fail_with(GIT_ENOTFOUND, git_reference_lookup(&ref, g_repo, name));

		p_snprintf(name, sizeof(name), "refs/heads/keep-%02d", i);
		cl_git_pass(git_reference_lookup(&ref, g_repo, name));
		cl_assert_equal_oid(&head, git_reference_target(ref));
		git_reference_free(ref);
	}

	for (t = 2; t < CONCURRENT_THREADS; ++t) {
		for (i = 0; i < CONCURRENT_NREFS; ++i) {
			p_snprintf(name, sizeof(name), "refs/heads/t%d-%02d", t, i);
			cl_git_pass(git_reference_lookup(&ref, g_repo, name));
			cl_assert_equal_oid(&head, git_reference_target(ref));
			git_reference_free(ref);
		}
	}
#else
	cl_skip();
#endif
}
