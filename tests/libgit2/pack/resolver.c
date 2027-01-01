#include "clar_libgit2.h"

#include "array.h"
#include "futils.h"
#include "hash.h"
#include "indexer.h"
#include "odb.h"
#include "pack.h"
#include "packfile_resolver.h"
#include "posix.h"
#include "zstream.h"

/*
 * These tests create packfiles with deltas in various shapes, index them,
 * and then make sure that all the objects can be read.
 */

#define CONTENT_LEN 4096
#define INSERT_LEN 64
#define MAX_OBJECTS 4096

struct packed_object {
	git_object_size_t position;
	git_oid id;
	git_str content;
};

static git_str pack;
static git_array_t(struct packed_object) objects;
static uint32_t entry_count;
static uint32_t random_state;
static git_odb *odb;

extern size_t git_indexer__max_objects;

void test_pack_resolver__initialize(void)
{
	struct git_pack_header header = {0};

	git_str_init(&pack, 0);
	entry_count = 0;
	random_state = 42;
	odb = NULL;

	/* This doesn't grow, so that we can hold pointers to the objects. */
	git_array_init_to_size(objects, MAX_OBJECTS);
	cl_assert(objects.ptr);

	cl_git_pass(git_str_put(&pack, (const char *)&header, sizeof(header)));
	cl_git_pass(git_futils_mkdir_r("resolver/pack", 0777));
}

void test_pack_resolver__cleanup(void)
{
	size_t i;

	for (i = 0; i < objects.size; i++)
		git_str_dispose(&objects.ptr[i].content);

	git_array_clear(objects);
	git_str_dispose(&pack);
	git_odb_free(odb);
	odb = NULL;

	git_indexer__max_objects = UINT32_MAX;
	cl_git_pass(git_libgit2_opts(GIT_OPT_ENABLE_BACKGROUND_INDEXING, 1));

	cl_fixture_cleanup("resolver");
	cl_fixture_cleanup("bases");
}

static void append_random(git_str *out, size_t len)
{
	/* A simple LCG, since the data should not be compressible. */
	while (len--) {
		random_state = random_state * 1103515245 + 12345;
		cl_git_pass(git_str_putc(out, (char)(random_state >> 16)));
	}
}

static void hash_object(git_oid *out, const git_str *content, git_object_t type)
{
	git_object_id_options opts = GIT_OBJECT_ID_OPTIONS_INIT;

	opts.object_type = type;
	opts.oid_type = GIT_OID_SHA1;

	cl_git_pass(git_object_id_from_buffer(out, content->ptr, content->size, &opts));
}

static struct packed_object *add_object(git_str *content, git_object_t type)
{
	struct packed_object *object;

	cl_assert(objects.size < MAX_OBJECTS);
	object = git_array_alloc(objects);
	object->position = pack.size;
	object->content = *content;
	hash_object(&object->id, content, type);

	return object;
}

static void append_entry(
	git_object_t type,
	size_t declared_len,
	const void *base,
	size_t base_len,
	const git_str *data)
{
	unsigned char header[64];
	size_t header_len;
	git_str deflated = GIT_STR_INIT;

	cl_git_pass(git_packfile__object_header(&header_len, header, declared_len, type));
	cl_git_pass(git_zstream_deflatebuf(&deflated, data->ptr, data->size));
	cl_git_pass(git_str_put(&pack, (char *)header, header_len));

	if (base_len)
		cl_git_pass(git_str_put(&pack, base, base_len));

	cl_git_pass(git_str_put(&pack, deflated.ptr, deflated.size));

	git_str_dispose(&deflated);
	entry_count++;
}

static size_t append_object(const char *data, size_t len, git_object_t type)
{
	git_str content = GIT_STR_INIT;

	cl_git_pass(git_str_put(&content, data, len));
	add_object(&content, type);
	append_entry(type, len, NULL, 0, &content);

	return objects.size - 1;
}

static size_t append_random_blob(size_t len)
{
	git_str content = GIT_STR_INIT;

	append_random(&content, len);
	add_object(&content, GIT_OBJECT_BLOB);
	append_entry(GIT_OBJECT_BLOB, len, NULL, 0, &content);

	return objects.size - 1;
}

static void append_varint(git_str *out, size_t value)
{
	while (value >= 0x80) {
		cl_git_pass(git_str_putc(out, (char)(0x80 | (value & 0x7f))));
		value >>= 7;
	}

	cl_git_pass(git_str_putc(out, (char)value));
}

/* Create a delta that replaces the start of the base with new content. */
static void create_delta(git_str *delta, git_str *content, const git_str *base)
{
	size_t copy_len = base->size - INSERT_LEN;

	append_random(content, INSERT_LEN);

	append_varint(delta, base->size);
	append_varint(delta, base->size);
	cl_git_pass(git_str_putc(delta, INSERT_LEN));
	cl_git_pass(git_str_put(delta, content->ptr, INSERT_LEN));

	/* Copy instruction, with one byte of offset and two bytes of length */
	cl_assert(copy_len > 0 && copy_len < 0x10000);
	cl_git_pass(git_str_putc(delta, (char)(0x80 | 0x01 | 0x10 | 0x20)));
	cl_git_pass(git_str_putc(delta, INSERT_LEN));
	cl_git_pass(git_str_putc(delta, (char)(copy_len & 0xff)));
	cl_git_pass(git_str_putc(delta, (char)(copy_len >> 8)));

	cl_git_pass(git_str_put(content, base->ptr + INSERT_LEN, copy_len));
}

static size_t append_offset_delta(size_t base_idx)
{
	git_str delta = GIT_STR_INIT, content = GIT_STR_INIT;
	git_object_size_t offset;
	unsigned char encoded[16];
	size_t encoded_start = sizeof(encoded);

	create_delta(&delta, &content, &objects.ptr[base_idx].content);

	offset = pack.size - objects.ptr[base_idx].position;
	encoded[--encoded_start] = offset & 0x7f;

	while (offset >>= 7)
		encoded[--encoded_start] = 0x80 | (--offset & 0x7f);

	add_object(&content, GIT_OBJECT_BLOB);
	append_entry(GIT_PACKFILE_OFS_DELTA, delta.size,
		encoded + encoded_start, sizeof(encoded) - encoded_start, &delta);

	git_str_dispose(&delta);
	return objects.size - 1;
}

static size_t append_ref_delta(const git_oid *base_id, const git_str *base)
{
	git_str delta = GIT_STR_INIT, content = GIT_STR_INIT;

	create_delta(&delta, &content, base);
	add_object(&content, GIT_OBJECT_BLOB);
	append_entry(GIT_PACKFILE_REF_DELTA, delta.size,
		base_id->id, GIT_OID_SHA1_SIZE, &delta);

	git_str_dispose(&delta);
	return objects.size - 1;
}

static void finish_pack(void)
{
	struct git_pack_header header;
	unsigned char checksum[GIT_HASH_SHA1_SIZE];

	header.hdr_signature = htonl(PACK_SIGNATURE);
	header.hdr_version = htonl(2);
	header.hdr_entries = htonl(entry_count);
	memcpy(pack.ptr, &header, sizeof(header));

	cl_git_pass(git_hash_buf(checksum, pack.ptr, pack.size, GIT_HASH_ALGORITHM_SHA1));
	cl_git_pass(git_str_put(&pack, (char *)checksum, sizeof(checksum)));
}

static git_indexer *create_indexer(git_odb *base_odb, git_indexer_options *opts)
{
	git_indexer *indexer;
	git_indexer_options default_opts = GIT_INDEXER_OPTIONS_INIT;

	if (!opts)
		opts = &default_opts;

	opts->odb = base_odb;
	cl_git_pass(git_indexer_new(&indexer, "resolver/pack", opts));

	return indexer;
}

/* Provide the pack in chunks, as if we were downloading it. */
static int stream_pack(git_indexer *indexer, git_indexer_progress *stats)
{
	size_t position, len;
	int error = 0;

	for (position = 0; !error && position < pack.size; position += len) {
		len = min(4096, pack.size - position);
		error = git_indexer_append(indexer, pack.ptr + position, len, stats);
	}

	return error;
}

static void index_stream(git_odb *base_odb, size_t memory_limit, size_t delay)
{
	git_indexer *indexer = create_indexer(base_odb, NULL);
	git_indexer_progress stats = {0};

	git_indexer__set_limits(indexer, 8, memory_limit, delay);

	cl_git_pass(stream_pack(indexer, &stats));
	cl_assert_equal_i(entry_count, stats.received_objects);
	cl_git_pass(git_indexer_commit(indexer, &stats));

	cl_assert_equal_i(entry_count, stats.indexed_objects);
	cl_assert_equal_i(stats.total_deltas, stats.indexed_deltas);

	git_indexer_free(indexer);
}

static void index_pack(git_odb *base_odb, unsigned int threads, size_t memory_limit)
{
	git_indexer *indexer = create_indexer(base_odb, NULL);
	git_indexer_progress stats = {0};

	git_indexer__set_limits(indexer, threads, memory_limit, 0);

	cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size, &stats));
	cl_git_pass(git_indexer_commit(indexer, &stats));

	cl_assert_equal_i(entry_count, stats.total_objects);
	cl_assert_equal_i(entry_count, stats.received_objects);
	cl_assert_equal_i(entry_count, stats.indexed_objects);
	cl_assert_equal_i(stats.total_deltas, stats.indexed_deltas);

	git_indexer_free(indexer);
}

/* This hashes the objects that we read, so it will detect corruption. */
static void assert_objects_readable(void)
{
	git_odb *pack_odb;
	git_odb_object *object;
	size_t i;

	cl_git_pass(git_odb_open(&pack_odb, "resolver"));

	for (i = 0; i < objects.size; i++) {
		cl_git_pass(git_odb_read(&object, pack_odb, &objects.ptr[i].id));
		cl_assert_equal_sz(objects.ptr[i].content.size, git_odb_object_size(object));
		cl_assert_equal_i(0, memcmp(objects.ptr[i].content.ptr,
			git_odb_object_data(object), git_odb_object_size(object)));
		git_odb_object_free(object);
	}

	git_odb_free(pack_odb);
}

static void create_base_odb(void)
{
	cl_must_pass(p_mkdir("bases", 0777));

	cl_git_pass(git_odb_open(&odb, "bases"));
}

/* A few trees, with chains and siblings, using both types of deltas. */
static void create_forest(void)
{
	size_t root, base, chain, i, j;

	for (i = 0; i < 3; i++) {
		root = append_random_blob(CONTENT_LEN);

		for (chain = 0; chain < 30; chain++) {
			base = root;

			for (j = 0; j < 20; j++) {
				if (j % 3 == 1)
					base = append_ref_delta(&objects.ptr[base].id,
						&objects.ptr[base].content);
				else
					base = append_offset_delta(base);

				if (j % 5 == 0)
					append_offset_delta(base);
			}
		}
	}

	finish_pack();
}

void test_pack_resolver__single_thread(void)
{
	create_forest();
	index_pack(NULL, 1, 0);
	assert_objects_readable();
}

void test_pack_resolver__many_threads(void)
{
	create_forest();
	index_pack(NULL, 8, 0);
	assert_objects_readable();
}

void test_pack_resolver__single_thread_with_memory_limit(void)
{
	create_forest();
	index_pack(NULL, 1, 1);
	assert_objects_readable();
}

void test_pack_resolver__many_threads_with_memory_limit(void)
{
	create_forest();
	index_pack(NULL, 8, 1);
	assert_objects_readable();
}

static int cancel_when_resolving(const git_indexer_progress *stats, void *payload)
{
	GIT_UNUSED(payload);
	return (stats->indexed_objects > 10) ? 42 : 0;
}

/* With such a short delay, many bases are resolved before we see their deltas */
void test_pack_resolver__stream(void)
{
	create_forest();
	index_stream(NULL, 0, 1);
	assert_objects_readable();
}

void test_pack_resolver__stream_with_memory_limit(void)
{
	create_forest();
	index_stream(NULL, 1, 1);
	assert_objects_readable();
}

void test_pack_resolver__stream_with_delay(void)
{
	create_forest();
	index_stream(NULL, 0, 32 * 1024);
	assert_objects_readable();
}

void test_pack_resolver__stream_without_background_indexing(void)
{
	git_indexer *indexer;
	git_indexer_progress stats = {0};

	create_forest();

	cl_git_pass(git_libgit2_opts(GIT_OPT_ENABLE_BACKGROUND_INDEXING, 0));

	indexer = create_indexer(NULL, NULL);
	git_indexer__set_limits(indexer, 8, 0, 1);

	/* Nothing should be resolved until we commit. */
	cl_git_pass(stream_pack(indexer, &stats));
	cl_assert_equal_i(entry_count, stats.received_objects);
	cl_assert_equal_i(0, stats.indexed_objects);

	cl_git_pass(git_indexer_commit(indexer, &stats));
	cl_assert_equal_i(entry_count, stats.indexed_objects);
	git_indexer_free(indexer);

	assert_objects_readable();
}

void test_pack_resolver__stream_thin_pack(void)
{
	git_str base = GIT_STR_INIT;
	git_oid base_id;
	size_t delta, i;

	create_base_odb();

	append_random(&base, CONTENT_LEN);
	cl_git_pass(git_odb_write(&base_id, odb, base.ptr, base.size, GIT_OBJECT_BLOB));

	for (i = 0; i < 300; i++) {
		delta = append_ref_delta(&base_id, &base);
		append_offset_delta(delta);
		append_random_blob(CONTENT_LEN);
	}

	finish_pack();
	index_stream(odb, 0, 1);

	add_object(&base, GIT_OBJECT_BLOB);
	assert_objects_readable();
}

/* The error may be found while adding data, or it may be when committing. */
void test_pack_resolver__stream_with_invalid_delta(void)
{
	git_str delta = GIT_STR_INIT;
	git_indexer *indexer;
	size_t i;
	unsigned char offset;

	append_object("hello", 5, GIT_OBJECT_BLOB);
	append_varint(&delta, 1);
	append_varint(&delta, 1);
	offset = (unsigned char)(pack.size - objects.ptr[0].position);
	append_entry(GIT_PACKFILE_OFS_DELTA, delta.size, &offset, 1, &delta);

	for (i = 0; i < 1000; i++)
		append_random_blob(CONTENT_LEN);

	finish_pack();

	indexer = create_indexer(NULL, NULL);
	git_indexer__set_limits(indexer, 8, 0, 1);

	if (!stream_pack(indexer, NULL))
		cl_git_fail(git_indexer_commit(indexer, NULL));

	cl_assert_equal_i(GIT_ERROR_INDEXER, git_error_last()->klass);
	cl_assert(strstr(git_error_last()->message, "invalid delta") != NULL);

	cl_git_fail(git_indexer_append(indexer, "x", 1, NULL));
	cl_git_fail(git_indexer_commit(indexer, NULL));
	git_indexer_free(indexer);

	git_str_dispose(&delta);
}

void test_pack_resolver__stream_cancelled(void)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer *indexer;
	int error;

	create_forest();
	opts.progress_cb = cancel_when_resolving;

	indexer = create_indexer(NULL, &opts);
	git_indexer__set_limits(indexer, 8, 0, 1);

	if ((error = stream_pack(indexer, NULL)) == 0)
		error = git_indexer_commit(indexer, NULL);

	cl_assert_equal_i(42, error);
	git_indexer_free(indexer);
}

/* An interrupted download should stop the threads and clean up. */
void test_pack_resolver__stream_abandoned(void)
{
	git_indexer *indexer;

	create_forest();

	indexer = create_indexer(NULL, NULL);
	git_indexer__set_limits(indexer, 8, 0, 1);
	git_str_truncate(&pack, pack.size / 2);
	cl_git_pass(stream_pack(indexer, NULL));
	git_indexer_free(indexer);

	cl_must_pass(p_rmdir("resolver/pack"));
}

void test_pack_resolver__ref_delta_before_its_base(void)
{
	git_oid base_id;
	git_str base = GIT_STR_INIT;

	append_random(&base, CONTENT_LEN);
	hash_object(&base_id, &base, GIT_OBJECT_BLOB);

	append_ref_delta(&base_id, &base);
	append_offset_delta(0);
	append_object(base.ptr, base.size, GIT_OBJECT_BLOB);
	finish_pack();

	index_pack(NULL, 0, 0);
	assert_objects_readable();
	git_str_dispose(&base);
}

/* Blobs of this size aren't kept in memory, unless they have deltas. */
void test_pack_resolver__large_blobs(void)
{
	size_t base;
	git_str delta = GIT_STR_INIT, content = GIT_STR_INIT;

	base = append_random_blob(3 * 1024 * 1024);
	append_random_blob(0);

	/* This ref delta isn't known to need the large blob in advance. */
	append_varint(&delta, objects.ptr[base].content.size);
	append_varint(&delta, 256);
	cl_git_pass(git_str_putc(&delta, (char)(0x80 | 0x20)));
	cl_git_pass(git_str_putc(&delta, 1));

	cl_git_pass(git_str_put(&content, objects.ptr[base].content.ptr, 256));
	add_object(&content, GIT_OBJECT_BLOB);

	append_entry(GIT_PACKFILE_REF_DELTA, delta.size,
		objects.ptr[base].id.id, GIT_OID_SHA1_SIZE, &delta);
	finish_pack();

	index_pack(NULL, 0, 0);
	assert_objects_readable();
	git_str_dispose(&delta);
}

/*
 * The base of the second delta is the first delta's result, which we only
 * know about once we've found the base for the first.
 */
void test_pack_resolver__thin_pack(void)
{
	git_indexer *indexer;
	git_indexer_progress stats = {0};
	git_str base = GIT_STR_INIT, other_base = GIT_STR_INIT;
	git_oid base_id, other_base_id;
	size_t first;

	create_base_odb();

	append_random(&base, CONTENT_LEN);
	append_random(&other_base, CONTENT_LEN);
	cl_git_pass(git_odb_write(&base_id, odb, base.ptr, base.size, GIT_OBJECT_BLOB));
	cl_git_pass(git_odb_write(&other_base_id, odb,
		other_base.ptr, other_base.size, GIT_OBJECT_BLOB));

	first = append_ref_delta(&base_id, &base);
	append_ref_delta(&objects.ptr[first].id, &objects.ptr[first].content);
	append_ref_delta(&base_id, &base);
	append_ref_delta(&other_base_id, &other_base);
	append_offset_delta(3);
	finish_pack();

	indexer = create_indexer(odb, NULL);
	cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size, &stats));
	cl_git_pass(git_indexer_commit(indexer, &stats));
	cl_assert_equal_i(5, stats.indexed_objects);
	cl_assert_equal_i(2, stats.local_objects);
	git_indexer_free(indexer);

	/* The bases should now be in the packfile as well. */
	add_object(&base, GIT_OBJECT_BLOB);
	add_object(&other_base, GIT_OBJECT_BLOB);
	assert_objects_readable();
}

static void assert_commit_fails(git_odb *base_odb, git_indexer_options *opts)
{
	git_indexer *indexer = create_indexer(base_odb, opts);

	cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size, NULL));
	cl_git_fail(git_indexer_commit(indexer, NULL));
	cl_assert_equal_i(GIT_ERROR_INDEXER, git_error_last()->klass);
	git_indexer_free(indexer);

	/* We should not leave anything behind. */
	cl_must_pass(p_rmdir("resolver/pack"));
}

void test_pack_resolver__thin_pack_with_missing_base(void)
{
	git_str base = GIT_STR_INIT;
	git_oid base_id;

	create_base_odb();

	append_random(&base, CONTENT_LEN);
	hash_object(&base_id, &base, GIT_OBJECT_BLOB);

	append_ref_delta(&base_id, &base);
	finish_pack();

	assert_commit_fails(odb, NULL);
	git_str_dispose(&base);
}

void test_pack_resolver__duplicate_objects(void)
{
	append_object("hello", 5, GIT_OBJECT_BLOB);
	append_object("hello", 5, GIT_OBJECT_BLOB);
	finish_pack();

	assert_commit_fails(NULL, NULL);
}

void test_pack_resolver__invalid_delta(void)
{
	git_str delta = GIT_STR_INIT;
	unsigned char offset;

	append_object("hello", 5, GIT_OBJECT_BLOB);

	/* The size of the base is incorrect. */
	append_varint(&delta, 6);
	append_varint(&delta, 1);
	cl_git_pass(git_str_putc(&delta, 1));
	cl_git_pass(git_str_putc(&delta, 'x'));

	offset = (unsigned char)(pack.size - objects.ptr[0].position);
	append_entry(GIT_PACKFILE_OFS_DELTA, delta.size, &offset, 1, &delta);
	finish_pack();

	assert_commit_fails(NULL, NULL);
	git_str_dispose(&delta);
}

void test_pack_resolver__empty_delta(void)
{
	git_str delta = GIT_STR_INIT;
	unsigned char offset;

	append_object("hello", 5, GIT_OBJECT_BLOB);
	offset = (unsigned char)(pack.size - objects.ptr[0].position);
	append_entry(GIT_PACKFILE_OFS_DELTA, 0, &offset, 1, &delta);
	finish_pack();

	assert_commit_fails(NULL, NULL);
}

/* An error on one thread should stop all of them, and be reported. */
void test_pack_resolver__invalid_delta_with_many_threads(void)
{
	git_str delta = GIT_STR_INIT;
	git_indexer *indexer;
	size_t root, i;

	root = append_random_blob(CONTENT_LEN);

	for (i = 0; i < 2000; i++)
		append_offset_delta(i % 40 ? objects.size - 1 : root);

	append_varint(&delta, 1);
	append_varint(&delta, 1);
	append_entry(GIT_PACKFILE_REF_DELTA, delta.size,
		objects.ptr[1000].id.id, GIT_OID_SHA1_SIZE, &delta);
	finish_pack();

	indexer = create_indexer(NULL, NULL);
	git_indexer__set_limits(indexer, 8, 0, 0);
	cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size, NULL));
	cl_git_fail(git_indexer_commit(indexer, NULL));
	cl_assert_equal_i(GIT_ERROR_INDEXER, git_error_last()->klass);
	cl_assert(strstr(git_error_last()->message, "invalid delta") != NULL);
	git_indexer_free(indexer);

	git_str_dispose(&delta);
}

void test_pack_resolver__cancel(void)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer *indexer;

	create_forest();

	opts.progress_cb = cancel_when_resolving;

	indexer = create_indexer(NULL, &opts);
	git_indexer__set_limits(indexer, 8, 0, 0);
	cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size, NULL));
	cl_git_fail_with(42, git_indexer_commit(indexer, NULL));
	git_indexer_free(indexer);
}

/* Connectivity */

static void append_commit(const char *tree_id)
{
	git_str content = GIT_STR_INIT;

	cl_git_pass(git_str_printf(&content,
		"tree %s\n"
		"author A <a@example.com> 1 +0000\n"
		"committer A <a@example.com> 1 +0000\n"
		"\n"
		"message\n", tree_id));
	append_object(content.ptr, content.size, GIT_OBJECT_COMMIT);
	git_str_dispose(&content);
}

#define EMPTY_TREE_ID "4b825dc642cb6eb9a060e54bf8d69288fbee4904"

void test_pack_resolver__verify(void)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer *indexer;

	append_commit(EMPTY_TREE_ID);
	append_object("", 0, GIT_OBJECT_TREE);
	finish_pack();

	opts.verify = 1;
	indexer = create_indexer(NULL, &opts);
	cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size, NULL));
	cl_git_pass(git_indexer_commit(indexer, NULL));
	git_indexer_free(indexer);

	assert_objects_readable();
}

static void append_random_tree(size_t entries)
{
	git_str content = GIT_STR_INIT;
	size_t i;

	for (i = 0; i < entries; i++) {
		cl_git_pass(git_str_printf(&content, "100644 %06" PRIuZ, i));
		cl_git_pass(git_str_putc(&content, '\0'));
		append_random(&content, GIT_OID_SHA1_SIZE);
	}

	append_object(content.ptr, content.size, GIT_OBJECT_TREE);
	git_str_dispose(&content);
}

/* The threads record what each tree refers to until they're stopped. */
void test_pack_resolver__verify_abandoned(void)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer *indexer;
	size_t i;

	for (i = 0; i < 32; i++)
		append_random_tree(2000);

	finish_pack();
	opts.verify = 1;

	/* Free the indexer while there's still work to do. */
	for (i = 0; i < 10; i++) {
		indexer = create_indexer(NULL, &opts);
		git_indexer__set_limits(indexer, 8, 0, 1);
		cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size / 2, NULL));
		git_indexer_free(indexer);
	}

	cl_must_pass(p_rmdir("resolver/pack"));
}

void test_pack_resolver__verify_root_commit_without_tree(void)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;

	append_commit(EMPTY_TREE_ID);
	finish_pack();

	opts.verify = 1;
	assert_commit_fails(NULL, &opts);
}

void test_pack_resolver__verify_uses_object_database(void)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer *indexer;
	git_oid id;

	create_base_odb();
	cl_git_pass(git_odb_write(&id, odb, "", 0, GIT_OBJECT_TREE));

	append_commit(EMPTY_TREE_ID);
	finish_pack();

	opts.verify = 1;
	indexer = create_indexer(odb, &opts);
	cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size, NULL));
	cl_git_pass(git_indexer_commit(indexer, NULL));
	git_indexer_free(indexer);
}

/* We don't look for the things that a known object references. */
void test_pack_resolver__verify_ignores_known_objects(void)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer *indexer;
	git_oid id;

	create_base_odb();
	append_commit(EMPTY_TREE_ID);
	cl_git_pass(git_odb_write(&id, odb, objects.ptr[0].content.ptr,
		objects.ptr[0].content.size, GIT_OBJECT_COMMIT));
	finish_pack();

	opts.verify = 1;
	indexer = create_indexer(odb, &opts);
	cl_git_pass(git_indexer_append(indexer, pack.ptr, pack.size, NULL));
	cl_git_pass(git_indexer_commit(indexer, NULL));
	git_indexer_free(indexer);
}

/* Problems that are detected by the parser */

static void assert_append_fails(size_t chunk_len)
{
	git_indexer *indexer = create_indexer(NULL, NULL);
	size_t position, len;
	int error = 0;

	for (position = 0; !error && position < pack.size; position += len) {
		len = min(chunk_len, pack.size - position);
		error = git_indexer_append(indexer, pack.ptr + position, len, NULL);
	}

	cl_git_fail(error);
	cl_assert_equal_i(GIT_ERROR_INDEXER, git_error_last()->klass);

	/* Once we've failed, we continue to do so. */
	cl_git_fail(git_indexer_append(indexer, "x", 1, NULL));
	cl_git_fail(git_indexer_commit(indexer, NULL));
	git_indexer_free(indexer);
}

void test_pack_resolver__object_size_mismatch(void)
{
	git_str content = GIT_STR_INIT;

	cl_git_pass(git_str_puts(&content, "hello"));
	append_entry(GIT_OBJECT_BLOB, 4, NULL, 0, &content);
	finish_pack();
	assert_append_fails(SIZE_MAX);
	assert_append_fails(1);

	git_str_truncate(&pack, sizeof(struct git_pack_header));
	entry_count = 0;
	append_entry(GIT_OBJECT_BLOB, 6, NULL, 0, &content);
	finish_pack();
	assert_append_fails(SIZE_MAX);
	assert_append_fails(1);

	git_str_dispose(&content);
}

void test_pack_resolver__invalid_type(void)
{
	/* An entry with type 5, which is reserved, and size 0 */
	cl_git_pass(git_str_putc(&pack, 0x50));
	entry_count = 1;
	finish_pack();
	assert_append_fails(SIZE_MAX);
}

void test_pack_resolver__invalid_base_offset(void)
{
	git_str delta = GIT_STR_INIT;
	unsigned char offset = 1;

	append_object("hello", 5, GIT_OBJECT_BLOB);
	cl_git_pass(git_str_puts(&delta, "delta"));
	append_entry(GIT_PACKFILE_OFS_DELTA, delta.size, &offset, 1, &delta);
	finish_pack();
	assert_append_fails(SIZE_MAX);

	git_str_dispose(&delta);
}

void test_pack_resolver__trailing_data(void)
{
	append_object("hello", 5, GIT_OBJECT_BLOB);
	finish_pack();
	cl_git_pass(git_str_puts(&pack, "trailing data"));
	assert_append_fails(SIZE_MAX);

	/* Split the trailer, with garbage following it in the last chunk. */
	assert_append_fails(pack.size - 20);
}

void test_pack_resolver__too_many_objects(void)
{
	append_object("hello", 5, GIT_OBJECT_BLOB);
	append_object("world", 5, GIT_OBJECT_BLOB);
	finish_pack();

	git_indexer__max_objects = 1;
	assert_append_fails(SIZE_MAX);
}

/* Read from the packfile in memory; fail for the entry at this position */
static git_object_size_t unreadable_position;

static int read_entry_cb(
	void *buf,
	size_t len,
	const git_packfile_entry *entry,
	git_object_size_t offset,
	size_t worker_idx,
	void *payload)
{
	GIT_UNUSED(worker_idx);
	GIT_UNUSED(payload);

	if (entry->position == unreadable_position) {
		git_error_set(GIT_ERROR_ODB, "could not read entry");
		return GIT_ELOCKED;
	}

	memcpy(buf, pack.ptr + entry->position + entry->header_size + offset, len);
	return 0;
}

/* The caller should get the error that reading gave, wherever it happens. */
void test_pack_resolver__read_error(void)
{
	git_packfile_resolver_options opts = {0};
	git_packfile_resolver *resolver;
	git_packfile_entry entries[3];
	size_t header_len, i, j;
	unsigned char header[64];

	memset(entries, 0, sizeof(entries));

	append_random_blob(CONTENT_LEN);
	entries[1].position = pack.size;
	append_offset_delta(0);
	entries[2].position = pack.size;
	append_random_blob(5 * 1024 * 1024);

	entries[0].position = objects.ptr[0].position;
	entries[0].type = entries[2].type = GIT_OBJECT_BLOB;
	entries[0].size = CONTENT_LEN;
	entries[2].size = 5 * 1024 * 1024;

	/* The delta: two lengths, an insert and a copy; its offset is 2 bytes */
	entries[1].type = GIT_PACKFILE_OFS_DELTA;
	entries[1].size = 2 + 2 + 1 + INSERT_LEN + 4;

	for (i = 0; i < 3; i++) {
		cl_git_pass(git_packfile__object_header(&header_len, header,
			(size_t)entries[i].size, entries[i].type));
		entries[i].header_size = (uint8_t)(header_len + (i == 1 ? 2 : 0));
		entries[i].compressed_size =
			(i < 2 ? entries[i + 1].position : pack.size) - entries[i].position;
	}

	opts.read_entry = read_entry_cb;
	opts.entries = 3;

	/* The final time, nothing fails */
	for (i = 0; i <= 3; i++) {
		unreadable_position = (i < 3) ? entries[i].position : 0;

		cl_git_pass(git_packfile_resolver_new(&resolver, GIT_OID_SHA1, &opts));

		for (j = 0; j < 3; j++)
			cl_git_pass(git_packfile_resolver_add(resolver,
				&entries[j], NULL, entries[0].position));

		cl_assert_equal_i(i < 3 ? GIT_ELOCKED : 0,
			git_packfile_resolver_resolve(resolver));

		git_packfile_resolver_free(resolver);
	}
}
