/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "email.h"

#include "common.h"
#include "buf.h"
#include "commit.h"
#include "diff_generate.h"
#include "diff_stats.h"
#include "patch.h"
#include "date.h"
#include "utf8.h"

#include "git2/email.h"
#include "git2/patch.h"
#include "git2/sys/email.h"
#include "git2/version.h"

/*
 * Git uses a "magic" timestamp to indicate that an email message
 * is from `git format-patch` (or our equivalent).
 */
#define EMAIL_TIMESTAMP "Mon Sep 17 00:00:00 2001"

/*
 * The maximum length of a line in a header: RFC 5322 recommends 78, but
 * RFC 2047 only allows 76 when there is encoded text.
 */
#define HEADER_LINE_MAX 78
#define HEADER_LINE_ENCODED_MAX 76

#define ENCODED_WORD_START "=?UTF-8?q?"
#define ENCODED_WORD_END "?="

typedef enum {
	HEADER_TEXT,
	HEADER_NAME
} header_type;

int git_email_create_options_init(
	git_email_create_options *opts,
	unsigned int version)
{
	GIT_ASSERT_ARG(opts);

	GIT_INIT_STRUCTURE_FROM_TEMPLATE(
		opts, version, git_email_create_options,
		GIT_EMAIL_CREATE_OPTIONS_INIT);
	return 0;
}

GIT_INLINE(int) include_prefix(
	size_t patch_count,
	git_email_create_options *opts)
{
	return ((!opts->subject_prefix || *opts->subject_prefix) ||
	        (opts->flags & GIT_EMAIL_CREATE_ALWAYS_NUMBER) != 0 ||
	        opts->reroll_number ||
		(patch_count > 1 && !(opts->flags & GIT_EMAIL_CREATE_OMIT_NUMBERS)));
}

static int append_prefix(
	git_str *out,
	size_t patch_idx,
	size_t patch_count,
	git_email_create_options *opts)
{
	const char *subject_prefix = opts->subject_prefix ?
		opts->subject_prefix : "PATCH";

	git_str_putc(out, '[');

	if (*subject_prefix)
		git_str_puts(out, subject_prefix);

	if (opts->reroll_number) {
		if (*subject_prefix)
			git_str_putc(out, ' ');

		git_str_printf(out, "v%" PRIuZ, opts->reroll_number);
	}

	if ((opts->flags & GIT_EMAIL_CREATE_ALWAYS_NUMBER) != 0 ||
	    (patch_count > 1 && !(opts->flags & GIT_EMAIL_CREATE_OMIT_NUMBERS))) {
		size_t start_number = opts->start_number ?
			opts->start_number : 1;

		if (*subject_prefix || opts->reroll_number)
			git_str_putc(out, ' ');

		git_str_printf(out, "%" PRIuZ "/%" PRIuZ,
		               patch_idx + (start_number - 1),
		               patch_count + (start_number - 1));
	}

	git_str_puts(out, "]");

	return git_str_oom(out) ? -1 : 0;
}

/* Escape sequences are ASCII, but some encodings use them to be 7-bit. */
GIT_INLINE(bool) is_non_ascii(char c)
{
	return (unsigned char)c >= 0x80 || c == '\033';
}

static bool has_non_ascii(const char *text)
{
	for (; text && *text; text++) {
		if (is_non_ascii(*text))
			return true;
	}

	return false;
}

static size_t line_length(const git_str *str)
{
	size_t i = str->size;

	while (i > 0 && str->ptr[i - 1] != '\n')
		i--;

	return str->size - i;
}

/* Whether this text can only be in a header when it's encoded. */
static bool needs_encoding(const char *text, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++) {
		if (is_non_ascii(text[i]) || text[i] == '\n')
			return true;

		/* This looks like it's encoded already */
		if (text[i] == '=' && i + 1 < len && text[i + 1] == '?')
			return true;
	}

	return false;
}

/* Whether this character must be escaped in an encoded word (RFC 2047) */
static bool needs_escape(char c, header_type type)
{
	if (c <= ' ' || c >= 0x7f || c == '=' || c == '?' || c == '_')
		return true;

	return type == HEADER_NAME && !git__isalnum(c) && !strchr("!*+-/", c);
}

/* Append text as RFC 2047 encoded words, on as many lines as necessary. */
static void append_encoded(
	git_str *out,
	const char *text,
	size_t len,
	header_type type)
{
	size_t column, encoded_len, i = 0, end;
	uint32_t codepoint;
	int char_len;
	bool escape;

	git_str_puts(out, ENCODED_WORD_START);
	column = line_length(out);

	while (i < len) {
		/* Characters can't be split; invalid bytes are on their own */
		if ((char_len = git_utf8_iterate(&codepoint, text + i, len - i)) < 1)
			char_len = 1;

		escape = char_len > 1 || needs_escape(text[i], type);
		encoded_len = escape ? 3 * (size_t)char_len : 1;

		if (column + encoded_len + strlen(ENCODED_WORD_END) > HEADER_LINE_ENCODED_MAX) {
			git_str_puts(out, ENCODED_WORD_END "\n " ENCODED_WORD_START);
			column = line_length(out);
		}

		for (end = i + char_len; i < end; i++) {
			if (escape)
				git_str_printf(out, "=%02X", (unsigned char)text[i]);
			else
				git_str_putc(out, text[i]);
		}

		column += encoded_len;
	}

	git_str_puts(out, ENCODED_WORD_END);
}

/* Append text, and start new lines between words when they're too long. */
static void append_folded(git_str *out, const char *text, size_t len)
{
	size_t column = line_length(out), start = 0, end, next_column;
	bool first = true;

	while (first || start < len) {
		/* Every word but the first has the space that's before it */
		end = first ? start : start + 1;

		while (end < len && !git__isspace(text[end]))
			end++;

		next_column = column + (end - start);

		/* Like core git, a tab goes to the next multiple of 8 */
		if (!first && text[start] == '\t')
			next_column += 7 - (column % 8);

		if (next_column > HEADER_LINE_MAX) {
			git_str_puts(out, "\n ");

			if (!first)
				start++;

			next_column = 1 + (end - start);
		}

		git_str_put(out, text + start, end - start);

		column = next_column;
		start = end;
		first = false;
	}
}

static int append_author(git_str *out, const git_signature *author)
{
	git_str quoted = GIT_STR_INIT;
	size_t name_len = strlen(author->name), line_max = HEADER_LINE_MAX;
	const char *c;

	git_str_puts(out, "From: ");

	if (needs_encoding(author->name, name_len)) {
		append_encoded(out, author->name, name_len, HEADER_NAME);
		line_max = HEADER_LINE_ENCODED_MAX;
	} else if (strpbrk(author->name, "()<>[]:;@\\,.\"")) {
		git_str_putc(&quoted, '"');

		for (c = author->name; *c; c++) {
			if (*c == '"' || *c == '\\')
				git_str_putc(&quoted, '\\');

			git_str_putc(&quoted, *c);
		}

		git_str_putc(&quoted, '"');

		if (git_str_oom(&quoted))
			return -1;

		append_folded(out, quoted.ptr, quoted.size);
	} else {
		append_folded(out, author->name, name_len);
	}

	if (line_length(out) + strlen(author->email) + strlen(" <>") > line_max)
		git_str_putc(out, '\n');

	git_str_printf(out, " <%s>\n", author->email);

	git_str_dispose(&quoted);
	return git_str_oom(out) ? -1 : 0;
}

static int append_date(
	git_str *out,
	const git_time *date)
{
	int error;

	if ((error = git_str_printf(out, "Date: ")) == 0 &&
	    (error = git_date_rfc2822_fmt(out, date->time, date->offset)) == 0)
	    error = git_str_putc(out, '\n');

	return error;
}

static int append_subject(
	git_str *out,
	size_t patch_idx,
	size_t patch_count,
	const char *summary,
	git_email_create_options *opts)
{
	bool prefix = include_prefix(patch_count, opts);
	size_t summary_len = summary ? strlen(summary) : 0;
	int error;

	if (summary_len) {
		const char *nl = strchr(summary, '\n');

		if (nl)
			summary_len = (nl - summary);
	}

	if ((error = git_str_puts(out, "Subject: ")) < 0)
		return error;

	if (prefix &&
	    (error = append_prefix(out, patch_idx, patch_count, opts)) < 0)
		return error;

	if (prefix && summary_len && (error = git_str_putc(out, ' ')) < 0)
		return error;

	if (needs_encoding(summary, summary_len))
		append_encoded(out, summary, summary_len, HEADER_TEXT);
	else if (summary_len)
		append_folded(out, summary, summary_len);

	return git_str_putc(out, '\n');
}

static int append_header(
	git_str *out,
	size_t patch_idx,
	size_t patch_count,
	const git_oid *commit_id,
	const char *summary,
	const char *body,
	const git_signature *author,
	git_email_create_options *opts)
{
	char id[GIT_OID_MAX_HEXSIZE + 1];
	int error;

	git_oid_tostr(id, GIT_OID_MAX_HEXSIZE + 1, commit_id);

	if ((error = git_str_printf(out, "From %s %s\n", id, EMAIL_TIMESTAMP)) < 0 ||
	    (error = append_author(out, author)) < 0 ||
	    (error = append_date(out, &author->when)) < 0 ||
	    (error = append_subject(out, patch_idx, patch_count, summary, opts)) < 0)
		return error;

	/* Like core git, this describes the message, and not the patch */
	if (has_non_ascii(summary) || has_non_ascii(body))
		git_str_puts(out,
			"MIME-Version: 1.0\n"
			"Content-Type: text/plain; charset=UTF-8\n"
			"Content-Transfer-Encoding: 8bit\n");

	return git_str_putc(out, '\n');
}

static int append_body(git_str *out, const char *body)
{
	size_t body_len;
	int error;

	if (!body)
		return 0;

	body_len = strlen(body);

	if ((error = git_str_puts(out, body)) < 0)
		return error;

	if (body_len && body[body_len - 1] != '\n')
		error = git_str_putc(out, '\n');

	return error;
}

static int append_diffstat(git_str *out, git_diff *diff)
{
	git_diff_stats *stats = NULL;
	unsigned int format_flags;
	int error;

	format_flags = GIT_DIFF_STATS_FULL | GIT_DIFF_STATS_INCLUDE_SUMMARY;

	if ((error = git_diff_get_stats(&stats, diff)) == 0 &&
	    (error = git_diff__stats_to_buf(out, stats, format_flags, 0)) == 0)
		error = git_str_putc(out, '\n');

	git_diff_stats_free(stats);
	return error;
}

static int append_patches(git_str *out, git_diff *diff)
{
	size_t i, deltas;
	int error = 0;

	deltas = git_diff_num_deltas(diff);

	for (i = 0; i < deltas; ++i) {
		git_patch *patch = NULL;

		if ((error = git_patch_from_diff(&patch, diff, i)) >= 0)
			error = git_patch__to_buf(out, patch);

		git_patch_free(patch);

		if (error < 0)
			break;
	}

	return error;
}

int git_email__append_from_diff(
	git_str *out,
	git_diff *diff,
	size_t patch_idx,
	size_t patch_count,
	const git_oid *commit_id,
	const char *summary,
	const char *body,
	const git_signature *author,
	const git_email_create_options *given_opts)
{
	git_email_create_options opts = GIT_EMAIL_CREATE_OPTIONS_INIT;
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(diff);
	GIT_ASSERT_ARG(!patch_idx || patch_idx <= patch_count);
	GIT_ASSERT_ARG(commit_id);
	GIT_ASSERT_ARG(author);

	GIT_ERROR_CHECK_VERSION(given_opts,
		GIT_EMAIL_CREATE_OPTIONS_VERSION,
		"git_email_create_options");

	if (given_opts)
		memcpy(&opts, given_opts, sizeof(git_email_create_options));

	if ((error = append_header(out, patch_idx, patch_count, commit_id, summary, body, author, &opts)) == 0 &&
	    (error = append_body(out, body)) == 0 &&
	    (error = git_str_puts(out, "---\n")) == 0 &&
	    (error = append_diffstat(out, diff)) == 0 &&
	    (error = append_patches(out, diff)) == 0)
		error = git_str_puts(out, "--\nlibgit2 " LIBGIT2_VERSION "\n\n");

	return error;
}

int git_email_create_from_diff(
	git_buf *out,
	git_diff *diff,
	size_t patch_idx,
	size_t patch_count,
	const git_oid *commit_id,
	const char *summary,
	const char *body,
	const git_signature *author,
	const git_email_create_options *given_opts)
{
	git_str email = GIT_STR_INIT;
	int error;

	git_buf_tostr(&email, out);

	error = git_email__append_from_diff(&email, diff, patch_idx,
		patch_count, commit_id, summary, body, author,
		given_opts);

	if (error == 0)
		error = git_buf_fromstr(out, &email);

	git_str_dispose(&email);
	return error;
}

int git_email__create_from_commit_diff(
	git_buf *out,
	git_diff *diff,
	size_t patch_idx,
	size_t patch_count,
	const git_commit *commit,
	const git_email_create_options *opts)
{
	git_encoding_converter converter = GIT_ENCODING_CONVERTER_INIT;
	git_commit_text text = { NULL };
	git_str summary = GIT_STR_INIT, body = GIT_STR_INIT;
	int error;

	if ((error = git_commit__text(&text, commit, NULL, &converter)) < 0 ||
	    (error = git_commit__message_summary(&summary, text.message)) < 0 ||
	    (error = git_commit__message_body(&body, text.message)) < 0)
		goto done;

	error = git_email_create_from_diff(out, diff, patch_idx, patch_count,
		git_commit_id(commit), git_str_cstr(&summary),
		body.size ? git_str_cstr(&body) : NULL, text.author, opts);

done:
	git_str_dispose(&summary);
	git_str_dispose(&body);
	git_commit_text_dispose(&text);
	git_encoding_converter_dispose(&converter);
	return error;
}

int git_email_create_from_commit(
	git_buf *out,
	git_commit *commit,
	const git_email_create_options *given_opts)
{
	git_email_create_options opts = GIT_EMAIL_CREATE_OPTIONS_INIT;
	git_diff *diff = NULL;
	git_repository *repo;
	git_diff_options *diff_opts;
	git_diff_find_options *find_opts;
	int error = -1;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(commit);

	GIT_ERROR_CHECK_VERSION(given_opts,
		GIT_EMAIL_CREATE_OPTIONS_VERSION,
		"git_email_create_options");

	if (given_opts)
		memcpy(&opts, given_opts, sizeof(git_email_create_options));

	repo = git_commit_owner(commit);
	diff_opts = &opts.diff_opts;
	find_opts = &opts.diff_find_opts;

	if ((error = git_diff__commit(&diff, repo, commit, diff_opts)) < 0)
		goto done;

	if ((opts.flags & GIT_EMAIL_CREATE_NO_RENAMES) == 0 &&
	    (error = git_diff_find_similar(diff, find_opts)) < 0)
		goto done;

	error = git_email__create_from_commit_diff(out, diff, 1, 1, commit, &opts);

done:
	git_diff_free(diff);
	return error;
}
