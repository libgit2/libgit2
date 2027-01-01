#include "git2/index.h"
#include "git2/repository.h"

/* Sets or clears the skip-worktree bit of the entry at `path` in memory. */
extern void set_skip_worktree(git_index *index, const char *path, bool skip);

/* Sets the ctime of the entry at `path` to `seconds` in memory. */
extern void set_index_entry_ctime(
	git_index *index, const char *path, int32_t seconds);

/* Sets the access and modification times of a file to `seconds`. */
extern void set_file_mtime(const char *path, time_t seconds);

extern void reset_hard_to(git_repository *repo, const char *rev);

/*
 * Makes `path` in the workdir executable.  chmod changes the ctime, so
 * this also sets core.trustctime to false.
 */
extern void make_executable(git_repository *repo, const char *path);

/*
 * Asserts that the entry at `path` has the given id (unless NULL), mode
 * (unless 0) and skip-worktree bit.  `assert_repo_index_entry` rereads
 * the repository's index from disk first.
 */
extern void assert_index_entry_at(
	git_index *index,
	const char *path,
	const char *id,
	uint32_t mode,
	bool skip_worktree,
	const char *file,
	const char *func,
	int line);

extern void assert_repo_index_entry_at(
	git_repository *repo,
	const char *path,
	const char *id,
	uint32_t mode,
	bool skip_worktree,
	const char *file,
	const char *func,
	int line);

#define assert_index_entry(INDEX, PATH, ID, MODE, SKIP) \
	assert_index_entry_at(INDEX, PATH, ID, MODE, SKIP, \
		__FILE__, __func__, __LINE__)

#define assert_repo_index_entry(REPO, PATH, ID, MODE, SKIP) \
	assert_repo_index_entry_at(REPO, PATH, ID, MODE, SKIP, \
		__FILE__, __func__, __LINE__)
