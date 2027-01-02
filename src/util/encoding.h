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

	/* The opposite conversion, if we have needed it */
	iconv_t back;
	bool has_back;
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
 *         other encoding; -1 on other errors
 */
extern int git_encoding_convert(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from);

/*
 * Convert text like `git_encoding_convert`, but only to show it: characters
 * that do not exist in the other encoding can be replaced, if the platform
 * does that, instead of failing. Don't use this for text that we'll store.
 */
extern int git_encoding_convert_for_display(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from);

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
