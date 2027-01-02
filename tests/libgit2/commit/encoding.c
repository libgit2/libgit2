#include "clar_libgit2.h"
#include "git2/cherrypick.h"
#include "git2/rebase.h"
#include "git2/revert.h"
#include "git2/stash.h"
#include "git2/sys/commit.h"
#include "commit.h"
#include "futils.h"

#define LATIN1_NAME    "Ren\xe9"
#define LATIN1_MESSAGE "caf\xe9 summary\n\nbody \xe9\n"
#define UTF8_NAME      "Ren\xc3\xa9"
#define UTF8_MESSAGE   "caf\xc3\xa9 summary\n\nbody \xc3\xa9\n"
#define NEW_MESSAGE    "na\xc3\xafve\n"

/* The name begins and ends with an escape sequence */
#define ISO2022_NAME         "\x1b$B4A;z\x1b(B"
#define ISO2022_MESSAGE      "\x1b$B4A;z\x1b(B summary\n\nbody \x1b$B4A;z\x1b(B\n"
#define ISO2022_UTF8_NAME    "\xe6\xbc\xa2\xe5\xad\x97"
#define ISO2022_UTF8_MESSAGE ISO2022_UTF8_NAME " summary\n\nbody " ISO2022_UTF8_NAME "\n"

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

/* Commit a file, on top of the parent commit */
static void create_commit(
	git_commit **out,
	const git_commit *parent,
	const char *path,
	const char *contents,
	const char *name,
	const char *encoding,
	const char *message)
{
	git_signature *signature;
	git_treebuilder *builder;
	git_tree *tree;
	git_oid blob_id, tree_id, id;

	cl_git_pass(git_signature_new(&signature, name, "rene@example.com", 987654321, 90));
	cl_git_pass(git_blob_create_from_buffer(&blob_id, repo, contents, strlen(contents)));

	cl_git_pass(git_commit_tree(&tree, parent));
	cl_git_pass(git_treebuilder_new(&builder, repo, tree));
	cl_git_pass(git_treebuilder_insert(NULL, builder, path, &blob_id, GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&tree_id, builder));
	git_tree_free(tree);

	cl_git_pass(git_tree_lookup(&tree, repo, &tree_id));
	cl_git_pass(git_commit_create(&id, repo, NULL, signature, signature,
		encoding, message, tree, 1, &parent));
	cl_git_pass(git_commit_lookup(out, repo, &id));

	git_tree_free(tree);
	git_treebuilder_free(builder);
	git_signature_free(signature);
}

static void create_original(const char *name, const char *encoding, const char *message)
{
	create_commit(&original, base, "original.txt", "original\n", name, encoding, message);
}

/* We don't create commits with invalid text, but others do */
static void write_original(const char *name, const char *encoding, const char *message)
{
	git_str buf = GIT_STR_INIT;
	git_commit *valid;
	char tree_id[GIT_OID_MAX_HEXSIZE + 1], parent_id[GIT_OID_MAX_HEXSIZE + 1];
	git_odb *odb;
	git_oid id;

	create_commit(&valid, base, "original.txt", "original\n", "Someone", NULL, "valid\n");
	git_oid_tostr(tree_id, sizeof(tree_id), git_commit_tree_id(valid));
	git_oid_tostr(parent_id, sizeof(parent_id), git_commit_id(base));

	cl_git_pass(git_str_printf(&buf,
		"tree %s\nparent %s\nauthor %s <rene@example.com> 1 +0000\n"
		"committer %s <rene@example.com> 1 +0000\n%s%s%s\n%s",
		tree_id, parent_id, name, name,
		encoding ? "encoding " : "", encoding ? encoding : "",
		encoding ? "\n" : "", message));

	cl_git_pass(git_repository_odb(&odb, repo));
	cl_git_pass(git_odb_write(&id, odb, buf.ptr, buf.size, GIT_OBJECT_COMMIT));
	cl_git_pass(git_commit_lookup(&original, repo, &id));

	git_odb_free(odb);
	git_commit_free(valid);
	git_str_dispose(&buf);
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

/* The raw message and header are never converted */
static void assert_raw(
	const git_commit *commit,
	const char *name,
	const char *encoding,
	const char *message)
{
	git_buf header = GIT_BUF_INIT;
	git_str author = GIT_STR_INIT;

	cl_git_pass(git_str_printf(&author, "\nauthor %s <", name));
	cl_assert(strstr(git_commit_raw_header(commit), author.ptr) != NULL);

	cl_git_pass(git_commit_header_field(&header, commit, "encoding"));
	cl_assert_equal_s(encoding, header.ptr);
	cl_assert_equal_s(message, git_commit_message_raw(commit));

	git_str_dispose(&author);
	git_buf_dispose(&header);
}

static void amend(const git_signature *author, const char *encoding, const char *message)
{
	git_oid id;

	cl_git_pass(git_commit_amend(&id, original, NULL, author, committer,
		encoding, message, NULL));
	cl_git_pass(git_commit_lookup(&result, repo, &id));

	/* The committer is UTF-8, so it's only valid in a UTF-8 commit */
	if (!encoding)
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

	create_commit(&onto, base, "onto.txt", "onto\n", "Someone", NULL, "onto\n");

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

void test_commit_encoding__read(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	assert_commit(original, UTF8_NAME, NULL, UTF8_MESSAGE);
	assert_raw(original, LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);

	cl_assert_equal_s(UTF8_NAME, git_commit_committer(original)->name);
	cl_assert_equal_s("rene@example.com", git_commit_author(original)->email);
	cl_assert_equal_i(987654321, git_commit_author(original)->when.time);
	cl_assert_equal_i(90, git_commit_author(original)->when.offset);
	cl_assert_equal_s("caf\xc3\xa9 summary", git_commit_summary(original));
	cl_assert_equal_s("body \xc3\xa9", git_commit_body(original));
	cl_assert_equal_i(1, git_commit_parentcount(original));
#endif
}

void test_commit_encoding__read_unknown_encoding(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	assert_commit(original, LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	assert_raw(original, LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	cl_assert_equal_s("caf\xe9 summary", git_commit_summary(original));
	cl_assert_equal_s("body \xe9", git_commit_body(original));
}

void test_commit_encoding__read_utf8_header(void)
{
	create_original(UTF8_NAME, "utf8", UTF8_MESSAGE);
	assert_commit(original, UTF8_NAME, NULL, UTF8_MESSAGE);
	assert_raw(original, UTF8_NAME, "utf8", UTF8_MESSAGE);
}

void test_commit_encoding__read_invalid_text(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	/* The author can be converted, but not the message; convert neither */
	create_original("Ren\x82\xa0", "Shift_JIS", "bad \x82");
	assert_commit(original, "Ren\x82\xa0", "Shift_JIS", "bad \x82");
#endif
}

void test_commit_encoding__read_empty_message(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", "");
	assert_commit(original, UTF8_NAME, NULL, "");
#endif
}

void test_commit_encoding__read_leading_newlines(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", "\n\n" LATIN1_MESSAGE);
	assert_commit(original, UTF8_NAME, NULL, UTF8_MESSAGE);
	cl_assert_equal_s("\n\n" LATIN1_MESSAGE, git_commit_message_raw(original));
#endif
}

static void require_encoding(const char *name)
{
	git_str out = GIT_STR_INIT;
	int error = git_encoding_convert(&out, &converter, "a", 1, "UTF-8", name);

	git_str_dispose(&out);

	/* Not every iconv has every encoding */
	if (error)
		cl_skip();
}

/* Parsing a signature removes control characters, like the escapes */
void test_commit_encoding__read_escape_sequences(void)
{
	require_encoding("ISO-2022-JP");

	write_original(ISO2022_NAME, "ISO-2022-JP", ISO2022_MESSAGE);
	assert_commit(original, ISO2022_UTF8_NAME, NULL, ISO2022_UTF8_MESSAGE);
	assert_raw(original, ISO2022_NAME, "ISO-2022-JP", ISO2022_MESSAGE);
}

void test_commit_encoding__amend_escape_sequences(void)
{
	require_encoding("ISO-2022-JP");

	write_original(ISO2022_NAME, "ISO-2022-JP", ISO2022_MESSAGE);
	amend(NULL, NULL, NULL);
	assert_commit(result, ISO2022_UTF8_NAME, NULL, ISO2022_UTF8_MESSAGE);
}

void test_commit_encoding__rebase_escape_sequences(void)
{
	require_encoding("ISO-2022-JP");

	write_original(ISO2022_NAME, "ISO-2022-JP", ISO2022_MESSAGE);
	rebase(NULL, NULL);
	assert_commit(result, ISO2022_UTF8_NAME, NULL, ISO2022_UTF8_MESSAGE);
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
	assert_commit(original, UTF8_NAME, NULL, UTF8_MESSAGE);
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
	cl_assert_equal_s(LATIN1_MESSAGE, git_commit_message_raw(result));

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

void test_commit_encoding__amend_invalid_utf8(void)
{
	write_original(LATIN1_NAME, NULL, UTF8_MESSAGE LATIN1_MESSAGE);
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
	assert_commit(result, UTF8_NAME, NULL, NEW_MESSAGE);
	assert_raw(result, LATIN1_NAME, "ISO-8859-1", "na\xefve\n");
#endif
}

/* Some versions of iconv lose text, instead of failing */
void test_commit_encoding__amend_does_not_lose_text(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	const char *expected = "hello \xe2\x82\xac bye\n";
	const char *encoding;
	git_str message = GIT_STR_INIT;

	create_original("Someone", NULL, expected);
	amend(NULL, "GB18030", NULL);

	/* This is either converted, or it's still UTF-8 */
	if ((encoding = git_commit_message_encoding(result)) != NULL)
		cl_git_pass(git_encoding_convert(&message, &converter,
			git_commit_message(result), strlen(git_commit_message(result)),
			"UTF-8", encoding));
	else
		cl_git_pass(git_str_puts(&message, git_commit_message(result)));

	cl_assert_equal_s(expected, message.ptr);
	git_str_dispose(&message);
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
	assert_commit(result, UTF8_NAME, NULL, UTF8_MESSAGE);
	assert_raw(result, LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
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
	assert_raw(original, LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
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

static void assert_reflog(const char *name, const char *expected)
{
	git_reflog *reflog;

	cl_git_pass(git_reflog_read(&reflog, repo, name));
	cl_assert_equal_s(expected, git_reflog_entry_message(git_reflog_entry_byindex(reflog, 0)));
	git_reflog_free(reflog);
}

static void create_on_head(const char *encoding, const char *message)
{
	git_tree *tree;
	git_oid id;

	cl_git_pass(git_commit_tree(&tree, base));
	cl_git_pass(git_commit_create(&id, repo, "HEAD", committer, committer,
		encoding, message, tree, 1, (const git_commit **)&base));
	git_tree_free(tree);
}

void test_commit_encoding__reflog(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_on_head("ISO-8859-1", LATIN1_MESSAGE);
	assert_reflog("HEAD", "commit: caf\xc3\xa9 summary");
#endif
}

void test_commit_encoding__reflog_keeps_unknown_encoding(void)
{
	create_on_head("not-an-encoding", LATIN1_MESSAGE);
	assert_reflog("HEAD", "commit: caf\xe9 summary");
}

static int stash(git_oid *id)
{
	cl_git_pass(git_reset(repo, (git_object *)original, GIT_RESET_HARD, NULL));
	cl_git_rewritefile("testrepo2/original.txt", "changed\n");
	return git_stash_save(id, repo, committer, NULL, 0);
}

static void assert_stash(const char *summary, const char *reflog_summary)
{
	git_str expected = GIT_STR_INIT;
	git_commit *index_commit;
	git_reference *head;
	const char *branch;
	char short_id[8];
	git_oid id;

	cl_git_pass(stash(&id));
	cl_git_pass(git_commit_lookup(&result, repo, &id));
	cl_git_pass(git_commit_parent(&index_commit, result, 1));

	cl_git_pass(git_repository_head(&head, repo));
	branch = git_reference_shorthand(head);
	git_oid_tostr(short_id, sizeof(short_id), git_commit_id(original));

	cl_git_pass(git_str_printf(&expected, "WIP on %s: %s %s", branch, short_id, summary));
	cl_assert_equal_s(expected.ptr, git_commit_summary(result));

	git_str_clear(&expected);
	cl_git_pass(git_str_printf(&expected, "index on %s: %s %s", branch, short_id, summary));
	cl_assert_equal_s(expected.ptr, git_commit_summary(index_commit));

	git_str_clear(&expected);
	cl_git_pass(git_str_printf(&expected, "WIP on %s: %s %s", branch, short_id, reflog_summary));
	assert_reflog("refs/stash", expected.ptr);

	git_str_dispose(&expected);
	git_reference_free(head);
	git_commit_free(index_commit);
}

void test_commit_encoding__stash(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	assert_stash("caf\xc3\xa9 summary", "caf\xc3\xa9 summary");
#endif
}

void test_commit_encoding__stash_unknown_encoding(void)
{
	/* The stash is a commit, so it's valid; the reflog has the original */
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	assert_stash("caf\xc3\xa9 summary", "caf\xe9 summary");
}

void test_commit_encoding__strict_stash_unknown_encoding(void)
{
	git_oid id;

	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	enable_strict();

	/* The changes are still in the working directory */
	cl_git_fail_with(GIT_EINVALID, stash(&id));
	cl_assert_equal_file("changed\n", 0, "testrepo2/original.txt");
}

static void assert_file_contains(const char *path, const char *expected)
{
	git_str contents = GIT_STR_INIT;

	cl_git_pass(git_futils_readbuffer(&contents, path));
	cl_assert(strstr(contents.ptr, expected) != NULL);
	git_str_dispose(&contents);
}

static void rebase_with_conflict(void)
{
	git_annotated_commit *branch, *upstream;
	git_rebase_operation *operation;
	git_commit *onto;
	git_rebase *rebase;

	create_commit(&onto, base, "original.txt", "onto\n", "Someone", NULL, "onto\n");

	cl_git_pass(git_reset(repo, (git_object *)base, GIT_RESET_HARD, NULL));
	cl_git_pass(git_annotated_commit_lookup(&branch, repo, git_commit_id(original)));
	cl_git_pass(git_annotated_commit_lookup(&upstream, repo, git_commit_id(onto)));
	cl_git_pass(git_rebase_init(&rebase, repo, branch, upstream, NULL, NULL));
	cl_git_pass(git_rebase_next(&operation, rebase));

	git_rebase_free(rebase);
	git_annotated_commit_free(upstream);
	git_annotated_commit_free(branch);
	git_commit_free(onto);
}

void test_commit_encoding__rebase_conflict(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	rebase_with_conflict();
	assert_file_contains("testrepo2/original.txt", ">>>>>>> caf\xc3\xa9 summary\n");
#endif
}

void test_commit_encoding__rebase_conflict_keeps_unknown_encoding(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);
	rebase_with_conflict();
	assert_file_contains("testrepo2/original.txt", ">>>>>>> caf\xe9 summary\n");
}

void test_commit_encoding__merge_conflict(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
	git_annotated_commit *head;
	git_commit *ours, *theirs;

	opts.checkout_strategy = GIT_CHECKOUT_CONFLICT_STYLE_DIFF3;

	/* The commit is the merge base */
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);
	create_commit(&ours, original, "original.txt", "ours\n", "Someone", NULL, "ours\n");
	create_commit(&theirs, original, "original.txt", "theirs\n", "Someone", NULL, "theirs\n");

	cl_git_pass(git_reset(repo, (git_object *)ours, GIT_RESET_HARD, NULL));
	cl_git_pass(git_annotated_commit_lookup(&head, repo, git_commit_id(theirs)));
	cl_git_pass(git_merge(repo, (const git_annotated_commit **)&head, 1, NULL, &opts));

	assert_file_contains("testrepo2/original.txt", "||||||| caf\xc3\xa9 summary\n");

	git_annotated_commit_free(head);
	git_commit_free(theirs);
	git_commit_free(ours);
#endif
}

static void assert_mailmap(
	const char *expected_name,
	const char *expected_email,
	const char *contents)
{
	git_mailmap *mailmap = NULL;
	git_signature *signature;

	if (contents)
		cl_git_pass(git_mailmap_from_buffer(&mailmap, contents, strlen(contents)));

	cl_git_pass(git_commit_author_with_mailmap(&signature, original, mailmap));
	cl_assert_equal_s(expected_name, signature->name);
	cl_assert_equal_s(expected_email, signature->email);
	git_signature_free(signature);

	cl_git_pass(git_commit_committer_with_mailmap(&signature, original, mailmap));
	cl_assert_equal_s(expected_name, signature->name);
	cl_assert_equal_s(expected_email, signature->email);
	git_signature_free(signature);

	git_mailmap_free(mailmap);
}

#define UTF8_MAILMAP   "New <new@example.com> " UTF8_NAME " <rene@example.com>\n"
#define LATIN1_MAILMAP "New <new@example.com> " LATIN1_NAME " <rene@example.com>\n"

void test_commit_encoding__mailmap(void)
{
#ifndef GIT_I18N
	cl_skip();
#else
	create_original(LATIN1_NAME, "ISO-8859-1", LATIN1_MESSAGE);

	assert_mailmap("New", "new@example.com", UTF8_MAILMAP);

	/* These don't match, but the name is still converted */
	assert_mailmap(UTF8_NAME, "rene@example.com", LATIN1_MAILMAP);
	assert_mailmap(UTF8_NAME, "rene@example.com", NULL);
#endif
}

void test_commit_encoding__mailmap_unknown_encoding(void)
{
	create_original(LATIN1_NAME, "not-an-encoding", LATIN1_MESSAGE);

	assert_mailmap(LATIN1_NAME, "rene@example.com", UTF8_MAILMAP);
	assert_mailmap("New", "new@example.com", LATIN1_MAILMAP);
}
