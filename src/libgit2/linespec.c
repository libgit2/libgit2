/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "git2/linespec.h"

#include "common.h"
#include "array.h"
#include "blob.h"
#include "diff_driver.h"
#include "regexp.h"
#include "str.h"

/* PCRE can't match only the start or end of a word without looking around. */
#if defined(GIT_REGEX_REGCOMP) || defined(GIT_REGEX_REGCOMP_L)
# define WORD_START "\\<"
# define WORD_END "\\>"
#else
# define WORD_START "\\b(?=\\w)"
# define WORD_END "\\b(?<=\\w)"
#endif

typedef enum {
	LINESPEC_LOC_NONE = 0, /* omitted */
	LINESPEC_LOC_NUMBER,   /* 42 */
	LINESPEC_LOC_PLUS,     /* +42 (end only) */
	LINESPEC_LOC_MINUS,    /* -42 (end only) */
	LINESPEC_LOC_REGEX,    /* /regex/ */
	LINESPEC_LOC_FUNCNAME  /* :regex (start only) */
} linespec_loc_t;

typedef struct {
	linespec_loc_t type;
	size_t number;
	git_regexp regex;
	unsigned int from_first_line : 1;
} linespec_loc;

struct git_linespec {
	linespec_loc start;
	linespec_loc end;
	char *path;
};

/* The contents to resolve against, and the offset that each line begins at. */
typedef struct {
	const char *contents;
	size_t contents_len;
	git_array_t(size_t) offsets;
	git_str line;
} linespec_file;

static int linespec_invalid(const char *str, const char *reason)
{
	git_error_set(GIT_ERROR_INVALID,
		"invalid line specification '%s': %s", str, reason);
	return GIT_EINVALIDSPEC;
}

/* Copy a bracket expression, returning the position following it. */
static const char *copy_bracket(git_str *out, const char *c, const char *end)
{
	const char *start = c++;

	if (c < end && *c == '^')
		c++;

	/* a leading ']' is a member of the set */
	if (c < end && *c == ']')
		c++;

	while (c < end && *c != ']') {
		if (*c == '[' && c + 1 < end &&
		    (c[1] == ':' || c[1] == '.' || c[1] == '=')) {
			const char *close = c + 2;

			while (close + 1 < end &&
			       !(close[0] == c[1] && close[1] == ']'))
				close++;

			if (close + 1 < end)
				c = close + 1;
		}

		c++;
	}

	if (c < end)
		c++;

	/* backslash is not special in POSIX, but it is to PCRE */
	for (; start < c; start++) {
		if (*start == '\\')
			git_str_putc(out, '\\');

		git_str_putc(out, *start);
	}

	return c;
}

/*
 * Git uses basic regular expressions here, but git_regexp is either PCRE or
 * POSIX extended. Translate, so that (for example) "/^main(/" works.
 */
static int basic_to_extended(git_str *out, const char *pattern, size_t len)
{
	const char *c = pattern, *end = pattern + len;
	bool at_start = true;

	while (c < end) {
		bool was_start = at_start;

		at_start = false;

		if (*c == '\\' && c + 1 < end) {
			c++;

			if (strchr("(){}|+?", *c)) {
				/* special only when escaped */
				at_start = (*c == '(' || *c == '|');
				git_str_putc(out, *c);
			} else if (*c == '<') {
				git_str_puts(out, WORD_START);
			} else if (*c == '>') {
				git_str_puts(out, WORD_END);
			} else if (git__isalpha(*c) && !strchr("bBsSwW", *c)) {
				/* not an escape in POSIX, but "\t" is in PCRE */
				git_str_putc(out, *c);
			} else {
				git_str_putc(out, '\\');
				git_str_putc(out, *c);
			}

			c++;
		} else if (*c == '[') {
			c = copy_bracket(out, c, end);
		} else {
			bool escape = false;

			if (strchr("(){}|+?", *c))
				escape = true;
			else if (*c == '*')
				escape = was_start;
			else if (*c == '^')
				escape = !was_start;
			else if (*c == '$')
				escape = (c + 1 < end) &&
					!(c + 2 < end && c[1] == '\\' &&
					  (c[2] == ')' || c[2] == '|'));

			/* a '*' following the anchor is also a literal */
			if (*c == '^' && !escape)
				at_start = true;

			if (escape)
				git_str_putc(out, '\\');

			git_str_putc(out, *c++);
		}
	}

	return git_str_oom(out) ? -1 : 0;
}

static int parse_regex(
	linespec_loc *loc,
	linespec_loc_t type,
	const char *pattern,
	size_t len)
{
	git_str extended = GIT_STR_INIT;
	int error;

	if ((error = basic_to_extended(&extended, pattern, len)) == 0 &&
	    (error = git_regexp_compile(&loc->regex,
			git_str_cstr(&extended), 0)) == 0)
		loc->type = type;

	git_str_dispose(&extended);
	return error;
}

/* Find the unescaped terminator, or the end of the string. */
static const char *find_terminator(const char *c, char terminator)
{
	while (*c && *c != terminator) {
		if (*c == '\\' && c[1])
			c++;

		c++;
	}

	return c;
}

static int parse_number(size_t *out, const char **pos, const char *str)
{
	const char *c = *pos;
	size_t number = 0;

	for (; git__isdigit(*c); c++) {
		if (git__multiply_sizet_overflow(&number, number, 10) ||
		    git__add_sizet_overflow(&number, number, (size_t)(*c - '0')))
			return linespec_invalid(str, "number is too large");
	}

	if (!number)
		return linespec_invalid(str, "number must be greater than zero");

	*out = number;
	*pos = c;
	return 0;
}

static int parse_loc(
	linespec_loc *loc,
	const char **pos,
	const char *str,
	bool is_end)
{
	const char *c = *pos, *term;
	int error;

	if (is_end && (*c == '+' || *c == '-') && git__isdigit(c[1])) {
		linespec_loc_t type = (*c == '+') ?
			LINESPEC_LOC_PLUS : LINESPEC_LOC_MINUS;

		c++;

		if ((error = parse_number(&loc->number, &c, str)) < 0)
			return error;

		loc->type = type;
	} else if (git__isdigit(*c)) {
		if ((error = parse_number(&loc->number, &c, str)) < 0)
			return error;

		loc->type = LINESPEC_LOC_NUMBER;
	} else if (*c == '/' || (!is_end && *c == '^' && c[1] == '/')) {
		if (*c == '^') {
			loc->from_first_line = 1;
			c++;
		}

		term = find_terminator(++c, '/');

		if (!*term)
			return linespec_invalid(str, "unterminated regex");

		if ((error = parse_regex(loc, LINESPEC_LOC_REGEX,
				c, term - c)) < 0)
			return error;

		c = term + 1;
	}

	/* anything else is an omitted location, or an error in the caller */

	*pos = c;
	return 0;
}

static int parse_funcname(linespec_loc *loc, const char **pos, const char *str)
{
	const char *c = *pos, *term;
	int error;

	if (*c == '^') {
		loc->from_first_line = 1;
		c++;
	}

	term = find_terminator(++c, ':');

	if (term == c)
		return linespec_invalid(str, "empty function name");

	if ((error = parse_regex(loc, LINESPEC_LOC_FUNCNAME, c, term - c)) < 0)
		return error;

	*pos = term;
	return 0;
}

int git_linespec_parse(git_linespec **out, const char *str)
{
	git_linespec *spec;
	const char *c = str;
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(str);

	*out = NULL;

	spec = git__calloc(1, sizeof(git_linespec));
	GIT_ERROR_CHECK_ALLOC(spec);

	if (*c == ':' || (*c == '^' && c[1] == ':')) {
		if ((error = parse_funcname(&spec->start, &c, str)) < 0)
			goto on_error;
	} else {
		if ((error = parse_loc(&spec->start, &c, str, false)) < 0)
			goto on_error;

		if (*c == ',') {
			c++;

			if ((error = parse_loc(&spec->end, &c, str, true)) < 0)
				goto on_error;
		}
	}

	if (*c == ':') {
		if (!*++c) {
			error = linespec_invalid(str, "empty path");
			goto on_error;
		}

		if ((spec->path = git__strdup(c)) == NULL) {
			error = -1;
			goto on_error;
		}
	} else if (*c) {
		error = linespec_invalid(str, "unexpected characters in range");
		goto on_error;
	}

	*out = spec;
	return 0;

on_error:
	git_linespec_free(spec);
	return error;
}

const char *git_linespec_path(const git_linespec *spec)
{
	GIT_ASSERT_ARG_WITH_RETVAL(spec, NULL);

	return spec->path;
}

static int file_init(linespec_file *file, const char *contents, size_t len)
{
	const char *c = contents;
	const char *end = len ? contents + len : NULL;

	memset(file, 0, sizeof(linespec_file));
	git_str_init(&file->line, 0);

	file->contents = contents;
	file->contents_len = len;

	while (len && c < end) {
		size_t *offset = git_array_alloc(file->offsets);
		GIT_ERROR_CHECK_ALLOC(offset);

		*offset = c - contents;

		if ((c = memchr(c, '\n', end - c)) == NULL)
			break;

		c++;
	}

	return 0;
}

static void file_dispose(linespec_file *file)
{
	git_array_clear(file->offsets);
	git_str_dispose(&file->line);
}

GIT_INLINE(size_t) file_linecount(linespec_file *file)
{
	return git_array_size(file->offsets);
}

/* Load the given (1-based) line into `file->line`, without its newline. */
static int file_load_line(linespec_file *file, size_t lineno)
{
	size_t start = file->offsets.ptr[lineno - 1];
	size_t end = (lineno < file_linecount(file)) ?
		file->offsets.ptr[lineno] : file->contents_len;

	if (end > start && file->contents[end - 1] == '\n')
		end--;

	return git_str_set(&file->line, file->contents + start, end - start);
}

/* Match line by line, so that '^' and '$' match at line boundaries. */
static int find_regex(
	size_t *out,
	linespec_file *file,
	const git_regexp *regex,
	size_t lineno)
{
	int error;

	for (; lineno <= file_linecount(file); lineno++) {
		if ((error = file_load_line(file, lineno)) < 0)
			return error;

		error = git_regexp_match(regex, git_str_cstr(&file->line));

		if (error == 0) {
			*out = lineno;
			return 0;
		} else if (error != GIT_ENOTFOUND) {
			git_error_set(GIT_ERROR_REGEX,
				"could not match regex in line specification");
			return error;
		}
	}

	git_error_set(GIT_ERROR_INVALID,
		"no match for regex in line specification");
	return GIT_ENOTFOUND;
}

static int resolve_funcname(
	size_t *start,
	size_t *end,
	linespec_file *file,
	const linespec_loc *loc,
	git_repository *repo,
	const char *path,
	size_t lineno)
{
	git_diff_driver *driver;
	git_diff_find_context_fn find_context;
	git_diff_find_context_payload payload;
	char buf[1];
	int error;

	if ((error = git_diff_driver_lookup(&driver, repo, NULL, path)) < 0)
		return error;

	git_diff_find_context_init(&find_context, &payload, driver);

	/* find the first function heading that also matches the regex */
	for (;; lineno++) {
		if ((error = find_regex(&lineno, file, &loc->regex, lineno)) < 0)
			goto done;

		if (find_context(git_str_cstr(&file->line),
				(long)git_str_len(&file->line),
				buf, sizeof(buf), &payload) >= 0)
			break;
	}

	*start = lineno;

	/* the function continues until the next heading */
	while (lineno < file_linecount(file)) {
		if ((error = file_load_line(file, lineno + 1)) < 0)
			goto done;

		if (find_context(git_str_cstr(&file->line),
				(long)git_str_len(&file->line),
				buf, sizeof(buf), &payload) >= 0)
			break;

		lineno++;
	}

	*end = lineno;

done:
	git_diff_find_context_clear(&payload);
	return error;
}

static int resolve_range(
	size_t *start,
	size_t *end,
	linespec_file *file,
	const git_linespec *spec,
	size_t anchor)
{
	size_t first = 1, last = file_linecount(file);
	size_t number = spec->end.number, first_search = 1;
	int error;

	if (spec->start.type == LINESPEC_LOC_NUMBER)
		first = spec->start.number;
	else if (spec->start.type == LINESPEC_LOC_REGEX &&
	         (error = find_regex(&first, file,
			&spec->start.regex, anchor)) < 0)
		return error;

	switch (spec->end.type) {
	case LINESPEC_LOC_NUMBER:
		last = number;
		break;
	case LINESPEC_LOC_PLUS:
		if (git__add_sizet_overflow(&last, first, number - 1))
			last = SIZE_MAX;
		break;
	case LINESPEC_LOC_MINUS:
		last = (number < first) ? first - number + 1 : 1;
		break;
	case LINESPEC_LOC_REGEX:
		/* begin on the line following an explicit start */
		if (spec->start.type)
			first_search = min(first, file_linecount(file)) + 1;

		if ((error = find_regex(&last, file,
				&spec->end.regex, first_search)) < 0)
			return error;
		break;
	default:
		/* do not swap when the start is beyond the end of the file */
		last = max(first, last);
		break;
	}

	*start = min(first, last);
	*end = max(first, last);
	return 0;
}

int git_linespec_resolve_from_buffer(
	size_t *start,
	size_t *end,
	const git_linespec *spec,
	git_repository *repo,
	const char *contents,
	size_t contents_len,
	const char *path,
	size_t anchor)
{
	linespec_file file;
	size_t first = 0, last = 0, linecount;
	int error;

	GIT_ASSERT_ARG(start);
	GIT_ASSERT_ARG(end);
	GIT_ASSERT_ARG(spec);
	GIT_ASSERT_ARG(contents || !contents_len);

	if ((error = file_init(&file, contents, contents_len)) < 0)
		goto done;

	linecount = file_linecount(&file);

	if (!anchor || spec->start.from_first_line)
		anchor = 1;

	if (spec->start.type == LINESPEC_LOC_FUNCNAME)
		error = resolve_funcname(&first, &last, &file,
			&spec->start, repo, path, anchor);
	else
		error = resolve_range(&first, &last, &file, spec, anchor);

	if (error < 0)
		goto done;

	if (first > linecount) {
		git_error_set(GIT_ERROR_INVALID,
			"line specification begins at line %" PRIuZ
			" but there are only %" PRIuZ " lines",
			first, linecount);
		error = GIT_ENOTFOUND;
		goto done;
	}

	*start = first;
	*end = min(last, linecount);

done:
	file_dispose(&file);
	return error;
}

int git_linespec_resolve_from_blob(
	size_t *start,
	size_t *end,
	const git_linespec *spec,
	const git_blob *blob,
	const char *path,
	size_t anchor)
{
	git_object_size_t len;

	GIT_ASSERT_ARG(blob);

	len = git_blob_rawsize(blob);
	GIT_ERROR_CHECK_BLOBSIZE(len);

	return git_linespec_resolve_from_buffer(start, end, spec,
		git_blob_owner(blob), git_blob_rawcontent(blob),
		(size_t)len, path, anchor);
}

static void loc_dispose(linespec_loc *loc)
{
	if (loc->type == LINESPEC_LOC_REGEX ||
	    loc->type == LINESPEC_LOC_FUNCNAME)
		git_regexp_dispose(&loc->regex);
}

void git_linespec_free(git_linespec *spec)
{
	if (!spec)
		return;

	loc_dispose(&spec->start);
	loc_dispose(&spec->end);
	git__free(spec->path);
	git__free(spec);
}
