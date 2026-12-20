/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_diff_gitsim_h__
#define INCLUDE_diff_gitsim_h__

#include "common.h"

#include "git2/diff.h"

/*
 * A similarity metric that scores files as git's rename detection does,
 * for callers that must find the renames git finds (as blame does, to
 * follow a file through history the way `git blame` does).
 *
 * Each file is cut into chunks, each ending at a newline or after 64
 * bytes, and the chunks are hashed.  The similarity of two files is the
 * number of bytes in chunks they share (counting a chunk that one file
 * has more often than the other only as often as the other has it), as
 * a share of the larger file.  In text files, a CR before an LF is not
 * counted.  Only regular files are compared: other files (symlinks)
 * match only exactly, as in git.
 *
 * The score is in whole percent, rounded down, as git reports it; so a
 * score is at least a threshold exactly when git's score is.
 *
 * This is libgit2's own implementation of the method; it gives the same
 * scores as git's.
 */
extern void git_diff__gitsim_metric(git_diff_similarity_metric *metric);

#endif
