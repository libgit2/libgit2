#include "clar_libgit2.h"

#include "futils.h"
#include "hash.h"
#include "pack.h"
#include "util.h"

#define PACK_D7C6 \
	"testrepo.git/objects/pack/pack-d7c6adf9f61318f041845b01440d09aa7a91e1b5"

/* A large offset is stored as this high word plus the real offset. */
#define LARGE_BASE (UINT64_C(0x12345678) << 32)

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

/* The expected entry that sorts first in the index. */
#define FIRST_SORTED 5

/* Ids that are not in the pack: the first, a populated and the last bucket. */
static const char *absent[] = {
	"0000000000000000000000000000000000000001",
	"4100000000000000000000000000000000000000",
	"ffffffffffffffffffffffffffffffffffffffff"
};

struct offsets_seen {
	off64_t base;
	size_t plain;
	size_t calls;
	unsigned int hits[ARRAY_SIZE(expected)];
};

static off64_t want_offset(size_t i, off64_t base, size_t plain)
{
	return expected[i].offset + (i == plain ? 0 : base);
}

static int collect_offset(const git_oid *id, off64_t offset, void *payload)
{
	struct offsets_seen *seen = payload;
	size_t i;

	seen->calls++;

	for (i = 0; i < ARRAY_SIZE(expected); i++) {
		git_oid want;

		cl_git_pass(git_oid_from_string(
			&want, expected[i].oid, GIT_OID_SHA1));
		if (!git_oid_equal(&want, id))
			continue;

		cl_assert_equal_i(
			want_offset(i, seen->base, seen->plain), offset);
		seen->hits[i]++;
		return 0;
	}

	cl_fail("unexpected object in pack");
	return -1;
}

/*
 * Look up every object of the pack through the index at `idx_path` and
 * iterate its entries. `base` is added to every offset but the one of
 * expected[plain].
 */
static void check_pack(const char *idx_path, off64_t base, size_t plain)
{
	struct git_pack_file *p;
	struct git_pack_entry e;
	struct offsets_seen seen = { 0 };
	git_oid id;
	size_t i;

	seen.base = base;
	seen.plain = plain;

	cl_git_pass(git_packfile_alloc(&p, idx_path, GIT_OID_SHA1));

	for (i = 0; i < ARRAY_SIZE(expected); i++) {
		cl_git_pass(git_oid_from_string(
			&id, expected[i].oid, GIT_OID_SHA1));
		cl_git_pass(git_pack_entry_find(
			&e, p, &id, GIT_OID_SHA1_HEXSIZE));
		cl_assert_equal_oid(&e.id, &id);
		cl_assert_equal_i(
			want_offset(i, base, plain), e.offset);
	}

	for (i = 0; i < ARRAY_SIZE(absent); i++) {
		cl_git_pass(git_oid_from_string(
			&id, absent[i], GIT_OID_SHA1));
		cl_git_fail_with(GIT_ENOTFOUND, git_pack_entry_find(
			&e, p, &id, GIT_OID_SHA1_HEXSIZE));
	}

	cl_git_pass(git_pack_foreach_entry_offset(p, collect_offset, &seen));
	cl_assert_equal_sz(ARRAY_SIZE(expected), seen.calls);
	for (i = 0; i < ARRAY_SIZE(expected); i++)
		cl_assert_equal_i(1, seen.hits[i]);

	git_packfile_free(p, false);
}

/*
 * Read the version 2 index of the fixture pack and check that it has the
 * format and size its known object count implies, so that a problem with
 * the fixture is not reported as a reader failure.
 */
static void read_v2_index(
	git_str *v2,
	const unsigned char **fanout,
	const unsigned char **oids,
	const unsigned char **offsets)
{
	size_t nr;

	cl_git_pass(git_futils_readbuffer(v2, cl_fixture(PACK_D7C6 ".idx")));
	cl_assert(v2->size >= 8 + 256 * 4 + 2 * GIT_OID_SHA1_SIZE);
	cl_assert(!memcmp(v2->ptr, "\377tOc\0\0\0\2", 8));

	*fanout = (const unsigned char *)v2->ptr + 8;
	nr = git__get_be32(*fanout + 255 * 4);
	cl_assert_equal_sz(ARRAY_SIZE(expected), nr);
	cl_assert_equal_sz(
		8 + 256 * 4 + nr * (GIT_OID_SHA1_SIZE + 4 + 4) +
			2 * GIT_OID_SHA1_SIZE,
		v2->size);

	*oids = *fanout + 256 * 4;
	*offsets = *oids + nr * (GIT_OID_SHA1_SIZE + 4);
}

static void put_be32(git_str *buf, uint32_t value)
{
	unsigned char b[4];
	size_t i;

	for (i = 0; i < 4; i++)
		b[i] = (unsigned char)(value >> (24 - 8 * i));
	cl_git_pass(git_str_put(buf, (const char *)b, sizeof(b)));
}

static void put_be64(git_str *buf, uint64_t value)
{
	put_be32(buf, (uint32_t)(value >> 32));
	put_be32(buf, (uint32_t)value);
}

/*
 * Finish the index in `idx` with the pack checksum of the fixture index
 * `v2`, and its own checksum, and write it next to a copy of the pack.
 */
static void write_index_and_pack(
	git_str *idx, const git_str *v2, const char *name)
{
	git_str pack = GIT_STR_INIT, path = GIT_STR_INIT;
	unsigned char checksum[GIT_HASH_MAX_SIZE];

	cl_git_pass(git_str_put(idx,
		v2->ptr + v2->size - 2 * GIT_OID_SHA1_SIZE,
		GIT_OID_SHA1_SIZE));
	cl_git_pass(git_hash_buf(
		checksum, idx->ptr, idx->size, GIT_HASH_ALGORITHM_SHA1));
	cl_git_pass(git_str_put(
		idx, (const char *)checksum, GIT_OID_SHA1_SIZE));

	cl_git_pass(git_str_printf(&path, "%s.idx", name));
	cl_git_pass(git_futils_writebuffer(
		idx, path.ptr, O_WRONLY | O_CREAT | O_TRUNC, 0644));

	cl_git_pass(git_futils_readbuffer(
		&pack, cl_fixture(PACK_D7C6 ".pack")));
	git_str_clear(&path);
	cl_git_pass(git_str_printf(&path, "%s.pack", name));
	cl_git_pass(git_futils_writebuffer(
		&pack, path.ptr, O_WRONLY | O_CREAT | O_TRUNC, 0644));

	git_str_dispose(&pack);
	git_str_dispose(&path);
}

void test_pack_idxread__v2(void)
{
	check_pack(cl_fixture(PACK_D7C6 ".idx"), 0, ARRAY_SIZE(expected));
}

/*
 * No fixture has a version 1 index, so build one from the version 2
 * index of an existing pack: the fanout, then an (offset, oid) pair per
 * object, then the pack and index checksums.
 */
void test_pack_idxread__v1(void)
{
	git_str v2 = GIT_STR_INIT, v1 = GIT_STR_INIT;
	const unsigned char *fanout, *oids, *offsets;
	size_t i;

	read_v2_index(&v2, &fanout, &oids, &offsets);

	cl_git_pass(git_str_put(&v1, (const char *)fanout, 256 * 4));
	for (i = 0; i < ARRAY_SIZE(expected); i++) {
		cl_git_pass(git_str_put(
			&v1, (const char *)offsets + i * 4, 4));
		cl_git_pass(git_str_put(&v1,
			(const char *)oids + i * GIT_OID_SHA1_SIZE,
			GIT_OID_SHA1_SIZE));
	}
	write_index_and_pack(&v1, &v2, "v1");

	check_pack("v1.idx", 0, ARRAY_SIZE(expected));

	git_str_dispose(&v2);
	git_str_dispose(&v1);
}

/*
 * The fixture has no offset above 2^31, so build a version 2 index
 * that stores all but the first entry's offset in the 64-bit table, with
 * a high word that a read of the wrong half or in the wrong order would
 * not reproduce.
 */
void test_pack_idxread__v2_large_offsets(void)
{
	git_str v2 = GIT_STR_INIT, big = GIT_STR_INIT;
	const unsigned char *fanout, *oids, *offsets;
	git_oid first;
	size_t i, nr = ARRAY_SIZE(expected);

	read_v2_index(&v2, &fanout, &oids, &offsets);

	/* the entry that is left small must be the first in the index */
	cl_git_pass(git_oid_from_string(
		&first, expected[FIRST_SORTED].oid, GIT_OID_SHA1));
	cl_assert(!memcmp(first.id, oids, GIT_OID_SHA1_SIZE));

	/* header, fanout, ids and crcs as they are */
	cl_git_pass(git_str_put(
		&big, v2.ptr, offsets - (const unsigned char *)v2.ptr));

	cl_git_pass(git_str_put(
		&big, (const char *)offsets, 4));
	for (i = 1; i < nr; i++)
		put_be32(&big, 0x80000000u | (uint32_t)(i - 1));
	for (i = 1; i < nr; i++)
		put_be64(&big, LARGE_BASE + git__get_be32(offsets + i * 4));
	write_index_and_pack(&big, &v2, "big");

	check_pack("big.idx", (off64_t)LARGE_BASE, FIRST_SORTED);

	git_str_dispose(&v2);
	git_str_dispose(&big);
}
