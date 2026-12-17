#include "clar_libgit2.h"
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

void test_odb_packed__refresh_loads_new_packs(void)
{
	git_repository *repo;
	git_odb *odb;
	git_packbuilder *packbuilder;
	git_oid id;
	git_str loose_path = GIT_STR_INIT;
	char hex[GIT_OID_MAX_HEXSIZE + 1], loose_name[GIT_OID_MAX_HEXSIZE + 4];

	repo = cl_git_sandbox_init("testrepo.git");
	cl_git_pass(git_repository_odb(&odb, repo));

	/*
	 * Load the packs that are already present and refresh once more: the
	 * second refresh must recognize the packs it already knows about, and
	 * must still pick up a pack that shows up afterwards.
	 */
	cl_git_pass(git_odb_refresh(odb));
	cl_git_pass(git_odb_refresh(odb));

	cl_git_pass(git_blob_create_from_buffer(
		&id, repo, "packed by a later refresh", 25));
	cl_git_pass(git_packbuilder_new(&packbuilder, repo));
	cl_git_pass(git_packbuilder_insert(packbuilder, &id, NULL));
	cl_git_pass(git_packbuilder_write(packbuilder, NULL, 0, NULL, NULL));
	git_packbuilder_free(packbuilder);

	/* Drop the loose copy so that only the new pack can provide the object. */
	git_oid_tostr(hex, sizeof(hex), &id);
	p_snprintf(loose_name, sizeof(loose_name), "%c%c/%s", hex[0], hex[1], hex + 2);
	cl_git_pass(git_str_joinpath(&loose_path, git_repository_path(repo), "objects"));
	cl_git_pass(git_str_joinpath(&loose_path, git_str_cstr(&loose_path), loose_name));
	cl_git_pass(p_unlink(git_str_cstr(&loose_path)));

	cl_git_pass(git_odb_refresh(odb));
	cl_assert_equal_i(1, git_odb_exists(odb, &id));

	git_str_dispose(&loose_path);
	git_odb_free(odb);
	cl_git_sandbox_cleanup();
}
