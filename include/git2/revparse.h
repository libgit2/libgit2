/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_git_revparse_h__
#define INCLUDE_git_revparse_h__

#include "common.h"
#include "oidarray.h"
#include "types.h"

/**
 * @file git2/revparse.h
 * @brief Parse the textual revision information
 * @defgroup git_revparse Parse the textual revision information
 * @ingroup Git
 * @{
 */
GIT_BEGIN_DECL

/**
 * Find a single object, as specified by a revision string.
 *
 * See `man gitrevisions`, or
 * http://git-scm.com/docs/git-rev-parse.html#_specifying_revisions for
 * information on the syntax accepted.
 *
 * The returned object should be released with `git_object_free` when no
 * longer needed.
 *
 * @param[out] out pointer to output object
 * @param repo the repository to search in
 * @param spec the textual specification for an object
 * @return 0 on success, GIT_ENOTFOUND, GIT_EAMBIGUOUS, GIT_EINVALIDSPEC or an error code
 */
GIT_EXTERN(int) git_revparse_single(
	git_object **out,
	git_repository *repo,
	const char *spec);

/**
 * Find a single object and intermediate reference by a revision string.
 *
 * See `man gitrevisions`, or
 * http://git-scm.com/docs/git-rev-parse.html#_specifying_revisions for
 * information on the syntax accepted.
 *
 * In some cases (`@{<-n>}` or `<branchname>@{upstream}`), the expression may
 * point to an intermediate reference. When such expressions are being passed
 * in, `reference_out` will be valued as well.
 *
 * The returned object should be released with `git_object_free` and the
 * returned reference with `git_reference_free` when no longer needed.
 *
 * @param object_out pointer to output object
 * @param reference_out pointer to output reference or NULL
 * @param repo the repository to search in
 * @param spec the textual specification for an object
 * @return 0 on success, GIT_ENOTFOUND, GIT_EAMBIGUOUS, GIT_EINVALIDSPEC
 * or an error code
 */
GIT_EXTERN(int) git_revparse_ext(
	git_object **object_out,
	git_reference **reference_out,
	git_repository *repo,
	const char *spec);

/**
 * Revparse flags.  These indicate the intended behavior of the spec passed to
 * git_revparse.
 */
typedef enum {
	/** The spec targeted a single object. */
	GIT_REVSPEC_SINGLE         = 1 << 0,
	/** The spec targeted a range of commits. */
	GIT_REVSPEC_RANGE          = 1 << 1,
	/** The spec used the '...' operator, which invokes special semantics. */
	GIT_REVSPEC_MERGE_BASE     = 1 << 2
} git_revspec_t;

/**
 * Git Revision Spec: output of a `git_revparse` operation
 */
typedef struct {
	/** The left element of the revspec; must be freed by the user */
	git_object *from;
	/** The right element of the revspec; must be freed by the user */
	git_object *to;
	/** The intent of the revspec (i.e. `git_revspec_mode_t` flags) */
	unsigned int flags;
} git_revspec;

/**
 * Parse a revision string for `from`, `to`, and intent.
 *
 * See `man gitrevisions` or
 * http://git-scm.com/docs/git-rev-parse.html#_specifying_revisions for
 * information on the syntax accepted.
 *
 * @param revspec Pointer to an user-allocated git_revspec struct where
 *	              the result of the rev-parse will be stored
 * @param repo the repository to search in
 * @param spec the rev-parse spec to parse
 * @return 0 on success, GIT_INVALIDSPEC, GIT_ENOTFOUND, GIT_EAMBIGUOUS or an error code
 */
GIT_EXTERN(int) git_revparse(
	git_revspec *revspec,
	git_repository *repo,
	const char *spec);

/**
 * The commits named by a list of revisions: output of a `git_revparse_many`
 * operation. Release it with `git_revision_range_dispose`.
 */
typedef struct {
	/**
	 * The commits to start from, in the order that they were given. A
	 * commit that was given more than once is repeated.
	 */
	git_oidarray include;

	/** The commits to stop at; their ancestors are excluded, too. */
	git_oidarray exclude;
} git_revision_range;

/**
 * Parse a list of revisions into the commits to include and exclude, like
 * the arguments to `git log`. Each revision is one of:
 *
 * - `A`, which includes a commit
 * - `^A`, which excludes a commit
 * - `A..B`, which excludes `A` and includes `B`
 * - `A...B`, which includes both, and excludes their merge bases
 *
 * Tags are resolved to the commits that they point to. A commit that is
 * both included and excluded is only in `exclude`.
 *
 * @see git_revparse
 *
 * @param[out] out the commits to include and exclude
 * @param repo the repository to search in
 * @param specs the revisions to parse
 * @param specs_len the number of revisions
 * @return 0 on success, GIT_EINVALIDSPEC, GIT_ENOTFOUND, GIT_EAMBIGUOUS or
 *         an error code
 */
GIT_EXTERN(int) git_revparse_many(
	git_revision_range *out,
	git_repository *repo,
	const char **specs,
	size_t specs_len);

/**
 * Free the commit ids in a revision range. This does not free the
 * `git_revision_range` itself.
 *
 * @param range the revision range to dispose
 */
GIT_EXTERN(void) git_revision_range_dispose(git_revision_range *range);

/** @} */
GIT_END_DECL

#endif
