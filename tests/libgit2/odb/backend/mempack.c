#include "clar_libgit2.h"
#include "repository.h"
#include "odb.h"
#include "backend_helpers.h"
#include "git2/sys/mempack.h"

static git_odb *_odb;
static git_oid _oid;
static git_odb_object *_obj;
static git_repository *_repo;
static git_odb_backend *_backend;

void test_odb_backend_mempack__initialize(void)
{
	cl_git_pass(git_mempack_new(&_backend));
	cl_git_pass(git_odb_new(&_odb));
	cl_git_pass(git_odb_add_backend(_odb, _backend, 10));
	cl_git_pass(git_repository_wrap_odb(&_repo, _odb));
}

void test_odb_backend_mempack__cleanup(void)
{
	git_odb_object_free(_obj);
	git_odb_free(_odb);
	git_repository_free(_repo);
}

void test_odb_backend_mempack__write_succeeds(void)
{
	const char *data = "data";
	cl_git_pass(git_odb_write(&_oid, _odb, data, strlen(data) + 1, GIT_OBJECT_BLOB));
	cl_git_pass(git_odb_read(&_obj, _odb, &_oid));
}

void test_odb_backend_mempack__read_of_missing_object_fails(void)
{
	cl_git_pass(git_oid_from_string(&_oid, "f6ea0495187600e7b2288c8ac19c5886383a4633", GIT_OID_SHA1));
	cl_git_fail_with(GIT_ENOTFOUND, git_odb_read(&_obj, _odb, &_oid));
}

void test_odb_backend_mempack__exists_of_missing_object_fails(void)
{
	cl_git_pass(git_oid_from_string(&_oid, "f6ea0495187600e7b2288c8ac19c5886383a4633", GIT_OID_SHA1));
	cl_assert(git_odb_exists(_odb, &_oid) == 0);
}

void test_odb_backend_mempack__exists_with_existing_objects_succeeds(void)
{
	const char *data = "data";
	cl_git_pass(git_odb_write(&_oid, _odb, data, strlen(data) + 1, GIT_OBJECT_BLOB));
	cl_assert(git_odb_exists(_odb, &_oid) == 1);
}

void test_odb_backend_mempack__blob_create_from_buffer_succeeds(void)
{
	const char *data = "data";

	cl_git_pass(git_blob_create_from_buffer(&_oid, _repo, data, strlen(data) + 1));
	cl_assert(git_odb_exists(_odb, &_oid) == 1);
}

void test_odb_backend_mempack__empty_object_count_succeeds(void)
{
	size_t count;
	cl_git_pass(git_mempack_object_count(&count, _backend));
	cl_assert_equal_sz(0, count);
}

void test_odb_backend_mempack__object_count_succeeds(void)
{
	const char *data = "data";
	size_t count;
	cl_git_pass(git_odb_write(&_oid, _odb, data, strlen(data) + 1, GIT_OBJECT_BLOB));
	cl_git_pass(git_mempack_object_count(&count, _backend));
	cl_assert_equal_sz(1, count);
}

void test_odb_backend_mempack__object_count_fails(void)
{
	size_t count;
	cl_git_fail_with(-1, git_mempack_object_count(&count, 0));
}

static git_allocator orig_allocator;
static size_t fail_alloc_at;
static size_t alloc_calls;
static size_t live_allocs;

static void *fail_nth_malloc(size_t n, const char *file, int line)
{
	void *ptr;

	alloc_calls++;
	if (alloc_calls == fail_alloc_at)
		return NULL;

	ptr = orig_allocator.gmalloc(n, file, line);
	if (ptr)
		live_allocs++;
	return ptr;
}

static void *fail_nth_realloc(void *ptr, size_t size, const char *file, int line)
{
	void *new_ptr;

	alloc_calls++;
	if (alloc_calls == fail_alloc_at)
		return NULL;

	new_ptr = orig_allocator.grealloc(ptr, size, file, line);
	if (new_ptr && !ptr)
		live_allocs++;
	return new_ptr;
}

static void fail_nth_free(void *ptr)
{
	if (ptr)
		live_allocs--;
	orig_allocator.gfree(ptr);
}

void test_odb_backend_mempack__write_oom_no_leak(void)
{
	const char *data = "data";
	git_allocator custom = {
		fail_nth_malloc,
		fail_nth_realloc,
		fail_nth_free
	};
	git_oid oid;
	size_t i;
	int error;

	cl_git_pass(git_oid_from_string(&oid, "f6ea0495187600e7b2288c8ac19c5886383a4633", GIT_OID_SHA1));

	orig_allocator = git__allocator;

	for (i = 1; i <= 3; i++) {
		git_odb_backend *backend = NULL;

		cl_git_pass(git_mempack_new(&backend));

		fail_alloc_at = i;
		alloc_calls = 0;
		live_allocs = 0;
		git__allocator = custom;

		error = backend->write(backend, &oid, data, strlen(data) + 1, GIT_OBJECT_BLOB);

		git__allocator = orig_allocator;

		backend->free(backend);

		cl_git_fail(error);
		cl_assert_equal_sz(0, live_allocs);
	}
}
