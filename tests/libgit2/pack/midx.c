#include "clar_libgit2.h"

#include <git2.h>
#include <git2/sys/midx.h>

#include "futils.h"
#include "midx.h"

void test_pack_midx__parse(void)
{
	git_repository *repo;
	struct git_midx_file *idx;
	struct git_midx_entry e;
	git_oid id;
	git_str midx_path = GIT_STR_INIT;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo.git")));
	cl_git_pass(git_str_joinpath(&midx_path, git_repository_path(repo), "objects/pack/multi-pack-index"));
	cl_git_pass(git_midx_open(&idx, git_str_cstr(&midx_path), GIT_OID_SHA1));
	cl_assert_equal_i(git_midx_needs_refresh(idx, git_str_cstr(&midx_path)), 0);

	cl_git_pass(git_oid_from_string(&id, "5001298e0c09ad9c34e4249bc5801c75e9754fa5", GIT_OID_SHA1));
	cl_git_pass(git_midx_entry_find(&e, idx, &id, GIT_OID_SHA1_HEXSIZE));
	cl_assert_equal_oid(&e.sha1, &id);
	cl_assert_equal_s(
			(const char *)git_vector_get(&idx->packfile_names, e.pack_index),
			"pack-d7c6adf9f61318f041845b01440d09aa7a91e1b5.idx");

	git_midx_free(idx);
	git_repository_free(repo);
	git_str_dispose(&midx_path);
}

void test_pack_midx__lookup(void)
{
	git_repository *repo;
	git_commit *commit;
	git_oid id;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo.git")));

	cl_git_pass(git_oid_from_string(&id, "5001298e0c09ad9c34e4249bc5801c75e9754fa5", GIT_OID_SHA1));
	cl_git_pass(git_commit_lookup_prefix(&commit, repo, &id, GIT_OID_SHA1_HEXSIZE));
	cl_assert_equal_s(git_commit_message(commit), "packed commit one\n");

	git_commit_free(commit);
	git_repository_free(repo);
}

void test_pack_midx__writer(void)
{
	git_repository *repo;
	git_midx_writer *w = NULL;
	git_buf midx = GIT_BUF_INIT;
	git_str expected_midx = GIT_STR_INIT, path = GIT_STR_INIT;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo.git")));

	cl_git_pass(git_str_joinpath(&path, git_repository_path(repo), "objects/pack"));

	cl_git_pass(git_midx_writer_new(&w, git_str_cstr(&path), NULL));

	cl_git_pass(git_midx_writer_add(w, "pack-d7c6adf9f61318f041845b01440d09aa7a91e1b5.idx"));
	cl_git_pass(git_midx_writer_add(w, "pack-d85f5d483273108c9d8dd0e4728ccf0b2982423a.idx"));
	cl_git_pass(git_midx_writer_add(w, "pack-a81e489679b7d3418f9ab594bda8ceb37dd4c695.idx"));

	cl_git_pass(git_midx_writer_dump(&midx, w));
	cl_git_pass(git_str_joinpath(&path, git_repository_path(repo), "objects/pack/multi-pack-index"));
	cl_git_pass(git_futils_readbuffer(&expected_midx, git_str_cstr(&path)));

	cl_assert_equal_i(midx.size, git_str_len(&expected_midx));
	cl_assert_equal_strn(midx.ptr, git_str_cstr(&expected_midx), midx.size);

	git_buf_dispose(&midx);
	git_str_dispose(&expected_midx);
	git_str_dispose(&path);
	git_midx_writer_free(w);
	git_repository_free(repo);
}

void test_pack_midx__writer_sha256(void)
{
	git_midx_writer *w = NULL;
	git_midx_writer_options opts = GIT_MIDX_WRITER_OPTIONS_INIT;
	struct git_midx_file *idx;
	struct git_midx_entry e;
	git_buf dump = GIT_BUF_INIT;
	git_oid id;

	cl_fixture_sandbox("testrepo_256.git");

	opts.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_midx_writer_new(&w, cl_git_sandbox_path(0, "testrepo_256.git", "objects", "pack", NULL), &opts));

	cl_git_pass(git_midx_writer_add(w, "pack-b87f1f214098b19ce092afb9ef6e7643653c03e7f91faa27b767e3eb8225f0f6.idx"));
	cl_git_pass(git_midx_writer_add(w, "pack-e2f07f30db7e480ea84a0e64ee791b9b270067124b2609019b74f33f256f33fa.idx"));
	cl_git_pass(git_midx_writer_add(w, "pack-f72bbfa35af982c2a60735152c80b24ee981cf102db76764c383f9b87935d0d3.idx"));

	cl_git_pass(git_midx_writer_dump(&dump, w));
	cl_assert_equal_i(2, (unsigned char)dump.ptr[5]);

	cl_git_pass(git_midx_writer_commit(w));

	cl_git_pass(git_midx_open(&idx, "testrepo_256.git/objects/pack/multi-pack-index", GIT_OID_SHA256));
	cl_git_pass(git_oid_from_string(&id, "66fe8385c6378bfa5ca5573bd0fdd773e4eadb0e86416b483f2c50c839859ecb", GIT_OID_SHA256));
	cl_git_pass(git_midx_entry_find(&e, idx, &id, GIT_OID_SHA256_HEXSIZE));
	cl_assert_equal_oid(&e.sha1, &id);

	git_midx_free(idx);
	git_buf_dispose(&dump);
	git_midx_writer_free(w);
	cl_fixture_cleanup("testrepo_256.git");
}

void test_pack_midx__odb_create(void)
{
	git_repository *repo;
	git_odb *odb;
	git_clone_options opts = GIT_CLONE_OPTIONS_INIT;
	git_str midx = GIT_STR_INIT, expected_midx = GIT_STR_INIT, midx_path = GIT_STR_INIT;
	struct stat st;

	opts.bare = true;
	opts.local = GIT_CLONE_LOCAL;
	cl_git_pass(git_clone(&repo, cl_fixture("testrepo/.gitted"), "./clone.git", &opts));
	cl_git_pass(git_str_joinpath(&midx_path, git_repository_path(repo), "objects/pack/multi-pack-index"));
	cl_git_fail(p_stat(git_str_cstr(&midx_path), &st));

	cl_git_pass(git_repository_odb(&odb, repo));
	cl_git_pass(git_odb_write_multi_pack_index(odb));
	git_odb_free(odb);

	cl_git_pass(p_stat(git_str_cstr(&midx_path), &st));

	cl_git_pass(git_futils_readbuffer(&expected_midx, cl_fixture("testrepo.git/objects/pack/multi-pack-index")));
	cl_git_pass(git_futils_readbuffer(&midx, git_str_cstr(&midx_path)));
	cl_assert_equal_i(git_str_len(&midx), git_str_len(&expected_midx));
	cl_assert_equal_strn(git_str_cstr(&midx), git_str_cstr(&expected_midx), git_str_len(&midx));

	git_repository_free(repo);
	git_str_dispose(&midx);
	git_str_dispose(&midx_path);
	git_str_dispose(&expected_midx);

	cl_git_pass(git_futils_rmdir_r("./clone.git", NULL, GIT_RMDIR_REMOVE_FILES));
}

static void put_be32(unsigned char *out, uint32_t value)
{
	out[0] = (unsigned char)((value >> 24) & 0xff);
	out[1] = (unsigned char)((value >> 16) & 0xff);
	out[2] = (unsigned char)((value >> 8) & 0xff);
	out[3] = (unsigned char)(value & 0xff);
}

static void midx_put_chunk(git_str *out, uint32_t id, uint64_t offset)
{
	unsigned char chunk[12];

	put_be32(chunk, id);
	put_be32(chunk + 4, (uint32_t)(offset >> 32));
	put_be32(chunk + 8, (uint32_t)(offset & 0xffffffff));

	cl_git_pass(git_str_put(out, (const char *)chunk, sizeof(chunk)));
}

/*
 * Build a multi-pack-index image whose header declares `packfiles`
 * packfiles while the Packfile Names chunk holds `name_count` names.  The
 * rest of the file (one object) is well formed, so the only thing under
 * test is the declared packfile count.
 */
static void midx_build(
	git_str *out,
	uint32_t packfiles,
	const char *const *names,
	size_t name_count)
{
	unsigned char header[12], oid_fanout[256 * 4], oid_lookup[GIT_OID_SHA1_SIZE];
	unsigned char object_offsets[8], trailer[GIT_OID_SHA1_SIZE];
	const uint64_t chunk_table_end = sizeof(header) + 5 * 12;
	uint64_t pnam_len = 0, oid_fanout_offset, oid_lookup_offset, object_offsets_offset;
	size_t i;

	for (i = 0; i < name_count; i++)
		pnam_len += strlen(names[i]) + 1;

	oid_fanout_offset = chunk_table_end + pnam_len;
	oid_lookup_offset = oid_fanout_offset + sizeof(oid_fanout);
	object_offsets_offset = oid_lookup_offset + sizeof(oid_lookup);

	memcpy(header, "MIDX", 4);
	header[4] = 1;	/* version */
	header[5] = 1;	/* object id version: sha1 */
	header[6] = 4;	/* chunks: PNAM, OIDF, OIDL, OOFF */
	header[7] = 0;	/* base midx files */
	put_be32(header + 8, packfiles);

	cl_git_pass(git_str_put(out, (const char *)header, sizeof(header)));

	midx_put_chunk(out, 0x504e414d, chunk_table_end);		/* PNAM */
	midx_put_chunk(out, 0x4f494446, oid_fanout_offset);		/* OIDF */
	midx_put_chunk(out, 0x4f49444c, oid_lookup_offset);		/* OIDL */
	midx_put_chunk(out, 0x4f4f4646, object_offsets_offset);		/* OOFF */
	midx_put_chunk(out, 0, object_offsets_offset + sizeof(object_offsets));

	for (i = 0; i < name_count; i++)
		cl_git_pass(git_str_put(out, names[i], strlen(names[i]) + 1));

	memset(oid_fanout, 0, sizeof(oid_fanout));
	put_be32(oid_fanout + sizeof(oid_fanout) - 4, 1);
	cl_git_pass(git_str_put(out, (const char *)oid_fanout, sizeof(oid_fanout)));

	memset(oid_lookup, 0x11, sizeof(oid_lookup));
	cl_git_pass(git_str_put(out, (const char *)oid_lookup, sizeof(oid_lookup)));

	memset(object_offsets, 0, sizeof(object_offsets));
	cl_git_pass(git_str_put(out, (const char *)object_offsets, sizeof(object_offsets)));

	memset(trailer, 0, sizeof(trailer));
	cl_git_pass(git_str_put(out, (const char *)trailer, sizeof(trailer)));
}

void test_pack_midx__parse_packfile_count(void)
{
	const char *two_names[] = {
		"pack-0000000000000000000000000000000000000000.idx",
		"pack-ffffffffffffffffffffffffffffffffffffffff.idx"
	};
	struct git_midx_file idx;
	git_str midx = GIT_STR_INIT;

	/* control: a file declaring two names for two packfiles parses */
	midx_build(&midx, 2, two_names, 2);
	memset(&idx, 0, sizeof(idx));
	idx.oid_type = GIT_OID_SHA1;
	cl_git_pass(git_midx_parse(&idx,
		(const unsigned char *)git_str_cstr(&midx), git_str_len(&midx)));
	cl_assert_equal_sz(2, git_vector_length(&idx.packfile_names));
	cl_assert_equal_i(1, idx.num_objects);
	git_midx_close(&idx);

	/*
	 * Counts that cannot be backed by the chunk at all are rejected
	 * before the name vector is sized for them.
	 */
	git_str_clear(&midx);
	midx_build(&midx, 0x20000000u, two_names, 1);
	memset(&idx, 0, sizeof(idx));
	idx.oid_type = GIT_OID_SHA1;
	cl_git_fail(git_midx_parse(&idx,
		(const unsigned char *)git_str_cstr(&midx), git_str_len(&midx)));
	cl_assert_equal_s(
		"invalid multi-pack-index file - packfile count exceeds Packfile Names chunk size",
		git_error_last()->message);
	git_midx_close(&idx);

	git_str_clear(&midx);
	midx_build(&midx, 0xfffffff0u, two_names, 1);
	memset(&idx, 0, sizeof(idx));
	idx.oid_type = GIT_OID_SHA1;
	cl_git_fail(git_midx_parse(&idx,
		(const unsigned char *)git_str_cstr(&midx), git_str_len(&midx)));
	cl_assert_equal_s(
		"invalid multi-pack-index file - packfile count exceeds Packfile Names chunk size",
		git_error_last()->message);
	git_midx_close(&idx);

	git_str_clear(&midx);
	midx_build(&midx, 9, two_names, 1);
	memset(&idx, 0, sizeof(idx));
	idx.oid_type = GIT_OID_SHA1;
	cl_git_fail(git_midx_parse(&idx,
		(const unsigned char *)git_str_cstr(&midx), git_str_len(&midx)));
	cl_assert_equal_s(
		"invalid multi-pack-index file - packfile count exceeds Packfile Names chunk size",
		git_error_last()->message);
	git_midx_close(&idx);

	/*
	 * A declared count of two for a single name still fits the size
	 * bound and is caught by the per-name validation instead.
	 */
	git_str_clear(&midx);
	midx_build(&midx, 2, two_names, 1);
	memset(&idx, 0, sizeof(idx));
	idx.oid_type = GIT_OID_SHA1;
	cl_git_fail(git_midx_parse(&idx,
		(const unsigned char *)git_str_cstr(&midx), git_str_len(&midx)));
	cl_assert_equal_s("invalid multi-pack-index file - empty packfile name",
		git_error_last()->message);
	git_midx_close(&idx);

	/* the same, with the single name's trailing NUL overwritten */
	git_str_clear(&midx);
	midx_build(&midx, 1, two_names, 1);
	midx.ptr[12 + 5 * 12 + strlen(two_names[0])] = 'A';
	memset(&idx, 0, sizeof(idx));
	idx.oid_type = GIT_OID_SHA1;
	cl_git_fail(git_midx_parse(&idx,
		(const unsigned char *)git_str_cstr(&midx), git_str_len(&midx)));
	cl_assert_equal_s("invalid multi-pack-index file - unterminated packfile name",
		git_error_last()->message);
	git_midx_close(&idx);

	/*
	 * A count that still fits the bound but not the chunk falls through
	 * to the parser, which runs out of data: the bound is not the only
	 * guard, it only has to reject counts that cannot possibly fit.
	 */
	git_str_clear(&midx);
	midx_build(&midx, 8, two_names, 1);
	memset(&idx, 0, sizeof(idx));
	idx.oid_type = GIT_OID_SHA1;
	cl_git_fail(git_midx_parse(&idx,
		(const unsigned char *)git_str_cstr(&midx), git_str_len(&midx)));
	cl_assert_equal_s("invalid multi-pack-index file - empty packfile name",
		git_error_last()->message);
	git_midx_close(&idx);

	git_str_dispose(&midx);
}
