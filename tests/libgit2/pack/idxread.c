#include "clar_libgit2.h"

#include "futils.h"
#include "hash.h"
#include "pack.h"

#define PACK_D7C6 "testrepo.git/objects/pack/pack-d7c6adf9f61318f041845b01440d09aa7a91e1b5"

/* Object ids and pack offsets as printed by `git verify-pack -v`. */
static const struct {
	const char *oid;
	off64_t offset;
} expected[] = {
	{ "41bc8c69075bbdb46c5c6f0566cc8cc5b46e8bd9", 12 },
	{ "5001298e0c09ad9c34e4249bc5801c75e9754fa5", 169 },
	{ "f82a8eb4cb20e88d1030fd10d89286215a715396", 294 },
	{ "7c3f1a8504912d590d12048d32cd31d2d75d69ac", 375 },
	{ "bb61d8117a8cae026fe4061e15c29a96aea3496e", 402 },
	{ "418382dff1ffb8bdfba833f4d8bbcde58b1e7f47", 422 }
};

static int collect_offset(const git_oid *id, off64_t offset, void *payload)
{
	size_t i, *seen = payload;

	for (i = 0; i < ARRAY_SIZE(expected); i++) {
		git_oid expected_id;

		cl_git_pass(git_oid_from_string(&expected_id, expected[i].oid, GIT_OID_SHA1));
		if (git_oid_equal(&expected_id, id)) {
			cl_assert_equal_i((int)expected[i].offset, (int)offset);
			(*seen)++;
			return 0;
		}
	}

	cl_fail("unexpected object in pack");
	return -1;
}

static void check_pack(const char *idx_path)
{
	struct git_pack_file *p;
	struct git_pack_entry e;
	git_oid id;
	size_t i, seen = 0;

	cl_git_pass(git_packfile_alloc(&p, idx_path, GIT_OID_SHA1));

	/* The ids span the first, middle and last populated fanout buckets. */
	for (i = 0; i < ARRAY_SIZE(expected); i++) {
		cl_git_pass(git_oid_from_string(&id, expected[i].oid, GIT_OID_SHA1));
		cl_git_pass(git_pack_entry_find(&e, p, &id, GIT_OID_SHA1_HEXSIZE));
		cl_assert_equal_i((int)expected[i].offset, (int)e.offset);
	}

	cl_git_pass(git_oid_from_string(&id, "0000000000000000000000000000000000000001", GIT_OID_SHA1));
	cl_git_fail(git_pack_entry_find(&e, p, &id, GIT_OID_SHA1_HEXSIZE));
	cl_git_pass(git_oid_from_string(&id, "ffffffffffffffffffffffffffffffffffffffff", GIT_OID_SHA1));
	cl_git_fail(git_pack_entry_find(&e, p, &id, GIT_OID_SHA1_HEXSIZE));

	cl_git_pass(git_pack_foreach_entry_offset(p, collect_offset, &seen));
	cl_assert_equal_sz(ARRAY_SIZE(expected), seen);

	git_packfile_free(p, false);
}

void test_pack_idxread__v2(void)
{
	check_pack(cl_fixture(PACK_D7C6 ".idx"));
}

/*
 * No fixture has a version 1 index, so build one from the version 2
 * index of an existing pack: the fanout, then an (offset, oid) pair per
 * object, then the pack and index checksums.
 */
void test_pack_idxread__v1(void)
{
	git_str v2 = GIT_STR_INIT, pack = GIT_STR_INIT, v1 = GIT_STR_INIT;
	const unsigned char *fanout, *oids, *offsets;
	unsigned char checksum[GIT_HASH_MAX_SIZE];
	size_t i, nr;

	cl_git_pass(git_futils_readbuffer(&v2, cl_fixture(PACK_D7C6 ".idx")));
	cl_git_pass(git_futils_readbuffer(&pack, cl_fixture(PACK_D7C6 ".pack")));

	fanout = (const unsigned char *)v2.ptr + 8;
	nr = ((size_t)fanout[255 * 4] << 24) | ((size_t)fanout[255 * 4 + 1] << 16) |
	     ((size_t)fanout[255 * 4 + 2] << 8) | (size_t)fanout[255 * 4 + 3];
	cl_assert_equal_sz(ARRAY_SIZE(expected), nr);

	oids = fanout + 256 * 4;
	offsets = oids + nr * (GIT_OID_SHA1_SIZE + 4);
	cl_assert_equal_sz(v2.size, 8 + 256 * 4 + nr * (GIT_OID_SHA1_SIZE + 8) + 2 * GIT_OID_SHA1_SIZE);

	git_str_put(&v1, (const char *)fanout, 256 * 4);
	for (i = 0; i < nr; i++) {
		git_str_put(&v1, (const char *)offsets + i * 4, 4);
		git_str_put(&v1, (const char *)oids + i * GIT_OID_SHA1_SIZE, GIT_OID_SHA1_SIZE);
	}
	git_str_put(&v1, (const char *)v2.ptr + v2.size - 2 * GIT_OID_SHA1_SIZE, GIT_OID_SHA1_SIZE);
	cl_git_pass(git_hash_buf(checksum, v1.ptr, v1.size, GIT_HASH_ALGORITHM_SHA1));
	git_str_put(&v1, (const char *)checksum, GIT_OID_SHA1_SIZE);
	cl_assert(!git_str_oom(&v1));

	cl_git_pass(git_futils_writebuffer(&v1, "v1.idx", O_WRONLY | O_CREAT | O_TRUNC, 0644));
	cl_git_pass(git_futils_writebuffer(&pack, "v1.pack", O_WRONLY | O_CREAT | O_TRUNC, 0644));

	check_pack("v1.idx");

	git_str_dispose(&v2);
	git_str_dispose(&pack);
	git_str_dispose(&v1);
}
