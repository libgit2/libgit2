/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_git_linespec_h__
#define INCLUDE_git_linespec_h__

#include "common.h"
#include "types.h"

/**
 * @file git2/linespec.h
 * @brief Parse line specifications, like `git blame -L`
 * @defgroup git_linespec Git line specification routines
 * @ingroup Git
 * @{
 */
GIT_BEGIN_DECL

/**
 * A parsed line specification, as given to the `-L` option of `git blame`
 * and `git log`. One of:
 *
 *   [<start>][,[<end>]][:<path>]
 *   [^]:<funcname>[:<path>]
 *
 * `<start>` is a line number, `/regex/` (searching forward from the
 * anchor given to `git_linespec_resolve`), or `^/regex/` (searching from
 * the beginning of the file). It defaults to the first line.
 *
 * `<end>` is a line number, `/regex/` (searching from the line after
 * `<start>`), `+<n>` (`n` lines beginning at `<start>`), or `-<n>` (`n`
 * lines ending at `<start>`). It defaults to the last line.
 *
 * `<funcname>` is a regex matching a function's heading. The range is from
 * that heading until the next one. A leading `^` searches from the
 * beginning of the file instead of from the anchor.
 *
 * Regexes are POSIX basic regular expressions. A `/` within a
 * `/regex/` or a `:` within a `<funcname>` must be escaped with a
 * backslash.
 */
typedef struct git_linespec git_linespec;

/**
 * Parse a line specification. This checks its syntax only; use
 * `git_linespec_resolve` to get the line numbers that it refers to.
 *
 * The path is optional here. Callers must check `git_linespec_path`, and
 * return an error if they require a path and there is none (like `git log`)
 * or if there is a path and they do not allow one (like `git blame`).
 *
 * @param out pointer that will receive the linespec
 * @param str the string to parse
 * @return 0 on success, GIT_EINVALIDSPEC if the string is not a valid
 *         linespec, or an error code
 */
GIT_EXTERN(int) git_linespec_parse(git_linespec **out, const char *str);

/**
 * Get the path in the linespec.
 *
 * @param spec the linespec
 * @return the path, or NULL if the linespec did not include one
 */
GIT_EXTERN(const char *) git_linespec_path(const git_linespec *spec);

/**
 * Get the range of lines that a linespec refers to in the given blob.
 *
 * An end beyond the last line is truncated to the last line. If the end is
 * before the start then they are swapped.
 *
 * @param start pointer that will receive the first line (1-based)
 * @param end pointer that will receive the last line (1-based, inclusive)
 * @param spec the linespec
 * @param blob the file contents
 * @param path the path to look up the diff driver with, which identifies
 *        function headings; NULL to use the default heuristic. The path
 *        in the linespec itself is not used.
 * @param anchor the (1-based) line to begin searching for a regex or
 *        function name. When resolving several linespecs for a file, this
 *        is one more than the end of the previous range. 0 is treated as 1.
 * @return 0 on success, GIT_ENOTFOUND if the range begins after the end of
 *         the file or there was no match, or an error code
 */
GIT_EXTERN(int) git_linespec_resolve_from_blob(
	size_t *start,
	size_t *end,
	const git_linespec *spec,
	const git_blob *blob,
	const char *path,
	size_t anchor);

/**
 * Like `git_linespec_resolve`, but for contents that are not in a blob, as
 * in `git_blame_file_from_buffer`. `repo` may be NULL, in which case the
 * default heuristic identifies function headings.
 *
 * @param start pointer that will receive the first line (1-based)
 * @param end pointer that will receive the last line (1-based, inclusive)
 * @param spec the linespec
 * @param repo the repository, or NULL to use the default diff heuristic
 * @param contents the contents of the buffer to consider
 * @param contents_len the length of the contents buffer
 * @param path the path to look up the diff driver with, which identifies
 *        function headings; NULL to use the default heuristic.
 * @param anchor the (1-based) line to begin searching for a regex or
 *        function name. When resolving several linespecs for a file, this
 *        is one more than the end of the previous range. 0 is treated as 1.
 * @return 0 on success, GIT_ENOTFOUND if the range begins after the end of
 */
GIT_EXTERN(int) git_linespec_resolve_from_buffer(
	size_t *start,
	size_t *end,
	const git_linespec *spec,
	git_repository *repo,
	const char *contents,
	size_t contents_len,
	const char *path,
	size_t anchor);

/**
 * Free a linespec.
 *
 * @param spec the linespec to free, or NULL
 */
GIT_EXTERN(void) git_linespec_free(git_linespec *spec);

/** @} */
GIT_END_DECL

#endif
