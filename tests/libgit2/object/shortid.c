#include "clar_libgit2.h"
#include "futils.h"
#include "odb.h"
#include "pack.h"

git_repository *_repo;

void test_object_shortid__initialize(void)
{
	_repo = cl_git_sandbox_init("duplicate.git");
}

void test_object_shortid__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

void test_object_shortid__select(void)
{
	git_oid full;
	git_object *obj;
	git_buf shorty = {0};

	git_oid_from_string(&full, "ce013625030ba8dba906f756967f9e9ca394464a", GIT_OID_SHA1);
	cl_git_pass(git_object_lookup(&obj, _repo, &full, GIT_OBJECT_ANY));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(7, shorty.size);
	cl_assert_equal_s("ce01362", shorty.ptr);
	git_object_free(obj);

	git_oid_from_string(&full, "038d718da6a1ebbc6a7780a96ed75a70cc2ad6e2", GIT_OID_SHA1);
	cl_git_pass(git_object_lookup(&obj, _repo, &full, GIT_OBJECT_ANY));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(7, shorty.size);
	cl_assert_equal_s("038d718", shorty.ptr);
	git_object_free(obj);

	git_oid_from_string(&full, "dea509d097ce692e167dfc6a48a7a280cc5e877e", GIT_OID_SHA1);
	cl_git_pass(git_object_lookup(&obj, _repo, &full, GIT_OBJECT_ANY));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(9, shorty.size);
	cl_assert_equal_s("dea509d09", shorty.ptr);
	git_object_free(obj);

	git_oid_from_string(&full, "dea509d0b3cb8ee0650f6ca210bc83f4678851ba", GIT_OID_SHA1);
	cl_git_pass(git_object_lookup(&obj, _repo, &full, GIT_OBJECT_ANY));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(9, shorty.size);
	cl_assert_equal_s("dea509d0b", shorty.ptr);
	git_object_free(obj);

	git_buf_dispose(&shorty);
}

void test_object_shortid__core_abbrev(void)
{
	git_oid full;
	git_object *obj;
	git_buf shorty = {0};
	git_config *cfg;

	cl_git_pass(git_repository_config(&cfg, _repo));
	git_oid_from_string(&full, "ce013625030ba8dba906f756967f9e9ca394464a", GIT_OID_SHA1);
	cl_git_pass(git_object_lookup(&obj, _repo, &full, GIT_OBJECT_ANY));

	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "auto"));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(7, shorty.size);
	cl_assert_equal_s("ce01362", shorty.ptr);

	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "off"));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(40, shorty.size);
	cl_assert_equal_s("ce013625030ba8dba906f756967f9e9ca394464a", shorty.ptr);

	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "false"));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(40, shorty.size);
	cl_assert_equal_s("ce013625030ba8dba906f756967f9e9ca394464a", shorty.ptr);

	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "99"));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(40, shorty.size);
	cl_assert_equal_s("ce013625030ba8dba906f756967f9e9ca394464a", shorty.ptr);

	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "4"));
	cl_git_pass(git_object_short_id(&shorty, obj));
	cl_assert_equal_i(4, shorty.size);
	cl_assert_equal_s("ce01", shorty.ptr);

	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "0"));
	cl_git_fail(git_object_short_id(&shorty, obj));
	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "3"));
	cl_git_fail(git_object_short_id(&shorty, obj));
	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "invalid"));
	cl_git_fail(git_object_short_id(&shorty, obj));
	cl_git_pass(git_config_set_string(cfg, "core.abbrev", "true"));
	cl_git_fail(git_object_short_id(&shorty, obj));

	git_object_free(obj);
	git_buf_dispose(&shorty);
	git_config_free(cfg);
}

/* Write the index of a packfile with `count` objects. */
static void write_pack_index(uint32_t count)
{
	const char *base = "duplicate.git/objects/pack/pack-0123456789012345678901234567890123456789";
	const char trailer[GIT_OID_SHA1_SIZE * 2] = {0};
	git_str path = GIT_STR_INIT, index = GIT_STR_INIT;
	unsigned char id[GIT_OID_SHA1_SIZE] = {0};
	uint32_t value, i;

	value = htonl(PACK_IDX_SIGNATURE);
	git_str_put(&index, (char *)&value, 4);
	value = htonl(2);
	git_str_put(&index, (char *)&value, 4);

	/* Every id begins with zeros, so each fanout entry is the total. */
	value = htonl(count);
	for (i = 0; i < 256; i++)
		git_str_put(&index, (char *)&value, 4);

	for (i = 0; i < count; i++) {
		value = htonl(i);
		memcpy(id + 4, &value, 4);
		git_str_put(&index, (char *)id, sizeof(id));
	}

	/* The checksums and offsets */
	value = 0;
	for (i = 0; i < count * 2; i++)
		git_str_put(&index, (char *)&value, 4);

	git_str_put(&index, trailer, sizeof(trailer));

	cl_git_pass(git_str_printf(&path, "%s.pack", base));
	cl_git_rewritefile(path.ptr, "not read");

	git_str_clear(&path);
	cl_git_pass(git_str_printf(&path, "%s.idx", base));
	cl_git_pass(git_futils_writebuffer(&index, path.ptr, O_WRONLY|O_CREAT|O_TRUNC, 0644));

	git_str_dispose(&index);
	git_str_dispose(&path);
}

static void assert_short_id(const char *expected)
{
	git_repository *repo;
	git_object *obj;
	git_oid id;
	git_buf short_id = GIT_BUF_INIT;

	cl_git_pass(git_repository_open(&repo, "duplicate.git"));
	cl_git_pass(git_oid_from_string(&id, "ce013625030ba8dba906f756967f9e9ca394464a", GIT_OID_SHA1));
	cl_git_pass(git_object_lookup(&obj, repo, &id, GIT_OBJECT_ANY));
	cl_git_pass(git_object_short_id(&short_id, obj));
	cl_assert_equal_s(expected, short_id.ptr);

	git_buf_dispose(&short_id);
	git_object_free(obj);
	git_repository_free(repo);
}

void test_object_shortid__grows_with_packed_objects(void)
{
	size_t existing = 0;
	git_odb *odb;

	cl_git_pass(git_repository_odb(&odb, _repo));
	cl_git_pass(git_odb__packed_object_count(&existing, odb));
	git_odb_free(odb);

	write_pack_index((uint32_t)((1 << 14) - 1 - existing));
	assert_short_id("ce01362");

	write_pack_index((uint32_t)((1 << 14) - existing));
	assert_short_id("ce013625");

	/* An explicit length does not grow. */
	cl_repo_set_string(_repo, "core.abbrev", "7");
	assert_short_id("ce01362");

	cl_repo_set_string(_repo, "core.abbrev", "auto");
	assert_short_id("ce013625");
}
