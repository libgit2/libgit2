/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "status.h"

#include "git2.h"
#include "futils.h"
#include "hash.h"
#include "vector.h"
#include "tree.h"
#include "git2/status.h"
#include "repository.h"
#include "ignore.h"
#include "index.h"
#include "config.h"
#include "wildmatch.h"

#include "git2/diff.h"
#include "diff.h"
#include "diff_generate.h"

struct git_status {
	git_status_options opts;

	git_diff *head_to_index;
	git_diff *index_to_workdir;

	git_vector paired;
};

static unsigned int index_delta2status(const git_diff_delta *head2idx)
{
	git_status_t st = GIT_STATUS_CURRENT;

	switch (head2idx->status) {
	case GIT_DELTA_ADDED:
		st = GIT_STATUS_INDEX_NEW;
		break;
	case GIT_DELTA_DELETED:
		st = GIT_STATUS_INDEX_DELETED;
		break;
	case GIT_DELTA_MODIFIED:
		st = GIT_STATUS_INDEX_MODIFIED;
		break;
	case GIT_DELTA_RENAMED:
	case GIT_DELTA_COPIED:
		st = (head2idx->status == GIT_DELTA_RENAMED) ?
			GIT_STATUS_INDEX_RENAMED : GIT_STATUS_INDEX_COPIED;

		if (!git_oid_equal(&head2idx->old_file.id, &head2idx->new_file.id))
			st |= GIT_STATUS_INDEX_MODIFIED;
		break;
	case GIT_DELTA_TYPECHANGE:
		st = GIT_STATUS_INDEX_TYPECHANGE;
		break;
	case GIT_DELTA_CONFLICTED:
		st = GIT_STATUS_CONFLICTED;
		break;
	default:
		break;
	}

	return st;
}

static unsigned int workdir_delta2status(
	git_diff *diff, git_diff_delta *idx2wd)
{
	git_status_t st = GIT_STATUS_CURRENT;

	switch (idx2wd->status) {
	case GIT_DELTA_ADDED:
	case GIT_DELTA_UNTRACKED:
		st = GIT_STATUS_WORKDIR_NEW;
		break;
	case GIT_DELTA_UNREADABLE:
		st = GIT_STATUS_WORKDIR_UNREADABLE;
		break;
	case GIT_DELTA_DELETED:
		st = GIT_STATUS_WORKDIR_DELETED;
		break;
	case GIT_DELTA_MODIFIED:
		st = GIT_STATUS_WORKDIR_MODIFIED;
		break;
	case GIT_DELTA_IGNORED:
		st = GIT_STATUS_IGNORED;
		break;
	case GIT_DELTA_RENAMED:
	case GIT_DELTA_COPIED:
		st = (idx2wd->status == GIT_DELTA_RENAMED) ?
			GIT_STATUS_WORKDIR_RENAMED : GIT_STATUS_WORKDIR_COPIED;

		if (!git_oid_equal(&idx2wd->old_file.id, &idx2wd->new_file.id)) {
			/* if OIDs don't match, we might need to calculate them now to
			 * discern between RENAMED vs RENAMED+MODIFIED (or
			 * COPIED vs COPIED+MODIFIED)
			 */
			if (git_oid_is_zero(&idx2wd->old_file.id) &&
				diff->old_src == GIT_ITERATOR_WORKDIR &&
				!git_diff__oid_for_file(
					&idx2wd->old_file.id, diff, idx2wd->old_file.path,
					idx2wd->old_file.mode, idx2wd->old_file.size))
			idx2wd->old_file.flags |= GIT_DIFF_FLAG_VALID_ID;

			if (git_oid_is_zero(&idx2wd->new_file.id) &&
				diff->new_src == GIT_ITERATOR_WORKDIR &&
				!git_diff__oid_for_file(
					&idx2wd->new_file.id, diff, idx2wd->new_file.path,
					idx2wd->new_file.mode, idx2wd->new_file.size))
				idx2wd->new_file.flags |= GIT_DIFF_FLAG_VALID_ID;

			if (!git_oid_equal(&idx2wd->old_file.id, &idx2wd->new_file.id))
				st |= GIT_STATUS_WORKDIR_MODIFIED;
		}
		break;
	case GIT_DELTA_TYPECHANGE:
		st = GIT_STATUS_WORKDIR_TYPECHANGE;
		break;
	case GIT_DELTA_CONFLICTED:
		st = GIT_STATUS_CONFLICTED;
		break;
	default:
		break;
	}

	return st;
}

static bool status_is_included(
	git_status *status,
	git_diff_delta *head2idx,
	git_diff_delta *idx2wd)
{
	if (!(status->opts.flags & GIT_STATUS_EXCLUDE_SUBMODULES))
		return 1;

	/* if excluding submodules and this is a submodule everywhere */
	if (head2idx) {
		if (head2idx->status != GIT_DELTA_ADDED &&
			head2idx->old_file.mode != GIT_FILEMODE_COMMIT)
			return 1;
		if (head2idx->status != GIT_DELTA_DELETED &&
			head2idx->new_file.mode != GIT_FILEMODE_COMMIT)
			return 1;
	}
	if (idx2wd) {
		if (idx2wd->status != GIT_DELTA_ADDED &&
			idx2wd->old_file.mode != GIT_FILEMODE_COMMIT)
			return 1;
		if (idx2wd->status != GIT_DELTA_DELETED &&
			idx2wd->new_file.mode != GIT_FILEMODE_COMMIT)
			return 1;
	}

	/* only get here if every valid mode is GIT_FILEMODE_COMMIT */
	return 0;
}

static git_status_t status_compute(
	git_status *status,
	git_diff_delta *head_to_index,
	git_diff_delta *index_to_workdir)
{
	git_status_t st = GIT_STATUS_CURRENT;

	if (head_to_index)
		st |= index_delta2status(head_to_index);

	if (index_to_workdir)
		st |= workdir_delta2status(status->index_to_workdir, index_to_workdir);

	return st;
}

static int status_collect(
	git_diff_delta *head2idx,
	git_diff_delta *idx2wd,
	void *payload)
{
	git_status *status = payload;
	git_status_entry *status_entry;

	if (!status_is_included(status, head2idx, idx2wd))
		return 0;

	status_entry = git__malloc(sizeof(git_status_entry));
	GIT_ERROR_CHECK_ALLOC(status_entry);

	status_entry->status = status_compute(status, head2idx, idx2wd);
	status_entry->head_to_index = head2idx;
	status_entry->index_to_workdir = idx2wd;

	return git_vector_insert(&status->paired, status_entry);
}

GIT_INLINE(int) status_entry_cmp_base(
	const void *a,
	const void *b,
	int (*strcomp)(const char *a, const char *b))
{
	const git_status_entry *entry_a = a;
	const git_status_entry *entry_b = b;
	const git_diff_delta *delta_a, *delta_b;

	delta_a = entry_a->index_to_workdir ? entry_a->index_to_workdir :
		entry_a->head_to_index;
	delta_b = entry_b->index_to_workdir ? entry_b->index_to_workdir :
		entry_b->head_to_index;

	if (!delta_a && delta_b)
		return -1;
	if (delta_a && !delta_b)
		return 1;
	if (!delta_a && !delta_b)
		return 0;

	return strcomp(delta_a->new_file.path, delta_b->new_file.path);
}

static int status_entry_icmp(const void *a, const void *b)
{
	return status_entry_cmp_base(a, b, git__strcasecmp);
}

static int status_entry_cmp(const void *a, const void *b)
{
	return status_entry_cmp_base(a, b, git__strcmp);
}

static int status_upgrade_options(
	git_status_options *opts,
	const git_status_options *given_opts)
{
	git_status_options legacy_opts = GIT_STATUS_OPTIONS_INIT;

	if (given_opts) {
		GIT_ERROR_CHECK_VERSION(given_opts, GIT_STATUS_OPTIONS_VERSION, "git_status_options");
		memcpy(&legacy_opts, given_opts, sizeof(git_status_options));
	} else {
		legacy_opts.flags |= GIT_STATUS_INCLUDE_IGNORED |
		                     GIT_STATUS_INCLUDE_UNTRACKED |
		                     GIT_STATUS_RECURSE_UNTRACKED_DIRS;
	}

	GIT_ASSERT(!(legacy_opts.flags & GIT_STATUS_INCLUDE_UNTRACKED) ||
	           !(legacy_opts.flags & GIT_STATUS_EXCLUDE_UNTRACKED));

	/*
	 * Legacy options never consult `status.showUntrackedFiles`;
	 * untracked files are excluded unless explicitly included, and
	 * untracked directories are only recursed when included.
	 */
	if (legacy_opts.flags & GIT_STATUS_INCLUDE_UNTRACKED) {
		opts->flags |= GIT_STATUS_INCLUDE_UNTRACKED;

		if (legacy_opts.flags & GIT_STATUS_RECURSE_UNTRACKED_DIRS)
			opts->flags |= GIT_STATUS_RECURSE_UNTRACKED_DIRS;
	} else {
		opts->flags |= GIT_STATUS_EXCLUDE_UNTRACKED;
	}

	if (legacy_opts.flags & GIT_STATUS_INCLUDE_IGNORED)
		opts->flags |= GIT_STATUS_INCLUDE_IGNORED;
	if (legacy_opts.flags & GIT_STATUS_INCLUDE_UNMODIFIED)
		opts->flags |= GIT_STATUS_INCLUDE_UNMODIFIED;
	if (legacy_opts.flags & GIT_STATUS_EXCLUDE_SUBMODULES)
		opts->flags |= GIT_STATUS_EXCLUDE_SUBMODULES;
	if (legacy_opts.flags & GIT_STATUS_DISABLE_PATHSPEC_MATCH)
		opts->flags |= GIT_STATUS_DISABLE_PATHSPEC_MATCH;
	if (legacy_opts.flags & GIT_STATUS_RECURSE_IGNORED_DIRS)
		opts->flags |= GIT_STATUS_RECURSE_IGNORED_DIRS;
	if (legacy_opts.flags & GIT_STATUS_SORT_CASE_SENSITIVELY)
		opts->flags |= GIT_STATUS_SORT_CASE_SENSITIVELY;
	if (legacy_opts.flags & GIT_STATUS_SORT_CASE_INSENSITIVELY)
		opts->flags |= GIT_STATUS_SORT_CASE_INSENSITIVELY;
	if (legacy_opts.flags & GIT_STATUS_RENAMES_FROM_REWRITES)
		opts->flags |= GIT_STATUS_RENAMES_FROM_REWRITES;
	if (legacy_opts.flags & GIT_STATUS_NO_RELOAD_INDEX)
		opts->flags |= GIT_STATUS_NO_RELOAD_INDEX;
	if (legacy_opts.flags & GIT_STATUS_INCLUDE_UNREADABLE)
		opts->flags |= GIT_STATUS_INCLUDE_UNREADABLE;
	if (legacy_opts.flags & GIT_STATUS_INCLUDE_UNREADABLE_AS_UNTRACKED)
		opts->flags |= GIT_STATUS_INCLUDE_UNREADABLE_AS_UNTRACKED;
	if (legacy_opts.flags & GIT_STATUS_FIND_COPIES)
		opts->flags |= GIT_STATUS_FIND_COPIES;

	/*
	 * Callers may use either the `GIT_STATUS_OPT_UPDATE_INDEX` flag
	 * or the `update_index` field, but not both.
	 */
#ifndef GIT_DEPRECATE_HARD
	if (legacy_opts.flags & GIT_STATUS_OPT_UPDATE_INDEX) {
		if (legacy_opts.update_index != GIT_INDEX_UPDATE_DEFAULT) {
			git_error_set(GIT_ERROR_INVALID,
				"GIT_STATUS_OPT_UPDATE_INDEX may not be combined with update_index");
			return -1;
		}

		opts->update_index = GIT_INDEX_UPDATE_REQUIRED;
	} else
#endif
	{
		opts->update_index = legacy_opts.update_index;
	}

	/*
	 * Callers may use either the `GIT_STATUS_OPT_RENAMES_*` flags or
	 * the `renames` field, but not both. Unlike the workdir options,
	 * the legacy default is determined by the flags (so no rename
	 * detection unless requested) and never by configuration.
	 */
	if (legacy_opts.renames != GIT_STATUS_RENAMES_DEFAULT) {
		if (legacy_opts.flags & (GIT_STATUS_RENAMES_HEAD_TO_INDEX |
		                         GIT_STATUS_RENAMES_INDEX_TO_WORKDIR)) {
			git_error_set(GIT_ERROR_INVALID,
				"GIT_STATUS_OPT_RENAMES flags may not be combined with renames");
			return -1;
		}

		opts->renames = legacy_opts.renames;
	} else {
		opts->renames = 0;

		if (legacy_opts.flags & GIT_STATUS_RENAMES_HEAD_TO_INDEX)
			opts->renames |= GIT_STATUS_RENAMES_HEAD_TO_INDEX;
		if (legacy_opts.flags & GIT_STATUS_RENAMES_INDEX_TO_WORKDIR)
			opts->renames |= GIT_STATUS_RENAMES_INDEX_TO_WORKDIR;
		if (!opts->renames)
			opts->renames = GIT_STATUS_RENAMES_NONE;
	}

	opts->show = legacy_opts.show;
	opts->baseline = legacy_opts.baseline;
	opts->rename_threshold = legacy_opts.rename_threshold;
	opts->pathspec = legacy_opts.pathspec;

	return 0;
}
int git_status__list_new(
	git_status **out,
	git_repository *repo,
	const git_status_options *given_opts)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;

	if (status_upgrade_options(&opts, given_opts) < 0)
		return -1;

	return git_status_workdir(out, repo, &opts);
}

#ifndef GIT_DEPRECATE_HARD

int git_status_list_new(
	git_status_list **out,
	git_repository *repo,
	const git_status_options *given_opts)
{
	return git_status__list_new(out, repo, given_opts);
}

size_t git_status_list_entrycount(git_status_list *status)
{
	return git_status_entrycount(status);
}

const git_status_entry *git_status_list_byindex(
	git_status_list *status,
	size_t i)
{
	return git_status_byindex(status, i);
}

void git_status_list_free(git_status_list *status)
{
	git_status_free(status);
}

#endif

size_t git_status_entrycount(git_status *status)
{
	GIT_ASSERT_ARG_WITH_RETVAL(status, 0);

	return status->paired.length;
}

const git_status_entry *git_status_byindex(git_status *status, size_t i)
{
	GIT_ASSERT_ARG_WITH_RETVAL(status, NULL);

	return git_vector_get(&status->paired, i);
}

/*
 * Backcompat for `status_foreach_ext` behavior, where the "old" path
 * side of a rename was reported as "the" path. The "new" path makes
 * more sense and new callers report that. This allows us to use a
 * singular foreach mechanism with both options.
 */
typedef enum {
	/* report the entry's current path (the target of a rename or copy) */
	STATUS_FOREACH_NEW_PATH = 0,

	/*
	 * report the entry's original path (the source of a rename or
	 * copy); this is the historical `git_status_foreach` behavior
	 */
	STATUS_FOREACH_OLD_PATH = 1
} status_foreach_path_t;

static const char *status_entry_path(
	const git_status_entry *entry,
	status_foreach_path_t path_type)
{
	if (path_type == STATUS_FOREACH_OLD_PATH)
		return entry->head_to_index ?
			entry->head_to_index->old_file.path :
			entry->index_to_workdir->old_file.path;

	return entry->index_to_workdir ?
		entry->index_to_workdir->new_file.path :
		entry->head_to_index->new_file.path;
}

static int status_foreach(
	git_repository *repo,
	const git_status_options *opts,
	status_foreach_path_t path_type,
	git_status_cb cb,
	void *payload)
{
	git_status *status;
	const git_status_entry *status_entry;
	size_t i;
	int error = 0;

	if ((error = git_status_workdir(&status, repo, opts)) < 0)
		return error;

	git_vector_foreach(&status->paired, i, status_entry) {
		const char *path = status_entry_path(status_entry, path_type);

		if ((error = cb(path, status_entry->status, payload)) != 0) {
			git_error_set_after_callback(error);
			break;
		}
	}

	git_status_free(status);

	return error;
}

int git_status__foreach_ext(
	git_repository *repo,
	const git_status_options *legacy_opts,
	git_status_cb cb,
	void *payload)
{
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;

	if (status_upgrade_options(&opts, legacy_opts) < 0)
		return -1;

	return status_foreach(repo, &opts, STATUS_FOREACH_OLD_PATH, cb, payload);
}

#ifndef GIT_DEPRECATE_HARD

int git_status_foreach_ext(
	git_repository *repo,
	const git_status_options *legacy_opts,
	git_status_cb cb,
	void *payload)
{
	return git_status__foreach_ext(repo, legacy_opts, cb, payload);
}

int git_status_foreach(git_repository *repo, git_status_cb cb, void *payload)
{
	return git_status_foreach_ext(repo, NULL, cb, payload);
}

#endif

struct status_file_info {
	char *expected;
	unsigned int count;
	unsigned int status;
	int wildmatch_flags;
	int ambiguous;
};

static int get_one_status(const char *path, unsigned int status, void *data)
{
	struct status_file_info *sfi = data;
	int (*strcomp)(const char *a, const char *b);

	sfi->count++;
	sfi->status = status;

	strcomp = (sfi->wildmatch_flags & WM_CASEFOLD) ? git__strcasecmp : git__strcmp;

	if (sfi->count > 1 ||
		(strcomp(sfi->expected, path) != 0 &&
		 wildmatch(sfi->expected, path, sfi->wildmatch_flags) != 0))
	{
		sfi->ambiguous = true;
		return GIT_EAMBIGUOUS; /* git_error_set will be done by caller */
	}

	return 0;
}

int git_status_file(
	unsigned int *status_flags,
	git_repository *repo,
	const char *path)
{
	int error;
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	struct status_file_info sfi = {0};
	git_index *index;

	GIT_ASSERT_ARG(status_flags);
	GIT_ASSERT_ARG(repo);
	GIT_ASSERT_ARG(path);

	if ((error = git_repository_index__weakptr(&index, repo)) < 0)
		return error;

	if ((sfi.expected = git__strdup(path)) == NULL)
		return -1;
	if (index->ignore_case)
		sfi.wildmatch_flags = WM_CASEFOLD;

	opts.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
	opts.update_index = GIT_INDEX_UPDATE_NONE;
	opts.renames = GIT_STATUS_RENAMES_NONE;
	opts.flags = GIT_STATUS_INCLUDE_IGNORED |
		GIT_STATUS_RECURSE_IGNORED_DIRS |
		GIT_STATUS_RECURSE_UNTRACKED_DIRS |
		GIT_STATUS_INCLUDE_UNMODIFIED |
		GIT_STATUS_DISABLE_PATHSPEC_MATCH;
	opts.pathspec.count = 1;
	opts.pathspec.strings = &sfi.expected;

	error = git_status_workdir_foreach(repo, &opts, get_one_status, &sfi);

	if (error < 0 && sfi.ambiguous) {
		git_error_set(GIT_ERROR_INVALID,
			"ambiguous path '%s' given to git_status_file", sfi.expected);
		error = GIT_EAMBIGUOUS;
	}

	if (!error && !sfi.count) {
		git_error_set(GIT_ERROR_INVALID,
			"attempt to get status of nonexistent file '%s'", path);
		error = GIT_ENOTFOUND;
	}

	*status_flags = sfi.status;

	git__free(sfi.expected);

	return error;
}

int git_status_should_ignore(
	int *ignored,
	git_repository *repo,
	const char *path)
{
	return git_ignore_path_is_ignored(ignored, repo, path);
}

int git_status_options_init(
	git_status_options *opts,
	unsigned int version)
{
	GIT_INIT_STRUCTURE_FROM_TEMPLATE(
		opts, version, git_status_options,
		GIT_STATUS_OPTIONS_INIT);
	return 0;
}

#ifndef GIT_DEPRECATE_HARD
int git_status_init_options(git_status_options *opts, unsigned int version)
{
	return git_status_options_init(opts, version);
}
#endif

#ifndef GIT_DEPRECATE_HARD
int git_status_list_get_perfdata(
	git_diff_perfdata *out,
	const git_status_list *status)
{
	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(status);

	return git_status_get_perfdata(out, status);
}
#endif

int git_status_get_perfdata(
	git_diff_perfdata *out,
	const git_status *status)
{
	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(status);

	GIT_ERROR_CHECK_VERSION(out, GIT_DIFF_PERFDATA_VERSION, "git_diff_perfdata");

	out->stat_calls = 0;
	out->oid_calculations = 0;

	if (status->head_to_index) {
		out->stat_calls += status->head_to_index->perf.stat_calls;
		out->oid_calculations += status->head_to_index->perf.oid_calculations;
	}

	if (status->index_to_workdir) {
		out->stat_calls += status->index_to_workdir->perf.stat_calls;
		out->oid_calculations += status->index_to_workdir->perf.oid_calculations;
	}

	return 0;
}

static int status_renames_from_config(
	git_status_renames_t *out,
	unsigned int *flags,
	git_config *cfg,
	const char *key)
{
	char *value;
	int enabled, error = 0;

	if ((value = git_config__get_string_force(cfg, key, NULL)) == NULL)
		return GIT_ENOTFOUND;

	if (!strcasecmp(value, "copies") || !strcasecmp(value, "copy")) {
		*out = GIT_STATUS_RENAMES_HEAD_TO_INDEX;
		*flags |= GIT_STATUS_FIND_COPIES;
	} else if ((error = git_config_parse_bool(&enabled, value)) == 0)
		*out = enabled ? GIT_STATUS_RENAMES_HEAD_TO_INDEX :
		                 GIT_STATUS_RENAMES_NONE;

	git__free(value);
	return error;
}

/*
 * Determine the default rename behavior: `status.renames` takes
 * precedence over `diff.renames`, and like core git, we detect
 * renames from HEAD to the index when neither is set.
 */
static int status_renames_default(
	git_status_renames_t *out,
	unsigned int *flags,
	git_repository *repo)
{
	git_config *cfg;
	int error;

	*out = GIT_STATUS_RENAMES_HEAD_TO_INDEX;

	if ((error = git_repository_config__weakptr(&cfg, repo)) < 0)
		return error;

	if ((error = status_renames_from_config(out, flags, cfg, "status.renames")) != GIT_ENOTFOUND ||
	    (error = status_renames_from_config(out, flags, cfg, "diff.renames")) != GIT_ENOTFOUND)
		return error;

	return 0;
}

/*
 * Determine the default untracked file behavior from the
 * `status.showUntrackedFiles` configuration; like core git, we
 * show untracked files (but do not recurse into untracked
 * directories) when it is not set.
 */
static int status_untracked_default(
	unsigned int *flags,
	git_repository *repo)
{
	git_config *cfg;
	char *value;
	int enabled, error;

	if ((error = git_repository_config__weakptr(&cfg, repo)) < 0)
		return error;

	value = git_config__get_string_force(cfg,
		"status.showuntrackedfiles", NULL);

	if (!value || !strcasecmp(value, "normal")) {
		*flags |= GIT_STATUS_INCLUDE_UNTRACKED;
	} else if (!strcasecmp(value, "all")) {
		*flags |= GIT_STATUS_INCLUDE_UNTRACKED |
		          GIT_STATUS_RECURSE_UNTRACKED_DIRS;
	} else if (!strcasecmp(value, "no")) {
		*flags |= GIT_STATUS_EXCLUDE_UNTRACKED;
	} else if (git_config_parse_bool(&enabled, value) == 0) {
		*flags |= enabled ? GIT_STATUS_INCLUDE_UNTRACKED :
		                    GIT_STATUS_EXCLUDE_UNTRACKED;
	} else {
		git_error_set(GIT_ERROR_CONFIG,
			"invalid value for status.showUntrackedFiles: '%s'",
			value);
		error = -1;
	}

	git__free(value);
	return error;
}

static int status_workdir_normalize_options(
	git_status_options *opts,
	git_repository *repo,
	const git_status_options *given_opts)
{
	int error;

	if (given_opts)
		memcpy(opts, given_opts, sizeof(git_status_options));

	GIT_ERROR_CHECK_VERSION(opts, GIT_STATUS_OPTIONS_VERSION, "git_status_options");

	GIT_ASSERT(opts->show <= GIT_STATUS_SHOW_WORKDIR_ONLY);
	GIT_ASSERT(opts->update_index <= GIT_INDEX_UPDATE_REQUIRED);

	if ((opts->flags & GIT_STATUS_NO_RELOAD_INDEX) != 0) {
		if (opts->update_index == GIT_INDEX_UPDATE_BEST_EFFORT ||
		    opts->update_index == GIT_INDEX_UPDATE_REQUIRED) {
			git_error_set(GIT_ERROR_INVALID, "updating index from status "
				"is not allowed when index refresh is disabled");
			return -1;
		}

		opts->update_index = GIT_INDEX_UPDATE_NONE;
	}

	GIT_ASSERT(!(opts->flags & GIT_STATUS_INCLUDE_UNTRACKED) ||
	           !(opts->flags & GIT_STATUS_EXCLUDE_UNTRACKED));

	GIT_ASSERT(opts->renames == GIT_STATUS_RENAMES_DEFAULT ||
	           opts->renames == GIT_STATUS_RENAMES_NONE ||
	           opts->renames == GIT_STATUS_RENAMES_HEAD_TO_INDEX ||
	           opts->renames == GIT_STATUS_RENAMES_INDEX_TO_WORKDIR ||
	           opts->renames == GIT_STATUS_RENAMES_ALL);

	/*
	 * Any explicit untracked option overrides the configuration;
	 * asking to recurse into untracked directories implies that
	 * untracked files should be included.
	 */
	if ((opts->flags & (GIT_STATUS_INCLUDE_UNTRACKED |
	                    GIT_STATUS_EXCLUDE_UNTRACKED |
	                    GIT_STATUS_RECURSE_UNTRACKED_DIRS)) == 0 &&
	    (error = status_untracked_default(&opts->flags, repo)) < 0)
		return error;

	if ((opts->flags & GIT_STATUS_EXCLUDE_UNTRACKED) != 0)
		opts->flags &= ~(GIT_STATUS_INCLUDE_UNTRACKED |
		                 GIT_STATUS_RECURSE_UNTRACKED_DIRS);
	else
		opts->flags |= GIT_STATUS_INCLUDE_UNTRACKED;

	if (opts->renames == GIT_STATUS_RENAMES_DEFAULT &&
	    (error = status_renames_default(&opts->renames, &opts->flags, repo)) < 0)
		return error;

	return 0;
}

static bool status_renames_head_to_index(const git_status *status)
{
	return status->opts.renames == GIT_STATUS_RENAMES_HEAD_TO_INDEX ||
	       status->opts.renames == GIT_STATUS_RENAMES_ALL;
}

static bool status_renames_index_to_workdir(const git_status *status)
{
	return status->opts.renames == GIT_STATUS_RENAMES_INDEX_TO_WORKDIR ||
	       status->opts.renames == GIT_STATUS_RENAMES_ALL;
}

static git_status *git_status_alloc(git_index *index)
{
	git_status *status = NULL;
	int (*entrycmp)(const void *a, const void *b);

	if ((status = git__calloc(1, sizeof(git_status))) == NULL)
		return NULL;

	entrycmp = index->ignore_case ? status_entry_icmp :
	                                status_entry_cmp;

	if (git_vector_init(&status->paired, 0, entrycmp) < 0) {
		git__free(status);
		return NULL;
	}

	return status;
}

void git_status_free(git_status *status)
{
	if (status == NULL)
		return;

	git_diff_free(status->head_to_index);
	git_diff_free(status->index_to_workdir);

	git_vector_dispose_deep(&status->paired);

	git__free(status);
}

int git_status_workdir(
	git_status **out,
	git_repository *repo,
	const git_status_options *given_opts)
{
	git_index *index = NULL;
	git_status *status = NULL;
	git_diff_options diff_opts = GIT_DIFF_OPTIONS_INIT;
	git_diff_find_options find_opts = GIT_DIFF_FIND_OPTIONS_INIT;
	git_tree *head = NULL;
	int error = 0;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);

	*out = NULL;

	if ((error = git_repository__ensure_not_bare(repo, "status")) < 0 ||
	    (error = git_repository_index(&index, repo)) < 0)
		goto done;

	status = git_status_alloc(index);
	GIT_ERROR_CHECK_ALLOC(status);

	if (!given_opts) {
		git_status_options default_opts = GIT_STATUS_OPTIONS_INIT;
		memcpy(&status->opts, &default_opts, sizeof(git_status_options));
	}

	if ((error = status_workdir_normalize_options(&status->opts, repo, given_opts)) < 0)
		goto done;

	if (status->opts.baseline) {
		head = status->opts.baseline;
	} else {
		/* if there is no HEAD, use an empty iterator */
		if ((error = git_repository_head_tree(&head, repo)) < 0) {
			if (error != GIT_ENOTFOUND && error != GIT_EUNBORNBRANCH)
				goto done;

			git_error_clear();
		}
	}

	/* refresh index from disk unless prevented */
	if ((status->opts.flags & GIT_STATUS_NO_RELOAD_INDEX) == 0 &&
	     git_index_read_safely(index) < 0)
		git_error_clear();


	memcpy(&diff_opts.pathspec, &status->opts.pathspec, sizeof(diff_opts.pathspec));

	diff_opts.flags |= GIT_DIFF_INCLUDE_TYPECHANGE;
	find_opts.flags |= GIT_DIFF_FIND_FOR_UNTRACKED;

	if ((status->opts.flags & GIT_STATUS_INCLUDE_UNTRACKED) != 0)
		diff_opts.flags |= GIT_DIFF_INCLUDE_UNTRACKED;
	if ((status->opts.flags & GIT_STATUS_RECURSE_UNTRACKED_DIRS) != 0)
		diff_opts.flags |= GIT_DIFF_RECURSE_UNTRACKED_DIRS;

	if ((status->opts.flags & GIT_STATUS_INCLUDE_IGNORED) != 0)
		diff_opts.flags |= GIT_DIFF_INCLUDE_IGNORED;
	if ((status->opts.flags & GIT_STATUS_RECURSE_IGNORED_DIRS) != 0)
		diff_opts.flags |= GIT_DIFF_RECURSE_IGNORED_DIRS;


	if ((status->opts.flags & GIT_STATUS_INCLUDE_UNMODIFIED) != 0)
		diff_opts.flags |= GIT_DIFF_INCLUDE_UNMODIFIED;

	if ((status->opts.flags & GIT_STATUS_DISABLE_PATHSPEC_MATCH) != 0)
		diff_opts.flags |= GIT_DIFF_DISABLE_PATHSPEC_MATCH;

	if ((status->opts.flags & GIT_STATUS_EXCLUDE_SUBMODULES) != 0)
		diff_opts.flags |= GIT_DIFF_IGNORE_SUBMODULES;

	if ((status->opts.flags & GIT_STATUS_INCLUDE_UNREADABLE) != 0)
		diff_opts.flags |= GIT_DIFF_INCLUDE_UNREADABLE;
	if ((status->opts.flags & GIT_STATUS_INCLUDE_UNREADABLE_AS_UNTRACKED) != 0)
		diff_opts.flags |= GIT_DIFF_INCLUDE_UNREADABLE_AS_UNTRACKED;

	if ((status->opts.flags & GIT_STATUS_FIND_COPIES) != 0)
		find_opts.flags |= GIT_DIFF_FIND_COPIES;

	if ((status->opts.flags & GIT_STATUS_RENAMES_FROM_REWRITES) != 0)
		find_opts.flags |=
			GIT_DIFF_FIND_AND_BREAK_REWRITES |
			GIT_DIFF_FIND_RENAMES_FROM_REWRITES |
			GIT_DIFF_BREAK_REWRITES_FOR_RENAMES_ONLY;

	diff_opts.update_index = status->opts.update_index;

	if (status->opts.rename_threshold != 0)
		find_opts.rename_threshold = status->opts.rename_threshold;

	if (status->opts.show != GIT_STATUS_SHOW_WORKDIR_ONLY) {
		if ((error = git_diff_tree_to_index(
				&status->head_to_index, repo, head, index,
				&diff_opts)) < 0)
			goto done;

		if (status_renames_head_to_index(status) &&
		    (error = git_diff_find_similar(status->head_to_index, &find_opts)) < 0)
			goto done;
	}

	if (status->opts.show != GIT_STATUS_SHOW_INDEX_ONLY) {
		if ((error = git_diff_index_to_workdir(
				&status->index_to_workdir, repo, index,
				&diff_opts)) < 0) {
			goto done;
		}

		if (status_renames_index_to_workdir(status) &&
		    (error = git_diff_find_similar(status->index_to_workdir, &find_opts)) < 0)
			goto done;
	}

	error = git_diff__paired_foreach(status->head_to_index,
		status->index_to_workdir, status_collect, status);

	if (error < 0)
		goto done;

	if (status->opts.flags & GIT_STATUS_SORT_CASE_SENSITIVELY)
		git_vector_set_cmp(&status->paired, status_entry_cmp);
	if (status->opts.flags & GIT_STATUS_SORT_CASE_INSENSITIVELY)
		git_vector_set_cmp(&status->paired, status_entry_icmp);

	if (status->opts.renames != GIT_STATUS_RENAMES_NONE ||
	    (status->opts.flags &
		 (GIT_STATUS_SORT_CASE_SENSITIVELY |
		  GIT_STATUS_SORT_CASE_INSENSITIVELY)) != 0)
		git_vector_sort(&status->paired);

done:
	if (status && status->opts.baseline != head)
		git_tree_free(head);

	if (error < 0) {
		git_status_free(status);
		status = NULL;
	}

	*out = status;

	git_index_free(index);

	return error;
}

int git_status_workdir_foreach(
	git_repository *repo,
	const git_status_options *opts,
	git_status_cb cb,
	void *payload)
{
	GIT_ASSERT(repo);
	GIT_ASSERT(cb);

	return status_foreach(repo, opts, STATUS_FOREACH_NEW_PATH, cb, payload);
}
