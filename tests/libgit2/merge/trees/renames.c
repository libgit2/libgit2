#include "clar_libgit2.h"
#include "git2/repository.h"
#include "git2/merge.h"
#include "merge.h"
#include "../merge_helpers.h"
#include "futils.h"

static git_repository *repo;

#define TEST_REPO_PATH "merge-resolve"

#define BRANCH_RENAME_OURS					"rename_conflict_ours"
#define BRANCH_RENAME_THEIRS				"rename_conflict_theirs"

/* Fixture setup and teardown */
void test_merge_trees_renames__initialize(void)
{
	repo = cl_git_sandbox_init(TEST_REPO_PATH);
}

void test_merge_trees_renames__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

void test_merge_trees_renames__index(void)
{
	git_index *index;
	git_merge_options *opts = NULL;

	struct merge_index_entry merge_index_entries[] = {
		{ 0100644, "68c6c84b091926c7d90aa6a79b2bc3bb6adccd8e", 0, "0a-no-change.txt" },
		{ 0100644, "f0ce2b8e4986084d9b308fb72709e414c23eb5e6", 0, "0b-duplicated-in-ours.txt" },
		{ 0100644, "f0ce2b8e4986084d9b308fb72709e414c23eb5e6", 1, "0b-rewritten-in-ours.txt" },
		{ 0100644, "e376fbdd06ebf021c92724da9f26f44212734e3e", 2, "0b-rewritten-in-ours.txt" },
		{ 0100644, "b2d399ae15224e1d58066e3c8df70ce37de7a656", 3, "0b-rewritten-in-ours.txt" },
		{ 0100644, "2f56120107d680129a5d9791b521cb1e73a2ed31", 0, "0c-duplicated-in-theirs.txt" },
		{ 0100644, "2f56120107d680129a5d9791b521cb1e73a2ed31", 1, "0c-rewritten-in-theirs.txt" },
		{ 0100644, "efc9121fdedaf08ba180b53ebfbcf71bd488ed09", 2, "0c-rewritten-in-theirs.txt" },
		{ 0100644, "712ebba6669ea847d9829e4f1059d6c830c8b531", 3, "0c-rewritten-in-theirs.txt" },
		{ 0100644, "0d872f8e871a30208305978ecbf9e66d864f1638", 0, "1a-newname-in-ours-edited-in-theirs.txt" },
		{ 0100644, "d0d4594e16f2e19107e3fa7ea63e7aaaff305ffb", 0, "1a-newname-in-ours.txt" },
		{ 0100644, "ed9523e62e453e50dd9be1606af19399b96e397a", 0, "1b-newname-in-theirs-edited-in-ours.txt" },
		{ 0100644, "2b5f1f181ee3b58ea751f5dd5d8f9b445520a136", 0, "1b-newname-in-theirs.txt" },
		{ 0100644, "178940b450f238a56c0d75b7955cb57b38191982", 0, "2-newname-in-both.txt" },
		{ 0100644, "18cb316b1cefa0f8a6946f0e201a8e1a6f845ab9", 2, "3a-newname-in-ours-deleted-in-theirs.txt" },
		{ 0100644, "18cb316b1cefa0f8a6946f0e201a8e1a6f845ab9", 1, "3a-renamed-in-ours-deleted-in-theirs.txt" },
		{ 0100644, "36219b49367146cb2e6a1555b5a9ebd4d0328495", 3, "3b-newname-in-theirs-deleted-in-ours.txt" },
		{ 0100644, "36219b49367146cb2e6a1555b5a9ebd4d0328495", 1, "3b-renamed-in-theirs-deleted-in-ours.txt" },
		{ 0100644, "227792b52aaa0b238bea00ec7e509b02623f168c", 2, "4a-newname-in-ours-added-in-theirs.txt" },
		{ 0100644, "8b5b53cb2aa9ceb1139f5312fcfa3cc3c5a47c9a", 3, "4a-newname-in-ours-added-in-theirs.txt" },
		{ 0100644, "227792b52aaa0b238bea00ec7e509b02623f168c", 1, "4a-renamed-in-ours-added-in-theirs.txt" },
		{ 0100644, "de872ee3618b894992e9d1e18ba2ebe256a112f9", 2, "4b-newname-in-theirs-added-in-ours.txt" },
		{ 0100644, "98d52d07c0b0bbf2b46548f6aa521295c2cb55db", 3, "4b-newname-in-theirs-added-in-ours.txt" },
		{ 0100644, "98d52d07c0b0bbf2b46548f6aa521295c2cb55db", 1, "4b-renamed-in-theirs-added-in-ours.txt" },
		{ 0100644, "d3719a5ae8e4d92276b5313ce976f6ee5af2b436", 2, "5a-newname-in-ours-added-in-theirs.txt" },
		{ 0100644, "98ba4205fcf31f5dd93c916d35fe3f3b3d0e6714", 3, "5a-newname-in-ours-added-in-theirs.txt" },
		{ 0100644, "d3719a5ae8e4d92276b5313ce976f6ee5af2b436", 1, "5a-renamed-in-ours-added-in-theirs.txt" },
		{ 0100644, "d3719a5ae8e4d92276b5313ce976f6ee5af2b436", 3, "5a-renamed-in-ours-added-in-theirs.txt" },
		{ 0100644, "385c8a0f26ddf79e9041e15e17dc352ed2c4cced", 2, "5b-newname-in-theirs-added-in-ours.txt" },
		{ 0100644, "63247125386de9ec90a27ad36169307bf8a11a38", 3, "5b-newname-in-theirs-added-in-ours.txt" },
		{ 0100644, "63247125386de9ec90a27ad36169307bf8a11a38", 1, "5b-renamed-in-theirs-added-in-ours.txt" },
		{ 0100644, "63247125386de9ec90a27ad36169307bf8a11a38", 2, "5b-renamed-in-theirs-added-in-ours.txt" },
		{ 0100644, "d8fa77b6833082c1ea36b7828a582d4c43882450", 2, "6-both-renamed-1-to-2-ours.txt" },
		{ 0100644, "d8fa77b6833082c1ea36b7828a582d4c43882450", 3, "6-both-renamed-1-to-2-theirs.txt" },
		{ 0100644, "d8fa77b6833082c1ea36b7828a582d4c43882450", 1, "6-both-renamed-1-to-2.txt" },
		{ 0100644, "b42712cfe99a1a500b2a51fe984e0b8a7702ba11", 1, "7-both-renamed-side-1.txt" },
		{ 0100644, "b42712cfe99a1a500b2a51fe984e0b8a7702ba11", 3, "7-both-renamed-side-1.txt" },
		{ 0100644, "b69fe837e4cecfd4c9a40cdca7c138468687df07", 1, "7-both-renamed-side-2.txt" },
		{ 0100644, "b69fe837e4cecfd4c9a40cdca7c138468687df07", 2, "7-both-renamed-side-2.txt" },
		{ 0100644, "b42712cfe99a1a500b2a51fe984e0b8a7702ba11", 2, "7-both-renamed.txt" },
		{ 0100644, "b69fe837e4cecfd4c9a40cdca7c138468687df07", 3, "7-both-renamed.txt" },
	};

	struct merge_name_entry merge_name_entries[] = {
		{
			"3a-renamed-in-ours-deleted-in-theirs.txt",
			"3a-newname-in-ours-deleted-in-theirs.txt",
			""
		},

		{
			"3b-renamed-in-theirs-deleted-in-ours.txt",
			"",
			"3b-newname-in-theirs-deleted-in-ours.txt",
		},

		{
			"4a-renamed-in-ours-added-in-theirs.txt",
			"4a-newname-in-ours-added-in-theirs.txt",
			"",
		},

		{
			"4b-renamed-in-theirs-added-in-ours.txt",
			"",
			"4b-newname-in-theirs-added-in-ours.txt",
		},

		{
			"5a-renamed-in-ours-added-in-theirs.txt",
			"5a-newname-in-ours-added-in-theirs.txt",
			"5a-renamed-in-ours-added-in-theirs.txt",
		},

		{
			"5b-renamed-in-theirs-added-in-ours.txt",
			"5b-renamed-in-theirs-added-in-ours.txt",
			"5b-newname-in-theirs-added-in-ours.txt",
		},

		{
			"6-both-renamed-1-to-2.txt",
			"6-both-renamed-1-to-2-ours.txt",
			"6-both-renamed-1-to-2-theirs.txt",
		},

		{
			"7-both-renamed-side-1.txt",
			"7-both-renamed.txt",
			"7-both-renamed-side-1.txt",
		},

		{
			"7-both-renamed-side-2.txt",
			"7-both-renamed-side-2.txt",
			"7-both-renamed.txt",
		},
	};

	struct merge_reuc_entry merge_reuc_entries[] = {
		{ "1a-newname-in-ours-edited-in-theirs.txt",
			0, 0100644, 0,
			"",
			"c3d02eeef75183df7584d8d13ac03053910c1301",
			"" },

		{ "1a-newname-in-ours.txt",
			0, 0100644, 0,
			"",
			"d0d4594e16f2e19107e3fa7ea63e7aaaff305ffb",
			"" },

		{ "1a-renamed-in-ours-edited-in-theirs.txt",
			0100644, 0, 0100644,
			"c3d02eeef75183df7584d8d13ac03053910c1301",
			"",
			"0d872f8e871a30208305978ecbf9e66d864f1638" },

		{ "1a-renamed-in-ours.txt",
			0100644, 0, 0100644,
			"d0d4594e16f2e19107e3fa7ea63e7aaaff305ffb",
			"",
			"d0d4594e16f2e19107e3fa7ea63e7aaaff305ffb" },

		{ "1b-newname-in-theirs-edited-in-ours.txt",
			0, 0, 0100644,
			"",
			"",
			"241a1005cd9b980732741b74385b891142bcba28" },

		{ "1b-newname-in-theirs.txt",
			0, 0, 0100644,
			"",
			"",
			"2b5f1f181ee3b58ea751f5dd5d8f9b445520a136" },

		{ "1b-renamed-in-theirs-edited-in-ours.txt",
			0100644, 0100644, 0,
			"241a1005cd9b980732741b74385b891142bcba28",
			"ed9523e62e453e50dd9be1606af19399b96e397a",
			"" },

		{ "1b-renamed-in-theirs.txt",
			0100644, 0100644, 0,
			"2b5f1f181ee3b58ea751f5dd5d8f9b445520a136",
			"2b5f1f181ee3b58ea751f5dd5d8f9b445520a136",
			"" },

		{ "2-newname-in-both.txt",
			0, 0100644, 0100644,
			"",
			"178940b450f238a56c0d75b7955cb57b38191982",
			"178940b450f238a56c0d75b7955cb57b38191982" },

		{ "2-renamed-in-both.txt",
			0100644, 0, 0,
			"178940b450f238a56c0d75b7955cb57b38191982",
			"",
			"" },
	};

	cl_git_pass(merge_trees_from_branches(&index, repo,
		BRANCH_RENAME_OURS, BRANCH_RENAME_THEIRS,
		opts));

	cl_assert(merge_test_index(index, merge_index_entries, 41));
	cl_assert(merge_test_names(index, merge_name_entries, 9));
	cl_assert(merge_test_reuc(index, merge_reuc_entries, 10));

	git_index_free(index);
}

void test_merge_trees_renames__no_rename_index(void)
{
	git_index *index;
	git_merge_options opts = GIT_MERGE_OPTIONS_INIT;

	struct merge_index_entry merge_index_entries[] = {
		{ 0100644, "68c6c84b091926c7d90aa6a79b2bc3bb6adccd8e", 0, "0a-no-change.txt" },
		{ 0100644, "f0ce2b8e4986084d9b308fb72709e414c23eb5e6", 0, "0b-duplicated-in-ours.txt" },
		{ 0100644, "f0ce2b8e4986084d9b308fb72709e414c23eb5e6", 1, "0b-rewritten-in-ours.txt" },
		{ 0100644, "e376fbdd06ebf021c92724da9f26f44212734e3e", 2, "0b-rewritten-in-ours.txt" },
		{ 0100644, "b2d399ae15224e1d58066e3c8df70ce37de7a656", 3, "0b-rewritten-in-ours.txt" },
		{ 0100644, "2f56120107d680129a5d9791b521cb1e73a2ed31", 0, "0c-duplicated-in-theirs.txt" },
		{ 0100644, "2f56120107d680129a5d9791b521cb1e73a2ed31", 1, "0c-rewritten-in-theirs.txt" },
		{ 0100644, "efc9121fdedaf08ba180b53ebfbcf71bd488ed09", 2, "0c-rewritten-in-theirs.txt" },
		{ 0100644, "712ebba6669ea847d9829e4f1059d6c830c8b531", 3, "0c-rewritten-in-theirs.txt" },
		{ 0100644, "c3d02eeef75183df7584d8d13ac03053910c1301", 0, "1a-newname-in-ours-edited-in-theirs.txt" },
		{ 0100644, "d0d4594e16f2e19107e3fa7ea63e7aaaff305ffb", 0, "1a-newname-in-ours.txt" },
		{ 0100644, "c3d02eeef75183df7584d8d13ac03053910c1301", 1, "1a-renamed-in-ours-edited-in-theirs.txt" },
		{ 0100644, "0d872f8e871a30208305978ecbf9e66d864f1638", 3, "1a-renamed-in-ours-edited-in-theirs.txt" },
		{ 0100644, "241a1005cd9b980732741b74385b891142bcba28", 0, "1b-newname-in-theirs-edited-in-ours.txt" },
		{ 0100644, "2b5f1f181ee3b58ea751f5dd5d8f9b445520a136", 0, "1b-newname-in-theirs.txt" },
		{ 0100644, "241a1005cd9b980732741b74385b891142bcba28", 1, "1b-renamed-in-theirs-edited-in-ours.txt" },
		{ 0100644, "ed9523e62e453e50dd9be1606af19399b96e397a", 2, "1b-renamed-in-theirs-edited-in-ours.txt" },
		{ 0100644, "178940b450f238a56c0d75b7955cb57b38191982", 0, "2-newname-in-both.txt" },
		{ 0100644, "18cb316b1cefa0f8a6946f0e201a8e1a6f845ab9", 0, "3a-newname-in-ours-deleted-in-theirs.txt" },
		{ 0100644, "36219b49367146cb2e6a1555b5a9ebd4d0328495", 0, "3b-newname-in-theirs-deleted-in-ours.txt" },
		{ 0100644, "227792b52aaa0b238bea00ec7e509b02623f168c", 2, "4a-newname-in-ours-added-in-theirs.txt" },
		{ 0100644, "8b5b53cb2aa9ceb1139f5312fcfa3cc3c5a47c9a", 3, "4a-newname-in-ours-added-in-theirs.txt" },
		{ 0100644, "de872ee3618b894992e9d1e18ba2ebe256a112f9", 2, "4b-newname-in-theirs-added-in-ours.txt" },
		{ 0100644, "98d52d07c0b0bbf2b46548f6aa521295c2cb55db", 3, "4b-newname-in-theirs-added-in-ours.txt" },
		{ 0100644, "d3719a5ae8e4d92276b5313ce976f6ee5af2b436", 2, "5a-newname-in-ours-added-in-theirs.txt" },
		{ 0100644, "98ba4205fcf31f5dd93c916d35fe3f3b3d0e6714", 3, "5a-newname-in-ours-added-in-theirs.txt" },
		{ 0100644, "385c8a0f26ddf79e9041e15e17dc352ed2c4cced", 2, "5b-newname-in-theirs-added-in-ours.txt" },
		{ 0100644, "63247125386de9ec90a27ad36169307bf8a11a38", 3, "5b-newname-in-theirs-added-in-ours.txt" },
		{ 0100644, "d8fa77b6833082c1ea36b7828a582d4c43882450", 0, "6-both-renamed-1-to-2-ours.txt" },
		{ 0100644, "d8fa77b6833082c1ea36b7828a582d4c43882450", 0, "6-both-renamed-1-to-2-theirs.txt" },
		{ 0100644, "b42712cfe99a1a500b2a51fe984e0b8a7702ba11", 2, "7-both-renamed.txt" },
		{ 0100644, "b69fe837e4cecfd4c9a40cdca7c138468687df07", 3, "7-both-renamed.txt" },
	};

	opts.flags &= ~GIT_MERGE_FIND_RENAMES;

	cl_git_pass(merge_trees_from_branches(&index, repo,
		BRANCH_RENAME_OURS, BRANCH_RENAME_THEIRS,
		&opts));

	cl_assert(merge_test_index(index, merge_index_entries, 32));

	git_index_free(index);
}

void test_merge_trees_renames__submodules(void)
{
	git_index *index;
	git_merge_options *opts = NULL;

	struct merge_index_entry merge_index_entries[] = {
		{ 0100644, "cd3e8d4aa06bdc781f264171030bc28f2b370fee", 0, ".gitmodules" },
		{ 0100644, "4dd1ef7569b18d92d93c0a35bb6b93049137b355", 1, "file.txt" },
		{ 0100644, "a2d8d1824c68541cca94ffb90f79291eba495921", 2, "file.txt" },
		{ 0100644, "63ec604d491161ddafdae4179843c26d54bd999a", 3, "file.txt" },
		{ 0160000, "0000000000000000000000000000000000000001", 1, "submodule1" },
		{ 0160000, "0000000000000000000000000000000000000002", 3, "submodule1" },
		{ 0160000, "0000000000000000000000000000000000000003", 0, "submodule2" },
	};

	cl_git_pass(merge_trees_from_branches(&index, repo,
		"submodule_rename1", "submodule_rename2",
		opts));
	cl_assert(merge_test_index(index, merge_index_entries, 7));
	git_index_free(index);
}

void test_merge_trees_renames__cache_recomputation(void)
{
	git_oid blob, binary, ancestor_oid, theirs_oid, ours_oid;
	git_merge_options opts = GIT_MERGE_OPTIONS_INIT;
	git_str path = GIT_STR_INIT;
	git_treebuilder *builder;
	git_tree *ancestor_tree, *their_tree, *our_tree;
	git_index *index;
	size_t blob_size;
	void *data;
	size_t i;

	cl_git_pass(git_oid_from_string(&blob, "a2d8d1824c68541cca94ffb90f79291eba495921", GIT_OID_SHA1));

	/*
	 * Create a 50MB blob that consists of NUL bytes only.
	 */
	blob_size = 50 * 1024 * 1024;
	cl_assert(data = git__calloc(blob_size, 1));
	cl_git_pass(git_blob_create_from_buffer(&binary, repo, data, blob_size));

	/*
	 * Create the common ancestor, which has 1000 dummy blobs and the binary
	 * blob. The dummy blobs serve as potential rename targets for the
	 * dummy blob.
	 */
	cl_git_pass(git_treebuilder_new(&builder, repo, NULL));
	for (i = 0; i < 1000; i++) {
		cl_git_pass(git_str_printf(&path, "%"PRIuZ".txt", i));
		cl_git_pass(git_treebuilder_insert(NULL, builder, path.ptr, &blob, GIT_FILEMODE_BLOB));
		git_str_clear(&path);
	}
	cl_git_pass(git_treebuilder_insert(NULL, builder, "original.bin", &binary, GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&ancestor_oid, builder));

	/* We now the binary blob in our tree. */
	cl_git_pass(git_treebuilder_remove(builder, "original.bin"));
	cl_git_pass(git_treebuilder_insert(NULL, builder, "renamed.bin", &binary, GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&ours_oid, builder));

	git_treebuilder_free(builder);

	/* And move everything into a subdirectory in their tree. */
	cl_git_pass(git_treebuilder_new(&builder, repo, NULL));
	cl_git_pass(git_treebuilder_insert(NULL, builder, "subdir", &ancestor_oid, GIT_FILEMODE_TREE));
	cl_git_pass(git_treebuilder_write(&theirs_oid, builder));

	/*
	 * Now merge ancestor, ours and theirs. If the signature of the 50MB
	 * binary file isn't cached, then the blob is looked up and scanned at
	 * least 1000 times, which takes a long time.
	 *
	 * The number of 1000 blobs is chosen in such a way that it's
	 * noticeable when the bug creeps in again, as it takes around 12
	 * minutes on my machine to compute the following merge.
	 */
	opts.target_limit = 5000;
	cl_git_pass(git_tree_lookup(&ancestor_tree, repo, &ancestor_oid));
	cl_git_pass(git_tree_lookup(&their_tree, repo, &theirs_oid));
	cl_git_pass(git_tree_lookup(&our_tree, repo, &ours_oid));
	cl_git_pass(git_merge_trees(&index, repo, ancestor_tree, our_tree, their_tree, &opts));

	git_treebuilder_free(builder);
	git_str_dispose(&path);
	git_index_free(index);
	git_tree_free(ancestor_tree);
	git_tree_free(their_tree);
	git_tree_free(our_tree);
	git__free(data);
}

void test_merge_trees_renames__emptyfile_renames(void)
{
	git_index *index;
	git_merge_options *opts = NULL;

	struct merge_index_entry merge_index_entries[] = {
		{ 0100644, "e69de29bb2d1d6434b8b29ae775ad8c2e48c5391", 1, "bar" },
		{ 0100644, "60b12be2d2f57977ce83d8dfd32e2394ac1ba1a2", 3, "bar" },
		{ 0100644, "e69de29bb2d1d6434b8b29ae775ad8c2e48c5391", 0, "boo" },
		{ 0100644, "e50a49f9558d09d4d3bfc108363bb24c127ed263", 0, "foo" },
	};

	cl_git_pass(merge_trees_from_branches(&index, repo,
		"emptyfile_renames", "emptyfile_renames-branch",
		opts));
	cl_assert(merge_test_index(index, merge_index_entries, 4));
	git_index_free(index);
}

static void create_tree(git_tree **out, const char *path, const char *content)
{
	git_treebuilder *builder;
	git_oid blob_id, tree_id;

	cl_git_pass(git_blob_create_from_buffer(&blob_id, repo,
		content, strlen(content)));
	cl_git_pass(git_treebuilder_new(&builder, repo, NULL));
	cl_git_pass(git_treebuilder_insert(NULL, builder, path,
		&blob_id, GIT_FILEMODE_BLOB));
	cl_git_pass(git_treebuilder_write(&tree_id, builder));
	cl_git_pass(git_tree_lookup(out, repo, &tree_id));

	git_treebuilder_free(builder);
}

static void assert_entry(
	git_index *index,
	const char *path,
	int stage,
	const char *expected)
{
	const git_index_entry *entry;
	git_blob *blob;

	cl_assert((entry = git_index_get_bypath(index, path, stage)));
	cl_git_pass(git_blob_lookup(&blob, repo, &entry->id));
	cl_assert_equal_s(expected, git_blob_rawcontent(blob));
	git_blob_free(blob);
}

/*
 * Merge a side that renames a file (changing `original` to `renamed`) with
 * a side that edits the file in place, each as ours and as theirs.  When
 * the rename is found, the result is `merged`; if that is NULL, then the
 * file must be a modify/delete conflict, instead.
 */
static void check_rename(
	const char *original,
	const char *renamed,
	const char *edited,
	const char *merged,
	unsigned int threshold)
{
	git_merge_options opts = GIT_MERGE_OPTIONS_INIT;
	git_tree *ancestor_tree, *renamed_tree, *edited_tree;
	git_index *index;
	int edited_stage;

	opts.rename_threshold = threshold;

	create_tree(&ancestor_tree, "original.txt", original);
	create_tree(&renamed_tree, "renamed.txt", renamed);
	create_tree(&edited_tree, "original.txt", edited);

	for (edited_stage = 2; edited_stage <= 3; edited_stage++) {
		cl_git_pass(git_merge_trees(&index, repo, ancestor_tree,
			edited_stage == 2 ? edited_tree : renamed_tree,
			edited_stage == 2 ? renamed_tree : edited_tree,
			&opts));

		if (merged) {
			cl_assert_equal_i(1, git_index_entrycount(index));
			assert_entry(index, "renamed.txt", 0, merged);
		} else {
			cl_assert_equal_i(3, git_index_entrycount(index));
			assert_entry(index, "original.txt", 1, original);
			assert_entry(index, "original.txt", edited_stage, edited);
			assert_entry(index, "renamed.txt", 0, renamed);
		}

		git_index_free(index);
	}

	git_tree_free(ancestor_tree);
	git_tree_free(renamed_tree);
	git_tree_free(edited_tree);
}

#define SHORT_LINES "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\n"
#define SHORT_LINES_CHANGED "ONE\nTWO\nTHREE\nFOUR\nFIVE\nSIX\nSEVEN\nEIGHT\n"
#define LONG_LINE "a long line, with more bytes than all of the lines above it\n"
#define LONG_LINE_CHANGED "another line, that is as long as the one that it is replacing\n"

/*
 * Similarity is the share of bytes that are the same, not of lines.  Core
 * git has the same results for the merges in these tests.
 */
void test_merge_trees_renames__most_bytes_unchanged(void)
{
	/* Most lines are changed, but the files are 62% similar. */
	check_rename(
		SHORT_LINES LONG_LINE "\nlast\n",
		SHORT_LINES_CHANGED LONG_LINE "\nlast\n",
		SHORT_LINES LONG_LINE "\nlast, edited\n",
		SHORT_LINES_CHANGED LONG_LINE "\nlast, edited\n",
		0);
}

void test_merge_trees_renames__most_bytes_changed(void)
{
	/* Only one line is changed, but the files are 42% similar. */
	check_rename(
		SHORT_LINES LONG_LINE "last\n",
		SHORT_LINES LONG_LINE_CHANGED "last\n",
		SHORT_LINES LONG_LINE "last, edited\n",
		NULL,
		0);
}

void test_merge_trees_renames__threshold(void)
{
	const char *original = SHORT_LINES LONG_LINE "\nlast\n";
	const char *renamed = SHORT_LINES_CHANGED LONG_LINE "\nlast\n";
	const char *edited = SHORT_LINES LONG_LINE "\nlast, edited\n";
	const char *merged = SHORT_LINES_CHANGED LONG_LINE "\nlast, edited\n";

	check_rename(original, renamed, edited, merged, 62);
	check_rename(original, renamed, edited, NULL, 63);
}

void test_merge_trees_renames__indentation_changed(void)
{
	/* Leading whitespace is not ignored: the files are 6% similar. */
	check_rename(
		"\tfirst();\n\tsecond();\n\tthird();\n\tfourth();\n\tfifth();\n\nlast\n",
		"        first();\n        second();\n        third();\n"
		"        fourth();\n        fifth();\n\nlast\n",
		"\tfirst();\n\tsecond();\n\tthird();\n\tfourth();\n\tfifth();\n\nlast, edited\n",
		NULL,
		0);
}

/*
 * Merge two sides that both rename a file, each as ours and as theirs.
 * The result is `merged`, in `path_one`; if that is NULL, then the file
 * must be in conflict.
 */
static void check_both_renamed(
	const char *original,
	const char *path_one,
	const char *one,
	const char *path_two,
	const char *two,
	const char *merged)
{
	git_tree *ancestor_tree, *one_tree, *two_tree;
	git_index *index;
	int one_stage;

	create_tree(&ancestor_tree, "original.txt", original);
	create_tree(&one_tree, path_one, one);
	create_tree(&two_tree, path_two, two);

	for (one_stage = 2; one_stage <= 3; one_stage++) {
		cl_git_pass(git_merge_trees(&index, repo, ancestor_tree,
			one_stage == 2 ? one_tree : two_tree,
			one_stage == 2 ? two_tree : one_tree,
			NULL));

		if (merged) {
			cl_assert_equal_i(1, git_index_entrycount(index));
			assert_entry(index, path_one, 0, merged);
		} else {
			cl_assert_equal_i(3, git_index_entrycount(index));
			assert_entry(index, "original.txt", 1, original);
			assert_entry(index, path_one, one_stage, one);
			assert_entry(index, path_two, 5 - one_stage, two);
		}

		git_index_free(index);
	}

	git_tree_free(ancestor_tree);
	git_tree_free(one_tree);
	git_tree_free(two_tree);
}

void test_merge_trees_renames__both_renamed_and_edited(void)
{
	check_both_renamed(
		"first\n" SHORT_LINES "last\n",
		"renamed.txt", "first, edited\n" SHORT_LINES "last\n",
		"renamed.txt", "first\n" SHORT_LINES "last, edited\n",
		"first, edited\n" SHORT_LINES "last, edited\n");
}

void test_merge_trees_renames__both_renamed_with_conflicting_edits(void)
{
	check_both_renamed(
		"first\n" SHORT_LINES "last\n",
		"renamed.txt", "first\n" SHORT_LINES "last, edited\n",
		"renamed.txt", "first\n" SHORT_LINES "last, changed\n",
		NULL);
}

void test_merge_trees_renames__renamed_to_different_paths_and_edited(void)
{
	check_both_renamed(
		"first\n" SHORT_LINES "last\n",
		"one.txt", "first, edited\n" SHORT_LINES "last\n",
		"two.txt", "first\n" SHORT_LINES "last, edited\n",
		NULL);
}

void test_merge_trees_renames__both_renamed_favor(void)
{
	git_merge_options opts = GIT_MERGE_OPTIONS_INIT;
	git_tree *ancestor_tree, *our_tree, *their_tree;
	git_index *index;

	opts.file_favor = GIT_MERGE_FILE_FAVOR_THEIRS;

	create_tree(&ancestor_tree, "original.txt", SHORT_LINES "last\n");
	create_tree(&our_tree, "renamed.txt", SHORT_LINES "last, edited\n");
	create_tree(&their_tree, "renamed.txt", SHORT_LINES "last, changed\n");

	cl_git_pass(git_merge_trees(&index, repo,
		ancestor_tree, our_tree, their_tree, &opts));

	cl_assert_equal_i(1, git_index_entrycount(index));
	assert_entry(index, "renamed.txt", 0, SHORT_LINES "last, changed\n");

	git_index_free(index);
	git_tree_free(ancestor_tree);
	git_tree_free(our_tree);
	git_tree_free(their_tree);
}
