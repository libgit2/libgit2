#include "blame_helpers.h"

/*
 * Commits' text is converted to UTF-8.  The expected results were checked
 * against core git with the same commits.
 */

static git_repository *g_repo;
static git_blame *g_blame;

void test_blame_encoding__initialize(void)
{
	cl_git_pass(git_repository_init(&g_repo, "blame_encoding", false));
}

void test_blame_encoding__cleanup(void)
{
	git_blame_free(g_blame);
	g_blame = NULL;

	git_repository_free(g_repo);
	g_repo = NULL;

	cl_fixture_cleanup("blame_encoding");
}

/*
 * Write the commit ourselves, since creating one with `git_commit_create`
 * fixes any text that is not valid UTF-8.
 */
static void blame_commit(
	const char *name,
	const char *message,
	const char *encoding,
	uint32_t flags)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_oid blob_id, tree_id;
	git_treebuilder *builder;
	git_odb *odb;
	git_str commit = GIT_STR_INIT;

	cl_git_pass(git_blob_create_from_buffer(&blob_id, g_repo, "1\n", 2));
	cl_git_pass(git_treebuilder_new(&builder, g_repo, NULL));
	cl_git_pass(git_treebuilder_insert(NULL, builder, "f", &blob_id, GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&tree_id, builder));

	cl_git_pass(git_str_printf(&commit,
		"tree %s\n"
		"author %s <a@example.com> 1000000000 +0000\n"
		"committer %s <a@example.com> 1000000000 +0000\n",
		git_oid_tostr_s(&tree_id), name, name));

	if (encoding)
		cl_git_pass(git_str_printf(&commit, "encoding %s\n", encoding));

	cl_git_pass(git_str_printf(&commit, "\n%s", message));

	cl_git_pass(git_repository_odb(&odb, g_repo));
	cl_git_pass(git_odb_write(&opts.newest_commit, odb,
		commit.ptr, commit.size, GIT_OBJECT_COMMIT));

	opts.flags = flags;
	cl_git_pass(git_blame_file(&g_blame, g_repo, "f", &opts));

	git_str_dispose(&commit);
	git_odb_free(odb);
	git_treebuilder_free(builder);
}

static void assert_hunk(git_blame *blame, const char *name, const char *summary)
{
	const git_blame_hunk *hunk = git_blame_hunk_byindex(blame, 0);

	cl_assert_equal_s(name, hunk->final_signature->name);
	cl_assert_equal_s(name, hunk->final_committer->name);
	cl_assert_equal_s(name, hunk->orig_signature->name);
	cl_assert_equal_s(name, hunk->orig_committer->name);
	cl_assert_equal_s(summary, hunk->summary);
}

void test_blame_encoding__converts_to_utf8(void)
{
#ifdef GIT_I18N
	blame_commit("Ren\xe9", "caf\xe9\n\nbody \xe9\n", "ISO-8859-1", 0);
	assert_hunk(g_blame, "Ren\xc3\xa9", "caf\xc3\xa9");
#else
	cl_skip();
#endif
}

void test_blame_encoding__utf8_is_unchanged(void)
{
	blame_commit("Ren\xc3\xa9", "caf\xc3\xa9\n", "utf8", 0);
	assert_hunk(g_blame, "Ren\xc3\xa9", "caf\xc3\xa9");
}

void test_blame_encoding__without_an_encoding(void)
{
	blame_commit("Ren\xe9", "caf\xe9\n", NULL, 0);
	assert_hunk(g_blame, "Ren\xe9", "caf\xe9");
}

void test_blame_encoding__unknown_encoding(void)
{
	blame_commit("Ren\xe9", "caf\xe9\n", "not-an-encoding", 0);
	assert_hunk(g_blame, "Ren\xe9", "caf\xe9");
	cl_assert_equal_i(GIT_ERROR_NONE, git_error_last()->klass);
}

/* The author is valid, but it's not converted when the message isn't. */
void test_blame_encoding__invalid_text(void)
{
	blame_commit("\xc6\xfc\xcb\xdc", "bad \xff\xff\n", "EUC-JP", 0);
	assert_hunk(g_blame, "\xc6\xfc\xcb\xdc", "bad \xff\xff");
}

void test_blame_encoding__mailmap_matches_converted_names(void)
{
#ifdef GIT_I18N
	cl_git_mkfile("blame_encoding/.mailmap",
		"Zo\xc3\xab <new@example.com> Ren\xc3\xa9 <a@example.com>\n");

	blame_commit("Ren\xe9", "caf\xe9\n", "ISO-8859-1", GIT_BLAME_USE_MAILMAP);
	assert_hunk(g_blame, "Zo\xc3\xab", "caf\xc3\xa9");
	cl_assert_equal_s("new@example.com",
		git_blame_hunk_byindex(g_blame, 0)->final_signature->email);
#else
	cl_skip();
#endif
}

void test_blame_encoding__updated_from_a_buffer(void)
{
#ifdef GIT_I18N
	git_blame *updated;

	blame_commit("Ren\xe9", "caf\xe9\n", "ISO-8859-1", 0);
	cl_git_pass(git_blame_update_from_buffer(&updated, g_blame, "1\n2\n", 4));
	assert_hunk(updated, "Ren\xc3\xa9", "caf\xc3\xa9");
	git_blame_free(updated);
#else
	cl_skip();
#endif
}

void test_blame_encoding__raw_text(void)
{
	git_blame *updated;

	/* This only matches the converted name */
	cl_git_mkfile("blame_encoding/.mailmap",
		"Zo\xc3\xab <new@example.com> Ren\xc3\xa9 <a@example.com>\n");

	blame_commit("Ren\xe9", "caf\xe9\n", "ISO-8859-1",
		GIT_BLAME_RAW_TEXT | GIT_BLAME_USE_MAILMAP);
	assert_hunk(g_blame, "Ren\xe9", "caf\xe9");

	cl_git_pass(git_blame_update_from_buffer(&updated, g_blame, "1\n2\n", 4));
	assert_hunk(updated, "Ren\xe9", "caf\xe9");
	git_blame_free(updated);
}

/* The escape sequences are a part of the text */
void test_blame_encoding__raw_text_with_escape_sequences(void)
{
	const char *name = "\x1b$B4A;z\x1b(B", *message = "\x1b$B4A\x1b(B\n";

	blame_commit(name, message, "ISO-2022-JP", GIT_BLAME_RAW_TEXT);
	assert_hunk(g_blame, name, "\x1b$B4A\x1b(B");

	git_blame_free(g_blame);
	g_blame = NULL;

	blame_commit(name, message, "ISO-2022-JP",
		GIT_BLAME_RAW_TEXT | GIT_BLAME_USE_MAILMAP);
	assert_hunk(g_blame, name, "\x1b$B4A\x1b(B");
}
