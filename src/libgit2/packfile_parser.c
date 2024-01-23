/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "packfile_parser.h"

#include "oid.h"
#include "pack.h"
#include "repository.h"

#include "git2_util.h"

#define INFLATE_CHUNK_SIZE (1024 * 64)

typedef enum {
	STATE_HEADER = 0,
	STATE_OBJECT_HEADER_START,
	STATE_OBJECT_HEADER,
	STATE_OBJECT_DATA_START,
	STATE_OBJECT_DATA,
	STATE_DELTA_HEADER,
	STATE_DELTA_DATA_START,
	STATE_DELTA_DATA,
	STATE_TRAILER,
	STATE_COMPLETE,
	STATE_FAILED
} parser_state;

struct git_packfile_parser {
	git_oid_t oid_type;
	git_packfile_parser_options opts;

	parser_state state;
	git_object_size_t position;

	git_zstream zstream;

	/* Parsing structure for the header */
	struct git_pack_header header;
	size_t header_len;

	/* Parsing structures for the current entry */
	size_t current_idx;
	git_object_size_t current_position;

	git_object_t current_type;
	git_object_size_t current_size;
	git_object_size_t current_inflated_size;
	git_object_size_t current_offset;
	git_object_size_t current_compressed_size;
	uint32_t current_compressed_crc;
	git_oid current_base;
	size_t current_base_len;
	size_t current_bits;
	git_hash_ctx current_hash;

	/* Parsing structure for the trailer */
	unsigned char trailer[GIT_HASH_MAX_SIZE];
	size_t trailer_len;

	git_hash_ctx packfile_hash;

	unsigned char inflated[INFLATE_CHUNK_SIZE];
};

int git_packfile_parser_new(
	git_packfile_parser **out,
	git_oid_t oid_type,
	git_packfile_parser_options *opts)
{
	git_packfile_parser *parser;
	git_hash_algorithm_t checksum_type = git_oid_algorithm(oid_type);

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(opts);

	parser = git__calloc(1, sizeof(git_packfile_parser));
	GIT_ERROR_CHECK_ALLOC(parser);

	memcpy(&parser->opts, opts, sizeof(git_packfile_parser_options));

	parser->oid_type = oid_type;

	if (git_zstream_init(&parser->zstream, GIT_ZSTREAM_INFLATE) < 0 ||
	    git_hash_ctx_init(&parser->current_hash, checksum_type) < 0 ||
	    git_hash_ctx_init(&parser->packfile_hash, checksum_type) < 0) {
		git_packfile_parser_free(parser);
		return -1;
	}

	*out = parser;
	return 0;
}

static int parse_header(
	size_t *out,
	git_packfile_parser *parser,
	const void *_data,
	size_t len)
{
	const unsigned char *data = (unsigned char *)_data;
	size_t chunk_len = min(len, (sizeof(struct git_pack_header) - parser->header_len));
	size_t orig_len = len;
	unsigned char *header = (unsigned char *)&parser->header;

	memcpy(header + parser->header_len, data, chunk_len);

	data += chunk_len;
	len -= chunk_len;
	parser->header_len += chunk_len;

	if (parser->header_len == sizeof(struct git_pack_header)) {
		parser->header.hdr_signature = ntohl(parser->header.hdr_signature);
		parser->header.hdr_version = ntohl(parser->header.hdr_version);
		parser->header.hdr_entries = ntohl(parser->header.hdr_entries);

		if (parser->header.hdr_signature != PACK_SIGNATURE) {
			git_error_set(GIT_ERROR_INDEXER, "invalid packfile signature");
			return -1;
		}

		if (parser->header.hdr_version != 2) {
			git_error_set(GIT_ERROR_INDEXER, "unsupported packfile version %u", parser->header.hdr_version);
			return -1;
		}

		if (parser->opts.packfile_header) {
			int error = parser->opts.packfile_header(parser->header.hdr_version,
				parser->header.hdr_entries,
				parser->opts.callback_data);

			if (error != 0)
				return error;
		}

		parser->state = parser->header.hdr_entries > 0 ?
			STATE_OBJECT_HEADER_START :
			STATE_TRAILER;
	}

	*out = (orig_len - len);
	return 0;
}

#define is_object(type) \
	((type) == GIT_OBJECT_COMMIT || (type) == GIT_OBJECT_TREE || \
	 (type) == GIT_OBJECT_BLOB || (type) == GIT_OBJECT_TAG)

static int start_object(git_packfile_parser *parser)
{
	char header[GIT_OBJECT_HEADER_MAX_LEN];
	size_t header_len;
	int error;

	if (!parser->opts.skip_object_ids &&
	    (git_hash_init(&parser->current_hash) < 0 ||
	     git_odb__format_object_header(&header_len, header,
			sizeof(header), parser->current_size,
			parser->current_type) < 0 ||
	     git_hash_update(&parser->current_hash, header, header_len) < 0))
		return -1;

	if (parser->opts.object_start &&
	    (error = parser->opts.object_start(
			parser->current_position,
			(uint16_t)parser->current_compressed_size,
			parser->current_type,
			parser->current_size,
			parser->opts.callback_data)) != 0)
		return error;

	parser->state = STATE_OBJECT_DATA_START;
	return 0;
}

static int start_delta(git_packfile_parser *parser)
{
	bool is_ref = (parser->current_type == GIT_PACKFILE_REF_DELTA);
	int error;

	if (parser->opts.delta_start &&
	    (error = parser->opts.delta_start(
			parser->current_position,
			parser->current_type,
			(uint16_t)parser->current_compressed_size,
			parser->current_size,
			is_ref ? &parser->current_base : NULL,
			is_ref ? 0 : parser->current_offset,
			parser->opts.callback_data)) != 0)
		return error;

	parser->state = STATE_DELTA_DATA_START;
	return 0;
}

static int parse_object_header(
	size_t *out,
	git_packfile_parser *parser,
	const void *_data,
	size_t len)
{
	const unsigned char *data = (unsigned char *)_data;
	size_t orig_len = len;
	git_object_size_t size_bits;
	unsigned char c;
	int error;

	while (len && parser->state < STATE_OBJECT_DATA_START) {
		c = *data;

		if (parser->state == STATE_OBJECT_HEADER_START) {
			parser->state = STATE_OBJECT_HEADER;
			parser->current_position = parser->position + (orig_len - len);
			parser->current_type = (c >> 4) & 0x07;
			parser->current_size = c & 0x0f;
			parser->current_inflated_size = 0;
			parser->current_compressed_size = 1;
			parser->current_compressed_crc = crc32(0L, Z_NULL, 0);
			parser->current_bits = 4;

			if (!is_object(parser->current_type) &&
			    !git_packfile__is_delta(parser->current_type)) {
				git_error_set(GIT_ERROR_INDEXER,
					"invalid object type %d in packfile",
					(int)parser->current_type);
				return -1;
			}
		} else {
			size_bits = c & 0x7f;

			if (parser->current_bits >= 63 ||
			    size_bits > ((git_object_size_t)INT64_MAX >> parser->current_bits)) {
				git_error_set(GIT_ERROR_INDEXER, "object size is too large");
				return -1;
			}

			parser->current_size += size_bits << parser->current_bits;
			parser->current_compressed_size++;
			parser->current_bits += 7;
		}

		parser->current_compressed_crc =
			crc32(parser->current_compressed_crc, data, 1);

		data++;
		len--;

		if ((c & 0x80) != 0)
			continue;

		if (git_packfile__is_delta(parser->current_type)) {
			parser->current_offset = 0;
			git_oid_clear(&parser->current_base, parser->oid_type);
			parser->current_base_len = 0;
			parser->current_bits = 0;

			parser->state = STATE_DELTA_HEADER;
		} else if ((error = start_object(parser)) != 0) {
			return error;
		}

		break;
	}

	*out = (orig_len - len);
	return 0;
}

GIT_INLINE(uint32_t) crc32_buffer(
	uint32_t crc,
	const unsigned char *data,
	size_t len)
{
	uInt chunk_len;

	while (len > 0) {
		chunk_len = (uInt)min(len, INT_MAX);
		crc = (uint32_t)crc32(crc, data, chunk_len);

		data += chunk_len;
		len -= chunk_len;
	}

	return crc;
}

/* Inflate as much as the given data allows, passing it to the callback. */
static int parse_data(
	size_t *out,
	git_packfile_parser *parser,
	const void *data,
	size_t len,
	bool hash,
	int (*data_cb)(void *, size_t, void *))
{
	size_t inflated_len, start_len, consumed;
	int error;

	if (git_zstream_set_input(&parser->zstream, data, len) < 0)
		return -1;

	do {
		start_len = parser->zstream.in_len;
		inflated_len = sizeof(parser->inflated);

		if (git_zstream_get_output_chunk(parser->inflated,
				&inflated_len, &parser->zstream) < 0)
			return -1;

		if (inflated_len > parser->current_size - parser->current_inflated_size) {
			git_error_set(GIT_ERROR_INDEXER, "object data is larger than expected");
			return -1;
		}

		parser->current_inflated_size += inflated_len;

		if (hash && git_hash_update(&parser->current_hash,
				parser->inflated, inflated_len) < 0)
			return -1;

		if (inflated_len && data_cb &&
		    (error = data_cb(parser->inflated, inflated_len,
				parser->opts.callback_data)) != 0)
			return error;
	} while (!git_zstream_eos(&parser->zstream) &&
	         (inflated_len > 0 || parser->zstream.in_len < start_len));

	if (!git_zstream_eos(&parser->zstream) && parser->zstream.in_len > 0) {
		git_error_set(GIT_ERROR_INDEXER, "could not inflate object data");
		return -1;
	}

	if (git_zstream_eos(&parser->zstream) &&
	    parser->current_inflated_size != parser->current_size) {
		git_error_set(GIT_ERROR_INDEXER, "object data is smaller than expected");
		return -1;
	}

	consumed = len - parser->zstream.in_len;

	parser->current_compressed_size += consumed;
	parser->current_compressed_crc = crc32_buffer(
		parser->current_compressed_crc, data, consumed);

	*out = consumed;
	return 0;
}

GIT_INLINE(void) finish_entry(git_packfile_parser *parser)
{
	parser->state = (++parser->current_idx < parser->header.hdr_entries) ?
		STATE_OBJECT_HEADER_START :
		STATE_TRAILER;
}

static int parse_object_data(
	size_t *out,
	git_packfile_parser *parser,
	const void *data,
	size_t len)
{
	bool hash = !parser->opts.skip_object_ids;
	git_oid oid;
	int error;

	if (parser->state == STATE_OBJECT_DATA_START) {
		git_zstream_reset(&parser->zstream);
		parser->state = STATE_OBJECT_DATA;
	}

	if ((error = parse_data(out, parser, data, len,
			hash, parser->opts.object_data)) != 0)
		return error;

	if (!git_zstream_eos(&parser->zstream))
		return 0;

	if (hash) {
		git_oid_clear(&oid, parser->oid_type);

		if (git_hash_final(oid.id, &parser->current_hash) < 0)
			return -1;
	}

	if (parser->opts.object_complete &&
	    (error = parser->opts.object_complete(
			parser->current_compressed_size,
			parser->current_compressed_crc,
			hash ? &oid : NULL,
			parser->opts.callback_data)) != 0)
		return error;

	finish_entry(parser);
	return 0;
}

static int parse_delta_header(
	size_t *out,
	git_packfile_parser *parser,
	const void *_data,
	size_t len)
{
	const unsigned char *data = (unsigned char *)_data;
	size_t hash_len = git_oid_size(parser->oid_type), consumed = 0;
	bool complete = false;
	unsigned char c;
	int error;

	if (parser->current_type == GIT_PACKFILE_REF_DELTA) {
		consumed = min(hash_len - parser->current_base_len, len);

		memcpy(parser->current_base.id + parser->current_base_len,
			data, consumed);

		parser->current_base_len += consumed;
		complete = (parser->current_base_len == hash_len);
	} else {
		while (consumed < len && !complete) {
			c = data[consumed++];

			if (parser->current_bits >= 63 ||
			    parser->current_offset >= ((git_object_size_t)INT64_MAX >> 7)) {
				git_error_set(GIT_ERROR_INDEXER, "delta offset is too large");
				return -1;
			}

			if (parser->current_bits > 0)
				parser->current_offset = (parser->current_offset + 1) << 7;

			parser->current_offset |= (c & 0x7f);
			parser->current_bits += 7;

			complete = ((c & 0x80) == 0);
		}
	}

	parser->current_compressed_size += consumed;
	parser->current_compressed_crc = crc32(
		parser->current_compressed_crc, data, (uInt)consumed);

	if (complete && (error = start_delta(parser)) != 0)
		return error;

	*out = consumed;
	return 0;
}

static int parse_delta_data(
	size_t *out,
	git_packfile_parser *parser,
	const void *data,
	size_t len)
{
	int error;

	if (parser->state == STATE_DELTA_DATA_START) {
		git_zstream_reset(&parser->zstream);
		parser->state = STATE_DELTA_DATA;
	}

	if ((error = parse_data(out, parser, data, len,
			false, parser->opts.delta_data)) != 0)
		return error;

	if (!git_zstream_eos(&parser->zstream))
		return 0;

	if (parser->opts.delta_complete &&
	    (error = parser->opts.delta_complete(
			parser->current_compressed_size,
			parser->current_compressed_crc,
			parser->opts.callback_data)) != 0)
		return error;

	finish_entry(parser);
	return 0;
}

static int parse_trailer(
	size_t *out,
	git_packfile_parser *parser,
	const void *data,
	size_t len)
{
	git_hash_algorithm_t hash_alg = git_oid_algorithm(parser->oid_type);
	size_t hash_len = git_hash_size(hash_alg);
	size_t chunk_len = min(hash_len - parser->trailer_len, len);
	size_t orig_len = len;

	memcpy(parser->trailer + parser->trailer_len, data, chunk_len);
	parser->trailer_len += chunk_len;

	len -= chunk_len;

	if (parser->trailer_len == hash_len) {
		unsigned char trailer[GIT_HASH_MAX_SIZE];

		if (git_hash_final(trailer, &parser->packfile_hash) < 0)
			return -1;

		if (memcmp(trailer, parser->trailer, parser->trailer_len) != 0) {
			git_error_set(GIT_ERROR_INDEXER, "incorrect packfile checksum");
			return -1;
		}

		if (parser->opts.packfile_complete) {
			int error = parser->opts.packfile_complete(
				trailer,
				hash_len,
				parser->opts.callback_data);

			if (error != 0)
				return error;
		}

		parser->state = STATE_COMPLETE;
	}

	*out = (orig_len - len);
	return 0;
}

int git_packfile_parser_parse(
	git_packfile_parser *parser,
	const void *_data,
	size_t len)
{
	const unsigned char *data = (unsigned char *)_data;

	GIT_ASSERT_ARG(parser);
	GIT_ASSERT_ARG(!len || data);

	while (len) {
		parser_state start_state = parser->state;
		size_t consumed = 0;
		int error = 0;

		switch (parser->state) {
		case STATE_HEADER:
			error = parse_header(&consumed, parser, data, len);
			break;
		case STATE_OBJECT_HEADER_START:
		case STATE_OBJECT_HEADER:
			error = parse_object_header(&consumed, parser, data, len);
			break;
		case STATE_DELTA_HEADER:
			error = parse_delta_header(&consumed, parser, data, len);
			break;
		case STATE_OBJECT_DATA_START:
		case STATE_OBJECT_DATA:
			error = parse_object_data(&consumed, parser, data, len);
			break;
		case STATE_DELTA_DATA_START:
		case STATE_DELTA_DATA:
			error = parse_delta_data(&consumed, parser, data, len);
			break;
		case STATE_TRAILER:
			error = parse_trailer(&consumed, parser, data, len);
			break;
		case STATE_COMPLETE:
			git_error_set(GIT_ERROR_INDEXER, "packfile data after completion");
			error = -1;
			break;
		default:
			git_error_set(GIT_ERROR_INDEXER, "packfile could not be parsed");
			return -1;
		}

		if (error == 0 && start_state < STATE_TRAILER)
			error = git_hash_update(&parser->packfile_hash, data, consumed);

		if (error != 0) {
			parser->state = STATE_FAILED;
			return error;
		}

		parser->position += consumed;
		data += consumed;
		len -= consumed;
	}

	return 0;
}

bool git_packfile_parser_complete(git_packfile_parser *parser)
{
	return (parser->state == STATE_COMPLETE);
}

void git_packfile_parser_free(git_packfile_parser *parser)
{
	if (!parser)
		return;

	git_hash_ctx_cleanup(&parser->current_hash);
	git_hash_ctx_cleanup(&parser->packfile_hash);
	git_zstream_free(&parser->zstream);
	git__free(parser);
}
