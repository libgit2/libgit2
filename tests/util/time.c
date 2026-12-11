#include "clar_libgit2.h"
#include "util.h"

#ifdef GIT_THREADS
static void *read_clock(void *payload)
{
	uint64_t *result = payload;

	*result = git_time_monotonic();
	return NULL;
}
#endif

void test_time__concurrent_reads(void)
{
#ifdef GIT_THREADS
	git_thread thread;
	uint64_t worker, caller, end;

	cl_assert_equal_i(0, git_thread_create(&thread, read_clock, &worker));
	caller = git_time_monotonic();
	cl_assert_equal_i(0, git_thread_join(&thread, NULL));

	end = git_time_monotonic();
	cl_assert(worker <= end);
	cl_assert(caller <= end);
#else
	cl_skip();
#endif
}
