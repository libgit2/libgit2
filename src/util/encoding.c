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

#define is_surrogate(c)      ((c) >= 0xd800 && (c) <= 0xdfff)
#define is_high_surrogate(c) ((c) >= 0xd800 && (c) <= 0xdbff)
#define is_low_surrogate(c)  ((c) >= 0xdc00 && (c) <= 0xdfff)

static uint32_t read_unit(const char *text, size_t unit_size, bool big_endian)
{
	const unsigned char *bytes = (const unsigned char *)text;
	uint32_t unit = 0;
	size_t i;

	for (i = 0; i < unit_size; i++)
		unit = (unit << 8) | bytes[big_endian ? i : unit_size - 1 - i];

	return unit;
}

static void put_unit(
	git_str *out,
	uint32_t unit,
	size_t unit_size,
	bool big_endian)
{
	char bytes[4];
	size_t i;

	for (i = 0; i < unit_size; i++, unit >>= 8)
		bytes[big_endian ? unit_size - 1 - i : i] = (char)(unit & 0xff);

	git_str_put(out, bytes, unit_size);
}

static void put_utf8(git_str *out, uint32_t c)
{
	char bytes[4];
	size_t len;

	if (c < 0x80) {
		bytes[0] = (char)c;
		len = 1;
	} else if (c < 0x800) {
		bytes[0] = (char)(0xc0 | (c >> 6));
		bytes[1] = (char)(0x80 | (c & 0x3f));
		len = 2;
	} else if (c < 0x10000) {
		bytes[0] = (char)(0xe0 | (c >> 12));
		bytes[1] = (char)(0x80 | ((c >> 6) & 0x3f));
		bytes[2] = (char)(0x80 | (c & 0x3f));
		len = 3;
	} else {
		bytes[0] = (char)(0xf0 | (c >> 18));
		bytes[1] = (char)(0x80 | ((c >> 12) & 0x3f));
		bytes[2] = (char)(0x80 | ((c >> 6) & 0x3f));
		bytes[3] = (char)(0x80 | (c & 0x3f));
		len = 4;
	}

	git_str_put(out, bytes, len);
}

/*
 * Read a character, and return its length; or 0 if it's invalid. Unlike
 * `git_utf8_iterate`, this allows noncharacters (like U+FFFF): files can
 * have these, and we must not lose them.
 */
static size_t read_utf8(uint32_t *out, const char *text, size_t text_len)
{
	const unsigned char *bytes = (const unsigned char *)text;
	uint32_t c, min;
	size_t len, i;

	if (bytes[0] < 0x80) {
		*out = bytes[0];
		return 1;
	} else if ((bytes[0] & 0xe0) == 0xc0) {
		c = bytes[0] & 0x1f;
		len = 2;
		min = 0x80;
	} else if ((bytes[0] & 0xf0) == 0xe0) {
		c = bytes[0] & 0x0f;
		len = 3;
		min = 0x800;
	} else if ((bytes[0] & 0xf8) == 0xf0) {
		c = bytes[0] & 0x07;
		len = 4;
		min = 0x10000;
	} else {
		return 0;
	}

	if (len > text_len)
		return 0;

	for (i = 1; i < len; i++) {
		if ((bytes[i] & 0xc0) != 0x80)
			return 0;

		c = (c << 6) | (bytes[i] & 0x3f);
	}

	if (c < min || c > 0x10ffff || is_surrogate(c))
		return 0;

	*out = c;
	return len;
}

static int invalid_utf(git_str *out, size_t start, const char *encoding)
{
	git_str_truncate(out, start);
	git_error_set(GIT_ERROR_INVALID, "text is not valid %s", encoding);
	return GIT_EINVALID;
}

int git_encoding_utf_to_utf8(
	git_str *out,
	const char *text,
	size_t text_len,
	size_t unit_size,
	bool big_endian)
{
	const char *encoding = (unit_size == 2) ? "UTF-16" : "UTF-32";
	size_t start, i;
	uint32_t c, low;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(text);
	GIT_ASSERT_ARG(unit_size == 2 || unit_size == 4);

	start = out->size;

	if (text_len % unit_size)
		return invalid_utf(out, start, encoding);

	for (i = 0; i < text_len; i += unit_size) {
		c = read_unit(text + i, unit_size, big_endian);

		/* A pair of surrogates is a single character */
		if (unit_size == 2 && is_high_surrogate(c) && text_len - i >= 4) {
			low = read_unit(text + i + 2, unit_size, big_endian);

			if (is_low_surrogate(low)) {
				c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
				i += unit_size;
			}
		}

		if (c > 0x10ffff || is_surrogate(c))
			return invalid_utf(out, start, encoding);

		put_utf8(out, c);
	}

	return git_str_oom(out) ? -1 : 0;
}

int git_encoding_utf8_to_utf(
	git_str *out,
	const char *text,
	size_t text_len,
	size_t unit_size,
	bool big_endian)
{
	size_t start, len, i;
	uint32_t c;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(text);
	GIT_ASSERT_ARG(unit_size == 2 || unit_size == 4);

	start = out->size;

	for (i = 0; i < text_len; i += len) {
		if ((len = read_utf8(&c, text + i, text_len - i)) == 0)
			return invalid_utf(out, start, "UTF-8");

		if (unit_size == 2 && c >= 0x10000) {
			c -= 0x10000;
			put_unit(out, 0xd800 + (c >> 10), unit_size, big_endian);
			put_unit(out, 0xdc00 + (c & 0x3ff), unit_size, big_endian);
		} else {
			put_unit(out, c, unit_size, big_endian);
		}
	}

	return git_str_oom(out) ? -1 : 0;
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

void git_encoding_converter_dispose(git_encoding_converter *converter)
{
	GIT_UNUSED(converter);
}

#endif
