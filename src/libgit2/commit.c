/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include "commit.h"

#include "git2/common.h"
#include "git2/object.h"
#include "git2/repository.h"
#include "git2/signature.h"
#include "git2/mailmap.h"
#include "git2/sys/commit.h"

#include "buf.h"
#include "odb.h"
#include "commit.h"
#include "signature.h"
#include "refs.h"
#include "object.h"
#include "array.h"
#include "oidarray.h"
#include "grafts.h"

bool git_commit__strict_encoding = false;

void git_commit__free(void *_commit)
{
	git_commit *commit = _commit;

	git_array_clear(commit->parent_ids);

	git_signature_free(commit->author);
	git_signature_free(commit->committer);

	git__free(commit->raw_header);
	git__free(commit->raw_message);
	git__free(commit->message);
	git__free(commit->message_encoding);
	git__free(commit->summary);
	git__free(commit->body);

	git__free(commit);
}

static bool is_utf8(const char *encoding)
{
	return !encoding || git_encoding_equal(encoding, "UTF-8");
}

/*
 * Some encodings, like UTF-7, can hide the characters that delimit a
 * signature; don't let them change the headers of a new commit.
 */
static bool has_hidden_delimiter(const char *original, const char *converted)
{
	const char *delimiters = "<>\n";

	return !strpbrk(original, delimiters) && strpbrk(converted, delimiters);
}

static int convert_text(
	char **text,
	const char *to,
	const char *from,
	git_encoding_converter *converter)
{
	git_str converted = GIT_STR_INIT;
	int error;

	if (!**text)
		return 0;

	if ((error = git_encoding_convert(&converted, converter,
			*text, strlen(*text), to, from)) < 0)
		goto done;

	/* Don't lose text that isn't a string once it's converted */
	if (!converted.size || memchr(converted.ptr, '\0', converted.size)) {
		error = GIT_EINVALID;
		goto done;
	}

	git__free(*text);
	*text = git_str_detach(&converted);

done:
	git_str_dispose(&converted);
	return error;
}

static int convert_signature_field(
	char **field,
	const char *original,
	const char *to,
	const char *from,
	git_encoding_converter *converter)
{
	int error;

	if ((error = convert_text(field, to, from, converter)) < 0)
		return error;

	return has_hidden_delimiter(original, *field) ? GIT_EINVALID : 0;
}

static int convert_signature(
	git_signature *signature,
	const git_signature *original,
	const char *to,
	const char *from,
	git_encoding_converter *converter)
{
	int error;

	if ((error = convert_signature_field(&signature->name,
			original->name, to, from, converter)) < 0)
		return error;

	return convert_signature_field(&signature->email,
		original->email, to, from, converter);
}

static int copy_text(git_commit_text *out, const git_commit *commit)
{
	memset(out, 0, sizeof(*out));

	if (git_signature_dup(&out->author, commit->author) < 0 ||
	    git_signature_dup(&out->committer, commit->committer) < 0 ||
	    (out->message = git__strdup(git_commit_message(commit))) == NULL) {
		git_commit_text_dispose(out);
		return -1;
	}

	out->encoding = commit->message_encoding;
	return 0;
}

int git_commit__text_for_rewrite(
	git_commit_text *out,
	const git_commit *commit,
	const char *encoding,
	git_encoding_converter *converter)
{
	const char *to = encoding ? encoding : "UTF-8";
	const char *from = commit->message_encoding ?
		commit->message_encoding : "UTF-8";
	int error;

	if (copy_text(out, commit) < 0)
		return -1;

	if (!git_encoding_equal(to, from) &&
	    ((error = convert_signature(out->author, commit->author, to, from, converter)) < 0 ||
	     (error = convert_signature(out->committer, commit->committer, to, from, converter)) < 0 ||
	     (error = convert_text(&out->message, to, from, converter)) < 0)) {
		git_commit_text_dispose(out);

		if (error != GIT_ENOTSUPPORTED && error != GIT_EINVALID)
			return error;

		git_error_clear();

		if (copy_text(out, commit) < 0)
			return -1;

		if (!is_utf8(encoding))
			return 0;
	}

	out->encoding = encoding;
	return 0;
}

void git_commit_text_dispose(git_commit_text *text)
{
	if (!text)
		return;

	git_signature_free(text->author);
	git_signature_free(text->committer);
	git__free(text->message);
	memset(text, 0, sizeof(*text));
}

int git_commit_create_ext_options_init(
	git_commit_create_ext_options *opts,
	unsigned int version)
{
	GIT_ASSERT_ARG(opts);

	GIT_INIT_STRUCTURE_FROM_TEMPLATE(
		opts, version, git_commit_create_ext_options,
		GIT_COMMIT_CREATE_EXT_OPTIONS_INIT);
	return 0;
}

int git_commit_create_options_init(
	git_commit_create_options *opts,
	unsigned int version)
{
	GIT_ASSERT_ARG(opts);

	GIT_INIT_STRUCTURE_FROM_TEMPLATE(
		opts, version, git_commit_create_options,
		GIT_COMMIT_CREATE_OPTIONS_INIT);
	return 0;
}

/**
 * Append to 'out' properly marking continuations when there's a newline in 'content'
 */
static int format_header_field(git_str *out, const char *field, const char *content)
{
	const char *lf;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(field);
	GIT_ASSERT_ARG(content);

	git_str_puts(out, field);
	git_str_putc(out, ' ');

	while ((lf = strchr(content, '\n')) != NULL) {
		git_str_put(out, content, lf - content);
		git_str_puts(out, "\n ");
		content = lf + 1;
	}

	git_str_puts(out, content);
	git_str_putc(out, '\n');

	return git_str_oom(out) ? -1 : 0;
}

static bool has_utf8_text(const git_commit_create_ext_options *opts)
{
	size_t i;

	if (!opts)
		return true;

	if (!is_utf8(opts->message_encoding))
		return false;

	for (i = 0; i < opts->extra_headers_len; i++) {
		if (!strcmp(opts->extra_headers[i].field, "encoding") &&
		    !is_utf8(opts->extra_headers[i].value))
			return false;
	}

	return true;
}

/*
 * Make sure that the commit, from the given position, is valid UTF-8.
 * Returns GIT_EINVALID if it's not, and we're strict about that.
 */
static int ensure_utf8(git_str *commit, size_t start)
{
	git_str valid = GIT_STR_INIT;
	size_t len = commit->size - start;
	int error;

	if ((error = git_encoding_ensure_utf8(&valid, commit->ptr + start, len)) < 0)
		goto done;

	/* Invalid bytes always get longer */
	if (valid.size == len)
		goto done;

	if (git_commit__strict_encoding) {
		git_error_set(GIT_ERROR_INVALID, "commit is not valid UTF-8, and does not have another encoding");
		error = GIT_EINVALID;
		goto done;
	}

	/*
	 * TODO: issue warning when warning API is available. Core git's
	 * warning is:
	 *
	 * Warning: commit message did not conform to UTF-8.
	 * You may want to amend it after fixing the message, or set the config
	 * variable i18n.commitEncoding to the encoding your project uses.
	 *
	 * We don't support i18n.commitEncoding, so we should suggest setting
	 * the `message_encoding` instead.
	 */

	git_str_truncate(commit, start);
	error = git_str_put(commit, valid.ptr, valid.size);

done:
	git_str_dispose(&valid);
	return error;
}

static int git_commit__create_buffer_internal(
	git_str *out,
	const git_signature *author,
	const git_signature *committer,
	const char *message,
	const git_oid *tree,
	git_array_oid_t *parents,
	const git_commit_create_ext_options *opts)
{
	size_t start, i = 0;
	const git_oid *parent;
	int error = -1;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(tree);

	start = out->size;

	if (git_object__write_oid_header(out, "tree ", tree) < 0)
		goto on_error;

	for (i = 0; i < git_array_size(*parents); i++) {
		parent = git_array_get(*parents, i);
		if (git_object__write_oid_header(out, "parent ", parent) < 0)
			goto on_error;
	}

	git_signature__writebuf(out, "author ", author);
	git_signature__writebuf(out, "committer ", committer);

	if (opts && opts->message_encoding != NULL) {
		if (format_header_field(out, "encoding",
			opts->message_encoding) < 0)
			goto on_error;
	}

	if (opts && opts->extra_headers_len) {
		for (i = 0; i < opts->extra_headers_len; i++) {
			if (format_header_field(out,
				opts->extra_headers[i].field,
				opts->extra_headers[i].value) < 0)
				goto on_error;
		}
	}

	git_str_putc(out, '\n');

	if (git_str_puts(out, message) < 0)
		goto on_error;

	if (has_utf8_text(opts) && (error = ensure_utf8(out, start)) < 0)
		goto on_error;

	return 0;

on_error:
	git_str_dispose(out);
	return error;
}

static int validate_tree_and_parents(git_array_oid_t *parents, git_repository *repo, const git_oid *tree,
	git_commit_parent_callback parent_cb, void *parent_payload,
	const git_oid *current_id, bool validate)
{
	size_t i;
	int error;
	git_oid *parent_cpy;
	const git_oid *parent;

	if (validate && !git_object__is_valid(repo, tree, GIT_OBJECT_TREE))
		return -1;

	i = 0;
	while ((parent = parent_cb(i, parent_payload)) != NULL) {
		if (validate && !git_object__is_valid(repo, parent, GIT_OBJECT_COMMIT)) {
			error = -1;
			goto on_error;
		}

		parent_cpy = git_array_alloc(*parents);
		GIT_ERROR_CHECK_ALLOC(parent_cpy);

		git_oid_cpy(parent_cpy, parent);
		i++;
	}

	if (current_id && (parents->size == 0 || git_oid_cmp(current_id, git_array_get(*parents, 0)))) {
		git_error_set(GIT_ERROR_OBJECT, "failed to create commit: current tip is not the first parent");
		error = GIT_EMODIFIED;
		goto on_error;
	}

	return 0;

on_error:
	git_array_clear(*parents);
	return error;
}

struct git_commitbuilder {
	git_str *contents;
};

static int git_commit__create_internal(
	git_oid *id,
	git_repository *repo,
	const git_signature *author,
	const git_signature *committer,
	const char *message,
	const git_oid *tree,
	git_commit_parent_callback parent_cb,
	void *parent_payload,
	const git_commit_create_ext_options *opts,
	bool validate)
{
	git_odb *odb;
	git_reference *ref = NULL;
	git_str buf = GIT_STR_INIT;
	const git_oid *current_id = NULL;
	git_array_oid_t parents = GIT_ARRAY_INIT;
	int error = 0;

	if (opts && opts->update_ref) {
		error = git_reference_lookup_resolved(&ref,
			repo, opts->update_ref, 10);

		if (error < 0 && error != GIT_ENOTFOUND)
			return error;
	}

	git_error_clear();

	if (ref)
		current_id = git_reference_target(ref);

	if ((error = validate_tree_and_parents(&parents, repo, tree,
		parent_cb, parent_payload, current_id, validate)) < 0)
		goto cleanup;

	if ((error = git_commit__create_buffer_internal(&buf,
		author, committer, message, tree, &parents, opts)) < 0)
		goto cleanup;

	if (opts && opts->sign) {
		git_commitbuilder builder = { &buf };

		if ((error = opts->sign(&builder, repo, buf.ptr,
			opts->payload)) < 0)
			goto cleanup;
	}

	if ((error = git_repository_odb__weakptr(&odb, repo)) < 0 ||
	    (error = git_odb__freshen(odb, tree)) < 0 ||
	    (error = git_odb_write(id, odb, buf.ptr, buf.size, GIT_OBJECT_COMMIT)) < 0)
		goto cleanup;


	if (opts && opts->update_ref != NULL) {
		error = git_reference__update_for_commit(
			repo, ref, opts->update_ref, id, "commit");
		goto cleanup;
	}

cleanup:
	git_array_clear(parents);
	git_reference_free(ref);
	git_str_dispose(&buf);
	return error;
}

int git_commit_create_from_callback(
	git_oid *id,
	git_repository *repo,
	const char *update_ref,
	const git_signature *author,
	const git_signature *committer,
	const char *message_encoding,
	const char *message,
	const git_oid *tree,
	git_commit_parent_callback parent_cb,
	void *parent_payload)
{
	git_commit_create_ext_options opts = GIT_COMMIT_CREATE_EXT_OPTIONS_INIT;

	opts.update_ref = update_ref;
	opts.message_encoding = message_encoding;

	return git_commit__create_internal(
		id, repo, author, committer, message,
		tree, parent_cb, parent_payload, &opts, true);
}

typedef struct {
	size_t total;
	va_list args;
} commit_parent_varargs;

static const git_oid *commit_parent_from_varargs(size_t curr, void *payload)
{
	commit_parent_varargs *data = payload;
	const git_commit *commit;
	if (curr >= data->total)
		return NULL;
	commit = va_arg(data->args, const git_commit *);
	return commit ? git_commit_id(commit) : NULL;
}

int git_commit_create_v(
	git_oid *id,
	git_repository *repo,
	const char *update_ref,
	const git_signature *author,
	const git_signature *committer,
	const char *message_encoding,
	const char *message,
	const git_tree *tree,
	size_t parent_count,
	...)
{
	git_commit_create_ext_options opts = GIT_COMMIT_CREATE_EXT_OPTIONS_INIT;
	commit_parent_varargs data;
	int error = 0;

	GIT_ASSERT_ARG(tree);
	GIT_ASSERT_ARG(git_tree_owner(tree) == repo);

	data.total = parent_count;
	va_start(data.args, parent_count);

	opts.update_ref = update_ref;
	opts.message_encoding = message_encoding;

	error = git_commit__create_internal(
		id, repo, author, committer, message, git_tree_id(tree),
		commit_parent_from_varargs, &data, &opts, false);

	va_end(data.args);
	return error;
}

typedef struct {
	size_t total;
	const git_oid **parents;
} commit_parent_oids;

static const git_oid *commit_parent_from_ids(size_t curr, void *payload)
{
	commit_parent_oids *data = payload;
	return (curr < data->total) ? data->parents[curr] : NULL;
}

int git_commit_create_from_ids(
	git_oid *id,
	git_repository *repo,
	const char *update_ref,
	const git_signature *author,
	const git_signature *committer,
	const char *message_encoding,
	const char *message,
	const git_oid *tree,
	size_t parent_count,
	const git_oid *parents[])
{
	git_commit_create_ext_options opts = GIT_COMMIT_CREATE_EXT_OPTIONS_INIT;
	commit_parent_oids data = { parent_count, parents };

	opts.update_ref = update_ref;
	opts.message_encoding = message_encoding;

	return git_commit__create_internal(
		id, repo, author, committer, message, tree,
		commit_parent_from_ids, &data, &opts, true);
}

typedef struct {
	size_t total;
	git_commit * const *parents;
	git_repository *repo;
} commit_parent_data;

static const git_oid *commit_parent_from_array(size_t curr, void *payload)
{
	commit_parent_data *data = payload;
	const git_commit *commit;
	if (curr >= data->total)
		return NULL;
	commit = data->parents[curr];
	if (git_commit_owner(commit) != data->repo)
		return NULL;
	return git_commit_id(commit);
}

int git_commit_create_ext(
	git_oid *id,
	git_repository *repo,
	const git_signature *author,
	const git_signature *committer,
	const char *message,
	const git_tree *tree,
	size_t parent_count,
	git_commit * const parents[],
	const git_commit_create_ext_options *opts)
{
	commit_parent_data data = { parent_count, parents, repo };

	GIT_ASSERT_ARG(tree);
	GIT_ASSERT_ARG(git_tree_owner(tree) == repo);

	return git_commit__create_internal(
		id, repo, author, committer, message, git_tree_id(tree),
		commit_parent_from_array, &data, opts, false);
}

static int append_header(
	git_str *out,
	const char *raw_content,
	const char *name,
	const char *value)
{
	const char *header_end;

	/* Identifying the end of the commit header area */
	header_end = strstr(raw_content, "\n\n");

	if (!header_end) {
		git_error_set(GIT_ERROR_INVALID, "malformed commit contents");
		return -1;
	}

	/* The header ends after the first LF */
	header_end++;

	git_str_put(out, raw_content, header_end - raw_content);

	if (format_header_field(out, name, value) < 0)
		return -1;

	git_str_puts(out, header_end);

	if (git_str_oom(out))
		return -1;

	return 0;
}

int git_commitbuilder_add_header(
	git_commitbuilder *builder,
	const char *field,
	const char *value)
{
	git_str signed_data = GIT_BUF_INIT;
	int error;

	if ((error = append_header(&signed_data, builder->contents->ptr,
		field, value)) < 0)
		goto done;

	git_str_swap(builder->contents, &signed_data);

done:
	git_str_dispose(&signed_data);
	return error;
}

int git_commit_create(
	git_oid *id,
	git_repository *repo,
	const char *update_ref,
	const git_signature *author,
	const git_signature *committer,
	const char *message_encoding,
	const char *message,
	const git_tree *tree,
	size_t parent_count,
	const git_commit *parents[])
{
	git_commit_create_ext_options opts = GIT_COMMIT_CREATE_EXT_OPTIONS_INIT;
	commit_parent_data data = { parent_count, (git_commit * const *)parents, repo };

	GIT_ASSERT_ARG(tree);
	GIT_ASSERT_ARG(git_tree_owner(tree) == repo);

	opts.update_ref = update_ref;
	opts.message_encoding = message_encoding;

	return git_commit__create_internal(
		id, repo, author, committer, message, git_tree_id(tree),
		commit_parent_from_array, &data, &opts, false);
}

static const git_oid *commit_parent_for_amend(size_t curr, void *payload)
{
	const git_commit *commit_to_amend = payload;
	if (curr >= git_array_size(commit_to_amend->parent_ids))
		return NULL;
	return git_array_get(commit_to_amend->parent_ids, curr);
}

int git_commit_amend(
	git_oid *id,
	const git_commit *commit_to_amend,
	const char *update_ref,
	const git_signature *author,
	const git_signature *committer,
	const char *message_encoding,
	const char *message,
	const git_tree *tree)
{
	git_repository *repo;
	git_oid tree_id;
	git_reference *ref = NULL;
	git_commit_create_ext_options opts = GIT_COMMIT_CREATE_EXT_OPTIONS_INIT;
	git_encoding_converter converter = GIT_ENCODING_CONVERTER_INIT;
	git_commit_text text = { NULL };
	int error;

	GIT_ASSERT_ARG(id);
	GIT_ASSERT_ARG(commit_to_amend);

	repo = git_commit_owner(commit_to_amend);

	if (!tree) {
		git_tree *old_tree;
		GIT_ERROR_CHECK_ERROR( git_commit_tree(&old_tree, commit_to_amend) );
		git_oid_cpy(&tree_id, git_tree_id(old_tree));
		git_tree_free(old_tree);
	} else {
		GIT_ASSERT_ARG(git_tree_owner(tree) == repo);
		git_oid_cpy(&tree_id, git_tree_id(tree));
	}

	if (update_ref) {
		if ((error = git_reference_lookup_resolved(&ref, repo, update_ref, 5)) < 0)
			return error;

		if (git_oid_cmp(git_commit_id(commit_to_amend), git_reference_target(ref))) {
			git_reference_free(ref);
			git_error_set(GIT_ERROR_REFERENCE, "commit to amend is not the tip of the given branch");
			return -1;
		}
	}

	if ((error = git_commit__text_for_rewrite(&text, commit_to_amend,
			message_encoding, &converter)) < 0)
		goto done;

	if (!author)
		author = text.author;
	if (!committer)
		committer = text.committer;
	if (!message) {
		message = text.message;
		message_encoding = text.encoding;
	}

	opts.message_encoding = message_encoding;

	error = git_commit__create_internal(
		id, repo, author, committer, message, &tree_id,
		commit_parent_for_amend, (void *)commit_to_amend,
		&opts, false);

	if (!error && update_ref)
		error = git_reference__update_for_commit(
			repo, ref, NULL, id, "commit");

done:
	git_commit_text_dispose(&text);
	git_encoding_converter_dispose(&converter);
	git_reference_free(ref);
	return error;
}

static int parse_signatures(
	git_signature **author,
	git_signature **committer,
	const char **buffer,
	const char *buffer_end)
{
	git_signature dummy_sig;
	int error;

	/* The author is optional; we don't need it for a quick parse */
	if (author) {
		*author = git__malloc(sizeof(git_signature));
		GIT_ERROR_CHECK_ALLOC(*author);

		if ((error = git_signature__parse(*author, buffer, buffer_end, "author ", '\n')) < 0)
			return error;
	}

	/* Some tools create multiple author fields, ignore the extra ones */
	while (!git__prefixncmp(*buffer, buffer_end - *buffer, "author ")) {
		if ((error = git_signature__parse(&dummy_sig, buffer, buffer_end, "author ", '\n')) < 0)
			return error;

		git__free(dummy_sig.name);
		git__free(dummy_sig.email);
	}

	/* Always parse the committer; we need the commit time */
	*committer = git__malloc(sizeof(git_signature));
	GIT_ERROR_CHECK_ALLOC(*committer);

	return git_signature__parse(*committer, buffer, buffer_end, "committer ", '\n');
}

/*
 * Get a signature from the raw header. Parsing a commit removes control
 * characters from its signatures, but those are a part of the text in some
 * encodings; only remove spaces.
 */
static int raw_signature(
	git_signature **out,
	const git_commit *commit,
	const char *field,
	const git_signature *parsed)
{
	const char *name, *name_end, *email, *email_end, *line_end;
	git_signature *signature;

	/* A commit that we made ourselves may not have a header */
	if (!commit->raw_header ||
	    (name = strstr(commit->raw_header, field)) == NULL)
		return git_signature_dup(out, parsed);

	name += strlen(field);
	line_end = name + strcspn(name, "\n");

	email = git__memrchr(name, '<', line_end - name);
	email_end = git__memrchr(name, '>', line_end - name);

	/* We have already parsed this */
	GIT_ASSERT(email && email_end && email < email_end);

	for (name_end = email; name < name_end && git__isspace(name_end[-1]); )
		name_end--;

	while (name < name_end && git__isspace(*name))
		name++;

	email++;

	signature = git__calloc(1, sizeof(git_signature));
	GIT_ERROR_CHECK_ALLOC(signature);

	signature->name = git__strndup(name, name_end - name);
	signature->email = git__strndup(email, email_end - email);
	signature->when = parsed->when;

	if (!signature->name || !signature->email) {
		git_signature_free(signature);
		return -1;
	}

	*out = signature;
	return 0;
}

int git_commit__raw_signatures(
	git_signature **author,
	git_signature **committer,
	const git_commit *commit)
{
	int error;

	*author = NULL;
	*committer = NULL;

	if ((error = raw_signature(author, commit,
			"\nauthor ", commit->author)) < 0 ||
	    (error = raw_signature(committer, commit,
			"\ncommitter ", commit->committer)) < 0) {
		git_signature_free(*author);
		*author = NULL;
	}

	return error;
}

/*
 * Find the end of the headers in a commit that was converted. Returns NULL
 * if the lines aren't the same as the original's: the encoding hid some of
 * the newlines, or it isn't a superset of ASCII.
 */
static const char *find_converted_header_end(
	const char *raw_header,
	const char *converted)
{
	const char *raw = raw_header, *end = converted;

	while ((raw = strchr(raw, '\n')) != NULL) {
		if ((end = strchr(end, '\n')) == NULL)
			return NULL;

		raw++;
		end++;
	}

	return (!*end || *end == '\n') ? end : NULL;
}

/*
 * Replace the text in a parsed commit with its UTF-8 version. Like core git,
 * this converts the entire commit, before it's parsed: some encodings use
 * control characters, and parsing a signature removes those.
 */
static int convert_commit(git_commit *commit, const char *data, size_t size)
{
	git_encoding_converter converter = GIT_ENCODING_CONVERTER_INIT;
	git_str converted = GIT_STR_INIT;
	git_signature *author = NULL, *committer = NULL;
	const char *buffer, *header_end;
	char *message = NULL;
	int error;

	/* The message ends at the first NUL */
	if ((error = git_encoding_convert(&converted, &converter, data,
			p_strnlen(data, size), "UTF-8", commit->message_encoding)) < 0)
		goto done;

	if (strlen(converted.ptr) != converted.size ||
	    !(header_end = find_converted_header_end(commit->raw_header, converted.ptr)) ||
	    !(buffer = strstr(converted.ptr, "\nauthor ")) ||
	    buffer >= header_end) {
		error = GIT_EINVALID;
		goto done;
	}

	buffer++;

	if ((error = parse_signatures(&author, &committer, &buffer, header_end)) < 0)
		goto done;

	if (has_hidden_delimiter(commit->author->name, author->name) ||
	    has_hidden_delimiter(commit->author->email, author->email) ||
	    has_hidden_delimiter(commit->committer->name, committer->name) ||
	    has_hidden_delimiter(commit->committer->email, committer->email)) {
		error = GIT_EINVALID;
		goto done;
	}

	message = git__strdup(*header_end ? header_end + 1 : "");
	GIT_ERROR_CHECK_ALLOC(message);

	/* Some versions of iconv lose text, instead of failing */
	if (!*message && *commit->raw_message) {
		error = GIT_EINVALID;
		goto done;
	}

	git_signature_free(commit->author);
	git_signature_free(commit->committer);
	git__free(commit->message_encoding);

	commit->author = author;
	commit->committer = committer;
	commit->message = message;
	commit->message_encoding = NULL;

	author = committer = NULL;
	message = NULL;

done:
	/* Like core git, use the original when it can't be converted */
	if (error == GIT_ENOTSUPPORTED || error == GIT_EINVALID) {
		git_error_clear();
		error = 0;
	}

	git__free(message);
	git_signature_free(author);
	git_signature_free(committer);
	git_str_dispose(&converted);
	git_encoding_converter_dispose(&converter);
	return error;
}

static int commit_parse(
	git_commit *commit,
	const char *data,
	size_t size,
	git_commit__parse_options *opts)
{
	const char *buffer_start = data, *buffer;
	const char *buffer_end = buffer_start + size;
	git_oid parent_id;
	size_t header_len;
	int error;

	GIT_ASSERT_ARG(commit);
	GIT_ASSERT_ARG(data);
	GIT_ASSERT_ARG(opts);

	buffer = buffer_start;

	/* Allocate for one, which will allow not to realloc 90% of the time  */
	git_array_init_to_size(commit->parent_ids, 1);
	GIT_ERROR_CHECK_ARRAY(commit->parent_ids);

	/* The tree is always the first field */
	if (!(opts->flags & GIT_COMMIT_PARSE_QUICK)) {
		if (git_object__parse_oid_header(&commit->tree_id,
				&buffer, buffer_end, "tree ",
				opts->oid_type) < 0)
			goto bad_buffer;
	} else {
		size_t tree_len = strlen("tree ") + git_oid_hexsize(opts->oid_type) + 1;

		if (buffer + tree_len > buffer_end)
			goto bad_buffer;
		buffer += tree_len;
	}

	while (git_object__parse_oid_header(&parent_id,
			&buffer, buffer_end, "parent ",
			opts->oid_type) == 0) {
		git_oid *new_id = git_array_alloc(commit->parent_ids);
		GIT_ERROR_CHECK_ALLOC(new_id);

		git_oid_cpy(new_id, &parent_id);
	}

	if ((error = parse_signatures(
			(opts->flags & GIT_COMMIT_PARSE_QUICK) ? NULL : &commit->author,
			&commit->committer, &buffer, buffer_end)) < 0)
		return error;

	if (opts && opts->flags & GIT_COMMIT_PARSE_QUICK)
		return 0;

	/* Parse add'l header entries */
	while (buffer < buffer_end) {
		const char *eoln = buffer;
		if (buffer[-1] == '\n' && buffer[0] == '\n')
			break;

		while (eoln < buffer_end && *eoln != '\n')
			++eoln;

		if (git__prefixncmp(buffer, buffer_end - buffer, "encoding ") == 0) {
			buffer += strlen("encoding ");

			commit->message_encoding = git__strndup(buffer, eoln - buffer);
			GIT_ERROR_CHECK_ALLOC(commit->message_encoding);
		}

		if (eoln < buffer_end && *eoln == '\n')
			++eoln;
		buffer = eoln;
	}

	header_len = buffer - buffer_start;
	commit->raw_header = git__strndup(buffer_start, header_len);
	GIT_ERROR_CHECK_ALLOC(commit->raw_header);

	/* point "buffer" to data after header, +1 for the final LF */
	buffer = buffer_start + header_len + 1;

	/* extract commit message */
	if (buffer <= buffer_end)
		commit->raw_message = git__strndup(buffer, buffer_end - buffer);
	else
		commit->raw_message = git__strdup("");
	GIT_ERROR_CHECK_ALLOC(commit->raw_message);

	if (!is_utf8(commit->message_encoding))
		return convert_commit(commit, data, size);

	git__free(commit->message_encoding);
	commit->message_encoding = NULL;
	return 0;

bad_buffer:
	git_error_set(GIT_ERROR_OBJECT, "failed to parse bad commit object");
	return GIT_EINVALID;
}

int git_commit__parse(
	void *commit,
	git_odb_object *odb_obj,
	git_oid_t oid_type)
{
	git_commit__parse_options parse_options = {0};
	parse_options.oid_type = oid_type;

	return git_commit__parse_ext(commit, odb_obj, &parse_options);
}

int git_commit__parse_raw(
	void *commit,
	const char *data,
	size_t size,
	git_oid_t oid_type)
{
	git_commit__parse_options parse_options = {0};
	parse_options.oid_type = oid_type;

	return commit_parse(commit, data, size, &parse_options);
}

static int assign_commit_parents_from_graft(git_commit *commit, git_commit_graft *graft) {
	size_t idx;
	git_oid *oid;

	git_array_clear(commit->parent_ids);
	git_array_init_to_size(commit->parent_ids, git_array_size(graft->parents));
	git_array_foreach(graft->parents, idx, oid) {
		git_oid *id = git_array_alloc(commit->parent_ids);
		GIT_ERROR_CHECK_ALLOC(id);

		git_oid_cpy(id, oid);
	}

	return 0;
}

int git_commit__parse_ext(
	git_commit *commit,
	git_odb_object *odb_obj,
	git_commit__parse_options *parse_opts)
{
	git_repository *repo = git_object_owner((git_object *)commit);
	git_commit_graft *graft;
	int error;

	if ((error = commit_parse(commit, git_odb_object_data(odb_obj),
				  git_odb_object_size(odb_obj), parse_opts)) < 0)
		return error;

	/* Perform necessary grafts */
	if (git_grafts_get(&graft, repo->grafts, git_odb_object_id(odb_obj)) != 0 &&
		git_grafts_get(&graft, repo->shallow_grafts, git_odb_object_id(odb_obj)) != 0)
		return 0;

	return assign_commit_parents_from_graft(commit, graft);
}

#define GIT_COMMIT_GETTER(_rvalue, _name, _return, _invalid) \
	_rvalue git_commit_##_name(const git_commit *commit) \
	{\
		GIT_ASSERT_ARG_WITH_RETVAL(commit, _invalid); \
		return _return; \
	}

GIT_COMMIT_GETTER(const git_signature *, author, commit->author, NULL)
GIT_COMMIT_GETTER(const git_signature *, committer, commit->committer, NULL)
GIT_COMMIT_GETTER(const char *, message_raw, commit->raw_message, NULL)
GIT_COMMIT_GETTER(const char *, message_encoding, commit->message_encoding, NULL)
GIT_COMMIT_GETTER(const char *, raw_header, commit->raw_header, NULL)
GIT_COMMIT_GETTER(git_time_t, time, commit->committer->when.time, INT64_MIN)
GIT_COMMIT_GETTER(int, time_offset, commit->committer->when.offset, -1)
GIT_COMMIT_GETTER(unsigned int, parentcount, (unsigned int)git_array_size(commit->parent_ids), 0)
GIT_COMMIT_GETTER(const git_oid *, tree_id, &commit->tree_id, NULL)

const char *git_commit_message(const git_commit *commit)
{
	const char *message;

	GIT_ASSERT_ARG_WITH_RETVAL(commit, NULL);

	message = commit->message ? commit->message : commit->raw_message;

	/* trim leading newlines */
	while (*message && *message == '\n')
		++message;

	return message;
}

int git_commit__message_summary(git_str *out, const char *message)
{
	const char *msg, *space, *next;
	bool space_contains_newline = false;

	for (msg = message, space = NULL; *msg; ++msg) {
		char next_character = msg[0];
		/* stop processing at the end of the first paragraph */
		if (next_character == '\n') {
			if (!msg[1])
				break;
			if (msg[1] == '\n')
				break;
			/* stop processing if next line contains only whitespace */
			next = msg + 1;
			while (*next && git__isspace_nonlf(*next)) {
				++next;
			}
			if (!*next || *next == '\n')
				break;
		}
		/* record the beginning of contiguous whitespace runs */
		if (git__isspace(next_character)) {
			if(space == NULL) {
				space = msg;
				space_contains_newline = false;
			}
			space_contains_newline |= next_character == '\n';
		}
		/* the next character is non-space */
		else {
			/* process any recorded whitespace */
			if (space) {
				if(space_contains_newline)
					git_str_putc(out, ' '); /* if the space contains a newline, collapse to ' ' */
				else
					git_str_put(out, space, (msg - space)); /* otherwise copy it */
				space = NULL;
			}
			/* copy the next character */
			git_str_putc(out, next_character);
		}
	}

	return git_str_oom(out) ? -1 : 0;
}

const char *git_commit_summary(git_commit *commit)
{
	git_str summary = GIT_STR_INIT;

	GIT_ASSERT_ARG_WITH_RETVAL(commit, NULL);

	if (!commit->summary) {
		git_commit__message_summary(&summary, git_commit_message(commit));

		commit->summary = git_str_detach(&summary);
		if (!commit->summary)
			commit->summary = git__strdup("");
	}

	return commit->summary;
}

int git_commit__message_body(git_str *out, const char *message)
{
	const char *msg, *end;

	/* search for end of summary */
	for (msg = message; *msg; ++msg)
		if (msg[0] == '\n' && (!msg[1] || msg[1] == '\n'))
			break;

	/* trim leading and trailing whitespace */
	for (; *msg; ++msg)
		if (!git__isspace(*msg))
			break;
	for (end = msg + strlen(msg) - 1; msg <= end; --end)
		if (!git__isspace(*end))
			break;

	if (*msg)
		git_str_put(out, msg, end - msg + 1);

	return git_str_oom(out) ? -1 : 0;
}

const char *git_commit_body(git_commit *commit)
{
	git_str body = GIT_STR_INIT;

	GIT_ASSERT_ARG_WITH_RETVAL(commit, NULL);

	if (!commit->body) {
		git_commit__message_body(&body, git_commit_message(commit));

		/* this is NULL when there's no body */
		commit->body = git_str_detach(&body);
	}

	return commit->body;
}

int git_commit_tree(git_tree **tree_out, const git_commit *commit)
{
	GIT_ASSERT_ARG(commit);
	return git_tree_lookup(tree_out, commit->object.repo, &commit->tree_id);
}

const git_oid *git_commit_parent_id(
	const git_commit *commit, unsigned int n)
{
	GIT_ASSERT_ARG_WITH_RETVAL(commit, NULL);

	return git_array_get(commit->parent_ids, n);
}

int git_commit_parent(
	git_commit **parent, const git_commit *commit, unsigned int n)
{
	const git_oid *parent_id;
	GIT_ASSERT_ARG(commit);

	parent_id = git_commit_parent_id(commit, n);
	if (parent_id == NULL) {
		git_error_set(GIT_ERROR_INVALID, "parent %u does not exist", n);
		return GIT_ENOTFOUND;
	}

	return git_commit_lookup(parent, commit->object.repo, parent_id);
}

int git_commit_nth_gen_ancestor(
	git_commit **ancestor,
	const git_commit *commit,
	unsigned int n)
{
	git_commit *current, *parent = NULL;
	int error;

	GIT_ASSERT_ARG(ancestor);
	GIT_ASSERT_ARG(commit);

	if (git_commit_dup(&current, (git_commit *)commit) < 0)
		return -1;

	if (n == 0) {
		*ancestor = current;
		return 0;
	}

	while (n--) {
		error = git_commit_parent(&parent, current, 0);

		git_commit_free(current);

		if (error < 0)
			return error;

		current = parent;
	}

	*ancestor = parent;
	return 0;
}

int git_commit_header_field(
	git_buf *out,
	const git_commit *commit,
	const char *field)
{
	GIT_BUF_WRAP_PRIVATE(out, git_commit__header_field, commit, field);
}

int git_commit__header_field(
	git_str *out,
	const git_commit *commit,
	const char *field)
{
	const char *eol, *buf = commit->raw_header;

	git_str_clear(out);

	while ((eol = strchr(buf, '\n'))) {
		/* We can skip continuations here */
		if (buf[0] == ' ') {
			buf = eol + 1;
			continue;
		}

		/* Skip until we find the field we're after */
		if (git__prefixcmp(buf, field)) {
			buf = eol + 1;
			continue;
		}

		buf += strlen(field);
		/* Check that we're not matching a prefix but the field itself */
		if (buf[0] != ' ') {
			buf = eol + 1;
			continue;
		}

		buf++; /* skip the SP */

		git_str_put(out, buf, eol - buf);
		if (git_str_oom(out))
			goto oom;

		/* If the next line starts with SP, it's multi-line, we must continue */
		while (eol[1] == ' ') {
			git_str_putc(out, '\n');
			buf = eol + 2;
			eol = strchr(buf, '\n');
			if (!eol)
				goto malformed;

			git_str_put(out, buf, eol - buf);
		}

		if (git_str_oom(out))
			goto oom;

		return 0;
	}

	git_error_set(GIT_ERROR_OBJECT, "no such field '%s'", field);
	return GIT_ENOTFOUND;

malformed:
	git_error_set(GIT_ERROR_OBJECT, "malformed header");
	return -1;
oom:
	git_error_set_oom();
	return -1;
}

int git_commit_extract_signature(
	git_buf *signature_out,
	git_buf *signed_data_out,
	git_repository *repo,
	git_oid *commit_id,
	const char *field)
{
	git_str signature = GIT_STR_INIT, signed_data = GIT_STR_INIT;
	int error;

	if ((error = git_buf_tostr(&signature, signature_out)) < 0 ||
	    (error = git_buf_tostr(&signed_data, signed_data_out)) < 0 ||
	    (error = git_commit__extract_signature(&signature, &signed_data, repo, commit_id, field)) < 0 ||
	    (error = git_buf_fromstr(signature_out, &signature)) < 0 ||
	    (error = git_buf_fromstr(signed_data_out, &signed_data)) < 0)
		goto done;

done:
	git_str_dispose(&signature);
	git_str_dispose(&signed_data);
	return error;
}

int git_commit__extract_signature(
	git_str *signature,
	git_str *signed_data,
	git_repository *repo,
	git_oid *commit_id,
	const char *field)
{
	git_odb_object *obj;
	git_odb *odb;
	const char *buf;
	const char *h, *eol;
	int error;

	git_str_clear(signature);
	git_str_clear(signed_data);

	if (!field)
		field = "gpgsig";

	if ((error = git_repository_odb__weakptr(&odb, repo)) < 0)
		return error;

	if ((error = git_odb_read(&obj, odb, commit_id)) < 0)
		return error;

	if (obj->cached.type != GIT_OBJECT_COMMIT) {
		git_error_set(GIT_ERROR_INVALID, "the requested type does not match the type in the ODB");
		error = GIT_ENOTFOUND;
		goto cleanup;
	}

	buf = git_odb_object_data(obj);

	while ((h = strchr(buf, '\n')) && h[1] != '\0') {
		h++;
		if (git__prefixcmp(buf, field)) {
			if (git_str_put(signed_data, buf, h - buf) < 0)
				return -1;

			buf = h;
			continue;
		}

		h = buf;
		h += strlen(field);
		eol = strchr(h, '\n');
		if (h[0] != ' ') {
			buf = h;
			continue;
		}
		if (!eol)
			goto malformed;

		h++; /* skip the SP */

		git_str_put(signature, h, eol - h);
		if (git_str_oom(signature))
			goto oom;

		/* If the next line starts with SP, it's multi-line, we must continue */
		while (eol[1] == ' ') {
			git_str_putc(signature, '\n');
			h = eol + 2;
			eol = strchr(h, '\n');
			if (!eol)
				goto malformed;

			git_str_put(signature, h, eol - h);
		}

		if (git_str_oom(signature))
			goto oom;

		error = git_str_puts(signed_data, eol+1);
		git_odb_object_free(obj);
		return error;
	}

	git_error_set(GIT_ERROR_OBJECT, "this commit is not signed");
	error = GIT_ENOTFOUND;
	goto cleanup;

malformed:
	git_error_set(GIT_ERROR_OBJECT, "malformed header");
	error = -1;
	goto cleanup;
oom:
	git_error_set_oom();
	error = -1;
	goto cleanup;

cleanup:
	git_odb_object_free(obj);
	git_str_clear(signature);
	git_str_clear(signed_data);
	return error;
}

int git_commit_create_buffer(
	git_buf *out,
	git_repository *repo,
	const git_signature *author,
	const git_signature *committer,
	const char *message_encoding,
	const char *message,
	const git_tree *tree,
	size_t parent_count,
	const git_commit *parents[])
{
	GIT_BUF_WRAP_PRIVATE(out, git_commit__create_buffer, repo,
	                     author, committer, message_encoding, message,
	                     tree, parent_count, parents);
}

int git_commit__create_buffer(
	git_str *out,
	git_repository *repo,
	const git_signature *author,
	const git_signature *committer,
	const char *message_encoding,
	const char *message,
	const git_tree *tree,
	size_t parent_count,
	const git_commit *parents[])
{
	int error;
	commit_parent_data data = { parent_count, (git_commit * const *)parents, repo };
	git_array_oid_t parents_arr = GIT_ARRAY_INIT;
	const git_oid *tree_id;
	git_commit_create_ext_options opts = GIT_COMMIT_CREATE_EXT_OPTIONS_INIT;

	GIT_ASSERT_ARG(tree);
	GIT_ASSERT_ARG(git_tree_owner(tree) == repo);

	tree_id = git_tree_id(tree);

	if ((error = validate_tree_and_parents(&parents_arr, repo, tree_id, commit_parent_from_array, &data, NULL, true)) < 0)
		return error;

	opts.message_encoding = message_encoding;

	error = git_commit__create_buffer_internal(
		out, author, committer, message, tree_id,
		&parents_arr, &opts);

	git_array_clear(parents_arr);
	return error;
}

static const git_oid *commit_parent_from_commit(size_t n, void *payload)
{
	const git_commit *commit = (const git_commit *) payload;

	return git_array_get(commit->parent_ids, n);
}

int git_commit_create_with_signature(
	git_oid *out,
	git_repository *repo,
	const char *commit_content,
	const char *signature,
	const char *signature_field)
{
	git_odb *odb;
	git_str signed_content = GIT_STR_INIT;
	git_commit *parsed;
	git_array_oid_t parents = GIT_ARRAY_INIT;
	git_commit__parse_options parse_opts = {0};
	size_t commit_content_len;
	int error = 0;

	GIT_ASSERT_ARG(out);
	GIT_ASSERT_ARG(repo);
	GIT_ASSERT_ARG(commit_content);

	if (!signature_field)
		signature_field = "gpgsig";

	commit_content_len = strlen(commit_content);;

	parse_opts.oid_type = repo->oid_type;

	/* The first step is to verify that all the tree and parents exist */
	parsed = git__calloc(1, sizeof(git_commit));
	GIT_ERROR_CHECK_ALLOC(parsed);

	if (commit_parse(parsed, commit_content, commit_content_len, &parse_opts) < 0) {
		error = -1;
		goto cleanup;
	}

	if ((error = validate_tree_and_parents(&parents, repo, &parsed->tree_id, commit_parent_from_commit, parsed, NULL, true)) < 0)
		goto cleanup;

	git_array_clear(parents);

	if (signature) {
		if ((error = append_header(&signed_content,
			commit_content, signature_field, signature)) < 0)
			goto cleanup;

		commit_content = signed_content.ptr;
		commit_content_len = signed_content.size;
	}

	if ((error = git_repository_odb__weakptr(&odb, repo)) < 0)
		goto cleanup;

	if ((error = git_odb_write(out, odb, commit_content,
		commit_content_len, GIT_OBJECT_COMMIT)) < 0)
		goto cleanup;

cleanup:
	git_commit__free(parsed);
	git_str_dispose(&signed_content);
	return error;
}

static int check_for_empty_commit(
	git_repository *repo, const git_tree *tree, git_index *index)
{
	git_diff *diff = NULL;
	git_tree *head_tree = NULL;
	int error = -1;

	error = git_repository_head_tree(&head_tree, repo);

	if (error && error != GIT_EUNBORNBRANCH)
		goto done;

	/*
	 * TODO: stop comparison on first delta
	 * TODO: stop casting away constness
	 */
	if (tree)
		error = git_diff_tree_to_tree(&diff, repo, head_tree, (git_tree *)tree, NULL);
	else
		error = git_diff_tree_to_index(&diff, repo, head_tree, index, NULL);

	if (error < 0)
		goto done;

	if (git_diff_num_deltas(diff) == 0) {
		git_error_set(GIT_ERROR_REPOSITORY,
			"no changes are staged for commit");
		error = GIT_EUNCHANGED;
		goto done;
	}

done:
	git_diff_free(diff);
	git_tree_free(head_tree);

	return error;
}

static void init_ext_options(
	git_commit_create_ext_options *ext_opts,
	const git_commit_create_options *create_opts)
{
	if (!create_opts)
		return;

	ext_opts->message_encoding = create_opts->message_encoding;
	ext_opts->extra_headers = create_opts->extra_headers;
	ext_opts->extra_headers_len = create_opts->extra_headers_len;
	ext_opts->sign = create_opts->sign;
	ext_opts->payload = create_opts->payload;
}

static int create_from_tree(
	git_oid *out,
	git_repository *repo,
	const git_tree *tree,
	const char *message,
	const git_commit_create_options *opts)
{
	git_signature *default_signature = NULL;
	const git_signature *author, *committer;
	git_commitarray parents = { 0 };
	git_commit_create_ext_options ext_opts = GIT_COMMIT_CREATE_EXT_OPTIONS_INIT;
	int error = -1;

	init_ext_options(&ext_opts, opts);
	ext_opts.update_ref = "HEAD";

	author = opts ? opts->author : NULL;
	committer = opts ? opts->committer : NULL;

	if (!author || !committer) {
		if (git_signature_default(&default_signature, repo) < 0)
			goto done;

		if (!author)
			author = default_signature;

		if (!committer)
			committer = default_signature;
	}

	if (git_repository_commit_parents(&parents, repo) < 0)
		goto done;

	error = git_commit_create_ext(out, repo, author, committer,
			message, tree, parents.count,
			parents.commits, &ext_opts);

done:
	git_commitarray_dispose(&parents);
	git_signature_free(default_signature);

	return error;
}

int git_commit_create_from_stage(
	git_oid *out,
	git_repository *repo,
	const char *message,
	const git_commit_create_options *given_opts)
{
	git_commit_create_options opts = GIT_COMMIT_CREATE_OPTIONS_INIT;
	git_index *index = NULL;
	git_oid tree_id;
	git_tree *tree = NULL;
	int error = -1;

	GIT_ASSERT_ARG(out && repo && message);

	if (given_opts)
		memcpy(&opts, given_opts, sizeof(git_commit_create_options));

	if (git_repository_index(&index, repo) < 0)
		goto done;

	if (!opts.allow_empty_commit &&
	    (error = check_for_empty_commit(repo, NULL, index)) < 0)
		goto done;

	if (git_index_write_tree(&tree_id, index) < 0 ||
	    git_tree_lookup(&tree, repo, &tree_id) < 0) {
		error = -1;
		goto done;
	}

	error = create_from_tree(out, repo, tree, message, &opts);

done:
	git_tree_free(tree);
	git_index_free(index);
	return error;
}

int git_commit_create_from_tree(
	git_oid *out,
	git_repository *repo,
	const git_tree *tree,
	const char *message,
	const git_commit_create_options *given_opts)
{
	git_commit_create_options opts = GIT_COMMIT_CREATE_OPTIONS_INIT;

	GIT_ASSERT_ARG(out && repo && tree && message);

	if (given_opts)
		memcpy(&opts, given_opts, sizeof(git_commit_create_options));

	if (!opts.allow_empty_commit &&
	    check_for_empty_commit(repo, tree, NULL) < 0)
		return -1;

	return create_from_tree(out, repo, tree, message, &opts);
}

int git_commit_amend_from_stage(
	git_oid *out,
	git_repository *repo,
	const char *message,
	const git_commit_create_options *opts)
{
	git_index *index = NULL;
	git_oid tree_id;
	git_tree *tree = NULL;
	int error = 0;

	GIT_ASSERT_ARG(out && repo);

	if (git_repository_index(&index, repo) < 0 ||
	    git_index_write_tree(&tree_id, index) < 0 ||
	    git_tree_lookup(&tree, repo, &tree_id) < 0) {
		error = -1;
		goto done;
	}

	error = git_commit_amend_from_tree(out, repo, tree, message, opts);

done:
	git_tree_free(tree);
	git_index_free(index);
	return error;
}

int git_commit_amend_from_tree(
	git_oid *out,
	git_repository *repo,
	const git_tree *tree,
	const char *given_message,
	const git_commit_create_options *opts)
{
	git_commit_create_ext_options ext_opts = GIT_COMMIT_CREATE_EXT_OPTIONS_INIT;
	git_reference *head_ref = NULL;
	git_commit *head_commit = NULL;
	git_signature *new_committer = NULL;
	git_encoding_converter converter = GIT_ENCODING_CONVERTER_INIT;
	git_commit_text text = { NULL };
	const git_signature *author, *committer;
	const char *message;
	int error;

	GIT_ASSERT_ARG(out && repo && tree);

	init_ext_options(&ext_opts, opts);

	if ((error = git_repository_head(&head_ref, repo)) < 0 ||
	    (error = git_reference_peel((git_object **)&head_commit, head_ref, GIT_OBJECT_COMMIT)) < 0 ||
	    (error = git_commit__text_for_rewrite(&text, head_commit,
			ext_opts.message_encoding, &converter)) < 0)
		goto done;

	if (opts && opts->author) {
		author = opts->author;
	} else {
		author = text.author;
	}

	if (opts && opts->committer) {
		committer = opts->committer;
	} else {
		if ((error = git_signature_default(&new_committer, repo)) < 0)
			goto done;

		committer = new_committer;
	}

	if (given_message) {
		message = given_message;
	} else {
		message = text.message;
		ext_opts.message_encoding = text.encoding;
	}

	error = git_commit__create_internal(
		out, repo, author, committer, message, git_tree_id(tree),
		commit_parent_for_amend, (void *)head_commit, &ext_opts,
		false);

	if (!error)
		error = git_reference__update_for_commit(
			repo, head_ref, NULL, out, "commit");

done:
	git_commit_text_dispose(&text);
	git_encoding_converter_dispose(&converter);
	git_signature_free(new_committer);
	git_commit_free(head_commit);
	git_reference_free(head_ref);

	return error;
}


int git_commit_committer_with_mailmap(
	git_signature **out, const git_commit *commit, const git_mailmap *mailmap)
{
	GIT_ASSERT_ARG(commit);
	return git_mailmap_resolve_signature(out, mailmap, commit->committer);
}

int git_commit_author_with_mailmap(
	git_signature **out, const git_commit *commit, const git_mailmap *mailmap)
{
	GIT_ASSERT_ARG(commit);
	return git_mailmap_resolve_signature(out, mailmap, commit->author);
}

void git_commitarray_dispose(git_commitarray *array)
{
	size_t i;

	if (array == NULL)
		return;

	for (i = 0; i < array->count; i++)
		git_commit_free(array->commits[i]);

	git__free((git_commit **)array->commits);

	memset(array, 0, sizeof(*array));
}
