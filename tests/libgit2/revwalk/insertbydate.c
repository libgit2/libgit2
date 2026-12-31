#include "clar_libgit2.h"
#include "futils.h"
#include "revwalk.h"

static git_repository *_repo;
static git_revwalk *_walk;

void test_revwalk_insertbydate__initialize(void)
{
	_repo = cl_git_sandbox_init("testrepo.git");
	cl_git_pass(git_revwalk_new(&_walk, _repo));
}

void test_revwalk_insertbydate__cleanup(void)
{
	git_revwalk_free(_walk);
	_walk = NULL;
	cl_git_sandbox_cleanup();
	_repo = NULL;
}

static void create_root_commit(
	git_oid *out, const char *message, git_time_t time)
{
	git_signature *sig;
	git_tree *tree;
	git_oid tree_id;

	cl_git_pass(git_oid_from_string(&tree_id,
		"181037049a54a1eb5fab404658a3a250b44335d7", GIT_OID_SHA1));
	cl_git_pass(git_tree_lookup(&tree, _repo, &tree_id));
	cl_git_pass(git_signature_new(&sig,
		"Date", "date@example.com", time, 0));
	cl_git_pass(git_commit_create(out, _repo, NULL, sig, sig, NULL,
		message, tree, 0, NULL));

	git_signature_free(sig);
	git_tree_free(tree);
}

static void create_ref(const char *name, const git_oid *target)
{
	git_reference *ref;

	cl_git_pass(git_reference_create(&ref, _repo, name, target, 0, NULL));
	git_reference_free(ref);
}

static void push_glob_by_date(const char *glob)
{
	git_revwalk__push_options opts = GIT_REVWALK__PUSH_OPTIONS_INIT;

	opts.insert_by_date = 1;
	cl_git_pass(git_revwalk__push_glob(_walk, glob, &opts));
}

static void assert_walk(const git_oid **expected, size_t count)
{
	git_oid oid;
	size_t i;

	for (i = 0; i < count; i++) {
		cl_git_pass(git_revwalk_next(&oid, _walk));
		cl_assert_equal_oid(expected[i], &oid);
	}

	cl_git_fail_with(GIT_ITEROVER, git_revwalk_next(&oid, _walk));
}

/*
 * Fetch negotiation pushes every reference with `insert_by_date`
 * and sends `have` lines in the order of the resulting walk: newest
 * commit first, and commits with the same date in the order the
 * references were pushed.
 */
void test_revwalk_insertbydate__glob_is_newest_first_and_stable(void)
{
	git_oid old, tie_a, tie_b, tie_c, new;
	const git_oid *expected[] = { &new, &tie_b, &tie_a, &tie_c, &old };

	create_root_commit(&old, "old\n", 100);
	create_root_commit(&tie_a, "tie a\n", 200);
	create_root_commit(&tie_b, "tie b\n", 200);
	create_root_commit(&tie_c, "tie c\n", 200);
	create_root_commit(&new, "new\n", 300);

	create_ref("refs/bydate/1", &tie_b);
	create_ref("refs/bydate/2", &old);
	create_ref("refs/bydate/3", &tie_a);
	create_ref("refs/bydate/4", &new);
	create_ref("refs/bydate/5", &tie_c);
	create_ref("refs/bydate/6", &tie_a);

	push_glob_by_date("refs/bydate/*");
	assert_walk(expected, ARRAY_SIZE(expected));
}

/*
 * A second glob is inserted into the commits the first one pushed,
 * after any that are as new as it.
 */
void test_revwalk_insertbydate__second_glob_merges_by_date(void)
{
	git_oid old, tie_a, tie_b, tie_c, mid, new;
	const git_oid *expected[] = {
		&new, &mid, &tie_c, &tie_b, &tie_a, &old
	};

	create_root_commit(&old, "old\n", 100);
	create_root_commit(&tie_a, "tie a\n", 200);
	create_root_commit(&tie_b, "tie b\n", 200);
	create_root_commit(&tie_c, "tie c\n", 200);
	create_root_commit(&mid, "mid\n", 250);
	create_root_commit(&new, "new\n", 300);

	create_ref("refs/first/1", &tie_c);
	create_ref("refs/first/2", &mid);

	create_ref("refs/second/1", &tie_b);
	create_ref("refs/second/2", &new);
	create_ref("refs/second/3", &old);
	create_ref("refs/second/4", &tie_a);

	push_glob_by_date("refs/first/*");
	push_glob_by_date("refs/second/*");
	assert_walk(expected, ARRAY_SIZE(expected));
}

static void write_packed_refs(
	const char *prefix, size_t count, const char *target)
{
	git_str path = GIT_STR_INIT, refs = GIT_STR_INIT;
	size_t i;

	cl_git_pass(git_str_puts(&refs,
		"# pack-refs with: peeled fully-peeled sorted \n"));
	for (i = 0; i < count; i++)
		cl_git_pass(git_str_printf(&refs,
			"%s %s%08"PRIuZ"\n", target, prefix, i));

	cl_git_pass(git_str_joinpath(&path,
		git_repository_path(_repo), "packed-refs"));
	cl_git_pass(git_futils_writebuffer(&refs, path.ptr,
		O_WRONLY | O_CREAT | O_TRUNC, 0644));

	git_str_dispose(&refs);
	git_str_dispose(&path);
}

static uint64_t time_push_glob_by_date(size_t count)
{
	uint64_t start, elapsed;

	git_revwalk_free(_walk);
	cl_git_pass(git_revwalk_new(&_walk, _repo));

	write_packed_refs("refs/many/", count,
		"a65fedf39aefe402d3bb6e24df4d4f5fe4547750");

	start = git_time_monotonic();
	push_glob_by_date("refs/many/*");
	elapsed = git_time_monotonic() - start;

	return elapsed ? elapsed : 1;
}

/*
 * Fetch negotiation pushes every reference in the repository by
 * date, so pushing them must not take time quadratic in their number.
 * Every reference here names the same commit, so each one ties with
 * all that were pushed before it.  Eight times the references may
 * take about eight times as long, but not sixty-four times.
 */
void test_revwalk_insertbydate__many_refs_scale_linearly(void)
{
	uint64_t small, large;

	if (!cl_is_env_set("GITTEST_INVASIVE_SPEED"))
		cl_skip();

	small = time_push_glob_by_date(25000);
	large = time_push_glob_by_date(200000);

	if (large > small * 24)
		cl_failf("pushing 25000 references took %"PRIu64" ms "
			"and 200000 took %"PRIu64" ms", small, large);
}
