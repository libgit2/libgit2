#include "clar_libgit2.h"
#include "apply_helpers.h"

static git_repository *repo;
static git_index *idx;
static git_diff *diff;

static const char patch[] =
	"diff --git a/child b/child\n"
	"deleted file mode 160000\n"
	"index 754e144..0000000\n"
	"--- a/child\n"
	"+++ /dev/null\n"
	"@@ -1 +0,0 @@\n"
	"-Subproject commit 754e144bcff7c098615101b14d19674d838b4d70\n";

void test_apply_gitlink__initialize(void)
{
	git_index_entry entry = { 0 };

	repo = cl_git_sandbox_init_new("parent");
	cl_git_pass(git_repository_index(&idx, repo));

	/* The submodule commit is not an object in the parent repository. */
	entry.mode = GIT_FILEMODE_COMMIT;
	entry.path = "child";
	cl_git_pass(git_oid_from_string(&entry.id,
		"754e144bcff7c098615101b14d19674d838b4d70", GIT_OID_SHA1));
	cl_git_pass(git_index_add(idx, &entry));
	cl_git_pass(git_index_write(idx));

	cl_git_pass(diff_from_buffer(&diff, patch, strlen(patch)));
}

void test_apply_gitlink__cleanup(void)
{
	git_diff_free(diff);
	git_index_free(idx);
	cl_git_sandbox_cleanup();
}

void test_apply_gitlink__delete_preserves_submodule_contents(void)
{
	static const char modules[] =
		"diff --git a/.gitmodules b/.gitmodules\n"
		"index fd3822b..e69de29 100644\n"
		"--- a/.gitmodules\n"
		"+++ b/.gitmodules\n"
		"@@ -1,3 +0,0 @@\n"
		"-[submodule \"child\"]\n"
		"-\tpath = child\n"
		"-\turl = ../child\n";
	git_str combined = GIT_STR_INIT;

	cl_git_mkfile("parent/.gitmodules",
		"[submodule \"child\"]\n\tpath = child\n\turl = ../child\n");
	cl_git_pass(git_index_add_bypath(idx, ".gitmodules"));
	cl_git_pass(git_index_write(idx));
	cl_must_pass(p_mkdir("parent/child", 0777));
	cl_git_mkfile("parent/child/local", "local changes\n");

	git_diff_free(diff);
	cl_git_pass(git_str_sets(&combined, modules));
	cl_git_pass(git_str_puts(&combined, patch));
	cl_git_pass(diff_from_buffer(&diff, combined.ptr, combined.size));
	git_str_dispose(&combined);

	cl_git_pass(git_apply(repo, diff, GIT_APPLY_LOCATION_BOTH, NULL));
	cl_git_pass(git_index_read(idx, 1));
	cl_assert_equal_sz(1, git_index_entrycount(idx));
	cl_assert(git_index_get_bypath(idx, ".gitmodules", 0));
	cl_assert_equal_file("", 0, "parent/.gitmodules");
	cl_assert_equal_file("local changes\n", 0, "parent/child/local");
}

void test_apply_gitlink__unpopulated_submodule(void)
{
	cl_git_pass(git_apply(repo, diff, GIT_APPLY_LOCATION_BOTH, NULL));
	cl_git_pass(git_index_read(idx, 1));
	cl_assert_equal_sz(0, git_index_entrycount(idx));
	cl_assert(!git_fs_path_exists("parent/child"));
}

void test_apply_gitlink__delete_from_index(void)
{
	git_apply_options opts = GIT_APPLY_OPTIONS_INIT;

	opts.flags = GIT_APPLY_CHECK;
	cl_git_pass(git_apply(repo, diff, GIT_APPLY_LOCATION_INDEX, &opts));
	cl_git_pass(git_index_read(idx, 1));
	cl_assert_equal_sz(1, git_index_entrycount(idx));

	cl_git_pass(git_apply(repo, diff, GIT_APPLY_LOCATION_INDEX, NULL));
	cl_git_pass(git_index_read(idx, 1));
	cl_assert_equal_sz(0, git_index_entrycount(idx));
}

void test_apply_gitlink__delete_from_tree(void)
{
	git_tree *tree;
	git_oid id;
	git_index *result;

	cl_git_pass(git_index_write_tree(&id, idx));
	cl_git_pass(git_tree_lookup(&tree, repo, &id));
	cl_git_pass(git_apply_to_tree(&result, repo, tree, diff, NULL));
	cl_assert_equal_sz(0, git_index_entrycount(result));
	cl_assert_equal_sz(1, git_index_entrycount(idx));

	git_index_free(result);
	git_tree_free(tree);
}

void test_apply_gitlink__reject_delete_of_different_commit(void)
{
	git_index_entry entry = *git_index_get_byindex(idx, 0);

	cl_git_pass(git_oid_from_string(&entry.id,
		"754e144bcff7c098615101b14d19674d838b4d71", GIT_OID_SHA1));
	cl_git_pass(git_index_add(idx, &entry));
	cl_git_pass(git_index_write(idx));
	cl_git_fail_with(GIT_EAPPLYFAIL,
		git_apply(repo, diff, GIT_APPLY_LOCATION_INDEX, NULL));
	cl_git_pass(git_index_read(idx, 1));
	cl_assert_equal_sz(1, git_index_entrycount(idx));
	cl_assert_equal_oid(&entry.id, &git_index_get_byindex(idx, 0)->id);
}

static int skip_gitlink(const git_diff_delta *delta, void *payload)
{
	GIT_UNUSED(payload);
	return delta->old_file.mode == GIT_FILEMODE_COMMIT;
}

void test_apply_gitlink__skip_deletion(void)
{
	git_apply_options opts = GIT_APPLY_OPTIONS_INIT;

	git_tree *tree;
	git_oid id;
	git_index *result;

	opts.delta_cb = skip_gitlink;
	cl_git_pass(git_index_write_tree(&id, idx));
	cl_git_pass(git_tree_lookup(&tree, repo, &id));
	cl_git_pass(git_apply_to_tree(&result, repo, tree, diff, &opts));
	cl_assert_equal_sz(1, git_index_entrycount(result));
	git_index_free(result);
	git_tree_free(tree);

	cl_git_pass(git_apply(repo, diff, GIT_APPLY_LOCATION_BOTH, &opts));
	cl_git_pass(git_index_read(idx, 1));
	cl_assert_equal_sz(1, git_index_entrycount(idx));

	cl_git_pass(git_apply(repo, diff, GIT_APPLY_LOCATION_INDEX, &opts));
	cl_git_pass(git_index_read(idx, 1));
	cl_assert_equal_sz(1, git_index_entrycount(idx));
}

static void replace_gitlink_with_directory(bool add_first)
{
	static const char add[] =
		"diff --git a/child/file b/child/file\n"
		"new file mode 100644\n"
		"index 0000000..e69de29\n";
	git_str combined = GIT_STR_INIT;
	git_tree *tree;
	git_oid id;
	git_index *result;

	cl_git_pass(git_index_write_tree(&id, idx));
	cl_git_pass(git_tree_lookup(&tree, repo, &id));

	git_diff_free(diff);
	cl_git_pass(git_str_sets(&combined, add_first ? add : patch));
	cl_git_pass(git_str_puts(&combined, add_first ? patch : add));
	cl_git_pass(diff_from_buffer(&diff, combined.ptr, combined.size));
	git_str_dispose(&combined);

	cl_assert_equal_sz(2, git_diff_num_deltas(diff));
	cl_assert_equal_i(add_first ? GIT_DELTA_ADDED : GIT_DELTA_DELETED,
		git_diff_get_delta(diff, 0)->status);
	cl_git_pass(git_apply_to_tree(&result, repo, tree, diff, NULL));
	cl_assert_equal_sz(1, git_index_entrycount(result));
	cl_assert(git_index_get_bypath(result, "child/file", 0));
	cl_assert(git_index_get_bypath(idx, "child", 0));

	git_index_free(result);
	git_tree_free(tree);
}

void test_apply_gitlink__add_child_before_deleting_gitlink(void)
{
	replace_gitlink_with_directory(true);
}

void test_apply_gitlink__add_child_after_deleting_gitlink(void)
{
	replace_gitlink_with_directory(false);
}
