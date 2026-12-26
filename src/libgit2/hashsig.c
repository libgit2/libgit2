/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "common.h"

#include "git2/sys/hashsig.h"
#include "array.h"
#include "futils.h"
#include "util.h"

/*
 * Similarity is scored like core git: content is cut into chunks, which
 * are hashed, and the score is the share of the larger file's bytes that
 * are in chunks that both files have.
 */

/* Chunks end at a newline, or after this many bytes. */
#define HASHSIG_CHUNK_MAX 64

/* Chunk hashes are reduced modulo this prime. */
#define HASHSIG_HASH_MOD 107927

/* Scores are computed out of this, then given in percent. */
#define HASHSIG_MAX_SCORE 60000
#define HASHSIG_SCALE 100

/* A file is binary if there is a NUL in this many bytes. */
#define HASHSIG_BINARY_CHECK 8000

/* Files with fewer chunks than this are "small". */
#define HASHSIG_MIN_CHUNKS 4

typedef struct {
	uint32_t hash;
	uint32_t bytes; /* in all the chunks with this hash */
} hashsig_chunk;

struct git_hashsig {
	size_t size; /* of the content, without any ignored whitespace */
	git_array_t(hashsig_chunk) chunks; /* sorted by hash, unique */
};

static int hashsig_chunk_cmp(const void *a, const void *b, void *payload)
{
	const hashsig_chunk *chunk_a = a, *chunk_b = b;

	GIT_UNUSED(payload);

	return chunk_a->hash < chunk_b->hash ? -1 :
		chunk_a->hash > chunk_b->hash ? 1 : 0;
}

static int hashsig_add_chunk(
	git_hashsig *sig,
	uint32_t accum1,
	uint32_t accum2,
	uint32_t chunk_len)
{
	hashsig_chunk *chunk = git_array_alloc(sig->chunks);
	GIT_ERROR_CHECK_ALLOC(chunk);

	chunk->hash = (accum1 + accum2 * 0x61) % HASHSIG_HASH_MOD;
	chunk->bytes = chunk_len;
	return 0;
}

static int hashsig_add_content(
	git_hashsig *sig,
	const uint8_t *data,
	size_t len,
	git_hashsig_option_t opts)
{
	uint32_t accum1 = 0, accum2 = 0, prev_accum1, chunk_len = 0;
	bool ignore_all = (opts & GIT_HASHSIG_IGNORE_WHITESPACE) != 0;
	bool ignore_leading = (opts & GIT_HASHSIG_SMART_WHITESPACE) != 0;
	bool line_start = true, text;
	size_t ignored = 0, i;
	uint8_t byte;

	text = !len || !memchr(data, '\0', min(len, HASHSIG_BINARY_CHECK));

	for (i = 0; i < len; i++) {
		byte = data[i];

		if (ignore_all) {
			/* Blank lines are only whitespace. */
			if (git__isspace_nonlf(byte) || (byte == '\n' && !chunk_len)) {
				ignored++;
				continue;
			}
		} else if (ignore_leading) {
			if (byte == '\r' || (line_start && git__isspace_nonlf(byte))) {
				ignored++;
				continue;
			}

			line_start = (byte == '\n');
		} else if (text && byte == '\r' && i + 1 < len && data[i + 1] == '\n') {
			/* Like core git, this still counts in the file's size. */
			continue;
		}

		prev_accum1 = accum1;
		accum1 = (accum1 << 7) ^ (accum2 >> 25);
		accum2 = (accum2 << 7) ^ (prev_accum1 >> 25);
		accum1 += byte;

		if (++chunk_len < HASHSIG_CHUNK_MAX && byte != '\n')
			continue;

		if (hashsig_add_chunk(sig, accum1, accum2, chunk_len) < 0)
			return -1;

		accum1 = accum2 = chunk_len = 0;
	}

	if (chunk_len > 0 &&
	    hashsig_add_chunk(sig, accum1, accum2, chunk_len) < 0)
		return -1;

	sig->size = len - ignored;
	return 0;
}

/* Sort the chunks, and total the bytes of those with the same hash. */
static void hashsig_combine_chunks(git_hashsig *sig)
{
	hashsig_chunk *chunks = sig->chunks.ptr;
	size_t count = git_array_size(sig->chunks), unique = 0, i;

	if (!count)
		return;

	git__qsort_r(chunks, count, sizeof(hashsig_chunk),
		hashsig_chunk_cmp, NULL);

	for (i = 1; i < count; i++) {
		if (chunks[unique].hash == chunks[i].hash)
			chunks[unique].bytes += chunks[i].bytes;
		else
			chunks[++unique] = chunks[i];
	}

	sig->chunks.size = unique + 1;
}

int git_hashsig_create(
	git_hashsig **out,
	const char *buf,
	size_t buflen,
	git_hashsig_option_t opts)
{
	git_hashsig *sig;
	int error;

	/* no more than one can be set */
	GIT_ASSERT(!(opts & GIT_HASHSIG_IGNORE_WHITESPACE) ||
		   !(opts & GIT_HASHSIG_SMART_WHITESPACE));

	sig = git__calloc(1, sizeof(git_hashsig));
	GIT_ERROR_CHECK_ALLOC(sig);

	if ((error = hashsig_add_content(sig, (const uint8_t *)buf, buflen, opts)) < 0)
		goto on_error;

	if (git_array_size(sig->chunks) < HASHSIG_MIN_CHUNKS &&
	    !(opts & GIT_HASHSIG_ALLOW_SMALL_FILES)) {
		git_error_set(GIT_ERROR_INVALID,
			"file too small for similarity signature calculation");
		error = GIT_EBUFS;
		goto on_error;
	}

	hashsig_combine_chunks(sig);

	*out = sig;
	return 0;

on_error:
	git_hashsig_free(sig);
	return error;
}

int git_hashsig_create_fromfile(
	git_hashsig **out,
	const char *path,
	git_hashsig_option_t opts)
{
	git_str contents = GIT_STR_INIT;
	int error;

	if ((error = git_futils_readbuffer(&contents, path)) < 0)
		return error;

	error = git_hashsig_create(out, contents.ptr, contents.size, opts);
	git_str_dispose(&contents);
	return error;
}

void git_hashsig_free(git_hashsig *sig)
{
	if (!sig)
		return;

	git_array_clear(sig->chunks);
	git__free(sig);
}

int git_hashsig_compare(const git_hashsig *a, const git_hashsig *b)
{
	const hashsig_chunk *chunk_a, *chunk_b;
	size_t max_size = max(a->size, b->size), i = 0, j = 0;
	uint64_t shared = 0;

	/* Both files are empty, or have only ignored whitespace. */
	if (!max_size)
		return HASHSIG_SCALE;

	while (i < git_array_size(a->chunks) && j < git_array_size(b->chunks)) {
		chunk_a = &a->chunks.ptr[i];
		chunk_b = &b->chunks.ptr[j];

		if (chunk_a->hash < chunk_b->hash) {
			i++;
		} else if (chunk_a->hash > chunk_b->hash) {
			j++;
		} else {
			shared += min(chunk_a->bytes, chunk_b->bytes);
			i++;
			j++;
		}
	}

	return (int)(shared * HASHSIG_MAX_SCORE / max_size /
		(HASHSIG_MAX_SCORE / HASHSIG_SCALE));
}
