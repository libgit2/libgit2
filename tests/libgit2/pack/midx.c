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

void test_pack_midx__parse_unaligned(void)
{
	git_midx_file idx = {{0}};
	struct git_midx_entry e;
	git_oid id;
	git_str contents = GIT_STR_INIT;
	unsigned char *buf;

	/*
	 * The reader makes no assumption about the alignment of the file
	 * data, so parse a copy of it that starts at an odd address.
	 */
	cl_git_pass(git_futils_readbuffer(&contents,
		cl_fixture("testrepo.git/objects/pack/multi-pack-index")));
	buf = git__malloc(contents.size + 1);
	cl_assert(buf);
	memcpy(buf + 1, contents.ptr, contents.size);

	idx.oid_type = GIT_OID_SHA1;
	cl_git_pass(git_midx_parse(&idx, buf + 1, contents.size));

	cl_git_pass(git_oid_from_string(&id, "5001298e0c09ad9c34e4249bc5801c75e9754fa5", GIT_OID_SHA1));
	cl_git_pass(git_midx_entry_find(&e, &idx, &id, GIT_OID_SHA1_HEXSIZE));
	cl_assert_equal_oid(&e.sha1, &id);
	/* offset in the pack, as printed by `git verify-pack -v` */
	cl_assert_equal_i(169, e.offset);
	cl_assert_equal_s(
			(const char *)git_vector_get(&idx.packfile_names, e.pack_index),
			"pack-d7c6adf9f61318f041845b01440d09aa7a91e1b5.idx");

	git_midx_close(&idx);
	git__free(buf);
	git_str_dispose(&contents);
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
