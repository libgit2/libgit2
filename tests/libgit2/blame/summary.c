#include "blame_helpers.h"

/*
 * A hunk's summary, as `git blame --porcelain` reports it.  The expected
 * results were checked against git with the same messages.
 */

static git_repository *g_repo;

void test_blame_summary__initialize(void)
{
	cl_git_pass(git_repository_init(&g_repo, "blame_summary", true));
}

void test_blame_summary__cleanup(void)
{
	git_repository_free(g_repo);
	cl_fixture_cleanup("blame_summary");
}

/* A NULL summary expects the commit's id, in parentheses. */
static void check_summary(const char *expected, const char *message)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_oid blob_id, tree_id, commit_id;
	git_treebuilder *builder;
	git_tree *tree;
	git_signature *signature;
	git_blame *blame;
	git_str id_summary = GIT_STR_INIT;

	cl_git_pass(git_blob_create_from_buffer(&blob_id, g_repo, "1\n", 2));
	cl_git_pass(git_treebuilder_new(&builder, g_repo, NULL));
	cl_git_pass(git_treebuilder_insert(NULL, builder, "f", &blob_id, GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&tree_id, builder));
	cl_git_pass(git_tree_lookup(&tree, g_repo, &tree_id));
	cl_git_pass(git_signature_new(&signature, "T", "t@example.com", 1000000000, 0));
	cl_git_pass(git_commit_create(&commit_id, g_repo, NULL, signature, signature,
		NULL, message, tree, 0, NULL));

	if (!expected) {
		cl_git_pass(git_str_printf(&id_summary, "(%s)", git_oid_tostr_s(&commit_id)));
		expected = id_summary.ptr;
	}

	git_oid_cpy(&opts.newest_commit, &commit_id);
	cl_git_pass(git_blame_file(&blame, g_repo, "f", &opts));
	cl_assert_equal_s(expected, git_blame_hunk_byindex(blame, 0)->summary);

	git_blame_free(blame);
	git_str_dispose(&id_summary);
	git_signature_free(signature);
	git_tree_free(tree);
	git_treebuilder_free(builder);
}

void test_blame_summary__is_the_first_line(void)
{
	check_summary("subject", "subject");
	check_summary("subject", "subject\n\nbody\n");
	check_summary("subject", "subject\nthat goes on\n\nbody\n");
}

void test_blame_summary__skips_blank_lines(void)
{
	check_summary("subject", "\n\nsubject\n");
	check_summary("subject", " \t\n\nsubject\n");
}

void test_blame_summary__keeps_whitespace(void)
{
	check_summary("  subject  ", "\n  subject  \nbody\n");
}

void test_blame_summary__without_a_message(void)
{
	check_summary(NULL, "");
	check_summary(NULL, "\n \n\t");
}
