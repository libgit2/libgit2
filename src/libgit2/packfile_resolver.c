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
 *
 * We start resolving while entries are still being added, so that most
 * of the work is complete by the time that a packfile is downloaded. The
 * thread that adds entries publishes them in batches, and the workers
 * stay some distance behind it, since deltas are usually near their base.
 * A delta may still be added after its base was resolved, and is no
 * longer in memory. We'll need to load that base again, so those bases
 * are only used when there is nothing else to do; by then, there may be
 * more deltas that can share it.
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

/* Number of entries in each block; blocks do not move once allocated */
#define ENTRIES_PER_BLOCK 4096

/* Number of entries to add before making them available to the workers */
#define PUBLISH_BATCH_SIZE 128

/* Distance, in bytes, that workers stay behind the end of the packfile */
#define DEFAULT_STREAM_DELAY (1024 * 1024)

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

/* The `state` of an entry; this is protected by the resolver's lock. */
enum {
	/* New deltas can be added, and will be seen by whoever resolves this */
	ENTRY_OPEN = 0,

	/* This was resolved, and its deltas were taken by a worker */
	ENTRY_CLOSED,

	/* More deltas were added, and this is in the list of late bases */
	ENTRY_LATE
};

/* An object in the tree and the list of its deltas yet to be resolved. */
struct tree_node {
	uint32_t entry_idx;
	uint32_t next_delta;

	/* May be NULL if this is not in memory, and needs to be loaded */
	struct object_data *data;
};

/* A base that had deltas added after it was resolved. */
struct late_base {
	uint32_t entry_idx;

	/* The position of the delta that was added */
	git_object_size_t position;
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

	unsigned int initialized : 1,
	             hash_init : 1,
	             zstream_init : 1,
	             condition_init : 1;
};

struct git_packfile_resolver {
	git_packfile_resolver_options opts;
	git_oid_t oid_type;

	size_t memory_limit;
	git_atomic_ssize memory_used;

	git_packfile_entry **blocks;
	size_t blocks_len;
	size_t entries_len;

	/*
	 * The ref deltas. Once all the deltas have been added, these are
	 * sorted by the ID of the base, and are used as each object is
	 * resolved.
	 */
	git_array_t(struct ref_delta) ref_deltas;
	bool ref_deltas_ready;

	struct resolver_worker *workers;
	size_t workers_len;

	/* The number of threads that are running, besides the caller's */
	size_t running_threads;

	git_atomic_ssize resolved_objects;
	git_atomic_ssize resolved_deltas;

	/* The number of workers that are waiting for work */
	git_atomic32 waiting;
	git_atomic32 stopped;

	/* The remaining fields are protected by the lock */
	git_mutex lock;

	size_t active_workers;

	/* Entries before this are visible to the workers */
	size_t published_len;
	git_object_size_t published_position;

	/* Every entry has been published */
	bool finished;

	/* The next entry to look for roots, and the end of the usable ones */
	size_t next_root;
	size_t root_limit;

	git_array_t(struct late_base) late_bases;
	size_t next_late;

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
	GIT_ASSERT_ARG(opts);

	resolver = git__calloc(1, sizeof(git_packfile_resolver));
	GIT_ERROR_CHECK_ALLOC(resolver);

	memcpy(&resolver->opts, opts, sizeof(*opts));

	resolver->oid_type = oid_type;

	/*
	 * The workers read entries without locking, so this cannot grow. We
	 * may need to add a base for each delta, if this is a thin pack.
	 */
	resolver->blocks_len = 1 + ((size_t)opts->entries / ENTRIES_PER_BLOCK) * 2 + 1;
	resolver->blocks = git__calloc(resolver->blocks_len, sizeof(git_packfile_entry *));
	GIT_ERROR_CHECK_ALLOC(resolver->blocks);

	if (git_mutex_init(&resolver->lock) != 0) {
		git_error_set(GIT_ERROR_OS, "could not initialize resolver lock");
		git__free(resolver->blocks);
		git__free(resolver);
		return -1;
	}

#ifdef GIT_THREADS
	threads = resolver->opts.threads ?
		(int)resolver->opts.threads : git__online_cpus();
#endif

	resolver->opts.threads = max(threads, 1);

	if (!resolver->opts.stream_delay)
		resolver->opts.stream_delay = DEFAULT_STREAM_DELAY;

	*out = resolver;
	return 0;
}

size_t git_packfile_resolver_threads(git_packfile_resolver *resolver)
{
	return resolver->opts.threads;
}

GIT_INLINE(git_packfile_entry *) get_entry(
	git_packfile_resolver *resolver,
	size_t entry_idx)
{
	return &resolver->blocks[entry_idx / ENTRIES_PER_BLOCK][entry_idx % ENTRIES_PER_BLOCK];
}

static int find_entry(
	uint32_t *out,
	git_packfile_resolver *resolver,
	git_object_size_t position)
{
	size_t start = 0, end = resolver->entries_len, mid;
	git_object_size_t mid_position;

	while (start < end) {
		mid = start + (end - start) / 2;
		mid_position = get_entry(resolver, mid)->position;

		if (mid_position == position) {
			*out = (uint32_t)mid;
			return 0;
		} else if (mid_position < position) {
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
		HANDLE_EINTR(read_len, p_pread(resolver->opts.fd, buf, len, (off64_t)position));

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
	git_object_size_t position, end, remain;
	size_t read_len, chunk_len, last_input_len;
	unsigned char *hash_buf = NULL;
	int error = -1;

	position = entry->position + entry->header_size;
	remain = entry->size;
	end = entry->position + entry->compressed_size;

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

			if (read_packfile(worker->resolver, worker->read_buf, read_len, position) < 0 ||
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
	git_packfile_resolver *resolver = worker->resolver;
	git_packfile_entry *entry = get_entry(resolver, entry_idx);
	git_array_t(uint32_t) deltas = GIT_ARRAY_INIT;
	struct object_data *object = NULL, *base;
	uint32_t *delta_idx;
	int error = -1;

	while (entry->base_idx != GIT_PACKFILE_NO_ENTRY) {
		delta_idx = git_array_alloc(deltas);
		GIT_ERROR_CHECK_ALLOC(delta_idx);

		*delta_idx = entry_idx;
		entry_idx = entry->base_idx;
		entry = get_entry(resolver, entry_idx);
	}

	if (object_data_new(&object, worker, entry->size) < 0 ||
	    inflate_entry(object->data, worker, entry) < 0)
		goto on_error;

	while ((delta_idx = git_array_pop(deltas)) != NULL) {
		base = object;
		object = NULL;

		error = apply_delta(&object, worker,
			get_entry(resolver, *delta_idx), base);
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


/*
 * Find the ref deltas that use this object as their base, and add them to the
 * given list.
 */
static void take_ref_deltas(
	uint32_t *list,
	git_packfile_resolver *resolver,
	uint32_t entry_idx)
{
	struct ref_delta *deltas = resolver->ref_deltas.ptr;
	const git_oid *id = &get_entry(resolver, entry_idx)->id;
	size_t start = 0, end = resolver->ref_deltas.size, mid;
	git_packfile_entry *delta;

	while (start < end) {
		mid = start + (end - start) / 2;

		if (git_oid__cmp(&deltas[mid].base_id, id) < 0)
			start = mid + 1;
		else
			end = mid;
	}

	if (start == resolver->ref_deltas.size ||
	    git_oid__cmp(&deltas[start].base_id, id) != 0 ||
	    git_atomic32_inc(&deltas[start].claimed) != 1)
		return;

	for (; start < resolver->ref_deltas.size &&
	       git_oid__cmp(&deltas[start].base_id, id) == 0; start++) {
		delta = get_entry(resolver, deltas[start].entry_idx);
		delta->base_idx = entry_idx;
		delta->next_delta = *list;
		*list = deltas[start].entry_idx;
	}
}

/* Take the deltas for an entry; any that are added later will be "late". */
static int take_deltas(
	uint32_t *out,
	git_packfile_resolver *resolver,
	git_packfile_entry *entry)
{
	if (git_mutex_lock(&resolver->lock) != 0) {
		git_error_set(GIT_ERROR_THREAD, "could not lock resolver");
		return -1;
	}

	*out = entry->first_delta;
	entry->first_delta = GIT_PACKFILE_NO_ENTRY;
	entry->state = ENTRY_CLOSED;

	git_mutex_unlock(&resolver->lock);
	return 0;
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
	git_packfile_entry *entry = get_entry(resolver, entry_idx);
	uint32_t deltas;
	struct tree_node *node;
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

	if (entry->base_idx != GIT_PACKFILE_NO_ENTRY)
		git_atomic_ssize_add(&resolver->resolved_deltas, 1);

	if ((error = take_deltas(&deltas, resolver, entry)) < 0)
		goto on_error;

	if (resolver->ref_deltas_ready && resolver->ref_deltas.size > 0)
		take_ref_deltas(&deltas, resolver, entry_idx);

	if (deltas == GIT_PACKFILE_NO_ENTRY) {
		object_data_release(worker, object);
		return 0;
	}

	node = git_array_alloc(worker->nodes);
	GIT_ERROR_CHECK_ALLOC(node);

	node->entry_idx = entry_idx;
	node->next_delta = deltas;
	node->data = object;

	reduce_memory(worker);
	return 0;

on_error:
	object_data_release(worker, object);
	return error;
}

static int resolve_root(struct resolver_worker *worker, uint32_t entry_idx)
{
	git_packfile_resolver *resolver = worker->resolver;
	git_packfile_entry *entry = get_entry(resolver, entry_idx);
	struct object_data *object = NULL;
	bool in_memory = true;

	/* Don't load large blobs unless we already know that we'll need them. */
	if (entry->type == GIT_OBJECT_BLOB && entry->size > STREAM_THRESHOLD) {
		if (git_mutex_lock(&resolver->lock) != 0) {
			git_error_set(GIT_ERROR_THREAD, "could not lock resolver");
			return -1;
		}

		in_memory = (entry->first_delta != GIT_PACKFILE_NO_ENTRY);
		git_mutex_unlock(&resolver->lock);
	}

	if (in_memory &&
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
	git_packfile_entry *delta;
	git_object_t type;
	uint32_t delta_idx = node->next_delta;
	int error;

	/* We may have given the remaining deltas to other workers. */
	if (delta_idx == GIT_PACKFILE_NO_ENTRY) {
		object_data_release(worker, node->data);
		git_array_pop(worker->nodes);
		return 0;
	}

	if (!node->data &&
	    load_object(&node->data, worker, node->entry_idx) < 0)
		return -1;

	delta = get_entry(resolver, delta_idx);
	type = (git_object_t)get_entry(resolver, node->entry_idx)->resolved_type;
	node->next_delta = delta->next_delta;

	base = node->data;

	/*
	 * If this was the last delta then remove the node, so that we're not
	 * holding its data when we resolve the delta's own children.
	 */
	if (node->next_delta != GIT_PACKFILE_NO_ENTRY)
		git_atomic32_inc(&base->refcount);
	else
		git_array_pop(worker->nodes);

	error = apply_delta(&result, worker, delta, base);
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
	uint32_t *share_from;
	size_t i;

	for (i = 0; i < worker->nodes.size; i++) {
		if (worker->nodes.ptr[i].next_delta != GIT_PACKFILE_NO_ENTRY) {
			node = &worker->nodes.ptr[i];
			break;
		}
	}

	if (!node)
		return 0;

	/*
	 * Give away everything but the first delta, if there are several. If
	 * not, we can give that one away, but only if we have other work.
	 */
	share_from = &get_entry(resolver, node->next_delta)->next_delta;

	if (*share_from == GIT_PACKFILE_NO_ENTRY) {
		if (i + 1 == worker->nodes.size)
			return 0;

		share_from = &node->next_delta;
	}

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

		shared->entry_idx = node->entry_idx;
		shared->next_delta = *share_from;
		shared->data = node->data;

		if (shared->data)
			git_atomic32_inc(&shared->data->refcount);

		*share_from = GIT_PACKFILE_NO_ENTRY;

		wake_worker(recipient);
	}

	git_mutex_unlock(&resolver->lock);
	return 0;
}

/* Determine if there's a late base that we can use. */
GIT_INLINE(bool) has_late_base(git_packfile_resolver *resolver, size_t late_idx)
{
	return late_idx < resolver->late_bases.size &&
		(resolver->finished ||
		 resolver->late_bases.ptr[late_idx].position +
			resolver->opts.stream_delay <= resolver->published_position);
}

static int take_late_base(struct resolver_worker *worker)
{
	git_packfile_resolver *resolver = worker->resolver;
	uint32_t entry_idx = resolver->late_bases.ptr[resolver->next_late].entry_idx;
	git_packfile_entry *entry = get_entry(resolver, entry_idx);
	struct tree_node *node = git_array_alloc(worker->nodes);

	GIT_ERROR_CHECK_ALLOC(node);

	node->entry_idx = entry_idx;
	node->next_delta = entry->first_delta;
	node->data = NULL;

	entry->first_delta = GIT_PACKFILE_NO_ENTRY;
	entry->state = ENTRY_CLOSED;

	resolver->next_late++;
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
	} else if (resolver->next_root < resolver->root_limit) {
		worker->root_next = resolver->next_root;
		worker->root_end = min(resolver->root_limit,
			worker->root_next + ROOT_BATCH_SIZE);
		resolver->next_root = worker->root_end;
	} else if (has_late_base(resolver, resolver->next_late)) {
		error = take_late_base(worker);
	} else if (resolver->finished &&
	           (size_t)git_atomic32_get(&resolver->waiting) + 1 ==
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
	uint8_t type;
	int error = 0;

	while (!git_atomic32_get(&resolver->stopped)) {
		if (worker->nodes.size > 0) {
			error = resolve_delta(worker);
		} else if (worker->root_next < worker->root_end) {
			root_idx = (uint32_t)worker->root_next++;

			type = get_entry(resolver, root_idx)->type;

			if (type == GIT_PACKFILE_OFS_DELTA || type == GIT_PACKFILE_REF_DELTA)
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
	if (worker->initialized)
		return 0;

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

	worker->initialized = 1;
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

/*
 * Set up the workers and start their threads, except for the first worker,
 * which is for the caller's thread.
 */
static int start_threads(git_packfile_resolver *resolver, size_t threads)
{
	size_t i;

	if (!resolver->workers) {
		resolver->workers = git__calloc(resolver->opts.threads,
			sizeof(struct resolver_worker));
		GIT_ERROR_CHECK_ALLOC(resolver->workers);
	}

	for (i = 0; i < threads; i++) {
		if (worker_init(&resolver->workers[i], resolver, i) < 0)
			return -1;
	}

	resolver->workers_len = threads;
	resolver->active_workers = threads;
	resolver->memory_limit = resolver->opts.memory_limit ?
		resolver->opts.memory_limit : threads * MEMORY_LIMIT_PER_THREAD;

#ifdef GIT_THREADS
	for (i = 1; i < threads; i++) {
		if (git_thread_create(&resolver->workers[i].thread,
				worker_thread, &resolver->workers[i]) != 0)
			break;

		resolver->running_threads++;
	}

	/* We can make do with the threads that we were able to start. */
	if (i < threads && git_mutex_lock(&resolver->lock) == 0) {
		resolver->active_workers = i;
		git_mutex_unlock(&resolver->lock);
	}
#endif

	return 0;
}

static void join_threads(git_packfile_resolver *resolver)
{
#ifdef GIT_THREADS
	size_t i;

	for (i = 1; i <= resolver->running_threads; i++)
		git_thread_join(&resolver->workers[i].thread, NULL);
#endif

	resolver->running_threads = 0;
}

/* Wait for the threads to finish, and return the first error from them. */
static int finish_threads(git_packfile_resolver *resolver)
{
	join_threads(resolver);

	if (resolver->error) {
		git_error_restore(resolver->error);
		resolver->error = NULL;
	}

	return resolver->error_code;
}

void git_packfile_resolver_stop(git_packfile_resolver *resolver)
{
	if (!resolver || !resolver->running_threads)
		return;

	if (git_mutex_lock(&resolver->lock) == 0) {
		stop_workers(resolver);
		git_mutex_unlock(&resolver->lock);
	}

	/* The caller may have its own error, so don't replace it. */
	join_threads(resolver);

	git_error_free(resolver->error);
	resolver->error = NULL;
}

/*
 * Make the entries that we've added available to the workers, and wake them
 * if there's something that they can do.
 */
static int publish_entries(git_packfile_resolver *resolver, bool finished)
{
	git_packfile_entry *entry, *base;
	struct late_base *late;
	size_t available, i;
	int error = 0;

	if (git_mutex_lock(&resolver->lock) != 0) {
		git_error_set(GIT_ERROR_THREAD, "could not lock resolver");
		return -1;
	}

	for (i = resolver->published_len; i < resolver->entries_len; i++) {
		entry = get_entry(resolver, i);
		resolver->published_position = entry->position + entry->compressed_size;

		if (entry->type != GIT_PACKFILE_OFS_DELTA)
			continue;

		base = get_entry(resolver, entry->base_idx);
		entry->next_delta = base->first_delta;
		base->first_delta = (uint32_t)i;

		if (base->state != ENTRY_CLOSED)
			continue;

		if ((late = git_array_alloc(resolver->late_bases)) == NULL) {
			error = -1;
			goto done;
		}

		late->entry_idx = entry->base_idx;
		late->position = entry->position;
		base->state = ENTRY_LATE;
	}

	resolver->published_len = resolver->entries_len;

	if (finished) {
		resolver->finished = true;
		resolver->root_limit = resolver->entries_len;
	}

	while (resolver->root_limit < resolver->entries_len &&
	       get_entry(resolver, resolver->root_limit)->position +
			resolver->opts.stream_delay <= resolver->published_position)
		resolver->root_limit++;

	/* Wake as many workers as can be useful. */
	available = (resolver->root_limit - resolver->next_root +
		ROOT_BATCH_SIZE - 1) / ROOT_BATCH_SIZE;

	for (i = resolver->next_late;
	     available < resolver->workers_len && has_late_base(resolver, i); i++)
		available++;

	for (i = 0; i < resolver->workers_len && available > 0; i++) {
		if (resolver->workers[i].waiting) {
			wake_worker(&resolver->workers[i]);
			available--;
		}
	}

done:
	git_mutex_unlock(&resolver->lock);
	return error;
}

int git_packfile_resolver_add(
	git_packfile_resolver *resolver,
	const git_packfile_entry *new_entry,
	const git_oid *base_id,
	git_object_size_t base_position)
{
	git_packfile_entry *entry;
	struct ref_delta *ref_delta;
	uint32_t entry_idx, base_idx = GIT_PACKFILE_NO_ENTRY;
	size_t block_idx;

	GIT_ASSERT_ARG(resolver);
	GIT_ASSERT_ARG(new_entry);

	/* Deltas cannot be added once we've resolved the packfile. */
	GIT_ASSERT(!resolver->finished ||
		(new_entry->type != GIT_PACKFILE_OFS_DELTA &&
		 new_entry->type != GIT_PACKFILE_REF_DELTA));

	/* Report any problem now, instead of downloading the remainder. */
	if (resolver->running_threads > 0 && git_atomic32_get(&resolver->stopped))
		return finish_threads(resolver);

	block_idx = resolver->entries_len / ENTRIES_PER_BLOCK;

	if (resolver->entries_len >= GIT_PACKFILE_NO_ENTRY ||
	    block_idx >= resolver->blocks_len) {
		git_error_set(GIT_ERROR_INDEXER, "too many objects");
		return -1;
	}

	/* The base must be before the delta, so there can be no cycles. */
	if (new_entry->type == GIT_PACKFILE_OFS_DELTA &&
	    find_entry(&base_idx, resolver, base_position) < 0)
		return -1;

	entry_idx = (uint32_t)resolver->entries_len;

	if (!resolver->blocks[block_idx]) {
		resolver->blocks[block_idx] = git__mallocarray(
			ENTRIES_PER_BLOCK, sizeof(git_packfile_entry));
		GIT_ERROR_CHECK_ALLOC(resolver->blocks[block_idx]);
	}

	if (new_entry->type == GIT_PACKFILE_REF_DELTA) {
		GIT_ASSERT_ARG(base_id);

		ref_delta = git_array_alloc(resolver->ref_deltas);
		GIT_ERROR_CHECK_ALLOC(ref_delta);

		git_oid_cpy(&ref_delta->base_id, base_id);
		ref_delta->entry_idx = entry_idx;
		git_atomic32_set(&ref_delta->claimed, 0);
	}

	entry = get_entry(resolver, entry_idx);
	memcpy(entry, new_entry, sizeof(git_packfile_entry));
	entry->base_idx = base_idx;
	entry->first_delta = GIT_PACKFILE_NO_ENTRY;
	entry->next_delta = GIT_PACKFILE_NO_ENTRY;
	entry->resolved_type = 0;
	entry->state = ENTRY_OPEN;

	resolver->entries_len++;

	if (resolver->finished || resolver->opts.no_background_start ||
	    resolver->opts.threads < 2 ||
	    (resolver->entries_len - resolver->published_len < PUBLISH_BATCH_SIZE &&
	     entry->position - resolver->published_position < resolver->opts.stream_delay))
		return 0;

	if (publish_entries(resolver, false) < 0)
		return -1;

	/* Once there's something to do, start resolving in the background. */
	if (!resolver->running_threads && resolver->root_limit > 0)
		return start_threads(resolver, resolver->opts.threads);

	return 0;
}

static int run_workers(git_packfile_resolver *resolver)
{
	git_object_size_t wanted_threads;
	int error;

	if (!resolver->running_threads) {
		if (resolver->next_root >= resolver->root_limit &&
		    resolver->next_late >= resolver->late_bases.size)
			return 0;

		/* Don't start threads that won't have much to do. */
		wanted_threads = 1 + resolver->published_position / CONTENT_PER_THREAD;

		if (start_threads(resolver, (size_t)min(wanted_threads,
				resolver->opts.threads)) < 0) {
			git_packfile_resolver_stop(resolver);
			return -1;
		}
	}

	worker_thread(&resolver->workers[0]);

	if ((error = finish_threads(resolver)) != 0)
		return error;

	/* Nothing is running; get ready to do this again if there's more. */
	git_atomic32_set(&resolver->stopped, 0);
	return 0;
}

/*
 * We can only use the ref deltas once we know about all of them. Set them up,
 * and find the ones with a base that was already resolved.
 */
static int prepare_ref_deltas(git_packfile_resolver *resolver)
{
	git_packfile_entry *entry;
	struct late_base *late;
	uint32_t deltas;
	size_t i;

	resolver->ref_deltas_ready = true;

	if (!resolver->ref_deltas.size)
		return 0;

	git__qsort_r(resolver->ref_deltas.ptr, resolver->ref_deltas.size,
		sizeof(struct ref_delta), ref_delta_cmp, NULL);

	if (!git_packfile_resolver_resolved(resolver))
		return 0;

	for (i = 0; i < resolver->entries_len; i++) {
		entry = get_entry(resolver, i);

		if (!entry->resolved_type)
			continue;

		deltas = GIT_PACKFILE_NO_ENTRY;
		take_ref_deltas(&deltas, resolver, (uint32_t)i);

		if (deltas == GIT_PACKFILE_NO_ENTRY)
			continue;

		late = git_array_alloc(resolver->late_bases);
		GIT_ERROR_CHECK_ALLOC(late);

		late->entry_idx = (uint32_t)i;
		late->position = entry->position;

		entry->first_delta = deltas;
		entry->state = ENTRY_LATE;
	}

	return 0;
}

int git_packfile_resolver_resolve(git_packfile_resolver *resolver)
{
	int error = -1;

	GIT_ASSERT_ARG(resolver);

	/* If the workers haven't started then we can do this in one pass. */
	if (!resolver->running_threads && !resolver->ref_deltas_ready &&
	    prepare_ref_deltas(resolver) < 0)
		return -1;

	if (publish_entries(resolver, true) < 0 ||
	    (error = run_workers(resolver)) != 0) {
		git_packfile_resolver_stop(resolver);
		return error;
	}

	if (!resolver->ref_deltas_ready) {
		if (prepare_ref_deltas(resolver) < 0)
			return -1;

		if ((error = run_workers(resolver)) != 0)
			return error;
	}

	return report_progress(resolver);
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
	size_t entry_idx)
{
	struct resolver_worker worker = {0};
	struct object_data *object = NULL;
	int error;

	GIT_ASSERT_ARG(entry_idx < resolver->entries_len &&
		get_entry(resolver, entry_idx)->resolved_type);

	if ((error = worker_init(&worker, resolver, 0)) < 0 ||
	    (error = load_object(&object, &worker, (uint32_t)entry_idx)) < 0)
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

const git_packfile_entry *git_packfile_resolver_entry(
	git_packfile_resolver *resolver,
	size_t entry_idx)
{
	return get_entry(resolver, entry_idx);
}

size_t git_packfile_resolver_entrycount(git_packfile_resolver *resolver)
{
	return resolver->entries_len;
}

size_t git_packfile_resolver_resolved(git_packfile_resolver *resolver)
{
	return (size_t)git_atomic_ssize_get(&resolver->resolved_objects);
}

size_t git_packfile_resolver_resolved_deltas(git_packfile_resolver *resolver)
{
	return (size_t)git_atomic_ssize_get(&resolver->resolved_deltas);
}

void git_packfile_resolver_free(git_packfile_resolver *resolver)
{
	size_t i;

	if (!resolver)
		return;

	git_packfile_resolver_stop(resolver);

	for (i = 0; resolver->workers && i < resolver->opts.threads; i++)
		worker_dispose(&resolver->workers[i]);

	for (i = 0; i < resolver->blocks_len; i++)
		git__free(resolver->blocks[i]);

	git__free(resolver->workers);
	git__free(resolver->blocks);
	git_array_clear(resolver->ref_deltas);
	git_array_clear(resolver->late_bases);
	git_mutex_free(&resolver->lock);
	git__free(resolver);
}
