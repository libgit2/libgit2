#include "clar_libgit2.h"
#include "apply_helpers.h"

/*
 * As in git, a copy reads its source as it was before the patch (not
 * as an earlier delta of the patch changed it), and leaves its source
 * in place.
 */

static git_repository *repo;

#define TEST_REPO_PATH "merge-recursive"

#define ASPARAGUS "f51658077d85f2264fa179b4d0848268cb3475c3"
#define ASPARAGUS_MODIFIED "ffb36e513f5fdf8a6ba850a20142676a2ac4807d"
#define ASPARAGUS_COPY_EDITED "3aaa2ea61f80ed7ce79bf4e6542014a84e03e2d9"
#define BEEF "68f6182f4c85d39e1309d97c7e456156dc9c0096"
#define BEEF_MODIFIED "235069d201e6c68f3cbe379ecb920cd2f60c030e"
#define BOUILLI "4b7c5650008b2e747fe1809eeb5a1dde0e80850a"
#define GRAVY "c4e6cca3ec6ae0148ed231f97257df8c311e015f"
#define NEWFILE "6370543fcfedb3e6516ec53b06158f3687dc1447"
#define OYSTER "68af1fc7407fd9addf1701a87eb1c95c7494c598"
#define VEAL "94d2c01087f48213bd157222d54edfefd77c9bba"

#define DIFF_COPY_ASPARAGUS \
	"diff --git a/asparagus.txt b/copy.txt\n" \
	"similarity index 100%\n" \
	"copy from asparagus.txt\n" \
	"copy to copy.txt\n"

#define DIFF_COPY_ASPARAGUS_AND_EDIT \
	"diff --git a/asparagus.txt b/copy.txt\n" \
	"similarity index 90%\n" \
	"copy from asparagus.txt\n" \
	"copy to copy.txt\n" \
	"index f516580..3aaa2ea 100644\n" \
	"--- a/asparagus.txt\n" \
	"+++ b/copy.txt\n" \
	"@@ -1 +1 @@\n" \
	"-ASPARAGUS SOUP!\n" \
	"+COPY SOUP!\n"

#define DIFF_COPY_NEWFILE \
	"diff --git a/newfile.txt b/copy.txt\n" \
	"similarity index 100%\n" \
	"copy from newfile.txt\n" \
	"copy to copy.txt\n"

#define DIFF_COPY_BEEF_OVER_ASPARAGUS \
	"diff --git a/beef.txt b/asparagus.txt\n" \
	"similarity index 100%\n" \
	"copy from beef.txt\n" \
	"copy to asparagus.txt\n"

#define DIFF_DELETE_ASPARAGUS \
	"diff --git a/asparagus.txt b/asparagus.txt\n" \
	"deleted file mode 100644\n" \
	"index f516580..0000000\n" \
	"--- a/asparagus.txt\n" \
	"+++ /dev/null\n" \
	"@@ -1,10 +0,0 @@\n" \
	"-ASPARAGUS SOUP!\n" \
	"-\n" \
	"-Take four large bunches of asparagus, scrape it nicely, cut off one inch\n" \
	"-of the tops, and lay them in water, chop the stalks and put them on the\n" \
	"-fire with a piece of bacon, a large onion cut up, and pepper and salt;\n" \
	"-add two quarts of water, boil them till the stalks are quite soft, then\n" \
	"-pulp them through a sieve, and strain the water to it, which must be put\n" \
	"-back in the pot; put into it a chicken cut up, with the tops of\n" \
	"-asparagus which had been laid by, boil it until these last articles are\n" \
	"-sufficiently done, thicken with flour, butter and milk, and serve it up.\n"

#define DIFF_MODIFY_ASPARAGUS \
	"diff --git a/asparagus.txt b/asparagus.txt\n" \
	"index f516580..ffb36e5 100644\n" \
	"--- a/asparagus.txt\n" \
	"+++ b/asparagus.txt\n" \
	"@@ -1 +1 @@\n" \
	"-ASPARAGUS SOUP!\n" \
	"+ASPARAGUS SOUP.\n"

#define DIFF_MODIFY_ASPARAGUS_FROM_BEEF \
	"diff --git a/asparagus.txt b/asparagus.txt\n" \
	"index 68f6182..235069d 100644\n" \
	"--- a/asparagus.txt\n" \
	"+++ b/asparagus.txt\n" \
	"@@ -1 +1 @@\n" \
	"-BEEF SOUP.\n" \
	"+BEEF SOUP!\n"

#define DIFF_RENAME_ASPARAGUS \
	"diff --git a/asparagus.txt b/renamed.txt\n" \
	"similarity index 100%\n" \
	"rename from asparagus.txt\n" \
	"rename to renamed.txt\n"

static struct merge_index_entry copy_kept[] = {
	{ 0100644, ASPARAGUS, 0, "asparagus.txt" },
	{ 0100644, BEEF, 0, "beef.txt" },
	{ 0100644, BOUILLI, 0, "bouilli.txt" },
	{ 0100644, ASPARAGUS, 0, "copy.txt" },
	{ 0100644, GRAVY, 0, "gravy.txt" },
	{ 0100644, OYSTER, 0, "oyster.txt" },
	{ 0100644, VEAL, 0, "veal.txt" },
};

static struct merge_index_entry copy_of_deleted[] = {
	{ 0100644, BEEF, 0, "beef.txt" },
	{ 0100644, BOUILLI, 0, "bouilli.txt" },
	{ 0100644, ASPARAGUS, 0, "copy.txt" },
	{ 0100644, GRAVY, 0, "gravy.txt" },
	{ 0100644, OYSTER, 0, "oyster.txt" },
	{ 0100644, VEAL, 0, "veal.txt" },
};

static struct merge_index_entry copy_of_renamed[] = {
	{ 0100644, BEEF, 0, "beef.txt" },
	{ 0100644, BOUILLI, 0, "bouilli.txt" },
	{ 0100644, ASPARAGUS, 0, "copy.txt" },
	{ 0100644, GRAVY, 0, "gravy.txt" },
	{ 0100644, OYSTER, 0, "oyster.txt" },
	{ 0100644, ASPARAGUS, 0, "renamed.txt" },
	{ 0100644, VEAL, 0, "veal.txt" },
};

static struct merge_index_entry copy_of_modified[] = {
	{ 0100644, ASPARAGUS_MODIFIED, 0, "asparagus.txt" },
	{ 0100644, BEEF, 0, "beef.txt" },
	{ 0100644, BOUILLI, 0, "bouilli.txt" },
	{ 0100644, ASPARAGUS, 0, "copy.txt" },
	{ 0100644, GRAVY, 0, "gravy.txt" },
	{ 0100644, OYSTER, 0, "oyster.txt" },
	{ 0100644, VEAL, 0, "veal.txt" },
};

static struct merge_index_entry edited_copy_of_modified[] = {
	{ 0100644, ASPARAGUS_MODIFIED, 0, "asparagus.txt" },
	{ 0100644, BEEF, 0, "beef.txt" },
	{ 0100644, BOUILLI, 0, "bouilli.txt" },
	{ 0100644, ASPARAGUS_COPY_EDITED, 0, "copy.txt" },
	{ 0100644, GRAVY, 0, "gravy.txt" },
	{ 0100644, OYSTER, 0, "oyster.txt" },
	{ 0100644, VEAL, 0, "veal.txt" },
};

static struct merge_index_entry recreated_by_copy[] = {
	{ 0100644, BEEF_MODIFIED, 0, "asparagus.txt" },
	{ 0100644, BEEF, 0, "beef.txt" },
	{ 0100644, BOUILLI, 0, "bouilli.txt" },
	{ 0100644, GRAVY, 0, "gravy.txt" },
	{ 0100644, OYSTER, 0, "oyster.txt" },
	{ 0100644, VEAL, 0, "veal.txt" },
};

void test_apply_copy__initialize(void)
{
	git_oid oid;
	git_commit *commit;

	repo = cl_git_sandbox_init(TEST_REPO_PATH);

	git_oid_from_string(&oid, "539bd011c4822c560c1d17cab095006b7a10f707", GIT_OID_SHA1);
	cl_git_pass(git_commit_lookup(&commit, repo, &oid));
	cl_git_pass(git_reset(repo, (git_object *)commit, GIT_RESET_HARD, NULL));
	git_commit_free(commit);
}

void test_apply_copy__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

static int apply_patch(const char *patch, git_apply_location_t location)
{
	git_diff *diff;
	int error;

	cl_git_pass(diff_from_buffer(&diff, patch, strlen(patch)));
	error = git_apply(repo, diff, location, NULL);
	git_diff_free(diff);

	return error;
}

static void assert_applied(
	const char *patch,
	git_apply_location_t location,
	struct merge_index_entry *expected,
	size_t expected_cnt)
{
	cl_git_pass(apply_patch(patch, location));

	if (location == GIT_APPLY_LOCATION_INDEX)
		validate_workdir_unchanged(repo);
	else
		validate_apply_workdir(repo, expected, expected_cnt);

	if (location == GIT_APPLY_LOCATION_WORKDIR)
		validate_index_unchanged(repo);
	else
		validate_apply_index(repo, expected, expected_cnt);
}

#define ASSERT_APPLIED(patch, location, expected) \
	assert_applied(patch, location, expected, \
		sizeof(expected) / sizeof(struct merge_index_entry))

void test_apply_copy__keeps_source_workdir(void)
{
	ASSERT_APPLIED(DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_WORKDIR, copy_kept);
}

void test_apply_copy__keeps_source_index(void)
{
	ASSERT_APPLIED(DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_INDEX, copy_kept);
}

void test_apply_copy__keeps_source_both(void)
{
	ASSERT_APPLIED(DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_BOTH, copy_kept);
}

/* A copy of a file that an earlier delta deleted reads the original. */
void test_apply_copy__after_delete_of_source_workdir(void)
{
	ASSERT_APPLIED(DIFF_DELETE_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_WORKDIR, copy_of_deleted);
}

void test_apply_copy__after_delete_of_source_index(void)
{
	ASSERT_APPLIED(DIFF_DELETE_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_INDEX, copy_of_deleted);
}

void test_apply_copy__after_delete_of_source_both(void)
{
	ASSERT_APPLIED(DIFF_DELETE_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_BOTH, copy_of_deleted);
}

void test_apply_copy__after_rename_of_source_workdir(void)
{
	ASSERT_APPLIED(DIFF_RENAME_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_WORKDIR, copy_of_renamed);
}

void test_apply_copy__after_rename_of_source_index(void)
{
	ASSERT_APPLIED(DIFF_RENAME_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_INDEX, copy_of_renamed);
}

void test_apply_copy__after_rename_of_source_both(void)
{
	ASSERT_APPLIED(DIFF_RENAME_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_BOTH, copy_of_renamed);
}

/* A copy of a file that an earlier delta modified reads the original. */
void test_apply_copy__after_modify_of_source_workdir(void)
{
	ASSERT_APPLIED(DIFF_MODIFY_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_WORKDIR, copy_of_modified);
}

void test_apply_copy__after_modify_of_source_index(void)
{
	ASSERT_APPLIED(DIFF_MODIFY_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_INDEX, copy_of_modified);
}

void test_apply_copy__after_modify_of_source_both(void)
{
	ASSERT_APPLIED(DIFF_MODIFY_ASPARAGUS DIFF_COPY_ASPARAGUS,
		GIT_APPLY_LOCATION_BOTH, copy_of_modified);
}

/* ... and a change to the copy applies to the original, too. */
void test_apply_copy__edit_after_modify_of_source_workdir(void)
{
	ASSERT_APPLIED(DIFF_MODIFY_ASPARAGUS DIFF_COPY_ASPARAGUS_AND_EDIT,
		GIT_APPLY_LOCATION_WORKDIR, edited_copy_of_modified);
}

void test_apply_copy__edit_after_modify_of_source_index(void)
{
	ASSERT_APPLIED(DIFF_MODIFY_ASPARAGUS DIFF_COPY_ASPARAGUS_AND_EDIT,
		GIT_APPLY_LOCATION_INDEX, edited_copy_of_modified);
}

void test_apply_copy__edit_after_modify_of_source_both(void)
{
	ASSERT_APPLIED(DIFF_MODIFY_ASPARAGUS DIFF_COPY_ASPARAGUS_AND_EDIT,
		GIT_APPLY_LOCATION_BOTH, edited_copy_of_modified);
}

/* A later modification of the source does not change the copy. */
void test_apply_copy__before_modify_of_source_both(void)
{
	ASSERT_APPLIED(DIFF_COPY_ASPARAGUS DIFF_MODIFY_ASPARAGUS,
		GIT_APPLY_LOCATION_BOTH, copy_of_modified);
}

/* A file that the patch deleted may be recreated by a copy. */
void test_apply_copy__recreates_deleted_file_workdir(void)
{
	ASSERT_APPLIED(DIFF_DELETE_ASPARAGUS DIFF_COPY_BEEF_OVER_ASPARAGUS
		DIFF_MODIFY_ASPARAGUS_FROM_BEEF,
		GIT_APPLY_LOCATION_WORKDIR, recreated_by_copy);
}

void test_apply_copy__recreates_deleted_file_index(void)
{
	ASSERT_APPLIED(DIFF_DELETE_ASPARAGUS DIFF_COPY_BEEF_OVER_ASPARAGUS
		DIFF_MODIFY_ASPARAGUS_FROM_BEEF,
		GIT_APPLY_LOCATION_INDEX, recreated_by_copy);
}

void test_apply_copy__recreates_deleted_file_both(void)
{
	ASSERT_APPLIED(DIFF_DELETE_ASPARAGUS DIFF_COPY_BEEF_OVER_ASPARAGUS
		DIFF_MODIFY_ASPARAGUS_FROM_BEEF,
		GIT_APPLY_LOCATION_BOTH, recreated_by_copy);
}

/* As in git, a copy of a file that an earlier delta added is not found. */
void test_apply_copy__cant_copy_file_added_by_patch(void)
{
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_patch(
		DIFF_ADD_FILE DIFF_COPY_NEWFILE,
		GIT_APPLY_LOCATION_WORKDIR));
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_patch(
		DIFF_ADD_FILE DIFF_COPY_NEWFILE,
		GIT_APPLY_LOCATION_INDEX));
	cl_git_fail_with(GIT_EAPPLYFAIL, apply_patch(
		DIFF_ADD_FILE DIFF_COPY_NEWFILE,
		GIT_APPLY_LOCATION_BOTH));

	validate_index_unchanged(repo);
	validate_workdir_unchanged(repo);
}

static void assert_applied_to_tree(
	const char *patch,
	struct merge_index_entry *expected,
	size_t expected_cnt)
{
	git_oid oid;
	git_commit *commit;
	git_tree *tree;
	git_diff *diff;
	git_index *index = NULL;

	git_oid_from_string(&oid, "539bd011c4822c560c1d17cab095006b7a10f707", GIT_OID_SHA1);
	cl_git_pass(git_commit_lookup(&commit, repo, &oid));
	cl_git_pass(git_commit_tree(&tree, commit));

	cl_git_pass(diff_from_buffer(&diff, patch, strlen(patch)));
	cl_git_pass(git_apply_to_tree(&index, repo, tree, diff, NULL));
	cl_assert(merge_test_index(index, expected, expected_cnt));

	git_index_free(index);
	git_diff_free(diff);
	git_tree_free(tree);
	git_commit_free(commit);
}

void test_apply_copy__tree_after_delete_of_source(void)
{
	assert_applied_to_tree(DIFF_DELETE_ASPARAGUS DIFF_COPY_ASPARAGUS,
		copy_of_deleted, ARRAY_SIZE(copy_of_deleted));
}

void test_apply_copy__tree_after_modify_of_source(void)
{
	assert_applied_to_tree(DIFF_MODIFY_ASPARAGUS DIFF_COPY_ASPARAGUS,
		copy_of_modified, ARRAY_SIZE(copy_of_modified));
}
