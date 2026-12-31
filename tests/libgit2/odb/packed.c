#include "clar_libgit2.h"
#include "futils.h"
#include "odb.h"
#include "pack_data.h"

static git_odb *_odb;

void test_odb_packed__initialize(void)
{
    cl_git_pass(git_odb_open_ext(&_odb, cl_fixture("testrepo.git/objects"), NULL));
}

void test_odb_packed__cleanup(void)
{
	git_odb_free(_odb);
	_odb = NULL;
}

void test_odb_packed__mass_read(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(packed_objects); ++i) {
		git_oid id;
		git_odb_object *obj;

		cl_git_pass(git_oid_from_string(&id, packed_objects[i], GIT_OID_SHA1));
		cl_assert(git_odb_exists(_odb, &id) == 1);
		cl_git_pass(git_odb_read(&obj, _odb, &id));

		git_odb_object_free(obj);
	}
}

void test_odb_packed__read_header_0(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(packed_objects); ++i) {
		git_oid id;
		git_odb_object *obj;
		size_t len;
		git_object_t type;

		cl_git_pass(git_oid_from_string(&id, packed_objects[i], GIT_OID_SHA1));

		cl_git_pass(git_odb_read(&obj, _odb, &id));
		cl_git_pass(git_odb_read_header(&len, &type, _odb, &id));

		cl_assert(obj->cached.size == len);
		cl_assert(obj->cached.type == type);

		git_odb_object_free(obj);
	}
}

void test_odb_packed__read_header_1(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(loose_objects); ++i) {
		git_oid id;
		git_odb_object *obj;
		size_t len;
		git_object_t type;

		cl_git_pass(git_oid_from_string(&id, loose_objects[i], GIT_OID_SHA1));

		cl_assert(git_odb_exists(_odb, &id) == 1);

		cl_git_pass(git_odb_read(&obj, _odb, &id));
		cl_git_pass(git_odb_read_header(&len, &type, _odb, &id));

		cl_assert(obj->cached.size == len);
		cl_assert(obj->cached.type == type);

		git_odb_object_free(obj);
	}
}


/*
 * Packfile with two objects: the blob "hello\n" and a REF_DELTA against
 * it that produces "hello world\n".
 */
static const unsigned char delta_pack[] = {
  0x50, 0x41, 0x43, 0x4b, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
  0x36, 0x78, 0x9c, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0xe7, 0x02, 0x00, 0x08,
  0x4b, 0x02, 0x1f, 0x7c, 0xce, 0x01, 0x36, 0x25, 0x03, 0x0b, 0xa8, 0xdb,
  0xa9, 0x06, 0xf7, 0x56, 0x96, 0x7f, 0x9e, 0x9c, 0xa3, 0x94, 0x46, 0x4a,
  0x78, 0x9c, 0x63, 0xe3, 0x99, 0xc0, 0xca, 0xae, 0x50, 0x9e, 0x5f, 0x94,
  0x93, 0xc2, 0x05, 0x00, 0x10, 0x90, 0x03, 0x01, 0x78, 0xcd, 0x31, 0xaa,
  0x20, 0x37, 0x61, 0x3d, 0x37, 0xad, 0x7f, 0xff, 0x9d, 0x99, 0x8e, 0xab,
  0x5d, 0x9a, 0x5a, 0xad
};

void test_odb_packed__circular_delta_chain(void)
{
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_indexer_progress stats = { 0 };
	git_indexer *idx;
	git_str path = GIT_STR_INIT, index = GIT_STR_INIT;
	git_odb *odb;
	git_odb_object *obj;
	git_object_t type;
	git_oid id;
	size_t len;
	char *offsets;

	cl_git_pass(git_futils_mkdir("circular/pack", 0777, GIT_MKDIR_PATH));

	opts.mode = 0644;
	cl_git_pass(git_indexer_new(&idx, "circular/pack", &opts));
	cl_git_pass(git_indexer_append(idx, delta_pack, sizeof(delta_pack), &stats));
	cl_git_pass(git_indexer_commit(idx, &stats));
	cl_git_pass(git_str_printf(&path, "circular/pack/pack-%s.idx", git_indexer_name(idx)));
	git_indexer_free(idx);

	/*
	 * The index has a header, a fan-out table, the ids (the delta's
	 * result 3b18e5... sorts before the blob ce0136...), their CRCs and
	 * their offsets. Point the blob at the delta, which makes the delta
	 * its own base.
	 */
	cl_git_pass(git_futils_readbuffer(&index, path.ptr));
	offsets = index.ptr + 8 + 256 * 4 + 2 * GIT_OID_SHA1_SIZE + 2 * 4;
	memcpy(offsets + 4, offsets, 4);
	cl_git_pass(git_futils_writebuffer(&index, path.ptr, O_WRONLY | O_TRUNC, 0644));

	cl_git_pass(git_odb_open_ext(&odb, "circular", NULL));
	cl_git_pass(git_oid_from_string(&id, "3b18e512dba79e4c8300dd08aeb37f8e728b8dad", GIT_OID_SHA1));

	cl_git_fail(git_odb_read_header(&len, &type, odb, &id));
	cl_assert_equal_s("invalid pack file - delta chain is circular", git_error_last()->message);

	cl_git_fail(git_odb_read(&obj, odb, &id));
	cl_assert_equal_s("invalid pack file - delta chain is circular", git_error_last()->message);

	git_odb_free(odb);
	git_str_dispose(&index);
	git_str_dispose(&path);
}
