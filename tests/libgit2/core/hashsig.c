#include "clar_libgit2.h"
#include "git2/sys/hashsig.h"
#include "futils.h"

#define SIMILARITY_TEST_DATA_1 \
	"000\n001\n002\n003\n004\n005\n006\n007\n008\n009\n" \
	"010\n011\n012\n013\n014\n015\n016\n017\n018\n019\n" \
	"020\n021\n022\n023\n024\n025\n026\n027\n028\n029\n" \
	"030\n031\n032\n033\n034\n035\n036\n037\n038\n039\n" \
	"040\n041\n042\n043\n044\n045\n046\n047\n048\n049\n"

void test_core_hashsig__similarity_metric(void)
{
	git_hashsig *a, *b;
	git_str buf = GIT_STR_INIT;
	int sim;

	/* in the first case, we compare data to itself and expect 100% match */

	cl_git_pass(git_str_sets(&buf, SIMILARITY_TEST_DATA_1));
	cl_git_pass(git_hashsig_create(&a, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));
	cl_git_pass(git_hashsig_create(&b, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));

	cl_assert_equal_i(100, git_hashsig_compare(a, b));

	git_hashsig_free(a);
	git_hashsig_free(b);

	/* if we change just a single byte, how much does that change magnify? */

	cl_git_pass(git_str_sets(&buf, SIMILARITY_TEST_DATA_1));
	cl_git_pass(git_hashsig_create(&a, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));
	cl_git_pass(git_str_sets(&buf,
		"000\n001\n002\n003\n004\n005\n006\n007\n008\n009\n" \
		"010\n011\n012\n013\n014\n015\n016\n017\n018\n019\n" \
		"x020x\n021\n022\n023\n024\n025\n026\n027\n028\n029\n" \
		"030\n031\n032\n033\n034\n035\n036\n037\n038\n039\n" \
		"040\n041\n042\n043\n044\n045\n046\n047\n048\n049\n"
		));
	cl_git_pass(git_hashsig_create(&b, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));

	sim = git_hashsig_compare(a, b);

	cl_assert_in_range(95, sim, 100); /* expect >95% similarity */

	git_hashsig_free(a);
	git_hashsig_free(b);

	/* let's try comparing data to a superset of itself */

	cl_git_pass(git_str_sets(&buf, SIMILARITY_TEST_DATA_1));
	cl_git_pass(git_hashsig_create(&a, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));
	cl_git_pass(git_str_sets(&buf, SIMILARITY_TEST_DATA_1
		"050\n051\n052\n053\n054\n055\n056\n057\n058\n059\n"));
	cl_git_pass(git_hashsig_create(&b, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));

	sim = git_hashsig_compare(a, b);
	/* the original is 200 of the 240 bytes */

	cl_assert_equal_i(83, sim);

	git_hashsig_free(a);
	git_hashsig_free(b);

	/* what if we keep about half the original data and add half new */

	cl_git_pass(git_str_sets(&buf, SIMILARITY_TEST_DATA_1));
	cl_git_pass(git_hashsig_create(&a, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));
	cl_git_pass(git_str_sets(&buf,
		"000\n001\n002\n003\n004\n005\n006\n007\n008\n009\n" \
		"010\n011\n012\n013\n014\n015\n016\n017\n018\n019\n" \
		"020x\n021\n022\n023\n024\n" \
		"x25\nx26\nx27\nx28\nx29\n" \
		"x30\nx31\nx32\nx33\nx34\nx35\nx36\nx37\nx38\nx39\n" \
		"x40\nx41\nx42\nx43\nx44\nx45\nx46\nx47\nx48\nx49\n"
		));
	cl_git_pass(git_hashsig_create(&b, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));

	sim = git_hashsig_compare(a, b);
	/* 50% lines changed */

	cl_assert_in_range(40, sim, 60); /* expect in the 40-60% similarity range */

	git_hashsig_free(a);
	git_hashsig_free(b);

	/* lastly, let's check that we can hash file content as well */

	cl_git_pass(git_str_sets(&buf, SIMILARITY_TEST_DATA_1));
	cl_git_pass(git_hashsig_create(&a, buf.ptr, buf.size, GIT_HASHSIG_NORMAL));

	cl_git_pass(git_futils_mkdir("scratch", 0755, GIT_MKDIR_PATH));
	cl_git_mkfile("scratch/testdata", SIMILARITY_TEST_DATA_1);
	cl_git_pass(git_hashsig_create_fromfile(
		&b, "scratch/testdata", GIT_HASHSIG_NORMAL));

	cl_assert_equal_i(100, git_hashsig_compare(a, b));

	git_hashsig_free(a);
	git_hashsig_free(b);

	git_str_dispose(&buf);
	git_futils_rmdir_r("scratch", NULL, GIT_RMDIR_REMOVE_FILES);
}

void test_core_hashsig__similarity_metric_whitespace(void)
{
	git_hashsig *a, *b;
	git_str buf = GIT_STR_INIT;
	int sim, i, j;
	git_hashsig_option_t opt;
	const char *tabbed =
		"	for (s = 0; s < sizeof(sep) / sizeof(char); ++s) {\n"
		"		separator = sep[s];\n"
		"		expect = expect_values[s];\n"
		"\n"
		"		for (j = 0; j < sizeof(b) / sizeof(char*); ++j) {\n"
		"			for (i = 0; i < sizeof(a) / sizeof(char*); ++i) {\n"
		"				git_str_join(&buf, separator, a[i], b[j]);\n"
		"				cl_assert_equal_s(*expect, buf.ptr);\n"
		"				expect++;\n"
		"			}\n"
		"		}\n"
		"	}\n";
	const char *spaced =
		"   for (s = 0; s < sizeof(sep) / sizeof(char); ++s) {\n"
		"       separator = sep[s];\n"
		"       expect = expect_values[s];\n"
		"\n"
		"       for (j = 0; j < sizeof(b) / sizeof(char*); ++j) {\n"
		"           for (i = 0; i < sizeof(a) / sizeof(char*); ++i) {\n"
		"               git_str_join(&buf, separator, a[i], b[j]);\n"
		"               cl_assert_equal_s(*expect, buf.ptr);\n"
		"               expect++;\n"
		"           }\n"
		"       }\n"
		"   }\n";
	const char *crlf_spaced2 =
		"  for (s = 0; s < sizeof(sep) / sizeof(char); ++s) {\r\n"
		"    separator = sep[s];\r\n"
		"    expect = expect_values[s];\r\n"
		"\r\n"
		"    for (j = 0; j < sizeof(b) / sizeof(char*); ++j) {\r\n"
		"      for (i = 0; i < sizeof(a) / sizeof(char*); ++i) {\r\n"
		"        git_str_join(&buf, separator, a[i], b[j]);\r\n"
		"        cl_assert_equal_s(*expect, buf.ptr);\r\n"
		"        expect++;\r\n"
		"      }\r\n"
		"    }\r\n"
		"  }\r\n";
	const char *text[3] = { tabbed, spaced, crlf_spaced2 };

	/* let's try variations of our own code with whitespace changes */

	for (opt = GIT_HASHSIG_NORMAL; opt <= GIT_HASHSIG_SMART_WHITESPACE; ++opt) {
		for (i = 0; i < 3; ++i) {
			for (j = 0; j < 3; ++j) {
				cl_git_pass(git_str_sets(&buf, text[i]));
				cl_git_pass(git_hashsig_create(&a, buf.ptr, buf.size, opt));

				cl_git_pass(git_str_sets(&buf, text[j]));
				cl_git_pass(git_hashsig_create(&b, buf.ptr, buf.size, opt));

				sim = git_hashsig_compare(a, b);

				if (opt == GIT_HASHSIG_NORMAL) {
					if (i == j && text[i] == crlf_spaced2)
						/* the CRs count only in the size */
						cl_assert_equal_i(96, sim);
					else if (i == j)
						cl_assert_equal_i(100, sim);
					else
						cl_assert_in_range(0, sim, 30); /* pretty different */
				} else {
					cl_assert_equal_i(100, sim);
				}

				git_hashsig_free(a);
				git_hashsig_free(b);
			}
		}
	}

	git_str_dispose(&buf);
}

void test_core_hashsig__whitespace_run_at_end_of_buffer(void)
{
	const char *content[] = {
		" ",			/* nothing but a whitespace run */
		"000\n001\n002\n ",	/* whitespace run starting the last line */
		"000\r\n001\r\n002\r"	/* a bare CR as the final byte */
	};
	git_hashsig_option_t opt[] = {
		GIT_HASHSIG_IGNORE_WHITESPACE,
		GIT_HASHSIG_SMART_WHITESPACE
	};
	size_t i, j;

	/*
	 * The scanner peeks at the byte following the whitespace run that it
	 * skips; hash a buffer of the exact size so that reading past the end
	 * of it is visible to a sanitizer.
	 */
	for (i = 0; i < ARRAY_SIZE(content); i++) {
		for (j = 0; j < ARRAY_SIZE(opt); j++) {
			size_t len = strlen(content[i]);
			char *buf = git__malloc(len);
			git_hashsig *sig;

			cl_assert(buf);
			memcpy(buf, content[i], len);

			cl_git_pass(git_hashsig_create(&sig, buf, len,
				opt[j] | GIT_HASHSIG_ALLOW_SMALL_FILES));

			git_hashsig_free(sig);
			git__free(buf);
		}
	}
}

/*
 * Without any options, files are scored like core git.  The expected
 * scores are from `git diff -M1%`.
 */
static int score_of(const char *a, size_t a_len, const char *b, size_t b_len)
{
	git_hashsig *sig_a, *sig_b;
	int score;

	cl_git_pass(git_hashsig_create(&sig_a, a, a_len, GIT_HASHSIG_ALLOW_SMALL_FILES));
	cl_git_pass(git_hashsig_create(&sig_b, b, b_len, GIT_HASHSIG_ALLOW_SMALL_FILES));

	score = git_hashsig_compare(sig_a, sig_b);

	git_hashsig_free(sig_a);
	git_hashsig_free(sig_b);
	return score;
}

#define SCORE_OF(a, b) score_of(a, sizeof(a) - 1, b, sizeof(b) - 1)

static const char compress_h[] =
	"/*\n"
	" * Copyright (C) the libgit2 contributors. All rights reserved.\n"
	" *\n"
	" * This file is part of libgit2, distributed under the GNU GPL v2 with\n"
	" * a Linking Exception. For full terms see the included COPYING file.\n"
	" */\n"
	"#ifndef INCLUDE_compress_h__\n"
	"#define INCLUDE_compress_h__\n"
	"\n"
	"#include \"common.h\"\n"
	"\n"
	"#include \"buffer.h\"\n"
	"\n"
	"int git__compress(git_buf *buf, const void *buff, size_t len);\n"
	"\n"
	"#endif /* INCLUDE_compress_h__ */\n";

static const char zstream_h[] =
	"/*\n"
	" * Copyright (C) the libgit2 contributors. All rights reserved.\n"
	" *\n"
	" * This file is part of libgit2, distributed under the GNU GPL v2 with\n"
	" * a Linking Exception. For full terms see the included COPYING file.\n"
	" */\n"
	"#ifndef INCLUDE_zstream_h__\n"
	"#define INCLUDE_zstream_h__\n"
	"\n"
	"#include <zlib.h>\n"
	"\n"
	"#include \"common.h\"\n"
	"#include \"buffer.h\"\n"
	"\n"
	"#define git_zstream z_stream\n"
	"\n"
	"#define GIT_ZSTREAM_INIT {0}\n"
	"\n"
	"int git_zstream_init(git_zstream *zstream);\n"
	"ssize_t git_zstream_deflate(void *out, size_t out_len, git_zstream *zstream, const void *in, size_t in_len);\n"
	"void git_zstream_free(git_zstream *zstream);\n"
	"\n"
	"int git_zstream_deflatebuf(git_buf *out, const void *in, size_t in_len);\n"
	"\n"
	"#endif /* INCLUDE_zstream_h__ */\n";

void test_core_hashsig__scores_like_core_git(void)
{
	cl_assert_equal_i(37, SCORE_OF(compress_h, zstream_h));
	cl_assert_equal_i(37, SCORE_OF(zstream_h, compress_h));
	cl_assert_equal_i(100, SCORE_OF(zstream_h, zstream_h));
}

static void build_lines(git_str *out, const char *eol, bool binary)
{
	int i;

	git_str_clear(out);

	if (binary)
		git_str_putc(out, '\0');

	for (i = 0; i < 20; i++)
		git_str_printf(out, "line number %d of the file%s", i, eol);

	cl_assert(!git_str_oom(out));
}

/* In text, a CR before an LF is not compared; in binary files it is. */
void test_core_hashsig__crlf(void)
{
	git_str lf = GIT_STR_INIT, crlf = GIT_STR_INIT;

	build_lines(&lf, "\n", false);
	build_lines(&crlf, "\r\n", false);
	cl_assert_equal_i(96, score_of(lf.ptr, lf.size, crlf.ptr, crlf.size));

	build_lines(&lf, "\n", true);
	build_lines(&crlf, "\r\n", true);
	cl_assert_equal_i(0, score_of(lf.ptr, lf.size, crlf.ptr, crlf.size));

	git_str_dispose(&lf);
	git_str_dispose(&crlf);
}

/* Lines are cut into chunks of at most 64 bytes. */
void test_core_hashsig__long_lines(void)
{
	git_str a = GIT_STR_INIT, b = GIT_STR_INIT;
	int i;

	for (i = 0; i < 3; i++) {
		git_str_putcn(&a, 'x', 150);
		git_str_putc(&a, '\n');
		git_str_putcn(&b, 'x', 150);
		git_str_putc(&b, '\n');
	}

	git_str_puts(&a, "tail one\n");
	git_str_puts(&b, "tail two\n");
	cl_assert(!git_str_oom(&a) && !git_str_oom(&b));

	cl_assert_equal_i(98, score_of(a.ptr, a.size, b.ptr, b.size));

	git_str_dispose(&a);
	git_str_dispose(&b);
}

/* A repeated line counts only as often as both files have it. */
void test_core_hashsig__repeated_lines(void)
{
	cl_assert_equal_i(44, SCORE_OF(
		"same line here\nsame line here\nsame line here\n"
		"same line here\nsame line here\nother\n",
		"same line here\nsame line here\nother\ndifferent stuff\n"));
}

/* The end of a file counts, even without a newline. */
void test_core_hashsig__no_final_newline(void)
{
	cl_assert_equal_i(95, SCORE_OF(
		"a\nb\nc\nthe rest of the file has no final newline",
		"x\nb\nc\nthe rest of the file has no final newline"));
}

void test_core_hashsig__small_files(void)
{
	git_hashsig *sig;

	cl_git_fail_with(GIT_EBUFS,
		git_hashsig_create(&sig, "1\n2\n3\n", 6, GIT_HASHSIG_NORMAL));
	cl_git_pass(git_hashsig_create(&sig, "1\n2\n3\n4\n", 8, GIT_HASHSIG_NORMAL));
	git_hashsig_free(sig);
}
