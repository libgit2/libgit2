/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

/*
 * Parallelized packfile resolution: each worker takes a root object
 * and resolves its children first so that we don't need to calculate
 * an object twice, and we only keep the objects between the root and
 * the current object in memory.
 *
 * If a worker runs out of roots, another worker may share its tree with
 * them. Workers share the deltas closest to the root since they have the
 * most descendants.
 */

#include "packfile_resolver.h"

#include "array.h"
#include "delta.h"
#include "hash.h"
#include "object.h"
#include "odb.h"
#include "pack.h"
#include "thread.h"
#include "zstream.h"

extern size_t git_indexer__max_object_size;

/* Number of entries that a worker examines at a time when finding roots */
#define ROOT_BATCH_SIZE 16

/* Amount of data to read from the packfile at a time */
#define READ_CHUNK_SIZE (1024 * 64)

/* Blobs larger than this are not loaded in memory unless they're a base */
#define STREAM_THRESHOLD (1024 * 1024)

/* When to add a new thread */
#define CONTENT_PER_THREAD (1024 * 64)

/* Memory limit for each thread, when there's no specific limit */
#define MEMORY_LIMIT_PER_THREAD (1024 * 1024 * 64)

/* Buffers larger than this are not kept to be reused */
#define REUSABLE_BUFFER_SIZE (1024 * 1024 * 4)

/* A base object; shared across worker threads */
struct object_data {
	git_atomic32 refcount;
	size_t len;
	size_t alloc_size;
	unsigned char data[GIT_FLEX_ARRAY];
};

/* An object in the tree and the range of its deltas yet to be resolved. */
struct tree_node {
	uint32_t entry_idx;

	uint32_t offset_next;
	uint32_t offset_end;

	uint32_t ref_next;
	uint32_t ref_end;

	/* May be NULL if this was dropped to reduce memory usage */
	struct object_data *data;
};

struct ref_delta {
	git_oid base_id;
	uint32_t entry_idx;

	/*
	 * Set for the first delta of each base when the base is found, in
	 * case there are duplicates of the base in the packfile.
	 */
	git_atomic32 claimed;
};

struct resolver_worker {
	git_packfile_resolver *resolver;

	size_t idx;
	git_thread thread;

	/* Path to the current object */
	git_array_t(struct tree_node) nodes;

	/* Roots that have been claimed by this worker */
	size_t root_next;
	size_t root_end;

	git_hash_ctx hash_ctx;
	git_zstream zstream;
	unsigned char *read_buf;

	unsigned char *delta_buf;
	size_t delta_buf_len;

	/* Most recently freed object, kept to avoid an allocation */
	struct object_data *spare;

	/* Protected by the resolver's lock */
	git_cond condition;
	bool waiting;

	unsigned int hash_init : 1,
	             zstream_init : 1,
	             condition_init : 1;
};

struct git_packfile_resolver {
	git_packfile_resolver_options opts;
	git_oid_t oid_type;

	int fd;
	git_object_size_t content_size;

	size_t memory_limit;
	git_atomic_ssize memory_used;

	git_array_t(git_packfile_entry) entries;

	/* Offset deltas; grouped by base. */
	git_array_t(uint32_t) offset_deltas;

	/*
	 * Index in `offset_deltas` for the first delta of each entry.
	 * This has an additional item so that the end of a range is
	 * the start of the next one.
	 */
	uint32_t *offset_start;
	size_t offset_start_len;

	/* The ref deltas; sorted by the ID of the base. */
	git_array_t(struct ref_delta) ref_deltas;

	struct resolver_worker *workers;
	size_t workers_len;

	git_atomic_ssize resolved_objects;
	git_atomic_ssize resolved_deltas;

	/* The number of workers that are waiting for work */
	git_atomic32 waiting;
	git_atomic32 stopped;

	/* The remaining fields are protected by the lock */
	git_mutex lock;

	size_t active_workers;
	size_t next_root;

	int error_code;
	git_error *error;
};

int git_packfile_resolver_new(
	git_packfile_resolver **out,
	git_oid_t oid_type,
	const git_packfile_resolver_options *opts)
{
	git_packfile_resolver *resolver;
	int threads = 1;

	GIT_ASSERT_ARG(out);

	resolver = git__calloc(1, sizeof(git_packfile_resolver));
	GIT_ERROR_CHECK_ALLOC(resolver);

	if (opts)
		memcpy(&resolver->opts, opts, sizeof(*opts));

	resolver->oid_type = oid_type;
	resolver->fd = -1;

	if (git_mutex_init(&resolver->lock) != 0) {
		git_error_set(GIT_ERROR_OS, "could not initialize resolver lock");
		git__free(resolver);
		return -1;
	}

#ifdef GIT_THREADS
	threads = resolver->opts.threads ?
		(int)resolver->opts.threads : git__online_cpus();
#endif

	resolver->opts.threads = max(threads, 1);

	*out = resolver;
	return 0;
}

size_t git_packfile_resolver_threads(git_packfile_resolver *resolver)
{
	return resolver->opts.threads;
}

static int find_entry(
	uint32_t *out,
	git_packfile_resolver *resolver,
	git_object_size_t position)
{
	size_t start = 0, end = resolver->entries.size, mid;

	while (start < end) {
		mid = start + (end - start) / 2;

		if (resolver->entries.ptr[mid].position == position) {
			*out = (uint32_t)mid;
			return 0;
		} else if (resolver->entries.ptr[mid].position < position) {
			start = mid + 1;
		} else {
			end = mid;
		}
	}

	git_error_set(GIT_ERROR_INDEXER,
		"corrupt packfile - no object at offset %" PRIu64,
		(uint64_t)position);
	return -1;
}

int git_packfile_resolver_add(
	git_packfile_resolver *resolver,
	const git_packfile_entry *new_entry,
	const git_oid *base_id,
	git_object_size_t base_position)
{
	git_packfile_entry *entry;
	struct ref_delta *ref_delta;
	uint32_t *offset_delta;
	uint32_t entry_idx, base_idx = GIT_PACKFILE_NO_BASE;

	GIT_ASSERT_ARG(resolver);
	GIT_ASSERT_ARG(new_entry);

	if (resolver->entries.size >= GIT_PACKFILE_NO_BASE) {
		git_error_set(GIT_ERROR_INDEXER, "too many objects");
		return -1;
	}

	/* The base must be before the delta, so there can be no cycles. */
	if (new_entry->type == GIT_PACKFILE_OFS_DELTA &&
	    find_entry(&base_idx, resolver, base_position) < 0)
		return -1;

	entry_idx = (uint32_t)resolver->entries.size;

	entry = git_array_alloc(resolver->entries);
	GIT_ERROR_CHECK_ALLOC(entry);

	memcpy(entry, new_entry, sizeof(git_packfile_entry));
	entry->base_idx = base_idx;
	entry->resolved_type = 0;

	if (entry->type == GIT_PACKFILE_OFS_DELTA) {
		GIT_ASSERT(!resolver->offset_start);

		offset_delta = git_array_alloc(resolver->offset_deltas);
		GIT_ERROR_CHECK_ALLOC(offset_delta);

		*offset_delta = entry_idx;
	} else if (entry->type == GIT_PACKFILE_REF_DELTA) {
		GIT_ASSERT(!resolver->offset_start);
		GIT_ASSERT_ARG(base_id);

		ref_delta = git_array_alloc(resolver->ref_deltas);
		GIT_ERROR_CHECK_ALLOC(ref_delta);

		git_oid_cpy(&ref_delta->base_id, base_id);
		ref_delta->entry_idx = entry_idx;
		git_atomic32_set(&ref_delta->claimed, 0);
	}

	return 0;
}

static int ref_delta_cmp(const void *_a, const void *_b, void *payload)
{
	const struct ref_delta *a = _a, *b = _b;
	int cmp;

	GIT_UNUSED(payload);

	if ((cmp = git_oid__cmp(&a->base_id, &b->base_id)) != 0)
		return cmp;

	return (a->entry_idx < b->entry_idx) ?  -1 :
		(a->entry_idx > b->entry_idx);
}

/* Set up our deltas so that they can be looked up by their base. */
static int index_deltas(git_packfile_resolver *resolver)
{
	uint32_t *grouped, *offset_start, base_idx;
	size_t start_len, i;

	if (resolver->offset_start)
		return 0;

	GIT_ERROR_CHECK_ALLOC_ADD(&start_len, resolver->entries.size, 1);

	offset_start = git__calloc(start_len, sizeof(uint32_t));
	GIT_ERROR_CHECK_ALLOC(offset_start);

	/* A counting sort retaining the packfile order within a group. */
	if (resolver->offset_deltas.size > 0) {
		grouped = git__mallocarray(resolver->offset_deltas.size, sizeof(uint32_t));
		GIT_ERROR_CHECK_ALLOC(grouped);

		for (i = 0; i < resolver->offset_deltas.size; i++) {
			base_idx = resolver->entries.ptr[resolver->offset_deltas.ptr[i]].base_idx;
			offset_start[base_idx + 1]++;
		}

		for (i = 1; i < start_len; i++)
			offset_start[i] += offset_start[i - 1];

		/* Move the start of each range to its end */
		for (i = 0; i < resolver->offset_deltas.size; i++) {
			base_idx = resolver->entries.ptr[resolver->offset_deltas.ptr[i]].base_idx;
			grouped[offset_start[base_idx]++] = resolver->offset_deltas.ptr[i];
		}

		/* Next one starts at the end */
		memmove(offset_start + 1, offset_start,
			(start_len - 1) * sizeof(uint32_t));
		offset_start[0] = 0;

		git__free(resolver->offset_deltas.ptr);
		resolver->offset_deltas.ptr = grouped;
		resolver->offset_deltas.asize = resolver->offset_deltas.size;
	}

	git__qsort_r(resolver->ref_deltas.ptr, resolver->ref_deltas.size,
		sizeof(struct ref_delta), ref_delta_cmp, NULL);

	resolver->offset_start = offset_start;
	resolver->offset_start_len = start_len;

	return 0;
}


static int object_data_new(
	struct object_data **out,
	struct resolver_worker *worker,
	git_object_size_t len)
{
	struct object_data *object = worker->spare;
	size_t alloc_size;

	if (!git__is_sizet(len)) {
		git_error_set(GIT_ERROR_INDEXER, "object is too large");
		return -1;
	}

	if (object && object->alloc_size >= len) {
		worker->spare = NULL;
	} else {
		GIT_ERROR_CHECK_ALLOC_ADD3(&alloc_size,
			sizeof(struct object_data), (size_t)len, 1);

		object = git__malloc(alloc_size);
		GIT_ERROR_CHECK_ALLOC(object);

		object->alloc_size = (size_t)len;
	}

	git_atomic32_set(&object->refcount, 1);
	object->len = (size_t)len;

	object->data[len] = '\0';

	git_atomic_ssize_add(&worker->resolver->memory_used, object->alloc_size);

	*out = object;
	return 0;
}

static void object_data_release(
	struct resolver_worker *worker,
	struct object_data *object)
{
	struct object_data *unused = object;

	if (!object || git_atomic32_dec(&object->refcount) > 0)
		return;

	git_atomic_ssize_add(&worker->resolver->memory_used,
		0 - (ssize_t)object->alloc_size);

	/* If this is larger; make it the spare (unless it's too large) */
	if (object->alloc_size <= REUSABLE_BUFFER_SIZE &&
	    (!worker->spare || worker->spare->alloc_size < object->alloc_size)) {
		unused = worker->spare;
		worker->spare = object;
	}

	git__free(unused);
}


static int read_packfile(
	git_packfile_resolver *resolver,
	unsigned char *buf,
	size_t len,
	git_object_size_t position)
{
	ssize_t read_len;

	while (len > 0) {
		HANDLE_EINTR(read_len, p_pread(resolver->fd, buf, len, (off64_t)position));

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

/*
 * Inflate an entry in the packfile, either into the given buffer -
 * which must be large enough for it - or, if there is none, into the
 * worker's hash.
 */
static int inflate_entry(
	unsigned char *out,
	struct resolver_worker *worker,
	const git_packfile_entry *entry)
{
	git_packfile_resolver *resolver = worker->resolver;
	git_object_size_t position, end, remain;
	size_t entry_idx, read_len, chunk_len, last_input_len;
	unsigned char *hash_buf = NULL;
	int error = -1;

	entry_idx = entry - resolver->entries.ptr;

	position = entry->position + entry->header_size;
	remain = entry->size;

	end = (entry_idx + 1 < resolver->entries.size) ?
		resolver->entries.ptr[entry_idx + 1].position :
		resolver->content_size;

	if (!out) {
		hash_buf = git__malloc(READ_CHUNK_SIZE);
		GIT_ERROR_CHECK_ALLOC(hash_buf);
	}

	git_zstream_reset(&worker->zstream);

	do {
		if (!worker->zstream.in_len) {
			if (position >= end)
				goto corrupt;

			read_len = (size_t)min(end - position, READ_CHUNK_SIZE);

			if (read_packfile(resolver, worker->read_buf, read_len, position) < 0 ||
			    git_zstream_set_input(&worker->zstream, worker->read_buf, read_len) < 0)
				goto done;

			position += read_len;
		}

		last_input_len = worker->zstream.in_len;
		chunk_len = (size_t)(hash_buf ? min(remain, READ_CHUNK_SIZE) : remain);

		if (git_zstream_get_output_chunk(hash_buf ? hash_buf : out,
				&chunk_len, &worker->zstream) < 0)
			goto done;

		if (hash_buf && git_hash_update(&worker->hash_ctx, hash_buf, chunk_len) < 0)
			goto done;

		if (out)
			out += chunk_len;

		remain -= chunk_len;

		/* Without any progress, there's more data than there should be */
		if (!chunk_len && worker->zstream.in_len == last_input_len)
			goto corrupt;
	} while (!git_zstream_eos(&worker->zstream));

	if (remain > 0)
		goto corrupt;

	error = 0;
	goto done;

corrupt:
	git_error_set(GIT_ERROR_INDEXER,
		"corrupt packfile - invalid object at offset %" PRIu64,
		(uint64_t)entry->position);

done:
	git__free(hash_buf);
	return error;
}

/* Load the delta for the given entry, and apply it to its base. */
static int apply_delta(
	struct object_data **out,
	struct resolver_worker *worker,
	const git_packfile_entry *entry,
	const struct object_data *base)
{
	struct object_data *result = NULL;
	size_t base_len, result_len;

	if (!git__is_sizet(entry->size)) {
		git_error_set(GIT_ERROR_INDEXER, "delta is too large");
		return -1;
	} else if (!entry->size) {
		goto invalid;
	}

	if (entry->size > worker->delta_buf_len ||
	    worker->delta_buf_len > REUSABLE_BUFFER_SIZE) {
		git__free(worker->delta_buf);
		worker->delta_buf_len = 0;

		worker->delta_buf = git__malloc((size_t)entry->size);
		GIT_ERROR_CHECK_ALLOC(worker->delta_buf);

		worker->delta_buf_len = (size_t)entry->size;
	}

	if (inflate_entry(worker->delta_buf, worker, entry) < 0)
		return -1;

	if (git_delta_read_header(&base_len, &result_len,
			worker->delta_buf, (size_t)entry->size) < 0 ||
	    base_len != base->len)
		goto invalid;

	if (result_len > git_indexer__max_object_size) {
		git_error_set(GIT_ERROR_INDEXER, "object too large");
		return -1;
	}

	if (object_data_new(&result, worker, result_len) < 0)
		return -1;

	if (git_delta_apply_to_buf(result->data, result->len,
			base->data, base->len,
			worker->delta_buf, (size_t)entry->size) < 0)
		goto invalid;

	*out = result;
	return 0;

invalid:
	object_data_release(worker, result);
	git_error_set(GIT_ERROR_INDEXER,
		"corrupt packfile - invalid delta at offset %" PRIu64,
		(uint64_t)entry->position);
	return -1;
}

/*
 * Load a previously resolved object; we don't know the contents of its
 * base so we need to start from the root.
 */
static int load_object(
	struct object_data **out,
	struct resolver_worker *worker,
	uint32_t entry_idx)
{
	git_packfile_entry *entries = worker->resolver->entries.ptr;
	git_array_t(uint32_t) deltas = GIT_ARRAY_INIT;
	struct object_data *object = NULL, *base;
	uint32_t *delta_idx;
	int error = -1;

	while (entries[entry_idx].base_idx != GIT_PACKFILE_NO_BASE) {
		delta_idx = git_array_alloc(deltas);
		GIT_ERROR_CHECK_ALLOC(delta_idx);

		*delta_idx = entry_idx;
		entry_idx = entries[entry_idx].base_idx;
	}

	if (object_data_new(&object, worker, entries[entry_idx].size) < 0 ||
	    inflate_entry(object->data, worker, &entries[entry_idx]) < 0)
		goto on_error;

	while ((delta_idx = git_array_pop(deltas)) != NULL) {
		base = object;
		object = NULL;

		error = apply_delta(&object, worker, &entries[*delta_idx], base);
		object_data_release(worker, base);

		if (error < 0)
			goto on_error;
	}

	git_array_clear(deltas);
	*out = object;
	return 0;

on_error:
	object_data_release(worker, object);
	git_array_clear(deltas);
	return -1;
}


GIT_INLINE(size_t) node_remaining(const struct tree_node *node)
{
	return (size_t)(node->offset_end - node->offset_next) +
	       (node->ref_end - node->ref_next);
}

/* Find the ref deltas that use this ID as their base. */
static void find_ref_deltas(
	struct tree_node *node,
	git_packfile_resolver *resolver,
	const git_oid *id)
{
	struct ref_delta *deltas = resolver->ref_deltas.ptr;
	size_t start = 0, end = resolver->ref_deltas.size, mid;

	while (start < end) {
		mid = start + (end - start) / 2;

		if (git_oid__cmp(&deltas[mid].base_id, id) < 0)
			start = mid + 1;
		else
			end = mid;
	}

	while (end < resolver->ref_deltas.size &&
	       git_oid__cmp(&deltas[end].base_id, id) == 0)
		end++;

	if (start == end || git_atomic32_inc(&deltas[start].claimed) != 1)
		return;

	node->ref_next = (uint32_t)start;
	node->ref_end = (uint32_t)end;
}

static void reduce_memory(struct resolver_worker *worker)
{
	git_packfile_resolver *resolver = worker->resolver;
	size_t i;

	for (i = 0; i + 1 < worker->nodes.size; i++) {
		if ((size_t)git_atomic_ssize_get(&resolver->memory_used) <=
				resolver->memory_limit)
			break;

		object_data_release(worker, worker->nodes.ptr[i].data);
		worker->nodes.ptr[i].data = NULL;
	}
}

static int hash_object(
	git_packfile_entry *entry,
	struct resolver_worker *worker,
	git_object_t type,
	const struct object_data *object)
{
	char header[GIT_OBJECT_HEADER_MAX_LEN];
	size_t header_len;

	git_oid_clear(&entry->id, worker->resolver->oid_type);

	if (git_odb__format_object_header(&header_len, header, sizeof(header),
			object ? object->len : entry->size, type) < 0 ||
	    git_hash_init(&worker->hash_ctx) < 0 ||
	    git_hash_update(&worker->hash_ctx, header, header_len) < 0)
		return -1;

	if (object) {
		if (git_hash_update(&worker->hash_ctx, object->data, object->len) < 0)
			return -1;
	} else {
		if (inflate_entry(NULL, worker, entry) < 0)
			return -1;
	}

	return git_hash_final(entry->id.id, &worker->hash_ctx);
}

/*
 * We know the contents of an object; calculate its ID, and set up its
 * deltas to be resolved next. This takes ownership of the object data,
 * which may be `NULL` to stream it from the packfile.
 */
static int resolve_object(
	struct resolver_worker *worker,
	uint32_t entry_idx,
	git_object_t type,
	struct object_data *object)
{
	git_packfile_resolver *resolver = worker->resolver;
	git_packfile_entry *entry = &resolver->entries.ptr[entry_idx];
	struct tree_node node = {0}, *new_node;
	int error;

	if ((error = hash_object(entry, worker, type, object)) < 0)
		goto on_error;

	entry->resolved_type = (uint8_t)type;

	if (resolver->opts.object_resolved &&
	    (error = resolver->opts.object_resolved(entry,
			object ? object->data : NULL,
			object ? object->len : (size_t)entry->size,
			worker->idx, resolver->opts.callback_data)) != 0)
		goto on_error;

	git_atomic_ssize_add(&resolver->resolved_objects, 1);

	if (entry->base_idx != GIT_PACKFILE_NO_BASE)
		git_atomic_ssize_add(&resolver->resolved_deltas, 1);

	node.entry_idx = entry_idx;
	node.data = object;

	/* Entries may have been added since the offset deltas were indexed */
	if ((size_t)entry_idx + 1 < resolver->offset_start_len) {
		node.offset_next = resolver->offset_start[entry_idx];
		node.offset_end = resolver->offset_start[entry_idx + 1];
	}

	if (resolver->ref_deltas.size > 0)
		find_ref_deltas(&node, resolver, &entry->id);

	if (!node_remaining(&node)) {
		object_data_release(worker, object);
		return 0;
	}

	new_node = git_array_alloc(worker->nodes);
	GIT_ERROR_CHECK_ALLOC(new_node);

	memcpy(new_node, &node, sizeof(struct tree_node));

	reduce_memory(worker);
	return 0;

on_error:
	object_data_release(worker, object);
	return error;
}

static int resolve_root(struct resolver_worker *worker, uint32_t entry_idx)
{
	git_packfile_resolver *resolver = worker->resolver;
	git_packfile_entry *entry = &resolver->entries.ptr[entry_idx];
	struct object_data *object = NULL;
	bool has_deltas;

	has_deltas = (size_t)entry_idx + 1 < resolver->offset_start_len &&
		resolver->offset_start[entry_idx] != resolver->offset_start[entry_idx + 1];

	if ((entry->type != GIT_OBJECT_BLOB ||
	     entry->size <= STREAM_THRESHOLD || has_deltas) &&
	    (object_data_new(&object, worker, entry->size) < 0 ||
	     inflate_entry(object->data, worker, entry) < 0)) {
		object_data_release(worker, object);
		return -1;
	}

	return resolve_object(worker, entry_idx, (git_object_t)entry->type, object);
}

static int resolve_delta(struct resolver_worker *worker)
{
	git_packfile_resolver *resolver = worker->resolver;
	struct tree_node *node = git_array_last(worker->nodes);
	struct object_data *base, *result;
	git_object_t type = resolver->entries.ptr[node->entry_idx].resolved_type;
	uint32_t delta_idx;
	int error;

	/* We may have given the remaining deltas to other workers. */
	if (!node_remaining(node)) {
		object_data_release(worker, node->data);
		git_array_pop(worker->nodes);
		return 0;
	}

	if (!node->data &&
	    load_object(&node->data, worker, node->entry_idx) < 0)
		return -1;

	if (node->offset_next < node->offset_end) {
		delta_idx = resolver->offset_deltas.ptr[node->offset_next++];
	} else {
		delta_idx = resolver->ref_deltas.ptr[node->ref_next++].entry_idx;
		resolver->entries.ptr[delta_idx].base_idx = node->entry_idx;
	}

	base = node->data;

	/*
	 * If this was the last delta then remove the node, so that we're not
	 * holding its data when we resolve the delta's own children.
	 */
	if (node_remaining(node))
		git_atomic32_inc(&base->refcount);
	else
		git_array_pop(worker->nodes);

	error = apply_delta(&result, worker, &resolver->entries.ptr[delta_idx], base);
	object_data_release(worker, base);

	if (error < 0)
		return error;

	return resolve_object(worker, delta_idx, type, result);
}


static void wake_worker(struct resolver_worker *worker)
{
	worker->waiting = false;
	git_atomic32_dec(&worker->resolver->waiting);
	git_cond_signal(&worker->condition);
}

static void stop_workers(git_packfile_resolver *resolver)
{
	size_t i;

	git_atomic32_set(&resolver->stopped, 1);

	for (i = 0; i < resolver->workers_len; i++) {
		if (resolver->workers[i].waiting)
			wake_worker(&resolver->workers[i]);
	}
}

/*
 * Give some of our work to a worker that's waiting. We share the deltas
 * that are the closest to the root.
 */
static int share_work(struct resolver_worker *worker)
{
	git_packfile_resolver *resolver = worker->resolver;
	struct tree_node *node = NULL, *shared;
	struct resolver_worker *recipient = NULL;
	uint32_t offset_cnt, ref_cnt;
	size_t i;

	for (i = 0; i < worker->nodes.size; i++) {
		if (node_remaining(&worker->nodes.ptr[i])) {
			node = &worker->nodes.ptr[i];
			break;
		}
	}

	/* Don't give away all of our work */
	if (!node || (i + 1 == worker->nodes.size && node_remaining(node) == 1))
		return 0;

	if (git_mutex_lock(&resolver->lock) != 0) {
		git_error_set(GIT_ERROR_THREAD, "could not lock resolver");
		return -1;
	}

	/*
	 * This will share with the first worker, if possible, since it's
	 * responsible for reporting progress.
	 */
	for (i = 0; i < resolver->workers_len && !recipient; i++) {
		if (resolver->workers[i].waiting)
			recipient = &resolver->workers[i];
	}

	if (recipient && !git_atomic32_get(&resolver->stopped)) {
		shared = git_array_alloc(recipient->nodes);

		if (!shared) {
			git_mutex_unlock(&resolver->lock);
			git_error_set_oom();
			return -1;
		}

		memcpy(shared, node, sizeof(struct tree_node));

		if (shared->data)
			git_atomic32_inc(&shared->data->refcount);

		/* Give half to the recipient, rounding up. */
		offset_cnt = node->offset_end - node->offset_next;
		ref_cnt = node->ref_end - node->ref_next;

		if (offset_cnt > 0) {
			node->offset_end -= (offset_cnt + 1) / 2;
			shared->offset_next = node->offset_end;
			shared->ref_next = shared->ref_end;
		} else {
			node->ref_end -= (ref_cnt + 1) / 2;
			shared->ref_next = node->ref_end;
		}

		wake_worker(recipient);
	}

	git_mutex_unlock(&resolver->lock);
	return 0;
}

/*
 * Find some work, waiting for another worker to share if necessary.
 * Returns `GIT_ITEROVER` when there is nothing left to do.
 */
static int find_work(struct resolver_worker *worker)
{
	git_packfile_resolver *resolver = worker->resolver;
	int error = 0;

	if (git_mutex_lock(&resolver->lock) != 0) {
		git_error_set(GIT_ERROR_THREAD, "could not lock resolver");
		return -1;
	}

	if (git_atomic32_get(&resolver->stopped)) {
		error = GIT_ITEROVER;
	} else if (resolver->next_root < resolver->entries.size) {
		worker->root_next = resolver->next_root;
		worker->root_end = min(resolver->entries.size,
			worker->root_next + ROOT_BATCH_SIZE);
		resolver->next_root = worker->root_end;
	} else if ((size_t)git_atomic32_get(&resolver->waiting) + 1 ==
			resolver->active_workers) {
		stop_workers(resolver);
		error = GIT_ITEROVER;
	} else {
		worker->waiting = true;
		git_atomic32_inc(&resolver->waiting);

		while (worker->waiting)
			git_cond_wait(&worker->condition, &resolver->lock);

		if (git_atomic32_get(&resolver->stopped))
			error = GIT_ITEROVER;
	}

	git_mutex_unlock(&resolver->lock);
	return error;
}

static int report_progress(git_packfile_resolver *resolver)
{
	if (!resolver->opts.progress)
		return 0;

	return resolver->opts.progress(
		(size_t)git_atomic_ssize_get(&resolver->resolved_objects),
		(size_t)git_atomic_ssize_get(&resolver->resolved_deltas),
		resolver->opts.callback_data);
}

static int do_work(struct resolver_worker *worker)
{
	git_packfile_resolver *resolver = worker->resolver;
	uint32_t root_idx;
	int error = 0;

	while (!git_atomic32_get(&resolver->stopped)) {
		if (worker->nodes.size > 0) {
			error = resolve_delta(worker);
		} else if (worker->root_next < worker->root_end) {
			root_idx = (uint32_t)worker->root_next++;

			if (resolver->entries.ptr[root_idx].type == GIT_PACKFILE_OFS_DELTA ||
			    resolver->entries.ptr[root_idx].type == GIT_PACKFILE_REF_DELTA)
				continue;

			error = resolve_root(worker, root_idx);
		} else {
			if ((error = find_work(worker)) == GIT_ITEROVER)
				return 0;

			if (!error)
				continue;
		}

		/* Only the first worker is on the caller's thread. */
		if (!error && worker->idx == 0)
			error = report_progress(resolver);

		if (!error && git_atomic32_get(&resolver->waiting) > 0)
			error = share_work(worker);

		if (error)
			return error;
	}

	return 0;
}

static void *worker_thread(void *_worker)
{
	struct resolver_worker *worker = _worker;
	git_packfile_resolver *resolver = worker->resolver;
	int error;

	if ((error = do_work(worker)) != 0 &&
	    git_mutex_lock(&resolver->lock) == 0) {
		if (!resolver->error_code) {
			resolver->error_code = error;
			git_error_save(&resolver->error);
		}

		stop_workers(resolver);
		git_mutex_unlock(&resolver->lock);
	}

	return NULL;
}

static int worker_init(
	struct resolver_worker *worker,
	git_packfile_resolver *resolver,
	size_t idx)
{
	worker->resolver = resolver;
	worker->idx = idx;

	worker->read_buf = git__malloc(READ_CHUNK_SIZE);
	GIT_ERROR_CHECK_ALLOC(worker->read_buf);

	if (git_hash_ctx_init(&worker->hash_ctx,
			git_oid_algorithm(resolver->oid_type)) < 0)
		return -1;

	worker->hash_init = 1;

	if (git_zstream_init(&worker->zstream, GIT_ZSTREAM_INFLATE) < 0)
		return -1;

	worker->zstream_init = 1;

	if (git_cond_init(&worker->condition) != 0) {
		git_error_set(GIT_ERROR_THREAD, "could not initialize condition");
		return -1;
	}

	worker->condition_init = 1;

	return 0;
}

static void worker_dispose(struct resolver_worker *worker)
{
	size_t i;

	for (i = 0; i < worker->nodes.size; i++)
		object_data_release(worker, worker->nodes.ptr[i].data);

	if (worker->hash_init)
		git_hash_ctx_cleanup(&worker->hash_ctx);

	if (worker->zstream_init)
		git_zstream_free(&worker->zstream);

	if (worker->condition_init)
		git_cond_free(&worker->condition);

	git_array_clear(worker->nodes);
	git__free(worker->read_buf);
	git__free(worker->delta_buf);
	git__free(worker->spare);
}

int git_packfile_resolver_resolve(
	git_packfile_resolver *resolver,
	int fd,
	git_object_size_t content_size)
{
	git_object_size_t wanted_threads;
	size_t threads, i;
	int error = 0;
#ifdef GIT_THREADS
	size_t started;
#endif

	GIT_ASSERT_ARG(resolver);

	if (index_deltas(resolver) < 0)
		return -1;

	if (resolver->next_root >= resolver->entries.size)
		return report_progress(resolver);

	/* Don't start threads that won't have much to do. */
	wanted_threads = 1 + content_size / CONTENT_PER_THREAD;
	threads = (size_t)min(wanted_threads, resolver->opts.threads);

	resolver->fd = fd;
	resolver->content_size = content_size;
	resolver->memory_limit = resolver->opts.memory_limit ?
		resolver->opts.memory_limit : threads * MEMORY_LIMIT_PER_THREAD;
	resolver->active_workers = threads;
	resolver->error_code = 0;
	git_atomic32_set(&resolver->stopped, 0);
	git_atomic32_set(&resolver->waiting, 0);

	resolver->workers = git__calloc(threads, sizeof(struct resolver_worker));
	GIT_ERROR_CHECK_ALLOC(resolver->workers);
	resolver->workers_len = threads;

	for (i = 0; i < threads; i++) {
		if ((error = worker_init(&resolver->workers[i], resolver, i)) < 0)
			goto done;
	}

#ifdef GIT_THREADS
	for (started = 1; started < threads; started++) {
		if (git_thread_create(&resolver->workers[started].thread,
				worker_thread, &resolver->workers[started]) != 0)
			break;
	}

	/* We can make do with the threads that we were able to start. */
	if (started < threads && git_mutex_lock(&resolver->lock) == 0) {
		resolver->active_workers = started;
		git_mutex_unlock(&resolver->lock);
	}
#endif

	worker_thread(&resolver->workers[0]);

#ifdef GIT_THREADS
	for (i = 1; i < started; i++)
		git_thread_join(&resolver->workers[i].thread, NULL);
#endif

	if ((error = resolver->error_code) != 0) {
		git_error_restore(resolver->error);
		resolver->error = NULL;
	} else {
		error = report_progress(resolver);
	}

done:
	for (i = 0; i < threads; i++)
		worker_dispose(&resolver->workers[i]);

	git__free(resolver->workers);
	resolver->workers = NULL;
	resolver->workers_len = 0;

	return error;
}

int git_packfile_resolver_next_missing(
	const git_oid **out,
	size_t *iter,
	git_packfile_resolver *resolver)
{
	struct ref_delta *deltas = resolver->ref_deltas.ptr;
	size_t i = *iter;

	/* The first of each base's deltas knows if the base was found. */
	while (i < resolver->ref_deltas.size &&
	       (git_atomic32_get(&deltas[i].claimed) ||
	        (i > 0 && git_oid__cmp(&deltas[i - 1].base_id, &deltas[i].base_id) == 0)))
		i++;

	if (i == resolver->ref_deltas.size)
		return GIT_ITEROVER;

	*out = &deltas[i].base_id;
	*iter = i + 1;
	return 0;
}

int git_packfile_resolver_load(
	void **out,
	size_t *out_len,
	git_packfile_resolver *resolver,
	const git_packfile_entry *entry)
{
	struct resolver_worker worker = {0};
	struct object_data *object = NULL;
	int error;

	GIT_ASSERT_ARG(entry && entry->resolved_type);

	if ((error = worker_init(&worker, resolver, 0)) < 0 ||
	    (error = load_object(&object, &worker,
			(uint32_t)(entry - resolver->entries.ptr))) < 0)
		goto done;

	*out = git__malloc(object->len + 1);
	GIT_ERROR_CHECK_ALLOC(*out);

	memcpy(*out, object->data, object->len + 1);
	*out_len = object->len;

done:
	object_data_release(&worker, object);
	worker_dispose(&worker);
	return error;
}

const git_packfile_entry *git_packfile_resolver_entries(
	size_t *out_len,
	git_packfile_resolver *resolver)
{
	*out_len = resolver->entries.size;
	return resolver->entries.ptr;
}

size_t git_packfile_resolver_resolved(git_packfile_resolver *resolver)
{
	return (size_t)git_atomic_ssize_get(&resolver->resolved_objects);
}

void git_packfile_resolver_free(git_packfile_resolver *resolver)
{
	if (!resolver)
		return;

	git_array_clear(resolver->entries);
	git_array_clear(resolver->offset_deltas);
	git_array_clear(resolver->ref_deltas);
	git__free(resolver->offset_start);
	git_mutex_free(&resolver->lock);
	git__free(resolver);
}
