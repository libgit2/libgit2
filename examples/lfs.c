/*
 * libgit2 "lfs" example - shows how to use the Git LFS filter's
 * process-wide credentials and cancellation controls
 *
 * Written by the libgit2 contributors
 *
 * To the extent possible under law, the author(s) have dedicated all copyright
 * and related and neighboring rights to this software to the public domain
 * worldwide. This software is distributed without any warranty.
 *
 * You should have received a copy of the CC0 Public Domain Dedication along
 * with this software. If not, see
 * <http://creativecommons.org/publicdomain/zero/1.0/>.
 */

#include "common.h"
#include "git2/sys/filter.h"

/**
 * This example demonstrates the Git LFS filter's two process-wide
 * configuration knobs:
 *
 *  - `git_lfs_credentials_set()` / `git_lfs_credentials_clear()`: the
 *    LFS batch API and object transfer requests are made over a
 *    dedicated cURL connection that bypasses libgit2's transport
 *    layer, so they are never reached by a `git_remote_callbacks`
 *    credentials callback configured on a clone or fetch. Call
 *    `git_lfs_credentials_set()` to authenticate against a private or
 *    gated LFS remote (for example, passing an access token as both
 *    username and password), and `git_lfs_credentials_clear()` once
 *    you are done with it.
 *
 *  - `git_lfs_cancel_set()` / `git_lfs_cancel_get()`: request
 *    cancellation of any in-progress or future LFS batch request,
 *    object transfer, or retry wait performed by this process.
 *
 * Given the path (relative to the repository workdir) of a file at
 * HEAD that is tracked with an LFS pointer (via a `.gitattributes`
 * "filter=lfs" rule), this command resolves the pointer to its real
 * object contents by loading and applying the "lfs" smudge filter,
 * then prints the resulting size.
 *
 * Usage: lfs <path> [--user=<username>] [--password=<password>] [--cancel]
 */

struct lfs_opts {
	const char *path;
	const char *username;
	const char *password;
	int cancel;
};

static void print_usage(void)
{
	fprintf(stderr,
		"usage: lfs <path> [options]\n"
		"Options are:\n"
		"  --user=<username>     HTTP Basic auth username for the LFS remote\n"
		"  --password=<password> HTTP Basic auth password for the LFS remote\n"
		"  --cancel               Request cancellation before resolving, to\n"
		"                         demonstrate git_lfs_cancel_set()\n");
	exit(1);
}

static void parse_options(struct lfs_opts *opts, struct args_info *args)
{
	memset(opts, 0, sizeof(*opts));

	for (args->pos = 1; args->pos < args->argc; ++args->pos) {
		char *curr = args->argv[args->pos];

		if (curr[0] != '-') {
			if (opts->path)
				print_usage();
			opts->path = curr;
		} else if (match_str_arg(&opts->username, args, "--user")) {
			continue;
		} else if (match_str_arg(&opts->password, args, "--password")) {
			continue;
		} else if (!strcmp(curr, "--cancel")) {
			opts->cancel = 1;
		} else {
			print_usage();
		}
	}

	if (!opts->path)
		print_usage();
}

/** That example's entry point */
int lg2_lfs(git_repository *repo, int argc, char **argv)
{
	struct args_info args = ARGS_INFO_INIT;
	struct lfs_opts opts;
	git_object *head_blob = NULL;
	git_filter_list *fl = NULL;
	git_buf out = GIT_BUF_INIT;
	char revspec[1024];
	int error;

	parse_options(&opts, &args);

	if (git_filter_lookup(GIT_FILTER_LFS) == NULL) {
		fprintf(stderr,
			"error: this build of libgit2 does not have the \"lfs\" "
			"filter registered (built without USE_LFS)\n");
		return -1;
	}

	/* Authenticate against a private/gated LFS remote, if credentials
	 * were supplied on the command line. */
	if (opts.username || opts.password)
		git_lfs_credentials_set(opts.username, opts.password);

	/* Demonstrate aborting a pending LFS operation: when requested, this
	 * causes the smudge filter below to fail fast instead of attempting
	 * any network transfer. */
	if (opts.cancel)
		git_lfs_cancel_set(1);

	snprintf(revspec, sizeof(revspec), "HEAD:%s", opts.path);
	if ((error = git_revparse_single(&head_blob, repo, revspec)) < 0) {
		check_lg2(error, "Resolving path at HEAD", opts.path);
		goto cleanup;
	}

	/* Resolve which filters (if any) apply to this path via the
	 * repository's `.gitattributes`, in the smudge (download)
	 * direction. */
	if ((error = git_filter_list_load(
			&fl, repo, (git_blob *)head_blob, opts.path,
			GIT_FILTER_TO_WORKTREE, GIT_FILTER_DEFAULT)) < 0) {
		check_lg2(error, "Loading filters for path", opts.path);
		goto cleanup;
	}

	if ((error = git_filter_list_apply_to_blob(
			&out, fl, (git_blob *)head_blob)) < 0) {
		check_lg2(error, "Applying lfs smudge filter to path", opts.path);
		goto cleanup;
	}

	printf("%s: resolved %" PRIuZ " bytes\n", opts.path, out.size);

cleanup:
	git_lfs_credentials_clear();
	git_lfs_cancel_set(0);
	git_buf_dispose(&out);
	git_filter_list_free(fl);
	git_object_free(head_blob);

	return error;
}
