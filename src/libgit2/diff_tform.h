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
 */
extern int git_diff__find_similar_source(
	size_t *src_idx,
	uint16_t *similarity,
	git_diff *diff,
	const char *path,
	const git_diff_find_options *opts);

#endif
