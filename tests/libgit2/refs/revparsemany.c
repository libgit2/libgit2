#include "clar_libgit2.h"

static git_repository *g_repo;
static git_revision_range g_range;

void test_refs_revparsemany__initialize(void)
{
	g_repo = cl_git_sandbox_init("testrepo.git");
	memset(&g_range, 0, sizeof(g_range));
}

void test_refs_revparsemany__cleanup(void)
{
	git_revision_range_dispose(&g_range);
	cl_git_sandbox_cleanup();
}

static int parse(const char *one, const char *two, const char *three)
{
	const char *specs[] = { one, two, three };
	size_t specs_len = 0;

	while (specs_len < 3 && specs[specs_len])
		specs_len++;

	git_revision_range_dispose(&g_range);
	return git_revparse_many(&g_range, g_repo, specs, specs_len);
}

/* `expected` is the revisions, separated by spaces. */
static void assert_ids(const git_oidarray *ids, const char *expected)
{
	git_str rev = GIT_STR_INIT;
	git_object *object;
	size_t count = 0;

	while (*expected) {
		git_str_clear(&rev);

		while (*expected && *expected != ' ')
			cl_git_pass(git_str_putc(&rev, *expected++));

		if (*expected)
			expected++;

		cl_assert(count < ids->count);
		cl_git_pass(git_revparse_single(&object, g_repo, rev.ptr));
		cl_assert_equal_oid(git_object_id(object), &ids->ids[count++]);
		git_object_free(object);
	}

	cl_assert_equal_sz(count, ids->count);
	git_str_dispose(&rev);
}

static void assert_range(const char *include, const char *exclude)
{
	assert_ids(&g_range.include, include);
	assert_ids(&g_range.exclude, exclude);
}

void test_refs_revparsemany__includes_and_excludes(void)
{
	cl_git_pass(parse(NULL, NULL, NULL));
	assert_range("", "");

	cl_git_pass(parse("HEAD", NULL, NULL));
	assert_range("HEAD", "");

	cl_git_pass(parse("^HEAD~1", "HEAD", "^HEAD~2"));
	assert_range("HEAD", "HEAD~1 HEAD~2");

	cl_git_pass(parse("br2", "HEAD", "br2"));
	assert_range("br2 HEAD br2", "");
}

void test_refs_revparsemany__ranges(void)
{
	cl_git_pass(parse("HEAD~2..HEAD", "^br2", NULL));
	assert_range("HEAD", "HEAD~2 br2");

	cl_git_pass(parse("HEAD~2..", NULL, NULL));
	assert_range("HEAD", "HEAD~2");
}

void test_refs_revparsemany__symmetric_difference(void)
{
	git_object *one, *two;
	git_oidarray bases;
	size_t i;

	/* These have more than one merge base. */
	cl_git_pass(parse("HEAD...br2", NULL, NULL));
	assert_ids(&g_range.include, "HEAD br2");

	cl_git_pass(git_revparse_single(&one, g_repo, "HEAD"));
	cl_git_pass(git_revparse_single(&two, g_repo, "br2"));
	cl_git_pass(git_merge_bases(&bases, g_repo,
		git_object_id(one), git_object_id(two)));

	cl_assert_equal_sz(2, g_range.exclude.count);
	cl_assert_equal_sz(bases.count, g_range.exclude.count);

	for (i = 0; i < bases.count; i++)
		cl_assert_equal_oid(&bases.ids[i], &g_range.exclude.ids[i]);

	git_oidarray_dispose(&bases);
	git_object_free(one);
	git_object_free(two);

	/* The merge base is one of the commits, so that one is excluded. */
	cl_git_pass(parse("HEAD~2...HEAD", NULL, NULL));
	assert_range("HEAD", "HEAD~2");
}

void test_refs_revparsemany__excluded_commit_is_not_included(void)
{
	cl_git_pass(parse("HEAD", "HEAD", "^HEAD"));
	assert_range("", "HEAD");

	cl_git_pass(parse("HEAD..HEAD", "br2", NULL));
	assert_range("br2", "HEAD");
}

void test_refs_revparsemany__peels_tags(void)
{
	cl_git_pass(parse("test", "^hard_tag", NULL));
	assert_range("test^{commit}", "hard_tag^{commit}");
}

void test_refs_revparsemany__invalid(void)
{
	cl_git_fail_with(GIT_ENOTFOUND, parse("HEAD", "missing", NULL));
	cl_assert_equal_p(NULL, g_range.include.ids);
	cl_assert_equal_sz(0, g_range.include.count);

	cl_git_fail(parse("^", NULL, NULL));
	cl_git_fail(parse("^HEAD~1..HEAD", NULL, NULL));
	cl_git_fail(parse("^^HEAD", NULL, NULL));
	cl_git_fail(parse("..", NULL, NULL));

	/* Not a commit */
	cl_git_fail(parse("HEAD^{tree}", NULL, NULL));
}
