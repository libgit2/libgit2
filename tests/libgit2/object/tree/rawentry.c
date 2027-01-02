#include "clar_libgit2.h"
#include "tree.h"

/*
 * git_tree__entry_byname_raw: find one entry in a tree's raw contents
 * without parsing the whole tree.
 */

#define OID1_HEX \
	"\xae\x90\xf1\x2e\xea\x69\x97\x29\xed\x24" \
	"\x55\x5e\x40\xb9\xfd\x66\x9d\xa1\x2a\x12"
#define OID1_STR "ae90f12eea699729ed24555e40b9fd669da12a12"

#define OID2_HEX \
	"\xe8\xbf\xe5\xaf\x39\x57\x9a\x7e\x48\x98" \
	"\xbb\x23\xf3\xa7\x6a\x72\xc3\x68\xce\xe6"
#define OID2_STR "e8bfe5af39579a7e4898bb23f3a76a72c368cee6"

static int find(
	git_oid *id, git_filemode_t *mode,
	const char *data, size_t len, const char *name)
{
	return git_tree__entry_byname_raw(id, mode, data, len,
		GIT_OID_SHA1, name, strlen(name));
}

static void assert_finds(
	const char *data, size_t len, const char *name,
	git_filemode_t expected_mode, const char *expected_id)
{
	git_oid id, expected;
	git_filemode_t mode;

	cl_git_pass(git_oid_from_string(&expected, expected_id, GIT_OID_SHA1));
	cl_git_pass(find(&id, &mode, data, len, name));
	cl_assert_equal_oid(&expected, &id);
	cl_assert_equal_i(expected_mode, mode);
}

void test_object_tree_rawentry__finds_entries(void)
{
	const char data[] =
		"100644 bar\x00" OID1_HEX
		"40000 dir\x00" OID2_HEX
		"100755 exe\x00" OID1_HEX
		"120000 link\x00" OID2_HEX
		"160000 sub\x00" OID1_HEX;
	size_t len = ARRAY_SIZE(data) - 1;

	assert_finds(data, len, "bar", GIT_FILEMODE_BLOB, OID1_STR);
	assert_finds(data, len, "dir", GIT_FILEMODE_TREE, OID2_STR);
	assert_finds(data, len, "exe", GIT_FILEMODE_BLOB_EXECUTABLE, OID1_STR);
	assert_finds(data, len, "link", GIT_FILEMODE_LINK, OID2_STR);
	assert_finds(data, len, "sub", GIT_FILEMODE_COMMIT, OID1_STR);
}

void test_object_tree_rawentry__name_need_not_be_terminated(void)
{
	const char data[] = "100644 foo\x00" OID1_HEX "100644 foobar\x00" OID2_HEX;
	git_oid id, expected;
	git_filemode_t mode;

	cl_git_pass(git_oid_from_string(&expected, OID1_STR, GIT_OID_SHA1));
	cl_git_pass(git_tree__entry_byname_raw(&id, &mode, data,
		ARRAY_SIZE(data) - 1, GIT_OID_SHA1, "foo/bar", 3));
	cl_assert_equal_oid(&expected, &id);
}

/* Modes are normalized as git_tree_entry_filemode normalizes them. */
void test_object_tree_rawentry__normalizes_modes(void)
{
	const char data[] =
		"100664 writable\x00" OID1_HEX
		"100775 exec\x00" OID1_HEX
		"040755 dir\x00" OID1_HEX;
	size_t len = ARRAY_SIZE(data) - 1;

	assert_finds(data, len, "writable", GIT_FILEMODE_BLOB, OID1_STR);
	assert_finds(data, len, "exec", GIT_FILEMODE_BLOB_EXECUTABLE, OID1_STR);
	assert_finds(data, len, "dir", GIT_FILEMODE_TREE, OID1_STR);
}

void test_object_tree_rawentry__not_found(void)
{
	const char data[] = "100644 foo\x00" OID1_HEX "100644 foobar\x00" OID2_HEX;
	git_oid id;
	git_filemode_t mode;

	cl_git_fail_with(GIT_ENOTFOUND, find(&id, &mode, data, ARRAY_SIZE(data) - 1, "fo"));
	cl_git_fail_with(GIT_ENOTFOUND, find(&id, &mode, data, ARRAY_SIZE(data) - 1, "foob"));
	cl_git_fail_with(GIT_ENOTFOUND, find(&id, &mode, data, ARRAY_SIZE(data) - 1, "zzz"));
	cl_git_fail_with(GIT_ENOTFOUND, find(&id, &mode, "", 0, "foo"));
}

/* The first entry with the name wins; duplicates are not looked for. */
void test_object_tree_rawentry__first_of_duplicates(void)
{
	const char data[] = "100644 foo\x00" OID1_HEX "100644 foo\x00" OID2_HEX;

	assert_finds(data, ARRAY_SIZE(data) - 1, "foo", GIT_FILEMODE_BLOB, OID1_STR);
}

static void assert_corrupt(const char *data, size_t len, const char *name)
{
	git_oid id;
	git_filemode_t mode;

	cl_git_fail_with(GIT_EINVALID, find(&id, &mode, data, len, name));
}

/* Entries before the one found are checked as the parser checks them. */
void test_object_tree_rawentry__corrupt_trees(void)
{
	const char ok[] = "100644 foo\x00" OID1_HEX;
	const char bad_mode[] = "10z644 foo\x00" OID1_HEX "100644 bar\x00" OID2_HEX;
	const char no_space[] = "100644foo\x00" OID1_HEX;
	const char no_nul[] = "100644 foo";
	const char empty_name[] = "100644 \x00" OID1_HEX "100644 bar\x00" OID2_HEX;
	const char leading_space[] = " 100644 foo\x00" OID1_HEX;

	/* truncated in the id */
	assert_corrupt(ok, ARRAY_SIZE(ok) - 2, "foo");
	assert_corrupt(bad_mode, ARRAY_SIZE(bad_mode) - 1, "bar");
	assert_corrupt(no_space, ARRAY_SIZE(no_space) - 1, "foo");
	assert_corrupt(no_nul, ARRAY_SIZE(no_nul) - 1, "foo");
	assert_corrupt(empty_name, ARRAY_SIZE(empty_name) - 1, "bar");
	assert_corrupt(leading_space, ARRAY_SIZE(leading_space) - 1, "foo");
}

/* The same answer as parsing the tree, for every entry of a real tree. */
void test_object_tree_rawentry__agrees_with_parsed_tree(void)
{
	git_repository *repo;
	git_object *obj;
	git_tree *tree;
	git_odb *odb;
	git_odb_object *raw;
	const git_tree_entry *entry;
	git_oid id;
	git_filemode_t mode;
	size_t i;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo.git")));
	cl_git_pass(git_revparse_single(&obj, repo, "HEAD^{tree}"));
	tree = (git_tree *)obj;

	cl_git_pass(git_repository_odb(&odb, repo));
	cl_git_pass(git_odb_read(&raw, odb, git_tree_id(tree)));

	cl_assert(git_tree_entrycount(tree) > 0);

	for (i = 0; i < git_tree_entrycount(tree); i++) {
		entry = git_tree_entry_byindex(tree, i);

		cl_git_pass(git_tree__entry_byname_raw(&id, &mode,
			git_odb_object_data(raw), git_odb_object_size(raw),
			GIT_OID_SHA1, git_tree_entry_name(entry),
			strlen(git_tree_entry_name(entry))));
		cl_assert_equal_oid(git_tree_entry_id(entry), &id);
		cl_assert_equal_i(git_tree_entry_filemode(entry), mode);
	}

	git_odb_object_free(raw);
	git_odb_free(odb);
	git_object_free(obj);
	git_repository_free(repo);
}
