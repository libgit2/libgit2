#include "blame_helpers.h"

void hunk_message(size_t idx, const git_blame_hunk *hunk, const char *fmt, ...)
{
	va_list arglist;

	printf("Hunk %"PRIuZ" (line %"PRIuZ" +%"PRIuZ"): ", idx,
			hunk->final_start_line_number, hunk->lines_in_hunk-1);

	va_start(arglist, fmt);
	vprintf(fmt, arglist);
	va_end(arglist);

	printf("\n");
}

void check_blame_hunk_index(git_repository *repo, git_blame *blame, size_t idx,
		size_t start_line, size_t len, char boundary, const char *commit_id, const char *orig_path)
{
	char expected[GIT_OID_SHA1_HEXSIZE+1] = {0}, actual[GIT_OID_SHA1_HEXSIZE+1] = {0};
	const git_blame_hunk *hunk = git_blame_hunk_byindex(blame, idx);
	cl_assert(hunk);

	if (!strncmp(commit_id, "0000", 4)) {
		strcpy(expected, "0000000000000000000000000000000000000000");
	} else {
		git_object *obj;
		cl_git_pass(git_revparse_single(&obj, repo, commit_id));
		git_oid_fmt(expected, git_object_id(obj));
		git_object_free(obj);
	}

	if (hunk->final_start_line_number != start_line) {
		hunk_message(idx, hunk, "mismatched start line number: expected %"PRIuZ", got %"PRIuZ,
				start_line, hunk->final_start_line_number);
	}
	cl_assert_equal_i(hunk->final_start_line_number, start_line);

	if (hunk->lines_in_hunk != len) {
		hunk_message(idx, hunk, "mismatched line count: expected %"PRIuZ", got %"PRIuZ,
				len, hunk->lines_in_hunk);
	}
	cl_assert_equal_i(hunk->lines_in_hunk, len);

	git_oid_fmt(actual, &hunk->final_commit_id);
	if (strcmp(expected, actual)) {
		hunk_message(idx, hunk, "has mismatched original id (got %s, expected %s)\n",
				actual, expected);
	}
	cl_assert_equal_s(actual, expected);
	cl_assert_equal_oid(&hunk->final_commit_id, &hunk->orig_commit_id);


	if (strcmp(hunk->orig_path, orig_path)) {
		hunk_message(idx, hunk, "has mismatched original path (got '%s', expected '%s')\n",
				hunk->orig_path, orig_path);
	}
	cl_assert_equal_s(hunk->orig_path, orig_path);

	if (hunk->boundary != boundary) {
		hunk_message(idx, hunk, "doesn't match boundary flag (got %d, expected %d)\n",
				hunk->boundary, boundary);
	}
	cl_assert_equal_i(boundary, hunk->boundary);
}



void blame_commit_file(
	git_oid *out,
	git_repository *repo,
	const char *content,
	git_filemode_t mode,
	int64_t time,
	const git_oid *parent_ids,
	size_t parent_count)
{
	blame_commit_path(out, repo, "f", content, mode, time,
		parent_ids, parent_count);
}

void blame_commit_path(
	git_oid *out,
	git_repository *repo,
	const char *path,
	const char *content,
	git_filemode_t mode,
	int64_t time,
	const git_oid *parent_ids,
	size_t parent_count)
{
	blame_file file;

	file.path = path;
	file.content = content;
	file.mode = mode;

	blame_commit_files(out, repo, &file, 1, time, parent_ids, parent_count);
}

void blame_commit_files(
	git_oid *out,
	git_repository *repo,
	const blame_file *files,
	size_t file_count,
	int64_t time,
	const git_oid *parent_ids,
	size_t parent_count)
{
	git_treebuilder *tb;
	git_oid blob_id, tree_id;
	git_tree *tree;
	git_signature *sig;
	const git_commit *parents[2] = { NULL, NULL };
	git_commit *owned[2] = { NULL, NULL };
	size_t i;

	cl_assert(parent_count <= 2);

	cl_git_pass(git_treebuilder_new(&tb, repo, NULL));

	for (i = 0; i < file_count; i++) {
		cl_git_pass(git_blob_create_from_buffer(&blob_id, repo,
			files[i].content, strlen(files[i].content)));
		cl_git_pass(git_treebuilder_insert(NULL, tb, files[i].path,
			&blob_id, files[i].mode ? files[i].mode : GIT_FILEMODE_BLOB));
	}

	cl_git_pass(git_treebuilder_write(&tree_id, tb));
	git_treebuilder_free(tb);
	cl_git_pass(git_tree_lookup(&tree, repo, &tree_id));

	for (i = 0; i < parent_count; i++) {
		cl_git_pass(git_commit_lookup(&owned[i], repo, &parent_ids[i]));
		parents[i] = owned[i];
	}

	cl_git_pass(git_signature_new(&sig, "t", "t@example.com", time, 0));
	cl_git_pass(git_commit_create(out, repo, NULL, sig, sig, NULL,
		"commit", tree, parent_count, parents));

	git_signature_free(sig);
	git_tree_free(tree);
	for (i = 0; i < parent_count; i++)
		git_commit_free(owned[i]);
}
