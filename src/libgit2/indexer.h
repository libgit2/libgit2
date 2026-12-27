/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_indexer_h__
#define INCLUDE_indexer_h__

#include "common.h"

#include "git2/indexer.h"

extern void git_indexer__set_fsync(git_indexer *idx, int do_fsync);

/*
 * Set the number of threads used to resolve deltas, and the approximate
 * amount of memory to use for their bases. The stream delay is how far to
 * stay behind the end of the packfile when resolving deltas as it's being
 * received, in bytes. A value of 0 (the default) selects any of these
 * automatically. This must be set before adding any data.
 */
extern void git_indexer__set_limits(
	git_indexer *idx,
	unsigned int threads,
	size_t memory_limit,
	size_t stream_delay);

#endif
