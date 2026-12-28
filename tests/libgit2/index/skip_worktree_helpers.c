#include "clar_libgit2.h"
#include "index/skip_worktree_helpers.h"

static void update_entry(
	git_index *index,
	const char *path,
	bool set_skip,
	bool skip,
	bool set_ctime,
	int32_t ctime)
{
	const git_index_entry *existing;
	git_index_entry entry;

	cl_assert((existing = git_index_get_bypath(index, path, 0)) != NULL);
	memcpy(&entry, existing, sizeof(entry));

	if (set_skip && skip)
		entry.flags_extended |= GIT_INDEX_ENTRY_SKIP_WORKTREE;
	else if (set_skip)
		entry.flags_extended &= ~GIT_INDEX_ENTRY_SKIP_WORKTREE;

	if (set_ctime) {
		entry.ctime.seconds = ctime;
		entry.ctime.nanoseconds = 0;
	}

	cl_git_pass(git_index_add(index, &entry));
}

void set_skip_worktree(git_index *index, const char *path, bool skip)
{
	update_entry(index, path, true, skip, false, 0);
}

void set_index_entry_ctime(
	git_index *index, const char *path, int32_t seconds)
{
	update_entry(index, path, false, false, true, seconds);
}

void set_file_mtime(const char *path, time_t seconds)
{
	struct p_timeval times[2];

	times[0].tv_sec = times[1].tv_sec = seconds;
	times[0].tv_usec = times[1].tv_usec = 0;
	cl_must_pass(p_utimes(path, times));
}

void reset_hard_to(git_repository *repo, const char *rev)
{
	git_object *target;

	cl_git_pass(git_revparse_single(&target, repo, rev));
	cl_git_pass(git_reset(repo, target, GIT_RESET_HARD, NULL));
	git_object_free(target);
}

void make_executable(git_repository *repo, const char *path)
{
	git_str full = GIT_STR_INIT;

	cl_repo_set_bool(repo, "core.trustctime", false);
	cl_git_pass(git_str_joinpath(&full, git_repository_workdir(repo), path));
	cl_must_pass(p_chmod(full.ptr, 0755));
	git_str_dispose(&full);
}

void assert_index_entry_at(
	git_index *index,
	const char *path,
	const char *id,
	uint32_t mode,
	bool skip_worktree,
	const char *file,
	const char *func,
	int line)
{
	const git_index_entry *entry;
	bool actual;

	entry = git_index_get_bypath(index, path, 0);
	clar__assert(entry != NULL, file, func, line,
		"Index entry not found", path, 1);

	if (id)
		clar__assert_equal_oidstr(file, func, line,
			"Index entry id mismatch", id, &entry->id);

	if (mode)
		clar__assert_equal(file, func, line,
			"Index entry mode mismatch", 1, "%o",
			(int)mode, (int)entry->mode);

	actual = (entry->flags_extended & GIT_INDEX_ENTRY_SKIP_WORKTREE) != 0;
	clar__assert(actual == skip_worktree, file, func, line,
		skip_worktree ? "Expected the skip-worktree bit" :
		"Expected no skip-worktree bit", path, 1);
}

void assert_repo_index_entry_at(
	git_repository *repo,
	const char *path,
	const char *id,
	uint32_t mode,
	bool skip_worktree,
	const char *file,
	const char *func,
	int line)
{
	git_index *index;

	cl_git_pass(git_repository_index(&index, repo));
	cl_git_pass(git_index_read(index, true));
	assert_index_entry_at(index, path, id, mode, skip_worktree,
		file, func, line);
	git_index_free(index);
}
