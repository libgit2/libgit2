/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_status_h__
#define INCLUDE_status_h__

#include "common.h"

#include "diff.h"
#include "git2/status.h"
#include "git2/diff.h"

/*
 * Invoke the callback for each entry in the status, with the entry's
 * current path; for renames and copies, this is the target path.
 * (Unlike `git_status_foreach`, which reports the source path.)
 */
extern int git_status_workdir_foreach(
	git_repository *repo,
	const git_status_options *opts,
	git_status_cb callback,
	void *payload);

#endif
