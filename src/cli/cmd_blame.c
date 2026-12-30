/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include <stdio.h>
#include <git2.h>
#include "common.h"
#include "cmd.h"
#include "error.h"
#include "sighandler.h"
#include "progress.h"

#include "fs_path.h"
#include "futils.h"
#include "date.h"
#include "encoding.h"
#include "hashmap.h"
#include "hashmap_oid.h"
#include "array.h"
#include "utf8.h"

#define COMMAND_NAME "blame"

#define BLAME_MINIMUM_ABBREV 4
#define BLAME_DEFAULT_ABBREV 7

static char **revisions;
static char *filename;
static char *contents_path, *abbrev_str, *encoding_arg;
static int porcelain, line_porcelain;
static int show_name, show_number, no_author;
static int long_hash, raw_time, blank_boundary;
static int ignore_whitespace, first_parent;
static int show_root = -1, show_email = -1;
static size_t id_hexsize;
static git_buf config_encoding = GIT_BUF_INIT;
static const char *output_encoding = "UTF-8"; /* NULL for raw text */
static git_encoding_converter converter;
static char *line_args[CLI_OPT_REPEATABLE_SIZE];
static char *move_args[CLI_OPT_REPEATABLE_SIZE];
static char *copy_args[CLI_OPT_REPEATABLE_SIZE];

static const cli_opt_spec opts[] = {
	CLI_COMMON_OPT,

	{ CLI_OPT_TYPE_SWITCH,    "porcelain",      'p', &porcelain, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show machine readable output" },
	{ CLI_OPT_TYPE_SWITCH,    "line-porcelain",  0,  &line_porcelain, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show individual lines in machine readable output" },
	{ CLI_OPT_TYPE_VALUE,      NULL,            'L', line_args, 0,
	  CLI_OPT_USAGE_REPEATABLE, "range",        "blame only the given lines: start,end or :function (may be repeated)" },
	{ CLI_OPT_TYPE_VALUE,      NULL,            'M', move_args, 0,
	  CLI_OPT_USAGE_VALUE_OPTIONAL | CLI_OPT_USAGE_REPEATABLE,
	                          "score",          "find lines moved within the file" },
	{ CLI_OPT_TYPE_VALUE,      NULL,            'C', copy_args, 0,
	  CLI_OPT_USAGE_VALUE_OPTIONAL | CLI_OPT_USAGE_REPEATABLE,
	                          "score",          "find lines moved or copied from other files (repeat to look harder)" },
	{ CLI_OPT_TYPE_SWITCH,     NULL,            'w', &ignore_whitespace, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "ignore whitespace differences" },
	{ CLI_OPT_TYPE_SWITCH,    "first-parent",    0,  &first_parent, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "follow only the first parent of merges" },
	{ CLI_OPT_TYPE_VALUE,     "contents",        0,  &contents_path, 0,
	  CLI_OPT_USAGE_DEFAULT,  "file",           "blame the contents of the given file ('-' for stdin)" },
	{ CLI_OPT_TYPE_BOOL,      "root",            0,  &show_root, 0,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "do not treat root commits as boundaries" },
	{ CLI_OPT_TYPE_SWITCH,     NULL,            'b', &blank_boundary, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show blank commit ids for boundary commits" },
	{ CLI_OPT_TYPE_BOOL,      "show-name",      'f', &show_name, 0,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show the original filename" },
	{ CLI_OPT_TYPE_BOOL,      "show-number",    'n', &show_number, 0,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show the original line number" },
	{ CLI_OPT_TYPE_BOOL,      "show-email",     'e', &show_email, 0,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show the author email instead of the name" },
	{ CLI_OPT_TYPE_SWITCH,     NULL,            's', &no_author, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "suppress the author name and timestamp" },
	{ CLI_OPT_TYPE_SWITCH,     NULL,            'l', &long_hash, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show the full commit id" },
	{ CLI_OPT_TYPE_SWITCH,     NULL,            't', &raw_time, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show the raw timestamp" },
	{ CLI_OPT_TYPE_VALUE,     "abbrev",          0,  &abbrev_str, 0,
	  CLI_OPT_USAGE_DEFAULT,  "n",              "abbreviate commit ids to n digits" },
	{ CLI_OPT_TYPE_VALUE,     "encoding",        0,  &encoding_arg, 0,
	  CLI_OPT_USAGE_VALUE_EMPTY, "encoding",       "show names and summaries in the given encoding ('none' to not convert them)" },
	{ CLI_OPT_TYPE_ARGS,      "revisions",       0, &revisions, 0,
	  CLI_OPT_USAGE_DEFAULT,  "revs",           "the revision range(s) to consider" },
	{ CLI_OPT_TYPE_LITERAL },
	{ CLI_OPT_TYPE_ARG,       "arg",             0, &filename, 0,
	  CLI_OPT_USAGE_REQUIRED, "file",           "the file to blame" },

	{ 0 }
};

typedef git_array_t(git_blame_line_range) blame_range_array;

/* What porcelain output needs to know about a commit. */
typedef struct {
	const char *path;
	bool multiple_paths;
	bool shown;
} blame_commit;

GIT_HASHSET_OID_SETUP(blame_commitset);
GIT_HASHMAP_OID_SETUP(blame_commitmap, blame_commit);

static void print_help(void)
{
	cli_opt_usage_fprint(stdout, PROGRAM_NAME, COMMAND_NAME, opts, 0);
	printf("\n");

	printf("Show the origin of each line of a file.\n");
	printf("\n");

	printf("Options:\n");

	cli_opt_help_fprint(stdout, opts);
}

/* The commits in `range` must be kept for as long as `blame_opts` is used. */
static int parse_revisions(
	git_blame_options *blame_opts,
	git_revision_range *range,
	git_repository *repo,
	char **revs,
	size_t revs_len)
{
	if (git_revparse_many(range, repo, (const char **)revs, revs_len) < 0)
		return cli_error_git();

	if (range->include.count > 1)
		return cli_error_usage("more than one revision given");

	if (range->include.count)
		git_oid_cpy(&blame_opts->newest_commit, &range->include.ids[0]);

	blame_opts->oldest_commits = range->exclude.ids;
	blame_opts->oldest_commits_len = range->exclude.count;
	return 0;
}

static size_t count_values(char * const *values)
{
	size_t count = 0;

	while (values[count])
		count++;

	return count;
}

/*
 * The score given with the last -M<num> or -C<num>.  Like core git,
 * anything but a number is 0, which is the default score.
 */
static uint16_t last_score(char * const *values)
{
	const char *score = NULL, *digit;
	size_t number = 0, i;

	for (i = 0; values[i]; i++) {
		if (*values[i])
			score = values[i];
	}

	if (!score)
		return 0;

	for (digit = score; *digit; digit++) {
		if (!git__isdigit(*digit))
			return 0;

		number = (number * 10) + (size_t)(*digit - '0');

		if (number > UINT16_MAX)
			number = UINT16_MAX;
	}

	return (uint16_t)number;
}

/*
 * Each -C looks harder for copies, and -C finds moves, too.  The score
 * is the last one given.
 */
static void set_copy_flags(git_blame_options *blame_opts)
{
	size_t copy_count = count_values(copy_args);

	if (copy_count >= 3)
		blame_opts->flags |= GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES;
	else if (copy_count == 2)
		blame_opts->flags |= GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES;
	else if (copy_count == 1)
		blame_opts->flags |= GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES;
	else if (move_args[0])
		blame_opts->flags |= GIT_BLAME_TRACK_COPIES_SAME_FILE;

	blame_opts->min_match_characters = last_score(move_args);
	blame_opts->min_copy_characters = last_score(copy_args);
}

/* Like core git, a relative path is from the top of the working directory. */
static int contents_disk_path(git_str *out, git_repository *repo)
{
	return git_fs_path_join_unrooted(out, contents_path,
		git_repository_workdir(repo), NULL);
}

/*
 * Blame the contents given with --contents, a file or "-" for standard
 * input, which is in `input`.
 */
static int blame_contents(
	git_blame **out,
	git_repository *repo,
	const char *path,
	const git_str *input,
	git_blame_options *blame_opts)
{
	git_str disk_path = GIT_STR_INIT;
	int error;

	if (!strcmp(contents_path, "-")) {
		blame_opts->contents_source = "standard input";

		return git_blame_file_from_buffer(out, repo, path,
			input->ptr, input->size, blame_opts);
	}

	blame_opts->contents_source = contents_path;

	if ((error = contents_disk_path(&disk_path, repo)) == 0)
		error = git_blame_file_from_disk(out, repo, path,
			disk_path.ptr, blame_opts);

	git_str_dispose(&disk_path);
	return error;
}

/* Load the file from the commit that will be blamed. */
static int load_committed(
	git_buf *out,
	git_repository *repo,
	const char *path,
	const git_oid *newest_commit)
{
	git_object *commit = NULL, *blob = NULL;
	int error;

	if (git_oid_is_zero(newest_commit))
		error = git_revparse_single(&commit, repo, "HEAD");
	else
		error = git_object_lookup(&commit, repo, newest_commit, GIT_OBJECT_COMMIT);

	if (error == 0 &&
	    (error = git_object_lookup_bypath(&blob, commit, path, GIT_OBJECT_BLOB)) == 0)
		error = git_filter_list_apply_to_buffer(out, NULL,
			git_blob_rawcontent((git_blob *)blob),
			(size_t)git_blob_rawsize((git_blob *)blob));

	git_object_free(blob);
	git_object_free(commit);
	return error;
}

/* Load a file from the working directory; a link's contents are its target. */
static int load_workdir(
	git_buf *out,
	git_repository *repo,
	const char *path,
	git_filter_list *filters)
{
	git_str disk_path = GIT_STR_INIT;
	char target[GIT_PATH_MAX];
	struct stat st;
	ssize_t target_len;
	int error;

	if ((error = git_str_joinpath(&disk_path,
			git_repository_workdir(repo), path)) < 0)
		goto done;

	if (p_lstat(disk_path.ptr, &st) == 0 && S_ISLNK(st.st_mode)) {
		if ((target_len = p_readlink(disk_path.ptr, target, sizeof(target))) < 0) {
			git_error_set(GIT_ERROR_OS, "could not read symlink '%s'", path);
			error = -1;
			goto done;
		}

		error = git_filter_list_apply_to_buffer(out, NULL,
			target, (size_t)target_len);
	} else {
		error = git_filter_list_apply_to_file(out, filters, repo, disk_path.ptr);
	}

done:
	git_str_dispose(&disk_path);
	return error;
}

/* Load the contents that will be blamed, to find the lines that -L names. */
static int load_contents(
	git_buf *out,
	git_repository *repo,
	const char *path,
	const git_str *input,
	const git_oid *newest_commit)
{
	git_filter_list *filters = NULL;
	git_str disk_path = GIT_STR_INIT;
	int error;

	if (!contents_path &&
	    (!git_oid_is_zero(newest_commit) || git_repository_is_bare(repo)))
		return load_committed(out, repo, path, newest_commit);

	if ((error = git_filter_list_load(&filters, repo, NULL, path,
			GIT_FILTER_TO_ODB, GIT_FILTER_ALLOW_UNSAFE)) < 0)
		goto done;

	if (!contents_path)
		error = load_workdir(out, repo, path, filters);
	else if (!strcmp(contents_path, "-"))
		error = git_filter_list_apply_to_buffer(out, filters,
			input->ptr, input->size);
	else if ((error = contents_disk_path(&disk_path, repo)) == 0)
		error = git_filter_list_apply_to_file(out, filters, repo, disk_path.ptr);

done:
	git_filter_list_free(filters);
	git_str_dispose(&disk_path);
	return error;
}

/* Find the lines that each -L names; a search begins after the last range. */
static int resolve_ranges(
	blame_range_array *ranges,
	git_repository *repo,
	const char *path,
	const git_str *input,
	const git_oid *newest_commit)
{
	git_buf contents = GIT_BUF_INIT;
	git_linespec *spec = NULL;
	git_blame_line_range *range;
	size_t anchor = 1, i;
	int error, ret = 0;

	if (!line_args[0])
		return 0;

	if (load_contents(&contents, repo, path, input, newest_commit) < 0) {
		ret = cli_error_git();
		goto done;
	}

	for (i = 0; line_args[i]; i++) {
		git_linespec_free(spec);

		if ((error = git_linespec_parse(&spec, line_args[i])) == GIT_EINVALIDSPEC) {
			ret = cli_error_usage("%s", git_error_last()->message);
			goto done;
		} else if (error < 0) {
			ret = cli_error_git();
			goto done;
		}

		if (git_linespec_path(spec)) {
			ret = cli_error_usage("-L '%s': the range cannot have a path", line_args[i]);
			goto done;
		}

		if ((range = git_array_alloc(*ranges)) == NULL ||
		    git_linespec_resolve_from_buffer(&range->start, &range->end,
				spec, repo, contents.ptr, contents.size, path, anchor) < 0) {
			ret = cli_error_git();
			goto done;
		}

		anchor = range->end + 1;
	}

done:
	git_linespec_free(spec);
	git_buf_dispose(&contents);
	return ret;
}

static bool can_encode(const char *encoding)
{
	git_str encoded = GIT_STR_INIT;
	int error;

	if (git_encoding_equal(encoding, "UTF-8"))
		return true;

	error = git_encoding_convert(&encoded, &converter, "", 0, encoding, "UTF-8");

	git_str_dispose(&encoded);
	return error != GIT_ENOTSUPPORTED;
}

/*
 * Convert a commit's text from UTF-8, using `buf` to hold it. Like core
 * git, show text that can't be converted as it is.
 */
static const char *encode_text(git_str *buf, const char *text)
{
	if (!output_encoding || git_encoding_equal(output_encoding, "UTF-8"))
		return text;

	git_str_clear(buf);

	if (git_encoding_convert_for_display(buf, &converter, text, strlen(text),
			output_encoding, "UTF-8") < 0) {
		git_error_clear();
		return text;
	}

	return buf->ptr;
}

/* The columns that the author's name or email address takes. */
static int author_width(const git_signature *author)
{
	const char *name = show_email ? author->email : author->name;
	int width = (int)git_utf8_width(name, strlen(name));

	return show_email ? width + 2 : width;
}

static int decimal_width(size_t number)
{
	int width = 1;

	while (number >= 10) {
		number /= 10;
		width++;
	}

	return width;
}

/* The length that the library abbreviates a commit's id to. */
static int abbrev_width(size_t *out, git_repository *repo, const git_oid *id)
{
	git_commit *commit = NULL;
	git_buf short_id = GIT_BUF_INIT;
	int error = 0;

	if (git_commit_lookup(&commit, repo, id) < 0 ||
	    git_object_short_id(&short_id, (git_object *)commit) < 0)
		error = cli_error_git();
	else
		*out = short_id.size;

	git_buf_dispose(&short_id);
	git_commit_free(commit);
	return error;
}

typedef struct {
	bool show_name;
	size_t path;
	size_t author;
	size_t start_line;
	size_t final_line;
	size_t oid;
} column_widths;

static int calculate_widths(
	column_widths *out,
	git_repository *repo,
	git_blame *blame,
	const char *path)
{
	blame_commitset seen = GIT_HASHSET_INIT;
	const git_blame_hunk *hunk;
	const git_signature *author;
	const git_oid *id;
	git_oid head_id;
	size_t abbrev = 0, unique = 0, len, i;
	int32_t number;
	bool has_mark = false;
	int error = 0;

	memset(out, 0, sizeof(*out));
	out->show_name = show_name;

	if (abbrev_str) {
		if (git_config_parse_int32(&number, abbrev_str) < 0 || number < 0) {
			error = cli_error_usage("invalid abbreviation '%s'", abbrev_str);
			goto done;
		}

		if (number == 0 || number > (int32_t)id_hexsize)
			abbrev = id_hexsize;
		else
			abbrev = max(number, BLAME_MINIMUM_ABBREV);
	}

	for (i = 0; i < git_blame_hunkcount(blame); i++) {
		hunk = git_blame_hunk_byindex(blame, i);
		id = &hunk->final_commit_id;

		if (strcmp(hunk->orig_path, path) != 0)
			out->show_name = true;

		if (hunk->boundary && !blank_boundary)
			has_mark = true;

		len = strlen(hunk->orig_path);
		out->path = max(out->path, len);

		if (!blame_commitset_contains(&seen, id)) {
			author = hunk->final_signature;

			if (blame_commitset_add(&seen, id) < 0) {
				error = cli_error_git();
				goto done;
			}

			len = author_width(author);
			out->author = max(out->author, len);

			if (!abbrev_str && !git_oid_is_zero(id)) {
				if ((error = abbrev_width(&unique, repo, id)) != 0)
					goto done;

				if (unique > abbrev)
					abbrev = unique;
			}
		}

		len = decimal_width(hunk->orig_start_line_number + hunk->lines_in_hunk - 1);
		out->start_line = max(out->start_line, len);

		len = decimal_width(hunk->final_start_line_number + hunk->lines_in_hunk - 1);
		out->final_line = max(out->final_line, len);
	}

	/* With no commits to abbreviate, uncommitted ids are as wide as HEAD's. */
	if (!abbrev) {
		if (git_reference_name_to_id(&head_id, repo, "HEAD") < 0)
			abbrev = BLAME_DEFAULT_ABBREV;
		else if ((error = abbrev_width(&abbrev, repo, &head_id)) != 0)
			goto done;
	}

	/* Leave room for a boundary's "^", but only if there is one. */
	if (has_mark && abbrev < id_hexsize)
		abbrev++;

	out->oid = abbrev;

done:
	blame_commitset_dispose(&seen);
	return error;
}

static int format_date(git_str *out, const git_time *when)
{
	int error;

	if (raw_time) {
		if ((error = git_str_printf(out, "%" PRId64 " ", (int64_t)when->time)) == 0)
			error = git_date_offset_fmt(out, when->offset, when->sign);
	} else {
		error = git_date_iso8601_fmt(out, when->time, when->offset);
	}

	return error < 0 ? cli_error_git() : 0;
}

static void print_line(const git_blame_line *line)
{
	fwrite(line->ptr, 1, line->len, stdout);
	putchar('\n');
}

static int print_standard(
	git_repository *repo,
	git_blame *blame,
	const char *path)
{
	column_widths widths;
	const git_blame_hunk *hunk;
	const git_signature *author;
	const git_blame_line *line;
	const char *name;
	char hex[GIT_OID_MAX_HEXSIZE + 1];
	git_str date = GIT_STR_INIT, encoded = GIT_STR_INIT;
	size_t id_len, padding, i, j;
	int error;

	if ((error = calculate_widths(&widths, repo, blame, path)) != 0)
		return error;

	id_len = long_hash ? id_hexsize : widths.oid;

	for (i = 0; i < git_blame_hunkcount(blame); i++) {
		hunk = git_blame_hunk_byindex(blame, i);
		author = hunk->final_signature;
		name = encode_text(&encoded, show_email ? author->email : author->name);
		padding = widths.author - author_width(author);

		git_str_clear(&date);

		if (!no_author && (error = format_date(&date, &author->when)) != 0)
			goto done;

		git_oid_tostr(hex, sizeof(hex), &hunk->final_commit_id);

		for (j = 0; j < hunk->lines_in_hunk; j++) {
			if (hunk->boundary && blank_boundary)
				printf("%*s", (int)id_len, "");
			else if (hunk->boundary)
				printf("^%.*s", (int)(id_len - 1), hex);
			else
				printf("%.*s", (int)id_len, hex);

			if (widths.show_name)
				printf(" %-*.*s", (int)widths.path,
					(int)widths.path, hunk->orig_path);

			if (show_number)
				printf(" %*" PRIuZ, (int)widths.start_line,
					hunk->orig_start_line_number + j);

			if (!no_author) {
				if (show_email)
					printf(" (<%s>%*s", name, (int)padding, "");
				else
					printf(" (%s%*s", name, (int)padding, "");

				printf(" %10s", date.ptr);
			}

			printf(" %*" PRIuZ ") ", (int)widths.final_line,
				hunk->final_start_line_number + j);

			if ((line = git_blame_line_byindex(blame, hunk->final_start_line_number + j)) == NULL) {
				error = cli_error_git();
				goto done;
			}

			print_line(line);
		}
	}

done:
	git_str_dispose(&encoded);
	git_str_dispose(&date);
	return error;
}

static int print_path(const char *path)
{
	git_str quoted = GIT_STR_INIT;

	if (git_str_puts(&quoted, path) < 0 || git_str_quote(&quoted) < 0) {
		git_str_dispose(&quoted);
		return cli_error_git();
	}

	printf("%s\n", quoted.ptr);
	git_str_dispose(&quoted);
	return 0;
}

static int print_signature(const char *prefix, const git_signature *sig)
{
	git_str offset = GIT_STR_INIT, encoded = GIT_STR_INIT;

	if (git_date_offset_fmt(&offset, sig->when.offset, sig->when.sign) < 0)
		return cli_error_git();

	printf("%s %s\n", prefix, encode_text(&encoded, sig->name));
	printf("%s-mail <%s>\n", prefix, encode_text(&encoded, sig->email));
	printf("%s-time %" PRId64 "\n", prefix, (int64_t)sig->when.time);
	printf("%s-tz %s\n", prefix, offset.ptr);

	git_str_dispose(&encoded);
	git_str_dispose(&offset);
	return 0;
}

static int print_porcelain_details(
	const git_blame_hunk *hunk,
	bool details,
	bool filename)
{
	git_str encoded = GIT_STR_INIT;
	int error;

	if (details) {
		if ((error = print_signature("author", hunk->final_signature)) != 0 ||
		    (error = print_signature("committer", hunk->final_committer)) != 0)
			return error;

		printf("summary %s\n", encode_text(&encoded, hunk->summary));
		git_str_dispose(&encoded);

		if (hunk->boundary)
			printf("boundary\n");
	}

	if (details || filename) {
		if (hunk->previous_path) {
			printf("previous %s ",
				git_oid_tostr_s(&hunk->previous_commit_id));

			if ((error = print_path(hunk->previous_path)) != 0)
				return error;
		}

		printf("filename ");

		if ((error = print_path(hunk->orig_path)) != 0)
			return error;
	}

	return 0;
}

static int print_porcelain(git_blame *blame)
{
	blame_commitmap commits = GIT_HASHMAP_INIT;
	blame_commit commit;
	const git_blame_hunk *hunk;
	const git_blame_line *line;
	const git_oid *id;
	char hex[GIT_OID_MAX_HEXSIZE + 1];
	bool details;
	size_t i, j;
	int error = 0;

	/* A commit blamed for lines of more than one file names its file each time. */
	for (i = 0; i < git_blame_hunkcount(blame); i++) {
		hunk = git_blame_hunk_byindex(blame, i);
		id = &hunk->final_commit_id;

		if (blame_commitmap_get(&commit, &commits, id) == 0) {
			if (strcmp(commit.path, hunk->orig_path) != 0)
				commit.multiple_paths = true;
		} else {
			memset(&commit, 0, sizeof(commit));
			commit.path = hunk->orig_path;
		}

		if (blame_commitmap_put(&commits, id, commit) < 0) {
			error = cli_error_git();
			goto done;
		}
	}

	for (i = 0; i < git_blame_hunkcount(blame); i++) {
		hunk = git_blame_hunk_byindex(blame, i);
		id = &hunk->final_commit_id;

		if (blame_commitmap_get(&commit, &commits, id) < 0) {
			error = cli_error_git();
			goto done;
		}

		details = line_porcelain || !commit.shown;
		commit.shown = true;

		if (blame_commitmap_put(&commits, id, commit) < 0) {
			error = cli_error_git();
			goto done;
		}

		/* Not git_oid_tostr_s: printing the details reuses its buffer. */
		git_oid_tostr(hex, sizeof(hex), id);

		for (j = 0; j < hunk->lines_in_hunk; j++) {
			printf("%s %" PRIuZ " %" PRIuZ, hex,
				hunk->orig_start_line_number + j, hunk->final_start_line_number + j);

			if (!j) {
				printf(" %" PRIuZ "\n", hunk->lines_in_hunk);

				if ((error = print_porcelain_details(hunk,
						details, commit.multiple_paths)) != 0)
					goto done;
			} else {
				printf("\n");

				if (line_porcelain &&
				    (error = print_porcelain_details(hunk,
						true, true)) != 0)
					goto done;
			}

			if ((line = git_blame_line_byindex(blame, hunk->final_start_line_number + j)) == NULL) {
				error = cli_error_git();
				goto done;
			}

			putchar('\t');
			print_line(line);
		}
	}

done:
	blame_commitmap_dispose(&commits);
	return error;
}

static int read_config_defaults(git_repository *repo)
{
	git_config *config;

	if (git_repository_config_snapshot(&config, repo) < 0)
		return cli_error_git();

	if (show_root < 0 &&
	    git_config_get_bool(&show_root, config, "blame.showroot") < 0)
		show_root = 0;

	if (show_email < 0 &&
	    git_config_get_bool(&show_email, config, "blame.showemail") < 0)
		show_email = 0;

	if (!blank_boundary &&
	    git_config_get_bool(&blank_boundary, config, "blame.blankboundary") < 0)
		blank_boundary = 0;

	if (encoding_arg)
		output_encoding = encoding_arg;
	else if (git_config_get_string_buf(&config_encoding, config, "i18n.logoutputencoding") == 0 ||
	         git_config_get_string_buf(&config_encoding, config, "i18n.commitencoding") == 0)
		output_encoding = config_encoding.ptr;

	/* Like core git, don't convert to an encoding that isn't known. */
	if (!*output_encoding || !strcmp(output_encoding, "none") ||
	    !can_encode(output_encoding))
		output_encoding = NULL;

	git_error_clear();
	git_config_free(config);
	return 0;
}

int cmd_blame(int argc, char **argv)
{
	cli_repository_open_options open_opts = { argv + 1, argc - 1 };
	git_blame_options blame_opts = GIT_BLAME_OPTIONS_INIT;
	git_repository *repo = NULL;
	git_str path = GIT_STR_INIT;
	git_str input = GIT_STR_INIT;
	blame_range_array ranges = GIT_ARRAY_INIT;
	git_revision_range revision_range = {{0}};
	git_blame *blame = NULL;
	cli_opt opt;
	int error, ret = 0;

	blame_opts.flags |= GIT_BLAME_USE_MAILMAP;

	if (cli_opt_parse(&opt, opts, argv + 1, argc - 1, CLI_OPT_PARSE_GNU))
		return cli_opt_usage_error(COMMAND_NAME, opts, &opt);

	if (cli_opt__show_help) {
		print_help();
		return 0;
	}

	if (ignore_whitespace)
		blame_opts.flags |= GIT_BLAME_IGNORE_WHITESPACE;

	if (first_parent)
		blame_opts.flags |= GIT_BLAME_FIRST_PARENT;

	set_copy_flags(&blame_opts);

	if (cli_repository_open(&repo, &open_opts) < 0) {
		ret = cli_error_git();
		goto done;
	}

	id_hexsize = cli_oid_hexsize(git_repository_oid_type(repo));

	if ((ret = read_config_defaults(repo)) != 0)
		goto done;

	if (show_root)
		blame_opts.flags |= GIT_BLAME_ROOT_NOT_BOUNDARY;

	if (!output_encoding)
		blame_opts.flags |= GIT_BLAME_RAW_TEXT;

	if ((ret = parse_revisions(&blame_opts, &revision_range, repo,
			revisions, opt.args_len)) != 0)
		goto done;

	if ((ret = cli_resolve_path(&path, repo, filename)) != 0)
		goto done;

	if (contents_path && !strcmp(contents_path, "-") &&
	    git_futils_readbuffer_fd_full(&input, fileno(stdin)) < 0) {
		ret = cli_error_git();
		goto done;
	}

	if ((ret = resolve_ranges(&ranges, repo, path.ptr, &input,
			&blame_opts.newest_commit)) != 0)
		goto done;

	blame_opts.ranges = ranges.ptr;
	blame_opts.ranges_len = ranges.size;

	error = contents_path ?
		blame_contents(&blame, repo, path.ptr, &input, &blame_opts) :
		git_blame_file(&blame, repo, path.ptr, &blame_opts);

	if (error < 0) {
		ret = cli_error_git();
		goto done;
	}

	if (porcelain || line_porcelain)
		ret = print_porcelain(blame);
	else
		ret = print_standard(repo, blame, path.ptr);

done:
	git_blame_free(blame);
	git_array_clear(ranges);
	git_revision_range_dispose(&revision_range);
	git_encoding_converter_dispose(&converter);
	git_buf_dispose(&config_encoding);

	git_str_dispose(&input);
	git_str_dispose(&path);
	git_repository_free(repo);
	return ret;
}
