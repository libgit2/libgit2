#include "clar_libgit2.h"
#include "clar_libgit2_alloc.h"
#include "alloc.h"

void test_alloc__cleanup(void)
{
	cl_alloc_reset();
}

void test_alloc__oom(void)
{
	void *ptr = NULL;

	cl_alloc_limit(0);

	cl_assert(git__malloc(1) == NULL);
	cl_assert(git__calloc(1, 1) == NULL);
	cl_assert(git__realloc(ptr, 1) == NULL);
	cl_assert(git__strdup("test") == NULL);
	cl_assert(git__strndup("test", 4) == NULL);
}

void test_alloc__single_byte_is_exhausted(void)
{
	void *ptr;

	cl_alloc_limit(1);

	cl_assert(ptr = git__malloc(1));
	cl_assert(git__malloc(1) == NULL);
	git__free(ptr);
}

void test_alloc__free_replenishes_byte(void)
{
	void *ptr;

	cl_alloc_limit(1);

	cl_assert(ptr = git__malloc(1));
	cl_assert(git__malloc(1) == NULL);
	git__free(ptr);
	cl_assert(ptr = git__malloc(1));
	git__free(ptr);
}

void test_alloc__realloc(void)
{
	char *ptr = NULL;

	cl_alloc_limit(3);

	cl_assert(ptr = git__realloc(ptr, 1));
	*ptr = 'x';

	cl_assert(ptr = git__realloc(ptr, 1));
	cl_assert_equal_i(*ptr, 'x');

	cl_assert(ptr = git__realloc(ptr, 2));
	cl_assert_equal_i(*ptr, 'x');

	cl_assert(git__realloc(ptr, 2) == NULL);

	cl_assert(ptr = git__realloc(ptr, 1));
	cl_assert_equal_i(*ptr, 'x');

	git__free(ptr);
}

void test_alloc__fail_at_untagged(void)
{
	void *pre = git__malloc(16);
	void *p0, *p1;

	cl_assert(pre != NULL);

	cl_alloc_fail_at(0);
	cl_assert(git__malloc(8) == NULL);
	cl_assert(git__realloc(NULL, 8) == NULL);
	git__free(pre);

	cl_alloc_fail_at(2);
	p0 = git__malloc(8);
	p1 = git__calloc(1, 8);
	cl_assert(p0 != NULL);
	cl_assert(p1 != NULL);
	cl_assert(git__malloc(8) == NULL);
	cl_assert(git__realloc(p0, 32) == NULL);
	git__free(p0);
	git__free(p1);

	cl_alloc_reset();
	p0 = git__malloc(8);
	cl_assert(p0 != NULL);
	git__free(p0);
}
