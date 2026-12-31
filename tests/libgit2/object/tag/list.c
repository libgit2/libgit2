#include "clar_libgit2.h"

#include "tag.h"

static git_repository *g_repo;
static git_repository *g_foreach_repo;
static git_repository *g_foreach_deleter;
static const char *g_foreach_path;

#define MAX_USED_TAGS 6

struct pattern_match_t
{
	const char* pattern;
	const size_t expected_matches;
	const char* expected_results[MAX_USED_TAGS];
};

/* Helpers */
static void ensure_tag_pattern_match(git_repository *repo,
									 const struct pattern_match_t* data)
{
	int already_found[MAX_USED_TAGS] = { 0 };
	git_strarray tag_list;
	int error = 0;
	size_t successfully_found = 0;
	size_t i, j;

	cl_assert(data->expected_matches <= MAX_USED_TAGS);

	if ((error = git_tag_list_match(&tag_list, data->pattern, repo)) < 0)
		goto exit;

	if (tag_list.count != data->expected_matches)
	{
		error = GIT_ERROR;
		goto exit;
	}

	/* we have to be prepared that tags come in any order. */
	for (i = 0; i < tag_list.count; i++)
	{
		for (j = 0; j < data->expected_matches; j++)
		{
			if (!already_found[j] && !strcmp(data->expected_results[j], tag_list.strings[i]))
			{
				already_found[j] = 1;
				successfully_found++;
				break;
			}
		}
	}
	cl_assert_equal_i((int)successfully_found, (int)data->expected_matches);

exit:
	git_strarray_dispose(&tag_list);
	cl_git_pass(error);
}

/* Fixture setup and teardown */
void test_object_tag_list__initialize(void)
{
	g_repo = cl_git_sandbox_init("testrepo");
}

void test_object_tag_list__cleanup(void)
{
	git_repository_free(g_foreach_deleter);
	g_foreach_deleter = NULL;
	git_repository_free(g_foreach_repo);
	g_foreach_repo = NULL;
	if (g_foreach_path) {
		cl_fixture_cleanup(g_foreach_path);
		g_foreach_path = NULL;
	}
	cl_git_sandbox_cleanup();
}

void test_object_tag_list__list_all(void)
{
	/* list all tag names from the repository */
	git_strarray tag_list;

	cl_git_pass(git_tag_list(&tag_list, g_repo));

	cl_assert_equal_i((int)tag_list.count, 6);

	git_strarray_dispose(&tag_list);
}

static const struct pattern_match_t matches[] = {
	/* All tags, including a packed one and two namespaced ones. */
	{ "", 6, { "e90810b", "point_to_blob", "test", "packed-tag", "foo/bar", "foo/foo/bar" } },

	/* beginning with */
	{ "t*", 1, { "test" } },

	/* ending with */
	{ "*b", 2, { "e90810b", "point_to_blob" } },

	/* exact match */
	{ "e", 0 },
	{ "e90810b", 1, { "e90810b" } },

	/* either or */
	{ "e90810[ab]", 1, { "e90810b" } },

	/* glob in the middle */
	{ "foo/*/bar", 1, { "foo/foo/bar" } },

	/*
	 * The matching of '*' is based on plain string matching analog to the regular expression ".*"
	 * => a '/' in the tag name has no special meaning.
	 * Compare to `git tag -l "*bar"`
	 */
	{ "*bar", 2, { "foo/bar", "foo/foo/bar" } },

	/* End of list */
	{ NULL }
};

void test_object_tag_list__list_by_pattern(void)
{
	/* list all tag names from the repository matching a specified pattern */
	size_t i = 0;
	while (matches[i].pattern)
		ensure_tag_pattern_match(g_repo, &matches[i++]);
}

struct foreach_delete_data {
	git_repository *deleter;
	size_t count;
	int deleted;
	const char *victim;
};

static int foreach_delete_cb(const char *name, git_oid *oid, void *payload)
{
	struct foreach_delete_data *data = payload;

	GIT_UNUSED(oid);

	if (!data->deleted) {
		data->victim = strcmp(name, "refs/tags/c") == 0 ?
			"refs/tags/a" : "refs/tags/c";
		cl_git_pass(git_reference_remove(data->deleter, data->victim));
		data->deleted = 1;
	}

	cl_assert(strcmp(name, data->victim) != 0);
	data->count++;

	return 0;
}

static void assert_foreach_skips_deleted_tag(const char *path, git_refdb_t refdb_type)
{
	git_repository_init_options init_opts = GIT_REPOSITORY_INIT_OPTIONS_INIT;
	git_refdb *refdb = NULL;
	git_treebuilder *tb = NULL;
	git_tree *tree = NULL;
	git_signature *sig = NULL;
	git_reference *ref = NULL;
	git_oid blob_id, tree_id, commit_id;
	struct foreach_delete_data data = { 0 };
	static const char *tag_names[3] = {
		"refs/tags/a",
		"refs/tags/b",
		"refs/tags/c"
	};
	size_t i;

	init_opts.flags = GIT_REPOSITORY_INIT_BARE | GIT_REPOSITORY_INIT_MKPATH;
	init_opts.refdb_type = refdb_type;

	g_foreach_path = path;
	cl_git_pass(git_repository_init_ext(&g_foreach_repo, path, &init_opts));
	cl_git_pass(git_blob_create_from_buffer(&blob_id, g_foreach_repo, "hello\n", 6));
	cl_git_pass(git_treebuilder_new(&tb, g_foreach_repo, NULL));
	cl_git_pass(git_treebuilder_insert(NULL, tb, "a.txt", &blob_id, GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&tree_id, tb));
	git_treebuilder_free(tb);
	cl_git_pass(git_tree_lookup(&tree, g_foreach_repo, &tree_id));
	cl_git_pass(git_signature_now(&sig, "Test", "test@example.com"));
	cl_git_pass(git_commit_create(&commit_id, g_foreach_repo, "refs/heads/main", sig, sig, NULL, "init", tree, 0, NULL));
	git_signature_free(sig);
	git_tree_free(tree);

	for (i = 0; i < 3; i++) {
		cl_git_pass(git_reference_create(&ref, g_foreach_repo, tag_names[i], &commit_id, 1, NULL));
		git_reference_free(ref);
		ref = NULL;
	}

	cl_git_pass(git_repository_refdb(&refdb, g_foreach_repo));
	cl_git_pass(git_refdb_compress(refdb));
	git_refdb_free(refdb);

	/*
	 * Deterministically simulate concurrent tag deletion during iteration
	 * by removing an unvisited tag through a separate repository handle
	 * from inside the first foreach callback.
	 */
	cl_git_pass(git_repository_open(&g_foreach_deleter, git_repository_path(g_foreach_repo)));
	data.deleter = g_foreach_deleter;

	cl_git_pass(git_tag_foreach(g_foreach_repo, foreach_delete_cb, &data));
	cl_assert_equal_i(1, data.deleted);
	cl_assert_equal_sz(2, data.count);
	cl_assert_equal_i(GIT_ERROR_NONE, git_error_last()->klass);
}

void test_object_tag_list__foreach_skips_deleted_tag_files(void)
{
	assert_foreach_skips_deleted_tag("tag_foreach_deleted_files.git", GIT_REFDB_FILES);
}

void test_object_tag_list__foreach_skips_deleted_tag_reftable(void)
{
	assert_foreach_skips_deleted_tag("tag_foreach_deleted_reftable.git", GIT_REFDB_REFTABLE);
}

static int foreach_count_cb(const char *name, git_oid *oid, void *payload)
{
	size_t *count = payload;

	GIT_UNUSED(oid);
	cl_assert(strcmp(name, "refs/tags/dangling") != 0);
	(*count)++;

	return 0;
}

void test_object_tag_list__foreach_skips_dangling_symref(void)
{
	git_reference *ref = NULL;
	size_t count = 0;

	cl_git_pass(git_reference_symbolic_create(
		&ref, g_repo, "refs/tags/dangling", "refs/heads/nonexistent", 1, NULL));
	git_reference_free(ref);

	cl_git_pass(git_tag_foreach(g_repo, foreach_count_cb, &count));
	cl_assert_equal_sz(6, count);
	cl_assert_equal_i(GIT_ERROR_NONE, git_error_last()->klass);
}
