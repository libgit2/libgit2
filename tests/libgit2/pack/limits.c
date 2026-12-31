#include "clar_libgit2.h"

#include <git2.h>
#include "futils.h"
#include "posix.h"
#include "pack.h"

static size_t original_max_object_size = 0;

void test_pack_limits__initialize(void)
{
	cl_git_pass(git_libgit2_opts(GIT_OPT_GET_PACK_MAX_OBJECT_SIZE, &original_max_object_size));
}

void test_pack_limits__cleanup(void)
{
	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_PACK_MAX_OBJECT_SIZE, original_max_object_size));
}

void test_pack_limits__max_object_size(void)
{
	git_indexer *idx;
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer_progress stats = { 0 };
	git_str pack = GIT_STR_INIT;

	cl_git_pass(git_futils_readbuffer(&pack, cl_fixture("delta_100mb.pack")));

	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_PACK_MAX_OBJECT_SIZE, (size_t)42 * 1024 * 1024));

	cl_git_pass(git_indexer_new(&idx, ".", &opts));

	cl_git_pass(git_indexer_append(idx, pack.ptr, pack.size, &stats));
	cl_git_fail(git_indexer_commit(idx, &stats));

	git_indexer_free(idx);
	git_str_dispose(&pack);
}

void test_pack_limits__max_base_object_size(void)
{
	git_rawobj obj = { 0 };
	struct git_pack_file *pack;
	off64_t offset = 12;
	int error;

	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_PACK_MAX_OBJECT_SIZE, 300));
	cl_git_pass(git_packfile_alloc(&pack, cl_fixture("testrepo/.gitted/objects/pack/pack-a81e489679b7d3418f9ab594bda8ceb37dd4c695.pack"), GIT_OID_SHA1));

	error = git_packfile_unpack(&obj, pack, &offset);

	git__free(obj.data);
	git_packfile_free(pack, false);
	cl_git_fail(error);
	cl_assert_equal_s("failed to inflate pack object: overly large object", git_error_last()->message);
}

void test_pack_limits__max_base_object_size_indexer(void)
{
	git_indexer *idx;
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer_progress stats = { 0 };
	git_str pack = GIT_STR_INIT;
	int error;

	cl_git_pass(git_futils_readbuffer(&pack, cl_fixture("testrepo/.gitted/objects/pack/pack-a81e489679b7d3418f9ab594bda8ceb37dd4c695.pack")));

	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_PACK_MAX_OBJECT_SIZE, 300));
	cl_git_pass(git_indexer_new(&idx, ".", &opts));

	error = git_indexer_append(idx, pack.ptr, pack.size, &stats);
	if (!error)
		error = git_indexer_commit(idx, &stats);

	cl_git_fail(error);
	cl_assert_equal_s("object too large", git_error_last()->message);

	git_indexer_free(idx);
	git_str_dispose(&pack);
}


static void packlimit_put_be32(unsigned char *out, uint32_t value)
{
	out[0] = (unsigned char)((value >> 24) & 0xff);
	out[1] = (unsigned char)((value >> 16) & 0xff);
	out[2] = (unsigned char)((value >> 8) & 0xff);
	out[3] = (unsigned char)(value & 0xff);
}

static void packlimit_write(const char *path, const void *data, size_t len)
{
	int fd = p_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

	cl_assert(fd >= 0);
	cl_assert_equal_i(0, p_write(fd, data, len));
	p_close(fd);
}

static void packlimit_prepare(
	const char *dir,
	const git_str *pack,
	const git_str *idx,
	uint32_t large_offset_index)
{
	git_str path = GIT_STR_INIT, out = GIT_STR_INIT;
	size_t num_objects, offset_table;

	cl_git_pass(git_futils_mkdir(dir, 0777, GIT_MKDIR_PATH));

	/* Objects directory layout: <dir>/pack holds the pack files. */
	cl_git_pass(git_str_joinpath(&path, dir, "pack"));
	cl_git_pass(git_futils_mkdir(path.ptr, 0777, GIT_MKDIR_PATH));

	cl_git_pass(git_str_joinpath(&path, dir, "pack/pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.pack"));
	packlimit_write(path.ptr, pack->ptr, pack->size);

	cl_git_pass(git_str_put(&out, idx->ptr, idx->size));

	num_objects = ((uint32_t)(unsigned char)idx->ptr[8 + 255 * 4] << 24) |
		((uint32_t)(unsigned char)idx->ptr[8 + 255 * 4 + 1] << 16) |
		((uint32_t)(unsigned char)idx->ptr[8 + 255 * 4 + 2] << 8) |
		(uint32_t)(unsigned char)idx->ptr[8 + 255 * 4 + 3];
	cl_assert(num_objects > 0);

	offset_table = 8 + 256 * 4 + num_objects * (24);
	cl_assert(offset_table + 4 <= out.size - 40);

	cl_git_pass(git_str_joinpath(&path, dir, "pack/pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.idx"));

	if (large_offset_index) {
		packlimit_put_be32(
			(unsigned char *)out.ptr + offset_table, large_offset_index);
	}

	packlimit_write(path.ptr, out.ptr, out.size);
	git_str_dispose(&out);
	git_str_dispose(&path);
}

void test_pack_limits__large_offset_entry_out_of_bounds(void)
{
	git_str pack = GIT_STR_INIT, idx = GIT_STR_INIT;
	git_odb *odb = NULL;
	git_odb_object *object = NULL;
	git_oid oid;
	uint32_t large_offsets[] = { 0x0fffffffu, 184886115u };
	char dir[64];
	size_t i;

	cl_git_pass(git_futils_readbuffer(&pack, cl_fixture(
		"testrepo/.gitted/objects/pack/pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.pack")));
	cl_git_pass(git_futils_readbuffer(&idx, cl_fixture(
		"testrepo/.gitted/objects/pack/pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.idx")));

	/* The control tree keeps the index exactly as shipped. */
	packlimit_prepare("packlimit-control", &pack, &idx, 0);

	cl_git_pass(git_oid_from_raw(&oid,
		(const unsigned char *)idx.ptr + 8 + 256 * 4, GIT_OID_SHA1));

	cl_git_pass(git_odb_open(&odb, "packlimit-control"));
	cl_git_pass(git_odb_read(&object, odb, &oid));
	git_odb_object_free(object);
	git_odb_free(odb);

	/* The other trees declare a large offset whose slot is not present in
	 * the index at all: the entry must be rejected, not read from whatever
	 * address the arithmetic happens to produce. */
	for (i = 0; i < ARRAY_SIZE(large_offsets); i++) {
		p_snprintf(dir, sizeof(dir), "packlimit-largeoffset%u", (unsigned int)i);
		packlimit_prepare(dir, &pack, &idx, 0x80000000u | large_offsets[i]);

		object = NULL;
		odb = NULL;
		cl_git_pass(git_odb_open(&odb, dir));
		cl_git_fail_with(GIT_ENOTFOUND, git_odb_read(&object, odb, &oid));
		git_odb_object_free(object);
		git_odb_free(odb);
	}

	git_str_dispose(&pack);
	git_str_dispose(&idx);
}

void test_pack_limits__huge_object_offset_out_of_bounds(void)
{
	git_str pack = GIT_STR_INIT, idx = GIT_STR_INIT, patched = GIT_STR_INIT;
	git_str path = GIT_STR_INIT;
	git_odb *odb = NULL;
	git_odb_object *object = NULL;
	git_oid oid;
	unsigned char huge[8] = { 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xf8 };
	size_t len, num_objects, offset_table;

	cl_git_pass(git_futils_readbuffer(&pack, cl_fixture(
		"testrepo/.gitted/objects/pack/pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.pack")));
	cl_git_pass(git_futils_readbuffer(&idx, cl_fixture(
		"testrepo/.gitted/objects/pack/pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.idx")));

	len = idx.size;
	cl_assert(len > 40);

	num_objects = ((uint32_t)(unsigned char)idx.ptr[8 + 255 * 4] << 24) |
		((uint32_t)(unsigned char)idx.ptr[8 + 255 * 4 + 1] << 16) |
		((uint32_t)(unsigned char)idx.ptr[8 + 255 * 4 + 2] << 8) |
		(uint32_t)(unsigned char)idx.ptr[8 + 255 * 4 + 3];
	offset_table = 8 + 256 * 4 + num_objects * 24;

	/* Keep the index image, add one slot to the large-offset table in front
	 * of the trailer and point the first entry at it.  Its value is a
	 * perfectly readable 64 bit number that no pack could ever contain. */
	cl_git_pass(git_str_put(&patched, idx.ptr, len - 40));
	cl_git_pass(git_str_put(&patched, (const char *)huge, sizeof(huge)));
	cl_git_pass(git_str_put(&patched, (const char *)idx.ptr + len - 40, 40));
	packlimit_put_be32((unsigned char *)patched.ptr + offset_table, 0x80000000u);

	cl_git_pass(git_futils_mkdir("packlimit-hugeoffset", 0777, GIT_MKDIR_PATH));
	cl_git_pass(git_str_joinpath(&path, "packlimit-hugeoffset", "pack"));
	cl_git_pass(git_futils_mkdir(path.ptr, 0777, GIT_MKDIR_PATH));
	cl_git_pass(git_str_joinpath(&path, "packlimit-hugeoffset",
		"pack/pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.pack"));
	packlimit_write(path.ptr, pack.ptr, pack.size);
	cl_git_pass(git_str_joinpath(&path, "packlimit-hugeoffset",
		"pack/pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.idx"));
	packlimit_write(path.ptr, patched.ptr, patched.size);

	cl_git_pass(git_oid_from_raw(&oid,
		(const unsigned char *)idx.ptr + 8 + 256 * 4, GIT_OID_SHA1));

	cl_git_pass(git_odb_open(&odb, "packlimit-hugeoffset"));

	/* Prime the pack window cache with a legitimate object first: the
	 * crafted offset below is only ever compared against an already open
	 * window, so without this the read would just try to map the pack at
	 * the absurd offset and fail before any offset arithmetic matters. */
	if (num_objects > 1) {
		git_oid other;

		cl_git_pass(git_oid_from_raw(&other,
			(const unsigned char *)idx.ptr + 8 + 256 * 4 + GIT_OID_SHA1_SIZE,
			GIT_OID_SHA1));
		cl_git_pass(git_odb_read(&object, odb, &other));
		git_odb_object_free(object);
		object = NULL;
	}

	/* The only security-relevant requirement is that the read is refused
	 * instead of dereferencing the wrapped offset; which error the refusal
	 * carries is an implementation detail. */
	cl_git_fail(git_odb_read(&object, odb, &oid));
	git_odb_object_free(object);
	git_odb_free(odb);

	git_str_dispose(&path);
	git_str_dispose(&patched);
	git_str_dispose(&pack);
	git_str_dispose(&idx);
}
