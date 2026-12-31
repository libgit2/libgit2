#include "clar_libgit2.h"
#include "index.h"
#include "diff.h"
#include <locale.h>

static git_index *test_index;
static char *previous_locale;

void test_index_inmemory__cleanup(void)
{
	git_index_free(test_index);
	test_index = NULL;

	if (previous_locale) {
		setlocale(LC_CTYPE, previous_locale);
		git__free(previous_locale);
		previous_locale = NULL;
	}
}

static void use_single_byte_locale(void)
{
	if (!previous_locale) {
		previous_locale = git__strdup(setlocale(LC_CTYPE, NULL));
		cl_assert(previous_locale);
	}

#ifdef GIT_WIN32
	cl_assert(setlocale(LC_CTYPE, "English_United States.1252"));
#else
	cl_skip();
#endif
}

static const char *utf8_paths[] = {
	"a.txt", "z.txt", "\xc3\xa4.txt", "\xe1\x80\x80.txt"
};

static void add_utf8_entries(void)
{
	git_index_entry entry = {{0}};
	size_t i;

	cl_git_pass(git_index_new(&test_index));
	cl_git_pass(git_index_set_caps(test_index, GIT_INDEX_CAPABILITY_IGNORE_CASE));
	entry.mode = GIT_FILEMODE_BLOB;
	cl_git_pass(git_oid_from_string(&entry.id,
		"a8233120f6ad708f843d861ce2b7228ec4e3dec6", GIT_OID_SHA1));

	for (i = 0; i < ARRAY_SIZE(utf8_paths); i++) {
		entry.path = utf8_paths[i];
		cl_git_pass(git_index_add(test_index, &entry));
	}
}

void test_index_inmemory__ignorecase_sort_is_locale_independent(void)
{
	size_t i;

	use_single_byte_locale();
	add_utf8_entries();

	for (i = 0; i < ARRAY_SIZE(utf8_paths); i++)
		cl_assert_equal_s(utf8_paths[i], git_index_get_byindex(test_index, i)->path);
}

void test_index_inmemory__ignorecase_search_survives_locale_change(void)
{
	size_t i, pos;

	use_single_byte_locale();
	cl_assert(setlocale(LC_CTYPE, "C"));
	add_utf8_entries();
	cl_assert(git_index_get_byindex(test_index, 0));
	use_single_byte_locale();

	for (i = 0; i < ARRAY_SIZE(utf8_paths); i++) {
		cl_git_pass(git_index_find(&pos, test_index, utf8_paths[i]));
		cl_assert_equal_sz(i, pos);
		cl_git_pass(git_index__find_pos(&pos, test_index, utf8_paths[i],
			strlen(utf8_paths[i]), GIT_INDEX_STAGE_ANY));
		cl_assert_equal_sz(i, pos);
	}

	cl_git_pass(git_index_find(&pos, test_index, "A.TXT"));
	cl_assert_equal_sz(0, pos);
}

void test_index_inmemory__ignorecase_entrymap_is_locale_independent(void)
{
	git_index_entrymap map = GIT_INDEX_ENTRYMAP_INIT;
	git_index_entry a = {{0}}, b = {{0}};
	git_index_entry *found = NULL;

	use_single_byte_locale();

	map.ignore_case = 1;
	a.path = "\xe7\x9a\x8a.txt";
	b.path = "\xe7\x9a\x9a.txt";

	cl_git_pass(git_index_entrymap_put(&map, &a));
	cl_git_pass(git_index_entrymap_put(&map, &b));

	cl_git_pass(git_index_entrymap_get(&found, &map, &a));
	cl_assert_equal_s(a.path, found->path);
	cl_git_pass(git_index_entrymap_get(&found, &map, &b));
	cl_assert_equal_s(b.path, found->path);

	git_index_entrymap_dispose(&map);
}

void test_index_inmemory__ignorecase_diff_cmp_and_merge_are_locale_independent(void)
{
	git_repository *repo;
	git_index *idx_empty = NULL, *idx_a = NULL, *idx_b = NULL;
	git_index_entry entry_a = {{0}}, entry_b = {{0}};
	git_diff_delta delta_a = {0}, delta_b = {0};
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	git_diff *diff_a = NULL, *diff_b = NULL;

	use_single_byte_locale();

	entry_a.path = "\xe7\x9a\x8a.txt";
	entry_b.path = "\xe7\x9a\x9a.txt";
	delta_a.old_file.path = entry_a.path;
	delta_b.old_file.path = entry_b.path;

	cl_assert(git_diff__entry_icmp(&entry_a, &entry_b) < 0);
	cl_assert(git_diff_delta__casecmp(&delta_a, &delta_b) < 0);
	cl_assert(STRCMP_CASESELECT(true, entry_a.path, entry_b.path) < 0);

	repo = cl_git_sandbox_init("empty_standard_repo");
	cl_git_pass(git_index_new(&idx_empty));
	cl_git_pass(git_index_new(&idx_a));
	cl_git_pass(git_index_new(&idx_b));
	cl_git_pass(git_index_set_caps(idx_empty, GIT_INDEX_CAPABILITY_IGNORE_CASE));
	cl_git_pass(git_index_set_caps(idx_a, GIT_INDEX_CAPABILITY_IGNORE_CASE));
	cl_git_pass(git_index_set_caps(idx_b, GIT_INDEX_CAPABILITY_IGNORE_CASE));

	entry_a.mode = GIT_FILEMODE_BLOB;
	entry_b.mode = GIT_FILEMODE_BLOB;
	cl_git_pass(git_blob_create_from_buffer(&entry_a.id, repo, "a\n", 2));
	cl_git_pass(git_blob_create_from_buffer(&entry_b.id, repo, "b\n", 2));
	cl_git_pass(git_index_add(idx_a, &entry_a));
	cl_git_pass(git_index_add(idx_b, &entry_b));

	opts.flags |= GIT_DIFF_IGNORE_CASE;
	cl_git_pass(git_diff_index_to_index(&diff_a, repo, idx_empty, idx_a, &opts));
	cl_git_pass(git_diff_index_to_index(&diff_b, repo, idx_empty, idx_b, &opts));

	cl_git_pass(git_diff_merge(diff_a, diff_b));
	cl_assert_equal_sz(2, git_diff_num_deltas(diff_a));
	cl_assert_equal_s(entry_a.path, git_diff_get_delta(diff_a, 0)->old_file.path);
	cl_assert_equal_s(entry_b.path, git_diff_get_delta(diff_a, 1)->old_file.path);

	git_diff_free(diff_a);
	git_diff_free(diff_b);
	git_index_free(idx_empty);
	git_index_free(idx_a);
	git_index_free(idx_b);
	cl_git_sandbox_cleanup();
}

void test_index_inmemory__can_create_an_inmemory_index(void)
{
	git_index *index;

	cl_git_pass(git_index_new(&index));
	cl_assert_equal_i(0, (int)git_index_entrycount(index));

	git_index_free(index);
}

void test_index_inmemory__cannot_add_bypath_to_an_inmemory_index(void)
{
	git_index *index;

	cl_git_pass(git_index_new_ext(&index, NULL));

	cl_assert_equal_i(GIT_ERROR, git_index_add_bypath(index, "test.txt"));

	git_index_free(index);
}
