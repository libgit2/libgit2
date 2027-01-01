/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_packfile_parser_h__
#define INCLUDE_packfile_parser_h__

#include "oid.h"
#include "pack.h"
#include "repository.h"

#include "git2_util.h"

#include <zlib.h>

typedef struct git_packfile_parser git_packfile_parser;

typedef struct {
	/* Callbacks */

	/* Called when the parser has read the packfile's header */
	int (*packfile_header)(uint32_t version, uint32_t entries, void *data);

	/*
	 * The object callbacks are called at the start of each object,
	 * for each chunk of data, and when the object is complete.
	 */
	int (*object_start)(
		git_object_size_t offset,
		uint16_t header_size,
		git_object_t type,
		git_object_size_t size,
		void *data);
	int (*object_data)(void *object_data, size_t len, void *data);
	int (*object_complete)(
		git_object_size_t compressed_size,
		uint32_t compressed_crc,
		git_oid *oid,
		void *data);

	/*
	 * The delta callbacks are called at the start of each ofs or ref
	 * delta, with each byte of data, and when the delta is complete.
	 */
	int (*delta_start)(
		git_object_size_t offset,
		git_object_t type,
		uint16_t header_size,
		git_object_size_t size,
		git_oid *delta_ref,
		git_object_size_t delta_offset,
		void *data);
	int (*delta_data)(void *delta_data, size_t len, void *data);
	int (*delta_complete)(
		git_object_size_t compressed_size,
		uint32_t compressed_crc,
		void *data);

	/*
	 * Called with the compressed contents of each object or delta, exactly
	 * as they are in the packfile, excluding the entry's header. This is
	 * called between the start and complete callbacks. An entry may be
	 * split across several calls.
	 */
	int (*entry_data)(const void *raw_data, size_t len, void *data);

	/* Called when the packfile is completely parsed. */
	int (*packfile_complete)(
		const unsigned char *checksum,
		size_t checksum_len,
		void *data);

	/*
	 * If set, the parser will not calculate the IDs of the (non-delta)
	 * objects, and `object_complete` is given a `NULL` ID. This is
	 * useful for callers that can calculate the IDs in parallel.
	 */
	unsigned int skip_object_ids : 1;

	/*
	 * Callback data will be passed as the `data` argument to
	 * callbacks.
	 */
	void *callback_data;
} git_packfile_parser_options;

/**
 * Sets up the packfile parser. Users should set the callbacks that they
 * are interested in.
 */
int git_packfile_parser_new(
	git_packfile_parser **out,
	git_oid_t oid_type,
	git_packfile_parser_options *opts);

/**
 * Parse the given chunk of data. As this function parses the given data,
 * it will invoke the appropriate callbacks.
 */
int git_packfile_parser_parse(
	git_packfile_parser *parser,
	const void *data,
	size_t len);

/* Returns true if the parsing is complete. */
bool git_packfile_parser_complete(git_packfile_parser *parser);

/* Disposes the parser. */
void git_packfile_parser_free(git_packfile_parser *parser);

#endif
