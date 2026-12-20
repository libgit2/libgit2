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
#include "hashmap.h"
#include "array.h"
#include "utf8.h"

#define COMMAND_NAME "blame"

#define BLAME_MINIMUM_ABBREV 4
#define BLAME_DEFAULT_ABBREV 7

static char **args;
static char *contents_path, *abbrev_str;
static int porcelain, line_porcelain;
static int show_name, show_number, no_author, show_email;
static int long_hash, raw_time, blank_boundary, show_root;
static int ignore_whitespace, first_parent;
static int move_count, copy_count;

static const cli_opt_spec opts[] = {
	CLI_COMMON_OPT,

	{ CLI_OPT_TYPE_SWITCH,    "porcelain",      'p', &porcelain, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show machine readable output" },
	{ CLI_OPT_TYPE_SWITCH,    "line-porcelain",  0,  &line_porcelain, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "show individual lines in machine readable output" },
	{ CLI_OPT_TYPE_VALUE,      NULL,            'L', NULL, 0,
	  CLI_OPT_USAGE_DEFAULT,  "start,end",      "blame only the given line range (may be repeated)" },
	{ CLI_OPT_TYPE_ACCUMULATOR, NULL,           'M', &move_count, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "find lines moved within the file" },
	{ CLI_OPT_TYPE_ACCUMULATOR, NULL,           'C', &copy_count, 1,
	  CLI_OPT_USAGE_DEFAULT,   NULL,            "find lines moved or copied from other files (repeat to look harder)" },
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
	{ CLI_OPT_TYPE_LITERAL },
	{ CLI_OPT_TYPE_ARGS,      "args",            0,  &args, 0,
	  CLI_OPT_USAGE_REQUIRED, "file",           "the file to blame, after the revision or range to blame it in, if any" },

	{ 0 }
};

/* A range of lines to blame: 1-based, inclusive. */
typedef struct {
	size_t start;
	size_t end;
} blame_range;

/* The final contents of the file, as one line per entry. */
typedef struct {
	git_blame *blame;
	size_t count;
} blame_lines;

/* A run of lines from one hunk, in final line order. */
typedef struct {
	const git_blame_hunk *hunk;
	git_blame *blame;
	size_t start;         /* final line, 1-based */
	size_t count;
	size_t orig_start;    /* original line, 1-based */
	bool boundary;
} blame_entry;

typedef git_array_t(blame_entry) blame_entry_array;

/* Who to blame for lines that are not committed. */
typedef struct {
	git_signature *who;
	char *summary;
} uncommitted_info;

typedef struct {
	blame_range *ranges;
	size_t ranges_len;
	size_t ranges_alloc;

	uint16_t move_score;
	uint16_t copy_score;
	bool has_move_score;
	bool has_copy_score;
} parsed_args;

GIT_INLINE(uint32_t) oid_hashcode(const git_oid *oid)
{
	uint32_t hash;
	memcpy(&hash, oid->id, sizeof(uint32_t));
	return hash;
}

GIT_HASHSET_SETUP(blame_commitset, const git_oid *, oid_hashcode, git_oid_equal);
GIT_HASHMAP_SETUP(blame_pathmap, const git_oid *, const char *, oid_hashcode, git_oid_equal);

static void print_help(void)
{
	cli_opt_usage_fprint(stdout, PROGRAM_NAME, COMMAND_NAME, opts, 0);
	printf("\n");

	printf("Show the origin of each line of a file.\n");
	printf("\n");

	printf("Options:\n");

	cli_opt_help_fprint(stdout, opts);
}

/*
 * Git takes `-M<num>` and `-C<num>`, with the number attached and
 * optional, and `-C` may be repeated.  Pull the number out here so that
 * the option parser sees a plain `-M` or `-C`.
 */
static int parse_score_args(parsed_args *out, char **argv, int argc)
{
	static char move_arg[] = "-M", copy_arg[] = "-C";
	int i;

	for (i = 0; i < argc; i++) {
		const char *arg = argv[i], *num;
		uint16_t *score;
		bool *has_score;
		int32_t val;

		if (!strcmp(arg, "--"))
			break;

		if (arg[0] != '-' || (arg[1] != 'M' && arg[1] != 'C') || !arg[2])
			continue;

		for (num = &arg[2]; *num; num++)
			if (!git__isdigit(*num))
				break;

		if (*num)
			continue;

		if (git__strntol32(&val, &arg[2], strlen(&arg[2]), NULL, 10) < 0 ||
		    val < 0 || val > UINT16_MAX)
			return cli_error_usage("invalid score '%s'", arg);

		if (arg[1] == 'M') {
			score = &out->move_score;
			has_score = &out->has_move_score;
			argv[i] = move_arg;
		} else {
			score = &out->copy_score;
			has_score = &out->has_copy_score;
			argv[i] = copy_arg;
		}

		*score = (uint16_t)val;
		*has_score = true;
	}

	return 0;
}

static int parse_line_number(size_t *out, const char **str)
{
	const char *start = *str;
	size_t n = 0;

	while (git__isdigit(**str)) {
		if (n > (SIZE_MAX - 9) / 10)
			return -1;

		n = (n * 10) + (size_t)(**str - '0');
		(*str)++;
	}

	*out = n;
	return (*str == start) ? -1 : 0;
}

/*
 * Parse a line range as git does: `<start>,<end>`, `<start>,+<count>`,
 * `<start>,-<count>`, `<start>` (to the end of the file) or `,<end>`
 * (from the start).  Regular expressions and function names are not
 * supported.
 */
static int parse_range(blame_range *out, const char *spec)
{
	const char *p = spec;
	size_t start = 1, end = 0, n;

	if (*p == '/' || *p == ':' || *p == '^')
		return cli_error_usage("-L '%s': only line numbers are supported", spec);

	if (*p != ',') {
		if (parse_line_number(&start, &p) < 0)
			goto invalid;

		if (start == 0)
			return cli_error_usage("-L invalid line number: 0");
	}

	if (*p == ',') {
		p++;

		if (!*p) {
			end = 0;
		} else if (*p == '+' || *p == '-') {
			char op = *p++;

			if (parse_line_number(&n, &p) < 0)
				goto invalid;

			if (op == '+') {
				end = n ? start + n - 1 : start;
			} else {
				end = start;
				start = (n && n < start) ? start - n + 1 : 1;
			}
		} else {
			if (parse_line_number(&end, &p) < 0)
				goto invalid;

			if (end == 0)
				return cli_error_usage("-L invalid line number: 0");

			if (end < start) {
				size_t t = start;
				start = end;
				end = t;
			}
		}
	}

	if (*p)
		goto invalid;

	out->start = start;
	out->end = end;
	return 0;

invalid:
	return cli_error_usage("-L invalid line range: '%s'", spec);
}

static int collect_range(cli_opt *opt, void *payload)
{
	parsed_args *parsed = payload;
	blame_range range;
	int error;

	if (opt->status != CLI_OPT_STATUS_OK || !opt->spec ||
	    opt->spec->alias != 'L' || !opt->value)
		return 0;

	if ((error = parse_range(&range, opt->value)) != 0)
		return error;

	if (parsed->ranges_len == parsed->ranges_alloc) {
		size_t alloc = parsed->ranges_alloc ? parsed->ranges_alloc * 2 : 4;
		blame_range *r = git__reallocarray(parsed->ranges, alloc, sizeof(blame_range));

		if (!r)
			return cli_error_git();

		parsed->ranges = r;
		parsed->ranges_alloc = alloc;
	}

	parsed->ranges[parsed->ranges_len++] = range;
	return 0;
}

static int range_cmp(const void *a, const void *b)
{
	const blame_range *x = a, *y = b;

	if (x->start != y->start)
		return x->start < y->start ? -1 : 1;

	return 0;
}

/* Resolve open-ended ranges, then sort them and merge any that touch. */
static int normalize_ranges(
	parsed_args *parsed,
	const char *path,
	size_t line_count)
{
	size_t i, o = 0;

	for (i = 0; i < parsed->ranges_len; i++) {
		blame_range *r = &parsed->ranges[i];

		if (r->start > line_count && !(r->start == 1 && line_count == 0))
			return cli_error("file %s has only %" PRIuZ " line%s",
				path, line_count, line_count == 1 ? "" : "s");

		if (!r->end || r->end > line_count)
			r->end = line_count;
	}

	qsort(parsed->ranges, parsed->ranges_len, sizeof(blame_range), range_cmp);

	for (i = 0; i < parsed->ranges_len; i++) {
		if (o && parsed->ranges[i].start <= parsed->ranges[o - 1].end + 1) {
			if (parsed->ranges[i].end > parsed->ranges[o - 1].end)
				parsed->ranges[o - 1].end = parsed->ranges[i].end;
		} else {
			parsed->ranges[o++] = parsed->ranges[i];
		}
	}

	parsed->ranges_len = o;
	return 0;
}

/* Map the revision arguments onto the newest and oldest commits. */
static int resolve_revisions(
	git_blame_options *blame_opts,
	bool *has_rev,
	git_repository *repo,
	char **revs,
	size_t revs_len)
{
	git_revspec spec;
	size_t i;
	int error = 0;

	*has_rev = false;

	for (i = 0; i < revs_len; i++) {
		git_object *newest = NULL, *oldest = NULL;
		bool negative = (revs[i][0] == '^' && revs[i][1]);

		/* "^<rev>" excludes a commit; the library parses only "<rev>". */
		if (git_revparse(&spec, repo, negative ? revs[i] + 1 : revs[i]) < 0)
			return cli_error_git();

		if (spec.flags & GIT_REVSPEC_MERGE_BASE) {
			git_object_free(spec.from);
			git_object_free(spec.to);
			return cli_error_usage("symmetric difference '%s' is not supported", revs[i]);
		}

		if (negative && !(spec.flags & GIT_REVSPEC_SINGLE)) {
			git_object_free(spec.from);
			git_object_free(spec.to);
			return cli_error_usage("invalid revision '%s'", revs[i]);
		} else if (spec.flags & GIT_REVSPEC_RANGE) {
			oldest = spec.from;
			newest = spec.to;
		} else if (negative) {
			oldest = spec.from;
		} else {
			newest = spec.from;
		}

		if (newest) {
			git_object *commit;

			if (*has_rev) {
				error = cli_error_usage("more than one revision given");
			} else if (git_object_peel(&commit, newest, GIT_OBJECT_COMMIT) < 0) {
				error = cli_error_git();
			} else {
				git_oid_cpy(&blame_opts->newest_commit, git_object_id(commit));
				git_object_free(commit);
				*has_rev = true;
			}
		}

		if (!error && oldest) {
			git_object *commit;

			if (!git_oid_is_zero(&blame_opts->oldest_commit)) {
				error = cli_error_usage("more than one boundary given");
			} else if (git_object_peel(&commit, oldest, GIT_OBJECT_COMMIT) < 0) {
				error = cli_error_git();
			} else {
				git_oid_cpy(&blame_opts->oldest_commit, git_object_id(commit));
				git_object_free(commit);
			}
		}

		git_object_free(spec.from);
		git_object_free(spec.to);

		if (error)
			return error;
	}

	return 0;
}

static void set_copy_flags(git_blame_options *blame_opts, parsed_args *parsed)
{
	if (copy_count >= 3)
		blame_opts->flags |= GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES;
	else if (copy_count == 2)
		blame_opts->flags |= GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES;
	else if (copy_count == 1)
		blame_opts->flags |= GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES;
	else if (move_count)
		blame_opts->flags |= GIT_BLAME_TRACK_COPIES_SAME_FILE;

	if (parsed->has_move_score)
		blame_opts->min_match_characters = parsed->move_score;

	if (parsed->has_copy_score)
		blame_opts->min_copy_characters = parsed->copy_score;
}

static int read_contents(
	git_str *out,
	git_repository *repo,
	const char *repo_path,
	const char *given_path)
{
	git_filter_list *filters = NULL;
	git_buf filtered = GIT_BUF_INIT;
	git_str full_path = GIT_STR_INIT;
	struct stat st;
	int error = 0;

	if (given_path && !strcmp(given_path, "-")) {
		if (git_futils_readbuffer_fd_full(out, fileno(stdin)) < 0)
			return cli_error_git();

		return 0;
	}

	if (given_path) {
		if (git_str_puts(&full_path, given_path) < 0) {
			error = cli_error_git();
			goto done;
		}
	} else if (git_str_joinpath(&full_path,
			git_repository_workdir(repo), repo_path) < 0) {
		error = cli_error_git();
		goto done;
	}

	if (p_lstat(full_path.ptr, &st) < 0) {
		error = cli_error("cannot stat '%s'", full_path.ptr);
		goto done;
	}

	if (S_ISLNK(st.st_mode)) {
		char target[GIT_PATH_MAX];
		ssize_t len = p_readlink(full_path.ptr, target, sizeof(target));

		if (len < 0 || (size_t)len >= sizeof(target) ||
		    git_str_put(out, target, (size_t)len) < 0)
			error = cli_error("cannot read link '%s'", full_path.ptr);

		goto done;
	}

	if (git_filter_list_load(&filters, repo, NULL, repo_path,
			GIT_FILTER_TO_ODB, GIT_FILTER_DEFAULT) < 0) {
		error = cli_error_git();
		goto done;
	}

	if (filters) {
		if (git_filter_list_apply_to_file(&filtered, filters,
				repo, full_path.ptr) < 0 ||
		    git_str_put(out, filtered.ptr, filtered.size) < 0)
			error = cli_error_git();
	} else if (git_futils_readbuffer(out, full_path.ptr) < 0) {
		error = cli_error_git();
	}

done:
	git_filter_list_free(filters);
	git_buf_dispose(&filtered);
	git_str_dispose(&full_path);
	return error;
}

static int uncommitted_info_init(
	uncommitted_info *info,
	const char *path,
	const char *given_path)
{
	const char *name = given_path ? "External file (--contents)" : "Not Committed Yet";
	const char *email = given_path ? "external.file" : "not.committed.yet";
	const char *from = !given_path ? path :
		!strcmp(given_path, "-") ? "standard input" : given_path;
	git_str summary = GIT_STR_INIT;

	if (git_signature_now(&info->who, name, email) < 0 ||
	    git_str_printf(&summary, "Version of %s from %s", path, from) < 0)
		return cli_error_git();

	info->summary = git_str_detach(&summary);
	return 0;
}

static void uncommitted_info_dispose(uncommitted_info *info)
{
	git_signature_free(info->who);
	git__free(info->summary);
}

static int entries_add(
	blame_entry_array *entries,
	git_blame *blame,
	size_t start,
	size_t end,
	git_repository *repo)
{
	size_t line = start;

	while (line <= end) {
		const git_blame_hunk *hunk = git_blame_hunk_byline(blame, line);
		blame_entry *entry;
		size_t hunk_end;

		if (!hunk) {
			git_error_set(GIT_ERROR_INVALID, "no blame for line %" PRIuZ, line);
			return cli_error_git();
		}

		hunk_end = hunk->final_start_line_number + hunk->lines_in_hunk - 1;

		if ((entry = git_array_alloc(*entries)) == NULL)
			return cli_error_git();

		entry->hunk = hunk;
		entry->blame = blame;
		entry->start = line;
		entry->count = (hunk_end < end ? hunk_end : end) - line + 1;
		entry->orig_start = hunk->orig_start_line_number +
			(line - hunk->final_start_line_number);
		entry->boundary = hunk->boundary;

		/* With --root, a root commit is not a boundary. */
		if (entry->boundary && show_root) {
			git_commit *commit;

			if (git_commit_lookup(&commit, repo, &hunk->final_commit_id) < 0)
				return cli_error_git();

			if (git_commit_parentcount(commit) == 0)
				entry->boundary = false;

			git_commit_free(commit);
		}

		line += entry->count;
	}

	return 0;
}

typedef struct {
	uint32_t first;
	uint32_t last;
} codepoint_range;

/* Combining marks and format characters, which take no columns. */
static const codepoint_range zero_width[] = {
	{ 0x0300, 0x036f }, { 0x0483, 0x0489 }, { 0x0591, 0x05bd },
	{ 0x05bf, 0x05bf }, { 0x05c1, 0x05c2 }, { 0x05c4, 0x05c5 },
	{ 0x05c7, 0x05c7 }, { 0x0610, 0x061a }, { 0x064b, 0x065f },
	{ 0x0670, 0x0670 }, { 0x06d6, 0x06dc }, { 0x06df, 0x06e4 },
	{ 0x06e7, 0x06e8 }, { 0x06ea, 0x06ed }, { 0x0900, 0x0902 },
	{ 0x093a, 0x093a }, { 0x093c, 0x093c }, { 0x0941, 0x0948 },
	{ 0x094d, 0x094d }, { 0x0951, 0x0957 }, { 0x0e31, 0x0e31 },
	{ 0x0e34, 0x0e3a }, { 0x0e47, 0x0e4e }, { 0x1160, 0x11ff },
	{ 0x1ab0, 0x1aff }, { 0x1dc0, 0x1dff }, { 0x200b, 0x200f },
	{ 0x202a, 0x202e }, { 0x2060, 0x2064 }, { 0x20d0, 0x20ff },
	{ 0x302a, 0x302d }, { 0x3099, 0x309a }, { 0xfe00, 0xfe0f },
	{ 0xfe20, 0xfe2f }, { 0xfeff, 0xfeff }, { 0xe0100, 0xe01ef },
};

/* East Asian wide and fullwidth characters, which take two columns. */
static const codepoint_range double_width[] = {
	{ 0x1100, 0x115f }, { 0x2e80, 0x303e }, { 0x3041, 0x33ff },
	{ 0x3400, 0x4dbf }, { 0x4e00, 0x9fff }, { 0xa000, 0xa4cf },
	{ 0xac00, 0xd7a3 }, { 0xf900, 0xfaff }, { 0xfe30, 0xfe4f },
	{ 0xff00, 0xff60 }, { 0xffe0, 0xffe6 }, { 0x1f300, 0x1f64f },
	{ 0x1f900, 0x1f9ff }, { 0x20000, 0x2fffd }, { 0x30000, 0x3fffd },
};

static bool in_ranges(uint32_t c, const codepoint_range *ranges, size_t len)
{
	size_t lo = 0, hi = len;

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;

		if (c < ranges[mid].first)
			hi = mid;
		else if (c > ranges[mid].last)
			lo = mid + 1;
		else
			return true;
	}

	return false;
}

/*
 * The columns a string takes on a terminal, as git counts them for
 * alignment: combining marks take none and East Asian wide characters
 * take two.  Bytes that are not UTF-8 take one each.
 */
static int strwidth(const char *str)
{
	size_t len = strlen(str);
	int width = 0;

	while (len) {
		uint32_t c;
		int n = git_utf8_iterate(&c, str, len);

		if (n <= 0) {
			c = (unsigned char)*str;
			n = 1;
		}

		if (in_ranges(c, double_width, ARRAY_SIZE(double_width)))
			width += 2;
		else if (c >= 0x20 && !in_ranges(c, zero_width, ARRAY_SIZE(zero_width)))
			width++;

		str += n;
		len -= (size_t)n;
	}

	return width;
}

static int decimal_width(size_t n)
{
	int width = 1;

	while (n >= 10) {
		n /= 10;
		width++;
	}

	return width;
}

static int count_object(const git_oid *id, void *payload)
{
	GIT_UNUSED(id);
	(*(size_t *)payload)++;
	return 0;
}

/* The length git starts from when it abbreviates an object id. */
static int abbrev_start(size_t *out, git_repository *repo, git_odb *odb)
{
	git_config *config;
	git_buf value = GIT_BUF_INIT;
	size_t count = 0, len;
	int32_t n;
	int error;

	if (git_repository_config_snapshot(&config, repo) < 0)
		return cli_error_git();

	error = git_config_get_string_buf(&value, config, "core.abbrev");
	git_config_free(config);

	if (error == 0 && git__strcasecmp(value.ptr, "auto") != 0) {
		int truth;

		if (git_config_parse_bool(&truth, value.ptr) == 0 && !truth)
			*out = GIT_OID_SHA1_HEXSIZE;
		else if (git_config_parse_int32(&n, value.ptr) == 0 &&
		         n >= BLAME_MINIMUM_ABBREV)
			*out = (size_t)n > GIT_OID_SHA1_HEXSIZE ?
				GIT_OID_SHA1_HEXSIZE : (size_t)n;
		else
			*out = BLAME_DEFAULT_ABBREV;

		git_buf_dispose(&value);
		return 0;
	}

	git_buf_dispose(&value);

	if (error < 0 && error != GIT_ENOTFOUND)
		return cli_error_git();

	/*
	 * As git does: with about 2^n objects, expect a collision at
	 * 2^(n/2), and each hex digit holds four bits.
	 */
	if (git_odb_foreach(odb, count_object, &count) < 0)
		return cli_error_git();

	for (len = 0; count; count >>= 1)
		len++;

	len = (len + 1) / 2;
	*out = len < BLAME_DEFAULT_ABBREV ? BLAME_DEFAULT_ABBREV : len;
	return 0;
}

static int unique_abbrev(size_t *out, git_odb *odb, const git_oid *id, size_t len)
{
	int error;

	for (; len < GIT_OID_SHA1_HEXSIZE; len++) {
		if ((error = git_odb_exists_prefix(NULL, odb, id, len)) == 0 ||
		    error == GIT_ENOTFOUND)
			break;

		if (error != GIT_EAMBIGUOUS)
			return cli_error_git();
	}

	*out = len;
	return 0;
}

typedef struct {
	bool show_name;
	int longest_file;
	int longest_author;
	int orig_digits;
	int final_digits;
	size_t abbrev;
} blame_alignment;

static const git_signature *entry_author(
	const blame_entry *entry,
	const uncommitted_info *uncommitted)
{
	return git_oid_is_zero(&entry->hunk->final_commit_id) ?
		uncommitted->who : entry->hunk->final_signature;
}

static const git_signature *entry_committer(
	const blame_entry *entry,
	const uncommitted_info *uncommitted)
{
	return git_oid_is_zero(&entry->hunk->final_commit_id) ?
		uncommitted->who : entry->hunk->final_committer;
}

/*
 * Git's summary is the first line of the message after any blank
 * lines, exactly as written: unlike `git_commit_summary`, it does not
 * join the lines of the first paragraph or trim them.
 */
static int print_summary(
	git_repository *repo,
	const blame_entry *entry,
	const uncommitted_info *uncommitted)
{
	const git_oid *id = &entry->hunk->final_commit_id;
	git_commit *commit;
	const char *msg, *line, *eol;

	if (git_oid_is_zero(id)) {
		printf("summary %s\n", uncommitted->summary);
		return 0;
	}

	if (git_commit_lookup(&commit, repo, id) < 0)
		return cli_error_git();

	msg = git_commit_message_raw(commit);

	/* Skip lines that are empty or only whitespace. */
	for (line = msg; *line; ) {
		const char *p = line;

		while (*p && *p != '\n' && git__isspace(*p))
			p++;

		if (*p == '\n')
			line = p + 1;
		else if (!*p)
			line = p;
		else
			break;
	}

	for (eol = line; *eol && *eol != '\n'; eol++)
		;

	if (eol == line)
		printf("summary (%s)\n", git_oid_tostr_s(id));
	else
		printf("summary %.*s\n", (int)(eol - line), line);

	git_commit_free(commit);
	return 0;
}

static int find_alignment(
	blame_alignment *out,
	git_repository *repo,
	blame_entry_array *entries,
	const char *path,
	const uncommitted_info *uncommitted)
{
	blame_commitset seen = GIT_HASHSET_INIT;
	git_odb *odb = NULL;
	size_t abbrev = 0, marks = 0, i;
	bool auto_abbrev = !abbrev_str;
	int error = 0;

	memset(out, 0, sizeof(*out));
	out->show_name = show_name;

	if (auto_abbrev) {
		if (git_repository_odb(&odb, repo) < 0)
			return cli_error_git();

		if ((error = abbrev_start(&abbrev, repo, odb)) != 0)
			goto done;
	} else {
		int32_t n;

		if (git_config_parse_int32(&n, abbrev_str) < 0 || n < 0) {
			error = cli_error_usage("invalid abbreviation '%s'", abbrev_str);
			goto done;
		}

		abbrev = (n == 0 || (size_t)n > GIT_OID_SHA1_HEXSIZE) ?
			GIT_OID_SHA1_HEXSIZE :
			(n < BLAME_MINIMUM_ABBREV ? BLAME_MINIMUM_ABBREV : (size_t)n);
	}

	for (i = 0; i < git_array_size(*entries); i++) {
		blame_entry *entry = git_array_get(*entries, i);
		const git_oid *id = &entry->hunk->final_commit_id;
		int len;

		if (entry->boundary && !blank_boundary)
			marks = 1;

		if (strcmp(entry->hunk->orig_path, path) != 0)
			out->show_name = true;

		if ((len = strwidth(entry->hunk->orig_path)) > out->longest_file)
			out->longest_file = len;

		if (!blame_commitset_contains(&seen, id)) {
			const git_signature *who = entry_author(entry, uncommitted);

			if (blame_commitset_add(&seen, id) < 0) {
				error = cli_error_git();
				goto done;
			}

			len = show_email ? strwidth(who->email) + 2 : strwidth(who->name);

			if (len > out->longest_author)
				out->longest_author = len;

			if (auto_abbrev && !git_oid_is_zero(id)) {
				size_t unique;

				if ((error = unique_abbrev(&unique, odb, id, abbrev)) != 0)
					goto done;

				if (unique > abbrev)
					abbrev = unique;
			}
		}

		if ((len = decimal_width(entry->orig_start + entry->count - 1)) > out->orig_digits)
			out->orig_digits = len;

		if ((len = decimal_width(entry->start + entry->count - 1)) > out->final_digits)
			out->final_digits = len;
	}

	if (abbrev < GIT_OID_SHA1_HEXSIZE) {
		abbrev += marks;

		if (abbrev > GIT_OID_SHA1_HEXSIZE)
			abbrev = GIT_OID_SHA1_HEXSIZE;
	}

	out->abbrev = abbrev;

done:
	blame_commitset_dispose(&seen);
	git_odb_free(odb);
	return error;
}

static void print_tz(int offset, char sign, bool keep_sign)
{
	int abs_offset = offset < 0 ? -offset : offset;

	if (!offset && !keep_sign)
		sign = '+';
	else if (offset)
		sign = offset < 0 ? '-' : '+';

	printf("%c%02d%02d", sign, abs_offset / 60, abs_offset % 60);
}

static int print_date(const git_time *when)
{
	struct tm gmt;
	time_t t = (time_t)(when->time + when->offset * 60);

	if (raw_time) {
		git_str raw = GIT_STR_INIT;
		int abs_offset = when->offset < 0 ? -when->offset : when->offset;
		char sign = when->offset ? (when->offset < 0 ? '-' : '+') : when->sign;

		if (git_str_printf(&raw, "%" PRId64 " %c%02d%02d",
				(int64_t)when->time, sign,
				abs_offset / 60, abs_offset % 60) < 0)
			return cli_error_git();

		printf(" %10s", raw.ptr);
		git_str_dispose(&raw);
		return 0;
	}

	if (p_gmtime_r(&t, &gmt) == NULL)
		return cli_error("invalid date");

	printf(" %04d-%02d-%02d %02d:%02d:%02d ",
		gmt.tm_year + 1900, gmt.tm_mon + 1, gmt.tm_mday,
		gmt.tm_hour, gmt.tm_min, gmt.tm_sec);
	print_tz(when->offset, '+', false);
	return 0;
}

static void print_line(const git_blame_line *line)
{
	fwrite(line->ptr, 1, line->len, stdout);

	if (!line->len || line->ptr[line->len - 1] != '\n')
		putchar('\n');
}

static int print_standard(
	git_repository *repo,
	blame_entry_array *entries,
	const char *path,
	const uncommitted_info *uncommitted)
{
	blame_alignment align;
	size_t i, j;
	int error;

	if ((error = find_alignment(&align, repo, entries, path, uncommitted)) != 0)
		return error;

	for (i = 0; i < git_array_size(*entries); i++) {
		blame_entry *entry = git_array_get(*entries, i);
		const git_signature *who = entry_author(entry, uncommitted);
		char hex[GIT_OID_MAX_HEXSIZE + 1];

		git_oid_tostr(hex, sizeof(hex), &entry->hunk->final_commit_id);

		for (j = 0; j < entry->count; j++) {
			const git_blame_line *line;
			size_t len = long_hash ? GIT_OID_SHA1_HEXSIZE : align.abbrev;

			if (entry->boundary && blank_boundary)
				printf("%*s", (int)len, "");
			else if (entry->boundary)
				printf("^%.*s", (int)(len - 1), hex);
			else
				printf("%.*s", (int)len, hex);

			if (align.show_name)
				printf(" %-*.*s", align.longest_file, align.longest_file,
					entry->hunk->orig_path);

			if (show_number)
				printf(" %*" PRIuZ, align.orig_digits, entry->orig_start + j);

			if (!no_author) {
				const char *name = show_email ? who->email : who->name;
				int pad = align.longest_author - strwidth(name) -
					(show_email ? 2 : 0);

				if (show_email)
					printf(" (<%s>%*s", name, pad, "");
				else
					printf(" (%s%*s", name, pad, "");

				if ((error = print_date(&who->when)) != 0)
					return error;
			}

			printf(" %*" PRIuZ ") ", align.final_digits, entry->start + j);

			if ((line = git_blame_line_byindex(entry->blame, entry->start + j)) == NULL)
				return cli_error_git();

			print_line(line);
		}
	}

	return 0;
}

/* Quote a path as git does with core.quotePath set. */
static void print_quoted(const char *path)
{
	const unsigned char *p;
	bool needs_quote = false;

	for (p = (const unsigned char *)path; *p; p++) {
		if (*p < 0x20 || *p == '"' || *p == '\\' || *p >= 0x7f) {
			needs_quote = true;
			break;
		}
	}

	if (!needs_quote) {
		printf("%s\n", path);
		return;
	}

	putchar('"');

	for (p = (const unsigned char *)path; *p; p++) {
		switch (*p) {
		case '\a': printf("\\a"); break;
		case '\b': printf("\\b"); break;
		case '\t': printf("\\t"); break;
		case '\n': printf("\\n"); break;
		case '\v': printf("\\v"); break;
		case '\f': printf("\\f"); break;
		case '\r': printf("\\r"); break;
		case '"':  printf("\\\""); break;
		case '\\': printf("\\\\"); break;
		default:
			if (*p < 0x20 || *p >= 0x7f)
				printf("\\%03o", *p);
			else
				putchar(*p);
		}
	}

	printf("\"\n");
}

static void print_signature(const char *prefix, const git_signature *sig)
{
	printf("%s %s\n", prefix, sig->name);
	printf("%s-mail <%s>\n", prefix, sig->email);
	printf("%s-time %" PRId64 "\n", prefix, (int64_t)sig->when.time);
	printf("%s-tz ", prefix);
	print_tz(sig->when.offset, sig->when.sign, true);
	printf("\n");
}

static int print_porcelain_details(
	git_repository *repo,
	const blame_entry *entry,
	const uncommitted_info *uncommitted,
	bool details,
	bool filename)
{
	int error;

	if (details) {
		print_signature("author", entry_author(entry, uncommitted));
		print_signature("committer", entry_committer(entry, uncommitted));

		if ((error = print_summary(repo, entry, uncommitted)) != 0)
			return error;

		if (entry->boundary)
			printf("boundary\n");
	}

	if (details || filename) {
		if (entry->hunk->previous_path) {
			printf("previous %s ",
				git_oid_tostr_s(&entry->hunk->previous_commit_id));
			print_quoted(entry->hunk->previous_path);
		}

		printf("filename ");
		print_quoted(entry->hunk->orig_path);
	}

	return 0;
}

static int print_porcelain(
	git_repository *repo,
	blame_entry_array *entries,
	const uncommitted_info *uncommitted)
{
	blame_commitset seen = GIT_HASHSET_INIT, multipath = GIT_HASHSET_INIT;
	blame_pathmap paths = GIT_HASHMAP_INIT;
	size_t i, j;
	int error = 0;

	/* A commit blamed for lines of more than one file names its file each time. */
	for (i = 0; i < git_array_size(*entries); i++) {
		blame_entry *entry = git_array_get(*entries, i);
		const git_oid *id = &entry->hunk->final_commit_id;
		const char *first;

		if (blame_pathmap_get(&first, &paths, id) == 0) {
			if (strcmp(first, entry->hunk->orig_path) != 0 &&
			    !blame_commitset_contains(&multipath, id) &&
			    blame_commitset_add(&multipath, id) < 0) {
				error = cli_error_git();
				goto done;
			}
		} else if (blame_pathmap_put(&paths, id, entry->hunk->orig_path) < 0) {
			error = cli_error_git();
			goto done;
		}
	}

	for (i = 0; i < git_array_size(*entries); i++) {
		blame_entry *entry = git_array_get(*entries, i);
		const git_oid *id = &entry->hunk->final_commit_id;
		bool multi = blame_commitset_contains(&multipath, id);
		char hex[GIT_OID_MAX_HEXSIZE + 1];

		/* Not git_oid_tostr_s: printing the details reuses its buffer. */
		git_oid_tostr(hex, sizeof(hex), id);

		for (j = 0; j < entry->count; j++) {
			const git_blame_line *line;

			printf("%s %" PRIuZ " %" PRIuZ, hex,
				entry->orig_start + j, entry->start + j);

			if (!j) {
				bool details = line_porcelain ||
					!blame_commitset_contains(&seen, id);

				printf(" %" PRIuZ "\n", entry->count);

				if ((error = print_porcelain_details(repo, entry,
						uncommitted, details, multi)) != 0)
					goto done;

				if (!blame_commitset_contains(&seen, id) &&
				    blame_commitset_add(&seen, id) < 0) {
					error = cli_error_git();
					goto done;
				}
			} else {
				printf("\n");

				if (line_porcelain &&
				    (error = print_porcelain_details(repo, entry,
						uncommitted, true, true)) != 0)
					goto done;
			}

			if ((line = git_blame_line_byindex(entry->blame, entry->start + j)) == NULL) {
				error = cli_error_git();
				goto done;
			}

			putchar('\t');
			print_line(line);
		}
	}

done:
	blame_commitset_dispose(&seen);
	blame_commitset_dispose(&multipath);
	blame_pathmap_dispose(&paths);
	return error;
}

static size_t count_lines(const char *buf, size_t len)
{
	size_t count = 0, i;

	for (i = 0; i < len; i++)
		if (buf[i] == '\n')
			count++;

	return (len && buf[len - 1] != '\n') ? count + 1 : count;
}

/* The number of lines in the file in the commit that is blamed. */
static int committed_line_count(
	size_t *out,
	git_repository *repo,
	const git_blame_options *blame_opts,
	const char *path)
{
	git_commit *commit = NULL;
	git_tree *tree = NULL;
	git_tree_entry *entry = NULL;
	git_blob *blob = NULL;
	git_oid id;
	int ret = 0;

	if (!git_oid_is_zero(&blame_opts->newest_commit))
		git_oid_cpy(&id, &blame_opts->newest_commit);
	else if (git_reference_name_to_id(&id, repo, "HEAD") < 0)
		return cli_error_git();

	if (git_commit_lookup(&commit, repo, &id) < 0 ||
	    git_commit_tree(&tree, commit) < 0 ||
	    git_tree_entry_bypath(&entry, tree, path) < 0 ||
	    git_blob_lookup(&blob, repo, git_tree_entry_id(entry)) < 0) {
		ret = cli_error_git();
		goto done;
	}

	*out = count_lines(git_blob_rawcontent(blob), (size_t)git_blob_rawsize(blob));

done:
	git_blob_free(blob);
	git_tree_entry_free(entry);
	git_tree_free(tree);
	git_commit_free(commit);
	return ret;
}

static int read_config_defaults(git_repository *repo)
{
	git_config *config;
	int value;

	if (git_repository_config_snapshot(&config, repo) < 0)
		return cli_error_git();

	if (git_config_get_bool(&value, config, "blame.showroot") == 0 && !show_root)
		show_root = value;

	if (git_config_get_bool(&value, config, "blame.blankboundary") == 0 && !blank_boundary)
		blank_boundary = value;

	if (git_config_get_bool(&value, config, "blame.showemail") == 0 && !show_email)
		show_email = value;

	git_error_clear();
	git_config_free(config);
	return 0;
}

int cmd_blame(int argc, char **argv)
{
	cli_repository_open_options open_opts = { argv + 1, argc - 1 };
	git_blame_options blame_opts = GIT_BLAME_OPTIONS_INIT;
	git_repository *repo = NULL;
	git_str path = GIT_STR_INIT, contents = GIT_STR_INIT;
	git_array_t(git_blame *) blames = GIT_ARRAY_INIT;
	blame_entry_array entries = GIT_ARRAY_INIT;
	uncommitted_info uncommitted = {0};
	parsed_args parsed = {0};
	blame_range whole = { 1, 0 };
	git_blame *blame = NULL, **b;
	cli_opt invalid_opt;
	size_t args_len = 0, line_count = 0, i;
	int saved_move_count, saved_copy_count;
	bool has_rev, use_contents = false;
	int ret = 0;

	blame_opts.flags |= GIT_BLAME_USE_MAILMAP;

	if ((ret = parse_score_args(&parsed, argv + 1, argc - 1)) != 0)
		return ret;

	if (cli_opt_parse(&invalid_opt, opts, argv + 1, argc - 1, CLI_OPT_PARSE_GNU))
		return cli_opt_usage_error(COMMAND_NAME, opts, &invalid_opt);

	if (cli_opt__show_help) {
		print_help();
		return 0;
	}

	/*
	 * Parse again to collect every -L, which the parser keeps only the
	 * last of; that pass counts -M and -C again, so keep the first count.
	 */
	saved_move_count = move_count;
	saved_copy_count = copy_count;

	if ((ret = cli_opt_foreach(opts, argv + 1, argc - 1, CLI_OPT_PARSE_GNU,
			collect_range, &parsed)) != 0)
		goto done;

	move_count = saved_move_count;
	copy_count = saved_copy_count;

	/* A "--" between the revision and the file is only a separator. */
	for (i = 0; args && args[i]; i++) {
		if (strcmp(args[i], "--") != 0)
			args[args_len++] = args[i];
	}

	if (!args_len) {
		ret = cli_error_usage("you must specify a file to blame");
		goto done;
	}

	if (ignore_whitespace)
		blame_opts.flags |= GIT_BLAME_IGNORE_WHITESPACE;

	if (first_parent)
		blame_opts.flags |= GIT_BLAME_FIRST_PARENT;

	set_copy_flags(&blame_opts, &parsed);

	if (cli_repository_open(&repo, &open_opts) < 0)
		return cli_error_git();

	if ((ret = read_config_defaults(repo)) != 0 ||
	    (ret = resolve_revisions(&blame_opts, &has_rev, repo,
			args, args_len - 1)) != 0)
		goto done;

	if ((ret = cli_resolve_path(&path, repo, args[args_len - 1])) != 0)
		goto done;

	/*
	 * As in git: with no revision, blame the working tree's copy, so
	 * that changes not yet committed are shown as such.
	 */
	use_contents = contents_path ||
		(!has_rev && !git_repository_is_bare(repo));

	if (use_contents) {
		if ((ret = read_contents(&contents, repo, path.ptr, contents_path)) != 0 ||
		    (ret = uncommitted_info_init(&uncommitted,
				path.ptr, contents_path)) != 0)
			goto done;

		line_count = count_lines(contents.ptr, contents.size);
	} else if (parsed.ranges_len &&
	           (ret = committed_line_count(&line_count, repo,
				&blame_opts, path.ptr)) != 0) {
		goto done;
	}

	if (!parsed.ranges_len) {
		parsed.ranges = &whole;
		parsed.ranges_len = 1;
		parsed.ranges_alloc = 0;
	} else if ((ret = normalize_ranges(&parsed, path.ptr, line_count)) != 0) {
		goto done;
	}

	/*
	 * Line ranges count lines of the contents given, so that is blamed
	 * whole and shown in part.  Otherwise each range is blamed on its
	 * own, as git does: which lines are blamed together changes what
	 * moves and copies are found.
	 */
	if (use_contents) {
		if (git_blame_file_from_buffer(&blame, repo, path.ptr,
				contents.ptr, contents.size, &blame_opts) < 0 ||
		    (b = git_array_alloc(blames)) == NULL) {
			git_blame_free(blame);
			ret = cli_error_git();
			goto done;
		}

		*b = blame;
	}

	for (i = 0; i < parsed.ranges_len; i++) {
		blame_range *range = &parsed.ranges[i];
		git_blame *range_blame = blame;
		size_t end = range->end;

		if (!use_contents) {
			git_blame_options range_opts = blame_opts;

			if (range != &whole) {
				range_opts.min_line = range->start;
				range_opts.max_line = range->end;
			}

			if (git_blame_file(&range_blame, repo, path.ptr, &range_opts) < 0 ||
			    (b = git_array_alloc(blames)) == NULL) {
				git_blame_free(range_blame);
				ret = cli_error_git();
				goto done;
			}

			*b = range_blame;
		}

		if (!end)
			end = git_blame_linecount(range_blame);

		if (range->start > end)
			continue;

		if ((ret = entries_add(&entries, range_blame,
				range->start, end, repo)) != 0)
			goto done;
	}

	if (porcelain || line_porcelain)
		ret = print_porcelain(repo, &entries, &uncommitted);
	else
		ret = print_standard(repo, &entries, path.ptr, &uncommitted);

done:
	for (i = 0; i < git_array_size(blames); i++) {
		git_blame **free_blame = git_array_get(blames, i);
		git_blame_free(*free_blame);
	}

	git_array_clear(blames);
	git_array_clear(entries);

	if (parsed.ranges != &whole)
		git__free(parsed.ranges);

	uncommitted_info_dispose(&uncommitted);
	git_str_dispose(&contents);
	git_str_dispose(&path);
	git_repository_free(repo);
	return ret;
}
