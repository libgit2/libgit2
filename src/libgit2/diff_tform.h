/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_diff_tform_h__
#define INCLUDE_diff_tform_h__

#include "common.h"

#include "diff_file.h"

extern int git_diff_find_similar__hashsig_for_file(
	void **out, const git_diff_file *f, const char *path, void *p);

extern int git_diff_find_similar__hashsig_for_buf(
	void **out, const git_diff_file *f, const char *buf, size_t len, void *p);

extern void git_diff_find_similar__hashsig_free(void *sig, void *payload);

extern int git_diff_find_similar__calc_similarity(
	int *score, void *siga, void *sigb, void *payload);

/*
 * Find the source of a single file: the delta that the file at `path`
 * on the new side of `diff` was renamed (or, with GIT_DIFF_FIND_COPIES,
 * copied) from, as git_diff_find_similar would find it with the same
 * options.  Only that one target is compared against the sources, so
 * this is much cheaper than git_diff_find_similar when the diff has
 * many added and deleted files but only one file's origin matters (as
 * in blame, following a file through history).
 *
 * The diff is not modified.  On success, `src_idx` is the index of the
 * source delta (its `old_file` is the source) and `similarity` its
 * score (100 for an exact match).  Returns GIT_ENOTFOUND if `path` is
 * not a rename target or no source is similar enough.
 *
 * `flags` are GIT_DIFF_FIND_SOURCE_* values, which change the search
 * from what git_diff_find_similar would find.
 */
typedef enum {
	/*
	 * Like git's rename detection: when looking only for renames (not
	 * copies, and not breaking rewrites), if exactly one source has the
	 * same file name as the target (in any directory), and it is at
	 * least halfway from the rename threshold to identical, take it
	 * without comparing any other source.  Otherwise search as usual.
	 * A different source could be more similar; git accepts that, as
	 * files are mostly moved without being renamed.  And in the full
	 * search, of equally similar sources, prefer one with the same file
	 * name, as git does.
	 */
	GIT_DIFF_FIND_SOURCE_BASENAME = (1u << 0)
} git_diff_find_source_t;

extern int git_diff__find_similar_source(
	size_t *src_idx,
	uint16_t *similarity,
	git_diff *diff,
	const char *path,
	const git_diff_find_options *opts,
	unsigned int flags);

#endif
