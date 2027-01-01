#include "clar_libgit2.h"
#include <git2.h>
#include "packfile_parser.h"

static git_repository *repo;
static git_str packfile_path = GIT_STR_INIT;

/*
 * The packfile in testrepo, amusingly, does not have the name produced
 * by (modern) `git index-pack`.
 */
#define PACKFILE_NAME "a81e489679b7d3418f9ab594bda8ceb37dd4c695"
#define EXPECTED_HASH "cdd21f629208e17df859e487d2117c0a3939fa10"

void test_pack_parser__initialize(void)
{
	repo = cl_git_sandbox_init("testrepo");
	git_str_joinpath(&packfile_path, clar_sandbox_path(), "testrepo/.git/objects/pack/pack-" PACKFILE_NAME ".pack");
}

void test_pack_parser__cleanup(void)
{
	git_str_dispose(&packfile_path);
	cl_git_sandbox_cleanup();
}

static void index_file(size_t bufsize)
{
	git_indexer *idx;
	char *buf;
	ssize_t ret;
	int fd;

	cl_assert((buf = git__malloc(bufsize)));

	cl_git_pass(git_indexer_new(&idx, ".", NULL));

	cl_assert((fd = p_open(packfile_path.ptr, O_RDONLY)) >= 0);

	while ((ret = p_read(fd, buf, bufsize)) > 0) {
		cl_git_pass(git_indexer_append(idx, buf, (size_t)ret, NULL));
	}

	p_close(fd);

	cl_git_pass(git_indexer_commit(idx, NULL));
	cl_assert_equal_s(EXPECTED_HASH, git_indexer_name(idx));

	git_indexer_free(idx);
	git__free(buf);
}

void test_pack_parser__indexer_single_byte(void)
{
	index_file(1);
}

void test_pack_parser__indexer_reasonable_bufsize(void)
{
	index_file(1024);
}

void test_pack_parser__indexer_entire_file(void)
{
	uint64_t filesize;
	int fd;

	cl_assert((fd = p_open(packfile_path.ptr, O_RDONLY)) >= 0);
	cl_git_pass(git_futils_filesize(&filesize, fd));
	p_close(fd);

	index_file((size_t)filesize * 2);
}

/* Compare the entry data to what's in the packfile. */
struct entry_data {
	git_str packfile;
	git_object_size_t position;
	git_object_size_t header_size;
	git_object_size_t len;
	size_t entries;
};

static int entry_object_start(git_object_size_t position, uint16_t header_size,
	git_object_t type, git_object_size_t size, void *payload)
{
	struct entry_data *data = payload;

	GIT_UNUSED(type);
	GIT_UNUSED(size);

	data->position = position;
	data->header_size = header_size;
	data->len = 0;
	return 0;
}

static int entry_delta_start(git_object_size_t position, git_object_t type,
	uint16_t header_size, git_object_size_t size, git_oid *delta_ref,
	git_object_size_t delta_offset, void *payload)
{
	GIT_UNUSED(delta_ref);
	GIT_UNUSED(delta_offset);

	return entry_object_start(position, header_size, type, size, payload);
}

static int entry_data(const void *raw, size_t len, void *payload)
{
	struct entry_data *data = payload;
	git_object_size_t position = data->position + data->header_size + data->len;

	cl_assert(len > 0 && position + len <= data->packfile.size);
	cl_assert_equal_i(0, memcmp(data->packfile.ptr + position, raw, len));

	data->len += len;
	return 0;
}

static int entry_delta_complete(git_object_size_t compressed_size,
	uint32_t crc, void *payload)
{
	struct entry_data *data = payload;

	GIT_UNUSED(crc);

	cl_assert(compressed_size == data->header_size + data->len);
	data->entries++;
	return 0;
}

static int entry_object_complete(git_object_size_t compressed_size,
	uint32_t crc, git_oid *id, void *payload)
{
	GIT_UNUSED(id);

	return entry_delta_complete(compressed_size, crc, payload);
}

static void assert_entry_data(size_t chunk_len)
{
	git_packfile_parser_options opts = {0};
	git_packfile_parser *parser;
	struct entry_data data = { GIT_STR_INIT };
	size_t position, len;

	cl_git_pass(git_futils_readbuffer(&data.packfile, packfile_path.ptr));

	opts.object_start = entry_object_start;
	opts.object_complete = entry_object_complete;
	opts.delta_start = entry_delta_start;
	opts.delta_complete = entry_delta_complete;
	opts.entry_data = entry_data;
	opts.callback_data = &data;

	cl_git_pass(git_packfile_parser_new(&parser, GIT_OID_SHA1, &opts));

	for (position = 0; position < data.packfile.size; position += len) {
		len = min(chunk_len, data.packfile.size - position);
		cl_git_pass(git_packfile_parser_parse(parser,
			data.packfile.ptr + position, len));
	}

	cl_assert(git_packfile_parser_complete(parser));
	cl_assert_equal_sz(1628, data.entries);

	git_packfile_parser_free(parser);
	git_str_dispose(&data.packfile);
}

void test_pack_parser__entry_data(void)
{
	assert_entry_data(1);
	assert_entry_data(1021);
	assert_entry_data(SIZE_MAX);
}
