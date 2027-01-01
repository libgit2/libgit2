#include "clar_libgit2.h"
#include "git2/sys/repository.h"
#include "git2/sys/alloc.h"

#include "apply.h"
#include "patch.h"
#include "patch_parse.h"
#include "str.h"

/*
 * A binary patch declares in its header how large the inflated payload is.
 * Applying one used to inflate whatever the stream contained and only compare
 * the size afterwards, so an inconsistent patch could grow without bound.
 */
#define OLD_SIZE   2048
#define BIG_SIZE   (32u * 1024u * 1024u)
#define SMALL_MAX  4096

static git_repository *repo;
static size_t saved_max_object_size;

/*
 * Record the largest single allocation libgit2 asks for while the patch is
 * being applied: that is the size of the buffer the inflated payload needs.
 */
static size_t largest_alloc;

static void *tracking_malloc(size_t size, const char *file, int line)
{
	GIT_UNUSED(file);
	GIT_UNUSED(line);

	if (size > largest_alloc)
		largest_alloc = size;

	return malloc(size);
}

static void *tracking_realloc(void *ptr, size_t size, const char *file, int line)
{
	GIT_UNUSED(file);
	GIT_UNUSED(line);

	if (size > largest_alloc)
		largest_alloc = size;

	return realloc(ptr, size);
}

static void tracking_free(void *ptr)
{
	free(ptr);
}

static git_allocator tracking_allocator;

void test_apply_binarylimits__initialize(void)
{
	repo = cl_git_sandbox_init("empty_standard_repo");
	cl_git_pass(git_libgit2_opts(GIT_OPT_GET_PACK_MAX_OBJECT_SIZE,
		&saved_max_object_size));

	cl_git_pass(git_stdalloc_init_allocator(&tracking_allocator));
	tracking_allocator.gmalloc = tracking_malloc;
	tracking_allocator.grealloc = tracking_realloc;
	tracking_allocator.gfree = tracking_free;
}

void test_apply_binarylimits__cleanup(void)
{
	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_ALLOCATOR, NULL));
	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_PACK_MAX_OBJECT_SIZE,
		saved_max_object_size));
	cl_git_sandbox_cleanup();
}


/*
 * Build a patch whose new side is a single compressed "literal" block of
 * BIG_SIZE bytes: the payload is a few tens of kilobytes of deflate stream
 * that inflates to 32 MB.
 */
static void build_binary_patch(
	git_str *patchbuf,
	char **old_out,
	size_t *old_len_out,
	char **new_out)
{
	git_oid old_oid, new_oid;
	git_blob *old_blob = NULL, *new_blob = NULL;
	git_patch *patch = NULL;
	git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
	char *old = git__malloc(OLD_SIZE);
	char *new = git__malloc(BIG_SIZE);
	size_t i;

	cl_assert(old && new);

	for (i = 0; i < OLD_SIZE; i++)
		old[i] = (char)((i * 31 + 7) & 0xff);
	old[0] = '\0';

	for (i = 0; i < BIG_SIZE; i++)
		new[i] = (char)('a' + (i % 26));
	new[0] = '\0';

	cl_git_pass(git_blob_create_from_buffer(&old_oid, repo, old, OLD_SIZE));
	cl_git_pass(git_blob_create_from_buffer(&new_oid, repo, new, BIG_SIZE));
	cl_git_pass(git_blob_lookup(&old_blob, repo, &old_oid));
	cl_git_pass(git_blob_lookup(&new_blob, repo, &new_oid));

	opts.flags = GIT_DIFF_SHOW_BINARY | GIT_DIFF_FORCE_BINARY;

	cl_git_pass(git_patch_from_blobs(&patch, old_blob, "bin.dat",
		new_blob, "bin.dat", &opts));

	{
		git_buf buf = GIT_BUF_INIT;

		cl_git_pass(git_patch_to_buf(&buf, patch));
		cl_git_pass(git_str_put(patchbuf, buf.ptr, buf.size));
		git_buf_dispose(&buf);
	}

	git_patch_free(patch);
	git_blob_free(old_blob);
	git_blob_free(new_blob);

	*old_out = old;
	*old_len_out = OLD_SIZE;
	*new_out = new;
}

/* Rewrite the size in the first "literal N" / "delta N" header line. */
static void set_declared_size(git_str *patchbuf, const char *keyword, size_t size)
{
	char *start = strstr(patchbuf->ptr, keyword);
	char header[64], *end;
	size_t old_len;

	cl_assert_(start != NULL, "patch has no declared size");
	end = strchr(start, '\n');
	cl_assert_(end != NULL, "unterminated declared size");

	p_snprintf(header, sizeof(header), "%s %" PRIuZ, keyword, size);
	old_len = (size_t)(end - start);

	cl_git_pass(git_str_splice(patchbuf, (size_t)(start - patchbuf->ptr),
		old_len, header, strlen(header)));
}

static int apply_patch_text(
	git_str *out,
	const git_str *patchbuf,
	const char *source,
	size_t source_len)
{
	git_patch *patch = NULL;
	char *filename = NULL;
	unsigned int mode = 0;
	int error;

	cl_git_pass(git_patch_from_buffer(&patch, patchbuf->ptr, patchbuf->size, NULL));

	error = git_apply__patch(out, &filename, &mode, source, source_len, patch, NULL);

	git__free(filename);
	git_patch_free(patch);

	return error;
}

void test_apply_binarylimits__inflated_payload_is_capped(void)
{
	git_str patchbuf = GIT_STR_INIT;
	git_str result = GIT_STR_INIT;
	char *old, *new;
	size_t old_len;
	int error;

	build_binary_patch(&patchbuf, &old, &old_len, &new);

	/* the header promises 1 KB, the stream would produce 32 MB */
	set_declared_size(&patchbuf, "literal", 1024);

	largest_alloc = 0;
	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_ALLOCATOR, &tracking_allocator));
	error = apply_patch_text(&result, &patchbuf, old, old_len);
	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_ALLOCATOR, NULL));

	cl_assert_equal_i(GIT_EAPPLYFAIL, error);
	cl_assert_equal_sz(0, result.size);

	/*
	 * Inflating stops one byte past the declared size, so no single
	 * allocation for the payload may reach the size of the stream.
	 */
	cl_assert_(largest_alloc < 1024 * 1024,
		"the inflated payload was allocated in full");

	git_str_dispose(&result);
	git_str_dispose(&patchbuf);
	git__free(old);
	git__free(new);
}

void test_apply_binarylimits__declared_size_above_maximum_is_rejected(void)
{
	git_str patchbuf = GIT_STR_INIT;
	git_str result = GIT_STR_INIT;
	char *old, *new;
	size_t old_len;
	const char *message;
	int error;

	cl_git_pass(git_libgit2_opts(GIT_OPT_SET_PACK_MAX_OBJECT_SIZE,
		(size_t)SMALL_MAX));

	build_binary_patch(&patchbuf, &old, &old_len, &new);

	error = apply_patch_text(&result, &patchbuf, old, old_len);

	cl_assert_equal_i(GIT_EAPPLYFAIL, error);
	cl_assert_equal_sz(0, result.size);
	message = git_error_last() ? git_error_last()->message : "";
	cl_assert_equal_s("binary delta is larger than the maximum object size",
		message);

	git_str_dispose(&result);
	git_str_dispose(&patchbuf);
	git__free(old);
	git__free(new);
}
