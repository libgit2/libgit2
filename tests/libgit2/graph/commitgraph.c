#include "clar_libgit2.h"

#include <git2.h>
#include <git2/sys/commit_graph.h>

#include "commit_graph.h"
#include "futils.h"

void test_graph_commitgraph__cleanup(void)
{
	cl_git_sandbox_cleanup();
}

void test_graph_commitgraph__parse(void)
{
	git_repository *repo;
	struct git_commit_graph_file *file;
	struct git_commit_graph_entry e, parent;
	git_oid id;
	git_str commit_graph_path = GIT_STR_INIT;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo.git")));
	cl_git_pass(git_str_joinpath(&commit_graph_path, git_repository_path(repo), "objects/info/commit-graph"));
	cl_git_pass(git_commit_graph_file_open(&file, git_str_cstr(&commit_graph_path), GIT_OID_SHA1));
	cl_assert_equal_i(git_commit_graph_file_needs_refresh(file, git_str_cstr(&commit_graph_path)), 0);

	cl_git_pass(git_oid_from_string(&id, "5001298e0c09ad9c34e4249bc5801c75e9754fa5", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_find(&e, file, &id, GIT_OID_SHA1_HEXSIZE));
	cl_assert_equal_oid(&e.sha1, &id);
	cl_git_pass(git_oid_from_string(&id, "418382dff1ffb8bdfba833f4d8bbcde58b1e7f47", GIT_OID_SHA1));
	cl_assert_equal_oid(&e.tree_oid, &id);
	cl_assert_equal_i(e.generation, 1);
	cl_assert_equal_i(e.commit_time, UINT64_C(1273610423));
	cl_assert_equal_i(e.parent_count, 0);

	cl_git_pass(git_oid_from_string(&id, "be3563ae3f795b2b4353bcce3a527ad0a4f7f644", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_find(&e, file, &id, GIT_OID_SHA1_HEXSIZE));
	cl_assert_equal_oid(&e.sha1, &id);
	cl_assert_equal_i(e.generation, 5);
	cl_assert_equal_i(e.commit_time, UINT64_C(1274813907));
	cl_assert_equal_i(e.parent_count, 2);

	cl_git_pass(git_oid_from_string(&id, "9fd738e8f7967c078dceed8190330fc8648ee56a", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_parent(&parent, file, &e, 0));
	cl_assert_equal_oid(&parent.sha1, &id);
	cl_assert_equal_i(parent.generation, 4);

	cl_git_pass(git_oid_from_string(&id, "c47800c7266a2be04c571c04d5a6614691ea99bd", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_parent(&parent, file, &e, 1));
	cl_assert_equal_oid(&parent.sha1, &id);
	cl_assert_equal_i(parent.generation, 3);

	git_commit_graph_file_free(file);
	git_repository_free(repo);
	git_str_dispose(&commit_graph_path);
}

void test_graph_commitgraph__parse_octopus_merge(void)
{
	git_repository *repo;
	struct git_commit_graph_file *file;
	struct git_commit_graph_entry e, parent;
	git_oid id;
	git_str commit_graph_path = GIT_STR_INIT;

	cl_git_pass(git_repository_open(&repo, cl_fixture("merge-recursive/.gitted")));
	cl_git_pass(git_str_joinpath(&commit_graph_path, git_repository_path(repo), "objects/info/commit-graph"));
	cl_git_pass(git_commit_graph_file_open(&file, git_str_cstr(&commit_graph_path), GIT_OID_SHA1));

	cl_git_pass(git_oid_from_string(&id, "d71c24b3b113fd1d1909998c5bfe33b86a65ee03", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_find(&e, file, &id, GIT_OID_SHA1_HEXSIZE));
	cl_assert_equal_oid(&e.sha1, &id);
	cl_git_pass(git_oid_from_string(&id, "348f16ffaeb73f319a75cec5b16a0a47d2d5e27c", GIT_OID_SHA1));
	cl_assert_equal_oid(&e.tree_oid, &id);
	cl_assert_equal_i(e.generation, 7);
	cl_assert_equal_i(e.commit_time, UINT64_C(1447083009));
	cl_assert_equal_i(e.parent_count, 3);

	cl_git_pass(git_oid_from_string(&id, "ad2ace9e15f66b3d1138922e6ffdc3ea3f967fa6", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_parent(&parent, file, &e, 0));
	cl_assert_equal_oid(&parent.sha1, &id);
	cl_assert_equal_i(parent.generation, 6);

	cl_git_pass(git_oid_from_string(&id, "483065df53c0f4a02cdc6b2910b05d388fc17ffb", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_parent(&parent, file, &e, 1));
	cl_assert_equal_oid(&parent.sha1, &id);
	cl_assert_equal_i(parent.generation, 2);

	cl_git_pass(git_oid_from_string(&id, "815b5a1c80ca749d705c7aa0cb294a00cbedd340", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_parent(&parent, file, &e, 2));
	cl_assert_equal_oid(&parent.sha1, &id);
	cl_assert_equal_i(parent.generation, 6);

	git_commit_graph_file_free(file);
	git_repository_free(repo);
	git_str_dispose(&commit_graph_path);
}

void test_graph_commitgraph__parse_unaligned(void)
{
	git_commit_graph_file file = {{0}};
	struct git_commit_graph_entry e, parent;
	git_oid id;
	git_str contents = GIT_STR_INIT;
	unsigned char *buf;

	/*
	 * The reader makes no assumption about the alignment of the file
	 * data, so parse a copy of it that starts at an odd address.
	 */
	cl_git_pass(git_futils_readbuffer(&contents,
		cl_fixture("merge-recursive/.gitted/objects/info/commit-graph")));
	buf = git__malloc(contents.size + 1);
	cl_assert(buf);
	memcpy(buf + 1, contents.ptr, contents.size);

	file.oid_type = GIT_OID_SHA1;
	cl_git_pass(git_commit_graph_file_parse(&file, buf + 1, contents.size));

	cl_git_pass(git_oid_from_string(&id, "d71c24b3b113fd1d1909998c5bfe33b86a65ee03", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_find(&e, &file, &id, GIT_OID_SHA1_HEXSIZE));
	cl_assert_equal_oid(&e.sha1, &id);
	cl_git_pass(git_oid_from_string(&id, "348f16ffaeb73f319a75cec5b16a0a47d2d5e27c", GIT_OID_SHA1));
	cl_assert_equal_oid(&e.tree_oid, &id);
	cl_assert_equal_i(e.generation, 7);
	cl_assert_equal_i(e.commit_time, UINT64_C(1447083009));
	cl_assert_equal_i(e.parent_count, 3);

	cl_git_pass(git_oid_from_string(&id, "ad2ace9e15f66b3d1138922e6ffdc3ea3f967fa6", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_parent(&parent, &file, &e, 0));
	cl_assert_equal_oid(&parent.sha1, &id);
	cl_assert_equal_i(parent.generation, 6);

	cl_git_pass(git_oid_from_string(&id, "483065df53c0f4a02cdc6b2910b05d388fc17ffb", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_parent(&parent, &file, &e, 1));
	cl_assert_equal_oid(&parent.sha1, &id);
	cl_assert_equal_i(parent.generation, 2);

	cl_git_pass(git_oid_from_string(&id, "815b5a1c80ca749d705c7aa0cb294a00cbedd340", GIT_OID_SHA1));
	cl_git_pass(git_commit_graph_entry_parent(&parent, &file, &e, 2));
	cl_assert_equal_oid(&parent.sha1, &id);
	cl_assert_equal_i(parent.generation, 6);

	git_commit_graph_file_close(&file);
	git__free(buf);
	git_str_dispose(&contents);
}

void test_graph_commitgraph__writer(void)
{
	git_repository *repo;
	git_commit_graph_writer *w = NULL;
	git_revwalk *walk;
	git_commit_graph_writer_options opts = GIT_COMMIT_GRAPH_WRITER_OPTIONS_INIT;
	git_buf cgraph = GIT_BUF_INIT;
	git_str expected_cgraph = GIT_STR_INIT, path = GIT_STR_INIT;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo.git")));

	cl_git_pass(git_str_joinpath(&path, git_repository_path(repo), "objects/info"));

	opts.oid_type = GIT_OID_SHA1;

	cl_git_pass(git_commit_graph_writer_new(&w, git_str_cstr(&path), &opts));

	/* This is equivalent to `git commit-graph write --reachable`. */
	cl_git_pass(git_revwalk_new(&walk, repo));
	cl_git_pass(git_revwalk_push_glob(walk, "refs/*"));
	cl_git_pass(git_commit_graph_writer_add_revwalk(w, walk));
	git_revwalk_free(walk);

	cl_git_pass(git_commit_graph_writer_dump(&cgraph, w));

	cl_git_pass(git_str_joinpath(&path, git_repository_path(repo), "objects/info/commit-graph"));
	cl_git_pass(git_futils_readbuffer(&expected_cgraph, git_str_cstr(&path)));

	cl_assert_equal_i(cgraph.size, git_str_len(&expected_cgraph));
	cl_assert_equal_i(memcmp(cgraph.ptr, git_str_cstr(&expected_cgraph), cgraph.size), 0);

	git_buf_dispose(&cgraph);
	git_str_dispose(&expected_cgraph);
	git_str_dispose(&path);
	git_commit_graph_writer_free(w);
	git_repository_free(repo);
}

void test_graph_commitgraph__writer_sha256(void)
{
	git_repository *repo;
	git_commit_graph_writer *w = NULL;
	git_revwalk *walk;
	git_commit_graph_writer_options opts = GIT_COMMIT_GRAPH_WRITER_OPTIONS_INIT;
	git_commit_graph_open_options open_opts = GIT_COMMIT_GRAPH_OPEN_OPTIONS_INIT;
	git_commit_graph *cgraph;
	git_buf dump = GIT_BUF_INIT;

	cl_fixture_sandbox("testrepo_256.git");
	cl_git_pass(git_repository_open(&repo, "testrepo_256.git"));
	cl_must_pass(p_mkdir("testrepo_256.git/objects/info", 0777));

	opts.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_commit_graph_writer_new(&w, "testrepo_256.git/objects/info", &opts));

	cl_git_pass(git_revwalk_new(&walk, repo));
	cl_git_pass(git_revwalk_push_glob(walk, "refs/*"));
	cl_git_pass(git_commit_graph_writer_add_revwalk(w, walk));
	git_revwalk_free(walk);

	cl_git_pass(git_commit_graph_writer_dump(&dump, w));
	cl_assert_equal_i(2, (unsigned char)dump.ptr[5]);

	cl_git_pass(git_commit_graph_writer_commit(w));

	open_opts.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_commit_graph_open(&cgraph, "testrepo_256.git/objects", &open_opts));

	git_commit_graph_free(cgraph);
	git_buf_dispose(&dump);
	git_commit_graph_writer_free(w);
	git_repository_free(repo);
	cl_fixture_cleanup("testrepo_256.git");
}

void test_graph_commitgraph__validate(void)
{
	git_repository *repo;
	struct git_commit_graph *cgraph;
	git_str objects_dir = GIT_STR_INIT;

	git_commit_graph_open_options opts = GIT_COMMIT_GRAPH_OPEN_OPTIONS_INIT;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo.git")));
	cl_git_pass(git_str_joinpath(&objects_dir, git_repository_path(repo), "objects"));

	/* git_commit_graph_open() calls git_commit_graph_validate() */
	cl_git_pass(git_commit_graph_open(&cgraph, git_str_cstr(&objects_dir), &opts));

	git_commit_graph_free(cgraph);
	git_str_dispose(&objects_dir);
	git_repository_free(repo);
}

void test_graph_commitgraph__validate_corrupt(void)
{
	git_repository *repo;
	struct git_commit_graph *cgraph;
	int fd = -1;

	git_commit_graph_open_options opts = GIT_COMMIT_GRAPH_OPEN_OPTIONS_INIT;

	cl_fixture_sandbox("testrepo.git");
	cl_git_pass(git_repository_open(&repo, cl_git_sandbox_path(1, "testrepo.git", NULL)));

	/* corrupt commit graph checksum at the end of the file */
	cl_assert((fd = p_open(cl_git_sandbox_path(0, "testrepo.git", "objects", "info", "commit-graph", NULL), O_WRONLY)) > 0);
	cl_assert(p_lseek(fd, -5, SEEK_END) > 0);
	cl_must_pass(p_write(fd, "\0\0", 2));
	cl_must_pass(p_close(fd));

	/* git_commit_graph_open() calls git_commit_graph_validate() */
	cl_git_fail(git_commit_graph_open(&cgraph, cl_git_sandbox_path(1, "testrepo.git", "objects", NULL), &opts));

	git_commit_graph_free(cgraph);
	git_repository_free(repo);

	cl_fixture_cleanup("testrepo.git");
}

static git_repository *sha256_commit_graph_write(git_str *path)
{
	git_repository *repo;
	git_commit_graph_writer *w = NULL;
	git_commit_graph_writer_options opts =
		GIT_COMMIT_GRAPH_WRITER_OPTIONS_INIT;
	git_revwalk *walk;
	git_str info_dir = GIT_STR_INIT;

	repo = cl_git_sandbox_init("testrepo_256.git");

	cl_git_pass(git_str_joinpath(&info_dir,
		git_repository_path(repo), "objects/info"));
	cl_git_pass(git_futils_mkdir_r(info_dir.ptr, 0777));

	opts.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_commit_graph_writer_new(&w, info_dir.ptr, &opts));

	cl_git_pass(git_revwalk_new(&walk, repo));
	cl_git_pass(git_revwalk_push_glob(walk, "refs/*"));
	cl_git_pass(git_commit_graph_writer_add_revwalk(w, walk));
	cl_git_pass(git_commit_graph_writer_commit(w));

	cl_git_pass(git_str_joinpath(path, info_dir.ptr, "commit-graph"));

	git_revwalk_free(walk);
	git_commit_graph_writer_free(w);
	git_str_dispose(&info_dir);

	return repo;
}

static void corrupt_byte(const char *path, off64_t offset)
{
	unsigned char c;
	int fd;

	cl_assert((fd = p_open(path, O_RDWR)) >= 0);
	cl_assert(p_lseek(fd, offset, SEEK_END) >= 0);
	cl_assert_equal_i(1, p_read(fd, &c, 1));
	c = (unsigned char)~c;
	cl_assert(p_lseek(fd, offset, SEEK_END) >= 0);
	cl_must_pass(p_write(fd, &c, 1));
	cl_must_pass(p_close(fd));
}

void test_graph_commitgraph__sha256_roundtrip(void)
{
	git_repository *repo;
	git_commit_graph_file *file;
	git_commit_graph *cgraph;
	git_commit_graph_open_options opts =
		GIT_COMMIT_GRAPH_OPEN_OPTIONS_INIT;
	git_commit_graph_entry e;
	git_str path = GIT_STR_INIT, objects_dir = GIT_STR_INIT,
		contents = GIT_STR_INIT;
	git_oid id;

	repo = sha256_commit_graph_write(&path);
	cl_git_pass(git_futils_readbuffer(&contents, path.ptr));
	cl_assert(contents.size > GIT_OID_SHA256_SIZE);

	cl_git_pass(git_commit_graph_file_open(&file, path.ptr,
		GIT_OID_SHA256));
	cl_assert(sizeof(file->checksum) >= GIT_OID_SHA256_SIZE);
	cl_assert_equal_i(0, memcmp(file->checksum,
		contents.ptr + contents.size - GIT_OID_SHA256_SIZE,
		GIT_OID_SHA256_SIZE));
	cl_assert_equal_i(0,
		git_commit_graph_file_needs_refresh(file, path.ptr));

	cl_git_pass(git_oid_from_string(&id,
		"decaff3051968d1f3a2defd3d4a80ced03101555e1fd8913b3544026c0717d4f",
		GIT_OID_SHA256));
	cl_git_pass(git_commit_graph_entry_find(&e, file, &id,
		GIT_OID_SHA256_HEXSIZE));
	cl_assert_equal_oid(&e.sha1, &id);

	opts.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_str_joinpath(&objects_dir,
		git_repository_path(repo), "objects"));
	cl_git_pass(git_commit_graph_open(&cgraph, objects_dir.ptr, &opts));
	git_commit_graph_free(cgraph);

	/* the end of the trailer is beyond the size of a SHA1 checksum */
	corrupt_byte(path.ptr, -5);
	cl_assert_equal_i(1,
		git_commit_graph_file_needs_refresh(file, path.ptr));

	git_commit_graph_file_free(file);
	git_str_dispose(&contents);
	git_str_dispose(&objects_dir);
	git_str_dispose(&path);
}

static void assert_sha256_validate_fails(off64_t offset)
{
	git_repository *repo;
	git_commit_graph *cgraph = NULL;
	git_commit_graph_open_options opts =
		GIT_COMMIT_GRAPH_OPEN_OPTIONS_INIT;
	git_str path = GIT_STR_INIT, objects_dir = GIT_STR_INIT;

	repo = sha256_commit_graph_write(&path);
	corrupt_byte(path.ptr, offset);

	opts.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_str_joinpath(&objects_dir,
		git_repository_path(repo), "objects"));
	cl_git_fail(git_commit_graph_open(&cgraph, objects_dir.ptr, &opts));
	cl_assert(strstr(git_error_last()->message,
		"signature mismatch") != NULL);

	git_commit_graph_free(cgraph);
	git_str_dispose(&objects_dir);
	git_str_dispose(&path);
	cl_git_sandbox_cleanup();
}

void test_graph_commitgraph__sha256_validate_corrupt(void)
{
	/* the end of the trailer, beyond the size of a SHA1 checksum */
	assert_sha256_validate_fails(-5);

	/* the start of the trailer */
	assert_sha256_validate_fails(-GIT_OID_SHA256_SIZE);

	/* the commit data, just before the trailer */
	assert_sha256_validate_fails(-GIT_OID_SHA256_SIZE - 1);
}

static void assert_sha256_parse_fails(
	const unsigned char *data,
	size_t size,
	const char *message)
{
	git_commit_graph_file *file;
	unsigned char *buf;

	file = git__calloc(1, sizeof(git_commit_graph_file));
	cl_assert(file);
	file->oid_type = GIT_OID_SHA256;

	buf = git__malloc(size);
	cl_assert(buf);
	memcpy(buf, data, size);

	cl_git_fail(git_commit_graph_file_parse(file, buf, size));
	cl_assert(strstr(git_error_last()->message, message) != NULL);

	git__free(buf);
	git__free(file);
}

void test_graph_commitgraph__sha256_parse_truncated(void)
{
	unsigned char data[64] = {
		'C', 'G', 'P', 'H', 1, 2, 1, 0,
		'O', 'I', 'D', 'F', 0, 0, 0, 0, 0, 0, 0, 32,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
	};
	git_str path = GIT_STR_INIT, contents = GIT_STR_INIT;

	/* chunk table followed only by a SHA256 trailer */
	assert_sha256_parse_fails(data, 64,
		"chunks extend beyond the trailer");

	/* shorter than the chunk table and a SHA256 trailer */
	assert_sha256_parse_fails(data, 63, "wrong commit-graph size");

	/* shorter than the header and a SHA256 trailer */
	assert_sha256_parse_fails(data, 39, "too short");

	/* a commit-graph missing the end of its SHA256 trailer */
	sha256_commit_graph_write(&path);
	cl_git_pass(git_futils_readbuffer(&contents, path.ptr));
	assert_sha256_parse_fails((unsigned char *)contents.ptr,
		contents.size - (GIT_OID_SHA256_SIZE - GIT_OID_SHA1_SIZE),
		"Commit Data chunk has wrong length");

	git_str_dispose(&contents);
	git_str_dispose(&path);
}

void test_graph_commitgraph__sha256(void)
{
	git_repository *repo;
	git_revwalk *walk;
	git_commit_graph_writer *writer;
	git_commit_graph_writer_options opts = GIT_COMMIT_GRAPH_WRITER_OPTIONS_INIT;
	git_commit_graph_file file = { { 0 } };
	git_commit_graph_entry entry;
	git_buf buf = GIT_BUF_INIT;
	git_oid head;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo_256.git")));
	cl_git_pass(git_reference_name_to_id(&head, repo, "HEAD"));
	cl_git_pass(git_revwalk_new(&walk, repo));
	cl_git_pass(git_revwalk_push(walk, &head));

	opts.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_commit_graph_writer_new(&writer, ".", &opts));
	cl_git_pass(git_commit_graph_writer_add_revwalk(writer, walk));
	cl_git_pass(git_commit_graph_writer_dump(&buf, writer));
	git_commit_graph_writer_free(writer);
	git_revwalk_free(walk);
	git_repository_free(repo);

	/* The sixth byte identifies the hash algorithm, not the file version. */
	cl_assert(buf.size > GIT_HASH_SHA256_SIZE);
	cl_assert_equal_i(2, buf.ptr[5]);

	file.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_commit_graph_file_parse(&file, (unsigned char *)buf.ptr, buf.size));
	cl_assert_equal_i(0, memcmp(file.checksum,
		buf.ptr + buf.size - GIT_HASH_SHA256_SIZE, GIT_HASH_SHA256_SIZE));
	cl_git_pass(git_commit_graph_entry_find(&entry, &file, &head, GIT_OID_SHA256_HEXSIZE));
	cl_assert_equal_oid(&head, &entry.sha1);

	git_buf_dispose(&buf);
}

void test_graph_commitgraph__writer_add_index_file_sha256(void)
{
	git_repository *repo;
	git_commit_graph_writer *w = NULL;
	git_commit_graph_writer_options opts = GIT_COMMIT_GRAPH_WRITER_OPTIONS_INIT;
	git_str path = GIT_STR_INIT;

	cl_git_pass(git_repository_open(&repo, cl_fixture("testrepo_256.git")));

	opts.oid_type = GIT_OID_SHA256;
	cl_git_pass(git_commit_graph_writer_new(&w, "info", &opts));

	cl_git_pass(git_str_joinpath(&path, git_repository_path(repo),
		"objects/pack/pack-b87f1f214098b19ce092afb9ef6e7643653c03e7f91faa27b767e3eb8225f0f6.idx"));
	cl_git_pass(git_commit_graph_writer_add_index_file(w, repo, git_str_cstr(&path)));

	git_str_dispose(&path);
	git_commit_graph_writer_free(w);
	git_repository_free(repo);
}
