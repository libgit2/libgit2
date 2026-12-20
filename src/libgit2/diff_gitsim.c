/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "diff_gitsim.h"

#include "futils.h"

/* Chunks end at a newline, or after this many bytes. */
#define GITSIM_CHUNK_MAX 64

/* Chunk hashes are reduced modulo this prime. */
#define GITSIM_HASH_MOD 107927

/* Scores are computed out of this, then given in percent. */
#define GITSIM_MAX_SCORE 60000

/* A file is binary if there is a NUL in this many bytes. */
#define GITSIM_BINARY_CHECK 8000

typedef struct {
	uint32_t hash;
	uint32_t bytes;  /* in all the chunks with this hash */
} gitsim_chunk;

typedef struct {
	size_t        size;    /* of the file, in bytes */
	size_t        count;
	gitsim_chunk  chunks[GIT_FLEX_ARRAY];  /* sorted by hash, unique */
} gitsim_sig;

static int gitsim_chunk_cmp(const void *a, const void *b, void *payload)
{
	const gitsim_chunk *ca = a, *cb = b;

	GIT_UNUSED(payload);

	return ca->hash < cb->hash ? -1 : ca->hash > cb->hash ? 1 : 0;
}

GIT_INLINE(uint32_t) gitsim_hash(uint32_t a1, uint32_t a2)
{
	return (a1 + a2 * 0x61) % GITSIM_HASH_MOD;
}

static int gitsim_sig_create(gitsim_sig **out, const char *buf, size_t len)
{
	const unsigned char *p = (const unsigned char *)buf;
	gitsim_sig *sig;
	size_t alloc, max_chunks, count = 0, i, j;
	uint32_t a1 = 0, a2 = 0, n = 0;
	bool text = !memchr(buf, '\0',
		len < GITSIM_BINARY_CHECK ? len : GITSIM_BINARY_CHECK);

	*out = NULL;

	/* At most one chunk per byte (and one for an empty file). */
	max_chunks = len ? len : 1;

	GIT_ERROR_CHECK_ALLOC_MULTIPLY(&alloc, max_chunks, sizeof(gitsim_chunk));
	GIT_ERROR_CHECK_ALLOC_ADD(&alloc, alloc, sizeof(gitsim_sig));

	sig = git__malloc(alloc);
	GIT_ERROR_CHECK_ALLOC(sig);

	sig->size = len;

	for (i = 0; i < len; i++) {
		uint32_t c = p[i], prev_a1 = a1;

		/* A CR before an LF does not count, in text. */
		if (text && c == '\r' && i + 1 < len && p[i + 1] == '\n')
			continue;

		a1 = (a1 << 7) ^ (a2 >> 25);
		a2 = (a2 << 7) ^ (prev_a1 >> 25);
		a1 += c;

		if (++n < GITSIM_CHUNK_MAX && c != '\n')
			continue;

		sig->chunks[count].hash = gitsim_hash(a1, a2);
		sig->chunks[count].bytes = n;
		count++;

		a1 = a2 = n = 0;
	}

	if (n > 0) {
		sig->chunks[count].hash = gitsim_hash(a1, a2);
		sig->chunks[count].bytes = n;
		count++;
	}

	/* Total the bytes of the chunks with each hash. */
	git__qsort_r(sig->chunks, count, sizeof(gitsim_chunk),
		gitsim_chunk_cmp, NULL);

	for (i = 0, j = 0; i < count; i++) {
		if (j > 0 && sig->chunks[j - 1].hash == sig->chunks[i].hash)
			sig->chunks[j - 1].bytes += sig->chunks[i].bytes;
		else
			sig->chunks[j++] = sig->chunks[i];
	}

	sig->count = j;
	*out = sig;
	return 0;
}

static bool gitsim_regular_file(const git_diff_file *file)
{
	return GIT_MODE_TYPE(file->mode) == GIT_MODE_TYPE(GIT_FILEMODE_BLOB);
}

static int gitsim_buffer_signature(
	void **out,
	const git_diff_file *file,
	const char *buf,
	size_t len,
	void *payload)
{
	GIT_UNUSED(payload);

	*out = NULL;

	if (!gitsim_regular_file(file))
		return 0;

	return gitsim_sig_create((gitsim_sig **)out, buf, len);
}

static int gitsim_file_signature(
	void **out,
	const git_diff_file *file,
	const char *path,
	void *payload)
{
	git_str buf = GIT_STR_INIT;
	int error;

	GIT_UNUSED(payload);

	*out = NULL;

	if (!gitsim_regular_file(file))
		return 0;

	if ((error = git_futils_readbuffer(&buf, path)) < 0)
		return error;

	error = gitsim_sig_create((gitsim_sig **)out, buf.ptr, buf.size);
	git_str_dispose(&buf);
	return error;
}

static void gitsim_free_signature(void *sig, void *payload)
{
	GIT_UNUSED(payload);
	git__free(sig);
}

static int gitsim_similarity(int *score, void *a_, void *b_, void *payload)
{
	const gitsim_sig *a = a_, *b = b_;
	size_t i = 0, j = 0, max_size;
	uint64_t shared = 0;

	GIT_UNUSED(payload);

	/* Bytes in the chunks both have: as often as the one with fewer. */
	while (i < a->count && j < b->count) {
		if (a->chunks[i].hash < b->chunks[j].hash) {
			i++;
		} else if (a->chunks[i].hash > b->chunks[j].hash) {
			j++;
		} else {
			shared += min(a->chunks[i].bytes, b->chunks[j].bytes);
			i++;
			j++;
		}
	}

	max_size = max(a->size, b->size);

	*score = max_size ? (int)(shared * GITSIM_MAX_SCORE / max_size /
		(GITSIM_MAX_SCORE / 100)) : 0;
	return 0;
}

void git_diff__gitsim_metric(git_diff_similarity_metric *metric)
{
	metric->file_signature = gitsim_file_signature;
	metric->buffer_signature = gitsim_buffer_signature;
	metric->free_signature = gitsim_free_signature;
	metric->similarity = gitsim_similarity;
	metric->payload = NULL;
}
