#include "clar_libgit2.h"
#include "posix.h"
#include "hash.h"

#define INDEX_FILE "corrupt-index"

static void put_be32(unsigned char *out, uint32_t value)
{
	out[0] = (unsigned char)((value >> 24) & 0xff);
	out[1] = (unsigned char)((value >> 16) & 0xff);
	out[2] = (unsigned char)((value >> 8) & 0xff);
	out[3] = (unsigned char)(value & 0xff);
}

static void index_begin(git_str *out, uint32_t entry_count)
{
	unsigned char header[12];

	memcpy(header, "DIRC", 4);
	put_be32(header + 4, 2);
	put_be32(header + 8, entry_count);

	cl_git_pass(git_str_put(out, (const char *)header, sizeof(header)));
}

static void index_append_entry(git_str *out, const char *path)
{
	unsigned char entry[256];
	size_t path_len = strlen(path), entry_size;

	entry_size = (62 + path_len + 8) & ~(size_t)7;
	memset(entry, 0, sizeof(entry));

	put_be32(entry + 24, GIT_FILEMODE_BLOB);
	memset(entry + 40, 0x11, GIT_OID_SHA1_SIZE);
	entry[60] = (unsigned char)((path_len >> 8) & 0xff);
	entry[61] = (unsigned char)(path_len & 0xff);
	memcpy(entry + 62, path, path_len);

	cl_git_pass(git_str_put(out, (const char *)entry, entry_size));
}

static void index_write(git_str *out)
{
	unsigned char checksum[GIT_HASH_MAX_SIZE];

	cl_git_pass(git_hash_buf(checksum, out->ptr, out->size, GIT_HASH_ALGORITHM_SHA1));
	cl_git_pass(git_str_put(out, (const char *)checksum, GIT_OID_SHA1_SIZE));

	cl_git_write2file(INDEX_FILE, out->ptr, out->size,
		O_WRONLY | O_CREAT | O_TRUNC, 0644);
}

static void expect_rejected_entry_count(void)
{
	git_index *index = NULL;

	cl_git_fail(git_index_open_ext(&index, INDEX_FILE, NULL));
	cl_assert(index == NULL);
	cl_assert_equal_s(
		"invalid data in index - entry count exceeds index size",
		git_error_last()->message);
}

static void expect_valid_index(size_t expected_entries, const char *path)
{
	git_index *index = NULL;

	cl_git_pass(git_index_open_ext(&index, INDEX_FILE, NULL));
	cl_assert_equal_sz(expected_entries, git_index_entrycount(index));

	if (path)
		cl_assert(git_index_get_bypath(index, path, GIT_INDEX_STAGE_NORMAL) != NULL);

	git_index_free(index);
}

void test_index_corrupt__cleanup(void)
{
	p_unlink(INDEX_FILE);
}

/* An entry count that cannot possibly fit into the buffer must be rejected
 * before the entry map is sized for it. */
void test_index_corrupt__rejects_entry_count_larger_than_buffer(void)
{
	git_str index = GIT_STR_INIT;
	uint32_t counts[] = { 0x2e000000u, 0x7fffffffu, 0xffffffffu };
	size_t i;

	for (i = 0; i < ARRAY_SIZE(counts); i++) {
		git_str_clear(&index);
		index_begin(&index, counts[i]);
		index_write(&index);
		expect_rejected_entry_count();
	}

	/* A header that claims more entries than the data holds is rejected the
	 * same way, whether the count is merely short of the buffer or far past
	 * it: the bytes on disk bound the count either way. */
	git_str_clear(&index);
	index_begin(&index, 3);
	index_append_entry(&index, "a");
	index_append_entry(&index, "b");
	index_write(&index);
	expect_rejected_entry_count();

	git_str_dispose(&index);
}

/* The bound must not reject entry counts that do fit into the buffer. */
void test_index_corrupt__accepts_entry_count_within_buffer(void)
{
	git_str index = GIT_STR_INIT;

	index_begin(&index, 2);
	index_append_entry(&index, "a");
	index_append_entry(&index, "b");
	index_write(&index);
	expect_valid_index(2, "b");

	git_str_dispose(&index);
}
