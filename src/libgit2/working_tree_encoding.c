/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "common.h"

#include "git2/attr.h"
#include "git2/sys/filter.h"

#include "config.h"
#include "encoding.h"
#include "filter.h"
#include "repository.h"

/* Like core git, these can lose text when they're converted */
#define DEFAULT_CHECK_ROUNDTRIP "SHIFT-JIS"

#define BOM_MAX 4

/*
 * What to do about a byte order mark in the working directory. There's
 * never one in the repository.
 */
typedef enum {
	/* UTF-16 or UTF-32: it's required, and has the byte order */
	BOM_REQUIRED,

	/* UTF-16LE and similar: it's an error, since the name has the order */
	BOM_PROHIBITED,

	/* UTF-16LE-BOM and UTF-16BE-BOM: the name has the order as well */
	BOM_WRITTEN
} bom_type;

typedef struct {
	/* The size of a code unit, in bytes: 2 for UTF-16, or 4 for UTF-32 */
	size_t unit_size;

	bool big_endian;
	bom_type bom;
} utf_encoding;

/*
 * Parse the name of a UTF-16 or UTF-32 encoding. We convert these without
 * any help from the platform, so that they work everywhere.
 */
static bool parse_utf_encoding(utf_encoding *out, const char *name)
{
	if (git__prefixcmp_icase(name, "utf"))
		return false;

	name += 3;

	if (*name == '-')
		name++;

	if (!git__prefixcmp(name, "16"))
		out->unit_size = 2;
	else if (!git__prefixcmp(name, "32"))
		out->unit_size = 4;
	else
		return false;

	name += 2;

	/*
	 * Without a byte order, the reader finds it in the byte order mark.
	 * glibc uses the native order to write these, but other versions of
	 * iconv are always big-endian; do what git does on this platform.
	 */
	if (!*name) {
#if defined(__GLIBC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
		out->big_endian = false;
#else
		out->big_endian = true;
#endif
		out->bom = BOM_REQUIRED;
		return true;
	}

	if (!git__prefixcmp_icase(name, "le"))
		out->big_endian = false;
	else if (!git__prefixcmp_icase(name, "be"))
		out->big_endian = true;
	else
		return false;

	name += 2;

	if (!*name)
		out->bom = BOM_PROHIBITED;
	else if (out->unit_size == 2 && !git__strcasecmp(name, "-bom"))
		out->bom = BOM_WRITTEN;
	else
		return false;

	return true;
}

static size_t make_bom(char *out, size_t unit_size, bool big_endian)
{
	/* U+FEFF */
	memset(out, 0, unit_size);
	out[big_endian ? unit_size - 1 : 0] = (char)0xff;
	out[big_endian ? unit_size - 2 : 1] = (char)0xfe;

	return unit_size;
}

static bool has_bom(const git_str *text, size_t unit_size, bool big_endian)
{
	char bom[BOM_MAX];
	size_t bom_len = make_bom(bom, unit_size, big_endian);

	return text->size >= bom_len && !memcmp(text->ptr, bom, bom_len);
}

static int check_bom(
	const git_str *text,
	const utf_encoding *encoding,
	const char *name,
	const char *path)
{
	bool found = has_bom(text, encoding->unit_size, true) ||
		has_bom(text, encoding->unit_size, false);

	if (found && encoding->bom == BOM_PROHIBITED) {
		git_error_set(GIT_ERROR_FILTER,
			"'%s' has a byte order mark, which is not allowed in '%s'; use 'UTF-%d' as the working-tree-encoding",
			path, name, (int)encoding->unit_size * 8);
		return GIT_EINVALID;
	}

	if (!found && encoding->bom == BOM_REQUIRED) {
		git_error_set(GIT_ERROR_FILTER,
			"'%s' does not have a byte order mark, which is required in '%s'; use '%sBE' or '%sLE' as the working-tree-encoding",
			path, name, name, name);
		return GIT_EINVALID;
	}

	return 0;
}

static int utf_to_utf8(
	git_str *out,
	const git_str *text,
	const utf_encoding *encoding)
{
	bool big_endian = encoding->big_endian;
	size_t bom_len = encoding->unit_size;

	/* Core git can only write UTF-16BE-BOM; don't add what it couldn't */
	if (encoding->bom == BOM_WRITTEN && encoding->big_endian)
		return GIT_ENOTSUPPORTED;

	if (has_bom(text, encoding->unit_size, true))
		big_endian = true;
	else if (has_bom(text, encoding->unit_size, false))
		big_endian = false;
	else
		bom_len = 0;

	return git_encoding_utf_to_utf8(out, text->ptr + bom_len,
		text->size - bom_len, encoding->unit_size, big_endian);
}

static int utf_from_utf8(
	git_str *out,
	const git_str *text,
	const utf_encoding *encoding)
{
	char bom[BOM_MAX];
	size_t bom_len;

	if (encoding->bom != BOM_PROHIBITED) {
		bom_len = make_bom(bom, encoding->unit_size, encoding->big_endian);

		if (git_str_put(out, bom, bom_len) < 0)
			return -1;
	}

	return git_encoding_utf8_to_utf(out, text->ptr, text->size,
		encoding->unit_size, encoding->big_endian);
}

/* Convert the text; the output may have some of it on failure. */
static int convert(
	git_str *out,
	const git_str *text,
	const char *name,
	const char *path,
	git_filter_mode_t mode)
{
	git_encoding_converter converter = GIT_ENCODING_CONVERTER_INIT;
	bool to_worktree = (mode == GIT_FILTER_TO_WORKTREE);
	const char *to = to_worktree ? name : "UTF-8";
	const char *from = to_worktree ? "UTF-8" : name;
	utf_encoding encoding;
	int error;

	if (!parse_utf_encoding(&encoding, name))
		error = git_encoding_convert(out, &converter,
			text->ptr, text->size, to, from);
	else if (to_worktree)
		error = utf_from_utf8(out, text, &encoding);
	else if ((error = check_bom(text, &encoding, name, path)) < 0)
		return error;
	else
		error = utf_to_utf8(out, text, &encoding);

	if (error == GIT_EINVALID || error == GIT_ENOTSUPPORTED)
		git_error_set(GIT_ERROR_FILTER, "cannot convert '%s' from '%s' to '%s'",
			path, from, to);

	git_encoding_converter_dispose(&converter);
	return error;
}

static bool is_separator(char c)
{
	return c == ',' || git__isspace(c);
}

static int should_check_roundtrip(
	bool *out,
	git_repository *repo,
	const char *name)
{
	git_config *config;
	char *names, *start, *end, saved;
	int error;

	*out = false;

	if ((error = git_repository_config__weakptr(&config, repo)) < 0)
		return error;

	names = git_config__get_string_force(config,
		"core.checkroundtripencoding", DEFAULT_CHECK_ROUNDTRIP);
	GIT_ERROR_CHECK_ALLOC(names);

	for (start = names; *start && !*out; start = end) {
		while (is_separator(*start))
			start++;

		for (end = start; *end && !is_separator(*end); end++)
			;

		saved = *end;
		*end = '\0';
		*out = *start && git_encoding_equal(start, name);
		*end = saved;
	}

	git__free(names);
	return 0;
}

/* Make sure that a checkout would create the file that we're adding. */
static int check_roundtrip(
	const git_str *original,
	const git_str *converted,
	const char *name,
	const git_filter_source *src)
{
	const char *path = git_filter_source_path(src);
	git_str roundtrip = GIT_STR_INIT;
	bool check;
	int error;

	if ((error = should_check_roundtrip(&check, git_filter_source_repo(src), name)) < 0 ||
	    !check)
		return error;

	error = convert(&roundtrip, converted, name, path, GIT_FILTER_TO_WORKTREE);

	if (!error && git_str_cmp(original, &roundtrip) != 0) {
		git_error_set(GIT_ERROR_FILTER,
			"converting '%s' from '%s' to 'UTF-8' and back is not the same",
			path, name);
		error = GIT_EINVALID;
	}

	git_str_dispose(&roundtrip);
	return error;
}

/*
 * Whether we have to be able to convert. Like core git, that's only when
 * adding files, and not when we only compare them; and a checkout always
 * writes the file.
 */
static bool is_strict(const git_filter_source *src)
{
	return git_filter_source_mode(src) == GIT_FILTER_TO_ODB &&
		(git_filter_source_flags(src) & GIT_FILTER_ALLOW_UNSAFE) == 0;
}

static int working_tree_encoding_check(
	git_filter *self,
	void **payload,
	const git_filter_source *src,
	const char **attr_values)
{
	const char *name = attr_values ? attr_values[0] : NULL;

	GIT_UNUSED(self);

	if (GIT_ATTR_IS_TRUE(name)) {
		/* TODO: issue warning when warning API is available */
		if (git_filter_source_flags(src) & GIT_FILTER_ALLOW_UNSAFE)
			return GIT_PASSTHROUGH;

		git_error_set(GIT_ERROR_FILTER,
			"the working-tree-encoding attribute of '%s' must be the name of an encoding",
			git_filter_source_path(src));
		return GIT_EINVALID;
	}

	if (!GIT_ATTR_HAS_VALUE(name) || !*name || git_encoding_equal(name, "UTF-8"))
		return GIT_PASSTHROUGH;

	*payload = git__strdup(name);
	GIT_ERROR_CHECK_ALLOC(*payload);

	return 0;
}

static int working_tree_encoding_apply(
	git_filter *self,
	void **payload,
	git_str *to,
	const git_str *from,
	const git_filter_source *src)
{
	const char *name = *payload;
	int error;

	GIT_UNUSED(self);

	/* An empty file doesn't have a byte order mark, either */
	if (!name || !from->size)
		return GIT_PASSTHROUGH;

	error = convert(to, from, name,
		git_filter_source_path(src), git_filter_source_mode(src));

	if (!error && is_strict(src))
		error = check_roundtrip(from, to, name, src);

	if ((error == GIT_EINVALID || error == GIT_ENOTSUPPORTED) && !is_strict(src)) {
		/*
		 * TODO: issue warning when warning API is available. Core git's
		 * warnings are like these (it calls them errors, but continues):
		 *
		 * error: failed to encode 'file' from UTF-8 to UTF-16LE
		 * error: BOM is required in 'file' if encoded as UTF-16
		 * error: BOM is prohibited in 'file' if encoded as UTF-16LE
		 */
		git_error_clear();
		return GIT_PASSTHROUGH;
	}

	return error;
}

static int working_tree_encoding_stream(
	git_writestream **out,
	git_filter *self,
	void **payload,
	const git_filter_source *src,
	git_writestream *next)
{
	return git_filter_buffered_stream_new(out, self,
		working_tree_encoding_apply, NULL, payload, src, next);
}

static void working_tree_encoding_cleanup(git_filter *self, void *payload)
{
	GIT_UNUSED(self);
	git__free(payload);
}

git_filter *git_working_tree_encoding_filter_new(void)
{
	git_filter *f = git__calloc(1, sizeof(git_filter));

	if (f == NULL)
		return NULL;

	f->version = GIT_FILTER_VERSION;
	f->attributes = "working-tree-encoding";
	f->shutdown = git_filter_free;
	f->check = working_tree_encoding_check;
	f->stream = working_tree_encoding_stream;
	f->cleanup = working_tree_encoding_cleanup;

	return f;
}
