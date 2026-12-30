/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_encoding_h__
#define INCLUDE_encoding_h__

#include "git2_util.h"
#include "str.h"

#ifdef GIT_I18N_ICONV
# include <iconv.h>
#endif

/*
 * Converts text between encodings. This keeps the most recent conversion
 * open, since preparing one can take longer than converting some text.
 */
typedef struct {
	char *to;
	char *from;
#ifdef GIT_I18N_ICONV
	iconv_t conv;
#endif
} git_encoding_converter;

#define GIT_ENCODING_CONVERTER_INIT { NULL }

/*
 * Whether two names are for the same encoding: this ignores case, and
 * that UTF encodings can be spelled without a dash, like "utf8".
 */
extern bool git_encoding_equal(const char *a, const char *b);

/*
 * Convert text to another encoding, and append it. Nothing is appended on
 * failure.
 *
 * @param out buffer to append the converted text to
 * @param converter the converter
 * @param text the text to convert
 * @param text_len the length of the text, in bytes
 * @param to the name of the encoding to convert to
 * @param from the name of the encoding that the text is in
 * @return 0 if successful; GIT_ENOTSUPPORTED if an encoding is unknown, or
 *         libgit2 was built without support for encodings; GIT_EINVALID if
 *         the text is not valid, or has characters that do not exist in the
 *         other encoding (but some versions of iconv replace those
 *         characters, instead of failing); -1 on other errors
 */
extern int git_encoding_convert(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from);

/*
 * Convert UTF-16 or UTF-32 to UTF-8, and append it. A byte order mark is
 * converted like any other character. This does not need support for
 * encodings.
 *
 * @param out buffer to append the UTF-8 text to
 * @param text the text to convert
 * @param text_len the length of the text, in bytes
 * @param unit_size 2 to convert from UTF-16, or 4 to convert from UTF-32
 * @param big_endian whether the text is big-endian, or little-endian
 * @return 0 if successful; GIT_EINVALID if the text is not valid; -1 on
 *         other errors
 */
extern int git_encoding_utf_to_utf8(
	git_str *out,
	const char *text,
	size_t text_len,
	size_t unit_size,
	bool big_endian);

/*
 * Convert UTF-8 to UTF-16 or UTF-32, and append it. This is the opposite of
 * `git_encoding_utf_to_utf8`.
 */
extern int git_encoding_utf8_to_utf(
	git_str *out,
	const char *text,
	size_t text_len,
	size_t unit_size,
	bool big_endian);

/*
 * Append text that should be UTF-8, and make sure that it is: any bytes
 * that aren't valid UTF-8 are expected to be Latin-1, and are converted.
 * This does not need support for encodings.
 *
 * @param out buffer to append the UTF-8 text to
 * @param text the text
 * @param text_len the length of the text, in bytes
 * @return 0 if successful, -1 on error
 */
extern int git_encoding_ensure_utf8(
	git_str *out,
	const char *text,
	size_t text_len);

extern void git_encoding_converter_dispose(git_encoding_converter *converter);

#endif
