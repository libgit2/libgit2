#include "clar_libgit2.h"
#include "diff_helpers.h"
#include "diff_gitsim.h"
#include "diff_tform.h"

/*
 * git_diff__gitsim_metric: similarity scored as git's rename detection
 * scores it.  The expected scores are git's, from `git diff -M1%`.
 */

static git_repository *g_repo = NULL;

void test_diff_gitsim__cleanup(void)
{
	if (g_repo) {
		cl_git_sandbox_cleanup();
		g_repo = NULL;
	}
}

static int score_of(const char *a, size_t a_len, const char *b, size_t b_len)
{
	git_diff_similarity_metric metric;
	git_diff_file file;
	void *sig_a, *sig_b;
	int score;

	memset(&file, 0, sizeof(file));
	git_diff__gitsim_metric(&metric);
	file.mode = GIT_FILEMODE_BLOB;

	cl_git_pass(metric.buffer_signature(&sig_a, &file, a, a_len, metric.payload));
	cl_git_pass(metric.buffer_signature(&sig_b, &file, b, b_len, metric.payload));
	cl_assert(sig_a && sig_b);

	cl_git_pass(metric.similarity(&score, sig_a, sig_b, metric.payload));

	metric.free_signature(sig_a, metric.payload);
	metric.free_signature(sig_b, metric.payload);
	return score;
}

#define SCORE_OF(a, b) score_of(a, sizeof(a) - 1, b, sizeof(b) - 1)

/* libgit2's own metric scores these two above 50; git, at 37. */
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

void test_diff_gitsim__scores_as_git_does(void)
{
	cl_assert_equal_i(37, SCORE_OF(compress_h, zstream_h));
	cl_assert_equal_i(37, SCORE_OF(zstream_h, compress_h));
	cl_assert_equal_i(100, SCORE_OF(zstream_h, zstream_h));
}

static void build(git_str *out, const char *eol, bool binary)
{
	int i;

	git_str_clear(out);

	if (binary)
		git_str_putc(out, '\0');

	for (i = 0; i < 20; i++)
		git_str_printf(out, "line number %d of the file%s", i, eol);

	cl_assert(!git_str_oom(out));
}

/* In text, a CR before an LF is not counted; in binary files it is. */
void test_diff_gitsim__crlf(void)
{
	git_str lf = GIT_STR_INIT, crlf = GIT_STR_INIT;

	build(&lf, "\n", false);
	build(&crlf, "\r\n", false);
	cl_assert_equal_i(96, score_of(lf.ptr, lf.size, crlf.ptr, crlf.size));

	build(&lf, "\n", true);
	build(&crlf, "\r\n", true);
	cl_assert_equal_i(0, score_of(lf.ptr, lf.size, crlf.ptr, crlf.size));

	git_str_dispose(&lf);
	git_str_dispose(&crlf);
}

/* Lines are cut into chunks of at most 64 bytes. */
void test_diff_gitsim__long_lines(void)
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
void test_diff_gitsim__repeated_lines(void)
{
	cl_assert_equal_i(44, SCORE_OF(
		"same line here\nsame line here\nsame line here\n"
		"same line here\nsame line here\nother\n",
		"same line here\nsame line here\nother\ndifferent stuff\n"));
}

/* Symlinks are compared only exactly, as in git: no signature. */
void test_diff_gitsim__only_regular_files(void)
{
	git_diff_similarity_metric metric;
	git_diff_file file;
	void *sig = (void *)1;

	memset(&file, 0, sizeof(file));
	git_diff__gitsim_metric(&metric);

	file.mode = GIT_FILEMODE_LINK;
	cl_git_pass(metric.buffer_signature(&sig, &file, "target", 6, NULL));
	cl_assert(sig == NULL);

	file.mode = GIT_FILEMODE_BLOB_EXECUTABLE;
	cl_git_pass(metric.buffer_signature(&sig, &file, "target", 6, NULL));
	cl_assert(sig != NULL);
	metric.free_signature(sig, NULL);
}

/* With the metric, the renames found and their scores are git's. */
static void check_rename(
	const char *old_rev, const char *new_rev,
	const char *path, const char *expected_source, uint16_t expected_score)
{
	git_diff_find_options opts = GIT_DIFF_FIND_OPTIONS_INIT;
	git_diff_similarity_metric metric;
	git_tree *old_tree, *new_tree;
	git_diff *diff;
	size_t idx;
	uint16_t similarity;

	old_tree = resolve_commit_oid_to_tree(g_repo, old_rev);
	new_tree = resolve_commit_oid_to_tree(g_repo, new_rev);
	cl_git_pass(git_diff_tree_to_tree(&diff, g_repo, old_tree, new_tree, NULL));

	git_diff__gitsim_metric(&metric);
	opts.flags = GIT_DIFF_FIND_RENAMES;
	opts.rename_threshold = 1;
	opts.metric = &metric;

	cl_git_pass(git_diff__find_similar_source(&idx, &similarity, diff,
		path, &opts, 0));
	cl_assert_equal_s(expected_source,
		git_diff_get_delta(diff, idx)->old_file.path);
	cl_assert_equal_i(expected_score, similarity);

	git_diff_free(diff);
	git_tree_free(old_tree);
	git_tree_free(new_tree);
}

void test_diff_gitsim__renames_as_git_finds_them(void)
{
	g_repo = cl_git_sandbox_init("renames");

	check_rename("1c068de", "19dd32d", "songof7cities.txt", "sevencities.txt", 82);
	check_rename("1c068de", "19dd32d", "untimely.txt", "songofseven.txt", 96);
	/*
	 * Both sources score 1% here; git, searching for this one target
	 * as blame does, takes the first in path order.
	 */
	check_rename("2bc7f35", "19dd32d", "untimely.txt", "sevencities.txt", 1);
	check_rename("31e47d8", "19dd32d", "ikeepsix.txt", "serving.txt", 88);
	check_rename("31e47d8", "be053a1", "sixserving.txt", "sevencities.txt", 82);
}
