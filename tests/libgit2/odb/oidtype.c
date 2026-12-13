#include "clar_libgit2.h"
#include "odb.h"
#include "git2/sys/odb_backend.h"

#define SHA1_ID "1a443023183e3f2bfbef8ac923cd81c1018a18fd"
#define SHA1_AS_SHA256_ID \
	"1a443023183e3f2bfbef8ac923cd81c1018a18fd0000000000000000000000ff"

#define SHA256_ID \
	"00404e6179d86039bbc01a925bdc34ccdab778bd1d824f5562aaa319c6c8f045"
#define SHA256_AS_SHA1_ID "00404e6179d86039bbc01a925bdc34ccdab778bd"

void test_odb_oidtype__initialize(void)
{
	cl_fixture_sandbox("testrepo.git");
	cl_fixture_sandbox("testrepo_256.git");
}

void test_odb_oidtype__cleanup(void)
{
	cl_fixture_cleanup("testrepo.git");
	cl_fixture_cleanup("testrepo_256.git");
}

#ifdef GIT_EXPERIMENTAL_SHA256
static void open_odb(git_odb **out, const char *path, git_oid_t oid_type)
{
	git_odb_options opts = GIT_ODB_OPTIONS_INIT;

	opts.oid_type = oid_type;
	cl_git_pass(git_odb__open(out, path, &opts));
}

static void assert_odb_rejects(git_odb *odb, const git_oid *id)
{
	git_odb_object *obj = NULL;
	git_odb_stream *stream = NULL;
	git_odb_expand_id expand;
	git_object_t type;
	git_oid found;
	size_t len;

	cl_assert_equal_i(0, git_odb_exists(odb, id));
	cl_assert_equal_i(0, git_odb_exists_ext(odb, id,
		GIT_ODB_LOOKUP_NO_REFRESH));

	cl_assert_equal_i(GIT_EINVALID, git_odb_read(&obj, odb, id));
	cl_assert_equal_i(GIT_EINVALID,
		git_odb_read_header(&len, &type, odb, id));
	cl_assert_equal_i(GIT_EINVALID, git_odb__freshen(odb, id));
	cl_assert_equal_i(GIT_EINVALID,
		git_odb_read_prefix(&obj, odb, id, 10));
	cl_assert_equal_i(GIT_EINVALID,
		git_odb_read_prefix(&obj, odb, id,
			git_oid_hexsize(git_oid_type(id))));
	cl_assert_equal_i(GIT_EINVALID,
		git_odb_exists_prefix(&found, odb, id, 10));
	cl_assert_equal_i(GIT_EINVALID,
		git_odb_exists_prefix(&found, odb, id,
			git_oid_hexsize(git_oid_type(id))));
	cl_assert_equal_i(GIT_EINVALID,
		git_odb_open_rstream(&stream, &len, &type, odb, id));

	git_oid_cpy(&expand.id, id);
	expand.length = (unsigned short)git_oid_hexsize(git_oid_type(id));
	expand.type = GIT_OBJECT_ANY;
	cl_git_pass(git_odb_expand_ids(odb, &expand, 1));
	cl_assert_equal_i(0, expand.length);
	cl_assert_equal_i(0, expand.type);

	cl_assert(obj == NULL);
	cl_assert(stream == NULL);
}
#endif

void test_odb_oidtype__sha256_id_in_sha1_odb(void)
{
#ifndef GIT_EXPERIMENTAL_SHA256
	cl_skip();
#else
	git_odb *odb;
	git_oid id, matched;

	open_odb(&odb, "testrepo.git/objects", GIT_OID_SHA1);

	cl_git_pass(git_oid__fromstr(&matched, SHA1_ID, GIT_OID_SHA1));
	cl_assert_equal_i(1, git_odb_exists(odb, &matched));

	cl_git_pass(git_oid__fromstr(&id, SHA1_AS_SHA256_ID,
		GIT_OID_SHA256));
	assert_odb_rejects(odb, &id);

	git_odb_free(odb);
#endif
}

void test_odb_oidtype__sha1_id_in_sha256_odb(void)
{
#ifndef GIT_EXPERIMENTAL_SHA256
	cl_skip();
#else
	git_odb *odb;
	git_oid id, matched;

	open_odb(&odb, "testrepo_256.git/objects", GIT_OID_SHA256);

	cl_git_pass(git_oid__fromstr(&matched, SHA256_ID, GIT_OID_SHA256));
	cl_assert_equal_i(1, git_odb_exists(odb, &matched));

	cl_git_pass(git_oid__fromstr(&id, SHA256_AS_SHA1_ID,
		GIT_OID_SHA1));
	assert_odb_rejects(odb, &id);

	git_odb_free(odb);
#endif
}

#ifdef GIT_EXPERIMENTAL_SHA256
static void assert_backend_rejects(git_odb_backend *be, const git_oid *id)
{
	git_odb_stream *stream = NULL;
	git_object_t type;
	void *data = NULL;
	git_oid found;
	size_t len;

	cl_assert_equal_i(0, be->exists(be, id));
	cl_assert(be->read(&data, &len, &type, be, id) < 0);
	cl_assert(be->read_header(&len, &type, be, id) < 0);
	cl_assert(be->freshen(be, id) < 0);
	cl_assert(be->read_prefix(&found, &data, &len, &type, be, id, 10) < 0);
	cl_assert(be->read_prefix(&found, &data, &len, &type, be, id,
		git_oid_hexsize(git_oid_type(id))) < 0);
	cl_assert(be->exists_prefix(&found, be, id, 10) < 0);

	if (be->readstream)
		cl_assert(be->readstream(&stream, &len, &type, be, id) < 0);

	cl_assert(data == NULL);
	cl_assert(stream == NULL);
}

static void assert_loose_rejects(
	const char *path, git_oid_t oid_type, const git_oid *id)
{
	git_odb_backend_loose_options opts =
		GIT_ODB_BACKEND_LOOSE_OPTIONS_INIT;
	git_odb_backend *be;

	opts.oid_type = oid_type;
	cl_git_pass(git_odb_backend_loose(&be, path, &opts));

	assert_backend_rejects(be, id);
	cl_assert(be->write(be, id, "test\n", 5, GIT_OBJECT_BLOB) < 0);

	be->free(be);
}
#endif

#ifdef GIT_EXPERIMENTAL_SHA256
static void assert_pack_rejects(
	const char *path, git_oid_t oid_type, const git_oid *id)
{
	git_odb_backend_pack_options opts = GIT_ODB_BACKEND_PACK_OPTIONS_INIT;
	git_odb_backend *be;

	opts.oid_type = oid_type;
	cl_git_pass(git_odb_backend_pack(&be, path, &opts));

	assert_backend_rejects(be, id);

	be->free(be);
}
#endif

void test_odb_oidtype__sha256_id_in_sha1_backends(void)
{
#ifndef GIT_EXPERIMENTAL_SHA256
	cl_skip();
#else
	git_oid id;

	cl_git_pass(git_oid__fromstr(&id, SHA1_AS_SHA256_ID,
		GIT_OID_SHA256));

	assert_loose_rejects("testrepo.git/objects", GIT_OID_SHA1, &id);
	assert_pack_rejects("testrepo.git/objects", GIT_OID_SHA1, &id);
#endif
}

void test_odb_oidtype__sha1_id_in_sha256_backends(void)
{
#ifndef GIT_EXPERIMENTAL_SHA256
	cl_skip();
#else
	git_oid id;

	cl_git_pass(git_oid__fromstr(&id, SHA256_AS_SHA1_ID,
		GIT_OID_SHA1));

	assert_loose_rejects("testrepo_256.git/objects", GIT_OID_SHA256, &id);
	assert_pack_rejects("testrepo_256.git/objects", GIT_OID_SHA256, &id);
#endif
}
