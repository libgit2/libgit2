/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "indexer.h"

#include "array.h"
#include "checksum.h"
#include "commit.h"
#include "filebuf.h"
#include "futils.h"
#include "hashmap_oid.h"
#include "object.h"
#include "odb.h"
#include "pack.h"
#include "packfile_parser.h"
#include "packfile_resolver.h"
#include "pool.h"
#include "repository.h"
#include "tag.h"
#include "tree.h"
#include "zstream.h"

#include "git2_util.h"

#include "git2/indexer.h"

#define READ_CHUNK_SIZE (1024 * 64)

#define UINT31_MAX (0x7FFFFFFF)

size_t git_indexer__max_objects = UINT32_MAX;
size_t git_indexer__max_object_size = UINT31_MAX;
bool git_indexer__background = true;

GIT_HASHSET_SETUP(git_indexer_oidset, const git_oid *, git_hashmap_oid_hashcode, git_oid_equal);

/*
 * The IDs that are referenced by the objects in the packfile. Each thread
 * has its own, so that they don't need to coordinate.
 */
struct referenced_ids {
	git_indexer_oidset ids;
	git_pool pool;
};

/* Sortable position in the index; the prefix avoids most ID comparisons. */
struct index_entry {
	uint32_t prefix;
	uint32_t entry_idx;
};

struct git_indexer {
	git_odb *odb;
	git_oid_t oid_type;

	unsigned int do_fsync : 1,
	             do_verify : 1,
	             no_background_start : 1,
	             has_thin_entries : 1,
	             committed : 1;
	unsigned int mode;

	git_indexer_progress_cb progress_cb;
	void *payload;

	git_str base_path;
	git_str packfile_path;

	int packfile_fd;
	git_object_size_t packfile_size;

	git_packfile_parser *parser;

	unsigned int threads;
	size_t memory_limit;
	size_t stream_delay;
	git_packfile_resolver *resolver;

	uint32_t version;
	uint32_t entries;

	/* Current object or delta being parsed */
	git_packfile_entry current_entry;
	git_oid current_base_id;
	git_object_size_t current_base_position;

	/* Referenced IDs for each of the resolver's threads */
	struct referenced_ids *referenced;
	size_t referenced_len;

	/* The entries, ordered by ID */
	struct index_entry *index;
	size_t index_len;

	/* The packfile's trailer; and formatted into returnable objects. */
	unsigned char trailer[GIT_HASH_MAX_SIZE];
	git_oid trailer_oid;
	char trailer_name[(GIT_HASH_MAX_SIZE * 2) + 1];

	git_indexer_progress progress;
};

int git_indexer_options_init(
	git_indexer_options *opts,
	unsigned int version)
{
	GIT_INIT_STRUCTURE_FROM_TEMPLATE(opts,
		version, git_indexer_options, GIT_INDEXER_OPTIONS_INIT);

	return 0;
}

#ifndef GIT_DEPRECATE_HARD
int git_indexer_init_options(git_indexer_options *opts, unsigned int version)
{
	return git_indexer_options_init(opts, version);
}
#endif

static int do_progress_cb(git_indexer *indexer)
{
	if (!indexer->progress_cb)
		return 0;

	return git_error_set_after_callback_function(
		indexer->progress_cb(&indexer->progress, indexer->payload),
		"indexer progress");
}

/* Connectivity checks */

static int add_referenced_id(
	struct referenced_ids *referenced,
	const git_oid *id)
{
	git_oid *dup;

	if (git_indexer_oidset_contains(&referenced->ids, id))
		return 0;

	dup = git_pool_malloc(&referenced->pool, 1);
	GIT_ERROR_CHECK_ALLOC(dup);

	git_oid_cpy(dup, id);
	return git_indexer_oidset_add(&referenced->ids, dup);
}

static int add_references(
	struct referenced_ids *referenced,
	git_indexer *indexer,
	const git_packfile_entry *entry,
	const void *data,
	size_t len)
{
	git_object *object = NULL;
	git_tree *tree;
	git_tree_entry *tree_entry;
	git_commit *commit;
	git_oid *parent_id;
	size_t i;
	int error = -1;

	if (git_object__from_raw_with_id(&object, &entry->id, data, len,
			(git_object_t)entry->resolved_type, indexer->oid_type) < 0)
		return -1;

	switch (entry->resolved_type) {
	case GIT_OBJECT_TREE:
		tree = (git_tree *)object;

		git_array_foreach(tree->entries, i, tree_entry) {
			/* Submodules are not expected to exist */
			if (git_tree_entry_type(tree_entry) == GIT_OBJECT_COMMIT)
				continue;

			if (add_referenced_id(referenced, &tree_entry->oid) < 0)
				goto done;
		}

		break;

	case GIT_OBJECT_COMMIT:
		commit = (git_commit *)object;

		git_array_foreach(commit->parent_ids, i, parent_id) {
			if (add_referenced_id(referenced, parent_id) < 0)
				goto done;
		}

		if (add_referenced_id(referenced, &commit->tree_id) < 0)
			goto done;

		break;

	case GIT_OBJECT_TAG:
		if (add_referenced_id(referenced, &((git_tag *)object)->target) < 0)
			goto done;

		break;

	default:
		break;
	}

	error = 0;

done:
	git_object_free(object);
	return error;
}

static void referenced_ids_dispose(struct referenced_ids *referenced)
{
	git_indexer_oidset_dispose(&referenced->ids);
	git_pool_clear(&referenced->pool);
}

static int referenced_ids_init(struct referenced_ids *referenced)
{
	return git_pool_init(&referenced->pool, sizeof(git_oid));
}

/* Resolver callbacks */

/* This is called by many threads at once. */
static int read_entry(
	void *_buf,
	size_t len,
	const git_packfile_entry *entry,
	git_object_size_t offset,
	size_t worker_idx,
	void *idx)
{
	git_indexer *indexer = (git_indexer *)idx;
	git_object_size_t position = entry->position + entry->header_size + offset;
	unsigned char *buf = _buf;
	ssize_t read_len;

	GIT_UNUSED(worker_idx);

	while (len > 0) {
		HANDLE_EINTR(read_len, p_pread(indexer->packfile_fd,
			buf, len, (off64_t)position));

		if (read_len <= 0) {
			git_error_set(GIT_ERROR_OS, "could not read packfile");
			return -1;
		}

		buf += read_len;
		len -= read_len;
		position += read_len;
	}

	return 0;
}

/* This is called by many threads at once. */
static int object_resolved(
	const git_packfile_entry *entry,
	const void *data,
	size_t len,
	size_t worker_idx,
	void *idx)
{
	git_indexer *indexer = (git_indexer *)idx;

	if (entry->resolved_type == GIT_OBJECT_BLOB)
		return 0;

	return add_references(&indexer->referenced[worker_idx],
		indexer, entry, data, len);
}

static void update_progress(git_indexer *indexer, size_t objects, size_t deltas)
{
	/* Don't include the objects that we added to fix a thin pack. */
	objects -= min(objects, indexer->progress.local_objects);

	indexer->progress.indexed_objects = (unsigned int)objects;
	indexer->progress.indexed_deltas = (unsigned int)deltas;
}

static int resolver_progress(size_t objects, size_t deltas, void *idx)
{
	git_indexer *indexer = (git_indexer *)idx;

	update_progress(indexer, objects, deltas);
	return do_progress_cb(indexer);
}

/* Parser callbacks */

static int parse_packfile_header(
	uint32_t version,
	uint32_t entries,
	void *idx)
{
	git_indexer *indexer = (git_indexer *)idx;
	git_packfile_resolver_options resolver_opts = {0};
	size_t referenced_len, i;

	if (entries > git_indexer__max_objects) {
		git_error_set(GIT_ERROR_INDEXER, "too many objects");
		return -1;
	}

	resolver_opts.threads = indexer->threads;
	resolver_opts.memory_limit = indexer->memory_limit;
	resolver_opts.stream_delay = indexer->stream_delay;
	resolver_opts.no_background_start = indexer->no_background_start;
	resolver_opts.read_entry = read_entry;
	resolver_opts.entries = entries;
	resolver_opts.object_resolved = indexer->do_verify ? object_resolved : NULL;
	resolver_opts.progress = resolver_progress;
	resolver_opts.callback_data = indexer;

	if (git_packfile_resolver_new(&indexer->resolver,
			indexer->oid_type, &resolver_opts) < 0)
		return -1;

	if (indexer->do_verify) {
		referenced_len = git_packfile_resolver_threads(indexer->resolver);
		indexer->referenced = git__calloc(referenced_len,
			sizeof(struct referenced_ids));
		GIT_ERROR_CHECK_ALLOC(indexer->referenced);

		indexer->referenced_len = referenced_len;

		for (i = 0; i < indexer->referenced_len; i++) {
			if (referenced_ids_init(&indexer->referenced[i]) < 0)
				return -1;
		}
	}

	indexer->version = version;
	indexer->entries = entries;
	indexer->progress.total_objects = entries;

	return do_progress_cb(indexer);
}

static int start_entry(
	git_indexer *indexer,
	git_object_size_t position,
	uint16_t header_size,
	git_object_t type,
	git_object_size_t size)
{
	if (size > git_indexer__max_object_size) {
		git_error_set(GIT_ERROR_INDEXER, "object too large");
		return -1;
	}

	memset(&indexer->current_entry, 0, sizeof(git_packfile_entry));

	indexer->current_entry.position = position;
	indexer->current_entry.header_size = (uint8_t)header_size;
	indexer->current_entry.type = (uint8_t)type;
	indexer->current_entry.size = size;

	return 0;
}

static int complete_entry(
	git_indexer *indexer,
	git_object_size_t compressed_size,
	uint32_t crc32)
{
	int error;

	indexer->current_entry.compressed_size = compressed_size;
	indexer->current_entry.crc32 = crc32;

	if ((error = git_packfile_resolver_add(indexer->resolver,
			&indexer->current_entry,
			&indexer->current_base_id,
			indexer->current_base_position)) != 0)
		return error;

	indexer->progress.received_objects++;

	/* We may be resolving in the background. */
	update_progress(indexer,
		git_packfile_resolver_resolved(indexer->resolver),
		git_packfile_resolver_resolved_deltas(indexer->resolver));

	return do_progress_cb(indexer);
}

static int parse_object_start(
	git_object_size_t position,
	uint16_t header_size,
	git_object_t type,
	git_object_size_t size,
	void *idx)
{
	return start_entry((git_indexer *)idx, position, header_size, type, size);
}

static int parse_object_complete(
	git_object_size_t compressed_size,
	uint32_t compressed_crc,
	git_oid *oid,
	void *idx)
{
	GIT_UNUSED(oid);

	return complete_entry((git_indexer *)idx, compressed_size, compressed_crc);
}

static int parse_delta_start(
	git_object_size_t position,
	git_object_t type,
	uint16_t header_size,
	git_object_size_t size,
	git_oid *delta_ref,
	git_object_size_t delta_offset,
	void *idx)
{
	git_indexer *indexer = (git_indexer *)idx;

	if (start_entry(indexer, position, header_size, type, size) < 0)
		return -1;

	if (type == GIT_PACKFILE_REF_DELTA) {
		git_oid_cpy(&indexer->current_base_id, delta_ref);
	} else {
		if (!delta_offset || delta_offset > position) {
			git_error_set(GIT_ERROR_INDEXER, "invalid delta offset");
			return -1;
		}

		indexer->current_base_position = position - delta_offset;
	}

	return 0;
}

static int parse_delta_complete(
	git_object_size_t compressed_size,
	uint32_t compressed_crc,
	void *idx)
{
	git_indexer *indexer = (git_indexer *)idx;

	indexer->progress.total_deltas++;

	return complete_entry(indexer, compressed_size, compressed_crc);
}

static int parse_packfile_complete(
	const unsigned char *checksum,
	size_t checksum_len,
	void *idx)
{
	git_indexer *indexer = (git_indexer *)idx;

	GIT_ASSERT(checksum_len == git_oid_size(indexer->oid_type));

	memcpy(indexer->trailer, checksum, checksum_len);

	return 0;
}

int git_indexer_new(
	git_indexer **out,
	const char *path,
	git_indexer_options *in_opts)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_packfile_parser_options parser_opts = {0};
	git_indexer *indexer;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(path);

	if (in_opts)
		memcpy(&opts, in_opts, sizeof(opts));

	if (opts.oid_type)
		GIT_ASSERT_ARG(git_oid_type_is_valid(opts.oid_type));

	indexer = git__calloc(1, sizeof(git_indexer));
	GIT_ERROR_CHECK_ALLOC(indexer);

	indexer->oid_type = opts.oid_type ? opts.oid_type : GIT_OID_DEFAULT;
	indexer->odb = opts.odb;
	indexer->progress_cb = opts.progress_cb;
	indexer->payload =
#ifndef GIT_DEPRECATE_HARD
		opts.progress_cb_payload ? opts.progress_cb_payload :
#endif
		opts.payload;
	indexer->mode = opts.mode ? opts.mode : GIT_PACK_FILE_MODE;
	indexer->do_verify = opts.verify;
	indexer->do_fsync = !!git_repository__fsync_gitdir;
	indexer->no_background_start = !git_indexer__background;
	indexer->packfile_fd = -1;

	git_str_init(&indexer->base_path, 0);
	git_str_init(&indexer->packfile_path, 0);

	parser_opts.packfile_header = parse_packfile_header;
	parser_opts.object_start = parse_object_start;
	parser_opts.object_complete = parse_object_complete;
	parser_opts.delta_start = parse_delta_start;
	parser_opts.delta_complete = parse_delta_complete;
	parser_opts.packfile_complete = parse_packfile_complete;
	parser_opts.skip_object_ids = 1;
	parser_opts.callback_data = indexer;

	if (git_packfile_parser_new(&indexer->parser, indexer->oid_type, &parser_opts) < 0 ||
	    git_str_joinpath(&indexer->base_path, path, "pack") < 0 ||
	    (indexer->packfile_fd = git_futils_mktmp(&indexer->packfile_path,
			indexer->base_path.ptr, indexer->mode)) < 0) {
		git_indexer_free(indexer);
		return -1;
	}

	*out = indexer;
	return 0;
}

void git_indexer__set_fsync(git_indexer *indexer, int do_fsync)
{
	indexer->do_fsync = !!do_fsync;
}

void git_indexer__set_limits(
	git_indexer *indexer,
	unsigned int threads,
	size_t memory_limit,
	size_t stream_delay)
{
	indexer->threads = threads;
	indexer->memory_limit = memory_limit;
	indexer->stream_delay = stream_delay;
}

const char *git_indexer_name(const git_indexer *indexer)
{
	return indexer->trailer_name;
}

#ifndef GIT_DEPRECATE_HARD
const git_oid *git_indexer_hash(const git_indexer *indexer)
{
	return &indexer->trailer_oid;
}
#endif

static int write_at(
	git_indexer *indexer,
	const void *_data,
	size_t len,
	git_object_size_t position)
{
	const unsigned char *data = _data;
	ssize_t written;

	while (len > 0) {
		HANDLE_EINTR(written, p_pwrite(indexer->packfile_fd,
			data, min(len, INT_MAX), (off64_t)position));

		if (written <= 0) {
			git_error_set(GIT_ERROR_OS, "could not write packfile '%s'",
				indexer->packfile_path.ptr);
			return -1;
		}

		data += written;
		len -= written;
		position += written;
	}

	return 0;
}

static int append_data(git_indexer *indexer, const void *data, size_t len)
{
	if (write_at(indexer, data, len, indexer->packfile_size) < 0)
		return -1;

	indexer->packfile_size += len;
	return 0;
}

int git_indexer_append(
	git_indexer *indexer,
	const void *data,
	size_t len,
	git_indexer_progress *stats)
{
	int error;

	GIT_ASSERT_ARG(indexer && (!len || data));

	if (append_data(indexer, data, len) < 0)
		return -1;

	/*
	 * A transport may account for all the data that it receives, including
	 * any protocol overhead, in the stats that it gives us. Respect that,
	 * so that the number of bytes that we report doesn't go backward. It
	 * may already include data that we haven't been given yet, so compare
	 * it to the size of the packfile instead of adding to it.
	 */
	if (stats && stats->received_bytes > indexer->progress.received_bytes)
		indexer->progress.received_bytes = stats->received_bytes;

	if (indexer->packfile_size > indexer->progress.received_bytes)
		indexer->progress.received_bytes = (size_t)indexer->packfile_size;

	/* We won't be able to continue after an error, so stop any threads. */
	if ((error = git_packfile_parser_parse(indexer->parser, data, len)) != 0)
		git_packfile_resolver_stop(indexer->resolver);

	if (stats)
		memcpy(stats, &indexer->progress, sizeof(git_indexer_progress));

	return error;
}

/* Thin packs */

static int insert_thin_base(git_indexer *indexer, const git_oid *base_id)
{
	git_packfile_entry entry = {0};
	git_odb_object *base = NULL;
	unsigned char header[64];
	size_t header_len;
	git_str deflated = GIT_STR_INIT;
	uint32_t crc;
	int error;

	if ((error = git_odb_read(&base, indexer->odb, base_id)) < 0)
		return error;

	entry.position = indexer->packfile_size;
	entry.size = git_odb_object_size(base);
	entry.type = (uint8_t)git_odb_object_type(base);

	if ((error = git_packfile__object_header(&header_len, header,
			git_odb_object_size(base), git_odb_object_type(base))) < 0 ||
	    (error = git_zstream_deflatebuf(&deflated,
			git_odb_object_data(base), git_odb_object_size(base))) < 0 ||
	    (error = append_data(indexer, header, header_len)) < 0 ||
	    (error = append_data(indexer, deflated.ptr, deflated.size)) < 0)
		goto done;

	crc = git__crc32_update(0, header, header_len);
	crc = git__crc32_update(crc,
		(const unsigned char *)deflated.ptr, deflated.size);

	entry.header_size = (uint8_t)header_len;
	entry.compressed_size = header_len + deflated.size;
	entry.crc32 = crc;

	if ((error = git_packfile_resolver_add(indexer->resolver, &entry, NULL, 0)) < 0)
		goto done;

	indexer->progress.local_objects++;
	indexer->has_thin_entries = 1;

done:
	git_str_dispose(&deflated);
	git_odb_object_free(base);
	return error;
}

/* Update the header with the number of objects we added, and rehash. */
static int finalize_thin_pack(git_indexer *indexer)
{
	git_hash_algorithm_t hash_type = git_oid_algorithm(indexer->oid_type);
	struct git_pack_header header;
	git_hash_ctx hash_ctx;
	git_object_size_t position = 0;
	unsigned char *buf;
	ssize_t read_len;
	int error = -1;

	if (indexer->progress.local_objects > UINT32_MAX - indexer->entries) {
		git_error_set(GIT_ERROR_INDEXER, "too many objects");
		return -1;
	}

	header.hdr_signature = htonl(PACK_SIGNATURE);
	header.hdr_version = htonl(indexer->version);
	header.hdr_entries = htonl(indexer->entries + indexer->progress.local_objects);

	if (write_at(indexer, &header, sizeof(header), 0) < 0 ||
	    git_hash_ctx_init(&hash_ctx, hash_type) < 0)
		return -1;

	buf = git__malloc(READ_CHUNK_SIZE);
	GIT_ERROR_CHECK_ALLOC(buf);

	while (position < indexer->packfile_size) {
		HANDLE_EINTR(read_len, p_pread(indexer->packfile_fd, buf,
			(size_t)min(indexer->packfile_size - position, READ_CHUNK_SIZE),
			(off64_t)position));

		if (read_len <= 0) {
			git_error_set(GIT_ERROR_OS, "could not read packfile to rehash");
			goto done;
		}

		if (git_hash_update(&hash_ctx, buf, read_len) < 0)
			goto done;

		position += read_len;
	}

	if (git_hash_final(indexer->trailer, &hash_ctx) < 0)
		goto done;

	error = append_data(indexer, indexer->trailer, git_hash_size(hash_type));

done:
	git_hash_ctx_cleanup(&hash_ctx);
	git__free(buf);
	return error;
}

static int resolve_objects(git_indexer *indexer)
{
	size_t hash_len = git_oid_size(indexer->oid_type);
	const git_oid *base_id;
	size_t iter, added, missing;
	int error;

	/*
	 * Anything that we add will overwrite the trailer. We'll write a new
	 * one if we do.
	 */
	indexer->packfile_size -= hash_len;

	while (true) {
		if ((error = git_packfile_resolver_resolve(indexer->resolver)) != 0)
			return error;

		/*
		 * If there are deltas without bases, then this is a thin pack.
		 * A base that isn't in our object database may itself be a
		 * delta that we can resolve in the next iteration.
		 */
		for (iter = added = missing = 0;
		     git_packfile_resolver_next_missing(&base_id, &iter, indexer->resolver) == 0;
		     missing++) {
			if (!indexer->odb) {
				git_error_set(GIT_ERROR_INDEXER,
					"cannot fix a thin pack without an object database");
				return -1;
			}

			if ((error = insert_thin_base(indexer, base_id)) == 0)
				added++;
			else if (error != GIT_ENOTFOUND)
				return error;
		}

		if (!missing)
			break;

		if (!added) {
			git_error_set(GIT_ERROR_INDEXER,
				"packfile is missing %" PRIuZ " delta base%s",
				missing, missing != 1 ? "s" : "");
			return -1;
		}

		git_error_clear();
	}

	if (git_packfile_resolver_resolved(indexer->resolver) !=
			(size_t)indexer->entries + indexer->progress.local_objects) {
		git_error_set(GIT_ERROR_INDEXER, "packfile has unresolved deltas");
		return -1;
	}

	if (indexer->has_thin_entries)
		return finalize_thin_pack(indexer);

	indexer->packfile_size += hash_len;
	return 0;
}

/* Index */

GIT_INLINE(const git_oid *) entry_id(
	git_packfile_resolver *resolver,
	uint32_t entry_idx)
{
	return &git_packfile_resolver_entry(resolver, entry_idx)->id;
}

static int index_entry_cmp(const void *_a, const void *_b, void *payload)
{
	git_packfile_resolver *resolver = payload;
	const struct index_entry *a = _a, *b = _b;
	int cmp;

	if (a->prefix != b->prefix)
		return (a->prefix < b->prefix) ? -1 : 1;

	if ((cmp = git_oid__cmp(entry_id(resolver, a->entry_idx),
			entry_id(resolver, b->entry_idx))) != 0)
		return cmp;

	return (a->entry_idx < b->entry_idx) ? -1 : (a->entry_idx > b->entry_idx);
}

GIT_INLINE(uint32_t) index_prefix(const git_oid *id)
{
	uint32_t prefix;

	memcpy(&prefix, id->id, sizeof(uint32_t));
	return ntohl(prefix);
}

static int sort_index(git_indexer *indexer)
{
	git_packfile_resolver *resolver = indexer->resolver;
	struct index_entry *index;
	size_t entries_len = git_packfile_resolver_entrycount(resolver), i;

	index = git__mallocarray(max(entries_len, 1), sizeof(struct index_entry));
	GIT_ERROR_CHECK_ALLOC(index);

	indexer->index = index;
	indexer->index_len = entries_len;

	for (i = 0; i < entries_len; i++) {
		index[i].prefix = index_prefix(entry_id(resolver, (uint32_t)i));
		index[i].entry_idx = (uint32_t)i;
	}

	git__qsort_r(index, entries_len, sizeof(struct index_entry),
		index_entry_cmp, resolver);

	/*
	 * Packfiles should not have duplicates, but we may have added a base
	 * that turned out to be in the packfile as well.
	 */
	for (i = 1; i < entries_len; i++) {
		if (index[i].prefix == index[i - 1].prefix &&
		    index[i].entry_idx < indexer->entries &&
		    git_oid_equal(entry_id(resolver, index[i].entry_idx),
				entry_id(resolver, index[i - 1].entry_idx))) {
			git_error_set(GIT_ERROR_INDEXER,
				"duplicate object %s found in pack",
				git_oid_tostr_s(entry_id(resolver, index[i].entry_idx)));
			return -1;
		}
	}

	return 0;
}

static bool index_contains(git_indexer *indexer, const git_oid *id)
{
	uint32_t prefix = index_prefix(id);
	size_t start = 0, end = indexer->index_len, mid;

	while (start < end) {
		mid = start + (end - start) / 2;

		if (indexer->index[mid].prefix < prefix)
			start = mid + 1;
		else
			end = mid;
	}

	for (; start < indexer->index_len &&
	       indexer->index[start].prefix == prefix; start++) {
		if (git_oid_equal(entry_id(indexer->resolver,
				indexer->index[start].entry_idx), id))
			return true;
	}

	return false;
}

/*
 * We assume that the object database has the complete graph for each object
 * that it contains, so a missing object is only a problem if it's referenced
 * by a new object. This is uncommon, and requires loading the objects again.
 */
static int find_new_references(
	struct referenced_ids *new_references,
	git_indexer *indexer)
{
	const git_packfile_entry *entry;
	size_t entries_len, data_len, i;
	void *data;
	int error;

	entries_len = git_packfile_resolver_entrycount(indexer->resolver);

	for (i = 0; i < entries_len; i++) {
		entry = git_packfile_resolver_entry(indexer->resolver, i);

		if (entry->resolved_type == GIT_OBJECT_BLOB ||
		    git_odb_exists_ext(indexer->odb, &entry->id,
				GIT_ODB_LOOKUP_NO_REFRESH))
			continue;

		if (git_packfile_resolver_load(&data, &data_len,
				indexer->resolver, i) < 0)
			return -1;

		error = add_references(new_references, indexer,
			entry, data, data_len);
		git__free(data);

		if (error < 0)
			return error;
	}

	return 0;
}

static int check_connectivity(git_indexer *indexer)
{
	struct referenced_ids missing = {{0}}, new_references = {{0}};
	const git_oid *id;
	size_t missing_cnt, i;
	git_hashmap_iter_t iter;
	int error = -1;

	if (referenced_ids_init(&missing) < 0 ||
	    referenced_ids_init(&new_references) < 0)
		goto done;

	for (i = 0; i < indexer->referenced_len; i++) {
		iter = GIT_HASHMAP_ITER_INIT;

		while (git_indexer_oidset_iterate(&iter, &id, &indexer->referenced[i].ids) == 0) {
			if (index_contains(indexer, id) ||
			    git_indexer_oidset_contains(&missing.ids, id) ||
			    (indexer->odb && git_odb_exists(indexer->odb, id)))
				continue;

			if (add_referenced_id(&missing, id) < 0)
				goto done;
		}
	}

	missing_cnt = git_indexer_oidset_size(&missing.ids);

	if (missing_cnt > 0 && indexer->odb) {
		if (find_new_references(&new_references, indexer) < 0)
			goto done;

		iter = GIT_HASHMAP_ITER_INIT;

		while (git_indexer_oidset_iterate(&iter, &id, &missing.ids) == 0) {
			if (!git_indexer_oidset_contains(&new_references.ids, id))
				missing_cnt--;
		}
	}

	if (missing_cnt > 0) {
		git_error_set(GIT_ERROR_INDEXER,
			"packfile is missing %" PRIuZ " object%s",
			missing_cnt, missing_cnt != 1 ? "s" : "");
		goto done;
	}

	error = 0;

done:
	referenced_ids_dispose(&missing);
	referenced_ids_dispose(&new_references);
	return error;
}

static int write_index(git_filebuf *index_file, git_indexer *indexer)
{
	const git_packfile_entry *entry;
	struct git_pack_idx_header header;
	unsigned char checksum[GIT_HASH_MAX_SIZE];
	uint32_t fanout[256] = {0}, long_offsets = 0, value, long_value[2];
	size_t oid_size, i;

	oid_size = git_oid_size(indexer->oid_type);

	header.idx_signature = htonl(PACK_IDX_SIGNATURE);
	header.idx_version = htonl(2);

	if (git_filebuf_write(index_file, &header, sizeof(header)) < 0)
		return -1;

	/* Fanout table */
	for (i = 0; i < indexer->index_len; i++)
		fanout[indexer->index[i].prefix >> 24]++;

	for (i = 0; i < 256; i++) {
		if (i > 0)
			fanout[i] += fanout[i - 1];

		value = htonl(fanout[i]);

		if (git_filebuf_write(index_file, &value, sizeof(value)) < 0)
			return -1;
	}

	/* Object IDs */
	for (i = 0; i < indexer->index_len; i++) {
		entry = git_packfile_resolver_entry(indexer->resolver,
			indexer->index[i].entry_idx);

		if (git_filebuf_write(index_file, entry->id.id, oid_size) < 0)
			return -1;
	}

	/* CRC32s */
	for (i = 0; i < indexer->index_len; i++) {
		entry = git_packfile_resolver_entry(indexer->resolver,
			indexer->index[i].entry_idx);
		value = htonl(entry->crc32);

		if (git_filebuf_write(index_file, &value, sizeof(value)) < 0)
			return -1;
	}

	/* Small (31-bit) offsets, or a position in the table of long offsets */
	for (i = 0; i < indexer->index_len; i++) {
		entry = git_packfile_resolver_entry(indexer->resolver,
			indexer->index[i].entry_idx);

		if (entry->position > 0x7fffffff)
			value = htonl(0x80000000 | long_offsets++);
		else
			value = htonl((uint32_t)entry->position);

		if (git_filebuf_write(index_file, &value, sizeof(value)) < 0)
			return -1;
	}

	/* Long offsets */
	for (i = 0; long_offsets > 0 && i < indexer->index_len; i++) {
		entry = git_packfile_resolver_entry(indexer->resolver,
			indexer->index[i].entry_idx);

		if (entry->position <= 0x7fffffff)
			continue;

		long_value[0] = htonl((uint32_t)(entry->position >> 32));
		long_value[1] = htonl((uint32_t)(entry->position & 0xffffffff));

		if (git_filebuf_write(index_file, long_value, sizeof(long_value)) < 0)
			return -1;
	}

	if (git_filebuf_write(index_file, indexer->trailer, oid_size) < 0 ||
	    git_filebuf_hash(checksum, index_file) < 0 ||
	    git_filebuf_write(index_file, checksum, oid_size) < 0)
		return -1;

	return 0;
}

/* Write the index, and move it and the packfile to their final locations. */
static int commit_files(git_indexer *indexer)
{
	git_filebuf index_file = GIT_FILEBUF_INIT;
	git_str packfile_path = GIT_STR_INIT, index_path = GIT_STR_INIT;
	int flags, fd, error = -1;

	flags = git_filebuf_hash_flags(git_oid_algorithm(indexer->oid_type)) |
		(indexer->do_fsync ? GIT_FILEBUF_FSYNC : 0);

	if (git_str_printf(&packfile_path, "%s-%s.pack",
			indexer->base_path.ptr, indexer->trailer_name) < 0 ||
	    git_str_printf(&index_path, "%s-%s.idx",
			indexer->base_path.ptr, indexer->trailer_name) < 0 ||
	    git_filebuf_open(&index_file, index_path.ptr, flags, indexer->mode) < 0 ||
	    write_index(&index_file, indexer) < 0)
		goto done;

	if (indexer->do_fsync && p_fsync(indexer->packfile_fd) < 0) {
		git_error_set(GIT_ERROR_OS, "failed to fsync packfile");
		goto done;
	}

	/* We need to close the descriptor since Windows cannot rename open files */
	fd = indexer->packfile_fd;
	indexer->packfile_fd = -1;

	if (p_close(fd) < 0) {
		git_error_set(GIT_ERROR_OS, "failed to close packfile");
		goto done;
	}

	/*
	 * Move the packfile first; the packfile is discovered by its index, so
	 * the index should not exist without it. Committing the index will also
	 * fsync the directory that they're both in.
	 */
	if (p_rename(indexer->packfile_path.ptr, packfile_path.ptr) < 0) {
		git_error_set(GIT_ERROR_OS, "failed to rename packfile to '%s'",
			packfile_path.ptr);
		goto done;
	}

	indexer->committed = 1;

	error = git_filebuf_commit(&index_file);

done:
	git_filebuf_cleanup(&index_file);
	git_str_dispose(&packfile_path);
	git_str_dispose(&index_path);
	return error;
}

int git_indexer_commit(git_indexer *indexer, git_indexer_progress *stats)
{
	int error;

	GIT_ASSERT_ARG(indexer);
	GIT_ASSERT(!indexer->committed);

	if (!git_packfile_parser_complete(indexer->parser)) {
		git_error_set(GIT_ERROR_INDEXER, "incomplete packfile");
		error = -1;
		goto done;
	}

	if ((error = resolve_objects(indexer)) != 0 ||
	    (error = sort_index(indexer)) < 0)
		goto done;

	if (indexer->do_verify && (error = check_connectivity(indexer)) < 0)
		goto done;

	if ((error = git_oid_from_raw(&indexer->trailer_oid,
			indexer->trailer, indexer->oid_type)) < 0 ||
	    (error = git_hash_fmt(indexer->trailer_name,
			indexer->trailer, git_oid_size(indexer->oid_type))) < 0)
		goto done;

	error = commit_files(indexer);

done:
	if (stats)
		memcpy(stats, &indexer->progress, sizeof(git_indexer_progress));

	return error;
}

void git_indexer_free(git_indexer *indexer)
{
	size_t i;

	if (!indexer)
		return;

	/* The threads use the packfile and the referenced IDs. */
	git_packfile_resolver_stop(indexer->resolver);

	if (indexer->packfile_fd >= 0)
		p_close(indexer->packfile_fd);

	if (!indexer->committed && indexer->packfile_path.size > 0)
		p_unlink(indexer->packfile_path.ptr);

	for (i = 0; i < indexer->referenced_len; i++)
		referenced_ids_dispose(&indexer->referenced[i]);

	git__free(indexer->referenced);
	git__free(indexer->index);
	git_packfile_resolver_free(indexer->resolver);
	git_packfile_parser_free(indexer->parser);
	git_str_dispose(&indexer->packfile_path);
	git_str_dispose(&indexer->base_path);
	git__free(indexer);
}
