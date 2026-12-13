#include "clar_libgit2.h"

#include <git2.h>
#include "futils.h"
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

	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_PACK_MAX_OBJECT_SIZE, 42 * 1024 * 1024));

#ifdef GIT_EXPERIMENTAL_SHA256
	cl_git_pass(git_indexer_new(&idx, ".", GIT_OID_SHA1, &opts));
#else
	cl_git_pass(git_indexer_new(&idx, ".", 0, NULL, &opts));
#endif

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
	git_indexer_progress stats = { 0 };
	git_indexer_options opts = GIT_INDEXER_OPTIONS_INIT;
	git_str pack = GIT_STR_INIT;
	int error;

	cl_git_pass(git_futils_readbuffer(&pack, cl_fixture("testrepo/.gitted/objects/pack/pack-a81e489679b7d3418f9ab594bda8ceb37dd4c695.pack")));

	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_PACK_MAX_OBJECT_SIZE, 300));

#ifdef GIT_EXPERIMENTAL_SHA256
	cl_git_pass(git_indexer_new(&idx, ".", GIT_OID_SHA1, &opts));
#else
	cl_git_pass(git_indexer_new(&idx, ".", 0, NULL, &opts));
#endif

	error = git_indexer_append(idx, pack.ptr, pack.size, &stats);
	if (!error)
		error = git_indexer_commit(idx, &stats);

	cl_git_fail(error);
	cl_assert_equal_s("object too large", git_error_last()->message);

	git_indexer_free(idx);
	git_str_dispose(&pack);
}

