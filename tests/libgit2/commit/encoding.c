#include "clar_libgit2.h"
#include "git2/cherrypick.h"
#include "git2/rebase.h"
#include "git2/revert.h"
#include "git2/sys/commit.h"
#include "commit.h"

#define LATIN1_NAME    "Ren\xe9"
#define LATIN1_MESSAGE "caf\xe9 summary\n\nbody \xe9\n"
#define UTF8_NAME      "Ren\xc3\xa9"
#define UTF8_MESSAGE   "caf\xc3\xa9 summary\n\nbody \xc3\xa9\n"
#define NEW_MESSAGE    "na\xc3\xafve\n"

static git_repository *repo;
static git_signature *committer;
static git_commit *base, *original, *result;
static git_encoding_converter converter;

void test_commit_encoding__initialize(void)
{
	git_oid id;

	repo = cl_git_sandbox_init("testrepo2");
	cl_git_pass(git_signature_new(&committer, "Zo\xc3\xab", "zoe@example.com", 987654321, 90));

	cl_git_pass(git_reference_name_to_id(&id, repo, "HEAD"));
	cl_git_pass(git_commit_lookup(&base, repo, &id));
}

void test_commit_encoding__cleanup(void)
{
	cl_git_pass(git_libgit2_opts(GIT_OPT_ENABLE_STRICT_COMMIT_ENCODING, 0));

	git_encoding_converter_dispose(&converter);
	git_commit_free(result);
	git_commit_free(original);
	git_commit_free(base);
	result = original = base = NULL;

	git_signature_free(committer);
	committer = NULL;

	cl_git_sandbox_cleanup();
}

/* Commit a new file, on top of the base commit */
static void create_commit(
	git_commit **out,
	const char *path,
	const char *name,
	const char *encoding,
	const char *message)
{
	git_signature *signature;
	git_treebuilder *builder;
	git_tree *tree;
	git_oid blob_id, tree_id, id;

	cl_git_pass(git_signature_new(&signature, name, "rene@example.com", 987654321, 90));
	cl_git_pass(git_blob_create_from_buffer(&blob_id, repo, path, strlen(path)));

	cl_git_pass(git_commit_tree(&tree, base));
	cl_git_pass(git_treebuilder_new(&builder, repo, tree));
	cl_git_pass(git_treebuilder_insert(NULL, builder, path, &blob_id, GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&tree_id, builder));
	git_tree_free(tree);

	cl_git_pass(git_tree_lookup(&tree, repo, &tree_id));
	cl_git_pass(git_commit_create(&id, repo, NULL, signature, signature,
		encoding, message, tree, 1, (const git_commit **)&base));
	cl_git_pass(git_commit_lookup(out, repo, &id));

	git_tree_free(tree);
	git_treebuilder_free(builder);
	git_signature_free(signature);
}

static void create_original(const char *name, const char *encoding, const char *message)
{
	create_commit(&original, "original.txt", name, encoding, message);
}

static void assert_commit(
	const git_commit *commit,
	const char *author,
	const char *encoding,
	const char *message)
{
	cl_assert_equal_s(author, git_commit_author(commit)->name);
	cl_assert_equal_s(encoding, git_commit_message_encoding(commit));
	cl_assert_equal_s(message, git_commit_message(commit));
}

static void amend(const git_signature *author, const char *encoding, const char *message)
{
	git_oid id;

	cl_git_pass(git_commit_amend(&id, original, NULL, author, committer,
		encoding, message, NULL));
	cl_git_pass(git_commit_lookup(&result, repo, &id));
	cl_assert_equal_s(committer->name, git_commit_committer(result)->name);
}

static void amend_head(const char *encoding, const char *message)
{
	git_commit_create_options opts = GIT_COMMIT_CREATE_OPTIONS_INIT;
	git_tree *tree;
	git_oid id;

	opts.committer = committer;
	opts.message_encoding = encoding;

	cl_git_pass(git_reset(repo, (git_object *)original, GIT_RESET_HARD, NULL));
	cl_git_pass(git_commit_tree(&tree, original));
	cl_git_pass(git_commit_amend_from_tree(&id, repo, tree, message, &opts));
	cl_git_pass(git_commit_lookup(&result, repo, &id));

	git_tree_free(tree);
}

static void rebase(const char *encoding, const char *message)
{
	git_rebase_options opts = GIT_REBASE_OPTIONS_INIT;
	git_annotated_commit *branch, *upstream;
	git_rebase_operation *operation;
	git_commit *onto;
	git_rebase *rebase;
	git_oid id;

	opts.inmemory = 1;

	create_commit(&onto, "onto.txt", "Someone", NULL, "onto\n");

	cl_git_pass(git_annotated_commit_lookup(&branch, repo, git_commit_id(original)));
	cl_git_pass(git_annotated_commit_lookup(&upstream, repo, git_commit_id(onto)));
	cl_git_pass(git_rebase_init(&rebase, repo, branch, upstream, NULL, &opts));
	cl_git_pass(git_rebase_next(&operation, rebase));
	cl_git_pass(git_rebase_commit(&id, rebase, NULL, committer, encoding, message));
	cl_git_pass(git_commit_lookup(&result, repo, &id));

	git_rebase_free(rebase);
	git_annotated_commit_free(upstream);
	git_annotated_commit_free(branch);
	git_commit_free(onto);
}

void test_commit_encoding__commits_are_not_converted_when_read(void)
{
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	assert_commit(original, LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	cl_assert_equal_s("caf\xe9 summary", git_commit_summary(original));
}

void test_commit_encoding__amend_drops_utf8_header(void)
{
	create_original(UTF8_NAME, "utf8", UTF8_MESSAGE);
	amend(NULL, NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
}

void test_commit_encoding__amend_unknown_encoding(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	amend(NULL, NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
}

void test_commit_encoding__amend_unknown_encoding_with_new_message(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	amend(NULL, NULL, NEW_MESSAGE);
	assert_commit(result, UTF8_NAME, NULL, NEW_MESSAGE);
}

void test_commit_encoding__amend_unknown_encoding_to_given_encoding(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	amend(NULL, "ISO-8859-15", NULL);
	assert_commit(result, LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
}

void test_commit_encoding__create_converts_invalid_utf8(void)
{
	create_original(LATIN1_NAME, NULL, UTF8_MESSAGE LATIN1_MESSAGE);
	assert_commit(original, UTF8_NAME, NULL, UTF8_MESSAGE UTF8_MESSAGE);
	cl_assert_equal_s(UTF8_NAME, git_commit_committer(original)->name);
}

void test_commit_encoding__create_converts_invalid_utf8_with_header(void)
{
	create_original(LATIN1_NAME, "utf8", LATIN1_MESSAGE);
	assert_commit(original, UTF8_NAME, "utf8", UTF8_MESSAGE);
}

void test_commit_encoding__create_with_encoding_as_extra_header(void)
{
	git_commit_create_options opts = GIT_COMMIT_CREATE_OPTIONS_INIT;
	git_commit_header header = { "encoding", "ISO-8859-1" };
	git_tree *tree;
	git_oid id;

	opts.author = committer;
	opts.committer = committer;
	opts.extra_headers = &header;
	opts.extra_headers_len = 1;
	opts.allow_empty_commit = 1;

	cl_git_pass(git_commit_tree(&tree, base));
	cl_git_pass(git_commit_create_from_tree(&id, repo, tree, LATIN1_MESSAGE, &opts));
	cl_git_pass(git_commit_lookup(&result, repo, &id));
	assert_commit(result, committer->name, "ISO-8859-1", LATIN1_MESSAGE);

	git_tree_free(tree);
}

void test_commit_encoding__create_buffer_converts_invalid_utf8(void)
{
	git_buf out = GIT_BUF_INIT;
	git_tree *tree;

	cl_git_pass(git_commit_tree(&tree, base));
	cl_git_pass(git_commit_create_buffer(&out, repo, committer, committer,
		NULL, LATIN1_MESSAGE, tree, 1, (const git_commit **)&base));
	cl_assert(strstr(out.ptr, "\n\n" UTF8_MESSAGE) != NULL);

	git_buf_dispose(&out);
	git_tree_free(tree);
}

/* We don't create commits with invalid text, but others do */
static void write_original(const char *name, const char *message)
{
	git_str buf = GIT_STR_INIT;
	git_odb *odb;
	git_oid id;

	cl_git_pass(git_str_printf(&buf,
		"tree %s\nauthor %s <rene@example.com> 1 +0000\n"
		"committer %s <rene@example.com> 1 +0000\n\n%s",
		git_oid_tostr_s(git_commit_tree_id(base)), name, name, message));

	cl_git_pass(git_repository_odb(&odb, repo));
	cl_git_pass(git_odb_write(&id, odb, buf.ptr, buf.size, GIT_OBJECT_COMMIT));
	cl_git_pass(git_commit_lookup(&original, repo, &id));

	git_odb_free(odb);
	git_str_dispose(&buf);
}

void test_commit_encoding__amend_invalid_utf8(void)
{
	write_original(LATIN1_NAME, UTF8_MESSAGE LATIN1_MESSAGE);
	assert_commit(original, LATIN1_NAME, NULL, UTF8_MESSAGE LATIN1_MESSAGE);
	amend(NULL, NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE UTF8_MESSAGE);
}

void test_commit_encoding__amend_head_unknown_encoding(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	amend_head(NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
}

void test_commit_encoding__rebase_unknown_encoding(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	rebase(NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
}

void test_commit_encoding__cherrypick_keeps_unknown_encoding(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	cl_git_pass(git_reset(repo, (git_object *)base, GIT_RESET_HARD, NULL));
	cl_git_pass(git_cherrypick(repo, original, NULL));
	cl_assert_equal_file(LATIN1_MESSAGE, 0, "testrepo2/.git/MERGE_MSG");
}

void test_commit_encoding__amend(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	amend(NULL, NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
#endif
}

void test_commit_encoding__amend_with_new_message(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	amend(NULL, NULL, NEW_MESSAGE);
	assert_commit(result, UTF8_NAME, NULL, NEW_MESSAGE);
#endif
}

void test_commit_encoding__amend_with_new_author(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	amend(committer, NULL, NULL);
	assert_commit(result, committer->name, NULL, UTF8_MESSAGE);
#endif
}

void test_commit_encoding__amend_to_given_encoding(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(UTF8_NAME, NULL, UTF8_MESSAGE);
	amend(NULL, "ISO-8859-1", "na\xefve\n");
	assert_commit(result, LATIN1_NAME, "ISO-8859-1", "na\xefve\n");
#endif
}

void test_commit_encoding__amend_invalid_text(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	/* The author can be converted, but not the message; use neither */
	create_original("Ren\x82\xa0", "Shift_JIS", "bad \x82");
	amend(NULL, NULL, NULL);
	assert_commit(result, "Ren\xc2\x82\xc2\xa0", NULL, "bad \xc2\x82");
#endif
}

void test_commit_encoding__amend_head(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	amend_head(NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
#endif
}

void test_commit_encoding__amend_head_with_new_message(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	amend_head(NULL, NEW_MESSAGE);
	assert_commit(result, UTF8_NAME, NULL, NEW_MESSAGE);
#endif
}

void test_commit_encoding__amend_head_to_given_encoding(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(UTF8_NAME, NULL, UTF8_MESSAGE);
	amend_head("ISO-8859-1", NULL);
	assert_commit(result, LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
#endif
}

void test_commit_encoding__rebase(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	rebase(NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
	cl_assert_equal_s(committer->name, git_commit_committer(result)->name);
#endif
}

void test_commit_encoding__rebase_with_new_message(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	rebase(NULL, NEW_MESSAGE);
	assert_commit(result, UTF8_NAME, NULL, NEW_MESSAGE);
#endif
}

void test_commit_encoding__cherrypick(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	cl_git_pass(git_reset(repo, (git_object *)base, GIT_RESET_HARD, NULL));
	cl_git_pass(git_cherrypick(repo, original, NULL));
	cl_assert_equal_file(UTF8_MESSAGE, 0, "testrepo2/.git/MERGE_MSG");
#endif
}

void test_commit_encoding__revert(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	git_str expected = GIT_STR_INIT;

	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	cl_git_pass(git_reset(repo, (git_object *)original, GIT_RESET_HARD, NULL));
	cl_git_pass(git_revert(repo, original, NULL));

	cl_git_pass(git_str_printf(&expected,
		"Revert \"caf\xc3\xa9 summary\"\n\nThis reverts commit %s.\n",
		git_oid_tostr_s(git_commit_id(original))));
	cl_assert_equal_file(expected.ptr, 0, "testrepo2/.git/MERGE_MSG");

	git_str_dispose(&expected);
#endif
}

void test_commit_encoding__amend_does_not_add_headers(void)
{
	git_str out = GIT_STR_INIT;
	int error = git_encoding_convert(&out, &converter, "a", 1, "UTF-8", "UTF-7");

	git_str_dispose(&out);

	/* Not every iconv has UTF-7 */
	if (error)
		cl_skip();

	/* The name has an encoded newline */
	create_original("Eve+AAo-gpgsig fake", "UTF-7", "hello\n");
	amend(NULL, NULL, NULL);
	assert_commit(result, "Eve+AAo-gpgsig fake", NULL, "hello\n");
}

static void enable_strict(void)
{
	cl_git_pass(git_libgit2_opts(GIT_OPT_ENABLE_STRICT_COMMIT_ENCODING, 1));
}

void test_commit_encoding__strict_create(void)
{
	git_signature *latin1;
	git_tree *tree;
	git_oid id;

	enable_strict();

	cl_git_pass(git_signature_new(&latin1, LATIN1_NAME, "rene@example.com", 987654321, 90));
	cl_git_pass(git_commit_tree(&tree, base));

	cl_git_fail_with(GIT_EINVALID, git_commit_create(&id, repo, "HEAD",
		committer, committer, NULL, LATIN1_MESSAGE, tree, 1, (const git_commit **)&base));
	cl_git_fail_with(GIT_EINVALID, git_commit_create(&id, repo, "HEAD",
		committer, committer, "UTF-8", LATIN1_MESSAGE, tree, 1, (const git_commit **)&base));
	cl_git_fail_with(GIT_EINVALID, git_commit_create(&id, repo, "HEAD",
		latin1, committer, NULL, UTF8_MESSAGE, tree, 1, (const git_commit **)&base));

	/* The branch was not updated */
	cl_git_pass(git_reference_name_to_id(&id, repo, "HEAD"));
	cl_assert_equal_oid(git_commit_id(base), &id);

	git_tree_free(tree);
	git_signature_free(latin1);
}

void test_commit_encoding__strict_create_valid_text(void)
{
	enable_strict();

	create_original(UTF8_NAME, NULL, UTF8_MESSAGE);
	assert_commit(original, UTF8_NAME, NULL, UTF8_MESSAGE);
}

void test_commit_encoding__strict_create_with_encoding(void)
{
	enable_strict();

	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	assert_commit(original, LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
}

void test_commit_encoding__strict_create_buffer(void)
{
	git_buf out = GIT_BUF_INIT;
	git_tree *tree;

	enable_strict();

	cl_git_pass(git_commit_tree(&tree, base));
	cl_git_fail_with(GIT_EINVALID, git_commit_create_buffer(&out, repo,
		committer, committer, NULL, LATIN1_MESSAGE, tree, 1, (const git_commit **)&base));

	git_buf_dispose(&out);
	git_tree_free(tree);
}

void test_commit_encoding__strict_amend_unknown_encoding(void)
{
	git_oid id;

	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	enable_strict();

	cl_git_fail_with(GIT_EINVALID, git_commit_amend(&id, original, NULL,
		NULL, committer, NULL, NULL, NULL));
	cl_git_fail_with(GIT_EINVALID, git_commit_amend(&id, original, NULL,
		NULL, committer, NULL, NEW_MESSAGE, NULL));

	/* This is fine when all of the invalid text is replaced */
	amend(committer, NULL, NEW_MESSAGE);
	assert_commit(result, committer->name, NULL, NEW_MESSAGE);
}

void test_commit_encoding__strict_amend(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	enable_strict();

	amend(NULL, NULL, NULL);
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
#endif
}
