/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "encoding.h"
#include "utf8.h"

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

int git_encoding_ensure_utf8(
	git_str *out,
	const char *text,
	size_t text_len)
{
	unsigned char c;
	uint32_t codepoint;
	size_t start = 0, i = 0;
	int len;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(text);

	while (i < text_len) {
		len = git_utf8_iterate(&codepoint, text + i, text_len - i);

		if (len > 0) {
			i += len;
			continue;
		}

		git_str_put(out, text + start, i - start);

		c = (unsigned char)text[i++];
		git_str_putc(out, (char)(0xc0 | (c >> 6)));
		git_str_putc(out, (char)(0x80 | (c & 0x3f)));

		start = i;
	}

	git_str_put(out, text + start, i - start);

	return git_str_oom(out) ? -1 : 0;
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

static int open_iconv(iconv_t *out, const char *to, const char *from)
{
	if ((*out = iconv_open(to, from)) == (iconv_t)-1 &&
	    (*out = iconv_open(official_name(to), official_name(from))) == (iconv_t)-1) {
		git_error_set(GIT_ERROR_INVALID,
			"cannot convert from encoding '%s' to '%s'", from, to);
		return GIT_ENOTSUPPORTED;
	}

	return 0;
}

static int open_converter(
	git_encoding_converter *converter,
	const char *to,
	const char *from)
{
	iconv_t conv;
	int error;

	if (converter->to &&
	    !strcmp(converter->to, to) && !strcmp(converter->from, from)) {
		/* Forget about any text that we failed to convert */
		iconv(converter->conv, NULL, NULL, NULL, NULL);
		return 0;
	}

	if ((error = open_iconv(&conv, to, from)) < 0)
		return error;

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

static int convert_text(
	git_str *out,
	iconv_t conv,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	size_t start = out->size, wanted, remaining, result;
	char *in = (char *)text, *pos;
	bool finished = false;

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
			iconv(conv, NULL, NULL, &pos, &remaining) :
			iconv(conv, &in, &text_len, &pos, &remaining);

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

/*
 * When a character doesn't exist in the other encoding, some versions of
 * iconv replace it, or even lose the text before it, and don't fail. So
 * convert the text back, to make sure that it's the same. Returns
 * GIT_EINVALID if it's not.
 */
static int verify_text(
	git_encoding_converter *converter,
	const char *converted,
	size_t converted_len,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	git_str original = GIT_STR_INIT;
	int error;

	if (!converter->has_back) {
		if ((error = open_iconv(&converter->back, from, to)) < 0)
			return error;

		converter->has_back = true;
	}

	/* Forget about any text that we failed to convert */
	iconv(converter->back, NULL, NULL, NULL, NULL);

	if ((error = convert_text(&original, converter->back,
			converted, converted_len, from, to)) < 0)
		goto done;

	if (original.size != text_len || memcmp(original.ptr, text, text_len)) {
		git_error_set(GIT_ERROR_INVALID,
			"cannot convert text from encoding '%s' to '%s'", from, to);
		error = GIT_EINVALID;
	}

done:
	git_str_dispose(&original);
	return error;
}

int git_encoding_convert(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	size_t start;
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(converter);
	GIT_ASSERT_ARG(text);
	GIT_ASSERT_ARG(to);
	GIT_ASSERT_ARG(from);

	if ((error = open_converter(converter, to, from)) < 0)
		return error;

	start = out->size;

	if ((error = convert_text(out, converter->conv,
			text, text_len, to, from)) < 0)
		return error;

	/* UTF-8 has every character, and "//TRANSLIT" asks to replace them */
	if (!git_encoding_equal(from, "UTF-8") ||
	    git_encoding_equal(to, "UTF-8") || strstr(to, "//"))
		return 0;

	if ((error = verify_text(converter, out->ptr + start,
			out->size - start, text, text_len, to, from)) < 0)
		git_str_truncate(out, start);

	return error;
}

/*
 * Convert UTF-8 text one character at a time. Some versions of iconv lose
 * the text before a character that they replace, but only when it's given to
 * them at the same time.
 */
static int convert_characters(
	git_str *out,
	iconv_t conv,
	const char *text,
	size_t text_len)
{
	size_t start = out->size, char_len, remaining, result;
	char *in = (char *)text, *pos;
	uint32_t codepoint;
	bool finished = false;
	int len;

	/* Forget about any text that we failed to convert */
	iconv(conv, NULL, NULL, NULL, NULL);

	while (!finished) {
		finished = !text_len;
		len = finished ? 0 : git_utf8_iterate(&codepoint, in, text_len);

		if (len < 0 || (!len && !finished))
			goto invalid;

		/* This is enough for any character, and to change state */
		if (git_str_grow_by(out, 64) < 0)
			return -1;

		pos = out->ptr + out->size;
		remaining = out->asize - out->size - 1;
		char_len = len;

		result = finished ?
			iconv(conv, NULL, NULL, &pos, &remaining) :
			iconv(conv, &in, &char_len, &pos, &remaining);

		if (result == (size_t)-1 || char_len)
			goto invalid;

		text_len -= len;
		out->size = pos - out->ptr;
		out->ptr[out->size] = '\0';
	}

	return 0;

invalid:
	out->size = start;
	out->ptr[start] = '\0';
	return GIT_EINVALID;
}

int git_encoding_convert_for_display(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	int error;

	if ((error = git_encoding_convert(out, converter,
			text, text_len, to, from)) != GIT_EINVALID ||
	    !git_encoding_equal(from, "UTF-8"))
		return error;

	if ((error = convert_characters(out, converter->conv, text, text_len)) == 0)
		git_error_clear();

	return error;
}

void git_encoding_converter_dispose(git_encoding_converter *converter)
{
	if (!converter || !converter->to)
		return;

	if (converter->has_back)
		iconv_close(converter->back);

	iconv_close(converter->conv);
	git__free(converter->to);
	git__free(converter->from);
	memset(converter, 0, sizeof(*converter));
}

#elif defined(GIT_I18N_WIN32)

#define CODE_PAGE_ASCII 20127

/*
 * Like web browsers, use Windows' own extended versions of some of the
 * East Asian encodings.
 */
static const struct {
	const char *name;
	unsigned int code_page;
} code_pages[] = {
	{ "ascii",        CODE_PAGE_ASCII },
	{ "us-ascii",     CODE_PAGE_ASCII },
	{ "latin1",       28591 },
	{ "latin-1",      28591 },
	{ "koi8-r",       20866 },
	{ "koi8-u",       21866 },
	{ "shift_jis",    932 },
	{ "shift-jis",    932 },
	{ "sjis",         932 },
	{ "windows-31j",  932 },
	{ "euc-jp",       20932 },
	{ "eucjp",        20932 },
	{ "iso-2022-jp",  50220 },
	{ "gb2312",       936 },
	{ "euc-cn",       936 },
	{ "gbk",          936 },
	{ "gb18030",      54936 },
	{ "big5",         950 },
	{ "euc-kr",       949 },
	{ "euckr",        949 },
	{ "iso-2022-kr",  50225 },
	{ "tis-620",      874 }
};

/* Encodings that are named for a number, like "windows-1252". */
static const struct {
	const char *prefix;
	unsigned int first_code_page;
	int32_t max;
} numbered_code_pages[] = {
	{ "iso-8859-", 28590, 16 },
	{ "iso8859-",  28590, 16 },
	{ "iso_8859-", 28590, 16 },
	{ "windows-",  0,     65535 },
	{ "cp",        0,     65535 },
	{ "ibm",       0,     65535 }
};

static bool find_code_page(unsigned int *out, const char *name)
{
	const char *number, *end;
	int32_t value;
	size_t i;

	if (git_encoding_equal(name, "UTF-8")) {
		*out = CP_UTF8;
		return true;
	}

	for (i = 0; i < ARRAY_SIZE(code_pages); i++) {
		if (!git__strcasecmp(name, code_pages[i].name)) {
			*out = code_pages[i].code_page;
			return !!IsValidCodePage(*out);
		}
	}

	for (i = 0; i < ARRAY_SIZE(numbered_code_pages); i++) {
		if (git__prefixcmp_icase(name, numbered_code_pages[i].prefix))
			continue;

		number = name + strlen(numbered_code_pages[i].prefix);

		if (!git__isdigit(*number) ||
		    git__strntol32(&value, number, strlen(number), &end, 10) < 0 ||
		    *end || value < 1 || value > numbered_code_pages[i].max) {
			git_error_clear();
			return false;
		}

		*out = numbered_code_pages[i].first_code_page + value;
		return !!IsValidCodePage(*out);
	}

	return false;
}

/* Returns GIT_EINVALID if the text isn't valid in the code page. */
static int decode_text(
	wchar_t **out,
	int *out_len,
	const char *text,
	int text_len,
	unsigned int code_page)
{
	DWORD flags = MB_ERR_INVALID_CHARS;
	int i, len;

	*out = NULL;
	*out_len = 0;

	/* Windows ignores the high bit, instead of failing. */
	for (i = 0; code_page == CODE_PAGE_ASCII && i < text_len; i++) {
		if ((unsigned char)text[i] >= 0x80)
			return GIT_EINVALID;
	}

	len = MultiByteToWideChar(code_page, flags, text, text_len, NULL, 0);

	/* Some code pages can't look for invalid characters. */
	if (!len && GetLastError() == ERROR_INVALID_FLAGS) {
		flags = 0;
		len = MultiByteToWideChar(code_page, flags, text, text_len, NULL, 0);
	}

	if (!len)
		return GIT_EINVALID;

	*out = git__mallocarray(len, sizeof(wchar_t));
	GIT_ERROR_CHECK_ALLOC(*out);

	*out_len = MultiByteToWideChar(code_page, flags, text, text_len, *out, len);

	if (!*out_len) {
		git__free(*out);
		*out = NULL;
		return GIT_EINVALID;
	}

	return 0;
}

/*
 * Returns GIT_EINVALID if the text has characters that do not exist in the
 * code page. Windows replaces those, and only some code pages can report
 * that; so convert the text back to make sure that it's the same.
 */
static int encode_text(
	git_str *out,
	const wchar_t *text,
	int text_len,
	unsigned int code_page)
{
	wchar_t *decoded = NULL;
	size_t start = out->size;
	int decoded_len, len, error;

	len = WideCharToMultiByte(code_page, 0, text, text_len, NULL, 0, NULL, NULL);

	if (!len)
		return GIT_EINVALID;

	if (git_str_grow_by(out, (size_t)len + 1) < 0)
		return -1;

	len = WideCharToMultiByte(code_page, 0,
		text, text_len, out->ptr + start, len, NULL, NULL);

	if (!len)
		error = GIT_EINVALID;
	else
		error = decode_text(&decoded, &decoded_len,
			out->ptr + start, len, code_page);

	if (!error && (decoded_len != text_len ||
	    memcmp(decoded, text, text_len * sizeof(wchar_t)) != 0))
		error = GIT_EINVALID;

	if (!error)
		out->size += len;

	out->ptr[out->size] = '\0';
	git__free(decoded);
	return error;
}

int git_encoding_convert(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	unsigned int to_page, from_page;
	wchar_t *wide = NULL;
	int wide_len, error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(converter);
	GIT_ASSERT_ARG(text);
	GIT_ASSERT_ARG(to);
	GIT_ASSERT_ARG(from);

	if (!find_code_page(&to_page, to) || !find_code_page(&from_page, from)) {
		git_error_set(GIT_ERROR_INVALID,
			"cannot convert from encoding '%s' to '%s'", from, to);
		return GIT_ENOTSUPPORTED;
	}

	if (!text_len)
		return 0;

	if (text_len > INT_MAX) {
		git_error_set(GIT_ERROR_INVALID, "text is too long to convert");
		return -1;
	}

	if ((error = decode_text(&wide, &wide_len, text, (int)text_len, from_page)) == 0)
		error = encode_text(out, wide, wide_len, to_page);

	if (error == GIT_EINVALID)
		git_error_set(GIT_ERROR_INVALID,
			"cannot convert text from encoding '%s' to '%s'", from, to);

	git__free(wide);
	return error;
}

int git_encoding_convert_for_display(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	return git_encoding_convert(out, converter, text, text_len, to, from);
}

void git_encoding_converter_dispose(git_encoding_converter *converter)
{
	GIT_UNUSED(converter);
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

int git_encoding_convert_for_display(
	git_str *out,
	git_encoding_converter *converter,
	const char *text,
	size_t text_len,
	const char *to,
	const char *from)
{
	return git_encoding_convert(out, converter, text, text_len, to, from);
}

void git_encoding_converter_dispose(git_encoding_converter *converter)
{
	GIT_UNUSED(converter);
}

#endif
