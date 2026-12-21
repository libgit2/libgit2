/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "blame.h"

#include "git2/blame.h"
#include "git2/blob.h"
#include "git2/commit.h"
#include "git2/diff.h"
#include "git2/mailmap.h"
#include "git2/object.h"
#include "git2/patch.h"
#include "git2/refs.h"
#include "git2/revwalk.h"
#include "git2/signature.h"
#include "git2/tree.h"

#include "common.h"
#include "diff.h"
#include "diff_gitsim.h"
#include "diff_tform.h"
#include "diff_xdiff.h"
#include "futils.h"
#include "odb.h"
#include "pool.h"
#include "tree.h"
#include "util.h"
#include "xtypes.h"
#include "xutils.h"

GIT_HASHMAP_OID_FUNCTIONS(blame_suspect_map, GIT_HASHMAP_INLINE, blame_suspect *)
GIT_HASHMAP_OID_FUNCTIONS(blame_commit_set, GIT_HASHMAP_INLINE, bool)
GIT_HASHMAP_OID_FUNCTIONS(blame_blob_cache, GIT_HASHMAP_INLINE, blame_source_blob *)

typedef git_array_t(uint64_t) blame_hash_array;
typedef git_array_t(size_t) blame_size_array;

static void blob_cache_clear(git_blame *blame);

/* -------------------------------------------------------------------------
 * Suspects
 * ---------------------------------------------------------------------- */

static blame_suspect *suspect_alloc(
	const git_oid *commit_id,
	int64_t        commit_time,
	const char    *path)
{
	blame_suspect *s = git__calloc(1, sizeof(*s));
	if (!s)
		return NULL;

	git_oid_cpy(&s->commit_id, commit_id);
	s->commit_time = commit_time;

	s->path = git__strdup(path);
	if (!s->path) {
		git__free(s);
		return NULL;
	}
	return s;
}

static void suspect_free(blame_suspect *s)
{
	if (!s)
		return;
	git__free(s->path);
	git__free(s->file.ids);
	git_blob_free(s->blob);
	git__free(s->ranges);
	git__free(s);
}

static int suspect_add_range(
	blame_suspect *s,
	uint32_t suspect_start,
	uint32_t final_start,
	uint32_t count)
{
	if (count == 0)
		return 0;

	/* Coalesce with the last range if contiguous in both coordinate spaces */
	if (s->range_count > 0) {
		blame_range *last = &s->ranges[s->range_count - 1];
		if (last->suspect_start + last->count == suspect_start &&
		    last->final_start   + last->count == final_start) {
			last->count += count;
			return 0;
		}
	}

	if (s->range_count >= s->range_alloc) {
		size_t new_alloc = s->range_alloc ? s->range_alloc * 2 : 8;
		blame_range *new_ranges = git__reallocarray(
			s->ranges, new_alloc, sizeof(blame_range));
		if (!new_ranges)
			return -1;
		s->ranges     = new_ranges;
		s->range_alloc = new_alloc;
	}

	s->ranges[s->range_count].suspect_start = suspect_start;
	s->ranges[s->range_count].final_start   = final_start;
	s->ranges[s->range_count].count         = count;
	s->range_count++;
	return 0;
}

/* Append a range as it is: unlike suspect_add_range, never coalesce. */
static int ranges_append(blame_suspect *s, const blame_range *r)
{
	if (s->range_count >= s->range_alloc) {
		size_t new_alloc = s->range_alloc ? s->range_alloc * 2 : 8;
		blame_range *new_ranges = git__reallocarray(
			s->ranges, new_alloc, sizeof(blame_range));
		GIT_ERROR_CHECK_ALLOC(new_ranges);
		s->ranges = new_ranges;
		s->range_alloc = new_alloc;
	}

	s->ranges[s->range_count++] = *r;
	return 0;
}

static void ranges_clear(blame_suspect *s)
{
	git__free(s->ranges);
	s->ranges = NULL;
	s->range_count = s->range_alloc = 0;
}

/* Move the ranges of `src` to `dst` (which must be empty). */
static void ranges_take(blame_suspect *dst, blame_suspect *src)
{
	dst->ranges = src->ranges;
	dst->range_count = src->range_count;
	dst->range_alloc = src->range_alloc;
	src->ranges = NULL;
	src->range_count = src->range_alloc = 0;
}

/*
 * Add one line to `s`, extending the last range if it was added since
 * `mark` (the range count before) and the line follows on from it.
 *
 * This keeps ranges that arrived separately apart, as git keeps its
 * blame entries apart until the end: it makes no difference to which
 * commit a line is blamed on, but it does to looking for moves and
 * copies, which looks for the best match of each range in turn.
 */
static int range_add_line(
	blame_suspect *s,
	size_t         mark,
	uint32_t       suspect_line,
	uint32_t       final_line)
{
	blame_range r = { suspect_line, final_line, 1 };

	if (s->range_count > mark) {
		blame_range *last = &s->ranges[s->range_count - 1];

		if (last->suspect_start + last->count == suspect_line &&
		    last->final_start + last->count == final_line) {
			last->count++;
			return 0;
		}
	}

	return ranges_append(s, &r);
}

/*
 * Priority-queue comparator.  git_pqueue pops the smallest element, so
 * order newer commits first to visit children before their parents.
 * Correctness does not depend on this order (a commit that receives
 * lines after it was processed is simply processed again), but walking
 * newest-first means that rarely happens.
 */
static int suspect_cmp(const void *a, const void *b)
{
	const blame_suspect *sa = (const blame_suspect *)a;
	const blame_suspect *sb = (const blame_suspect *)b;

	if (sa->commit_time > sb->commit_time) return -1;
	if (sa->commit_time < sb->commit_time) return  1;
	return 0;
}

/* -------------------------------------------------------------------------
 * git_blame allocation / teardown
 * ---------------------------------------------------------------------- */

static git_blame *blame_alloc(
	git_repository    *repo,
	git_blame_options  opts)
{
	git_blame *blame = git__calloc(1, sizeof(*blame));
	if (!blame)
		return NULL;

	blame->repo    = repo;
	blame->options = opts;

	if (git_pool_init(&blame->path_pool, 1) < 0) {
		git__free(blame);
		return NULL;
	}

	if (git_pqueue_init(&blame->suspects, 0, 16, suspect_cmp) < 0) {
		git_pool_clear(&blame->path_pool);
		git__free(blame);
		return NULL;
	}

	return blame;
}

static void blame_free_hunks(git_blame *blame)
{
	size_t i;
	git_blame_hunk *hunk;

	git_array_foreach(blame->hunks, i, hunk) {
		git_signature_free(hunk->final_signature);
		git_signature_free(hunk->final_committer);
		/*
		 * orig_signature / orig_committer point to the same objects
		 * when final == orig commit (our common case); only free them
		 * separately when they were independently allocated.
		 */
		if (!git_oid_equal(&hunk->final_commit_id, &hunk->orig_commit_id)) {
			git_signature_free(hunk->orig_signature);
			git_signature_free(hunk->orig_committer);
		}
	}
	git_array_clear(blame->hunks);
}

void git_blame_free(git_blame *blame)
{
	blame_suspect *s;

	if (!blame)
		return;

	blame_free_hunks(blame);
	git_array_clear(blame->lines);

	git__free(blame->attribution);
	git__free(blame->line_ptrs);
	git__free(blame->line_lens);
	git__free(blame->alnum);
	blob_cache_clear(blame);
	blame_blob_cache_dispose(&blame->blob_cache);
	git_blob_free(blame->final_blob);
	git__free(blame->final_buf);

	/* Drain the priority queue */
	while ((s = git_pqueue_pop(&blame->suspects)) != NULL)
		suspect_free(s);
	git_pqueue_free(&blame->suspects);

	blame_suspect_map_dispose(&blame->pending);
	blame_commit_set_dispose(&blame->in_range);

	git_pool_clear(&blame->path_pool);
	git_mailmap_free(blame->mailmap);

	git__free(blame);
}

/* -------------------------------------------------------------------------
 * Split a buffer into lines
 * ---------------------------------------------------------------------- */

static int split_into_lines(
	const char  **ptrs_out[],
	size_t       *lens_out[],
	size_t       *count_out,
	const char   *buf,
	size_t        buf_len)
{
	const char **ptrs;
	size_t      *lens;
	size_t       count = 0, line_start = 0, i;

	/* Count newlines to size the arrays */
	for (i = 0; i < buf_len; i++)
		if (buf[i] == '\n') count++;
	if (buf_len > 0 && buf[buf_len - 1] != '\n')
		count++;

	*count_out = count;

	if (count == 0) {
		*ptrs_out = NULL;
		*lens_out = NULL;
		return 0;
	}

	ptrs = git__calloc(count, sizeof(const char *));
	GIT_ERROR_CHECK_ALLOC(ptrs);

	lens = git__calloc(count, sizeof(size_t));
	if (!lens) { git__free(ptrs); return -1; }

	count = 0;
	line_start = 0;
	for (i = 0; i <= buf_len; i++) {
		if (i == buf_len || buf[i] == '\n') {
			size_t len = i - line_start;
			if (i < buf_len) len++; /* include the '\n' */
			/* Skip a trailing empty pseudo-line after a final '\n' */
			if (len == 0 && i == buf_len)
				break;
			ptrs[count] = buf + line_start;
			lens[count] = len;
			count++;
			line_start = i + 1;
		}
	}

	*ptrs_out = ptrs;
	*lens_out = lens;
	return 0;
}

/* -------------------------------------------------------------------------
 * Look up the file at `path` in a commit's tree
 * ---------------------------------------------------------------------- */

/*
 * Find the blob id and mode of the file at `path`, without reading the
 * blob.  Directories and submodules are not files: GIT_ENOTFOUND.
 */
static int commit_file_bypath(
	git_oid        *id_out,
	git_filemode_t *mode_out,
	git_commit     *commit,
	const char     *path)
{
	git_tree       *tree  = NULL;
	git_tree_entry *entry = NULL;
	int error;

	if ((error = git_commit_tree(&tree, commit)) < 0 ||
	    (error = git_tree_entry_bypath(&entry, tree, path)) < 0)
		goto done;

	if (git_tree_entry_type(entry) != GIT_OBJECT_BLOB) {
		git_error_set(GIT_ERROR_INVALID,
			"the path '%s' is not a file", path);
		error = GIT_ENOTFOUND;
		goto done;
	}

	git_oid_cpy(id_out, git_tree_entry_id(entry));
	*mode_out = git_tree_entry_filemode(entry);

done:
	git_tree_entry_free(entry);
	git_tree_free(tree);
	return error;
}

static int commit_blob_bypath(
	git_blob   **out,
	git_commit  *commit,
	const char  *path)
{
	git_oid id;
	git_filemode_t mode;
	int error;

	*out = NULL;

	if ((error = commit_file_bypath(&id, &mode, commit, path)) < 0)
		return error;

	return git_blob_lookup(out, git_commit_owner(commit), &id);
}

static void path_ids_dispose(blame_path_ids *file)
{
	git__free(file->ids);
	memset(file, 0, sizeof(*file));
}

/* Hand `src`'s ids to `dst`, leaving `src` empty. */
static void path_ids_move(blame_path_ids *dst, blame_path_ids *src)
{
	path_ids_dispose(dst);
	*dst = *src;
	memset(src, 0, sizeof(*src));
}

/*
 * Find the objects along `path` from the root tree `root_id`, without
 * reading the file itself.  Directories and submodules are not files:
 * GIT_ENOTFOUND.
 *
 * `ref`, if given, holds the objects along the same path in another
 * commit (a child).  Once a tree is the same in both, everything below
 * it is too, so it is copied rather than read.  This is what makes the
 * common case cheap: a commit that did not touch the file usually did
 * not touch most of the trees above it either.
 */
static int path_ids_load(
	blame_path_ids       *out,
	git_repository       *repo,
	const git_oid        *root_id,
	const char           *path,
	const blame_path_ids *ref)
{
	git_odb *odb;
	git_odb_object *obj = NULL;
	git_filemode_t mode;
	const char *name = path;
	size_t components = 1, len, i;
	int error = 0;

	memset(out, 0, sizeof(*out));

	if ((error = git_repository_odb__weakptr(&odb, repo)) < 0)
		return error;

	for (i = 0; path[i]; i++) {
		if (path[i] == '/')
			components++;
	}

	if (ref && ref->count != components + 1)
		ref = NULL;

	out->ids = git__mallocarray(components + 1, sizeof(git_oid));
	GIT_ERROR_CHECK_ALLOC(out->ids);
	out->count = components + 1;

	git_oid_cpy(&out->ids[0], root_id);

	for (i = 0; i < components; i++) {
		bool last = (i + 1 == components);

		if (ref && git_oid_equal(&out->ids[i], &ref->ids[i])) {
			memcpy(&out->ids[i + 1], &ref->ids[i + 1],
				(components - i) * sizeof(git_oid));
			out->mode = ref->mode;
			goto done;
		}

		len = strcspn(name, "/");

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
			git_repository_oid_type(repo), name, len);

		if (error == 0 && (last ?
				(mode == GIT_FILEMODE_TREE || mode == GIT_FILEMODE_COMMIT) :
				mode != GIT_FILEMODE_TREE))
			error = GIT_ENOTFOUND;

		if (error == GIT_ENOTFOUND) {
			git_error_set(GIT_ERROR_TREE,
				"the path '%s' is not a file in the tree", path);
			goto done;
		} else if (error < 0) {
			goto done;
		}

		if (last)
			out->mode = mode;

		git_odb_object_free(obj);
		obj = NULL;
		name += len + 1;
	}

done:
	git_odb_object_free(obj);

	if (error < 0)
		path_ids_dispose(out);

	return error;
}

GIT_INLINE(const git_oid *) path_ids_blob(const blame_path_ids *file)
{
	return &file->ids[file->count - 1];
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

/* -------------------------------------------------------------------------
 * Diff two blobs and build a mapping: suspect_line -> parent_line
 *
 * mapping[i] >= 0  means suspect line i came from parent line mapping[i]
 * mapping[i] == -1 means suspect line i was introduced by this commit
 * ---------------------------------------------------------------------- */

typedef struct {
	int32_t *mapping;
	size_t   suspect_lines;
	uint32_t suspect_pos;
	uint32_t parent_pos;
} mapping_state;

/*
 * Hunk callback for blame diffs, given xdiff's 0-based line numbers.
 *
 * There is no context (context_lines = 0), so each hunk is one run of
 * changes.  The lines between the previous hunk and this one are a 1:1
 * run of unchanged lines, from wherever we left off; the added lines
 * keep their -1.  As git does, xdiff reports only where the hunks are,
 * without formatting each line: for a few lines diffed against a large
 * file, that is most of the work.
 */
static int mapping_hunk_cb(
	long start_a, long count_a,
	long start_b, long count_b,
	void *payload)
{
	mapping_state *st = payload;

	while (st->suspect_pos < (uint32_t)start_b) {
		if (st->suspect_pos < (uint32_t)st->suspect_lines)
			st->mapping[st->suspect_pos] = (int32_t)st->parent_pos;
		st->suspect_pos++;
		st->parent_pos++;
	}

	GIT_ASSERT((long)st->parent_pos == start_a);

	st->suspect_pos += (uint32_t)count_b;
	st->parent_pos  += (uint32_t)count_a;
	return 0;
}

static int mapping_init(mapping_state *st, size_t suspect_lines)
{
	memset(st, 0, sizeof(*st));

	st->mapping = git__calloc(suspect_lines ? suspect_lines : 1,
		sizeof(int32_t));
	GIT_ERROR_CHECK_ALLOC(st->mapping);

	/* Pre-fill -1 (introduced); the diff fills in context lines */
	memset(st->mapping, 0xff, suspect_lines * sizeof(int32_t));
	st->suspect_lines = suspect_lines;
	return 0;
}

/* Everything after the last change is context. */
static void mapping_finish(mapping_state *st)
{
	while (st->suspect_pos < (uint32_t)st->suspect_lines) {
		st->mapping[st->suspect_pos] = (int32_t)st->parent_pos;
		st->suspect_pos++;
		st->parent_pos++;
	}
}

static void blame_diff_options(git_diff_options *opts, uint32_t blame_flags)
{
	/*
	 * git blame uses the indent heuristic (`diff.indentHeuristic`
	 * defaults to true); it decides which of several identical lines,
	 * such as repeated comment openers, a change is aligned to.
	 */
	opts->flags = GIT_DIFF_FORCE_TEXT | GIT_DIFF_INDENT_HEURISTIC;

	if (blame_flags & GIT_BLAME_IGNORE_WHITESPACE)
		opts->flags |= GIT_DIFF_IGNORE_WHITESPACE;
}

/*
 * Drop the identical tail of two buffers before diffing them, as git's
 * xdi_diff() does for diffs without context (which blame uses).  Whole
 * 1KiB blocks are trimmed, then the cut is moved forward to just past a
 * newline so that only complete lines are removed.
 *
 * Besides saving work this affects the result: where several identical
 * lines could be matched (blank lines, closing braces), the trimmed
 * diff can align them differently.  Doing the same keeps blame
 * identical to git's.  The trimmed lines are unchanged context, which
 * mapping_finish() fills in.
 */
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

/* Fill `st` (already initialized) by diffing `parent` against `suspect`. */
static int diff_into_mapping(
	mapping_state *st,
	const char    *parent,
	size_t         parent_len,
	const char    *suspect,
	size_t         suspect_len,
	uint32_t       blame_flags)
{
	git_diff_options diff_opts = GIT_DIFF_OPTIONS_INIT;
	git_xdiff_output xo;
	mmfile_t parent_file, suspect_file;

	blame_diff_options(&diff_opts, blame_flags);
	diff_opts.context_lines = 0;

	/* As the diff machinery does: too large for xdiff is all changed. */
	if ((int64_t)parent_len > GIT_XDIFF_MAX_SIZE ||
	    (int64_t)suspect_len > GIT_XDIFF_MAX_SIZE) {
		st->suspect_pos = (uint32_t)st->suspect_lines;
		return 0;
	}

	trim_common_tail(parent, &parent_len, suspect, &suspect_len);

	/*
	 * Only where the lines changed matters: let xdiff report the hunks
	 * alone, with the parameters the diff machinery would give it.
	 */
	memset(&xo, 0, sizeof(xo));
	git_xdiff_init(&xo, &diff_opts);

	xo.config.hunk_func = mapping_hunk_cb;
	xo.callback.priv = st;

	parent_file.ptr = (char *)parent;
	parent_file.size = (long)parent_len;
	suspect_file.ptr = (char *)suspect;
	suspect_file.size = (long)suspect_len;

	if (xdl_diff(&parent_file, &suspect_file,
			&xo.params, &xo.config, &xo.callback) < 0) {
		git_error_set(GIT_ERROR_NOMEMORY, "failed to diff for blame");
		return -1;
	}

	mapping_finish(st);
	return 0;
}

static int build_line_mapping(
	int32_t  **mapping_out,
	git_blob  *parent_blob,
	git_blob  *suspect_blob,
	size_t     suspect_line_count,
	uint32_t   blame_flags)
{
	mapping_state st;
	int error;

	*mapping_out = NULL;

	if ((error = mapping_init(&st, suspect_line_count)) < 0)
		return error;

	if ((error = diff_into_mapping(&st,
		git_blob_rawcontent(parent_blob),
		(size_t)git_blob_rawsize(parent_blob),
		git_blob_rawcontent(suspect_blob),
		(size_t)git_blob_rawsize(suspect_blob),
		blame_flags)) < 0) {
		git__free(st.mapping);
		return error;
	}

	*mapping_out = st.mapping;
	return 0;
}

/* -------------------------------------------------------------------------
 * Push a suspect onto the work queue, taking ownership of it.  If a
 * suspect for the same commit and path is already queued, merge the
 * ranges into it rather than queueing the commit twice.
 * ---------------------------------------------------------------------- */

static int push_suspect(git_blame *blame, blame_suspect *s)
{
	blame_suspect *existing = NULL;
	bool queued;
	size_t i;

	if (s->range_count == 0) {
		suspect_free(s);
		return 0;
	}

	queued = blame_suspect_map_get(&existing, &blame->pending,
		&s->commit_id) == 0;

	if (queued && strcmp(existing->path, s->path) == 0) {
		for (i = 0; i < s->range_count; i++) {
			if (ranges_append(existing, &s->ranges[i]) < 0) {
				suspect_free(s);
				return -1;
			}
		}

		if (!existing->file.count)
			path_ids_move(&existing->file, &s->file);

		if (!existing->blob) {
			existing->blob = s->blob;
			s->blob = NULL;
		}

		suspect_free(s);
		return 0;
	}

	if (git_pqueue_insert(&blame->suspects, s) < 0) {
		suspect_free(s);
		return -1;
	}

	/*
	 * The queue owns `s` now.  If the commit is already queued at
	 * another path (it was reached through a rename on one side only),
	 * leave that suspect in `pending`; this one is processed on its own.
	 */
	if (queued)
		return 0;

	return blame_suspect_map_put(&blame->pending, &s->commit_id, s);
}

/* -------------------------------------------------------------------------
 * Attribute every line in `ranges` to a commit
 * ---------------------------------------------------------------------- */

static int attribute_ranges(
	git_blame         *blame,
	const git_oid     *commit_id,
	const char        *path,
	const blame_range *ranges,
	size_t             range_count,
	bool               boundary,
	const git_oid     *previous_id,
	const char        *previous_path)
{
	const char *interned = NULL, *interned_previous = NULL;
	size_t ri;

	for (ri = 0; ri < range_count; ri++) {
		const blame_range *r = &ranges[ri];
		uint32_t j;

		for (j = 0; j < r->count; j++) {
			uint32_t fl = r->final_start + j;
			blame_line_attr *attr;

			if (fl >= blame->line_count ||
			    blame->attribution[fl].path != NULL)
				continue;

			if (!interned) {
				interned = git_pool_strdup(&blame->path_pool, path);
				GIT_ERROR_CHECK_ALLOC(interned);
			}

			if (previous_path && !interned_previous) {
				interned_previous = git_pool_strdup(
					&blame->path_pool, previous_path);
				GIT_ERROR_CHECK_ALLOC(interned_previous);
			}

			attr = &blame->attribution[fl];
			git_oid_cpy(&attr->commit_id, commit_id);
			attr->path      = interned;
			attr->orig_line = r->suspect_start + j;
			attr->boundary  = boundary;

			if (previous_path)
				git_oid_cpy(&attr->previous_id, previous_id);
			else
				git_oid_clear(&attr->previous_id, git_oid_type(commit_id));

			attr->previous_path = interned_previous;
			blame->remaining--;
		}
	}

	return 0;
}

/* -------------------------------------------------------------------------
 * Rename detection: given a path that exists in `commit` but not in
 * `parent`, look for a rename in the parent→commit diff.  Returns the
 * old path (caller-owned) or NULL if no rename was found.
 * ---------------------------------------------------------------------- */

static int find_rename_in_parent(
	char       **old_path_out,
	git_commit  *parent,
	git_commit  *commit,
	const char  *new_path)
{
	git_tree *commit_tree = NULL;
	git_tree *parent_tree = NULL;
	git_diff *diff        = NULL;
	git_diff_find_options find_opts = GIT_DIFF_FIND_OPTIONS_INIT;
	git_diff_similarity_metric metric;
	size_t src_idx;
	uint16_t similarity;
	int error;

	*old_path_out = NULL;

	if ((error = git_commit_tree(&commit_tree, commit)) < 0 ||
	    (error = git_commit_tree(&parent_tree, parent)) < 0)
		goto done;

	if ((error = git_diff_tree_to_tree(&diff, git_commit_owner(commit),
		parent_tree, commit_tree, NULL)) < 0)
		goto done;

	/*
	 * Only this file's origin matters, so don't pair up every added
	 * and deleted file in the diff (as git's blame does, with
	 * `single_follow`).  At a merge with a parent from before a large
	 * reorganization that is the difference between comparing one file
	 * and comparing hundreds by hundreds.
	 */
	find_opts.flags = GIT_DIFF_FIND_RENAMES;

	/*
	 * Score similarity as git does, and prefer a file of the same name
	 * as git does, so that we follow the renames `git blame` follows.
	 */
	git_diff__gitsim_metric(&metric);
	find_opts.metric = &metric;

	error = git_diff__find_similar_source(&src_idx, &similarity,
		diff, new_path, &find_opts, GIT_DIFF_FIND_SOURCE_BASENAME);

	if (error == GIT_ENOTFOUND) {
		git_error_clear();
		error = 0;
	} else if (error == 0) {
		*old_path_out = git__strdup(
			git_diff_get_delta(diff, src_idx)->old_file.path);
		if (!*old_path_out)
			error = -1;
	}

done:
	git_diff_free(diff);
	git_tree_free(commit_tree);
	git_tree_free(parent_tree);
	return error;
}

/* -------------------------------------------------------------------------
 * Parents of the suspect, with the file as it was in each
 * ---------------------------------------------------------------------- */

typedef struct {
	git_commit *commit;
	char       *path;     /* path in this parent; NULL if the file is not there */
	blame_path_ids file;  /* the file there; its blob is read only to diff */
	git_blob   *blob;     /* kept to look for moves in, if asked to */
	bool        dup;      /* same blob as an earlier parent: not used */
} blame_parent;

static void blame_parents_free(blame_parent *parents, size_t count)
{
	size_t i;

	if (!parents)
		return;

	for (i = 0; i < count; i++) {
		git_commit_free(parents[i].commit);
		git__free(parents[i].path);
		path_ids_dispose(&parents[i].file);
		git_blob_free(parents[i].blob);
	}

	git__free(parents);
}

/*
 * Find the file at `path` in a parent; `child`, if given, is the same
 * path in the child.  It is only the same file if it is the same kind
 * of file: as in git, when a symlink becomes a regular file (or the
 * reverse) the file is new, even if the blob is identical.  A change of
 * the executable bit is an ordinary modification.
 */
static int parent_file_bypath(
	blame_path_ids       *out,
	git_commit           *parent,
	const char           *path,
	git_filemode_t        mode,
	const blame_path_ids *child)
{
	int error;

	error = path_ids_load(out, git_commit_owner(parent),
		git_commit_tree_id(parent), path, child);

	if (error == GIT_ENOTFOUND) {
		git_error_clear();
	} else if (error == 0 &&
	           GIT_MODE_TYPE(out->mode) != GIT_MODE_TYPE(mode)) {
		path_ids_dispose(out);
		error = GIT_ENOTFOUND;
	}

	return error;
}

/* Find the file at the same path in a parent: unchanged or modified. */
static int resolve_parent(
	blame_parent         *out,
	git_commit           *commit,
	unsigned int          idx,
	const char           *path,
	const blame_path_ids *file)
{
	int error;

	if ((error = git_commit_parent(&out->commit, commit, idx)) < 0)
		return error;

	error = parent_file_bypath(&out->file, out->commit, path,
		file->mode, file);

	if (error == 0) {
		out->path = git__strdup(path);
		GIT_ERROR_CHECK_ALLOC(out->path);
	} else if (error == GIT_ENOTFOUND) {
		error = 0;
	}

	return error;
}

/* The file is not at its path in a parent: maybe it was renamed. */
static int resolve_parent_rename(
	blame_parent         *out,
	git_commit           *commit,
	const char           *path,
	const blame_path_ids *file)
{
	int error;

	if ((error = find_rename_in_parent(&out->path, out->commit,
			commit, path)) < 0 || !out->path)
		return error;

	if ((error = parent_file_bypath(&out->file, out->commit,
			out->path, file->mode, NULL)) == GIT_ENOTFOUND) {
		git__free(out->path);
		out->path = NULL;
		error = 0;
	}

	return error;
}

/*
 * A parent with the same version of the file as an earlier parent can
 * take no line the earlier one did not: as git does, don't use it.
 */
static void drop_if_dup(blame_parent *parents, unsigned int pi)
{
	unsigned int j;

	for (j = 0; j < pi; j++) {
		if (parents[j].path && git_oid_equal(
				path_ids_blob(&parents[j].file),
				path_ids_blob(&parents[pi].file))) {
			git__free(parents[pi].path);
			parents[pi].path = NULL;
			path_ids_dispose(&parents[pi].file);
			parents[pi].dup = true;
			return;
		}
	}
}

/* Hand every one of the suspect's lines, unchanged, to a parent. */
static int pass_all_to_parent(
	git_blame     *blame,
	blame_suspect *suspect,
	blame_parent  *parent)
{
	blame_suspect *passed;
	size_t i;

	passed = suspect_alloc(git_commit_id(parent->commit),
		git_commit_time(parent->commit), parent->path);
	GIT_ERROR_CHECK_ALLOC(passed);

	path_ids_move(&passed->file, &parent->file);

	/* The file is unchanged: if we have read it, so has the parent. */
	passed->blob = suspect->blob;
	suspect->blob = NULL;

	for (i = 0; i < suspect->range_count; i++) {
		if (ranges_append(passed, &suspect->ranges[i]) < 0) {
			suspect_free(passed);
			return -1;
		}
	}

	return push_suspect(blame, passed);
}

/* -------------------------------------------------------------------------
 * Moves and copies (git's -M and -C)
 *
 * After each parent has taken the lines its diff shows it had, the
 * lines still blamed on this commit may have come from elsewhere: moved
 * within the file (-M), or copied from another file (-C).  For each run
 * of such lines, look for the best contiguous match in a candidate
 * file; if it is substantial enough, that file takes the matched lines
 * and the lines before and after it are tried again.
 *
 * This follows git's blame closely, so that it finds what git finds:
 * the candidates, the order they are tried in, how matches are scored
 * and what score they must beat.
 * ---------------------------------------------------------------------- */

#define BLAME_MOVE          (1u << 0)  /* -M */
#define BLAME_COPY          (1u << 1)  /* -C */
#define BLAME_COPY_HARDER   (1u << 2)  /* -C -C */
#define BLAME_COPY_HARDEST  (1u << 3)  /* -C -C -C */

#define BLAME_DEFAULT_MOVE_SCORE 20
#define BLAME_DEFAULT_COPY_SCORE 40

static unsigned int blame_copy_opts(uint32_t flags)
{
	unsigned int opts = 0;

	if (flags & GIT_BLAME_TRACK_COPIES_SAME_FILE)
		opts |= BLAME_MOVE;
	if (flags & GIT_BLAME_TRACK_COPIES_SAME_COMMIT_MOVES)
		opts |= BLAME_MOVE | BLAME_COPY;
	if (flags & GIT_BLAME_TRACK_COPIES_SAME_COMMIT_COPIES)
		opts |= BLAME_MOVE | BLAME_COPY | BLAME_COPY_HARDER;
	if (flags & GIT_BLAME_TRACK_COPIES_ANY_COMMIT_COPIES)
		opts |= BLAME_MOVE | BLAME_COPY | BLAME_COPY_HARDER |
		        BLAME_COPY_HARDEST;

	return opts;
}

GIT_INLINE(bool) blame_isalnum(unsigned char c)
{
	return (c >= '0' && c <= '9') ||
	       ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
}

/* The flags xdiff is given for blame's diffs, which its hashes use. */
static uint64_t blame_xdl_flags(uint32_t blame_flags)
{
	git_diff_options diff_opts = GIT_DIFF_OPTIONS_INIT;
	git_xdiff_output xo;

	blame_diff_options(&diff_opts, blame_flags);

	memset(&xo, 0, sizeof(xo));
	git_xdiff_init(&xo, &diff_opts);
	return xo.params.flags;
}

static int hash_cmp(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

/*
 * The hashes xdiff gives the lines of `buf`, appended to `out`: xdiff
 * matches two lines only if their hashes are equal.
 */
static int hash_lines(
	blame_hash_array *out,
	const char *buf,
	size_t len,
	uint64_t flags)
{
	const uint8_t *p = (const uint8_t *)buf, *top = p + len;

	while (p < top) {
		uint64_t *h = git_array_alloc(*out);
		GIT_ERROR_CHECK_ALLOC(h);
		*h = xdl_hash_record(&p, top, flags);
	}

	return 0;
}

GIT_INLINE(bool) has_hash(const blame_source_blob *src, uint64_t hash)
{
	size_t lo = 0, hi = src->hash_count;

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;

		if (src->hashes[mid] == hash)
			return true;
		else if (src->hashes[mid] < hash)
			lo = mid + 1;
		else
			hi = mid;
	}

	return false;
}

static void source_blob_free(blame_source_blob *src)
{
	if (!src)
		return;

	git_blob_free(src->blob);
	git__free(src->hashes);
	git__free(src);
}

static void blob_cache_clear(git_blame *blame)
{
	git_hashmap_iter_t iter = GIT_HASHMAP_ITER_INIT;
	blame_source_blob *src;

	while (blame_blob_cache_iterate(&iter, NULL, &src,
			&blame->blob_cache) == 0)
		source_blob_free(src);

	blame_blob_cache_clear(&blame->blob_cache);
	blame->blob_cache_size = 0;
}

/* Files, by size, kept for the search for copies before starting over. */
#define BLAME_BLOB_CACHE_MAX (64 * 1024 * 1024)

/* A file to look for copies in, from the cache if it is there. */
static int source_blob_load(
	blame_source_blob **out,
	git_blame          *blame,
	const git_oid      *id)
{
	blame_hash_array hashes = GIT_ARRAY_INIT;
	blame_source_blob *src = NULL;
	int error;

	if (blame_blob_cache_get(out, &blame->blob_cache, id) == 0)
		return 0;

	src = git__calloc(1, sizeof(blame_source_blob));
	GIT_ERROR_CHECK_ALLOC(src);

	if ((error = git_blob_lookup(&src->blob, blame->repo, id)) < 0 ||
	    (error = hash_lines(&hashes, git_blob_rawcontent(src->blob),
			(size_t)git_blob_rawsize(src->blob),
			blame->xdl_flags)) < 0)
		goto done;

	if (hashes.size)
		qsort(hashes.ptr, hashes.size, sizeof(uint64_t), hash_cmp);

	src->hashes = hashes.ptr;
	src->hash_count = hashes.size;
	git_array_init(hashes);

	if ((error = blame_blob_cache_put(&blame->blob_cache,
			git_blob_id(src->blob), src)) < 0)
		goto done;

	blame->blob_cache_size += (size_t)git_blob_rawsize(src->blob);
	*out = src;
	src = NULL;

done:
	git_array_clear(hashes);
	source_blob_free(src);
	return error;
}

static int copy_detection_init(git_blame *blame)
{
	size_t i, j;

	blame->copy_opts = blame_copy_opts(blame->options.flags);

	if (!blame->copy_opts)
		return 0;

	/* As git's -M<num> and -C<num>; unset, git's defaults. */
	blame->move_score = blame->options.min_match_characters ?
		blame->options.min_match_characters : BLAME_DEFAULT_MOVE_SCORE;
	blame->copy_score = blame->options.min_copy_characters ?
		blame->options.min_copy_characters : BLAME_DEFAULT_COPY_SCORE;

	blame->xdl_flags = blame_xdl_flags(blame->options.flags);

	blame->alnum = git__calloc(blame->line_count + 1, sizeof(uint32_t));
	GIT_ERROR_CHECK_ALLOC(blame->alnum);

	for (i = 0; i < blame->line_count; i++) {
		uint32_t n = 0;

		for (j = 0; j < blame->line_lens[i]; j++)
			n += blame_isalnum((unsigned char)blame->line_ptrs[i][j]);

		blame->alnum[i + 1] = blame->alnum[i] + n;
	}

	return 0;
}

/* How substantial some final lines are: git's blame_entry_score. */
GIT_INLINE(uint32_t) range_score(
	const git_blame *blame, uint32_t final_start, uint32_t count)
{
	return 1 + blame->alnum[final_start + count] - blame->alnum[final_start];
}

/*
 * Set aside the ranges too small to be worth looking for (as git's
 * filter_small): they stay with this commit.
 */
static int filter_small(
	git_blame     *blame,
	blame_suspect *ranges,
	blame_suspect *toosmall,
	uint32_t       min_score)
{
	blame_suspect keep = {0};
	size_t i;
	int error = 0;

	for (i = 0; i < ranges->range_count && !error; i++) {
		const blame_range *r = &ranges->ranges[i];

		error = ranges_append(
			range_score(blame, r->final_start, r->count) <= min_score ?
			toosmall : &keep, r);
	}

	ranges_clear(ranges);
	ranges_take(ranges, &keep);
	return error;
}

/* The text of `r` in the final file, as it is diffed against sources. */
static void range_text(
	const char       **text,
	size_t            *text_len,
	const git_blame   *blame,
	const blame_range *r)
{
	uint32_t last = r->final_start + r->count - 1;

	*text = blame->line_ptrs[r->final_start];
	*text_len = (size_t)(blame->line_ptrs[last] +
		blame->line_lens[last] - *text);
}

/* The best match for a range in a source: which lines, and from where. */
typedef struct {
	uint32_t start;         /* first line matched, within the range */
	uint32_t count;         /* lines matched; 0 for no match */
	uint32_t source_start;  /* the first of them in the source */
	uint32_t score;
	size_t   source;        /* which source (for copies) */
} blame_match;

/*
 * Diff the source against just the lines of `r` (from the final file)
 * and keep the best contiguous run of matching lines in `best`.  A run
 * at least as good as `best` replaces it, so of equally good runs the
 * last one found wins, as in git.
 */
static int find_match_in_buf(
	blame_match       *best,
	git_blame         *blame,
	const blame_range *r,
	const char        *src,
	size_t             src_len,
	size_t             source)
{
	mapping_state st;
	const char *text;
	size_t text_len;
	uint32_t i = 0, j;
	int error;

	range_text(&text, &text_len, blame, r);

	if ((error = mapping_init(&st, r->count)) < 0)
		return error;

	if ((error = diff_into_mapping(&st, src, src_len, text, text_len,
			blame->options.flags)) < 0)
		goto done;

	while (i < r->count) {
		uint32_t score;

		if (st.mapping[i] < 0) {
			i++;
			continue;
		}

		for (j = i; j + 1 < r->count &&
		            st.mapping[j + 1] == st.mapping[j] + 1; j++)
			;

		score = range_score(blame, r->final_start + i, j - i + 1);

		if (!best->count || score >= best->score) {
			best->start = i;
			best->count = j - i + 1;
			best->source_start = (uint32_t)st.mapping[i];
			best->score = score;
			best->source = source;
		}

		i = j + 1;
	}

done:
	git__free(st.mapping);
	return error;
}

/*
 * Give the matched lines of `r` to `to`, and put the lines before and
 * after them in `retry`, to be looked for again (as git's split_blame).
 */
static int split_range(
	blame_suspect     *to,
	blame_suspect     *retry,
	const blame_range *r,
	const blame_match *m)
{
	blame_range before = { r->suspect_start, r->final_start, m->start };
	blame_range matched = { m->source_start, r->final_start + m->start,
		m->count };
	uint32_t end = m->start + m->count;
	blame_range after = { r->suspect_start + end, r->final_start + end,
		r->count - end };
	int error = 0;

	if (before.count)
		error = ranges_append(retry, &before);
	if (!error)
		error = ranges_append(to, &matched);
	if (!error && after.count)
		error = ranges_append(retry, &after);

	return error;
}

/*
 * Lines moved within the file: look for each range in the parent's
 * version of it (git's find_move_in_parent).
 */
static int find_moves_in_parent(
	git_blame     *blame,
	blame_suspect *remaining,
	blame_suspect *toosmall,
	blame_suspect *to,
	git_blob      *parent_blob)
{
	blame_suspect unblamed = {0}, leftover = {0};
	size_t i;
	int error = 0;

	ranges_take(&unblamed, remaining);

	while (unblamed.range_count > 0) {
		blame_suspect retry = {0};

		for (i = 0; i < unblamed.range_count && !error; i++) {
			const blame_range *r = &unblamed.ranges[i];
			blame_match m = {0};

			if ((error = find_match_in_buf(&m, blame, r,
					git_blob_rawcontent(parent_blob),
					(size_t)git_blob_rawsize(parent_blob), 0)) < 0)
				break;

			if (m.count && m.score > blame->move_score)
				error = split_range(to, &retry, r, &m);
			else
				error = ranges_append(&leftover, r);
		}

		ranges_clear(&unblamed);
		ranges_take(&unblamed, &retry);

		if (!error)
			error = filter_small(blame, &unblamed, toosmall,
				blame->move_score);

		if (error < 0)
			break;
	}

	ranges_clear(&unblamed);
	ranges_take(remaining, &leftover);
	return error;
}

/*
 * The parent's tree against the index, as git's do_diff_cache.  A bare
 * repository has no index: as in git, that is an empty one.
 */
static int diff_tree_to_index(
	git_diff         **out,
	git_repository    *repo,
	git_tree          *tree,
	git_diff_options  *opts)
{
	git_index_options index_opts = GIT_INDEX_OPTIONS_INIT;
	git_index *index = NULL;
	int error;

	index_opts.oid_type = git_repository_oid_type(repo);

	if (git_repository_is_bare(repo))
		error = git_index_new_ext(&index, &index_opts);
	else if ((error = git_repository_index(&index, repo)) == 0)
		error = git_index_read(index, false);

	if (!error)
		error = git_diff_tree_to_index(out, repo, tree, index, opts);

	git_index_free(index);
	return error;
}

/* A file in the parent that lines may have been copied from. */
typedef struct {
	const char    *path;     /* in the diff; valid while it is */
	git_oid        id;
	blame_source_blob *src;  /* from the blame's cache */
	blame_suspect *to;       /* lines found there, once there are any */
} copy_source;

/*
 * Which files of the parent to look in (as git's find_copy_in_parent):
 * those the commit modified or deleted, or with `harder`, every file.
 * Not the file itself, whose moves were looked for already, nor
 * submodules.  With no commit (the working copy, which git treats as a
 * commit whose tree is the index), compare the parent with the index.
 */
static int copy_sources(
	git_diff     **diff_out,
	copy_source  **sources_out,
	size_t        *count_out,
	git_commit    *parent,
	git_commit    *commit,
	const char    *own_path,
	bool           harder)
{
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_tree *parent_tree = NULL, *commit_tree = NULL;
	copy_source *sources = NULL;
	size_t count = 0, i;
	int error;

	*diff_out = NULL;
	*sources_out = NULL;
	*count_out = 0;

	if (harder)
		opts.flags |= GIT_DIFF_INCLUDE_UNMODIFIED;

	if ((error = git_commit_tree(&parent_tree, parent)) < 0)
		goto done;

	if (commit) {
		if ((error = git_commit_tree(&commit_tree, commit)) < 0 ||
		    (error = git_diff_tree_to_tree(diff_out,
				git_commit_owner(commit), parent_tree,
				commit_tree, &opts)) < 0)
			goto done;
	} else if ((error = diff_tree_to_index(diff_out,
			git_commit_owner(parent), parent_tree, &opts)) < 0) {
		goto done;
	}

	sources = git__calloc(git_diff_num_deltas(*diff_out) + 1,
		sizeof(copy_source));
	if (!sources) {
		error = -1;
		goto done;
	}

	for (i = 0; i < git_diff_num_deltas(*diff_out); i++) {
		const git_diff_delta *d = git_diff_get_delta(*diff_out, i);

		if (d->status == GIT_DELTA_ADDED ||
		    d->status == GIT_DELTA_UNTRACKED ||
		    !GIT_MODE_ISBLOB(d->old_file.mode) ||
		    (own_path && strcmp(d->old_file.path, own_path) == 0))
			continue;

		sources[count].path = d->old_file.path;
		git_oid_cpy(&sources[count].id, &d->old_file.id);
		count++;
	}

	*sources_out = sources;
	*count_out = count;
	sources = NULL;

done:
	git__free(sources);
	git_tree_free(parent_tree);
	git_tree_free(commit_tree);
	return error;
}

/*
 * The line hashes of every range, one after another in `hashes`; those
 * of range i end at `ends[i]`.
 */
static int range_hashes(
	blame_hash_array *hashes,
	blame_size_array      *ends,
	git_blame             *blame,
	const blame_suspect   *ranges)
{
	size_t i;

	git_array_clear(*hashes);
	git_array_clear(*ends);

	for (i = 0; i < ranges->range_count; i++) {
		const char *text;
		size_t text_len, *end;

		range_text(&text, &text_len, blame, &ranges->ranges[i]);

		if (hash_lines(hashes, text, text_len, blame->xdl_flags) < 0 ||
		    (end = git_array_alloc(*ends)) == NULL)
			return -1;

		*end = hashes->size;

		GIT_ASSERT(*end - (i ? ends->ptr[i - 1] : 0) ==
			ranges->ranges[i].count);
	}

	return 0;
}

/*
 * Whether diffing a range against a source could find a copy: a match
 * is a run of the range's lines that the source has, and it must score
 * more than the copy score (one more than its alphanumeric characters).
 * If even all of the lines the source has would not, the diff cannot
 * change the result, and it can be skipped.
 */
static bool range_may_match(
	const git_blame         *blame,
	const blame_range       *r,
	const blame_source_blob *src,
	const blame_hash_array  *hashes,
	size_t                   start,
	size_t                   end)
{
	uint32_t score = 1, line = r->final_start;
	size_t i;

	for (i = start; i < end; i++, line++) {
		if (!has_hash(src, hashes->ptr[i]))
			continue;

		score += blame->alnum[line + 1] - blame->alnum[line];

		if (score > blame->copy_score)
			return true;
	}

	return false;
}

/*
 * Lines copied from other files in the parent: for each range, the
 * best match in any of them (git's find_copy_in_parent).  `own_path`
 * is the file in this parent, if it has it.
 */
static int find_copies_in_parent(
	git_blame     *blame,
	blame_suspect *remaining,
	blame_suspect *toosmall,
	git_commit    *commit,
	git_commit    *parent,
	const char    *path,
	const char    *own_path)
{
	git_diff *diff = NULL;
	copy_source *sources = NULL;
	blame_match *best = NULL;
	blame_suspect unblamed = {0}, leftover = {0};
	blame_hash_array hashes = GIT_ARRAY_INIT;
	blame_size_array hash_ends = GIT_ARRAY_INIT;
	size_t source_count = 0, i, j;
	bool harder;
	int error;

	/* Files from earlier commits are kept, up to a point. */
	if (blame->blob_cache_size > BLAME_BLOB_CACHE_MAX)
		blob_cache_clear(blame);

	harder = (blame->copy_opts & BLAME_COPY_HARDEST) ||
	         ((blame->copy_opts & BLAME_COPY_HARDER) &&
	          (!own_path || strcmp(path, own_path) != 0));

	if ((error = copy_sources(&diff, &sources, &source_count,
			parent, commit, own_path, harder)) < 0)
		goto done;

	ranges_take(&unblamed, remaining);

	while (unblamed.range_count > 0 && source_count > 0) {
		blame_suspect retry = {0};

		best = git__calloc(unblamed.range_count, sizeof(blame_match));
		if (!best) {
			error = -1;
			goto done;
		}

		/* The hashes of each range's lines, as xdiff will see them. */
		if ((error = range_hashes(&hashes, &hash_ends, blame,
				&unblamed)) < 0)
			goto done;

		for (i = 0; i < source_count; i++) {
			const git_blob *blob;

			if (!sources[i].src &&
			    (error = source_blob_load(&sources[i].src, blame,
					&sources[i].id)) < 0)
				goto done;

			blob = sources[i].src->blob;

			for (j = 0; j < unblamed.range_count; j++) {
				if (!range_may_match(blame,
						&unblamed.ranges[j], sources[i].src,
						&hashes,
						j ? hash_ends.ptr[j - 1] : 0,
						hash_ends.ptr[j]))
					continue;

				if ((error = find_match_in_buf(&best[j], blame,
						&unblamed.ranges[j],
						git_blob_rawcontent(blob),
						(size_t)git_blob_rawsize(blob), i)) < 0)
					goto done;
			}
		}

		for (j = 0; j < unblamed.range_count && !error; j++) {
			const blame_range *r = &unblamed.ranges[j];
			copy_source *src = &sources[best[j].source];

			if (!best[j].count || best[j].score <= blame->copy_score) {
				error = ranges_append(&leftover, r);
				continue;
			}

			if (!src->to && !(src->to = suspect_alloc(
					git_commit_id(parent),
					git_commit_time(parent), src->path))) {
				error = -1;
				break;
			}

			error = split_range(src->to, &retry, r, &best[j]);
		}

		git__free(best);
		best = NULL;

		ranges_clear(&unblamed);
		ranges_take(&unblamed, &retry);

		if (error < 0 ||
		    (error = filter_small(blame, &unblamed, toosmall,
				blame->copy_score)) < 0)
			goto done;
	}

	/* Hand the lines found to the files they came from. */
	for (i = 0; i < source_count; i++) {
		if (!sources[i].to)
			continue;

		error = push_suspect(blame, sources[i].to);
		sources[i].to = NULL;

		if (error < 0)
			goto done;
	}

done:
	/* Whatever was not found stays here. */
	for (i = 0; i < unblamed.range_count && error >= 0; i++)
		error = ranges_append(&leftover, &unblamed.ranges[i]);

	ranges_clear(remaining);
	ranges_take(remaining, &leftover);

	for (i = 0; sources && i < source_count; i++)
		suspect_free(sources[i].to);

	ranges_clear(&unblamed);
	git_array_clear(hashes);
	git_array_clear(hash_ends);
	git__free(best);
	git__free(sources);
	git_diff_free(diff);
	return error;
}

/*
 * The lines still blamed on `commit` after the parents' diffs: look for
 * them moved within the file, then copied from other files, as asked.
 * Whatever is not found (including ranges too small to look for) stays
 * in `remaining`, for this commit.
 */
static int find_moves_and_copies(
	git_blame     *blame,
	blame_suspect *remaining,
	git_commit    *commit,
	const char    *path,
	blame_parent  *parents,
	unsigned int   nparents)
{
	blame_suspect toosmall = {0};
	unsigned int pi;
	size_t i;
	int error = 0;

	if (blame->copy_opts & BLAME_MOVE) {
		if ((error = filter_small(blame, remaining, &toosmall,
				blame->move_score)) < 0)
			goto done;

		for (pi = 0; pi < nparents && remaining->range_count > 0; pi++) {
			blame_suspect *to;

			if (!parents[pi].path || !parents[pi].blob)
				continue;

			if (!(to = suspect_alloc(git_commit_id(parents[pi].commit),
					git_commit_time(parents[pi].commit),
					parents[pi].path))) {
				error = -1;
				goto done;
			}

			if ((error = find_moves_in_parent(blame, remaining,
					&toosmall, to, parents[pi].blob)) < 0 ||
			    (error = push_suspect(blame, to)) < 0)
				goto done;
		}
	}

	if (blame->copy_opts & BLAME_COPY) {
		if (blame->copy_score > blame->move_score) {
			error = filter_small(blame, remaining, &toosmall,
				blame->copy_score);
		} else if (blame->copy_score < blame->move_score) {
			for (i = 0; i < toosmall.range_count && !error; i++)
				error = ranges_append(remaining, &toosmall.ranges[i]);
			ranges_clear(&toosmall);

			if (!error)
				error = filter_small(blame, remaining, &toosmall,
					blame->copy_score);
		}

		for (pi = 0; pi < nparents && remaining->range_count > 0 &&
		             !error; pi++)
			error = find_copies_in_parent(blame, remaining, &toosmall,
				commit, parents[pi].commit, path, parents[pi].path);
	}

done:
	for (i = 0; i < toosmall.range_count && error >= 0; i++)
		error = ranges_append(remaining, &toosmall.ranges[i]);

	ranges_clear(&toosmall);
	return error;
}

/* -------------------------------------------------------------------------
 * Core: process one suspect
 *
 * This follows git: if the file is unchanged in some parent, that
 * parent takes every line.  Otherwise each parent in turn takes the
 * lines its diff shows it already had; whatever no parent takes was
 * introduced by this commit (including lines a merge resolution added).
 * ---------------------------------------------------------------------- */

static int process_suspect(git_blame *blame, blame_suspect *suspect)
{
	git_commit    *commit  = NULL;
	git_blob      *blob    = NULL;
	git_blob      *parent_blob = NULL;
	blame_parent  *parents = NULL;
	blame_suspect *passed  = NULL;
	blame_suspect  remaining = {0}, next = {0};
	int32_t       *mapping = NULL;
	unsigned int   nparents = 0, pi;
	size_t         line_count, ri;
	int error;

	if ((error = git_commit_lookup(&commit, blame->repo,
			&suspect->commit_id)) < 0)
		goto done;

	nparents = git_commit_parentcount(commit);

	if ((blame->options.flags & GIT_BLAME_FIRST_PARENT) && nparents > 1)
		nparents = 1;

	/*
	 * A root commit takes everything, and so does a commit outside
	 * oldest..newest: the oldest commit, or any commit it can reach.
	 */
	if (nparents == 0 ||
	    (blame->limited &&
	     !blame_commit_set_contains(&blame->in_range, &suspect->commit_id))) {
		error = attribute_ranges(blame, &suspect->commit_id,
			suspect->path, suspect->ranges, suspect->range_count, true,
			NULL, NULL);
		goto done;
	}

	/* Known already if a child passed us lines, otherwise look it up. */
	if (!suspect->file.count &&
	    (error = path_ids_load(&suspect->file, blame->repo,
			git_commit_tree_id(commit), suspect->path, NULL)) < 0)
		goto done;

	parents = git__calloc(nparents, sizeof(blame_parent));
	if (!parents) {
		error = -1;
		goto done;
	}

	/*
	 * As git does, look for the file at the same path in every parent
	 * before looking for renames in any: if some parent has it
	 * unchanged, that parent takes every line, and the (expensive)
	 * rename searches in the others are never needed.  That is the
	 * common case at a merge with a parent from before the file moved.
	 * A rename found in the second pass that left the file unchanged
	 * also takes every line.
	 */
	for (pi = 0; pi < nparents; pi++) {
		if ((error = resolve_parent(&parents[pi], commit, pi,
				suspect->path, &suspect->file)) < 0)
			goto done;

		if (parents[pi].path && git_oid_equal(
				path_ids_blob(&parents[pi].file),
				path_ids_blob(&suspect->file))) {
			error = pass_all_to_parent(blame, suspect, &parents[pi]);
			goto done;
		}

		if (parents[pi].path)
			drop_if_dup(parents, pi);
	}

	for (pi = 0; pi < nparents; pi++) {
		if (parents[pi].path || parents[pi].dup)
			continue;

		if ((error = resolve_parent_rename(&parents[pi], commit,
				suspect->path, &suspect->file)) < 0)
			goto done;

		if (parents[pi].path && git_oid_equal(
				path_ids_blob(&parents[pi].file),
				path_ids_blob(&suspect->file))) {
			error = pass_all_to_parent(blame, suspect, &parents[pi]);
			goto done;
		}

		if (parents[pi].path)
			drop_if_dup(parents, pi);
	}

	/*
	 * Some parent has changes: we need the contents now.  Usually the
	 * child that passed us these lines read them already.
	 */
	if (suspect->blob &&
	    git_oid_equal(git_blob_id(suspect->blob),
			path_ids_blob(&suspect->file))) {
		blob = suspect->blob;
		suspect->blob = NULL;
	} else if ((error = git_blob_lookup(&blob, blame->repo,
			path_ids_blob(&suspect->file))) < 0) {
		goto done;
	}

	line_count = count_lines(git_blob_rawcontent(blob),
		(size_t)git_blob_rawsize(blob));

	/* Take over the suspect's ranges; it is freed by our caller. */
	remaining = *suspect;
	suspect->ranges      = NULL;
	suspect->range_count = 0;
	suspect->range_alloc = 0;

	for (pi = 0; pi < nparents && remaining.range_count > 0; pi++) {
		if (!parents[pi].path)
			continue;

		if ((error = git_blob_lookup(&parent_blob, blame->repo,
				path_ids_blob(&parents[pi].file))) < 0 ||
		    (error = build_line_mapping(&mapping, parent_blob, blob,
				line_count, blame->options.flags)) < 0)
			goto done;

		passed = suspect_alloc(git_commit_id(parents[pi].commit),
			git_commit_time(parents[pi].commit), parents[pi].path);
		if (!passed) {
			error = -1;
			goto done;
		}

		/* Moves are looked for in this version of the file, too. */
		if ((blame->copy_opts & BLAME_MOVE) &&
		    (error = git_blob_dup(&parents[pi].blob, parent_blob)) < 0)
			goto done;

		/* The parent will need these again when it is processed. */
		path_ids_move(&passed->file, &parents[pi].file);
		passed->blob = parent_blob;
		parent_blob = NULL;

		for (ri = 0; ri < remaining.range_count; ri++) {
			const blame_range *r = &remaining.ranges[ri];
			size_t passed_mark = passed->range_count;
			size_t next_mark = next.range_count;
			uint32_t j;

			/* Split each range where the diff does, as git does. */
			for (j = 0; j < r->count; j++) {
				uint32_t sl = r->suspect_start + j;
				uint32_t fl = r->final_start   + j;
				int32_t  pl = (sl < line_count) ? mapping[sl] : -1;

				if (pl >= 0)
					error = range_add_line(passed, passed_mark,
						(uint32_t)pl, fl);
				else
					error = range_add_line(&next, next_mark, sl, fl);

				if (error < 0)
					goto done;
			}
		}

		git__free(mapping);
		mapping = NULL;

		error = push_suspect(blame, passed);
		passed = NULL;
		if (error < 0)
			goto done;

		git__free(remaining.ranges);
		remaining.ranges      = next.ranges;
		remaining.range_count = next.range_count;
		remaining.range_alloc = next.range_alloc;
		memset(&next, 0, sizeof(next));
	}

	if (blame->copy_opts && remaining.range_count > 0 &&
	    (error = find_moves_and_copies(blame, &remaining, commit,
			suspect->path, parents, nparents)) < 0)
		goto done;

	/* As git's "previous": the first parent that has the file, if any. */
	for (pi = 0; pi < nparents; pi++) {
		if (parents[pi].path)
			break;
	}

	error = attribute_ranges(blame, &suspect->commit_id, suspect->path,
		remaining.ranges, remaining.range_count, false,
		pi < nparents ? git_commit_id(parents[pi].commit) : NULL,
		pi < nparents ? parents[pi].path : NULL);

done:
	git__free(mapping);
	suspect_free(passed);
	git__free(remaining.ranges);
	git__free(next.ranges);
	blame_parents_free(parents, nparents);
	git_blob_free(parent_blob);
	git_blob_free(blob);
	git_commit_free(commit);
	return error;
}

/* -------------------------------------------------------------------------
 * Main blame traversal loop
 * ---------------------------------------------------------------------- */

/*
 * As git does for "oldest..newest": walk from the newest commit with the
 * oldest one hidden, and keep what the walk returns.  This is one walk
 * however many commits the blame visits; the revision walk limits
 * itself as git's does, so the two agree on where the boundary is.
 */
static int find_commits_in_range(git_blame *blame)
{
	git_revwalk *walk = NULL;
	git_oid id;
	int error;

	if (git_oid_is_zero(&blame->options.oldest_commit))
		return 0;

	if ((error = git_revwalk_new(&walk, blame->repo)) < 0 ||
	    (error = git_revwalk_push(walk, &blame->start_commit)) < 0 ||
	    (error = git_revwalk_hide(walk, &blame->options.oldest_commit)) < 0)
		goto done;

	if (blame->options.flags & GIT_BLAME_FIRST_PARENT)
		git_revwalk_simplify_first_parent(walk);

	while ((error = git_revwalk_next(&id, walk)) == 0) {
		/* The set keeps a pointer to its key. */
		git_oid *key = git_pool_malloc(&blame->path_pool, sizeof(git_oid));

		if (!key) {
			error = -1;
			goto done;
		}

		git_oid_cpy(key, &id);

		if ((error = blame_commit_set_put(&blame->in_range, key, true)) < 0)
			goto done;
	}

	if (error == GIT_ITEROVER)
		error = 0;

	blame->limited = true;

done:
	git_revwalk_free(walk);
	return error;
}

/* Process suspects until every line is blamed or none are left. */
static int drain_queue(git_blame *blame)
{
	blame_suspect *s;
	int error;

	while (blame->remaining > 0 &&
	       (s = git_pqueue_pop(&blame->suspects)) != NULL) {
		blame_suspect *queued = NULL;

		/* Lines that reach this commit from now on queue it anew. */
		if (blame_suspect_map_get(&queued, &blame->pending,
				&s->commit_id) == 0 && queued == s)
			blame_suspect_map_remove(&blame->pending, &s->commit_id);

		error = process_suspect(blame, s);
		suspect_free(s);

		if (error < 0)
			return error;
	}

	return 0;
}

static int run_blame(
	git_blame  *blame,
	git_commit *start_commit,
	uint32_t    first_line,
	uint32_t    line_count)
{
	blame_suspect *s;
	int error;

	s = suspect_alloc(git_commit_id(start_commit),
		git_commit_time(start_commit), blame->path);
	GIT_ERROR_CHECK_ALLOC(s);

	if (suspect_add_range(s, first_line, first_line, line_count) < 0) {
		suspect_free(s);
		return -1;
	}

	if ((error = push_suspect(blame, s)) < 0)
		return error;

	return drain_queue(blame);
}

/* -------------------------------------------------------------------------
 * Contents that are not committed: a working copy, or other contents
 * given for the file.
 *
 * As git does, these are blamed as a commit of their own, whose parent
 * is the commit the blame starts from and whose tree is the index.  The
 * parent takes the lines its diff shows it had; the rest are looked for
 * as lines moved within the parent's file or copied from its other
 * files, as asked; whatever is still left was not committed.
 * ---------------------------------------------------------------------- */

/* As git requires: a file not in the parent must at least be staged. */
static int check_path_in_index(git_repository *repo, const char *path)
{
	git_index *index = NULL;
	int error;

	if (!git_repository_is_bare(repo) &&
	    (error = git_repository_index(&index, repo)) == 0 &&
	    (error = git_index_read(index, false)) == 0 &&
	    git_index_get_bypath(index, path, 0) != NULL) {
		git_index_free(index);
		return 0;
	}

	git_index_free(index);
	git_error_set(GIT_ERROR_INVALID, "no such path '%s' in HEAD", path);
	return GIT_ENOTFOUND;
}

static int process_uncommitted(
	git_blame  *blame,
	git_commit *start_commit,
	uint32_t    first_line,
	uint32_t    line_count)
{
	blame_parent   parent = {0};
	blame_suspect *passed = NULL;
	blame_suspect  remaining = {0};
	git_blob      *parent_blob = NULL;
	mapping_state  st = {0};
	git_oid        uncommitted;
	uint32_t       i;
	int error;

	if ((error = git_commit_dup(&parent.commit, start_commit)) < 0)
		goto done;

	error = path_ids_load(&parent.file, blame->repo,
		git_commit_tree_id(start_commit), blame->path, NULL);

	if (error == GIT_ENOTFOUND)
		error = check_path_in_index(blame->repo, blame->path);
	else if (error == 0 && !(parent.path = git__strdup(blame->path)))
		error = -1;

	if (error < 0 || (error = mapping_init(&st, blame->line_count)) < 0)
		goto done;

	if (parent.path) {
		if ((error = git_blob_lookup(&parent_blob, blame->repo,
				path_ids_blob(&parent.file))) < 0 ||
		    (error = diff_into_mapping(&st,
				git_blob_rawcontent(parent_blob),
				(size_t)git_blob_rawsize(parent_blob),
				blame->final_buf, blame->final_len,
				blame->options.flags)) < 0)
			goto done;

		passed = suspect_alloc(git_commit_id(start_commit),
			git_commit_time(start_commit), blame->path);
		if (!passed) {
			error = -1;
			goto done;
		}
	}

	for (i = first_line; i < first_line + line_count; i++) {
		int32_t pl = st.mapping[i];

		if (pl >= 0)
			error = range_add_line(passed, 0, (uint32_t)pl, i);
		else
			error = range_add_line(&remaining, 0, i, i);

		if (error < 0)
			goto done;
	}

	if (passed) {
		/* Moves are looked for in the parent's file, too. */
		if ((blame->copy_opts & BLAME_MOVE) &&
		    (error = git_blob_dup(&parent.blob, parent_blob)) < 0)
			goto done;

		path_ids_move(&passed->file, &parent.file);
		passed->blob = parent_blob;
		parent_blob = NULL;

		error = push_suspect(blame, passed);
		passed = NULL;

		if (error < 0)
			goto done;
	}

	if (blame->copy_opts && remaining.range_count > 0 &&
	    (error = find_moves_and_copies(blame, &remaining, NULL,
			blame->path, &parent, 1)) < 0)
		goto done;

	git_oid_clear(&uncommitted, git_oid_type(git_commit_id(start_commit)));

	error = attribute_ranges(blame, &uncommitted, blame->path,
		remaining.ranges, remaining.range_count, false,
		parent.path ? git_commit_id(start_commit) : NULL, parent.path);

done:
	git__free(st.mapping);
	suspect_free(passed);
	git__free(remaining.ranges);
	git_blob_free(parent_blob);
	git_commit_free(parent.commit);
	git__free(parent.path);
	path_ids_dispose(&parent.file);
	git_blob_free(parent.blob);
	return error;
}

/* -------------------------------------------------------------------------
 * Build output hunks from the per-line attribution
 * ---------------------------------------------------------------------- */

static int fill_signature(
	git_signature      **out,
	git_mailmap         *mailmap,
	const git_signature *sig)
{
	if (!sig) {
		*out = NULL;
		return 0;
	}
	if (mailmap)
		return git_mailmap_resolve_signature(out, mailmap, sig);
	return git_signature_dup(out, sig);
}

GIT_INLINE(bool) same_path(const char *a, const char *b)
{
	return a == b || (a && b && strcmp(a, b) == 0);
}

static int collect_hunks(git_blame *blame)
{
	/* Honour min_line / max_line: only emit hunks for the requested range */
	size_t first = blame->options.min_line > 0 ?
	               blame->options.min_line - 1 : 0;
	size_t last  = blame->options.max_line > 0 ?
	               blame->options.max_line : blame->line_count;
	size_t i;

	if (last > blame->line_count) last = blame->line_count;
	i = first;

	while (i < last) {
		blame_line_attr *attr = &blame->attribution[i];
		git_commit      *commit = NULL;
		git_blame_hunk  *hunk;
		size_t           run;
		int error = 0;

		/*
		 * Extend the hunk while consecutive lines share the same commit
		 * and file and have consecutive orig_line numbers.  A gap in
		 * orig_line means lines were deleted between them in the original
		 * file, so they belong to separate hunks even with the same
		 * commit; and with copy detection, one commit can be blamed for
		 * neighbouring lines that came from different files.
		 */
		run = 1;
		while (i + run < last &&
		       git_oid_equal(&blame->attribution[i + run].commit_id,
		                     &attr->commit_id) &&
		       same_path(blame->attribution[i + run].path, attr->path) &&
		       blame->attribution[i + run].orig_line ==
		           blame->attribution[i + run - 1].orig_line + 1)
			run++;

		hunk = git_array_alloc(blame->hunks);
		GIT_ERROR_CHECK_ALLOC(hunk);
		memset(hunk, 0, sizeof(*hunk));

		hunk->final_start_line_number = i + 1; /* 1-based */
		hunk->lines_in_hunk           = run;
		hunk->orig_start_line_number  = attr->orig_line + 1; /* 1-based */
		hunk->boundary                = attr->boundary;
		hunk->orig_path               = attr->path ? attr->path : "";
		hunk->previous_path           = attr->previous_path;

		git_oid_cpy(&hunk->previous_commit_id, &attr->previous_id);

		git_oid_cpy(&hunk->final_commit_id, &attr->commit_id);
		git_oid_cpy(&hunk->orig_commit_id,  &attr->commit_id);

		if (!git_oid_is_zero(&attr->commit_id)) {
			if ((error = git_commit_lookup(&commit, blame->repo,
			                               &attr->commit_id)) < 0)
				return error;

			if ((error = fill_signature(&hunk->final_signature,
			                            blame->mailmap,
			                            git_commit_author(commit))) < 0 ||
			    (error = fill_signature(&hunk->final_committer,
			                            blame->mailmap,
			                            git_commit_committer(commit))) < 0) {
				git_commit_free(commit);
				return error;
			}

			/* Moved and copied lines are blamed on where they last changed. */
			hunk->orig_signature = hunk->final_signature;
			hunk->orig_committer = hunk->final_committer;

			{
				const char *summary = git_commit_summary(commit);
				if (summary)
					hunk->summary = git_pool_strdup(&blame->path_pool,
					                                summary);
			}

			git_commit_free(commit);
		}

		i += run;
	}

	return 0;
}

/* -------------------------------------------------------------------------
 * Build the lines array for git_blame_line_byindex
 * ---------------------------------------------------------------------- */

static int build_lines_array(git_blame *blame)
{
	size_t i;

	for (i = 0; i < blame->line_count; i++) {
		git_blame_line *l = git_array_alloc(blame->lines);
		GIT_ERROR_CHECK_ALLOC(l);
		l->ptr = blame->line_ptrs[i];
		l->len = blame->line_lens[i];
	}
	return 0;
}

/* -------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------- */

git_blame *git_blame__alloc(
	git_repository    *repo,
	git_blame_options  opts,
	const char        *path)
{
	git_blame *blame = blame_alloc(repo, opts);

	if (blame && !(blame->path = git_pool_strdup(&blame->path_pool, path))) {
		git_blame_free(blame);
		return NULL;
	}

	return blame;
}

int git_blame_options_init(git_blame_options *opts, unsigned int version)
{
	GIT_INIT_STRUCTURE_FROM_TEMPLATE(
		opts, version, git_blame_options, GIT_BLAME_OPTIONS_INIT);
	return 0;
}

/* The blame of `path`, from the newest commit the options give. */
static int blame_setup(
	git_blame               **out,
	git_commit              **start_out,
	git_repository           *repo,
	const char               *path,
	const git_blame_options  *options)
{
	git_blame_options  opts = GIT_BLAME_OPTIONS_INIT;
	git_blame         *blame = NULL;
	git_oid            start_id;
	int error = 0;

	*out = NULL;
	*start_out = NULL;

	if (options) {
		GIT_ERROR_CHECK_VERSION(
			options, GIT_BLAME_OPTIONS_VERSION, "git_blame_options");
		opts = *options;
	}

	blame = git_blame__alloc(repo, opts, path);
	GIT_ERROR_CHECK_ALLOC(blame);

	if (opts.flags & GIT_BLAME_USE_MAILMAP &&
	    (error = git_mailmap_from_repository(&blame->mailmap, repo)) < 0)
		goto done;

	/* Resolve the starting commit */
	if (!git_oid_is_zero(&opts.newest_commit))
		git_oid_cpy(&start_id, &opts.newest_commit);
	else if ((error = git_reference_name_to_id(&start_id, repo, "HEAD")) < 0)
		goto done;

	git_oid_cpy(&blame->start_commit, &start_id);

	if ((error = git_commit_lookup(start_out, repo, &start_id)) < 0)
		goto done;

	*out = blame;
	blame = NULL;

done:
	git_blame_free(blame);
	return error;
}

/*
 * Split the final file into lines, and mark those outside
 * [min_line, max_line] as done; `first` and `count` are what is left.
 */
static int blame_prepare(
	git_blame  *blame,
	const char *buf,
	size_t      len,
	uint32_t   *first,
	uint32_t   *count)
{
	size_t start, end, i;
	int error;

	if ((error = split_into_lines(&blame->line_ptrs, &blame->line_lens,
			&blame->line_count, buf, len)) < 0 ||
	    (error = copy_detection_init(blame)) < 0)
		return error;

	if (blame->line_count > 0) {
		blame->attribution = git__calloc(blame->line_count,
			sizeof(blame_line_attr));
		GIT_ERROR_CHECK_ALLOC(blame->attribution);
	}

	/* Only lines in [min_line, max_line] are blamed */
	start = blame->options.min_line > 0 ? blame->options.min_line - 1 : 0;
	end   = blame->options.max_line > 0 ? blame->options.max_line : blame->line_count;

	if (end > blame->line_count)
		end = blame->line_count;
	if (start > end)
		start = end;

	/* Mark lines outside the range as already attributed */
	for (i = 0; i < blame->line_count; i++) {
		if (i < start || i >= end)
			blame->attribution[i].path = ""; /* sentinel */
	}

	blame->remaining = end - start;
	*first = (uint32_t)start;
	*count = (uint32_t)(end - start);

	return blame->remaining ? find_commits_in_range(blame) : 0;
}

int git_blame_file(
	git_blame         **out,
	git_repository     *repo,
	const char         *path,
	git_blame_options  *options)
{
	git_blame  *blame = NULL;
	git_commit *start_commit = NULL;
	uint32_t    first, count;
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);
	GIT_ASSERT_ARG(path);

	if ((error = blame_setup(&blame, &start_commit, repo, path, options)) < 0 ||
	    (error = commit_blob_bypath(&blame->final_blob, start_commit, path)) < 0 ||
	    (error = blame_prepare(blame,
			git_blob_rawcontent(blame->final_blob),
			(size_t)git_blob_rawsize(blame->final_blob),
			&first, &count)) < 0)
		goto done;

	if (count > 0 &&
	    (error = run_blame(blame, start_commit, first, count)) < 0)
		goto done;

	if ((error = collect_hunks(blame)) < 0 ||
	    (error = build_lines_array(blame)) < 0)
		goto done;

	*out = blame;
	blame = NULL;

done:
	git_commit_free(start_commit);
	git_blame_free(blame);
	return error;
}

/* Blame contents that are not committed, as git blames a working copy. */
static int blame_contents(
	git_blame               **out,
	git_repository           *repo,
	const char               *path,
	const git_blame_options  *options,
	const char               *contents,
	size_t                    contents_len)
{
	git_blame  *blame = NULL;
	git_commit *start_commit = NULL;
	uint32_t    first, count;
	int error;

	if ((error = blame_setup(&blame, &start_commit, repo, path, options)) < 0)
		goto done;

	/* Keep a copy: the lines point into it. */
	if (contents_len) {
		blame->final_buf = git__malloc(contents_len);
		GIT_ERROR_CHECK_ALLOC(blame->final_buf);
		memcpy(blame->final_buf, contents, contents_len);
	}

	blame->final_len = contents_len;

	if ((error = blame_prepare(blame, blame->final_buf, blame->final_len,
			&first, &count)) < 0)
		goto done;

	if (count > 0 &&
	    ((error = process_uncommitted(blame, start_commit, first, count)) < 0 ||
	     (error = drain_queue(blame)) < 0))
		goto done;

	if ((error = collect_hunks(blame)) < 0 ||
	    (error = build_lines_array(blame)) < 0)
		goto done;

	*out = blame;
	blame = NULL;

done:
	git_commit_free(start_commit);
	git_blame_free(blame);
	return error;
}

int git_blame_file_from_buffer(
	git_blame         **out,
	git_repository     *repo,
	const char         *path,
	const char         *contents,
	size_t              contents_len,
	git_blame_options  *options)
{
	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);
	GIT_ASSERT_ARG(path);

	/*
	 * No buffer means there is no working copy to compare against:
	 * the result is the blame of the committed file.  An empty buffer
	 * is different: it is a file whose contents were removed.
	 */
	if (!contents)
		return git_blame_file(out, repo, path, options);

	return blame_contents(out, repo, path, options, contents, contents_len);
}

int git_blame_buffer(
	git_blame      **out,
	git_blame       *base,
	const char      *buffer,
	size_t           buffer_len)
{
	git_blame            *blame = NULL;
	mapping_state         st = {0};
	const git_blame_hunk *hunk = NULL;
	const char           *hunk_path = NULL, *hunk_previous = NULL;
	const char           *base_path = NULL;
	size_t                base_line_count, i;
	int error = 0;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(base);
	GIT_ASSERT_ARG(buffer);

	/*
	 * Lines moved or copied into the buffer can only be found by
	 * blaming it from the start, as git does.
	 */
	if (base->copy_opts && base->path) {
		git_blame_options opts = base->options;

		git_oid_cpy(&opts.newest_commit, &base->start_commit);
		opts.min_line = 0;
		opts.max_line = 0;

		return blame_contents(out, base->repo, base->path, &opts,
			buffer, buffer_len);
	}

	blame = git_blame__alloc(base->repo, base->options,
		base->path ? base->path : "");
	GIT_ERROR_CHECK_ALLOC(blame);

	/* Keep a copy: the lines point into it. */
	if (buffer_len) {
		blame->final_buf = git__malloc(buffer_len);
		GIT_ERROR_CHECK_ALLOC(blame->final_buf);
		memcpy(blame->final_buf, buffer, buffer_len);
	}

	blame->final_len = buffer_len;

	git_oid_cpy(&blame->start_commit, &base->start_commit);

	if ((base->options.flags & GIT_BLAME_USE_MAILMAP) &&
	    (error = git_mailmap_from_repository(&blame->mailmap,
			base->repo)) < 0)
		goto done;

	if ((error = split_into_lines(&blame->line_ptrs, &blame->line_lens,
			&blame->line_count, blame->final_buf, blame->final_len)) < 0)
		goto done;

	if (blame->line_count == 0)
		goto finish;

	blame->attribution = git__calloc(blame->line_count, sizeof(blame_line_attr));
	if (!blame->attribution) {
		error = -1;
		goto done;
	}

	base_line_count = git_blame_linecount(base);

	/*
	 * Diff the committed blob against the buffer.  Use the same mapping
	 * machinery as the history traversal: context lines inherit attribution
	 * from the corresponding base line; addition lines get a zero OID.
	 *
	 * This correctly handles files with repeated identical lines (e.g. the
	 * same content attributed to different commits) because we follow the
	 * diff's LCS alignment rather than a naive positional mapping.
	 */
	if ((error = mapping_init(&st, blame->line_count)) < 0 ||
	    (error = diff_into_mapping(&st,
			base->final_blob ? git_blob_rawcontent(base->final_blob) :
				(base->final_buf ? base->final_buf : ""),
			base->final_blob ? (size_t)git_blob_rawsize(base->final_blob) :
				base->final_len,
			blame->final_buf, blame->final_len, base->options.flags)) < 0)
		goto done;

	for (i = 0; i < blame->line_count; i++) {
		blame_line_attr *attr = &blame->attribution[i];
		int32_t base_line = st.mapping[i];  /* 0-based, or -1 if new */

		if (base_line >= 0 && (size_t)base_line < base_line_count) {
			size_t lineno = (size_t)base_line + 1;

			/* Consecutive lines usually share a hunk. */
			if (!hunk ||
			    lineno < hunk->final_start_line_number ||
			    lineno >= hunk->final_start_line_number + hunk->lines_in_hunk) {
				if ((hunk = git_blame_hunk_byline(base, lineno)) != NULL) {
					/* `base` may be freed before this blame is. */
					hunk_path = git_pool_strdup(&blame->path_pool,
						hunk->orig_path ? hunk->orig_path : "");
					hunk_previous = hunk->previous_path ?
						git_pool_strdup(&blame->path_pool,
							hunk->previous_path) : NULL;

					if (!hunk_path ||
					    (hunk->previous_path && !hunk_previous)) {
						error = -1;
						goto done;
					}
				}
			}

			if (hunk) {
				git_oid_cpy(&attr->commit_id, &hunk->final_commit_id);
				attr->path      = hunk_path;
				attr->orig_line = (uint32_t)(hunk->orig_start_line_number - 1 +
					(lineno - hunk->final_start_line_number));
				attr->boundary  = hunk->boundary;
				attr->previous_path = hunk_previous;
				git_oid_cpy(&attr->previous_id, &hunk->previous_commit_id);
				continue;
			}
		}

		/*
		 * New in buffer (or beyond base): uncommitted.  As in git, it
		 * was compared with the file in the commit the blame started at.
		 */
		if (!base_path) {
			base_path = git_pool_strdup(&blame->path_pool,
				base->path ? base->path : "");
			if (!base_path) {
				error = -1;
				goto done;
			}
		}

		git_oid_clear(&attr->commit_id, GIT_OID_SHA1);
		attr->path      = blame->path;
		attr->orig_line = (uint32_t)i; /* buffer index */
		attr->boundary  = false;
		attr->previous_path = base_path;
		git_oid_cpy(&attr->previous_id, &base->start_commit);
	}

finish:
	if ((error = collect_hunks(blame)) < 0 ||
	    (error = build_lines_array(blame)) < 0)
		goto done;

	*out = blame;
	blame = NULL;

done:
	git__free(st.mapping);
	git_blame_free(blame);
	return error;
}

/* -------------------------------------------------------------------------
 * Query API
 * ---------------------------------------------------------------------- */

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
	size_t lo = 0, hi;

	GIT_ASSERT_ARG_WITH_RETVAL(blame, NULL);

	if (lineno == 0 || lineno > blame->line_count)
		return NULL;

	/* Hunks are sorted by final_start_line_number and do not overlap */
	hi = git_array_size(blame->hunks);

	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		git_blame_hunk *hunk = git_array_get(blame->hunks, mid);

		if (lineno < hunk->final_start_line_number)
			hi = mid;
		else if (lineno >= hunk->final_start_line_number + hunk->lines_in_hunk)
			lo = mid + 1;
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

	return git_array_get(blame->lines, idx - 1);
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
