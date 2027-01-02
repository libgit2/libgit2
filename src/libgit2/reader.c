/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "reader.h"

#include "futils.h"
#include "blob.h"

#include "git2/tree.h"
#include "git2/blob.h"
#include "git2/index.h"
#include "git2/repository.h"

/* The superproject records a submodule commit, not blob contents. */
static void read_gitlink(
	git_str *out,
	git_oid *out_id,
	git_filemode_t *out_filemode,
	const git_oid *id)
{
	git_str_clear(out);

	if (out_id)
		git_oid_cpy(out_id, id);
	if (out_filemode)
		*out_filemode = GIT_FILEMODE_COMMIT;
}

/* tree reader */

typedef struct {
	git_reader reader;
	git_tree *tree;
} tree_reader;

static int tree_reader_read(
	git_str *out,
	git_oid *out_id,
	git_filemode_t *out_filemode,
	git_reader *_reader,
	const char *filename)
{
	tree_reader *reader = (tree_reader *)_reader;
	git_tree_entry *tree_entry = NULL;
	git_blob *blob = NULL;
	git_object_size_t blobsize;
	int error;

	if ((error = git_tree_entry_bypath(&tree_entry, reader->tree, filename)) < 0)
		goto done;

	if (git_tree_entry_filemode(tree_entry) == GIT_FILEMODE_COMMIT) {
		read_gitlink(out, out_id, out_filemode, git_tree_entry_id(tree_entry));
		goto done;
	}

	if ((error = git_blob_lookup(&blob, git_tree_owner(reader->tree), git_tree_entry_id(tree_entry))) < 0)
		goto done;

	blobsize = git_blob_rawsize(blob);
	GIT_ERROR_CHECK_BLOBSIZE(blobsize);

	if ((error = git_str_set(out, git_blob_rawcontent(blob), (size_t)blobsize)) < 0)
		goto done;

	if (out_id)
		git_oid_cpy(out_id, git_tree_entry_id(tree_entry));

	if (out_filemode)
		*out_filemode = git_tree_entry_filemode(tree_entry);

done:
	git_blob_free(blob);
	git_tree_entry_free(tree_entry);
	return error;
}

int git_reader_for_tree(git_reader **out, git_tree *tree)
{
	tree_reader *reader;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(tree);

	reader = git__calloc(1, sizeof(tree_reader));
	GIT_ERROR_CHECK_ALLOC(reader);

	reader->reader.read = tree_reader_read;
	reader->tree = tree;

	*out = (git_reader *)reader;
	return 0;
}

/* workdir reader */

typedef struct {
	git_reader reader;
	git_repository *repo;
	git_index *index;
	uint32_t filter_flags;
} workdir_reader;

/*
 * Ensure that none of the leading path components of `filename`
 * (within the working directory) are symbolic links; reading through
 * them would read contents from outside of the working directory.
 */
static int workdir_reader_validate_path(
	git_str *path,
	size_t workdir_len)
{
	struct stat st;
	size_t i;
	int error = 0;

	for (i = workdir_len; i < path->size; i++) {
		if (path->ptr[i] != '/')
			continue;

		path->ptr[i] = '\0';
		error = p_lstat(path->ptr, &st);

		if (error < 0) {
			path->ptr[i] = '/';

			/* the path does not exist; let the caller report it */
			if (errno == ENOENT || errno == ENOTDIR)
				return 0;

			git_error_set(GIT_ERROR_OS, "could not stat '%s'", path->ptr);
			return -1;
		}

		if (S_ISLNK(st.st_mode)) {
			git_error_set(GIT_ERROR_FILESYSTEM,
				"path '%s' is beyond a symbolic link", path->ptr + workdir_len);
			path->ptr[i] = '/';
			return GIT_EINVALID;
		}

		path->ptr[i] = '/';
	}

	return 0;
}

static int workdir_reader_readlink(
	git_str *out,
	const char *path,
	const struct stat *st)
{
	size_t link_size = (size_t)st->st_size;
	ssize_t read_len;

	git_str_clear(out);

	if (git_str_grow(out, link_size + 1) < 0)
		return -1;

	read_len = p_readlink(path, out->ptr, link_size);

	if (read_len < 0 || (size_t)read_len != link_size) {
		git_error_set(GIT_ERROR_OS, "could not read symlink '%s'", path);
		return -1;
	}

	out->ptr[read_len] = '\0';
	out->size = (size_t)read_len;

	return 0;
}

static int workdir_reader_read(
	git_str *out,
	git_oid *out_id,
	git_filemode_t *out_filemode,
	git_reader *_reader,
	const char *filename)
{
	workdir_reader *reader = (workdir_reader *)_reader;
	git_str path = GIT_STR_INIT;
	struct stat st;
	git_filemode_t filemode;
	git_filter_list *filters = NULL;
	const git_index_entry *idx_entry;
	git_oid id;
	int error;

	if ((error = git_repository_workdir_path(&path, reader->repo, filename)) < 0 ||
	    (error = workdir_reader_validate_path(&path,
			strlen(git_repository_workdir(reader->repo)))) < 0)
		goto done;

	/* Gitlinks can have a populated, empty or absent checkout. */
	idx_entry = reader->index ? git_index_get_bypath(reader->index, filename, 0) : NULL;
	error = p_lstat(path.ptr, &st);
	if (idx_entry && idx_entry->mode == GIT_FILEMODE_COMMIT &&
	    ((!error && S_ISDIR(st.st_mode)) || (error < 0 && errno == ENOENT))) {
		read_gitlink(out, out_id, out_filemode, &idx_entry->id);
		error = 0;
		goto done;
	}

	if (error < 0) {
		if (error == -1 && errno == ENOENT)
			error = GIT_ENOTFOUND;

		git_error_set(GIT_ERROR_OS, "could not stat '%s'", path.ptr);
		goto done;
	}

	filemode = git_futils_canonical_mode(st.st_mode);

	if (S_ISLNK(st.st_mode)) {
		/*
		 * Like git, a symbolic link's contents are its target;
		 * never read the file that it points to, which may be
		 * outside of the working directory.
		 */
		if ((error = workdir_reader_readlink(out, path.ptr, &st)) < 0)
			goto done;
	} else {
		/*
		 * Patch application - for example - uses the filtered
		 * version of the working directory data to match git.
		 * So we will run the workdir -> ODB filter on the
		 * contents in this workdir reader.
		 */
		if ((error = git_filter_list_load(&filters, reader->repo,
				NULL, filename, GIT_FILTER_TO_ODB,
				reader->filter_flags)) < 0)
			goto done;

		if ((error = git_filter_list__apply_to_file(out,
				filters, reader->repo, path.ptr)) < 0)
			goto done;
	}

	if (out_id || reader->index) {
		git_object_id_options id_opts = GIT_OBJECT_ID_OPTIONS_INIT;

		id_opts.object_type = GIT_OBJECT_BLOB;
		id_opts.oid_type = reader->repo->oid_type;

		if ((error = git_object_id_from_buffer(&id,
				out->ptr, out->size, &id_opts)) < 0)
			goto done;
	}

	if (reader->index) {
		if (!idx_entry ||
		    filemode != idx_entry->mode ||
		    !git_oid_equal(&id, &idx_entry->id)) {
			error = GIT_READER_MISMATCH;
			goto done;
		}
	}

	if (out_id)
		git_oid_cpy(out_id, &id);

	if (out_filemode)
		*out_filemode = filemode;

done:
	git_filter_list_free(filters);
	git_str_dispose(&path);
	return error;
}

int git_reader_for_workdir(
	git_reader **out,
	git_repository *repo,
	bool validate_index,
	uint32_t filter_flags)
{
	workdir_reader *reader;
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);

	reader = git__calloc(1, sizeof(workdir_reader));
	GIT_ERROR_CHECK_ALLOC(reader);

	reader->reader.read = workdir_reader_read;
	reader->repo = repo;
	reader->filter_flags = filter_flags;

	if (validate_index &&
	    (error = git_repository_index__weakptr(&reader->index, repo)) < 0) {
		git__free(reader);
		return error;
	}

	*out = (git_reader *)reader;
	return 0;
}

/* index reader */

typedef struct {
	git_reader reader;
	git_repository *repo;
	git_index *index;
} index_reader;

static int index_reader_read(
	git_str *out,
	git_oid *out_id,
	git_filemode_t *out_filemode,
	git_reader *_reader,
	const char *filename)
{
	index_reader *reader = (index_reader *)_reader;
	const git_index_entry *entry;
	git_blob *blob;
	int error;

	if ((entry = git_index_get_bypath(reader->index, filename, 0)) == NULL)
		return GIT_ENOTFOUND;

	if (entry->mode == GIT_FILEMODE_COMMIT) {
		read_gitlink(out, out_id, out_filemode, &entry->id);
		return 0;
	}

	if ((error = git_blob_lookup(&blob, reader->repo, &entry->id)) < 0)
		goto done;

	if (out_id)
		git_oid_cpy(out_id, &entry->id);

	if (out_filemode)
		*out_filemode = entry->mode;

	error = git_blob__getbuf(out, blob);

done:
	git_blob_free(blob);
	return error;
}

int git_reader_for_index(
	git_reader **out,
	git_repository *repo,
	git_index *index)
{
	index_reader *reader;
	int error;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);

	reader = git__calloc(1, sizeof(index_reader));
	GIT_ERROR_CHECK_ALLOC(reader);

	reader->reader.read = index_reader_read;
	reader->repo = repo;

	if (index) {
		reader->index = index;
	} else if ((error = git_repository_index__weakptr(&reader->index, repo)) < 0) {
		git__free(reader);
		return error;
	}

	*out = (git_reader *)reader;
	return 0;
}

/* generic */

int git_reader_read(
	git_str *out,
	git_oid *out_id,
	git_filemode_t *out_filemode,
	git_reader *reader,
	const char *filename)
{
	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(reader);
	GIT_ASSERT_ARG(filename);

	return reader->read(out, out_id, out_filemode, reader, filename);
}

void git_reader_free(git_reader *reader)
{
	if (!reader)
		return;

	git__free(reader);
}
