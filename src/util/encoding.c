/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "encoding.h"

bool git_encoding_equal(const char *a, const char *b)
{
	if (!git__prefixcmp_icase(a, "utf") && !git__prefixcmp_icase(b, "utf")) {
		a += 3;
		b += 3;

		if (*a == '-')
			a++;
		if (*b == '-')
			b++;
	}

	return !git__strcasecmp(a, b);
}

#ifdef GIT_I18N_ICONV

/* Some platforms only know an encoding by its official name. */
static const char *official_name(const char *name)
{
	if (git_encoding_equal(name, "UTF-8"))
		return "UTF-8";

	if (!git__strcasecmp(name, "latin-1"))
		return "ISO-8859-1";

	return name;
}

static int open_converter(
	git_encoding_converter *converter,
	const char *to,
	const char *from)
{
	iconv_t conv;

	if (converter->to &&
	    !strcmp(converter->to, to) && !strcmp(converter->from, from)) {
		/* Forget about any text that we failed to convert */
		iconv(converter->conv, NULL, NULL, NULL, NULL);
		return 0;
	}

	if ((conv = iconv_open(to, from)) == (iconv_t)-1 &&
	    (conv = iconv_open(official_name(to), official_name(from))) == (iconv_t)-1) {
		git_error_set(GIT_ERROR_INVALID,
			"cannot convert from encoding '%s' to '%s'", from, to);
		return GIT_ENOTSUPPORTED;
	}

	git_encoding_converter_dispose(converter);

	converter->to = git__strdup(to);
	converter->from = git__strdup(from);

	if (!converter->to || !converter->from) {
		iconv_close(conv);
		git__free(converter->to);
		git__free(converter->from);
		memset(converter, 0, sizeof(*converter));
		return -1;
	}

	converter->conv = conv;
	return 0;
}

int git_encoding_convert(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	size_t start, wanted, remaining, result;
	char *in = (char *)text, *pos;
	bool finished = false;
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(converter);
	GIT_ASSERT_ARG(text);
	GIT_ASSERT_ARG(to);
	GIT_ASSERT_ARG(from);

	if ((error = open_converter(converter, to, from)) < 0)
		return error;

	start = out->size;

	while (!finished) {
		/*
		 * Try to leave enough room to convert everything at once:
		 * some versions of iconv lose text when they're resumed.
		 */
		if (GIT_MULTIPLY_SIZET_OVERFLOW(&wanted, text_len, 4) ||
		    GIT_ADD_SIZET_OVERFLOW(&wanted, wanted, 16) ||
		    git_str_grow_by(out, wanted) < 0)
			return -1;

		pos = out->ptr + out->size;
		remaining = out->asize - out->size - 1;

		/*
		 * At the end, some encodings need to return to their initial
		 * state; there's always enough room for that.
		 */
		finished = !text_len;
		result = finished ?
			iconv(converter->conv, NULL, NULL, &pos, &remaining) :
			iconv(converter->conv, &in, &text_len, &pos, &remaining);

		if (result == (size_t)-1 && errno != E2BIG) {
			git_error_set(GIT_ERROR_INVALID,
				"cannot convert text from encoding '%s' to '%s'", from, to);

			/* This may have been written over */
			out->size = start;
			out->ptr[start] = '\0';
			return GIT_EINVALID;
		}

		out->size = pos - out->ptr;
		out->ptr[out->size] = '\0';
	}

	return 0;
}

void git_encoding_converter_dispose(git_encoding_converter *converter)
{
	if (!converter || !converter->to)
		return;

	iconv_close(converter->conv);
	git__free(converter->to);
	git__free(converter->from);
	memset(converter, 0, sizeof(*converter));
}

#else

int git_encoding_convert(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	GIT_UNUSED(out);
	GIT_UNUSED(converter);
	GIT_UNUSED(text);
	GIT_UNUSED(text_len);

	git_error_set(GIT_ERROR_INVALID, "cannot convert from encoding '%s' to '%s'; libgit2 was built without internationalization support", from, to);
	return GIT_ENOTSUPPORTED;
}

void git_encoding_converter_dispose(git_encoding_converter *converter)
{
	GIT_UNUSED(converter);
}

#endif
