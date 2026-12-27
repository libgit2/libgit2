#include "clar_libgit2.h"

/* line numbers:      1  2    3              4          5  6  7 */
#define CONTENTS "#x\n\nint foo(void)\n{\n\ta/b;\n}\n\n" \
	/* 8                 9  10       11 12               13 */ \
	"int bar(int x)\n{\n\t$y = 1;\n}\nint A::baz()\n{"

static void assert_resolves_at(
	size_t start, size_t end, const char *str, size_t anchor)
{
	git_linespec *spec;
	size_t s = 0, e = 0;

	cl_git_pass(git_linespec_parse(&spec, str));
	cl_git_pass(git_linespec_resolve_from_buffer(&s, &e, spec, NULL,
		CONTENTS, strlen(CONTENTS), NULL, anchor));
	cl_assert_equal_sz(start, s);
	cl_assert_equal_sz(end, e);
	git_linespec_free(spec);
}

#define assert_resolves(start, end, str) assert_resolves_at(start, end, str, 1)

static void assert_not_found_at(const char *str, size_t anchor)
{
	git_linespec *spec;
	size_t s, e;

	cl_git_pass(git_linespec_parse(&spec, str));
	cl_git_fail_with(GIT_ENOTFOUND, git_linespec_resolve_from_buffer(
		&s, &e, spec, NULL, CONTENTS, strlen(CONTENTS), NULL, anchor));
	git_linespec_free(spec);
}

static void assert_invalid(const char *str)
{
	git_linespec *spec;

	cl_git_fail_with(GIT_EINVALIDSPEC, git_linespec_parse(&spec, str));
	cl_assert(spec == NULL);
}

static void assert_path(const char *path, const char *str)
{
	git_linespec *spec;

	cl_git_pass(git_linespec_parse(&spec, str));
	cl_assert_equal_s(path, git_linespec_path(spec));
	git_linespec_free(spec);
}

void test_linespec_parse__numbers(void)
{
	assert_resolves(1, 13, "");
	assert_resolves(1, 13, ",");
	assert_resolves(3, 13, "3");
	assert_resolves(3, 13, "3,");
	assert_resolves(1, 3, ",3");
	assert_resolves(3, 6, "3,6");
	assert_resolves(3, 6, "6,3");
	assert_resolves(3, 13, "3,99");
	assert_resolves(5, 13, "99,5");
	assert_not_found_at("14", 1);
	assert_not_found_at("14,", 1);
	assert_not_found_at("14,20", 1);
}

void test_linespec_parse__relative(void)
{
	assert_resolves(3, 6, "3,+4");
	assert_resolves(3, 3, "3,+1");
	assert_resolves(3, 6, "6,-4");
	assert_resolves(1, 6, "6,-99");
	assert_resolves(1, 5, ",+5");
	assert_resolves(3, 13, "3,+4294967295");
}

void test_linespec_parse__regex(void)
{
	assert_resolves(3, 6, "/foo(/,/^}/");
	assert_resolves(3, 4, "/foo/,+2");
	assert_resolves(8, 13, "/int \\(bar\\|quux\\)/");
	assert_resolves(5, 6, "/a\\/b/,6");
	assert_resolves(10, 10, "/$y/,+1");
	assert_resolves(2, 2, "/^$/,+1");
	assert_resolves(12, 12, "/[[:upper:]]/,+1");

	/* the end is searched for after the start */
	assert_resolves(6, 11, "6,/^}/");

	assert_resolves_at(8, 8, "/^int/,+1", 4);
	assert_resolves_at(3, 3, "^/^int/,+1", 4);

	assert_not_found_at("/nope/", 1);
	assert_not_found_at("/foo/", 4);
	assert_not_found_at("/foo/", 99);
	assert_not_found_at("13,/./", 1);
	assert_not_found_at("14,/./", 1);

	/* a literal 't', as in git */
	assert_resolves(3, 3, "/in\\t/,+1");
}

void test_linespec_parse__regex_word_boundaries(void)
{
	assert_resolves(3, 3, "/\\<foo\\>/,+1");
	assert_resolves(8, 8, "/\\(\\<bar\\>\\)(/,+1");

	assert_not_found_at("/\\<oo/", 1);
	assert_not_found_at("/fo\\>/", 1);

	/* the wrong side of the word */
	assert_not_found_at("/\\>foo/", 1);
	assert_not_found_at("/foo\\</", 1);
}

void test_linespec_parse__funcname(void)
{
	assert_resolves(3, 7, ":foo");
	assert_resolves(8, 11, ":bar(");
	assert_resolves(12, 13, ":A\\:\\:baz");
	assert_resolves_at(8, 11, ":int", 4);
	assert_resolves_at(3, 7, "^:int", 4);

	/* matches a line, but it is not a function heading */
	assert_not_found_at(":a/b", 1);
}

void test_linespec_parse__path(void)
{
	assert_path(NULL, "10,20");
	assert_path(NULL, ":foo");
	assert_path("a.c", "10,20:a.c");
	assert_path("a.c", "10:a.c");
	assert_path("a.c", ",:a.c");
	assert_path("a.c", ":foo:a.c");
	assert_path("a.c", "^:foo:a.c");
	assert_path("a:b.c", "10,20:a:b.c");
	assert_path("file.c", "/foo:bar/,+5:file.c");
	assert_path("file.c", ":A\\:\\:baz:file.c");
}

void test_linespec_parse__invalid(void)
{
	assert_invalid("0");
	assert_invalid("0,5");
	assert_invalid("5,0");
	assert_invalid("5,+0");
	assert_invalid("-5");
	assert_invalid("+5");
	assert_invalid("5,+");
	assert_invalid("5,6,7");
	assert_invalid("5x");
	assert_invalid("foo");
	assert_invalid("99999999999999999999999");
	assert_invalid("/foo");
	assert_invalid("/foo\\");
	assert_invalid("/foo\\/");
	assert_invalid("/\\(/");
	assert_invalid("5,^/foo/");
	assert_invalid("^5");
	assert_invalid(":");
	assert_invalid("::a.c");
	assert_invalid("10,20:");
	assert_invalid(":foo:");
}

void test_linespec_parse__empty_file(void)
{
	git_linespec *spec;
	size_t s, e;

	cl_git_pass(git_linespec_parse(&spec, ""));
	cl_git_fail_with(GIT_ENOTFOUND, git_linespec_resolve_from_buffer(
		&s, &e, spec, NULL, NULL, 0, NULL, 1));
	git_linespec_free(spec);
}

void test_linespec_parse__blob_uses_diff_driver(void)
{
	const char *contents = "# One\ntext\n## Two\ntext\n";
	git_repository *repo = cl_git_sandbox_init("empty_standard_repo");
	git_linespec *spec;
	git_blob *blob;
	git_oid id;
	size_t s, e;

	cl_git_mkfile("empty_standard_repo/.gitattributes", "*.md diff=doc\n");
	cl_repo_set_string(repo, "diff.doc.xfuncname", "^#+ .*$");

	cl_git_pass(git_blob_create_from_buffer(&id, repo,
		contents, strlen(contents)));
	cl_git_pass(git_blob_lookup(&blob, repo, &id));
	cl_git_pass(git_linespec_parse(&spec, ":One"));

	cl_git_pass(git_linespec_resolve_from_blob(&s, &e, spec, blob, "a.md", 1));
	cl_assert_equal_sz(1, s);
	cl_assert_equal_sz(2, e);

	/* without the driver, this is not a heading */
	cl_git_fail_with(GIT_ENOTFOUND,
		git_linespec_resolve_from_blob(&s, &e, spec, blob, "a.txt", 1));

	git_linespec_free(spec);
	git_blob_free(blob);
	cl_git_sandbox_cleanup();
}
