/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_blame_h__
#define INCLUDE_blame_h__

#include "common.h"

#include "git2/blame.h"
#include "array.h"
#include "hashmap_oid.h"
#include "pool.h"
#include "pqueue.h"

/*
 * A contiguous range of lines tracked through history.  Each range lives
 * in two coordinate spaces simultaneously:
 *
 *   suspect_start  - first line (0-based) in this suspect's blob
 *   final_start    - first line (0-based) in the final file
 *   count          - number of lines
 */
typedef struct {
	uint32_t suspect_start;
	uint32_t final_start;
	uint32_t count;
} blame_range;

/*
 * The objects along a file's path at one commit: ids[0] is the root
 * tree and ids[i] the object at the i-th component of the path, so the
 * last is the file's blob.  Comparing these from the top down finds an
 * unchanged file without reading any tree below the first one shared.
 */
typedef struct {
	git_oid        *ids;
	size_t          count;  /* path components + 1; 0 until looked up */
	git_filemode_t  mode;   /* the file's mode */
} blame_path_ids;

/*
 * One item on the work queue: a commit, the path of the file at that
 * commit (tracking renames), and the set of line ranges we think this
 * commit may be responsible for.
 */
typedef struct {
	git_oid  commit_id;
	int64_t  commit_time;  /* for priority-queue ordering */
	char    *path;

	blame_path_ids file;   /* the file at this commit, if already known */
	git_blob      *blob;   /* its contents, if already read (by a child) */

	blame_range *ranges;
	size_t       range_count;
	size_t       range_alloc;
} blame_suspect;

/* Per-line attribution written into the scoreboard */
typedef struct {
	git_oid      commit_id;
	const char  *path;       /* interned in git_blame.path_pool */
	uint32_t     orig_line;  /* 0-based line in the originating blob */
	bool         boundary;

	/*
	 * The parent the commit's file was compared with, as git's
	 * "previous": the first parent (in order) that has the file and
	 * whose version is not the same as an earlier parent's.  A zero id
	 * and NULL path when there is none.
	 */
	git_oid      previous_id;
	const char  *previous_path;  /* interned in git_blame.path_pool */
} blame_line_attr;

/* OID → blame_suspect *: suspects currently in the priority queue */
GIT_HASHMAP_OID_STRUCT(blame_suspect_map, blame_suspect *)

/* OID → true: the commits in oldest_commit..newest_commit */
GIT_HASHMAP_OID_STRUCT(blame_commit_set, bool)

/*
 * A file that lines may have been copied from, kept for the whole
 * blame: most files are the same blob in commit after commit.  With it,
 * the hash of each of its lines as xdiff computes them, sorted, so that
 * the lines it cannot match need not be diffed against it.
 */
typedef struct {
	git_blob *blob;
	uint64_t *hashes;
	size_t    hash_count;
} blame_source_blob;

GIT_HASHMAP_OID_STRUCT(blame_blob_cache, blame_source_blob *)

/*
 * The scoreboard and result container.  This is the opaque git_blame
 * returned to callers.
 */
git_blame *git_blame__alloc(
	git_repository *repo,
	git_blame_options opts,
	const char *path);

struct git_blame {
	git_repository    *repo;
	git_blame_options  options;
	git_mailmap       *mailmap;

	/* Path of the file being blamed (interned in path_pool) */
	const char        *path;

	/* The commit the blame starts from: the newest commit */
	git_oid            start_commit;

	/*
	 * With an oldest commit, as git's "oldest..newest": the commits
	 * that are not reachable from it.  Any other commit the blame
	 * reaches is a boundary, as the oldest commit itself is.
	 */
	bool               limited;
	blame_commit_set   in_range;

	/*
	 * Content of the final file, split into lines: a committed blob,
	 * or a copy of the contents given to blame (a working copy).
	 */
	git_blob      *final_blob;
	char          *final_buf;
	size_t         final_len;
	const char   **line_ptrs;  /* pointers into blob data */
	size_t        *line_lens;
	size_t         line_count;

	/*
	 * Move and copy detection (git's -M and -C): which searches to do,
	 * the score a match must beat in each, and the number of
	 * alphanumeric characters before each final line, so that the
	 * score of any run of lines is a subtraction.
	 */
	unsigned int   copy_opts;   /* BLAME_MOVE, BLAME_COPY, ... */
	uint32_t       move_score;
	uint32_t       copy_score;
	uint32_t      *alnum;       /* line_count + 1 entries */

	/*
	 * The files looked in for copies, by blob id, and their total
	 * size; and the xdiff flags that their line hashes were made with.
	 */
	blame_blob_cache blob_cache;
	size_t           blob_cache_size;
	uint64_t         xdl_flags;

	/* Scoreboard: one slot per final-file line (NULL = unattributed) */
	blame_line_attr  *attribution;
	size_t            remaining;   /* number of unattributed lines */

	/*
	 * Work queue: suspects sorted newest-first.  A commit that receives
	 * more lines after it was processed is queued again; `pending` lets
	 * lines that arrive while it is still queued join the queued suspect.
	 */
	git_pqueue        suspects;
	blame_suspect_map pending;   /* OID → suspect currently in queue */

	/* String storage for paths and summaries */
	git_pool path_pool;

	/* Output hunks built after traversal */
	git_array_t(git_blame_hunk) hunks;

	/* Lines array for git_blame_line_byindex */
	git_array_t(git_blame_line) lines;
};

#endif
