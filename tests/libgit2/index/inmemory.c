#include "clar_libgit2.h"
#include "index.h"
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
