#include "clar_libgit2.h"
#include "alloc.h"
#include "pack.h"

/*
 * Counts the allocations that are still in use, and makes them fail
 * after a given number of them: only the next one, or all that follow.
 */
static git_allocator original_allocator;
static size_t in_use;
static size_t remaining;
static bool limited, keep_failing, failed;

static bool should_fail(void)
{
	if (!limited)
		return false;

	if (remaining) {
		remaining--;
		return false;
	}

	limited = keep_failing;
	failed = true;
	return true;
}

static void *counting_malloc(size_t n, const char *file, int line)
{
	void *ptr;

	if (should_fail())
		return NULL;

	if ((ptr = original_allocator.gmalloc(n, file, line)) != NULL)
		in_use++;

	return ptr;
}

static void *counting_realloc(void *old, size_t n, const char *file, int line)
{
	void *ptr;

	if (should_fail())
		return NULL;

	ptr = original_allocator.grealloc(old, n, file, line);

	if (!old && ptr)
		in_use++;

	return ptr;
}

static void counting_free(void *ptr)
{
	if (ptr)
		in_use--;

	original_allocator.gfree(ptr);
}

void test_pack_unpack__initialize(void)
{
	git_allocator counting = { counting_malloc, counting_realloc, counting_free };

	original_allocator = git__allocator;
	in_use = 0;
	limited = false;

	cl_git_pass(git_allocator_setup(&counting));
}

void test_pack_unpack__cleanup(void)
{
	cl_git_pass(git_allocator_setup(&original_allocator));
}

/*
 * Unpack an object at the end of a long delta chain. Returns whether
 * there were enough allocations.
 */
static bool unpack_with_allocations(size_t count, bool persistent)
{
	const char *idx = cl_fixture("testrepo.git/objects/pack/"
		"pack-a81e489679b7d3418f9ab594bda8ceb37dd4c695.idx");
	struct git_pack_file *pack;
	struct git_pack_entry entry;
	git_rawobj obj = { NULL };
	git_oid id;

	cl_git_pass(git_oid_from_string(&id,
		"f6b73d281810e3ecb7e984ab7c951ba52b72c10c", GIT_OID_SHA1));
	cl_git_pass(git_packfile_alloc(&pack, idx, GIT_OID_SHA1));
	cl_git_pass(git_pack_entry_find(&entry, pack, &id, GIT_OID_SHA1_HEXSIZE));

	remaining = count;
	keep_failing = persistent;
	failed = false;
	limited = true;

	if (git_packfile_unpack(&obj, pack, &entry.offset) == 0)
		git__free(obj.data);

	limited = false;

	git_packfile_free(pack, false);
	return !failed;
}

static void assert_no_leaks(bool persistent)
{
	size_t count, before;

	/* The first failure can allocate memory that the library keeps */
	unpack_with_allocations(0, persistent);
	before = in_use;

	for (count = 0; !unpack_with_allocations(count, persistent); count++)
		cl_assert_equal_sz(before, in_use);

	cl_assert(count > 0);
}

void test_pack_unpack__one_failed_allocation_does_not_leak(void)
{
	assert_no_leaks(false);
}

void test_pack_unpack__running_out_of_memory_does_not_leak(void)
{
	assert_no_leaks(true);
}
