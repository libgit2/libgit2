#include "clar_libgit2.h"
#include "blame.h"

void hunk_message(size_t idx, const git_blame_hunk *hunk, const char *fmt, ...) GIT_FORMAT_PRINTF(3, 4);

void check_blame_hunk_index(
		git_repository *repo,
		git_blame *blame,
		int idx,
		size_t start_line,
		size_t len,
		char boundary,
		const char *commit_id,
		const char *orig_path);

/*
 * Create a commit in `repo` whose tree holds a single file `f` with
 * `content` and `mode`, authored and committed at `time`.
 */
void blame_commit_file(
		git_oid *out,
		git_repository *repo,
		const char *content,
		git_filemode_t mode,
		int64_t time,
		const git_oid *parent_ids,
		size_t parent_count);

typedef struct {
	const char *path;
	const char *content;
	git_filemode_t mode;  /* 0 for a regular file */
} blame_file;

/* A commit whose tree has just these files (at the top level). */
void blame_commit_files(
		git_oid *out,
		git_repository *repo,
		const blame_file *files,
		size_t file_count,
		int64_t time,
		const git_oid *parent_ids,
		size_t parent_count);

/* As blame_commit_file, with the one file at `path` instead of "f". */
void blame_commit_path(
		git_oid *out,
		git_repository *repo,
		const char *path,
		const char *content,
		git_filemode_t mode,
		int64_t time,
		const git_oid *parent_ids,
		size_t parent_count);
