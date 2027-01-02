/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "git2/blame.h"
#include "git2/blob.h"
#include "git2/commit.h"
#include "git2/diff.h"
#include "git2/index.h"
#include "git2/mailmap.h"
#include "git2/object.h"
#include "git2/patch.h"
#include "git2/refs.h"
#include "git2/repository.h"
#include "git2/revwalk.h"
#include "git2/signature.h"
#include "git2/tree.h"

#include "common.h"
#include "array.h"
#include "commit.h"
#include "diff.h"
#include "diff_tform.h"
#include "diff_xdiff.h"
#include "filter.h"
#include "futils.h"
#include "hashmap_oid.h"
#include "index.h"
#include "odb.h"
#include "pool.h"
#include "pqueue.h"
#include "reader.h"
#include "repository.h"
#include "tree.h"
#include "util.h"

typedef struct {
	size_t candidate_start;
	size_t final_start;
	size_t count;
} blame_range;

/*
 * For a given path, breaking out the tree objects, and ultimately, the
 * blob that leads up to it. This allows us to avoid unnecessary tree
 * reads to identify unchanged files.
 */
typedef struct {
	git_oid *ids;
	size_t count; /* path components + 1; 0 until looked up */
	git_filemode_t file_mode;
} blame_tree_path;

/* A "candidate" commit that may have introduced some lines. */

typedef struct {
	git_oid commit_id;
	git_time_t commit_time;
	const char *path;

	/* The path in this commit's trees, if already known */
	blame_tree_path tree_path;

	/* The file's contents, if already read */
	git_blob *blob;

	blame_range *ranges;
	size_t range_count;
	size_t range_alloc;
} blame_candidate;

typedef struct {
	git_oid commit_id;
	const char *path;
	size_t orig_line;
	bool boundary;
	git_blame_hunk_status_t status;

	/* What the commit's version of the file was compared with, if anything */
	git_oid previous_commit_id;
	const char *previous_path;
} blame_line_result;

typedef struct {
	/* parent line for each candidate line, or -1 if not in the parent */
	ssize_t *parent_lines;
	size_t candidate_line_count;

	/* current position in each file while walking the diff */
	size_t candidate_pos;
	size_t parent_pos;
} blame_line_map;

typedef struct {
	git_commit *commit;
	const char *path;
	blame_tree_path tree_path;

	/* The file's contents, kept to look for moved lines */
	git_blob *blob;

	/* An earlier parent has the same version of the file */
	bool is_duplicate;
} blame_parent;

/* The lines of a range that were found in some source file */
typedef struct {
	size_t range_offset; /* first matching line, within the range */
	size_t line_count; /* 0 when there is no match */
	size_t source_start;
	size_t source_idx;
	size_t score;
} blame_match;

/* A file in a parent that lines may have been copied from */
typedef struct {
	const char *path; /* belongs to the diff */
	git_oid blob_id;
	blame_candidate *copied; /* the lines found there, if any */
} blame_copy_source;

/* The contents of a copy source, and the sorted hashes of its lines */
typedef struct {
	git_blob *blob;
	uint64_t *line_hashes;
	size_t line_count;
} blame_copy_blob;

/* oid -> contents of a copy source */
GIT_HASHMAP_OID_SETUP(blame_copy_cache, blame_copy_blob *)

/* oid -> candidate in the priority queue */
GIT_HASHMAP_OID_SETUP(blame_candidate_map, blame_candidate *)

GIT_HASHSET_SETUP(blame_commit_set, const git_oid *, git_hashmap_oid_hashcode, git_oid_equal)

struct git_blame {
	git_repository *repo;
	git_blame_options options;
	git_mailmap *mailmap;

	const char *path;

	/* The newest commit to blame (may be artificial) */
	git_commit *start_commit;
	git_commit *fake_commit;

	/*
	 * The parents of the uncommitted contents, until they're processed;
	 * all the lines go to the unchanged parent, if there is one.
	 */
	blame_parent *uncommitted_parents;
	size_t uncommitted_parent_count;
	blame_parent *unchanged_parent;

	/* The previous version of uncommitted lines; the path may be NULL */
	git_oid previous_commit_id;
	const char *previous_path;

	/* Backcompat for uncommitted line behavior */
	bool describe_uncommitted;

	/* The commits in oldest..newest, when there is an oldest commit */
	blame_commit_set commits_in_range;

	/*
	 * The lines to blame, in order, without any that touch. An open end
	 * is SIZE_MAX, and lines may be past the end of the contents.
	 */
	git_array_t(git_blame_line_range) line_ranges;

	git_blob *contents_blob;
	git_str contents_buf;

	const char *contents;
	size_t contents_len;

	git_blame_line *lines;
	size_t line_count;

	/*
	 * Move and copy detection: the scores that a match must beat, the
	 * number of alphanumeric characters that come before each line, and
	 * the hash of each line.
	 */
	size_t min_move_score;
	size_t min_copy_score;
	size_t *alnum_counts;
	uint64_t *line_hashes;

	/* Most copy sources are the same in commit after commit; keep them. */
	blame_copy_cache copy_cache;
	size_t copy_cache_size;

	/* Results */
	blame_line_result *results;
	size_t remaining;

	/*
	 * Work queue: candidates sorted newest-first.  A commit that receives
	 * more lines after it was processed is queued again; `pending` lets
	 * lines that arrive while it is still queued join the queued candidate.
	 */
	git_pqueue candidates;
	blame_candidate_map pending;

	git_pool path_pool;

	git_array_t(git_blame_hunk) hunks;
};


static void tree_path_dispose(blame_tree_path *tree_path)
{
	git__free(tree_path->ids);
	memset(tree_path, 0, sizeof(*tree_path));
}

/* Hand `src`'s ids to `dst`, leaving `src` empty. */
static void tree_path_move(blame_tree_path *dst, blame_tree_path *src)
{
	tree_path_dispose(dst);
	*dst = *src;
	memset(src, 0, sizeof(*src));
}

GIT_INLINE(const git_oid *) tree_path_blob_id(const blame_tree_path *tree_path)
{
	return &tree_path->ids[tree_path->count - 1];
}

static blame_candidate *candidate_alloc(
	const git_oid *commit_id,
	git_time_t commit_time,
	const char *path)
{
	blame_candidate *candidate;

	if ((candidate = git__calloc(1, sizeof(blame_candidate))) == NULL)
		return NULL;

	git_oid_cpy(&candidate->commit_id, commit_id);
	candidate->commit_time = commit_time;
	candidate->path = path;

	return candidate;
}

static void candidate_free(blame_candidate *candidate)
{
	if (!candidate)
		return;

	tree_path_dispose(&candidate->tree_path);
	git_blob_free(candidate->blob);
	git__free(candidate->ranges);
	git__free(candidate);
}

static int candidate_add_range(
	blame_candidate *candidate,
	size_t candidate_start,
	size_t final_start,
	size_t count)
{
	blame_range *new_ranges;
	size_t new_alloc;

	if (!count)
		return 0;

	if (candidate->range_count >= candidate->range_alloc) {
		new_alloc = candidate->range_alloc ? candidate->range_alloc * 2 : 8;
		new_ranges = git__reallocarray(
			candidate->ranges, new_alloc, sizeof(blame_range));
		GIT_ERROR_CHECK_ALLOC(new_ranges);

		candidate->ranges = new_ranges;
		candidate->range_alloc = new_alloc;
	}

	candidate->ranges[candidate->range_count].candidate_start = candidate_start;
	candidate->ranges[candidate->range_count].final_start = final_start;
	candidate->ranges[candidate->range_count].count = count;
	candidate->range_count++;

	return 0;
}

/*
 * Add a line, extending the last range if the line follows on from it.  As
 * in git, ranges before `first_range` arrived separately and are kept apart,
 * since we look for the best match for each range when detecting copies.
 */
static int candidate_add_line(
	blame_candidate *candidate,
	size_t first_range,
	size_t candidate_line,
	size_t final_line)
{
	blame_range *last;

	if (candidate->range_count > first_range) {
		last = &candidate->ranges[candidate->range_count - 1];

		if (last->candidate_start + last->count == candidate_line &&
		    last->final_start + last->count == final_line) {
			last->count++;
			return 0;
		}
	}

	return candidate_add_range(candidate, candidate_line, final_line, 1);
}

/* Replace the ranges in `dst` with those in `src`, leaving `src` empty. */
static void candidate_move_ranges(blame_candidate *dst, blame_candidate *src)
{
	git__free(dst->ranges);

	dst->ranges = src->ranges;
	dst->range_count = src->range_count;
	dst->range_alloc = src->range_alloc;

	src->ranges = NULL;
	src->range_count = 0;
	src->range_alloc = 0;
}

/*
 * Priority-queue comparator.  git_pqueue pops the smallest element, so
 * order newer commits first to visit children before their parents.
 * Correctness does not depend on this order (a commit that receives
 * lines after it was processed is simply processed again), but walking
 * newest-first means that rarely happens.
 */
static int candidate_cmp(const void *a, const void *b)
{
	const blame_candidate *candidate_a = (const blame_candidate *)a;
	const blame_candidate *candidate_b = (const blame_candidate *)b;

	if (candidate_a->commit_time > candidate_b->commit_time) return -1;
	if (candidate_a->commit_time < candidate_b->commit_time) return 1;

	return 0;
}


static git_blame *blame_alloc(
	git_repository *repo,
	git_blame_options opts,
	const char *path)
{
	git_blame *blame;

	if ((blame = git__calloc(1, sizeof(*blame))) == NULL)
		return NULL;

	blame->repo = repo;
	blame->options = opts;

	/* These belong to the caller, and may not outlive the call. */
	blame->options.contents_source = NULL;
	blame->options.ranges = NULL;
	blame->options.ranges_len = 0;

	if (git_pool_init(&blame->path_pool, 1) < 0 ||
	    git_pqueue_init(&blame->candidates, 0, 16, candidate_cmp) < 0 ||
	    (blame->path = git_pool_strdup(&blame->path_pool, path)) == NULL)
		goto on_error;

	return blame;

on_error:
	git_pool_clear(&blame->path_pool);
	git__free(blame);
	return NULL;
}

static void blame_free_hunks(git_blame *blame)
{
	git_blame_hunk *hunk;
	size_t i;

	git_array_foreach(blame->hunks, i, hunk) {
		git_signature_free(hunk->final_signature);
		git_signature_free(hunk->final_committer);
	}

	git_array_clear(blame->hunks);
}

static void copy_blob_free(blame_copy_blob *copy_blob)
{
	if (!copy_blob)
		return;

	git_blob_free(copy_blob->blob);
	git__free(copy_blob->line_hashes);
	git__free(copy_blob);
}

static void copy_cache_clear(git_blame *blame)
{
	git_hashmap_iter_t iter = GIT_HASHMAP_ITER_INIT;
	blame_copy_blob *copy_blob;

	while (blame_copy_cache_iterate(&iter, NULL, &copy_blob,
			&blame->copy_cache) == 0)
		copy_blob_free(copy_blob);

	blame_copy_cache_clear(&blame->copy_cache);
	blame->copy_cache_size = 0;
}

static void blame_parents_free(blame_parent *parents, size_t count)
{
	size_t i;

	if (!parents)
		return;

	for (i = 0; i < count; i++) {
		git_commit_free(parents[i].commit);
		git_blob_free(parents[i].blob);
		tree_path_dispose(&parents[i].tree_path);
	}

	git__free(parents);
}

void git_blame_free(git_blame *blame)
{
	blame_candidate *candidate;

	if (!blame)
		return;

	blame_free_hunks(blame);
	git_array_clear(blame->line_ranges);

	git__free(blame->results);
	git__free(blame->lines);
	git__free(blame->alnum_counts);
	git__free(blame->line_hashes);

	blame_parents_free(blame->uncommitted_parents,
		blame->uncommitted_parent_count);

	copy_cache_clear(blame);
	blame_copy_cache_dispose(&blame->copy_cache);

	while ((candidate = git_pqueue_pop(&blame->candidates)) != NULL)
		candidate_free(candidate);

	git_pqueue_free(&blame->candidates);

	blame_candidate_map_dispose(&blame->pending);
	blame_commit_set_dispose(&blame->commits_in_range);

	git_pool_clear(&blame->path_pool);
	git_mailmap_free(blame->mailmap);

	git_blob_free(blame->contents_blob);
	git_str_dispose(&blame->contents_buf);

	git_commit_free(blame->start_commit);
	git_commit_free(blame->fake_commit);

	git__free(blame);
}

static int setup_lines(git_blame *blame)
{
	size_t line_start = 0, line_idx = 0, i;

	for (i = 0; i < blame->contents_len; i++) {
		if (blame->contents[i] == '\n')
			blame->line_count++;
	}

	if (blame->contents_len > 0 &&
	    blame->contents[blame->contents_len - 1] != '\n')
		blame->line_count++;

	if (blame->line_count == 0)
		return 0;

	blame->lines = git__calloc(blame->line_count, sizeof(git_blame_line));
	GIT_ERROR_CHECK_ALLOC(blame->lines);

	blame->results = git__calloc(blame->line_count, sizeof(blame_line_result));
	GIT_ERROR_CHECK_ALLOC(blame->results);

	for (i = 0; i <= blame->contents_len; i++) {
		if (i == blame->contents_len || blame->contents[i] == '\n') {
			if (line_start == blame->contents_len)
				break;

			blame->lines[line_idx].ptr = blame->contents + line_start;
			blame->lines[line_idx].len = i - line_start;
			line_idx++;

			line_start = i + 1;
		}
	}

	return 0;
}

static int line_range_cmp(const void *a, const void *b)
{
	const git_blame_line_range *range_a = a, *range_b = b;

	if (range_a->start != range_b->start)
		return range_a->start < range_b->start ? -1 : 1;

	return 0;
}

static int add_line_range(git_blame *blame, size_t start, size_t end)
{
	git_blame_line_range *range = git_array_alloc(blame->line_ranges);

	GIT_ERROR_CHECK_ALLOC(range);

	range->start = start ? start : 1;
	range->end = end ? end : SIZE_MAX;
	return 0;
}

static int validate_line_range(
	git_blame *blame,
	const git_blame_line_range *range)
{
	if (!range->start || (range->end && range->end < range->start)) {
		git_error_set(GIT_ERROR_INVALID, "invalid line range");
		return GIT_EINVALID;
	}

	if (range->start > blame->line_count) {
		git_error_set(GIT_ERROR_INVALID, "file %s has only %" PRIuZ " line%s",
			blame->path, blame->line_count,
			blame->line_count == 1 ? "" : "s");
		return GIT_EINVALID;
	}

	return 0;
}

/* Sort the ranges of lines to blame, and merge any that touch. */
static int setup_line_ranges(git_blame *blame, const git_blame_options *opts)
{
	git_blame_line_range *range, *last = NULL;
	size_t count = 0, i;
	int error;

	if (!opts->ranges_len)
		return add_line_range(blame, opts->min_line, opts->max_line);

	if (opts->min_line || opts->max_line) {
		git_error_set(GIT_ERROR_INVALID,
			"blame options have both line ranges and a minimum or maximum line");
		return GIT_EINVALID;
	}

	for (i = 0; i < opts->ranges_len; i++) {
		if ((error = validate_line_range(blame, &opts->ranges[i])) < 0 ||
		    (error = add_line_range(blame, opts->ranges[i].start,
				opts->ranges[i].end)) < 0)
			return error;
	}

	qsort(blame->line_ranges.ptr, blame->line_ranges.size,
		sizeof(git_blame_line_range), line_range_cmp);

	git_array_foreach(blame->line_ranges, i, range) {
		if (last && (last->end == SIZE_MAX || range->start <= last->end + 1)) {
			last->end = max(last->end, range->end);
		} else {
			last = &blame->line_ranges.ptr[count++];
			*last = *range;
		}
	}

	blame->line_ranges.size = count;
	return 0;
}

static int copy_line_ranges(git_blame *blame, const git_blame *base)
{
	const git_blame_line_range *range;
	size_t i;
	int error;

	git_array_foreach(base->line_ranges, i, range) {
		if ((error = add_line_range(blame, range->start, range->end)) < 0)
			return error;
	}

	return 0;
}

/*
 * Get the lines of a range that are in the contents: `first` is 0-based, and
 * `last` is the line after the range. Returns false if there are none.
 */
static bool line_range_bounds(
	size_t *first,
	size_t *last,
	git_blame *blame,
	size_t idx)
{
	const git_blame_line_range *range = &blame->line_ranges.ptr[idx];

	*first = range->start - 1;
	*last = min(range->end, blame->line_count);

	return *first < *last;
}

static size_t count_lines(const char *buf, size_t len)
{
	size_t count = 0, i;

	for (i = 0; i < len; i++)
		if (buf[i] == '\n')
			count++;

	if (len > 0 && buf[len - 1] != '\n')
		count++;

	return count;
}

/*
 * Map the candidate's lines from the current position up to `end` to the
 * parent's lines: they are unchanged, so they correspond one to one.
 */
static void line_map_add_unchanged(blame_line_map *map, size_t end)
{
	while (map->candidate_pos < end &&
	       map->candidate_pos < map->candidate_line_count)
		map->parent_lines[map->candidate_pos++] = (ssize_t)map->parent_pos++;
}

static int line_map_cb(
	const git_diff_delta *delta,
	const git_diff_hunk *hunk,
	void *payload)
{
	blame_line_map *map = payload;
	size_t start = hunk->new_start;

	GIT_UNUSED(delta);

	/* When only deleting, new_start is the line before the deletion. */
	if (hunk->new_lines > 0)
		start--;

	line_map_add_unchanged(map, start);

	/* The new lines are already marked as not in the parent. */
	map->candidate_pos += hunk->new_lines;
	map->parent_pos += hunk->old_lines;

	return 0;
}

static int line_map_init(blame_line_map *map, size_t candidate_line_count)
{
	memset(map, 0, sizeof(*map));

	map->parent_lines = git__calloc(candidate_line_count ? candidate_line_count : 1,
		sizeof(ssize_t));

	GIT_ERROR_CHECK_ALLOC(map->parent_lines);

	memset(map->parent_lines, -1, candidate_line_count * sizeof(ssize_t));
	map->candidate_line_count = candidate_line_count;

	return 0;
}

static void trim_common_tail(
	const char *a, size_t *a_len,
	const char *b, size_t *b_len)
{
	const size_t blk = 1024;
	size_t smaller = *a_len < *b_len ? *a_len : *b_len;
	size_t trimmed = 0, recovered = 0;
	const char *ap = a + *a_len, *bp = b + *b_len;

	while (blk + trimmed <= smaller && !memcmp(ap - blk, bp - blk, blk)) {
		trimmed += blk;
		ap -= blk;
		bp -= blk;
	}

	while (recovered < trimmed)
		if (ap[recovered++] == '\n')
			break;

	*a_len -= trimmed - recovered;
	*b_len -= trimmed - recovered;
}

static int init_diff_options(git_diff_options *opts, uint32_t blame_flags)
{
	int error;

	if ((error = git_diff_options_init(opts, GIT_DIFF_OPTIONS_VERSION)) < 0)
		return error;

	opts->context_lines = 0;
	opts->flags = GIT_DIFF_FORCE_TEXT |
		GIT_DIFF_INDENT_HEURISTIC |
		GIT_DIFF_SKIP_ID_CALCULATION;

	if (blame_flags & GIT_BLAME_IGNORE_WHITESPACE)
		opts->flags |= GIT_DIFF_IGNORE_WHITESPACE;

	return 0;
}

static int line_map_from_diff(
	blame_line_map *map,
	const char *parent,
	size_t parent_len,
	const char *candidate,
	size_t candidate_len,
	uint32_t blame_flags)
{
	git_diff_options diff_opts;
	int error;

	/*
	 * Remove identical trailing lines; this prevents diff from
	 * misordering them and ensures that they are treated as
	 * unchanged when mapped.
	 */
	trim_common_tail(parent, &parent_len, candidate, &candidate_len);

	if (parent_len > GIT_XDIFF_MAX_SIZE ||
	    candidate_len > GIT_XDIFF_MAX_SIZE) {
		git_error_set(GIT_ERROR_INVALID, "file too large to blame");
		return -1;
	}

	/* We only need to know where the lines changed, not their contents. */
	if ((error = init_diff_options(&diff_opts, blame_flags)) < 0 ||
	    (error = git_diff_buffers(
			parent, parent_len, NULL,
			candidate, candidate_len, NULL,
			&diff_opts, NULL, NULL,
			line_map_cb, NULL, map)) < 0)
		return error;

	/* Everything after the last change is unchanged. */
	line_map_add_unchanged(map, map->candidate_line_count);

	return 0;
}

static int build_line_mapping(
	ssize_t **parent_lines_out,
	git_blob *parent_blob,
	const char *candidate,
	size_t candidate_len,
	size_t candidate_line_count,
	uint32_t blame_flags)
{
	blame_line_map map;
	int error;

	*parent_lines_out = NULL;

	if ((error = line_map_init(&map, candidate_line_count)) < 0)
		return error;

	if ((error = line_map_from_diff(&map,
		git_blob_rawcontent(parent_blob),
		(size_t)git_blob_rawsize(parent_blob),
		candidate, candidate_len,
		blame_flags)) < 0) {
		git__free(map.parent_lines);
		return error;
	}

	*parent_lines_out = map.parent_lines;
	return 0;
}

static int push_candidate(git_blame *blame, blame_candidate *candidate)
{
	blame_candidate *existing = NULL;
	bool queued;
	size_t i;

	if (candidate->range_count == 0) {
		candidate_free(candidate);
		return 0;
	}

	queued = blame_candidate_map_get(&existing, &blame->pending,
		&candidate->commit_id) == 0;

	if (queued && strcmp(existing->path, candidate->path) == 0) {
		for (i = 0; i < candidate->range_count; i++) {
			if (candidate_add_range(existing,
			                      candidate->ranges[i].candidate_start,
			                      candidate->ranges[i].final_start,
			                      candidate->ranges[i].count) < 0) {
				candidate_free(candidate);
				return -1;
			}
		}

		if (!existing->tree_path.count)
			tree_path_move(&existing->tree_path, &candidate->tree_path);

		if (!existing->blob) {
			existing->blob = candidate->blob;
			candidate->blob = NULL;
		}

		candidate_free(candidate);
		return 0;
	}

	if (git_pqueue_insert(&blame->candidates, candidate) < 0) {
		candidate_free(candidate);
		return -1;
	}

	/*
	 * The queue owns `candidate` now.  If the commit is already queued at
	 * another path (it was reached through a rename on one side only),
	 * leave that candidate in `pending`; this one is processed on its own.
	 */
	if (queued)
		return 0;

	return blame_candidate_map_put(&blame->pending, &candidate->commit_id, candidate);
}

static int record_results(
	git_blame *blame,
	const git_oid *commit_id,
	const char *path,
	const blame_range *ranges,
	size_t range_count,
	bool boundary,
	const blame_parent *previous)
{
	const blame_range *range;
	blame_line_result *result;
	size_t range_idx, final_line, i;

	for (range_idx = 0; range_idx < range_count; range_idx++) {
		range = &ranges[range_idx];

		for (i = 0; i < range->count; i++) {
			final_line = range->final_start + i;

			if (final_line >= blame->line_count ||
			    blame->results[final_line].path != NULL)
				continue;

			result = &blame->results[final_line];
			git_oid_cpy(&result->commit_id, commit_id);
			result->path = path;
			result->orig_line = range->candidate_start + i;
			result->boundary = boundary;
			result->status = git_oid_is_zero(commit_id) ?
				GIT_BLAME_HUNK_UNCOMMITTED : GIT_BLAME_HUNK_COMMITTED;

			if (previous) {
				git_oid_cpy(&result->previous_commit_id,
					git_commit_id(previous->commit));
				result->previous_path = previous->path;
			} else {
				git_oid_clear(&result->previous_commit_id,
					blame->repo->oid_type);
			}

			blame->remaining--;
		}
	}

	return 0;
}

static int diff_with_parent(
	git_diff **out,
	git_blame *blame,
	git_commit *parent,
	git_commit *commit,
	const git_diff_options *diff_opts)
{
	git_tree *parent_tree = NULL, *commit_tree = NULL;
	int error;

	if ((error = git_commit_tree(&parent_tree, parent)) < 0)
		goto done;

	if (commit == blame->fake_commit) {
		error = git_diff_tree_to_index(out, blame->repo,
			parent_tree, NULL, diff_opts);
	} else {
		if ((error = git_commit_tree(&commit_tree, commit)) < 0)
			goto done;

		error = git_diff_tree_to_tree(out, blame->repo,
			parent_tree, commit_tree, diff_opts);
	}

done:
	git_tree_free(commit_tree);
	git_tree_free(parent_tree);
	return error;
}

static int find_rename_in_parent(
	const char **old_path_out,
	git_blame *blame,
	git_commit *parent,
	git_commit *commit,
	const char *new_path)
{
	git_diff *diff = NULL;
	git_diff_find_options find_opts = GIT_DIFF_FIND_OPTIONS_INIT;
	size_t source_idx;
	uint16_t similarity;
	int error;

	*old_path_out = NULL;

	if ((error = diff_with_parent(&diff, blame, parent, commit, NULL)) < 0)
		goto done;

	find_opts.flags = GIT_DIFF_FIND_RENAMES;

	error = git_diff__find_similar_source(&source_idx, &similarity,
		diff, new_path, &find_opts, GIT_DIFF_FIND_SOURCE_BASENAME);

	if (error == GIT_ENOTFOUND) {
		git_error_clear();
		error = 0;
	} else if (error == 0) {
		*old_path_out = git_pool_strdup(&blame->path_pool,
			git_diff_get_delta(diff, source_idx)->old_file.path);
		if (!*old_path_out)
			error = -1;
	}

done:
	git_diff_free(diff);
	return error;
}

/*
 * Look up the ids of the trees and file along `path`, copying them from
 * `child_tree_path` (if given) from the first tree that is the same in both.
 */
static int tree_path_lookup(
	blame_tree_path *out,
	git_repository *repo,
	const git_oid *root_id,
	const char *path,
	const blame_tree_path *child_tree_path)
{
	git_odb *odb;
	git_odb_object *obj = NULL;
	git_filemode_t mode;
	const char *name = path;
	size_t components = 1, name_len, i;
	bool is_last, is_file;
	int error;

	memset(out, 0, sizeof(*out));

	if ((error = git_repository_odb__weakptr(&odb, repo)) < 0)
		return error;

	for (i = 0; path[i]; i++) {
		if (path[i] == '/')
			components++;
	}

	if (child_tree_path && child_tree_path->count != components + 1)
		child_tree_path = NULL;

	out->ids = git__mallocarray(components + 1, sizeof(git_oid));
	GIT_ERROR_CHECK_ALLOC(out->ids);
	out->count = components + 1;

	git_oid_cpy(&out->ids[0], root_id);

	for (i = 0; i < components; i++) {
		if (child_tree_path &&
		    git_oid_equal(&out->ids[i], &child_tree_path->ids[i])) {
			memcpy(&out->ids[i + 1], &child_tree_path->ids[i + 1],
				(components - i) * sizeof(git_oid));
			out->file_mode = child_tree_path->file_mode;
			goto done;
		}

		is_last = (i + 1 == components);
		name_len = strcspn(name, "/");

		/*
		 * We want one entry from each of a great many trees: find
		 * it in the raw tree rather than parsing every entry.
		 */
		if ((error = git_odb_read(&obj, odb, &out->ids[i])) < 0)
			goto done;

		if (git_odb_object_type(obj) != GIT_OBJECT_TREE) {
			git_error_set(GIT_ERROR_TREE,
				"the object at '%.*s' is not a tree",
				(int)(name - path), path);
			error = GIT_EINVALID;
			goto done;
		}

		error = git_tree__entry_byname_raw(&out->ids[i + 1], &mode,
			git_odb_object_data(obj), git_odb_object_size(obj),
			git_repository_oid_type(repo), name, name_len);

		if (error == 0) {
			is_file = (mode != GIT_FILEMODE_TREE &&
				mode != GIT_FILEMODE_COMMIT);

			if (is_last ? !is_file : mode != GIT_FILEMODE_TREE)
				error = GIT_ENOTFOUND;
		}

		if (error == GIT_ENOTFOUND)
			git_error_set(GIT_ERROR_TREE,
				"the path '%s' is not a file in the tree", path);

		if (error < 0)
			goto done;

		if (is_last)
			out->file_mode = mode;

		git_odb_object_free(obj);
		obj = NULL;
		name += name_len + 1;
	}

done:
	git_odb_object_free(obj);

	if (error < 0)
		tree_path_dispose(out);

	return error;
}

/*
 * Find the file at `path` in a parent; as in git, a file that changed type
 * (eg, from a symlink to a regular file) is a new file, so it is not found.
 */
static int parent_file_bypath(
	blame_tree_path *out,
	git_commit *parent,
	const char *path,
	git_filemode_t file_mode,
	const blame_tree_path *child_tree_path)
{
	int error;

	error = tree_path_lookup(out, git_commit_owner(parent),
		git_commit_tree_id(parent), path, child_tree_path);

	if (error == GIT_ENOTFOUND) {
		git_error_clear();
	} else if (error == 0 && file_mode &&
	           GIT_MODE_TYPE(out->file_mode) != GIT_MODE_TYPE(file_mode)) {
		tree_path_dispose(out);
		error = GIT_ENOTFOUND;
	}

	return error;
}

/* Find the file at the same path in a parent. */
static int resolve_parent(
	blame_parent *out,
	git_commit *commit,
	unsigned int idx,
	const char *path,
	const blame_tree_path *tree_path)
{
	int error;

	if ((error = git_commit_parent(&out->commit, commit, idx)) < 0)
		return error;

	error = parent_file_bypath(&out->tree_path, out->commit, path,
		tree_path->file_mode, tree_path);

	if (error == 0)
		out->path = path;
	else if (error == GIT_ENOTFOUND)
		error = 0;

	return error;
}

/* The file is not at the same path in a parent: maybe it was renamed. */
static int resolve_parent_rename(
	blame_parent *out,
	git_blame *blame,
	git_commit *commit,
	const char *path,
	const blame_tree_path *tree_path)
{
	int error;

	if ((error = find_rename_in_parent(&out->path, blame, out->commit,
			commit, path)) < 0 || !out->path)
		return error;

	if ((error = parent_file_bypath(&out->tree_path, out->commit,
			out->path, tree_path->file_mode, NULL)) == GIT_ENOTFOUND) {
		out->path = NULL;
		error = 0;
	}

	return error;
}

static bool parent_is_unchanged(
	const blame_parent *parent,
	const blame_candidate *candidate)
{
	return parent->path &&
		git_oid_equal(tree_path_blob_id(&parent->tree_path),
			tree_path_blob_id(&candidate->tree_path));
}

/*
 * A parent with the same version of the file as an earlier parent has nothing
 * more to offer; treat it as if it did not have the file.
 */
static void drop_duplicate_parent(blame_parent *parents, size_t idx)
{
	size_t i;

	if (!parents[idx].path)
		return;

	for (i = 0; i < idx; i++) {
		if (parents[i].path &&
		    git_oid_equal(tree_path_blob_id(&parents[i].tree_path),
				tree_path_blob_id(&parents[idx].tree_path))) {
			parents[idx].path = NULL;
			parents[idx].is_duplicate = true;
			tree_path_dispose(&parents[idx].tree_path);
			return;
		}
	}
}

static int resolve_parents(
	blame_parent **unchanged,
	blame_parent *parents,
	size_t parent_count,
	git_blame *blame,
	git_commit *commit,
	blame_candidate *candidate)
{
	size_t i;
	int error;

	/*
	 * The tree path is already known if a child passed us lines, otherwise
	 * look it up.
	 */
	if (!candidate->tree_path.count &&
	    (error = tree_path_lookup(&candidate->tree_path, blame->repo,
			git_commit_tree_id(commit), candidate->path, NULL)) < 0)
		return error;

	for (i = 0; i < parent_count; i++) {
		if ((error = resolve_parent(&parents[i], commit, (unsigned int)i,
				candidate->path, &candidate->tree_path)) < 0)
			return error;

		if (parent_is_unchanged(&parents[i], candidate)) {
			*unchanged = &parents[i];
			return 0;
		}

		drop_duplicate_parent(parents, i);
	}

	for (i = 0; i < parent_count; i++) {
		if (parents[i].path || parents[i].is_duplicate)
			continue;

		if ((error = resolve_parent_rename(&parents[i], blame, commit,
				candidate->path, &candidate->tree_path)) < 0)
			return error;

		if (parent_is_unchanged(&parents[i], candidate)) {
			*unchanged = &parents[i];
			return 0;
		}

		drop_duplicate_parent(parents, i);
	}

	return 0;
}

static int assign_all_to_parent(
	git_blame *blame,
	blame_candidate *candidate,
	blame_parent *parent)
{
	blame_candidate *passed;
	const blame_range *range;
	size_t i;

	passed = candidate_alloc(git_commit_id(parent->commit),
		git_commit_time(parent->commit), parent->path);
	GIT_ERROR_CHECK_ALLOC(passed);

	tree_path_move(&passed->tree_path, &parent->tree_path);

	/* The file is unchanged, so the parent has the same contents. */
	passed->blob = candidate->blob;
	candidate->blob = NULL;

	for (i = 0; i < candidate->range_count; i++) {
		range = &candidate->ranges[i];

		if (candidate_add_range(passed, range->candidate_start,
				range->final_start, range->count) < 0) {
			candidate_free(passed);
			return -1;
		}
	}

	return push_candidate(blame, passed);
}

/*
 * Move and copy detection (git's `-M` and `-C`).  Lines that did not come
 * from the file in any parent may have moved within the file, or been copied
 * from another.  Find the longest match for each range of lines, and if it is
 * substantial enough, assign those lines to the file that they came from, and
 * try again with the lines before and after it.  This follows git closely, so
 * that we find what git finds.
 */

#define DEFAULT_MOVE_SCORE 20
#define DEFAULT_COPY_SCORE 40

/* The total size of the copy sources to keep before starting over */
#define COPY_CACHE_MAX_SIZE (64 * 1024 * 1024)

/* Unlike `git__isalnum`, this does not depend on the locale. */
GIT_INLINE(bool) is_ascii_alnum(char c)
{
	return (c >= '0' && c <= '9') ||
		(c >= 'a' && c <= 'z') ||
		(c >= 'A' && c <= 'Z');
}

static int hash_lines(
	uint64_t **out,
	const char *contents,
	size_t contents_len,
	size_t line_count,
	uint32_t blame_flags)
{
	git_diff_options diff_opts;
	uint64_t *hashes;
	int error;

	if ((error = init_diff_options(&diff_opts, blame_flags)) < 0)
		return error;

	hashes = git__calloc(line_count + 1, sizeof(uint64_t));
	GIT_ERROR_CHECK_ALLOC(hashes);

	git_xdiff_hash_lines(hashes, line_count,
		contents, contents_len, &diff_opts);

	*out = hashes;
	return 0;
}

static int setup_copy_detection(git_blame *blame)
{
	size_t i, j, count = 0;

	/* As in git, each level of detection includes those before it. */
	if (blame->options.flags & GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES)
		blame->options.flags |= GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES;
	if (blame->options.flags & GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES)
		blame->options.flags |= GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES;
	if (blame->options.flags & GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES)
		blame->options.flags |= GIT_BLAME_TRACK_COPIES_SAME_FILE;

	if (!(blame->options.flags & GIT_BLAME_TRACK_COPIES_SAME_FILE))
		return 0;

	blame->min_move_score = blame->options.min_match_characters ?
		blame->options.min_match_characters : DEFAULT_MOVE_SCORE;
	blame->min_copy_score = blame->options.min_copy_characters ?
		blame->options.min_copy_characters : DEFAULT_COPY_SCORE;

	blame->alnum_counts = git__calloc(blame->line_count + 1, sizeof(size_t));
	GIT_ERROR_CHECK_ALLOC(blame->alnum_counts);

	for (i = 0; i < blame->line_count; i++) {
		for (j = 0; j < blame->lines[i].len; j++) {
			if (is_ascii_alnum(blame->lines[i].ptr[j]))
				count++;
		}

		blame->alnum_counts[i + 1] = count;
	}

	return hash_lines(&blame->line_hashes, blame->contents,
		blame->contents_len, blame->line_count, blame->options.flags);
}

/* How substantial some lines are; as in git, one more than their characters. */
static size_t score_lines(
	const git_blame *blame,
	size_t final_start,
	size_t count)
{
	return 1 + blame->alnum_counts[final_start + count] -
		blame->alnum_counts[final_start];
}

/* Move the ranges that are too small to look for into `too_small`. */
static int set_aside_small_ranges(
	blame_candidate *too_small,
	blame_candidate *ranges,
	const git_blame *blame,
	size_t min_score)
{
	blame_candidate kept = { { 0 } };
	const blame_range *range;
	size_t score, i;

	for (i = 0; i < ranges->range_count; i++) {
		range = &ranges->ranges[i];
		score = score_lines(blame, range->final_start, range->count);

		if (candidate_add_range(score > min_score ? &kept : too_small,
				range->candidate_start, range->final_start,
				range->count) < 0) {
			git__free(kept.ranges);
			return -1;
		}
	}

	candidate_move_ranges(ranges, &kept);
	return 0;
}

/*
 * Look for the lines of a range in a source file, and update `best` if a run
 * of them is at least as good; as in git, the last of equal matches wins.
 */
static int find_match(
	blame_match *best,
	const git_blame *blame,
	const blame_range *range,
	git_blob *source,
	size_t source_idx)
{
	const char *range_start = blame->lines[range->final_start].ptr;
	const char *range_end = blame->contents + blame->contents_len;
	size_t next_line = range->final_start + range->count;
	ssize_t *source_lines = NULL;
	size_t start, end, score;
	int error;

	/* The text of the range includes its last newline, if there is one. */
	if (next_line < blame->line_count)
		range_end = blame->lines[next_line].ptr;

	if ((error = build_line_mapping(&source_lines, source,
			range_start, (size_t)(range_end - range_start), range->count,
			blame->options.flags)) < 0)
		return error;

	for (start = 0; start < range->count; start = end) {
		end = start + 1;

		if (source_lines[start] < 0)
			continue;

		while (end < range->count &&
		       source_lines[end] == source_lines[end - 1] + 1)
			end++;

		score = score_lines(blame, range->final_start + start, end - start);

		if (!best->line_count || score >= best->score) {
			best->range_offset = start;
			best->line_count = end - start;
			best->source_start = (size_t)source_lines[start];
			best->source_idx = source_idx;
			best->score = score;
		}
	}

	git__free(source_lines);
	return 0;
}

/* Split a range into the lines that matched, and those before and after. */
static int split_range(
	blame_candidate *matched,
	blame_candidate *unmatched,
	const blame_range *range,
	const blame_match *match)
{
	size_t end = match->range_offset + match->line_count;

	if (candidate_add_range(unmatched, range->candidate_start,
			range->final_start, match->range_offset) < 0 ||
	    candidate_add_range(matched, match->source_start,
			range->final_start + match->range_offset,
			match->line_count) < 0 ||
	    candidate_add_range(unmatched, range->candidate_start + end,
			range->final_start + end, range->count - end) < 0)
		return -1;

	return 0;
}

/* Find lines that were elsewhere in the parent's version of the file. */
static int find_moves_in_parent(
	blame_candidate *moved,
	blame_candidate *remaining,
	blame_candidate *too_small,
	const git_blame *blame,
	git_blob *parent_blob)
{
	blame_candidate searching = { { 0 } }, unmatched = { { 0 } },
	                not_found = { { 0 } };
	const blame_range *range;
	blame_match match;
	size_t i;
	int error = 0;

	candidate_move_ranges(&searching, remaining);

	while (searching.range_count > 0) {
		for (i = 0; i < searching.range_count; i++) {
			range = &searching.ranges[i];
			memset(&match, 0, sizeof(match));

			if ((error = find_match(&match, blame, range,
					parent_blob, 0)) < 0)
				goto done;

			if (match.line_count && match.score > blame->min_move_score)
				error = split_range(moved, &unmatched, range, &match);
			else
				error = candidate_add_range(&not_found,
					range->candidate_start, range->final_start,
					range->count);

			if (error < 0)
				goto done;
		}

		candidate_move_ranges(&searching, &unmatched);

		if ((error = set_aside_small_ranges(too_small, &searching,
				blame, blame->min_move_score)) < 0)
			goto done;
	}

	candidate_move_ranges(remaining, &not_found);

done:
	git__free(searching.ranges);
	git__free(unmatched.ranges);
	git__free(not_found.ranges);
	return error;
}

/*
 * List the files in the parent that lines may have been copied from: those
 * that `commit` modified or deleted, or every file if `include_unmodified`.
 * The file being blamed (`own_path`) has already been searched.
 */
static int load_copy_sources(
	git_diff **diff_out,
	blame_copy_source **sources_out,
	size_t *count_out,
	git_blame *blame,
	git_commit *parent,
	git_commit *commit,
	const char *own_path,
	bool include_unmodified)
{
	git_diff_options diff_opts = GIT_DIFF_OPTIONS_INIT;
	const git_diff_delta *delta;
	blame_copy_source *sources;
	size_t delta_count, count = 0, i;
	int error;

	if (include_unmodified)
		diff_opts.flags |= GIT_DIFF_INCLUDE_UNMODIFIED;

	if ((error = diff_with_parent(diff_out, blame, parent, commit,
			&diff_opts)) < 0)
		return error;

	delta_count = git_diff_num_deltas(*diff_out);

	if ((sources = git__calloc(delta_count + 1,
			sizeof(blame_copy_source))) == NULL)
		return -1;

	for (i = 0; i < delta_count; i++) {
		delta = git_diff_get_delta(*diff_out, i);

		if (delta->status == GIT_DELTA_ADDED ||
		    delta->status == GIT_DELTA_CONFLICTED ||
		    delta->old_file.mode == GIT_FILEMODE_COMMIT ||
		    (own_path && strcmp(delta->old_file.path, own_path) == 0))
			continue;

		sources[count].path = delta->old_file.path;
		git_oid_cpy(&sources[count].blob_id, &delta->old_file.id);
		count++;
	}

	*sources_out = sources;
	*count_out = count;
	return 0;
}

static int line_hash_cmp(const void *a, const void *b)
{
	uint64_t hash_a = *(const uint64_t *)a;
	uint64_t hash_b = *(const uint64_t *)b;

	return (hash_a > hash_b) - (hash_a < hash_b);
}

static int load_copy_blob(
	blame_copy_blob **out,
	git_blame *blame,
	const git_oid *id)
{
	blame_copy_blob *copy_blob;
	const char *contents;
	size_t contents_len;
	int error;

	if (blame_copy_cache_get(out, &blame->copy_cache, id) == 0)
		return 0;

	copy_blob = git__calloc(1, sizeof(blame_copy_blob));
	GIT_ERROR_CHECK_ALLOC(copy_blob);

	if ((error = git_blob_lookup(&copy_blob->blob, blame->repo, id)) < 0)
		goto on_error;

	contents = git_blob_rawcontent(copy_blob->blob);
	contents_len = (size_t)git_blob_rawsize(copy_blob->blob);
	copy_blob->line_count = count_lines(contents, contents_len);

	if ((error = hash_lines(&copy_blob->line_hashes, contents, contents_len,
			copy_blob->line_count, blame->options.flags)) < 0)
		goto on_error;

	qsort(copy_blob->line_hashes, copy_blob->line_count,
		sizeof(uint64_t), line_hash_cmp);

	if ((error = blame_copy_cache_put(&blame->copy_cache,
			git_blob_id(copy_blob->blob), copy_blob)) < 0)
		goto on_error;

	blame->copy_cache_size += contents_len;
	*out = copy_blob;
	return 0;

on_error:
	copy_blob_free(copy_blob);
	return error;
}

/*
 * Whether the lines of a range that are anywhere in the source would be
 * enough for a copy; if not, there's no need for a (much slower) diff.
 */
static bool may_have_copy(
	const git_blame *blame,
	const blame_range *range,
	const blame_copy_blob *source)
{
	size_t end = range->final_start + range->count;
	size_t score = 1, i;

	for (i = range->final_start; i < end; i++) {
		if (!bsearch(&blame->line_hashes[i], source->line_hashes,
				source->line_count, sizeof(uint64_t), line_hash_cmp))
			continue;

		score += blame->alnum_counts[i + 1] - blame->alnum_counts[i];

		if (score > blame->min_copy_score)
			return true;
	}

	return false;
}

/* Find the best match for each range in any of the sources. */
static int find_best_matches(
	blame_match *matches,
	git_blame *blame,
	const blame_candidate *searching,
	const blame_copy_source *sources,
	size_t source_count)
{
	blame_copy_blob *copy_blob;
	const blame_range *range;
	size_t i, j;
	int error;

	for (i = 0; i < source_count; i++) {
		if ((error = load_copy_blob(&copy_blob, blame,
				&sources[i].blob_id)) < 0)
			return error;

		for (j = 0; j < searching->range_count; j++) {
			range = &searching->ranges[j];

			if (may_have_copy(blame, range, copy_blob) &&
			    (error = find_match(&matches[j], blame, range,
					copy_blob->blob, i)) < 0)
				return error;
		}
	}

	return 0;
}

/* Find lines that were in another file in the parent. */
static int find_copies_in_parent(
	git_blame *blame,
	blame_candidate *remaining,
	blame_candidate *too_small,
	git_commit *commit,
	const char *path,
	const blame_parent *parent)
{
	blame_candidate searching = { { 0 } }, unmatched = { { 0 } }, not_found = { { 0 } };
	git_diff *diff = NULL;
	blame_copy_source *sources = NULL, *source;
	blame_match *matches = NULL;
	const blame_range *range;
	const char *source_path;
	size_t source_count = 0, i;
	bool is_new_file, include_unmodified;
	int error;

	if (blame->copy_cache_size > COPY_CACHE_MAX_SIZE)
		copy_cache_clear(blame);

	is_new_file = !parent->path || strcmp(parent->path, path) != 0;

	include_unmodified =
		(blame->options.flags & GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES) ||
		((blame->options.flags & GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES) &&
		 is_new_file);

	if ((error = load_copy_sources(&diff, &sources, &source_count, blame,
			parent->commit, commit, parent->path,
			include_unmodified)) < 0 ||
	    source_count == 0)
		goto done;

	candidate_move_ranges(&searching, remaining);

	while (searching.range_count > 0) {
		git__free(matches);

		if ((matches = git__calloc(searching.range_count,
				sizeof(blame_match))) == NULL) {
			error = -1;
			goto done;
		}

		if ((error = find_best_matches(matches, blame, &searching,
				sources, source_count)) < 0)
			goto done;

		for (i = 0; i < searching.range_count; i++) {
			range = &searching.ranges[i];
			source = &sources[matches[i].source_idx];

			if (!matches[i].line_count ||
			    matches[i].score <= blame->min_copy_score) {
				if ((error = candidate_add_range(&not_found,
						range->candidate_start, range->final_start,
						range->count)) < 0)
					goto done;

				continue;
			}

			if (!source->copied &&
			    ((source_path = git_pool_strdup(&blame->path_pool,
					source->path)) == NULL ||
			     (source->copied = candidate_alloc(
					git_commit_id(parent->commit),
					git_commit_time(parent->commit),
					source_path)) == NULL)) {
				error = -1;
				goto done;
			}

			if ((error = split_range(source->copied, &unmatched,
					range, &matches[i])) < 0)
				goto done;
		}

		candidate_move_ranges(&searching, &unmatched);

		if ((error = set_aside_small_ranges(too_small, &searching,
				blame, blame->min_copy_score)) < 0)
			goto done;
	}

	candidate_move_ranges(remaining, &not_found);

	for (i = 0; i < source_count; i++) {
		if (!sources[i].copied)
			continue;

		error = push_candidate(blame, sources[i].copied);
		sources[i].copied = NULL;

		if (error < 0)
			goto done;
	}

done:
	for (i = 0; i < source_count; i++)
		candidate_free(sources[i].copied);

	git__free(sources);
	git__free(matches);
	git_diff_free(diff);
	git__free(searching.ranges);
	git__free(unmatched.ranges);
	git__free(not_found.ranges);
	return error;
}

/*
 * Look for the remaining lines elsewhere in the parents: first moved within
 * the file, then copied from other files.  Lines that are not found stay in
 * `remaining`.
 */
static int find_moves_and_copies(
	git_blame *blame,
	blame_candidate *remaining,
	git_commit *commit,
	const char *path,
	const blame_parent *parents,
	size_t parent_count)
{
	blame_candidate too_small = { { 0 } };
	blame_candidate *moved = NULL;
	const blame_range *range;
	size_t i;
	int error;

	if ((error = set_aside_small_ranges(&too_small, remaining,
			blame, blame->min_move_score)) < 0)
		goto done;

	for (i = 0; i < parent_count && remaining->range_count > 0; i++) {
		if (!parents[i].path)
			continue;

		if ((moved = candidate_alloc(git_commit_id(parents[i].commit),
				git_commit_time(parents[i].commit),
				parents[i].path)) == NULL) {
			error = -1;
			goto done;
		}

		if ((error = find_moves_in_parent(moved, remaining, &too_small,
				blame, parents[i].blob)) < 0)
			goto done;

		error = push_candidate(blame, moved);
		moved = NULL;

		if (error < 0)
			goto done;
	}

	if (blame->options.flags & GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES) {
		/* Ranges too small to be a move may be big enough to be a copy. */
		if (blame->min_copy_score < blame->min_move_score) {
			for (i = 0; i < too_small.range_count; i++) {
				range = &too_small.ranges[i];

				if ((error = candidate_add_range(remaining,
						range->candidate_start, range->final_start,
						range->count)) < 0)
					goto done;
			}

			too_small.range_count = 0;
		}

		if ((error = set_aside_small_ranges(&too_small, remaining,
				blame, blame->min_copy_score)) < 0)
			goto done;

		/*
		 * Like core git, this includes duplicate parents; they have no
		 * path, so they are searched as if the file were new.
		 */
		for (i = 0; i < parent_count && remaining->range_count > 0; i++) {
			if ((error = find_copies_in_parent(blame, remaining,
					&too_small, commit, path, &parents[i])) < 0)
				goto done;
		}
	}

	for (i = 0; i < too_small.range_count; i++) {
		range = &too_small.ranges[i];

		if ((error = candidate_add_range(remaining, range->candidate_start,
				range->final_start, range->count)) < 0)
			goto done;
	}

done:
	candidate_free(moved);
	git__free(too_small.ranges);
	return error;
}

/* Look up a commit; the zero id is the buffer's uncommitted changes. */
static int lookup_commit(git_commit **out, git_blame *blame, const git_oid *id)
{
	if (blame->fake_commit && git_oid_is_zero(id))
		return git_commit_dup(out, blame->fake_commit);

	return git_commit_lookup(out, blame->repo, id);
}

static size_t parent_count_for(git_blame *blame, const git_commit *commit)
{
	size_t count = git_commit_parentcount(commit);

	return (blame->options.flags & GIT_BLAME_FIRST_PARENT) ?
		min(count, 1) : count;
}

static bool has_oldest_commit(git_blame *blame)
{
	return blame->options.oldest_commits_len > 0 ||
		!git_oid_is_zero(&blame->options.oldest_commit);
}

/* The oldest commit and its ancestors are boundaries, as in git. */
static bool is_out_of_range(git_blame *blame, const git_commit *commit)
{
	if (!has_oldest_commit(blame) ||
	    commit == blame->fake_commit)
		return false;

	return !blame_commit_set_contains(&blame->commits_in_range,
		git_commit_id(commit));
}

/*
 * Compare the current candidate to its parents; where the file is
 * unchanged, move the suspicion to the parent. Where the file is
 * changed against all parents, this candidate is responsible.
 */
static int process_candidate(git_blame *blame, blame_candidate *candidate)
{
	git_commit *commit = NULL;
	git_blob *parent_blob = NULL;
	blame_parent *parents = NULL, *unchanged = NULL;
	const blame_parent *previous = NULL;
	blame_candidate *passed = NULL;
	blame_candidate remaining = { { 0 } }, next = { { 0 } };
	const char *contents;
	size_t contents_len;
	ssize_t *parent_lines = NULL;
	size_t parent_count, line_count, candidate_line, final_line;
	size_t first_passed, first_next, i, j, k;
	ssize_t parent_line;
	const blame_range *range;
	bool boundary;
	int error;

	if ((error = lookup_commit(&commit, blame, &candidate->commit_id)) < 0)
		return error;

	parent_count = parent_count_for(blame, commit);

	boundary = is_out_of_range(blame, commit) ||
		(parent_count == 0 &&
		 !(blame->options.flags & GIT_BLAME_ROOT_NOT_BOUNDARY));

	/* A root or boundary commit takes everything */
	if (parent_count == 0 || boundary) {
		error = record_results(blame, &candidate->commit_id,
			candidate->path, candidate->ranges, candidate->range_count,
			boundary, NULL);
		goto done;
	}

	if (commit == blame->fake_commit) {
		parents = blame->uncommitted_parents;
		unchanged = blame->unchanged_parent;
		blame->uncommitted_parents = NULL;
	} else {
		if ((parents = git__calloc(parent_count, sizeof(blame_parent))) == NULL) {
			error = -1;
			goto done;
		}

		if ((error = resolve_parents(&unchanged, parents, parent_count,
				blame, commit, candidate)) < 0)
			goto done;
	}

	if (unchanged) {
		error = assign_all_to_parent(blame, candidate, unchanged);
		goto done;
	}

	/* Some parent has changes: we need the contents now. */
	if (commit == blame->fake_commit) {
		contents = blame->contents;
		contents_len = blame->contents_len;
	} else {
		/* The child that passed us these lines may have read them. */
		if (!candidate->blob &&
		    (error = git_blob_lookup(&candidate->blob, blame->repo,
				tree_path_blob_id(&candidate->tree_path))) < 0)
			goto done;

		contents = git_blob_rawcontent(candidate->blob);
		contents_len = (size_t)git_blob_rawsize(candidate->blob);
	}

	line_count = count_lines(contents, contents_len);

	/* Take over the candidate's ranges; it is freed by our caller. */
	candidate_move_ranges(&remaining, candidate);

	for (i = 0; i < parent_count && remaining.range_count > 0; i++) {
		if (!parents[i].path)
			continue;

		if ((error = git_blob_lookup(&parent_blob, blame->repo,
				tree_path_blob_id(&parents[i].tree_path))) < 0 ||
		    (error = build_line_mapping(&parent_lines, parent_blob,
				contents, contents_len, line_count,
				blame->options.flags)) < 0)
			goto done;

		if ((passed = candidate_alloc(
				git_commit_id(parents[i].commit),
				git_commit_time(parents[i].commit),
				parents[i].path)) == NULL) {
			error = -1;
			goto done;
		}

		if ((blame->options.flags & GIT_BLAME_TRACK_COPIES_SAME_FILE) &&
		    (error = git_blob_dup(&parents[i].blob, parent_blob)) < 0)
			goto done;

		/* The parent will need these again when it is processed. */
		tree_path_move(&passed->tree_path, &parents[i].tree_path);
		passed->blob = parent_blob;
		parent_blob = NULL;

		for (j = 0; j < remaining.range_count; j++) {
			range = &remaining.ranges[j];
			first_passed = passed->range_count;
			first_next = next.range_count;

			for (k = 0; k < range->count; k++) {
				candidate_line = range->candidate_start + k;
				final_line = range->final_start + k;
				parent_line = (candidate_line < line_count) ?
					parent_lines[candidate_line] : -1;

				if (parent_line >= 0)
					error = candidate_add_line(passed, first_passed,
						(size_t)parent_line, final_line);
				else
					error = candidate_add_line(&next, first_next,
						candidate_line, final_line);

				if (error < 0)
					goto done;
			}
		}

		git__free(parent_lines);
		parent_lines = NULL;

		error = push_candidate(blame, passed);
		passed = NULL;
		if (error < 0)
			goto done;

		candidate_move_ranges(&remaining, &next);
	}

	if ((blame->options.flags & GIT_BLAME_TRACK_COPIES_SAME_FILE) &&
	    remaining.range_count > 0 &&
	    (error = find_moves_and_copies(blame, &remaining, commit,
			candidate->path, parents, parent_count)) < 0)
		goto done;

	/* As in git, the previous commit is the first parent with the file. */
	for (i = 0; i < parent_count && !previous; i++) {
		if (parents[i].path)
			previous = &parents[i];
	}

	error = record_results(blame, &candidate->commit_id, candidate->path,
		remaining.ranges, remaining.range_count, false, previous);

done:
	git__free(parent_lines);
	candidate_free(passed);
	git__free(remaining.ranges);
	git__free(next.ranges);
	blame_parents_free(parents, parent_count);
	git_blob_free(parent_blob);
	git_commit_free(commit);
	return error;
}

static int blame_lines(git_blame *blame)
{
	git_commit *start = blame->fake_commit ?
		blame->fake_commit : blame->start_commit;
	blame_candidate *candidate, *queued;
	size_t first, last, i;
	int error;

	candidate = candidate_alloc(git_commit_id(start),
		git_commit_time(start),
		blame->path);
	GIT_ERROR_CHECK_ALLOC(candidate);

	for (i = 0; i < blame->line_ranges.size; i++) {
		if (line_range_bounds(&first, &last, blame, i) &&
		    candidate_add_range(candidate, first, first, last - first) < 0) {
			candidate_free(candidate);
			return -1;
		}
	}

	if ((error = push_candidate(blame, candidate)) < 0)
		return error;

	while (blame->remaining > 0 &&
	       (candidate = git_pqueue_pop(&blame->candidates)) != NULL) {
		queued = NULL;

		/* Lines that reach this commit from now on queue it anew. */
		if (blame_candidate_map_get(&queued, &blame->pending, &candidate->commit_id) == 0 &&
		    queued == candidate)
			blame_candidate_map_remove(&blame->pending, &candidate->commit_id);

		error = process_candidate(blame, candidate);
		candidate_free(candidate);

		if (error < 0)
			return error;
	}

	return 0;
}

static int fill_signature(
	git_signature **out,
	git_mailmap *mailmap,
	const git_signature *signature)
{
	if (!signature) {
		*out = NULL;
		return 0;
	}

	return mailmap ?
		git_mailmap_resolve_signature(out, mailmap, signature) :
		git_signature_dup(out, signature);
}

/*
 * Whether a line follows on from the one before it, in the same file at the
 * same commit.  When there is a gap, lines were deleted between them.
 */
static bool is_same_hunk(
	const blame_line_result *previous,
	const blame_line_result *result)
{
	return git_oid_equal(&previous->commit_id, &result->commit_id) &&
		previous->status == result->status &&
		previous->orig_line + 1 == result->orig_line &&
		(previous->path == result->path ||
		 (previous->path && result->path &&
		  strcmp(previous->path, result->path) == 0));
}

/*
 * Like core git's blame, the summary is the first line of the message that
 * is not blank. Unlike `git_commit_summary`, it does not join the lines of
 * the first paragraph.
 */
static const char *commit_summary(git_blame *blame, const git_commit *commit)
{
	bool raw = (blame->options.flags & GIT_BLAME_RAW_TEXT) != 0;
	const char *line = raw ?
		git_commit_message_raw(commit) : git_commit_message(commit);
	const char *pos;
	char id[GIT_OID_MAX_HEXSIZE + 3];

	for (pos = line; git__isspace(*pos); pos++) {
		if (*pos == '\n')
			line = pos + 1;
	}

	if (!*pos) {
		p_snprintf(id, sizeof(id), "(%s)", git_oid_tostr_s(git_commit_id(commit)));
		return git_pool_strdup(&blame->path_pool, id);
	}

	return git_pool_strndup(&blame->path_pool, line, strcspn(line, "\n"));
}

static int fill_signatures(
	git_blame_hunk *hunk,
	git_blame *blame,
	const git_commit *commit)
{
	const git_signature *author = git_commit_author(commit);
	const git_signature *committer = git_commit_committer(commit);
	git_signature *raw_author = NULL, *raw_committer = NULL;
	int error;

	if (blame->options.flags & GIT_BLAME_RAW_TEXT) {
		if ((error = git_commit__raw_signatures(&raw_author,
				&raw_committer, commit)) < 0)
			return error;

		author = raw_author;
		committer = raw_committer;
	}

	if ((error = fill_signature(&hunk->final_signature,
	                            blame->mailmap, author)) == 0)
		error = fill_signature(&hunk->final_committer,
		                       blame->mailmap, committer);

	git_signature_free(raw_author);
	git_signature_free(raw_committer);
	return error;
}

static int collect_range_hunks(git_blame *blame, size_t first, size_t last)
{
	size_t i, run;
	git_commit *commit;
	git_blame_hunk *hunk;
	blame_line_result *result;
	int error = 0;

	for (i = first; i < last; i += run) {
		result = &blame->results[i];

		run = 1;
		while (i + run < last && is_same_hunk(&result[run - 1], &result[run]))
			run++;

		hunk = git_array_alloc(blame->hunks);
		GIT_ERROR_CHECK_ALLOC(hunk);
		memset(hunk, 0, sizeof(*hunk));

		hunk->final_start_line_number = i + 1; /* 1-based */
		hunk->lines_in_hunk = run;
		hunk->orig_start_line_number = result->orig_line + 1; /* 1-based */
		hunk->boundary = result->boundary;
		hunk->status = result->status;
		hunk->orig_path = result->path ? result->path : "";
		hunk->previous_path = result->previous_path;

		git_oid_cpy(&hunk->final_commit_id, &result->commit_id);
		git_oid_cpy(&hunk->orig_commit_id, &result->commit_id);
		git_oid_cpy(&hunk->previous_commit_id, &result->previous_commit_id);

		/* git_blame_buffer does not describe uncommitted changes */
		if (result->status != GIT_BLAME_HUNK_COMMITTED &&
		    (result->status != GIT_BLAME_HUNK_UNCOMMITTED ||
		     !blame->describe_uncommitted))
			continue;

		if ((error = lookup_commit(&commit, blame, &result->commit_id)) < 0)
			return error;

		if ((error = fill_signatures(hunk, blame, commit)) < 0) {
			git_commit_free(commit);
			return error;
		}

		/* Copied lines are blamed on the commit that last changed them. */
		hunk->orig_signature = hunk->final_signature;
		hunk->orig_committer = hunk->final_committer;

		hunk->summary = commit_summary(blame, commit);
		git_commit_free(commit);

		GIT_ERROR_CHECK_ALLOC(hunk->summary);
	}

	return 0;
}

static int collect_hunks(git_blame *blame)
{
	size_t first, last, i;
	int error;

	for (i = 0; i < blame->line_ranges.size; i++) {
		if (line_range_bounds(&first, &last, blame, i) &&
		    (error = collect_range_hunks(blame, first, last)) < 0)
			return error;
	}

	return 0;
}

int git_blame_options_init(git_blame_options *opts, unsigned int version)
{
	GIT_INIT_STRUCTURE_FROM_TEMPLATE(
		opts, version, git_blame_options, GIT_BLAME_OPTIONS_INIT);
	return 0;
}

static int setup_start_commit(git_blame *blame)
{
	git_object *object = NULL;
	git_oid start_id;
	int error;

	if (!git_oid_is_zero(&blame->options.newest_commit))
		git_oid_cpy(&start_id, &blame->options.newest_commit);
	else if ((error = git_reference_name_to_id(&start_id, blame->repo, "HEAD")) < 0)
		return error;

	if ((error = git_object_lookup(&object, blame->repo, &start_id, GIT_OBJECT_ANY)) == 0)
		error = git_object_peel((git_object **)&blame->start_commit,
			object, GIT_OBJECT_COMMIT);

	git_object_free(object);
	return error;
}

/* `source` is where the uncommitted contents are from. */
static int setup_fake_commit(git_blame *blame, const char *source, bool external)
{
	const char *name = external ? "External file (--contents)" : "Not Committed Yet";
	const char *email = external ? "external.file" : "not.committed.yet";
	git_commit *commit;
	git_oid *parent_id;
	git_str message = GIT_STR_INIT;

	commit = git__calloc(1, sizeof(git_commit));
	GIT_ERROR_CHECK_ALLOC(commit);

	commit->object.cached.flags = GIT_CACHE_STORE_PARSED;
	commit->object.cached.type = GIT_OBJECT_COMMIT;
	commit->object.repo = blame->repo;
	git_oid_clear(&commit->object.cached.oid, blame->repo->oid_type);

	/* The commit starts with no references; take the only one. */
	git_cached_obj_incref(commit);
	blame->fake_commit = commit;

	parent_id = git_array_alloc(commit->parent_ids);
	GIT_ERROR_CHECK_ALLOC(parent_id);
	git_oid_cpy(parent_id, git_commit_id(blame->start_commit));

	if (git_signature_now(&commit->author, name, email) < 0 ||
	    git_signature_dup(&commit->committer, commit->author) < 0 ||
	    git_str_printf(&message, "Version of %s from %s", blame->path, source) < 0)
		return -1;

	commit->raw_message = git_str_detach(&message);
	return 0;
}

static int add_merge_parent(const git_oid *id, void *payload)
{
	git_commit *commit = payload;
	git_oid *parent_id;

	parent_id = git_array_alloc(commit->parent_ids);
	GIT_ERROR_CHECK_ALLOC(parent_id);
	git_oid_cpy(parent_id, id);

	return 0;
}

/* Like core git, an unfinished merge's other commits are parents, too. */
static int setup_merge_parents(git_blame *blame)
{
	int error;

	error = git_repository_mergehead_foreach(blame->repo,
		add_merge_parent, blame->fake_commit);

	if (error == GIT_ENOTFOUND) {
		git_error_clear();
		error = 0;
	}

	return error;
}

/* The deprecated `git_blame_buffer` never filters its buffer. */
static bool should_filter(const git_blame *blame)
{
	return blame->describe_uncommitted &&
		!(blame->options.flags & GIT_BLAME_DISABLE_FILTERS);
}

static int filter_contents(git_blame *blame, const char *buf, size_t buf_len)
{
	git_filter_list *filters = NULL;
	int error;

	if ((error = git_filter_list_load(&filters, blame->repo, NULL,
			blame->path, GIT_FILTER_TO_ODB, GIT_FILTER_ALLOW_UNSAFE)) == 0)
		error = git_filter_list__apply_to_buffer(&blame->contents_buf,
			filters, buf, buf_len);

	git_filter_list_free(filters);
	return error;
}

static int setup_contents(
	git_blame *blame,
	const char *buf,
	size_t buf_len,
	bool filter)
{
	int error;

	if (filter)
		error = filter_contents(blame, buf, buf_len);
	else
		error = git_str_set(&blame->contents_buf, buf, buf_len);

	if (error < 0)
		return error;

	blame->contents = blame->contents_buf.ptr;
	blame->contents_len = blame->contents_buf.size;

	return setup_lines(blame);
}

/*
 * Uncommitted contents must be for a file that is in one of the parents,
 * even if its type has changed since, or in the index.
 */
static int validate_uncommitted_path(git_blame *blame)
{
	blame_tree_path tree_path = { 0 };
	git_index *index = NULL;
	size_t i;
	int error;

	for (i = 0; i < blame->uncommitted_parent_count; i++) {
		error = parent_file_bypath(&tree_path,
			blame->uncommitted_parents[i].commit, blame->path, 0, NULL);

		if (error == 0)
			tree_path_dispose(&tree_path);

		if (error != GIT_ENOTFOUND)
			return error;
	}

	if ((error = git_repository_index(&index, blame->repo)) == 0 &&
	    (error = git_index_read(index, false)) == 0)
		error = git_index_find(NULL, index, blame->path);

	git_index_free(index);
	return error;
}

/* Find the file that the uncommitted contents came from in each parent. */
static int setup_uncommitted_parents(
	git_blame *blame,
	git_filemode_t file_mode)
{
	git_object_id_options id_opts = GIT_OBJECT_ID_OPTIONS_INIT;
	blame_candidate candidate = { { 0 } };
	blame_parent *parent;
	size_t count, i;
	int error;

	count = parent_count_for(blame, blame->fake_commit);

	blame->uncommitted_parents = git__calloc(count, sizeof(blame_parent));
	GIT_ERROR_CHECK_ALLOC(blame->uncommitted_parents);
	blame->uncommitted_parent_count = count;

	/* There are no trees that lead to the contents, only a blob. */
	candidate.path = blame->path;
	candidate.tree_path.ids = git__malloc(sizeof(git_oid));
	GIT_ERROR_CHECK_ALLOC(candidate.tree_path.ids);
	candidate.tree_path.count = 1;
	candidate.tree_path.file_mode = file_mode;

	id_opts.object_type = GIT_OBJECT_BLOB;
	id_opts.oid_type = blame->repo->oid_type;

	if ((error = git_object_id_from_buffer(candidate.tree_path.ids,
			blame->contents, blame->contents_len, &id_opts)) < 0 ||
	    (error = resolve_parents(&blame->unchanged_parent,
			blame->uncommitted_parents, count, blame,
			blame->fake_commit, &candidate)) < 0)
		goto done;

	for (i = 0; i < count; i++) {
		parent = &blame->uncommitted_parents[i];

		if (parent->path) {
			git_oid_cpy(&blame->previous_commit_id,
				git_commit_id(parent->commit));
			blame->previous_path = parent->path;
			goto done;
		}
	}

	error = validate_uncommitted_path(blame);

done:
	tree_path_dispose(&candidate.tree_path);
	return error;
}

static int setup_blame_from_buffer(
	git_blame *blame,
	const char *buf,
	size_t buf_len,
	git_filemode_t file_mode,
	const char *contents_source)
{
	const char *source = "buffer";
	bool external = false, filter = false;
	int error;

	/* Only a file in the working directory has a mode; it's been filtered. */
	if (file_mode) {
		source = blame->path;
	} else {
		filter = should_filter(blame);

		if (contents_source) {
			source = contents_source;
			external = true;
		}
	}

	if ((error = setup_start_commit(blame)) < 0 ||
	    (error = setup_fake_commit(blame, source, external)) < 0 ||
	    (error = setup_merge_parents(blame)) < 0 ||
	    (error = setup_contents(blame, buf, buf_len, filter)) < 0)
		return error;

	return setup_uncommitted_parents(blame, file_mode);
}

static int setup_blame_from_commit(git_blame *blame)
{
	int error;

	if ((error = setup_start_commit(blame)) < 0 ||
	    (error = git_object_lookup_bypath((git_object **)&blame->contents_blob,
			(git_object *)blame->start_commit, blame->path, GIT_OBJECT_BLOB)) < 0)
		return error;

	git_oid_cpy(&blame->previous_commit_id, git_commit_id(blame->start_commit));
	blame->previous_path = blame->path;
	blame->contents = git_blob_rawcontent(blame->contents_blob);
	blame->contents_len = (size_t)git_blob_rawsize(blame->contents_blob);

	return setup_lines(blame);
}

/* Find the commits that the oldest commit cannot reach. */
static int setup_commit_range(git_blame *blame)
{
	git_revwalk *walk = NULL;
	git_oid commit_id, *key;
	size_t i;
	int error;

	if (!has_oldest_commit(blame))
		return 0;

	if ((error = git_revwalk_new(&walk, blame->repo)) < 0 ||
	    (error = git_revwalk_push(walk, git_commit_id(blame->start_commit))) < 0)
		goto done;

	if (!git_oid_is_zero(&blame->options.oldest_commit) &&
	    (error = git_revwalk_hide(walk, &blame->options.oldest_commit)) < 0)
		goto done;

	for (i = 0; i < blame->options.oldest_commits_len; i++) {
		if ((error = git_revwalk_hide(walk,
				&blame->options.oldest_commits[i])) < 0)
			goto done;
	}

	/* The other commits in an unfinished merge */
	for (i = 1; i < blame->uncommitted_parent_count; i++) {
		if ((error = git_revwalk_push(walk, git_commit_parent_id(
				blame->fake_commit, (unsigned int)i))) < 0)
			goto done;
	}

	if ((blame->options.flags & GIT_BLAME_FIRST_PARENT) &&
	    (error = git_revwalk_simplify_first_parent(walk)) < 0)
		goto done;

	while ((error = git_revwalk_next(&commit_id, walk)) == 0) {
		/* The set only keeps a pointer to the id. */
		if ((key = git_pool_malloc(&blame->path_pool, sizeof(git_oid))) == NULL) {
			error = -1;
			goto done;
		}

		git_oid_cpy(key, &commit_id);

		if ((error = blame_commit_set_add(&blame->commits_in_range, key)) < 0)
			goto done;
	}

	if (error == GIT_ITEROVER)
		error = 0;

done:
	git_revwalk_free(walk);
	return error;
}

/* Copy the caller's `oldest_commits`, which an update may need later. */
static int setup_oldest_commits(git_blame *blame)
{
	git_oid *ids;
	size_t len;

	if (!blame->options.oldest_commits_len)
		return 0;

	GIT_ERROR_CHECK_ALLOC_MULTIPLY(&len,
		blame->options.oldest_commits_len, sizeof(git_oid));

	ids = git_pool_malloc(&blame->path_pool, len);
	GIT_ERROR_CHECK_ALLOC(ids);

	memcpy(ids, blame->options.oldest_commits, len);
	blame->options.oldest_commits = ids;
	return 0;
}

/* Mark the lines from `first` until `last`, which are outside the ranges. */
static void mark_unblamed(git_blame *blame, size_t first, size_t last)
{
	size_t i;

	for (i = first; i < last; i++) {
		blame->results[i].path = blame->path;
		blame->results[i].status = GIT_BLAME_HUNK_UNBLAMED;
	}
}

/* Mark the lines outside the ranges, and count the lines inside them. */
static size_t mark_lines_outside_ranges(git_blame *blame)
{
	size_t first, last, next = 0, count = 0, i;

	for (i = 0; i < blame->line_ranges.size; i++) {
		if (!line_range_bounds(&first, &last, blame, i))
			continue;

		mark_unblamed(blame, next, first);
		count += last - first;
		next = last;
	}

	mark_unblamed(blame, next, blame->line_count);
	return count;
}

/* Use the line ranges from `base`, if it's given, instead of the options. */
static int blame_file_with_base(
	git_blame **out,
	git_repository *repo,
	const char *path,
	const char *buffer,
	size_t buffer_len,
	git_filemode_t file_mode,
	const git_blame_options *given_opts,
	bool describe_uncommitted,
	const git_blame *base)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_blame *blame = NULL;
	int error = 0;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);
	GIT_ASSERT_ARG(path);

	if (given_opts) {
		GIT_ERROR_CHECK_VERSION(
			given_opts, GIT_BLAME_OPTIONS_VERSION, "git_blame_options");
		memcpy(&opts, given_opts, sizeof(git_blame_options));
		GIT_ASSERT_ARG(opts.ranges || !opts.ranges_len);
		GIT_ASSERT_ARG(opts.oldest_commits || !opts.oldest_commits_len);
	}

	if (opts.oldest_commits_len && !git_oid_is_zero(&opts.oldest_commit)) {
		git_error_set(GIT_ERROR_INVALID,
			"blame options have both an oldest commit and a list of them");
		return GIT_EINVALID;
	}

	blame = blame_alloc(repo, opts, path);
	GIT_ERROR_CHECK_ALLOC(blame);

	blame->describe_uncommitted = describe_uncommitted;

	if ((error = setup_oldest_commits(blame)) < 0)
		goto done;

	if (opts.flags & GIT_BLAME_USE_MAILMAP &&
	    (error = git_mailmap_from_repository(&blame->mailmap, repo)) < 0)
		goto done;

	if (buffer)
		error = setup_blame_from_buffer(blame, buffer, buffer_len,
			file_mode, opts.contents_source);
	else
		error = setup_blame_from_commit(blame);

	if (error < 0 ||
	    (error = base ? copy_line_ranges(blame, base) :
			setup_line_ranges(blame, &opts)) < 0 ||
	    (error = setup_copy_detection(blame)) < 0)
		goto done;

	blame->remaining = mark_lines_outside_ranges(blame);

	if (blame->remaining > 0 &&
	    ((error = setup_commit_range(blame)) < 0 ||
	     (error = blame_lines(blame)) < 0))
		goto done;

	if ((error = collect_hunks(blame)) < 0)
		goto done;

	*out = blame;
	blame = NULL;

done:
	git_blame_free(blame);
	return error;
}

/*
 * When symlinks aren't supported, they are checked out as regular files;
 * only the index knows that they're symlinks.
 */
static int fix_unsupported_symlink_mode(
	git_filemode_t *file_mode,
	git_repository *repo,
	const char *path)
{
	git_index *index = NULL;
	const git_index_entry *entry;
	int symlinks_supported, error;

	if (GIT_MODE_TYPE(*file_mode) != GIT_MODE_TYPE(GIT_FILEMODE_BLOB))
		return 0;

	if ((error = git_repository__configmap_lookup(&symlinks_supported,
			repo, GIT_CONFIGMAP_SYMLINKS)) < 0 || symlinks_supported)
		return error;

	if ((error = git_repository_index(&index, repo)) < 0 ||
	    (error = git_index_read(index, false)) < 0)
		goto done;

	/* In a conflict, use our side. */
	if ((entry = git_index_get_bypath(index, path, GIT_INDEX_STAGE_NORMAL)) == NULL)
		entry = git_index_get_bypath(index, path, GIT_INDEX_STAGE_OURS);

	if (entry && entry->mode == GIT_FILEMODE_LINK)
		*file_mode = GIT_FILEMODE_LINK;

	git_error_clear();

done:
	git_index_free(index);
	return error;
}

/* Blame the working directory's copy of the file, filtered as for `git add`. */
static int blame_workdir(
	git_blame **out,
	git_repository *repo,
	const char *path,
	const git_blame_options *options)
{
	git_reader *reader = NULL;
	git_str contents = GIT_STR_INIT;
	git_filemode_t file_mode;
	int error;

	/* The contents aren't written, so `core.safecrlf` doesn't apply. */
	if ((error = git_reader_for_workdir(&reader, repo, false,
			GIT_FILTER_ALLOW_UNSAFE)) < 0 ||
	    (error = git_reader_read(&contents, NULL, &file_mode, reader, path)) < 0 ||
	    (error = fix_unsupported_symlink_mode(&file_mode, repo, path)) < 0)
		goto done;

	error = blame_file_with_base(out, repo, path, contents.ptr, contents.size,
		file_mode, options, true, NULL);

done:
	git_str_dispose(&contents);
	git_reader_free(reader);
	return error;
}

static int blame_file(
	git_blame **out,
	git_repository *repo,
	const char *path,
	const char *buffer,
	size_t buffer_len,
	git_filemode_t file_mode,
	const git_blame_options *given_opts,
	bool describe_uncommitted)
{
	return blame_file_with_base(out, repo, path, buffer, buffer_len,
		file_mode, given_opts, describe_uncommitted, NULL);
}

int git_blame_file(
	git_blame **out,
	git_repository *repo,
	const char *path,
	git_blame_options *options)
{
	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);
	GIT_ASSERT_ARG(path);

	GIT_ERROR_CHECK_VERSION(
		options, GIT_BLAME_OPTIONS_VERSION, "git_blame_options");

	if ((!options || git_oid_is_zero(&options->newest_commit)) &&
	    !git_repository_is_bare(repo))
		return blame_workdir(out, repo, path, options);

	return blame_file(out, repo, path, NULL, 0, 0, options, true);
}

int git_blame_file_from_buffer(
	git_blame **out,
	git_repository *repo,
	const char *path,
	const char *buffer,
	size_t buffer_len,
	git_blame_options *options)
{
	return blame_file(out, repo, path, buffer, buffer_len, 0, options, true);
}

int git_blame_file_from_disk(
	git_blame **out,
	git_repository *repo,
	const char *path,
	const char *disk_path,
	git_blame_options *options)
{
	git_blame_options opts = GIT_BLAME_OPTIONS_INIT;
	git_str contents = GIT_STR_INIT;
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);
	GIT_ASSERT_ARG(path);
	GIT_ASSERT_ARG(disk_path);

	GIT_ERROR_CHECK_VERSION(
		options, GIT_BLAME_OPTIONS_VERSION, "git_blame_options");

	if (options)
		memcpy(&opts, options, sizeof(git_blame_options));

	if (!opts.contents_source)
		opts.contents_source = disk_path;

	if ((error = git_futils_readbuffer(&contents, disk_path)) == 0)
		error = blame_file(out, repo, path, contents.ptr, contents.size,
			0, &opts, true);

	git_str_dispose(&contents);
	return error;
}

/*
 * Blame a buffer using the results in `base`, instead of walking the
 * history again: one diff finds the lines that `base` already blamed.
 * It can't find lines that were moved or copied, those need a new blame.
 */
static int blame_update(
	git_blame **out,
	git_blame *base,
	const char *buffer,
	size_t buffer_len,
	bool describe_uncommitted)
{
	git_blame *blame;
	git_blame_options opts;
	blame_line_map map = {0};
	blame_line_result *result;
	const blame_line_result *base_result;
	const char *base_path = NULL, *path = NULL;
	const char *base_previous_path = NULL, *previous_path = NULL;
	size_t i;
	int error;

	if (base->options.flags & GIT_BLAME_TRACK_COPIES_SAME_FILE) {
		opts = base->options;
		git_oid_cpy(&opts.newest_commit, git_commit_id(base->start_commit));

		return blame_file_with_base(out, base->repo, base->path,
			buffer, buffer_len, 0, &opts, describe_uncommitted, base);
	}

	blame = blame_alloc(base->repo, base->options, base->path);
	GIT_ERROR_CHECK_ALLOC(blame);

	blame->describe_uncommitted = describe_uncommitted;

	if ((error = setup_oldest_commits(blame)) < 0)
		goto done;

	if ((error = copy_line_ranges(blame, base)) < 0)
		goto done;

	git_oid_cpy(&blame->previous_commit_id, &base->previous_commit_id);

	if (base->previous_path) {
		blame->previous_path = git_pool_strdup(&blame->path_pool,
			base->previous_path);
		GIT_ERROR_CHECK_ALLOC(blame->previous_path);
	}

	if ((blame->options.flags & GIT_BLAME_USE_MAILMAP) &&
	    (error = git_mailmap_from_repository(&blame->mailmap, blame->repo)) < 0)
		goto done;

	if ((error = git_commit_dup(&blame->start_commit, base->start_commit)) < 0 ||
	    (describe_uncommitted && (error = setup_fake_commit(blame, "buffer", false)) < 0) ||
	    (error = setup_contents(blame, buffer, buffer_len,
			should_filter(blame))) < 0 ||
	    (error = line_map_init(&map, blame->line_count)) < 0 ||
	    (error = line_map_from_diff(&map,
			base->contents, base->contents_len,
			blame->contents, blame->contents_len,
			blame->options.flags)) < 0)
		goto done;

	for (i = 0; i < blame->line_count; i++) {
		result = &blame->results[i];
		base_result = NULL;

		if (map.parent_lines[i] >= 0)
			base_result = &base->results[map.parent_lines[i]];

		/* New in the buffer, or not blamed on a commit in the base. */
		if (!base_result || base_result->status != GIT_BLAME_HUNK_COMMITTED) {
			git_oid_clear(&result->commit_id, blame->repo->oid_type);
			result->path = blame->path;
			result->orig_line = i;
			result->status = base_result ?
				base_result->status : GIT_BLAME_HUNK_UNCOMMITTED;

			if (result->status == GIT_BLAME_HUNK_UNCOMMITTED &&
			    blame->previous_path) {
				git_oid_cpy(&result->previous_commit_id,
					&blame->previous_commit_id);
				result->previous_path = blame->previous_path;
			}

			continue;
		}

		/* `base` may be freed before this blame is. */
		if (base_result->path != base_path) {
			base_path = base_result->path;
			path = git_pool_strdup(&blame->path_pool, base_path);

			if (!path) {
				error = -1;
				goto done;
			}
		}

		if (base_result->previous_path != base_previous_path) {
			base_previous_path = base_result->previous_path;
			previous_path = base_previous_path ?
				git_pool_strdup(&blame->path_pool, base_previous_path) :
				NULL;

			if (base_previous_path && !previous_path) {
				error = -1;
				goto done;
			}
		}

		*result = *base_result;
		result->path = path;
		result->previous_path = previous_path;
	}

	mark_lines_outside_ranges(blame);

	if ((error = collect_hunks(blame)) < 0)
		goto done;

	*out = blame;
	blame = NULL;

done:
	git__free(map.parent_lines);
	git_blame_free(blame);
	return error;
}

int git_blame_update_from_buffer(
	git_blame **out,
	git_blame *base,
	const char *buffer,
	size_t buffer_len)
{
	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(base);
	GIT_ASSERT_ARG(buffer);

	return blame_update(out, base, buffer, buffer_len, true);
}

#ifndef GIT_DEPRECATE_HARD

int git_blame_buffer(
	git_blame **out,
	git_blame *base,
	const char *buffer,
	size_t buffer_len)
{
	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(base);
	GIT_ASSERT_ARG(buffer);

	return blame_update(out, base, buffer, buffer_len, false);
}

#endif

size_t git_blame_linecount(git_blame *blame)
{
	GIT_ASSERT_ARG(blame);
	return blame->line_count;
}

size_t git_blame_hunkcount(git_blame *blame)
{
	GIT_ASSERT_ARG(blame);
	return git_array_size(blame->hunks);
}

const git_blame_hunk *git_blame_hunk_byindex(git_blame *blame, size_t index)
{
	GIT_ASSERT_ARG_WITH_RETVAL(blame, NULL);
	return git_array_get(blame->hunks, index);
}

const git_blame_hunk *git_blame_hunk_byline(git_blame *blame, size_t lineno)
{
	size_t low = 0, mid, high;
	git_blame_hunk *hunk;

	GIT_ASSERT_ARG_WITH_RETVAL(blame, NULL);

	if (lineno == 0 || lineno > blame->line_count)
		return NULL;

	/* Hunks are sorted by final_start_line_number and do not overlap */
	high = git_array_size(blame->hunks);

	while (low < high) {
		mid = low + (high - low) / 2;
		hunk = git_array_get(blame->hunks, mid);

		if (lineno < hunk->final_start_line_number)
			high = mid;
		else if (lineno >= hunk->final_start_line_number + hunk->lines_in_hunk)
			low = mid + 1;
		else
			return hunk;
	}

	return NULL;
}

const git_blame_line *git_blame_line_byindex(git_blame *blame, size_t idx)
{
	GIT_ASSERT_ARG_WITH_RETVAL(blame, NULL);

	if (idx == 0 || idx > blame->line_count)
		return NULL;

	return &blame->lines[idx - 1];
}

/* -------------------------------------------------------------------------
 * Deprecated API shims
 * ---------------------------------------------------------------------- */

#ifndef GIT_DEPRECATE_HARD

int git_blame_init_options(git_blame_options *opts, unsigned int version)
{
	return git_blame_options_init(opts, version);
}

uint32_t git_blame_get_hunk_count(git_blame *blame)
{
	return (uint32_t)git_blame_hunkcount(blame);
}

const git_blame_hunk *git_blame_get_hunk_byindex(git_blame *blame, uint32_t index)
{
	return git_blame_hunk_byindex(blame, (size_t)index);
}

const git_blame_hunk *git_blame_get_hunk_byline(git_blame *blame, size_t lineno)
{
	return git_blame_hunk_byline(blame, lineno);
}

#endif
