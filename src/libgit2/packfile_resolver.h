/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_packfile_resolver_h__
#define INCLUDE_packfile_resolver_h__

#include "git2_util.h"

#include "oid.h"

/*
 * The packfile resolver calculates the IDs (and types) of all the objects
 * in a packfile, applying deltas to do so. Add each entry in the packfile,
 * in order - most likely from the `git_packfile_parser` callbacks - and
 * then resolve them. Entries are resolved by several threads; when there
 * are enough entries, this begins in the background as they're being added.
 */
typedef struct git_packfile_resolver git_packfile_resolver;

/* There is no such entry, or it's not (yet) known */
#define GIT_PACKFILE_NO_ENTRY UINT32_MAX

typedef struct {
	/* Position of the entry in the packfile */
	git_object_size_t position;

	/* Inflated size of the entry; for deltas, this is the delta's size */
	git_object_size_t size;

	/* Size of the entry in the packfile, including its header */
	git_object_size_t compressed_size;

	uint32_t crc32;

	/* Index of the entry that this is a delta of */
	uint32_t base_idx;

	/* List of the deltas of this entry; for use by the resolver */
	uint32_t first_delta;
	uint32_t next_delta;

	uint8_t header_size;

	/* The `git_object_t` in the packfile, which may be a delta */
	uint8_t type;

	/* The `git_object_t` of the object itself, or 0 when unresolved */
	uint8_t resolved_type;

	/* For use by the resolver */
	uint8_t state;

	/* The object ID, once resolved */
	git_oid id;
} git_packfile_entry;

typedef struct {
	/*
	 * Read exactly `len` bytes of the compressed contents of an entry,
	 * beginning `offset` bytes after the entry's header. Entries must be
	 * readable before they're added, and until the resolver is stopped or
	 * freed. An entry is always read in order, from the beginning.
	 * Returns 0, or a negative error code.
	 *
	 * This is called from many threads at once; `worker_idx` is unique
	 * among the concurrent callers, and less than
	 * `git_packfile_resolver_threads`.
	 */
	int (*read_entry)(
		void *buf,
		size_t len,
		const git_packfile_entry *entry,
		git_object_size_t offset,
		size_t worker_idx,
		void *callback_data);

	/* Number of entries in the packfile, excluding any added bases. */
	uint32_t entries;

	/* Number of threads to use; 0 to select this automatically. */
	unsigned int threads;

	/*
	 * Don't resolve entries as they're being added; wait until
	 * `git_packfile_resolver_resolve` is called.
	 */
	unsigned int no_background_start : 1;

	/*
	 * Approximate limit for the memory used by objects that are waiting
	 * for their deltas to be resolved; 0 to select this automatically.
	 */
	size_t memory_limit;

	/*
	 * When resolving in the background, the distance to stay behind the
	 * last entry, in bytes; 0 for the default. Deltas are usually near to
	 * their base, so this avoids loading a base several times.
	 */
	size_t stream_delay;

	/*
	 * Called when each object is resolved, with its contents. The `data`
	 * is `NULL` for large blobs, which are not kept in memory. This is
	 * called from many threads at once; `worker_idx` is unique among the
	 * concurrent callers, and less than `git_packfile_resolver_threads`.
	 */
	int (*object_resolved)(
		const git_packfile_entry *entry,
		const void *data,
		size_t len,
		size_t worker_idx,
		void *callback_data);

	/*
	 * Called periodically with the total number of objects and deltas
	 * that have been resolved. This is only called on the thread that
	 * called `git_packfile_resolver_resolve`. Return non-zero to stop.
	 */
	int (*progress)(size_t objects, size_t deltas, void *callback_data);

	void *callback_data;
} git_packfile_resolver_options;

int git_packfile_resolver_new(
	git_packfile_resolver **out,
	git_oid_t oid_type,
	const git_packfile_resolver_options *opts);

/* The maximum number of threads that will be used. */
size_t git_packfile_resolver_threads(git_packfile_resolver *resolver);

/*
 * Add an entry to the resolver; entries must be added in order of their
 * position in the packfile. The `base_id` is only used for ref deltas, and
 * the `base_position` is only used for offset deltas.
 *
 * This may start resolving entries in the background, and will return any
 * error from doing so, including the return value from `object_resolved`.
 */
int git_packfile_resolver_add(
	git_packfile_resolver *resolver,
	const git_packfile_entry *entry,
	const git_oid *base_id,
	git_object_size_t base_position);

/*
 * Resolve the remaining entries. Once this is called, the only entries that
 * can be added are bases for ref deltas.
 *
 * Ref deltas are not resolved when their base is not in the packfile. This
 * is not an error; use `git_packfile_resolver_next_missing` to find them.
 * This can be called again once their bases are added.
 */
int git_packfile_resolver_resolve(git_packfile_resolver *resolver);

/* Stop any background threads, abandoning the entries. */
void git_packfile_resolver_stop(git_packfile_resolver *resolver);

/*
 * Iterate the IDs of the bases of the unresolved ref deltas. The `iter`
 * should start at 0. Returns `GIT_ITEROVER` when there are no more.
 */
int git_packfile_resolver_next_missing(
	const git_oid **out,
	size_t *iter,
	git_packfile_resolver *resolver);

/*
 * Load the contents of a resolved object. This must not be called while
 * objects are being resolved. The caller must `git__free` the data.
 */
int git_packfile_resolver_load(
	void **out,
	size_t *out_len,
	git_packfile_resolver *resolver,
	size_t entry_idx);

/* The entries, in the order that they were added. */
const git_packfile_entry *git_packfile_resolver_entry(
	git_packfile_resolver *resolver,
	size_t entry_idx);
size_t git_packfile_resolver_entrycount(git_packfile_resolver *resolver);

/* The number of entries that are resolved, and how many of them are deltas. */
size_t git_packfile_resolver_resolved(git_packfile_resolver *resolver);
size_t git_packfile_resolver_resolved_deltas(git_packfile_resolver *resolver);

void git_packfile_resolver_free(git_packfile_resolver *resolver);

#endif
