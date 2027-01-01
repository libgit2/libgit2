/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_commit_h__
#define INCLUDE_commit_h__

#include "common.h"

#include "git2/commit.h"
#include "tree.h"
#include "repository.h"
#include "array.h"
#include "encoding.h"

#include <time.h>

/* Reject invalid UTF-8 in new commits, instead of treating it as Latin-1 */
extern bool git_commit__strict_encoding;

struct git_commit {
	git_object object;

	git_array_t(git_oid) parent_ids;
	git_oid tree_id;

	git_signature *author;
	git_signature *committer;

	char *message_encoding;
	char *raw_message;
	char *raw_header;

	char *summary;
	char *body;
};

/* The text in a commit, in a single encoding. */
typedef struct {
	git_signature *author;
	git_signature *committer;

	/* The message, without any leading newlines */
	char *message;

	/* The name of the encoding, or NULL for UTF-8; this is not owned */
	const char *encoding;
} git_commit_text;

typedef struct {
	git_oid_t oid_type;
	unsigned int flags;
} git_commit__parse_options;

typedef enum {
	/** Only parse parents and committer info */
	GIT_COMMIT_PARSE_QUICK = (1 << 0)
} git_commit__parse_flags;

int git_commit__header_field(
	git_str *out,
	const git_commit *commit,
	const char *field);

int git_commit__extract_signature(
	git_str *signature,
	git_str *signed_data,
	git_repository *repo,
	git_oid *commit_id,
	const char *field);

int git_commit__create_buffer(
	git_str *out,
	git_repository *repo,
	const git_signature *author,
	const git_signature *committer,
	const char *message_encoding,
	const char *message,
	const git_tree *tree,
	size_t parent_count,
	const git_commit *parents[]);

int git_commit__parse(
	void *commit,
	git_odb_object *obj,
	git_oid_t oid_type);

int git_commit__parse_raw(
	void *commit,
	const char *data,
	size_t size,
	git_oid_t oid_type);

int git_commit__parse_ext(
	git_commit *commit,
	git_odb_object *odb_obj,
	git_commit__parse_options *parse_opts);

/*
 * Copy a commit's text, and convert it to the given encoding, or to UTF-8
 * if that's NULL. A commit that does not name its encoding is expected to
 * be UTF-8. Like core git, when any of the text cannot be converted, all of
 * it is left as it is in the commit; `out->encoding` is the encoding that
 * the text is really in. The commit and the name of the encoding must
 * outlive the text.
 */
int git_commit__text(
	git_commit_text *out,
	const git_commit *commit,
	const char *encoding,
	git_encoding_converter *converter);

/*
 * Get a commit's text to write it in a new commit, in the given encoding,
 * or in UTF-8 if that's NULL. This is like `git_commit__text`, but when the
 * text cannot be converted to UTF-8, its original encoding is forgotten:
 * creating a commit fixes (or rejects) any text that is not valid UTF-8.
 */
int git_commit__text_for_rewrite(
	git_commit_text *out,
	const git_commit *commit,
	const char *encoding,
	git_encoding_converter *converter);

void git_commit_text_dispose(git_commit_text *text);

/* Get the summary (the first paragraph, on a single line) of a message. */
int git_commit__message_summary(git_str *out, const char *message);

/* Get the body (everything after the first paragraph) of a message. */
int git_commit__message_body(git_str *out, const char *message);

/*
 * Append a commit's summary, converted to UTF-8, to use it in some other
 * text. Like core git, this is the original text if it can't be converted.
 */
int git_commit__utf8_summary(git_str *out, const git_commit *commit);

void git_commit__free(void *commit);

#endif
