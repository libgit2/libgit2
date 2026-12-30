#include "clar_libgit2.h"
#include "git2/sys/filter.h"
#include "futils.h"
#include "posix.h"

static git_repository *g_repo = NULL;

#define FILE_NAME "encoded"
#define FILE_PATH "empty_standard_repo/" FILE_NAME

void test_filter_encoding__initialize(void)
{
	g_repo = cl_git_sandbox_init("empty_standard_repo");
	cl_repo_set_string(g_repo, "core.autocrlf", "false");
}

void test_filter_encoding__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

/* We need the platform's help for encodings that aren't UTF-16 or UTF-32 */
static void require_i18n(void)
{
#ifndef GIT_I18N
	cl_skip();
#endif
}

static void set_attributes(const char *attributes)
{
	git_str line = GIT_STR_INIT;

	cl_git_pass(git_str_printf(&line, FILE_NAME " %s\n", attributes));
	cl_git_rewritefile("empty_standard_repo/.gitattributes", line.ptr);

	/* The new file can have the same size and timestamp as the old one */
	cl_git_pass(git_attr_cache_flush(g_repo));

	git_str_dispose(&line);
}

static void write_file(const char *data, size_t len)
{
	cl_git_write2file(FILE_PATH, data, len,
		O_WRONLY | O_CREAT | O_TRUNC, 0644);
}

static int add_file(const char *data, size_t len)
{
	git_index *index;
	int error;

	write_file(data, len);

	cl_git_pass(git_repository_index(&index, g_repo));
	error = git_index_add_bypath(index, FILE_NAME);
	git_index_free(index);

	return error;
}

static void assert_adds(
	const char *attributes,
	const char *file,
	size_t file_len,
	const char *expected,
	size_t expected_len)
{
	const git_index_entry *entry;
	git_index *index;
	git_blob *blob;

	set_attributes(attributes);
	cl_git_pass(add_file(file, file_len));

	cl_git_pass(git_repository_index(&index, g_repo));
	cl_assert((entry = git_index_get_bypath(index, FILE_NAME, 0)) != NULL);
	cl_git_pass(git_blob_lookup(&blob, g_repo, &entry->id));

	cl_assert_equal_i(expected_len, git_blob_rawsize(blob));
	cl_assert(!memcmp(expected, git_blob_rawcontent(blob), expected_len));

	git_blob_free(blob);
	git_index_free(index);
}

static void assert_add_fails(
	const char *attributes,
	const char *file,
	size_t file_len)
{
	set_attributes(attributes);
	cl_git_fail_with(GIT_EINVALID, add_file(file, file_len));
}

static void checkout_blob(
	git_str *out,
	const char *attributes,
	const char *content,
	size_t content_len)
{
	git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
	git_index_entry entry = {{0}};
	git_index *index;

	set_attributes(attributes);

	entry.path = FILE_NAME;
	entry.mode = GIT_FILEMODE_BLOB;

	cl_git_pass(git_repository_index(&index, g_repo));
	cl_git_pass(git_index_add_from_buffer(index, &entry, content, content_len));

	opts.checkout_strategy = GIT_CHECKOUT_FORCE;
	cl_git_pass(git_checkout_index(g_repo, index, &opts));
	cl_git_pass(git_futils_readbuffer(out, FILE_PATH));

	git_index_free(index);
}

static void assert_checks_out(
	const char *attributes,
	const char *content,
	size_t content_len,
	const char *expected,
	size_t expected_len)
{
	git_str file = GIT_STR_INIT;

	checkout_blob(&file, attributes, content, content_len);
	cl_assert_equal_i(expected_len, file.size);
	cl_assert(!memcmp(expected, file.ptr, expected_len));

	git_str_dispose(&file);
}

static void assert_status(unsigned int expected)
{
	unsigned int status;

	cl_git_pass(git_status_file(&status, g_repo, FILE_NAME));
	cl_assert_equal_i(expected, status);
}

void test_filter_encoding__utf16_with_byte_order(void)
{
	assert_adds("working-tree-encoding=UTF-16LE", "a\0\xe9\0", 4, "a\xc3\xa9", 3);
	assert_adds("working-tree-encoding=UTF-16BE", "\0a\0\xe9", 4, "a\xc3\xa9", 3);
	assert_adds("working-tree-encoding=utf16le", "a\0", 2, "a", 1);

	assert_checks_out("working-tree-encoding=UTF-16LE", "a\xc3\xa9", 3, "a\0\xe9\0", 4);
	assert_checks_out("working-tree-encoding=UTF-16BE", "a\xc3\xa9", 3, "\0a\0\xe9", 4);
}

void test_filter_encoding__byte_order_mark_is_prohibited(void)
{
	assert_add_fails("working-tree-encoding=UTF-16LE", "\xff\xfe" "a\0", 4);
	assert_add_fails("working-tree-encoding=UTF-16LE", "\xfe\xff\0a", 4);
	assert_add_fails("working-tree-encoding=UTF-32BE", "\0\0\xfe\xff\0\0\0a", 8);
}

void test_filter_encoding__byte_order_mark_is_required(void)
{
	assert_adds("working-tree-encoding=UTF-16", "\xff\xfe" "a\0", 4, "a", 1);
	assert_adds("working-tree-encoding=UTF-16", "\xfe\xff\0a", 4, "a", 1);
	assert_adds("working-tree-encoding=UTF-32", "\xff\xfe\0\0a\0\0\0", 8, "a", 1);

	assert_add_fails("working-tree-encoding=UTF-16", "\0a", 2);
	assert_add_fails("working-tree-encoding=UTF-32", "\0\0\0a", 4);
}

void test_filter_encoding__checkout_writes_byte_order_mark(void)
{
	git_str file = GIT_STR_INIT;

	/* The byte order depends on the platform */
	checkout_blob(&file, "working-tree-encoding=UTF-16", "a", 1);
	cl_assert_equal_i(4, file.size);
	cl_assert(!memcmp(file.ptr, "\xfe\xff\0a", 4) ||
	          !memcmp(file.ptr, "\xff\xfe" "a\0", 4));
	git_str_dispose(&file);

	assert_checks_out("working-tree-encoding=UTF-16LE-BOM", "a", 1, "\xff\xfe" "a\0", 4);
	assert_adds("working-tree-encoding=UTF-16LE-BOM", "\xff\xfe" "a\0", 4, "a", 1);
}

void test_filter_encoding__utf32(void)
{
	assert_adds("working-tree-encoding=UTF-32LE",
		"\0\xf6\x01\0", 4, "\xf0\x9f\x98\x80", 4);
	assert_checks_out("working-tree-encoding=UTF-32LE",
		"\xf0\x9f\x98\x80", 4, "\0\xf6\x01\0", 4);
}

void test_filter_encoding__other_encodings(void)
{
	require_i18n();

	assert_adds("working-tree-encoding=ISO-8859-1", "caf\xe9", 4, "caf\xc3\xa9", 5);
	assert_checks_out("working-tree-encoding=ISO-8859-1", "caf\xc3\xa9", 5, "caf\xe9", 4);
}

void test_filter_encoding__utf8_is_not_converted(void)
{
	/* This isn't valid UTF-8, but there's nothing to convert */
	assert_adds("working-tree-encoding=UTF-8", "caf\xe9", 4, "caf\xe9", 4);
	assert_adds("working-tree-encoding=utf8", "caf\xe9", 4, "caf\xe9", 4);
	assert_adds("-working-tree-encoding", "caf\xe9", 4, "caf\xe9", 4);
	assert_checks_out("working-tree-encoding=UTF-8", "caf\xe9", 4, "caf\xe9", 4);
}

void test_filter_encoding__empty_files_are_not_converted(void)
{
	assert_adds("working-tree-encoding=UTF-16", "", 0, "", 0);
	assert_checks_out("working-tree-encoding=UTF-16", "", 0, "", 0);
}

void test_filter_encoding__line_endings_and_ident(void)
{
	git_str file = GIT_STR_INIT;

	/* These work on UTF-8 text, so they convert first on add */
	assert_adds("text working-tree-encoding=UTF-16LE",
		"a\0\r\0\n\0", 6, "a\n", 2);
	assert_adds("ident working-tree-encoding=UTF-16LE",
		"$\0I\0d\0:\0 \0x\0 \0$\0", 16, "$Id$", 4);

	/* And last on checkout */
	assert_checks_out("text eol=crlf working-tree-encoding=UTF-16LE",
		"a\n", 2, "a\0\r\0\n\0", 6);

	checkout_blob(&file, "ident working-tree-encoding=UTF-16LE", "$Id$", 4);
	cl_assert_equal_i(2 * strlen("$Id: 0123456789012345678901234567890123456789 $"),
		file.size);
	cl_assert(!memcmp(file.ptr, "$\0I\0d\0:\0 \0", 10));
	git_str_dispose(&file);
}

void test_filter_encoding__add_fails_when_text_is_invalid(void)
{
	/* Half of a character, and half of a pair */
	assert_add_fails("working-tree-encoding=UTF-16LE", "a\0b", 3);
	assert_add_fails("working-tree-encoding=UTF-16LE", "\x3d\xd8", 2);
}

void test_filter_encoding__add_fails_when_encoding_is_unknown(void)
{
	set_attributes("working-tree-encoding=not-an-encoding");
	cl_git_fail_with(GIT_ENOTSUPPORTED, add_file("a", 1));

	/* Core git can't add these */
	set_attributes("working-tree-encoding=UTF-16BE-BOM");
	cl_git_fail_with(GIT_ENOTSUPPORTED, add_file("\xfe\xff\0a", 4));
}

void test_filter_encoding__attribute_needs_a_value(void)
{
	assert_add_fails("working-tree-encoding", "a", 1);
}

void test_filter_encoding__checkout_writes_what_it_cannot_convert(void)
{
	assert_checks_out("working-tree-encoding=UTF-16LE", "a\xff", 2, "a\xff", 2);
	assert_checks_out("working-tree-encoding=not-an-encoding", "a", 1, "a", 1);
}

void test_filter_encoding__status(void)
{
	set_attributes("working-tree-encoding=UTF-16LE");
	cl_git_pass(add_file("a\0", 2));
	assert_status(GIT_STATUS_INDEX_NEW);

	/* Make sure that we compare the contents */
	cl_git_pass(p_unlink(FILE_PATH));
	write_file("a\0", 2);
	assert_status(GIT_STATUS_INDEX_NEW);

	write_file("b\0", 2);
	assert_status(GIT_STATUS_INDEX_NEW | GIT_STATUS_WORKDIR_MODIFIED);

	/* We can't add this, but we can still get the status */
	write_file("a\0b", 3);
	assert_status(GIT_STATUS_INDEX_NEW | GIT_STATUS_WORKDIR_MODIFIED);

	set_attributes("working-tree-encoding");
	assert_status(GIT_STATUS_INDEX_NEW | GIT_STATUS_WORKDIR_MODIFIED);
}

void test_filter_encoding__checks_round_trip(void)
{
	require_i18n();

	/* Two of the characters in this code page are the same in Unicode */
	assert_adds("working-tree-encoding=CP932", "\x87\x90", 2, "\xe2\x89\x92", 3);

	cl_repo_set_string(g_repo, "core.checkRoundtripEncoding", "UTF-16, cp932");
	assert_add_fails("working-tree-encoding=CP932", "\x87\x90", 2);
	assert_adds("working-tree-encoding=CP932", "\x81\xe0", 2, "\xe2\x89\x92", 3);

	cl_repo_set_string(g_repo, "core.checkRoundtripEncoding", "XCP932");
	assert_adds("working-tree-encoding=CP932", "\x87\x90", 2, "\xe2\x89\x92", 3);
}
