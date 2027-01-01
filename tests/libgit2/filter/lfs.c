#include "clar_libgit2.h"
#include "posix.h"
#include "filter.h"
#include "git2/sys/filter.h"

#ifdef GIT_LFS

static git_repository *g_repo = NULL;

void test_filter_lfs__initialize(void)
{
	git_remote *remote = NULL;

	g_repo = cl_git_sandbox_init("empty_standard_repo");

	/* lfs_insert_id() (smudge direction) requires a resolvable "origin"
	 * remote; the URL is never dialed in the failure paths exercised
	 * below, so any syntactically valid URL is sufficient. */
	cl_git_pass(git_remote_create(
	        &remote, g_repo, "origin", "https://example.invalid/repo.git"));
	git_remote_free(remote);

	/* Make sure no state leaks in from a previous test. */
	git_lfs_cancel_set(0);
	git_lfs_credentials_clear();
}

void test_filter_lfs__cleanup(void)
{
	git_lfs_cancel_set(0);
	git_lfs_credentials_clear();
	cl_git_sandbox_cleanup();
	g_repo = NULL;
}

/* The "lfs" filter is only registered in the global filter registry when
 * libgit2 is built with the LFS feature (USE_LFS); skip gracefully
 * otherwise so this suite is safe to run unconditionally. */
static git_filter *lfs_filter_or_skip(void)
{
	git_filter *lfs = git_filter_lookup(GIT_FILTER_LFS);
	if (!lfs)
		cl_skip();
	return lfs;
}

void test_filter_lfs__is_registered(void)
{
	cl_assert(lfs_filter_or_skip() != NULL);
}

void test_filter_lfs__cancel_roundtrip(void)
{
	lfs_filter_or_skip();

	cl_assert_equal_i(0, git_lfs_cancel_get());

	git_lfs_cancel_set(1);
	cl_assert_equal_i(1, git_lfs_cancel_get());

	git_lfs_cancel_set(0);
	cl_assert_equal_i(0, git_lfs_cancel_get());
}

/* git_lfs_credentials_set/clear() have no public getter (credentials
 * should not be readable back out), so this only verifies that the full
 * set/overwrite/clear/re-clear/NULL-username call pattern is safe and
 * does not crash or leak. */
void test_filter_lfs__credentials_set_clear_smoke(void)
{
	lfs_filter_or_skip();

	git_lfs_credentials_set("user", "pass");
	git_lfs_credentials_set("user2", "pass2");
	git_lfs_credentials_clear();
	git_lfs_credentials_clear();
	git_lfs_credentials_set(NULL, NULL);
	git_lfs_credentials_set("user3", "pass3");
	git_lfs_credentials_clear();
}

/* Applying the "lfs" filter TO_ODB (clean direction) must produce a
 * valid LFS pointer file. The filter's "cleanup" stage performs a
 * best-effort upload attempt against the repository's "origin" remote;
 * cancellation is armed first so that stage aborts immediately instead
 * of making a real network connection, keeping this test hermetic. */
void test_filter_lfs__to_odb_generates_pointer(void)
{
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	const char *in = "hello world\n";

	git_lfs_cancel_set(1);

	cl_git_pass(git_filter_list_new(&fl, g_repo, GIT_FILTER_TO_ODB, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	cl_git_pass(git_filter_list_apply_to_buffer(&out, fl, in, strlen(in)));

	cl_assert_equal_i(0, git__strncmp(
	        out.ptr, "version https://git-lfs.github.com/spec/v1\n",
	        strlen("version https://git-lfs.github.com/spec/v1\n")));
	cl_assert(strstr(out.ptr, "oid sha256:") != NULL);
	cl_assert(strstr(out.ptr, "size 12\n") != NULL);

	git_filter_list_free(fl);
	git_buf_dispose(&out);

	git_lfs_cancel_set(0);
}

/* Empty blobs are a documented LFS special case: the clean filter must
 * return an empty pointer rather than a pointer file. */
void test_filter_lfs__to_odb_empty_input_stays_empty(void)
{
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;

	cl_git_pass(git_filter_list_new(&fl, g_repo, GIT_FILTER_TO_ODB, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	cl_git_pass(git_filter_list_apply_to_buffer(&out, fl, "", 0));

	cl_assert_equal_i(0, (int)out.size);

	git_filter_list_free(fl);
	git_buf_dispose(&out);
}

/* Regression test for git_error_set()/GIT_ERROR_FILTER on the smudge
 * (download) parse path: a pointer file missing the required "oid" line
 * must fail before any network access is attempted, with a filter-class
 * error set. */
void test_filter_lfs__smudge_missing_oid_sets_filter_error(void)
{
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	const char *pointer =
	        "version https://git-lfs.github.com/spec/v1\n"
	        "size 12\n";

	cl_git_pass(git_filter_list_new(&fl, g_repo, GIT_FILTER_TO_WORKTREE, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	cl_git_fail(git_filter_list_apply_to_buffer(
	        &out, fl, pointer, strlen(pointer)));
	cl_assert_equal_i(GIT_ERROR_FILTER, git_error_last()->klass);

	git_filter_list_free(fl);
	git_buf_dispose(&out);
}

/* Same as above, but for a pointer file missing the required "size"
 * line. */
void test_filter_lfs__smudge_missing_size_sets_filter_error(void)
{
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	const char *pointer =
	        "version https://git-lfs.github.com/spec/v1\n"
	        "oid sha256:0000000000000000000000000000000000000000000000000000000000000000\n";

	cl_git_pass(git_filter_list_new(&fl, g_repo, GIT_FILTER_TO_WORKTREE, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	cl_git_fail(git_filter_list_apply_to_buffer(
	        &out, fl, pointer, strlen(pointer)));
	cl_assert_equal_i(GIT_ERROR_FILTER, git_error_last()->klass);

	git_filter_list_free(fl);
	git_buf_dispose(&out);
}

/* End-to-end smoke test exercising clean -> smudge for a well-formed
 * pointer file. Cancellation is armed first so the filter's "cleanup"
 * stage (which would otherwise attempt a real network transfer against
 * the fake "origin" remote) aborts immediately instead, keeping this
 * test hermetic while still exercising the full parse + attrs pipeline. */
void test_filter_lfs__smudge_well_formed_pointer_is_parsed(void)
{
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	const char *pointer =
	        "version https://git-lfs.github.com/spec/v1\n"
	        "oid sha256:0000000000000000000000000000000000000000000000000000000000000000\n"
	        "size 12\n";

	git_lfs_cancel_set(1);

	cl_git_pass(git_filter_list_new(&fl, g_repo, GIT_FILTER_TO_WORKTREE, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	/* The pointer file itself parses successfully; filter application
	 * returns the pointer contents unchanged (the real download is
	 * deferred to the filter's cleanup stage, which we short-circuit
	 * above via cancellation). */
	cl_git_pass(git_filter_list_apply_to_buffer(
	        &out, fl, pointer, strlen(pointer)));
	cl_assert_equal_s(pointer, out.ptr);

	git_filter_list_free(fl);
	git_buf_dispose(&out);

	git_lfs_cancel_set(0);
}

/* Regression test for the "lfs_check" filter-applicability callback: a
 * path whose "filter" gitattribute names a driver OTHER than "lfs" must
 * be passed through (GIT_PASSTHROUGH), not claimed by the LFS filter.
 * The LFS filter is registered without an attribute gate, so lfs_check()
 * itself is the only thing standing between it and every file in the
 * repository; incorrectly matching here would make it swallow files
 * meant for "crlf"/"ident"/any other filter driver. */
void test_filter_lfs__check_skips_non_lfs_filter_attribute(void)
{
	git_filter_list *fl = NULL;

	lfs_filter_or_skip();

	cl_git_mkfile(
	        "empty_standard_repo/.gitattributes",
	        "other.bin filter=some_other_driver -text\n");

	cl_git_pass(git_filter_list_load(
	        &fl, g_repo, NULL, "other.bin", GIT_FILTER_TO_WORKTREE,
	        GIT_FILTER_DEFAULT));

	cl_assert_equal_i(0, git_filter_list_contains(fl, GIT_FILTER_LFS));

	git_filter_list_free(fl);
}

/* Companion positive-control test: a path whose "filter" gitattribute is
 * exactly "lfs" must still be claimed by the LFS filter after the
 * `check_skips_non_lfs_filter_attribute` fix. */
void test_filter_lfs__check_applies_for_lfs_filter_attribute(void)
{
	git_filter_list *fl = NULL;

	lfs_filter_or_skip();

	cl_git_mkfile(
	        "empty_standard_repo/.gitattributes",
	        "tracked.bin filter=lfs -text\n");

	cl_git_pass(git_filter_list_load(
	        &fl, g_repo, NULL, "tracked.bin", GIT_FILTER_TO_WORKTREE,
	        GIT_FILTER_DEFAULT));

	cl_assert_equal_i(1, git_filter_list_contains(fl, GIT_FILTER_LFS));

	git_filter_list_free(fl);
}

/* Regression test for the smudge-direction remote-lookup failure path:
 * a repository with no "origin" remote configured at all must cause the
 * smudge filter to fail (rather than silently succeed), even though the
 * pointer file itself is well-formed. This exercises an independent
 * repository fixture (no fake "origin") so it is fully offline by
 * construction, without needing to arm cancellation. */
void test_filter_lfs__smudge_missing_remote_sets_filter_error(void)
{
	git_repository *repo = NULL;
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	const char *pointer =
	        "version https://git-lfs.github.com/spec/v1\n"
	        "oid sha256:0000000000000000000000000000000000000000000000000000000000000000\n"
	        "size 12\n";

	cl_git_pass(git_repository_init(&repo, "no_origin_repo", 0));

	cl_git_pass(git_filter_list_new(&fl, repo, GIT_FILTER_TO_WORKTREE, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	cl_git_fail(git_filter_list_apply_to_buffer(
	        &out, fl, pointer, strlen(pointer)));
	cl_assert_equal_i(0, (int)out.size);

	git_filter_list_free(fl);
	git_buf_dispose(&out);
	git_repository_free(repo);
}

/* Regression test for the smudge-direction workdir-path failure branch
 * of lfs_insert_id(): a bare repository (no working directory) with a
 * resolvable "origin" remote and a well-formed pointer file must still
 * fail with a negative error code. Before the stale-error-code fix, this
 * exact branch left `error` at the value last set by the preceding
 * successful `git_remote_lookup()` call (0) and returned success despite
 * `git_repository_workdir_path()` failing with GIT_EBAREREPO. */
void test_filter_lfs__smudge_bare_repo_workdir_failure_sets_filter_error(void)
{
	git_repository *repo = NULL;
	git_remote *remote = NULL;
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	int error;
	const char *pointer =
	        "version https://git-lfs.github.com/spec/v1\n"
	        "oid sha256:0000000000000000000000000000000000000000000000000000000000000000\n"
	        "size 12\n";

	cl_git_pass(git_repository_init(&repo, "bare_lfs_repo.git", 1));
	cl_git_pass(git_remote_create(
	        &remote, repo, "origin", "https://example.invalid/repo.git"));
	git_remote_free(remote);

	cl_git_pass(git_filter_list_new(&fl, repo, GIT_FILTER_TO_WORKTREE, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	error = git_filter_list_apply_to_buffer(
	        &out, fl, pointer, strlen(pointer));
	cl_assert(error < 0);
	cl_assert_equal_i(0, (int)out.size);
	cl_assert_equal_i(GIT_ERROR_REPOSITORY, git_error_last()->klass);

	git_filter_list_free(fl);
	git_buf_dispose(&out);
	git_repository_free(repo);
}

/* Regression test for the clean-direction (TO_ODB) pointer generation
 * when a repository has no "origin" remote at all: the best-effort
 * upload-context block in lfs_remove_id() must be skipped gracefully
 * (rather than failing pointer generation), and no network attempt
 * should be made. Unlike `to_odb_generates_pointer`, this uses a
 * dedicated remote-less repository fixture so it is hermetic by
 * construction instead of relying on cancellation. */
void test_filter_lfs__to_odb_generates_pointer_without_origin_remote(void)
{
	git_repository *repo = NULL;
	git_filter_list *fl;
	git_filter *lfs = lfs_filter_or_skip();
	git_buf out = GIT_BUF_INIT;
	const char *in = "hello world\n";

	cl_git_pass(git_repository_init(&repo, "no_origin_odb_repo", 0));

	cl_git_pass(git_filter_list_new(&fl, repo, GIT_FILTER_TO_ODB, 0));
	cl_git_pass(git_filter_list_push(fl, lfs, NULL));

	cl_git_pass(git_filter_list_apply_to_buffer(&out, fl, in, strlen(in)));

	cl_assert_equal_i(0, git__strncmp(
	        out.ptr, "version https://git-lfs.github.com/spec/v1\n",
	        strlen("version https://git-lfs.github.com/spec/v1\n")));
	cl_assert(strstr(out.ptr, "oid sha256:") != NULL);
	cl_assert(strstr(out.ptr, "size 12\n") != NULL);

	git_filter_list_free(fl);
	git_buf_dispose(&out);
	git_repository_free(repo);
}

#endif /* GIT_LFS */
