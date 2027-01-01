/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */

#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

#include "array.h"
#include "common.h"
#include "git2/sys/filter.h"
#include "hash.h"
#include "oid.h"
#include "filter.h"
#include "net.h"
#include "str.h"
#include "repository.h"
#include "remote.h"
#include "regexp.h"
#include "thread.h"
#include "time.h"
#include "ctype_compat.h"

/*
 * Cancellation.
 *
 * The embedding application may call git_lfs_cancel_set(1) at any time to
 * abort all ongoing or future LFS batch requests, object transfers, and
 * retry waits in this process. Calling git_lfs_cancel_set(0) clears the
 * request, allowing the mechanism to be reused for a subsequent operation.
 */
static git_atomic32 g_lfs_cancel_requested;

void git_lfs_cancel_set(int value)
{
	git_atomic32_set(&g_lfs_cancel_requested, value);
}

int git_lfs_cancel_get(void)
{
	return git_atomic32_get(&g_lfs_cancel_requested);
}

/*
 * Upload enablement.
 *
 * Git LFS upload (the clean-filter direction, see lfs_transfer()) is
 * disabled by default. The clean filter runs for many read-only
 * operations (status, diff, add, commit) that merely re-hash a
 * working-tree file, not just for an actual push; without this guard,
 * any such operation could trigger an unsolicited network request and
 * upload locally modified content to the LFS server. An embedding
 * application that genuinely intends to push LFS objects must opt in
 * explicitly by calling git_lfs_upload_enabled_set(1); until then, the
 * clean filter behaves as a pure, local, network-free pointer
 * transform and any would-be upload is treated as a safe no-op.
 */
static git_atomic32 g_lfs_upload_enabled;

void git_lfs_upload_enabled_set(int value)
{
	git_atomic32_set(&g_lfs_upload_enabled, value);
}

int git_lfs_upload_enabled_get(void)
{
	return git_atomic32_get(&g_lfs_upload_enabled);
}

/*
 * Credentials.
 *
 * The LFS batch API and object transfer requests performed by this filter
 * use a dedicated cURL connection that does not go through libgit2's
 * transport layer, so they are never reached by a `git_remote_callbacks`
 * credentials callback configured on a clone/fetch. The embedding
 * application may call git_lfs_credentials_set() to supply HTTP Basic
 * auth credentials (e.g. a bearer token used as both username and
 * password) for these requests. Call git_lfs_credentials_clear() to
 * remove previously-set credentials.
 */
#define LFS_CREDENTIALS_MAX_LEN 4096
static git_mutex g_lfs_credentials_lock;
static char g_lfs_credentials_username[LFS_CREDENTIALS_MAX_LEN];
static char g_lfs_credentials_password[LFS_CREDENTIALS_MAX_LEN];
static bool g_lfs_credentials_set;

static void lfs_credentials_copy(char *dst, size_t dst_len, const char *src)
{
	if (!src) {
		dst[0] = '\0';
		return;
	}
	strncpy(dst, src, dst_len - 1);
	dst[dst_len - 1] = '\0';
}

void git_lfs_credentials_set(const char *username, const char *password)
{
	git_mutex_lock(&g_lfs_credentials_lock);
	lfs_credentials_copy(
	        g_lfs_credentials_username, sizeof(g_lfs_credentials_username),
	        username);
	lfs_credentials_copy(
	        g_lfs_credentials_password, sizeof(g_lfs_credentials_password),
	        password);
	g_lfs_credentials_set = (username != NULL);
	git_mutex_unlock(&g_lfs_credentials_lock);
}

void git_lfs_credentials_clear(void)
{
	git_lfs_credentials_set(NULL, NULL);
}

/*
 * Error notification callback.
 */
static git_mutex g_lfs_error_cb_lock;
static git_lfs_error_cb g_lfs_error_cb;
static void *g_lfs_error_cb_payload;

void git_lfs_error_callback_set(git_lfs_error_cb cb, void *payload)
{
	git_mutex_lock(&g_lfs_error_cb_lock);
	g_lfs_error_cb = cb;
	g_lfs_error_cb_payload = payload;
	git_mutex_unlock(&g_lfs_error_cb_lock);
}

/*
 * lfs_notify_transfer_error
 * --------------------------
 * Invokes the registered error callback (if any) synchronously, reporting
 * a failed object transfer. Safe to call with a NULL oid/path.
 */
static void lfs_notify_transfer_error(
        const char *path, const char *oid, const char *message)
{
	git_lfs_error_cb cb;
	void *payload;

	git_mutex_lock(&g_lfs_error_cb_lock);
	cb = g_lfs_error_cb;
	payload = g_lfs_error_cb_payload;
	git_mutex_unlock(&g_lfs_error_cb_lock);

	if (cb)
		cb(path, oid, message, payload);
}

#define LFS_RESUME_ATTEMPTS_DEFAULT 5
#define LFS_RESUME_INTERVAL_DEFAULT_SECONDS 10

/* Configure how many resume attempts and how long to wait between them */
static int g_lfs_resume_attempts = 5;
static unsigned int g_lfs_resume_interval_secs = 10;

static void lfs_log_error(const char *fmt, ...);

static int lfs_shutdown_requested(void)
{
	return git_lfs_cancel_get() != 0;
}

/*
 * lfs_log_vwrite
 * --------------
 * Writes a formatted error message to stderr.
 */
static void lfs_log_vwrite(const char *fmt, va_list ap)
{
	vfprintf(stderr, fmt, ap);
}

static void lfs_log_error(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	lfs_log_vwrite(fmt, ap);
	va_end(ap);
}

/*
 * parse_env_nonneg_int
 * ---------------------
 * Parses an environment variable as a non‑negative integer.
 *
 * Parameters:
 *   env_name      - Name of the environment variable to read.
 *   default_value - Value to use if the env variable is missing/invalid.
 *   min_value     - Minimum allowed integer value.
 *   out_value     - Output pointer where parsed/clamped value is stored.
 *
 * Returns:
 *   0 on success (or default fallback),
 *  -1 if parsing fails but default is used.
 */
static int parse_env_nonneg_int(
        const char *env_name,
        int default_value,
        int min_value,
        int *out_value)
{
	char *end;
	unsigned long long val;
	int ival;
	const char *s = getenv(env_name);
	if (!s || !*s) {
		*out_value = default_value;
		return 0;
	}

	/* Trim leading spaces */
	while (isspace((unsigned char)*s))
		s++;

	errno = 0;
	end = NULL;
	val = strtoull(s, &end, 10);

	if (errno == ERANGE || end == s) {
		lfs_log_error("[WARN] %s: invalid number, using default=%d\n",
		        env_name, default_value);
		*out_value = default_value;
		return -1;
	}
	/* Check for trailing junk */
	while (isspace((unsigned char)*end))
		end++;
	if (*end != '\0') {
		lfs_log_error(
		        "[WARN] %s: trailing characters ignored, using default=%d\n",
		        env_name, default_value);
		*out_value = default_value;
		return -1;
	}

	if (val > (unsigned long long)INT_MAX) {
		lfs_log_error("[WARN] %s: value too large, capping to %d\n",
		        env_name, INT_MAX);
		val = (unsigned long long)INT_MAX;
	}

	ival = (int)val;
	if (ival < min_value)
		ival = min_value;

	*out_value = ival;
	return 0;
}

/*
 * parse_env_nonneg_uint
 * ----------------------
 * Same as parse_env_nonneg_int but operates on unsigned integers.
 *
 * Parameters:
 *   env_name      - Environment variable name.
 *   default_value - Default unsigned value.
 *   min_value     - Minimum allowed uint.
 *   out_value     - Output pointer for parsed value.
 *
 * Returns:
 *   0 on success (or default fallback);
 *  -1 on parse failure.
 */
static int parse_env_nonneg_uint(
        const char *env_name,
        unsigned int default_value,
        unsigned int min_value,
        unsigned int *out_value)
{
	char *end;
	unsigned long long val;
	unsigned int uval;
	const char *s = getenv(env_name);
	if (!s || !*s) {
		*out_value = default_value;
		return 0;
	}

	while (isspace((unsigned char)*s))
		s++;

	errno = 0;
	end = NULL;
	val = strtoull(s, &end, 10);

	if (errno == ERANGE || end == s) {
		lfs_log_error("[WARN] %s: invalid number, using default=%u\n",
		        env_name, default_value);
		*out_value = default_value;
		return -1;
	}
	while (isspace((unsigned char)*end))
		end++;
	if (*end != '\0') {
		lfs_log_error(
		        "[WARN] %s: trailing characters ignored, using default=%u\n",
		        env_name, default_value);
		*out_value = default_value;
		return -1;
	}

	if (val > (unsigned long long)UINT_MAX)
		val = (unsigned long long)UINT_MAX;

	uval = (unsigned int)val;
	if (uval < min_value)
		uval = min_value;

	*out_value = uval;
	return 0;
}

/*
 * lfs_resume_env_init
 * --------------------
 * Initializes global resume configuration from environment:
 *   GIT_LFS_RESUME_ATTEMPTS
 *   GIT_LFS_RESUME_INTERVAL_SECONDS
 * Initializes libcurl and set ups curl cleanup once per process
 *
 * Called exactly once via pthread_once / InitOnce.
 */
static void lfs_resume_env_init(void)
{
	/* initialize curl once per process */
	curl_global_init(CURL_GLOBAL_ALL);
	/* register cleanup once */
	atexit(curl_global_cleanup);

	git_mutex_init(&g_lfs_credentials_lock);
	git_mutex_init(&g_lfs_error_cb_lock);

	parse_env_nonneg_int(
	        "GIT_LFS_RESUME_ATTEMPTS", LFS_RESUME_ATTEMPTS_DEFAULT, 0,
	        &g_lfs_resume_attempts);

	parse_env_nonneg_uint(
	        "GIT_LFS_RESUME_INTERVAL_SECONDS",
	        LFS_RESUME_INTERVAL_DEFAULT_SECONDS, 0,
	        &g_lfs_resume_interval_secs);

#ifdef GIT_LFS_PROGRESS
	/* log resolved config */
	fprintf(stdout, "[INFO] LFS resume: attempts=%d interval=%u s\n",
	        g_lfs_resume_attempts, g_lfs_resume_interval_secs);
#endif
}

#ifdef _WIN32
#include <windows.h>
#define fseeko _fseeki64
#define ftello _ftelli64
/*
 * sleep_seconds
 * --------------
 * Cross-platform helper to sleep for a given number of seconds.
 *
 * Parameters:
 *   seconds - Number of seconds to sleep.
 */
static void sleep_seconds(unsigned int seconds)
{
	Sleep(seconds * 1000);
}
/*
 * lfs_once_cb_win / lfs_once_cb_posix
 * -----------------------------------
 * One-time initialization wrapper for Windows/POSIX.
 */
#define LFS_ONCE_INIT INIT_ONCE_STATIC_INIT
static INIT_ONCE lfs_once = LFS_ONCE_INIT;
static BOOL CALLBACK lfs_once_cb_win(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
	(void)once;
	(void)param;
	(void)ctx;
	lfs_resume_env_init();
	return TRUE;
}
#elif defined(__ANDROID__)
/* Android may require _FILE_OFFSET_BITS = 64 and proper headers */
#else
/* POSIX systems (Linux, macOS) */
#include <unistd.h>
#include <pthread.h>
static pthread_once_t lfs_once = PTHREAD_ONCE_INIT;
static void lfs_once_cb_posix(void)
{
	lfs_resume_env_init();
}
static void sleep_seconds(unsigned int seconds)
{
	sleep(seconds);
}
#endif

typedef struct lfs_attrs {
	char *path;
	char *full_path;
	char *workdir;
	char *lfs_oid;
	char *lfs_size;
	char *url;
	bool is_download;
} lfs_attrs;

/*
 * Allocate a clean, fully-owned structure.
 */
lfs_attrs *lfs_attrs_new(void)
{
	lfs_attrs *a = git__calloc(1, sizeof(lfs_attrs));
	return a; /* fields are NULL by calloc */
}

/* Internal helper: replaces a->field with strdup(value). */
static int lfs_attrs_replace(char **field, const char *value)
{
	char *dup = NULL;

	if (value) {
		dup = git__strdup(value);
		if (!dup)
			return -1;
	}

	/* Free old field */
	git__free(*field);
	*field = dup;
	return 0;
}

int lfs_attrs_set_path(lfs_attrs *a, const char *path)
{
	return lfs_attrs_replace(&a->path, path);
}

int lfs_attrs_set_full_path(lfs_attrs *a, const char *fp)
{
	return lfs_attrs_replace(&a->full_path, fp);
}

int lfs_attrs_set_workdir(lfs_attrs *a, const char *wd)
{
	return lfs_attrs_replace(&a->workdir, wd);
}

int lfs_attrs_set_oid(lfs_attrs *a, const char *oid)
{
	return lfs_attrs_replace(&a->lfs_oid, oid);
}

int lfs_attrs_set_size(lfs_attrs *a, const char *size)
{
	return lfs_attrs_replace(&a->lfs_size, size);
}

int lfs_attrs_set_url(lfs_attrs *a, const char *url)
{
	return lfs_attrs_replace(&a->url, url);
}

/*
 * Frees heap-allocated strings referenced by the struct fields.
 * Parameters:
 *   a - Pointer to lfs_attrs struct. Not freed itself.
 * Ownership assumption:
 *   - Only call free() on fields that point to heap memory
 * (malloc/calloc/realloc/strdup).
 *   - If any field is borrowed (e.g., string literal or external buffer), set
 * it to NULL before calling this function to avoid invalid free().
 */
void lfs_attrs_free(lfs_attrs *a)
{
	if (!a)
		return;

	git__free(a->path);
	git__free(a->full_path);
	git__free(a->workdir);
	git__free(a->lfs_oid);
	git__free(a->lfs_size);
	git__free(a->url);

	a->path = NULL;
	a->full_path = NULL;
	a->workdir = NULL;
	a->lfs_oid = NULL;
	a->lfs_size = NULL;
	a->url = NULL;

	a->is_download = false;
}

/*
 * lfs_attrs_delete
 * -----------------
 * Frees both the struct fields and the struct itself.
 *
 * Parameters:
 *   a - Heap-allocated lfs_attrs struct.
 */
void lfs_attrs_delete(lfs_attrs *a)
{
	if (!a)
		return;
	lfs_attrs_free(a);
	git__free(a);
}

/*
 * get_digit
 * ----------
 * Parses a decimal number from a C string using strtoull.
 *
 * Parameters:
 *   buffer - The C string containing digits.
 *
 * Returns:
 *   The parsed integer on success,
 *   0 on failure.
 */
static unsigned long long get_digit(const char *buffer)
{
	char *endptr;
	unsigned long long number;
	errno = 0;
	if (buffer == NULL) {
		lfs_log_error("\n[ERROR] get_digit on NULL\n");
		return 0;
	}

	number = strtoull(buffer, &endptr, 10);

	if (errno == ERANGE) {
		lfs_log_error("\n[ERROR] Conversion error\n");
	}
	if (endptr == buffer) {
		lfs_log_error("\n[ERROR] No digits were found\n");
	} else if (*endptr != '\0') {
		lfs_log_error(
		        "\n[ERROR] Additional characters after number: %s\n",
		        endptr);
	}

	return number;
}

/*
 * append_cstr_to_buffer
 * ----------------------
 * Allocates a new string consisting of existingBuffer + suffix.
 *
 * Parameters:
 *   existingBuffer - Original string.
 *   suffix         - String to append.
 *
 * Returns:
 *   Newly allocated concatenated string, or NULL on failure.
 *
 * Caller must free result.
 */
static char *
append_cstr_to_buffer(const char *existingBuffer, const char *suffix)
{
	size_t existingLength;
	size_t suffixLength;
	size_t newSize;
	char *newBuffer;
	if (existingBuffer == NULL || suffix == NULL) {
		return NULL;
	}

	existingLength = strlen(existingBuffer);
	suffixLength = strlen(suffix);

	/* +1 for the null terminator */
	newSize = existingLength + suffixLength + 1;

	newBuffer = (char *)malloc(newSize);
	if (newBuffer == NULL) {
		return NULL;
	}

	/* Copy existing and then append suffix */
	memcpy(newBuffer, existingBuffer, existingLength);
	memcpy(newBuffer + existingLength, suffix, suffixLength);
	newBuffer[newSize - 1] = '\0';

	return newBuffer;
}

static const char *lfs_last_path_sep(const char *path)
{
	const char *forward_sep_position = strrchr(path, '/');

#ifdef _WIN32
	const char *backward_sep_position = strrchr(path, '\\');
	if (!forward_sep_position || (backward_sep_position && backward_sep_position > forward_sep_position))
		forward_sep_position = backward_sep_position;
#endif

	return forward_sep_position;
}

static int lfs_parent_dir_exists(const char *path)
{
	const char *sep;
	git_str dir = GIT_STR_INIT;
	struct stat st;
	int exists = 0;
	size_t dir_len;

	if (!path || !*path)
		return 0;

	sep = lfs_last_path_sep(path);
	if (!sep)
		return (p_stat(".", &st) == 0 && S_ISDIR(st.st_mode));

	if (sep == path)
		return (p_stat("/", &st) == 0 && S_ISDIR(st.st_mode));

	dir_len = (size_t)(sep - path);

#ifdef _WIN32
	/* For drive-root paths like "C:\\file", keep the trailing separator so
	 * p_stat checks "C:\\" instead of "C:". */
	if (dir_len == 2 && git__isalpha(path[0]) && path[1] == ':')
		dir_len = 3;
#endif

	if (git_str_set(&dir, path, dir_len) < 0)
		goto done;

	if (p_stat(dir.ptr, &st) == 0 && S_ISDIR(st.st_mode))
		exists = 1;

done:
	git_str_dispose(&dir);
	return exists;
}

/*
 * get_lfs_info_match
 * -------------------
 * Applies a regex to a git_str buffer and extracts the matched substring.
 *
 * Parameters:
 *   output - git_str to modify in place (trimmed to match).
 *   regexp - Regular expression to apply.
 *
 * Returns:
 *   0 if match found,
 *  -1 otherwise.
 */
static int get_lfs_info_match(git_str *output, const char *regexp)
{
	int result;
	git_regexp preg;
	size_t i;
	git_regmatch pmatch[2];

	preg = GIT_REGEX_INIT;
	if ((result = git_regexp_compile(&preg, regexp, 0)) < 0) {
		git_regexp_dispose(&preg);
		return result;
	}

	if (!git_regexp_search(&preg, output->ptr, 2, pmatch)) {
		/* use pmatch data to trim line data */
		i = (pmatch[1].start >= 0) ? 1 : 0;
		git_str_consume(output, git_str_cstr(output) + pmatch[i].start);
		git_str_truncate(output, pmatch[i].end - pmatch[i].start);
		git_str_rtrim(output);
		git_regexp_dispose(&preg);
		return 0;
	}

	git_regexp_dispose(&preg);
	return -1;
}

/*
 * git_oid_sha256_from_git_str_blob
 * ---------------------------------
 * Computes SHA‑256 of a git_str blob and optionally formats:
 *   "oid sha256:<hex>"
 *
 * Parameters:
 *   out             - git_oid output.
 *   input           - git_str containing file contents.
 *   pointer_line    - Optional output buffer for formatted oid line.
 *   pointer_line_cap- Capacity of pointer_line.
 *
 * Returns:
 *   0 on success,
 *  -1 on error.
 */
static int git_oid_sha256_from_git_str_blob(
        git_oid *out,
        const struct git_str *input,
        char *pointer_line,
        size_t pointer_line_cap)
{
	git_hash_ctx ctx;
	size_t CHUNK;
	unsigned char *p;
	size_t remaining;

	if (!out || !input || !input->ptr) {
		return -1;
	}

	if (!pointer_line ||
	    pointer_line_cap < (size_t)(strlen("oid sha256:") + 64 + 1)) {
		return -1;
	}

	/* 1) Init SHA-256 hashing context (internal API) */
	if (git_hash_ctx_init(&ctx, GIT_HASH_ALGORITHM_SHA256) < 0) {
		lfs_log_error("\n[ERROR] git_hash_ctx_init failed\n");
		goto error;
	}

	/* 2) Stream the payload in chunks — hash *only* the file bytes. */
	CHUNK = 4 * 1024 * 1024; /* 4 MiB */
	p = (unsigned char *)input->ptr;
	remaining = input->size;

	while (remaining > 0) {
		size_t n = remaining > CHUNK ? CHUNK : remaining;
		if (git_hash_update(&ctx, p, n) < 0) {
			lfs_log_error("\n[ERROR] git_hash_update failed\n");
			goto error;
		}
		p += n;
		remaining -= n;
	}

	/* 3) Finalize into git_oid (32-byte raw digest for SHA-256). */
	if (git_hash_final(out->id, &ctx) < 0) {
		lfs_log_error("\n[ERROR] git_hash_final failed\n");
		goto error;
	}

	/* 4) Optionally format "oid sha256:<hex>" for the LFS pointer file. */
	if (pointer_line &&
	    pointer_line_cap >= (size_t)(strlen("oid sha256:") + 64 + 1)) {
		char hex[64 + 1];
		/* Formats full hex; no NUL added. */
		if (git_oid_fmt(hex, out) < 0) {
			lfs_log_error(
			        "\n[ERROR] failure, git_oid_fmt failed\n");
			goto error;
		}

		hex[64] = '\0';
		snprintf(pointer_line, pointer_line_cap, "oid sha256:%s", hex);
	}

	git_hash_ctx_cleanup(&ctx);
	return 0;
error:
	git_hash_ctx_cleanup(&ctx);
	return -1;
}

/*
 * lfs_remove_id
 * --------------
 * Converts original file content into LFS pointer file:
 *   version ...
 *   oid sha256:...
 *   size ...
 *
 * Used in "clean" filter (upload or diff).
 *
 * Parameters:
 *   to      - Output git_str pointer file.
 *   from    - Input git_str original file.
 *   payload - Output payload with initialized lfs_attrs (minimal).
 *
 * Returns:
 *   0 on success, negative on error.
 */
static int lfs_remove_id(
        git_str *to,
        const git_str *from,
        const git_filter_source *src,
        void **payload)
{
	int error = 0;
	char line[80]; /* 75+ is enough */
	char size_str[32];
	git_oid lfs_oid;
	git_repository *repo = src ? git_filter_source_repo(src) : NULL;
	const char *path = src ? git_filter_source_path(src) : NULL;
	const char *workdir = repo ? git_repository_workdir(repo) : NULL;
	git_remote *remote = NULL;
	git_str full_path = GIT_STR_INIT;
	/* Init the lfs attrs to indicate git lfs clean, currently only diff
	 * support no upload of lfs file supported */
	lfs_attrs *la = lfs_attrs_new();
	if (!la)
		return -1;
	la->is_download = false;

	*payload = la;
	if (!from)
		return -1;

	/* lfs spec - return empty pointer when the file is empty */
	if (from->size == 0) {
		git_str_init(to, 0);
		return 0;
	}

	/* Use lib git oid to get lfs sha256 */
	lfs_oid.type = GIT_OID_SHA256;
	if (git_oid_sha256_from_git_str_blob(
	            &lfs_oid, from, line, sizeof(line)) < 0) {
		lfs_log_error("\n[ERROR] failure, cannot calculate sha256\n");
		git_error_set(GIT_ERROR_FILTER,
		        "lfs: failed to calculate sha256 for '%s'",
		        path ? path : "(unknown)");
		return -1;
	}

	git_str_init(to, 0);

	/* 1) version line (LFS spec requires this literal string) */
	if ((error = git_str_puts(
	             to, "version https://git-lfs.github.com/spec/v1\n")) < 0) {
		lfs_log_error("\n[ERROR] git_str_puts failed\n");
		return error;
	}

	/* 2) the oid line passed by caller (must end with '\n') */
	if ((error = git_str_puts(to, line)) < 0) {
		lfs_log_error("\n[ERROR] git_str_puts failed\n");
		return error;
	}

	if (line[strlen(line) - 1] != '\n') {
		if ((error = git_str_putc(to, '\n')) < 0) {
			lfs_log_error("\n[ERROR] git_str_putc failed\n");
			return error;
		}
	}

	/* 3) size line from the original file size */
	if ((error = git_str_printf(to, "size %zu\n", from->size)) < 0) {
		lfs_log_error("\n[ERROR] git_str_printf failed\n");
		return error;
	}

	/*
	 * Best-effort upload context: a missing remote or workdir path is
	 * expected for local-only repositories and must not fail pointer
	 * generation, since the clean filter also runs for status/diff.
	 */
	if (repo && path && workdir) {
		lfs_attrs_set_path(la, path);
		lfs_attrs_set_workdir(la, workdir);
		lfs_attrs_set_oid(la, line + strlen("oid sha256:"));

		snprintf(size_str, sizeof(size_str), "%zu", from->size);
		lfs_attrs_set_size(la, size_str);

		if (git_remote_lookup(&remote, repo, "origin") == 0) {
			lfs_attrs_set_url(la, git_remote_url(remote));
			git_remote_free(remote);
		}

		if (git_repository_workdir_path(&full_path, repo, path) == 0)
			lfs_attrs_set_full_path(la, full_path.ptr);

		git_str_dispose(&full_path);
	}

	return 0;
}

/*
 * lfs_insert_id
 * --------------
 * Parses an LFS pointer file, extracts OID and size, populates payload.
 * Returns the original input unchanged (content of LFS pointer).
 *
 * Parameters:
 *   to      - Output buffer.
 *   from    - LFS pointer file content.
 *   src     - Filter source context.
 *   payload - Output lfs_attrs struct.
 *
 * Returns:
 *   0 on success, negative on error.
 */
static int lfs_insert_id(
        git_str *to,
        const git_str *from,
        const git_filter_source *src,
        void **payload)
{
	int error = -1; /* default: failure */

	git_str lfs_oid = GIT_STR_INIT;
	git_str lfs_size = GIT_STR_INIT;
	git_str full_path = GIT_STR_INIT;

	const char *obj_regexp = "\noid sha256:(.*)\n";
	const char *size_regexp = "\nsize (.*)\n";

	git_repository *repo = git_filter_source_repo(src);
	git_remote *remote = NULL;
	const char *remote_url = NULL;
	const char *path = git_filter_source_path(src);
	const char *workdir = git_repository_workdir(repo);

	lfs_attrs *la = lfs_attrs_new();
	if (!la)
		goto on_error;

	lfs_attrs_set_path(la, path);
	lfs_attrs_set_workdir(la, workdir);
	if ((error = git_remote_lookup(&remote, repo, "origin")) < 0)
		goto on_error;
	remote_url = git_remote_url(remote);
	lfs_attrs_set_url(la, remote_url);
	git_remote_free(remote);
	la->is_download = true;

	/* Duplicate incoming string so regex functions can modify safely */
	lfs_oid.size = from->size;
	lfs_oid.asize = from->asize;
	lfs_oid.ptr = git__strdup(from->ptr);
	if (!lfs_oid.ptr)
		goto on_error;

	lfs_size.size = from->size;
	lfs_size.asize = from->asize;
	lfs_size.ptr = git__strdup(from->ptr);
	if (!lfs_size.ptr)
		goto on_error;

	if (get_lfs_info_match(&lfs_oid, obj_regexp) < 0) {
		lfs_log_error(
		        "\n[ERROR] failure, cannot find lfs oid in: %s\n",
		        lfs_oid.ptr);
		git_error_set(GIT_ERROR_FILTER,
		        "lfs: invalid pointer file for '%s': missing oid",
		        path ? path : "(unknown)");
		error = -1;
		goto on_error;
	}

	lfs_attrs_set_oid(la, lfs_oid.ptr);

	if (get_lfs_info_match(&lfs_size, size_regexp) < 0) {
		lfs_log_error(
		        "\n[ERROR] failure, cannot find lfs size in: %s\n",
		        lfs_size.ptr);
		git_error_set(GIT_ERROR_FILTER,
		        "lfs: invalid pointer file for '%s': missing size",
		        path ? path : "(unknown)");
		error = -1;
		goto on_error;
	}

	lfs_attrs_set_size(la, lfs_size.ptr);

	if (git_repository_workdir_path(&full_path, repo, path) < 0) {
		lfs_log_error(
		        "\n[ERROR] failure, cannot get repository path: %s\n",
		        path);
		error = -1;
		goto on_error;
	}

	lfs_attrs_set_full_path(la, full_path.ptr);

	/* Success: give ownership of la to caller */
	*payload = la;

	/* Write original LFS pointer contents into output */
	error = git_str_set(to, from->ptr, from->size);

	/* fallthrough to cleanup internals but leave la intact */
	goto on_cleanup;

on_error:
	/* Free lfs_attrs on failure */
	if (la)
		lfs_attrs_delete(la);

on_cleanup:
	/* Always dispose temporary git_str buffers */
	git_str_dispose(&lfs_oid);
	git_str_dispose(&lfs_size);
	git_str_dispose(&full_path);

	return error;
}

/*
 * lfs_apply
 * ----------
 * libgit2 filter entrypoint:
 *   - In SMUDGE mode → download (lfs_insert_id).
 *   - In CLEAN mode  → create pointer file (lfs_remove_id).
 */
static int lfs_apply(
        git_filter *self,
        void **payload,
        git_str *to,
        const git_str *from,
        const git_filter_source *src)
{
	GIT_UNUSED(self);
	GIT_UNUSED(payload);

	/* for download of the lfs pointer files */
	if (git_filter_source_mode(src) == GIT_FILTER_SMUDGE)
		return lfs_insert_id(to, from, src, payload);
	else
		/* for upload or diff of the lfs pointer files */
		return lfs_remove_id(to, from, src, payload);
	return 0;
}

/*
 * lfs_check
 * ----------
 * Determines whether a given file path should apply the "lfs" filter.
 *
 * Parameters:
 *   src         - Filter source.
 *   attr_values - Unused.
 *
 * Returns:
 *   0 if filter applies,
 *   GIT_PASSTHROUGH if not.
 */
static int lfs_check(
        git_filter *self,
        void **payload, /* points to NULL ptr on entry, may be set */
        const git_filter_source *src,
        const char **attr_values)
{
	const char *value;
	git_repository *repo = git_filter_source_repo(src);
	const char *path = git_filter_source_path(src);

	GIT_UNUSED(self);
	GIT_UNUSED(payload);
	GIT_UNUSED(attr_values);
	git_attr_get(&value, repo, GIT_ATTR_CHECK_NO_SYSTEM, path, "filter");

	if (value && *value) {
		if (strcmp(value, "lfs") == 0)
			return 0;

		/* "filter" attribute set to something other than "lfs"
		 * (e.g. "crlf" or "ident"): not our file, let that other
		 * filter driver handle it. */
		return GIT_PASSTHROUGH;
	}

	return GIT_PASSTHROUGH;
}

/*
 * lfs_stream
 * -----------
 * Creates a buffered filter stream wrapper around lfs_apply().
 */
static int lfs_stream(
        git_writestream **out,
        git_filter *self,
        void **payload,
        const git_filter_source *src,
        git_writestream *next)
{
	return git_filter_buffered_stream_new(
	        out, self, lfs_apply, NULL, payload, src, next);
}

struct memory {
	char *response;
	size_t size;
};

struct FtpFile {
	const char *filename;
	FILE *stream;
	uint64_t expected_size;
	uint64_t written_size;
};

struct progress_data {
	time_t started_download;
	time_t last_print_time;
	int fullDownloadPrinted;
};

static const char *lfs_size_units[] = { "B", "KB", "MB", "GB", "TB", NULL };

/*
 * print_download_speed_info
 * --------------------------
 * Prints download speed in human-readable units.
 *
 * Parameters:
 *   received_size - Bytes downloaded.
 *   elapsed_time  - Seconds elapsed.
 */
#ifdef GIT_LFS_PROGRESS
static void print_download_speed_info(size_t received_size, size_t elapsed_time)
{
	double recv_len = (double)received_size;
	uint64_t elapsed = (uint64_t)elapsed_time;
	double rate;
	size_t rate_unit_idx = 0;

	rate = elapsed ? recv_len / elapsed : received_size;
	while (rate > 1000 && lfs_size_units[rate_unit_idx + 1]) {
		rate /= 1000.0;
		rate_unit_idx++;
	}

	printf(" [%.2f %s/s] ", rate, lfs_size_units[rate_unit_idx]);
}
#else
static void print_download_speed_info(size_t received_size, size_t elapsed_time)
{
	GIT_UNUSED(received_size);
	GIT_UNUSED(elapsed_time);
}
#endif

/*
 * print_download_info
 * --------------------
 * Prints human-readable file size and destination path before downloading,
 * so the user can see which file is about to be fetched (restores the
 * pre-upstream-switch behaviour that listed each file name as it started).
 */
#ifdef GIT_LFS_PROGRESS
static void print_download_info(const char *filename, size_t bytes)
{
	double recv_len = (double)bytes;
	size_t recv_unit_idx = 0;

	while (recv_len > 1000 && lfs_size_units[recv_unit_idx + 1]) {
		recv_len /= 1000.0;
		recv_unit_idx++;
	}

	printf("\nDownloading lfs size: %.2f %s file: %s\n", recv_len,
	        lfs_size_units[recv_unit_idx], filename);
}
#else
static void print_download_info(const char *filename, size_t bytes)
{
	GIT_UNUSED(filename);
	GIT_UNUSED(bytes);
}
#endif


/*
 * print_progress
 * ---------------
 * Renders a progress bar with percentage, size, and transfer speed.
 */
#ifdef GIT_LFS_PROGRESS
static void
print_progress(size_t count, size_t max, int first_run, size_t elapsed_time)
{
	double progress;
	int i, bar_length, bar_width;
	size_t total_size_unit_idx;
	double total_size;

	if (max == 0) {
		/* Print received bytes + rate without percentage bar */
		printf("\rProgress: [unknown size] ");
		print_download_speed_info(count, elapsed_time);
		fflush(stdout);
		return;
	}

	progress = (double)count / max;
	if (!first_run && progress < 0.01 && count > 0)
		return;

	bar_width = 50;
	/* Clamp: a server reporting more bytes than max must not overflow bar_width. */
	bar_length = (progress >= 1.0) ? bar_width : (int)(progress * bar_width);

	printf("\rProgress: [");
	for (i = 0; i < bar_length; ++i) {
		printf("#");
	}
	for (i = bar_length; i < bar_width; ++i) {
		printf(" ");
	}
	total_size_unit_idx = 0;
	total_size = (double)max;
	while (total_size > 1000 && lfs_size_units[total_size_unit_idx + 1]) {
		total_size /= 1000.0;
		total_size_unit_idx++;
	}
	printf("] %.2f%% of %.2f %s", progress * 100, total_size,
	        lfs_size_units[total_size_unit_idx]);
	print_download_speed_info(count, elapsed_time);
	if (progress >= 1.0)
		printf("\n");
	fflush(stdout);
}
#else
static void
print_progress(size_t count, size_t max, int first_run, size_t elapsed_time)
{
	GIT_UNUSED(count);
	GIT_UNUSED(max);
	GIT_UNUSED(first_run);
	GIT_UNUSED(elapsed_time);
}
#endif

/*
 * lfs_xferinfo_callback
 * -----------------------
 * cURL transfer-progress callback. Allows cancellation to take effect
 * promptly during an in-progress batch request or object transfer, without
 * waiting for it to complete, and prints a throttled (at most once/second)
 * progress bar with transfer speed to stdout for object downloads.
 */
static int lfs_xferinfo_callback(
        void *clientp,
        curl_off_t dltotal,
        curl_off_t dlnow,
        curl_off_t ultotal,
        curl_off_t ulnow)
{
	struct progress_data *pd = (struct progress_data *)clientp;
	time_t current_time;
	int should_print_due_to_time;

	GIT_UNUSED(ultotal);
	GIT_UNUSED(ulnow);

	if (lfs_shutdown_requested())
		return 1; /* CURLE_ABORTED_BY_CALLBACK */

	if (!pd)
		return 0;

	current_time = time(NULL);
	if (dlnow == 0) {
		pd->started_download = current_time;
		pd->last_print_time = current_time;
	}

	if ((dltotal == dlnow) && dltotal < 10000) {
		/* Usually with the first callback invocations we don't have the
		 * full size yet; avoid printing a misleading 100% progress bar. */
		return 0;
	}
	/* Called repeatedly; only print the 100% completion state once. */
	if (pd->fullDownloadPrinted)
		return 0;

	should_print_due_to_time = (current_time - pd->last_print_time >= 1);
	if (!should_print_due_to_time && (dltotal != dlnow)) {
		/* Don't skip printing the 100% completion, but don't spam stdout. */
		return 0;
	}

	pd->fullDownloadPrinted = (dltotal == dlnow);
	pd->last_print_time = current_time;
	print_progress((size_t)dlnow, (size_t)dltotal, (dlnow == 0),
	        (size_t)(current_time - pd->started_download));

	return 0;
}


/*
 * file_write_callback
 * --------------------
 * cURL write callback writing received bytes to disk.
 */
static size_t
file_write_callback(void *buffer, size_t size, size_t nmemb, void *stream)
{
	struct FtpFile *out = (struct FtpFile *)stream;
	size_t realsize = size * nmemb;
	size_t to_write = realsize;
	size_t written_bytes;
	uint64_t remaining = 0;

	/* Abort immediately on cancellation — returning 0 makes cURL emit
	 * CURLE_WRITE_ERROR, which the caller treats as a failed download. */
	if (lfs_shutdown_requested())
		return 0;

	/* cURL invokes the write callback repeatedly, so guard cumulatively. */
	if (!out->stream) {
		/* open file for writing */
		out->stream = fopen(out->filename, "wb");
		if (!out->stream) {
			lfs_log_error(
			        "\n[ERROR] failure, cannot open file to write: %s\n",
			        out->filename);
			return 0; /* failure, cannot open file to write */
		}
		out->written_size = 0;
	}

	if (out->expected_size > 0) {
		if (out->written_size >= out->expected_size) {
			lfs_log_error(
			        "\n[ERROR] refusing extra download bytes for %s (expected=%" PRIu64
			        ")\n",
			        out->filename, out->expected_size);
			return 0;
		}

		if ((uint64_t)realsize >
		    (out->expected_size - out->written_size)) {
			lfs_log_error(
			        "\n[ERROR] server sent more data than expected for %s (expected=%" PRIu64
			        ")\n",
			        out->filename, out->expected_size);
			return 0;
		}
	}

	written_bytes = fwrite(buffer, 1, to_write, out->stream);
	out->written_size += written_bytes;

	if (written_bytes != to_write)
		return 0;

	if (to_write != realsize) {
		lfs_log_error(
		        "\n[WARN] server sent more data than expected for %s (expected=%" PRIu64
		        ")\n",
		        out->filename, out->expected_size);
		return 0;
	}

	return realsize;
}

static CURLcode ftpfile_validate_final_size(struct FtpFile *ftpfile)
{
	if (ftpfile->expected_size == 0)
		return CURLE_OK;

	if (ftpfile->written_size != ftpfile->expected_size) {
		lfs_log_error(
		        "\n[ERROR] downloaded size mismatch for %s (got=%" PRIu64
		        ", expected=%" PRIu64 ")\n",
		        ftpfile->filename, ftpfile->written_size,
		        ftpfile->expected_size);
		return CURLE_PARTIAL_FILE;
	}

	return CURLE_OK;
}

/*
 * write_callback
 * ---------------
 * cURL callback for accumulating HTTP response into memory.
 */
static size_t write_callback(void *ptr, size_t size, size_t nmemb, void *userp)
{
	size_t realsize = size * nmemb;
	struct memory *mem = (struct memory *)userp;

	char *ptr_new = realloc(mem->response, mem->size + realsize + 1);
	if (ptr_new == NULL) {
		return 0; /* out of memory! */
	}

	mem->response = ptr_new;
	memcpy(&(mem->response[mem->size]), ptr, realsize);
	mem->size += realsize;
	mem->response[mem->size] = 0;

	return realsize;
}

#define CURL_SETOPT(setopt)       \
	if (status == CURLE_OK) { \
		status = setopt;  \
	}

/*
 * lfs_apply_credentials
 * -----------------------
 * Applies HTTP Basic auth credentials previously supplied via
 * git_lfs_credentials_set(), if any, to the given cURL handle. No-op if
 * no credentials have been configured.
 */
static CURLcode lfs_apply_credentials(CURL *curl)
{
	CURLcode status = CURLE_OK;
	char username[LFS_CREDENTIALS_MAX_LEN];
	char password[LFS_CREDENTIALS_MAX_LEN];
	bool have_credentials;

	git_mutex_lock(&g_lfs_credentials_lock);
	have_credentials = g_lfs_credentials_set;
	if (have_credentials) {
		memcpy(username, g_lfs_credentials_username, sizeof(username));
		memcpy(password, g_lfs_credentials_password, sizeof(password));
	}
	git_mutex_unlock(&g_lfs_credentials_lock);

	if (!have_credentials)
		return CURLE_OK;

	CURL_SETOPT(curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC));
	CURL_SETOPT(curl_easy_setopt(curl, CURLOPT_USERNAME, username));
	CURL_SETOPT(curl_easy_setopt(curl, CURLOPT_PASSWORD, password));
	return status;
}

/*
 * print_curl_error_details
 * -------------------------
 * Prints transport/TLS context for easier debugging of cURL failures.
 */
static void print_curl_error_details(
		CURL *curl,
		CURLcode res,
		const char *phase,
		const char *error_buffer)
{
	git_net_url url_info = GIT_NET_URL_INIT;
	git_str sanitized_url = GIT_STR_INIT;
	const char *url = NULL;
	const char *primary_ip = NULL;
	const char *local_ip = NULL;
	long response_code = 0;
	long primary_port = 0;
	long local_port = 0;
	long os_errno = 0;
	long ssl_verify_result = 0;

	if (!curl)
		return;

	(void)curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &url);
	(void)curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
	(void)curl_easy_getinfo(curl, CURLINFO_PRIMARY_IP, &primary_ip);
	(void)curl_easy_getinfo(curl, CURLINFO_PRIMARY_PORT, &primary_port);
	(void)curl_easy_getinfo(curl, CURLINFO_LOCAL_IP, &local_ip);
	(void)curl_easy_getinfo(curl, CURLINFO_LOCAL_PORT, &local_port);
	(void)curl_easy_getinfo(curl, CURLINFO_OS_ERRNO, &os_errno);
	(void)curl_easy_getinfo(
			curl, CURLINFO_SSL_VERIFYRESULT, &ssl_verify_result);

	lfs_log_error("[ERROR] LFS %s failed: %s\n", phase,
	        curl_easy_strerror(res));

	if (error_buffer && *error_buffer)
		lfs_log_error("[ERROR] cURL detail: %s\n", error_buffer);

	if (url && *url) {
		if (git_net_url_parse(&url_info, url) == 0) {
			git__free(url_info.username);
			url_info.username = NULL;
			git__free(url_info.password);
			url_info.password = NULL;

			if (git_net_url_fmt(&sanitized_url, &url_info) == 0)
				lfs_log_error("[ERROR] URL: %s\n", sanitized_url.ptr);
			else
				lfs_log_error("[ERROR] URL: [redacted]\n");
		} else {
			lfs_log_error("[ERROR] URL: [redacted]\n");
		}
	}

	if (response_code > 0)
		lfs_log_error("[ERROR] HTTP status: %ld\n", response_code);

	if (primary_ip && *primary_ip)
		lfs_log_error(
		        "[ERROR] Remote endpoint: %s:%ld (local: %s:%ld)\n",
		        primary_ip, primary_port, local_ip ? local_ip : "?",
		        local_port);

	if (os_errno != 0)
		lfs_log_error("[ERROR] OS errno: %ld (%s)\n", os_errno,
		        strerror((int)os_errno));

	if (res == CURLE_PEER_FAILED_VERIFICATION ||
	    res == CURLE_SSL_CACERT ||
	    res == CURLE_SSL_CONNECT_ERROR)
		lfs_log_error(
		        "[ERROR] TLS verify result: %ld (0 means verify passed)\n",
		        ssl_verify_result);

	git_str_dispose(&sanitized_url);
	git_net_url_dispose(&url_info);
}

/*
 * curl_resume_url_execute
 * ------------------------
 * Attempts to resume an interrupted download using HTTP Range.
 *
 * Parameters:
 *   dl_curl - CURL handle.
 *   ftpfile - Target file stream + filename.
 *
 * Returns:
 *   cURL result code.
 */
static int curl_resume_url_execute(CURL *dl_curl, struct FtpFile *ftpfile)
{
	CURLcode res;
	curl_off_t offset = 0;
	curl_off_t pos = 0;
#ifdef GIT_LFS_PROGRESS
	printf("\n[INFO] curl_easy_perform() trying to resume file download\n");
#endif
	if (ftpfile->stream) {
		fclose(ftpfile->stream);
	}
	ftpfile->stream = fopen(ftpfile->filename, "ab+");
	if (ftpfile->stream) {
		if (fseeko(ftpfile->stream, 0, SEEK_END) == 0) {
			pos = (curl_off_t)ftello(ftpfile->stream);
			if (pos > 0)
				offset = pos;
		}

		if (ftpfile->expected_size > 0 &&
		    (uint64_t)offset > ftpfile->expected_size) {
			lfs_log_error(
			        "\n[WARN] local partial file is larger than expected (%" PRIu64
			        "), restarting download\n",
			        ftpfile->expected_size);

			fclose(ftpfile->stream);
			ftpfile->stream = fopen(ftpfile->filename, "wb");
			if (!ftpfile->stream) {
				lfs_log_error(
				        "\n[ERROR] Cannot truncate file %s\n",
				        ftpfile->filename);
				return -1;
			}

			offset = 0;
		}

		ftpfile->written_size = (uint64_t)offset;
		/* Do not close the file because we want to append binary to the
		        existing file
		fclose(ftpfile->stream);*/
	} else {
		lfs_log_error("\n[ERROR] Cannot open file %s\n",
		        ftpfile->filename);
		return -1;
	}

	/* Tell libcurl to resume */
	curl_easy_setopt(dl_curl, CURLOPT_RESUME_FROM_LARGE, offset);
	/* Perform the request, res gets the return code */
	if (lfs_shutdown_requested())
		return CURLE_ABORTED_BY_CALLBACK;

	/* Perform the request, res gets the return code */
	res = curl_easy_perform(dl_curl);
	if (res == CURLE_OK && lfs_shutdown_requested())
		return CURLE_ABORTED_BY_CALLBACK;

	/* Validate that server honored Range (206) when offset > 0 */
	if (res == CURLE_OK && offset > 0) {
		long http_code = 0;
		curl_easy_getinfo(dl_curl, CURLINFO_RESPONSE_CODE, &http_code);
		if (http_code != 206) {
			/* Strict resume policy: restart from zero on non-206 */
			lfs_log_error(
			        "\n[ERROR] Server did not return 206 for resumed request (HTTP %ld), restarting from zero\n",
			        http_code);

			if (ftpfile->stream) {
				fclose(ftpfile->stream);
				ftpfile->stream = NULL;
			}

			ftpfile->stream = fopen(ftpfile->filename, "wb");
			if (!ftpfile->stream) {
				lfs_log_error(
				        "\n[ERROR] Cannot truncate file %s\n",
				        ftpfile->filename);
				return -1;
			}

			offset = 0;
			ftpfile->written_size = 0;
			curl_easy_setopt(
			        dl_curl, CURLOPT_RESUME_FROM_LARGE, offset);

			/* Retry exactly once as a full download. */
			if (lfs_shutdown_requested())
				return CURLE_ABORTED_BY_CALLBACK;
			res = curl_easy_perform(dl_curl);
			if (res == CURLE_OK && lfs_shutdown_requested())
				return CURLE_ABORTED_BY_CALLBACK;
		}
	}

	if (res == CURLE_OK)
		res = ftpfile_validate_final_size(ftpfile);

	return res;
}

/*
 * download_with_resume
 * ---------------------
 * Retries resuming a download multiple times with delay between attempts.
 *
 * Parameters:
 *   dl_curl          - CURL download handle.
 *   ftpfile          - FtpFile handle.
 *   max_retries      - Number of attempts.
 *   interval_seconds - Delay between attempts.
 *
 * Returns:
 *   Final attempt's cURL code.
 */
static CURLcode download_with_resume(
        CURL *dl_curl,
        struct FtpFile *ftpfile,
        int max_retries,
        unsigned int interval_seconds)
{
	CURLcode res = CURLE_OK;
	int attempt;
	unsigned int slept;
	for (attempt = 1; attempt <= max_retries; ++attempt) {
		if (lfs_shutdown_requested())
			return CURLE_ABORTED_BY_CALLBACK;

		res = curl_resume_url_execute(dl_curl, ftpfile);

		if (res == CURLE_OK) {
			/* Success */
#ifdef GIT_LFS_PROGRESS
			if (attempt > 1)
				printf("[INFO] Resume attempt %d succeeded\n",
				       attempt);
#endif
			return CURLE_OK;
		}

#ifdef GIT_LFS_PROGRESS
		printf("[WARN] Resume attempt %d/%d failed: %s\n",
		        attempt, max_retries, curl_easy_strerror(res));
#endif

		if (attempt < max_retries) {
			if (lfs_shutdown_requested())
				return CURLE_ABORTED_BY_CALLBACK;

#ifdef GIT_LFS_PROGRESS
			printf("[INFO] Waiting %u seconds before next resume attempt...\n",
			       interval_seconds);
			fflush(stdout);
#endif
			/* Sleep in short chunks so cancellation is responsive during
			 * backoff waits. */
			for (slept = 0; slept < interval_seconds; ++slept) {
				if (lfs_shutdown_requested())
					return CURLE_ABORTED_BY_CALLBACK;
				sleep_seconds(1);
			}
		}
	}

	return res; /* last result (failure) */
}

/*
 * lfs_build_batch_request
 * -------------------------
 * Builds the Git LFS batch API request body for a single object:
 *   {"operation":"<operation>","transfer":["basic"],
 *    "objects":[{"oid":"<oid>","size":"<size>"}]}
 *
 * Shared by the download and upload batch requests.
 */
static int lfs_build_batch_request(
        git_str *out,
        const char *operation,
        const char *oid,
        const char *size)
{
	return git_str_join_n(
	        out, '"', 7,
	        "{\"operation\":", operation,
	        ",\"transfer\":[\"basic\"],\"objects\":[{\"oid\":",
	        oid, ",\"size\":", size, "}]}");
}

/*
 * lfs_read_callback
 * -------------------
 * cURL read callback used to stream file content from disk for the
 * "upload" (clean/push) direction.
 */
static size_t lfs_read_callback(
        void *ptr,
        size_t size,
        size_t nmemb,
        void *stream)
{
	FILE *f = (FILE *)stream;

	if (!f || lfs_shutdown_requested())
		return 0;

	return fread(ptr, size, nmemb, f);
}

/*
 * lfs_upload_object
 * -------------------
 * Uploads a single object to the Git LFS server referenced by la->url,
 * using the standard batch API "upload" operation followed by a basic
 * transfer PUT of the object content.
 *
 * Note: real Git LFS clients normally upload during a pre-push hook
 * rather than from the clean filter. This embedded filter has no such
 * hook, so the upload is attempted here; a missing remote or path is
 * treated as a no-op rather than an error (see lfs_remove_id).
 *
 * Parameters:
 *   la - Populated lfs_attrs with oid, size, full_path, url, workdir.
 */
static void lfs_upload_object(struct lfs_attrs *la)
{
	CURL *info_curl = NULL;
	CURL *up_curl = NULL;
	CURLcode res = CURLE_OK;
	CURLcode status = CURLE_OK;
	git_str lfs_info_url = GIT_STR_INIT;
	git_str lfs_info_data = GIT_STR_INIT;
	git_str res_str = GIT_STR_INIT;
	struct memory response = { 0 };
	struct curl_slist *json_headers = NULL;
	struct curl_slist *upload_headers = NULL;
	FILE *upload_file = NULL;
	curl_off_t upload_size = 0;
	long response_code = 0;
	char info_error_buffer[CURL_ERROR_SIZE] = { 0 };
	char upload_error_buffer[CURL_ERROR_SIZE] = { 0 };
	const char *href_regexp =
	        "\"upload\"\\s*:\\s*\\{\\s*\"href\":\"([^\"]+)\"";

	if (!la->url || !la->full_path || !la->lfs_oid || !la->lfs_size) {
		/* No configured remote or incomplete context: this is expected
		 * for local-only repositories and must not fail the clean
		 * filter itself. */
		return;
	}

	if (lfs_shutdown_requested())
		return;

	info_curl = curl_easy_init();
	if (!info_curl) {
		lfs_log_error("[ERROR] curl_easy_init(info_curl) failed\n");
		goto cleanup;
	}

	if (git_str_join(
	            &lfs_info_url, '.', la->url,
	            "git/info/lfs/objects/batch") < 0) {
		lfs_log_error("\n[ERROR] failed to create url '%s'\n",
		        la->full_path);
		goto cleanup;
	}

	if (lfs_build_batch_request(
	            &lfs_info_data, "upload", la->lfs_oid, la->lfs_size) < 0) {
		lfs_log_error(
		        "\n[ERROR] failed to build upload batch request\n");
		goto cleanup;
	}

	json_headers = curl_slist_append(
	        json_headers, "Accept: application/vnd.git-lfs+json");
	json_headers = curl_slist_append(
	        json_headers, "Content-Type: application/vnd.git-lfs+json");

	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_HTTPHEADER, json_headers));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_ERRORBUFFER, info_error_buffer));
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_URL, lfs_info_url.ptr));
	CURL_SETOPT(lfs_apply_credentials(info_curl));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_POSTFIELDS, lfs_info_data.ptr));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA));
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_FOLLOWLOCATION, 1L));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_WRITEFUNCTION, write_callback));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_USERAGENT, "git-lfs/3.5.0"));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_WRITEDATA, (void *)&response));
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_CONNECTTIMEOUT, 30L));
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_TIMEOUT, 0L));
	CURL_SETOPT(
	        curl_easy_setopt(info_curl, CURLOPT_LOW_SPEED_LIMIT, 1024L));
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_LOW_SPEED_TIME, 30L));

	if (status != CURLE_OK) {
		lfs_log_error("\n[ERROR] curl_easy_setopt() failed: %s\n",
		        curl_easy_strerror(status));
		goto cleanup;
	}

	res = curl_easy_perform(info_curl);
	if (res != CURLE_OK) {
		print_curl_error_details(
		        info_curl, res, "upload batch request",
		        info_error_buffer);
		goto cleanup;
	}

	if (response.response)
		git_str_set(&res_str, response.response, response.size);

	/*
	 * When the object already exists on the server, the batch response
	 * omits the "upload" action for it. Treat that as a successful,
	 * no-op upload rather than an error.
	 */
	if (get_lfs_info_match(&res_str, href_regexp) < 0)
		goto done;

	upload_file = fopen(la->full_path, "rb");
	if (!upload_file) {
		lfs_log_error(
		        "\n[ERROR] failed to open '%s' for upload\n",
		        la->full_path);
		goto cleanup;
	}

	upload_size = (curl_off_t)get_digit(la->lfs_size);

	up_curl = curl_easy_init();
	if (!up_curl) {
		lfs_log_error("[ERROR] curl_easy_init(up_curl) failed\n");
		goto cleanup;
	}

	upload_headers = curl_slist_append(
	        upload_headers, "Content-Type: application/octet-stream");

	CURL_SETOPT(curl_easy_setopt(
	        up_curl, CURLOPT_ERRORBUFFER, upload_error_buffer));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_URL, res_str.ptr));
	CURL_SETOPT(lfs_apply_credentials(up_curl));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_HTTPHEADER, upload_headers));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_UPLOAD, 1L));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_READFUNCTION, lfs_read_callback));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_READDATA, (void *)upload_file));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_INFILESIZE_LARGE, upload_size));
	CURL_SETOPT(curl_easy_setopt(
	        up_curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_FOLLOWLOCATION, 1L));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_USERAGENT, "git-lfs/3.5.0"));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_CONNECTTIMEOUT, 30L));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_TIMEOUT, 0L));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_LOW_SPEED_LIMIT, 1024L));
	CURL_SETOPT(curl_easy_setopt(up_curl, CURLOPT_LOW_SPEED_TIME, 30L));

	if (status != CURLE_OK) {
		lfs_log_error("\n[ERROR] curl_easy_setopt() failed: %s\n",
		        curl_easy_strerror(status));
		goto cleanup;
	}

	if (lfs_shutdown_requested()) {
		res = CURLE_ABORTED_BY_CALLBACK;
		goto cleanup;
	}

	res = curl_easy_perform(up_curl);
	if (res == CURLE_OK && lfs_shutdown_requested()) {
		res = CURLE_ABORTED_BY_CALLBACK;
		goto cleanup;
	}

	if (res != CURLE_OK) {
		print_curl_error_details(
		        up_curl, res, "object upload",
		        upload_error_buffer);
		goto cleanup;
	}

	curl_easy_getinfo(up_curl, CURLINFO_RESPONSE_CODE, &response_code);
	if (response_code < 200 || response_code >= 300) {
		lfs_log_error(
		        "[ERROR] LFS upload failed for %s: HTTP %ld\n",
		        la->path ? la->path : "(unknown)", response_code);
		goto cleanup;
	}

	goto done;

cleanup:
	lfs_log_error(
	        "[ERROR] LFS upload failed for %s\n",
	        la->full_path ? la->full_path : "(null)");
	git_error_set(GIT_ERROR_FILTER,
	        "lfs: upload failed for '%s' (oid=%s)",
	        la->path ? la->path : "(unknown)",
	        la->lfs_oid ? la->lfs_oid : "(unknown)");
	lfs_notify_transfer_error(
	        la->full_path, la->lfs_oid,
	        "lfs: upload failed");
done:
	if (upload_file)
		fclose(upload_file);
	git_str_dispose(&lfs_info_url);
	git_str_dispose(&lfs_info_data);
	git_str_dispose(&res_str);
	free(response.response);
	if (info_curl)
		curl_easy_cleanup(info_curl);
	if (up_curl)
		curl_easy_cleanup(up_curl);
	if (json_headers)
		curl_slist_free_all(json_headers);
	if (upload_headers)
		curl_slist_free_all(upload_headers);
#ifdef GIT_LFS_PROGRESS
	fflush(stdout);
#endif
	fflush(stderr);
}

/*
 * lfs_transfer
 * -------------
 * Full LFS transfer implementation, invoked from the filter's cleanup
 * callback for both directions:
 *   - smudge (download): batch request, resumable download, atomic rename.
 *   - clean (upload): batch request and basic transfer PUT, via
 *     lfs_upload_object().
 *
 * Parameters:
 *   self    - Filter pointer (unused).
 *   payload - Populated lfs_attrs struct with OID, size, path, etc.
 */
static void lfs_transfer(git_filter *self, void *payload)
{
	struct lfs_attrs *la = (struct lfs_attrs *)payload;
	unsigned long long lfs_expected_size = 0;
	char *tmp_out_file = NULL;
	CURL *info_curl = NULL;
	CURL *dl_curl = NULL;
	CURLcode res = CURLE_OK;
	CURLcode status = CURLE_OK;
	git_str res_str = GIT_STR_INIT;
	git_str lfs_info_url = GIT_STR_INIT;
	git_str lfs_info_data = GIT_STR_INIT;
	struct memory response = { 0 };
	struct curl_slist *chunk = NULL;
	struct FtpFile ftpfile = { 0 };
	struct progress_data progress_d = { 0 };
	char info_error_buffer[CURL_ERROR_SIZE] = { 0 };
	char download_error_buffer[CURL_ERROR_SIZE] = { 0 };
	const char *href_regexp =
	        "\"download\"\\s*:\\s*\\{\\s*\"href\":\"([^\"]+)\"";
	GIT_UNUSED(self);
	if (!la) {
		goto cleanup;
	}

	if (!la->is_download) {
		/* Uploads are disabled unless the embedding application has
		 * explicitly opted in via git_lfs_upload_enabled_set(1); see
		 * the doc comment above that function for rationale. Treat a
		 * disabled upload the same as a missing remote/path: a safe,
		 * silent no-op rather than an error. */
		if (git_lfs_upload_enabled_get())
			lfs_upload_object(la);
		goto done;
	}

	tmp_out_file = append_cstr_to_buffer(la->full_path, "lfs_part");
	if (tmp_out_file == NULL) {
		lfs_log_error("\n[ERROR] lfs create temp filename failed\n");
		goto cleanup;
	}

	lfs_expected_size = get_digit(la->lfs_size);
	ftpfile.filename = tmp_out_file;
	ftpfile.expected_size = (uint64_t)lfs_expected_size;
	ftpfile.written_size = 0;

	/* get a curl handle */
	info_curl = curl_easy_init();
	if (!info_curl) {
		lfs_log_error("[ERROR] curl_easy_init(info_curl) failed\n");
		goto cleanup;
	}

	if (git_str_join(
	            &lfs_info_url, '.', la->url, "git/info/lfs/objects/batch") <
	    0) {
		lfs_log_error("\n[ERROR] failed to create url '%s'\n",
		        la->full_path);
		goto cleanup;
	}

	/* Remove a header curl would otherwise add by itself */
	chunk = curl_slist_append(
	        chunk, "Accept: application/vnd.git-lfs+json");
	/* Add a custom header */
	chunk = curl_slist_append(
	        chunk, "Content-Type: application/vnd.git-lfs+json");
	/* set our custom set of headers */
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_HTTPHEADER, chunk));
	/* First set the URL that is about to receive our POST. This URL
	    can just as well be an https:// URL if that is what should
	    receive the data. */
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_ERRORBUFFER, info_error_buffer));
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_URL, lfs_info_url.ptr));
	CURL_SETOPT(lfs_apply_credentials(info_curl));
	/* Add cURL resiliency */
	/* unlimited data */
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_CONNECTTIMEOUT, 30L));
	/* timeout */
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_TIMEOUT, 0L));
	/* low speed 1KB/s */
	CURL_SETOPT(
	        curl_easy_setopt(info_curl, CURLOPT_LOW_SPEED_LIMIT, 1024L));
	/* for 30s */
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_LOW_SPEED_TIME, 30L));

	if (status != CURLE_OK) {
		lfs_log_error("\n[ERROR] curl_easy_setopt() failed: %s\n",
		        curl_easy_strerror(status));
		goto cleanup;
	}

	if (lfs_build_batch_request(
	            &lfs_info_data, "download", la->lfs_oid, la->lfs_size) <
	    0) {
		lfs_log_error("\n[ERROR] failed to create url '%s'\n",
		        la->full_path);
		goto cleanup;
	}

	/* Now specify the POST data */
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_POSTFIELDS, lfs_info_data.ptr));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA));
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_FOLLOWLOCATION, 1L));

	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_WRITEFUNCTION, write_callback));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_USERAGENT, "git-lfs/3.5.0"));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_WRITEDATA, (void *)&response));
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_CERTINFO, 1L));
	/* Enable xferinfo callback on info_curl so batch request can be
	 * cancelled mid-transfer by lfs_xferinfo_callback returning non-zero. */
	CURL_SETOPT(curl_easy_setopt(info_curl, CURLOPT_NOPROGRESS, 0L));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_XFERINFOFUNCTION, lfs_xferinfo_callback));
	CURL_SETOPT(curl_easy_setopt(
	        info_curl, CURLOPT_XFERINFODATA, &progress_d));

	if (status != CURLE_OK) {
		lfs_log_error("\n[ERROR] curl_easy_setopt() failed: %s\n",
		        curl_easy_strerror(status));
		goto cleanup;
	}
	/* Perform the request, res gets the return code */
	if (lfs_shutdown_requested()) {
		res = CURLE_ABORTED_BY_CALLBACK;
		goto cleanup;
	}
	res = curl_easy_perform(info_curl);
	if (res == CURLE_OK && lfs_shutdown_requested()) {
		res = CURLE_ABORTED_BY_CALLBACK;
		goto cleanup;
	}
	/* Check for errors */
	if (res != CURLE_OK) {
		print_curl_error_details(
		        info_curl, res, "batch request",
		        info_error_buffer);
		goto cleanup;
	}

	/* Copy response JSON */
	if (response.response) {
		git_str_set(&res_str, response.response, response.size);
	}

	/* get a curl handle */
	dl_curl = curl_easy_init();
	if (!dl_curl) {
		lfs_log_error("[ERROR] curl_easy_init(dl_curl) failed\n");
		goto cleanup;
	}

	if (get_lfs_info_match(&res_str, href_regexp) < 0) {
		lfs_log_error("[ERROR] Cannot extract LFS download URL\n");
		goto cleanup;
	}
	/* Progress info */
	progress_d.started_download = time(NULL);
	progress_d.last_print_time = time(NULL);
	/* First set the URL that is about to receive our POST. This URL
	    can just as well be an https:// URL if that is what should
	    receive the data. */
	CURL_SETOPT(curl_easy_setopt(
	        dl_curl, CURLOPT_ERRORBUFFER, download_error_buffer));
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_URL, res_str.ptr));
	CURL_SETOPT(curl_easy_setopt(
	        dl_curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA));
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_FOLLOWLOCATION, 1L));
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_CERTINFO, 1L));
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_USE_SSL, CURLUSESSL_ALL));
	CURL_SETOPT(
	        curl_easy_setopt(dl_curl, CURLOPT_USERAGENT, "git-lfs/3.5.0"));
	CURL_SETOPT(curl_easy_setopt(
	        dl_curl, CURLOPT_WRITEFUNCTION, file_write_callback));
	CURL_SETOPT(
	        curl_easy_setopt(dl_curl, CURLOPT_WRITEDATA, (void *)&ftpfile));

	/* progress bar options */
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_NOPROGRESS, 0L));
	CURL_SETOPT(curl_easy_setopt(
	        dl_curl, CURLOPT_XFERINFOFUNCTION, lfs_xferinfo_callback));
	CURL_SETOPT(curl_easy_setopt(
	        dl_curl, CURLOPT_XFERINFODATA, &progress_d));

	/* Add cURL resiliency */
	/* unlimited data */
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_CONNECTTIMEOUT, 30L));
	/* timeout */
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_TIMEOUT, 0L));
	/* low speed 1KB/s */
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_LOW_SPEED_LIMIT, 1024L));
	/* for 30s */
	CURL_SETOPT(curl_easy_setopt(dl_curl, CURLOPT_LOW_SPEED_TIME, 30L));
	if (status != CURLE_OK) {
		lfs_log_error("\n[ERROR] curl_easy_setopt() failed: %s\n",
		        curl_easy_strerror(status));
		goto cleanup;
	}

	/* Check for resume if previous download failed and we have the
	 * partial file on disk */
	ftpfile.stream = fopen(ftpfile.filename, "r");
	if (ftpfile.stream != NULL) {
		fclose(ftpfile.stream);
		ftpfile.stream = NULL;

		/* First try a resume sequence */
		res = download_with_resume(
		        dl_curl, &ftpfile, g_lfs_resume_attempts,
		        g_lfs_resume_interval_secs);
	} else {
		print_download_info(la->full_path, (size_t)lfs_expected_size);
		/* Perform the request, res gets the return code */
		if (lfs_shutdown_requested()) {
			res = CURLE_ABORTED_BY_CALLBACK;
			goto cleanup;
		}
		res = curl_easy_perform(dl_curl);
		if (res == CURLE_OK && lfs_shutdown_requested()) {
			res = CURLE_ABORTED_BY_CALLBACK;
			goto cleanup;
		}
		if (res == CURLE_OK)
			res = ftpfile_validate_final_size(&ftpfile);
	}

	/* Check for resume of partial download error */
	if (res == CURLE_PARTIAL_FILE) {
#ifdef GIT_LFS_PROGRESS
		printf("[WARN] Got CURLE_PARTIAL_FILE, attempting resume sequence\n");
#endif
		res = download_with_resume(
		        dl_curl, &ftpfile, g_lfs_resume_attempts,
		        g_lfs_resume_interval_secs);
	}

	/* Check for errors */
	if (res != CURLE_OK) {
		lfs_log_error(
		        "[ERROR] Error downloading object: %s (%s)\n",
		        la->path ? la->path : "(unknown)",
		        la->lfs_oid ? la->lfs_oid : "(unknown)");
		print_curl_error_details(
		        dl_curl, res, "object download",
		        download_error_buffer);
		/* Very important to close the file to write any bytes
		 * downloaded */
		if (ftpfile.stream) {
			fclose(ftpfile.stream);
			ftpfile.stream = NULL;
		}
		goto cleanup;
	}

	/* Very important to close the file to write any bytes downloaded */
	if (ftpfile.stream) {
		fclose(ftpfile.stream);
		ftpfile.stream = NULL;
	}

	if (p_rename(tmp_out_file, la->full_path) < 0) {
		int rename_errno = errno;
		lfs_log_error(
		        "\n[ERROR] failed to rename '%s' -> '%s' (errno=%d: %s)\n",
		        tmp_out_file ? tmp_out_file : "(null)", la->full_path,
		        rename_errno, strerror(rename_errno));

		if (rename_errno == ENOENT) {
			int src_exists =
			        (tmp_out_file && p_access(tmp_out_file, F_OK) == 0);
			int dst_exists =
			        (la->full_path && p_access(la->full_path, F_OK) == 0);
			int src_parent_exists =
			        lfs_parent_dir_exists(tmp_out_file);
			int dst_parent_exists =
			        lfs_parent_dir_exists(la->full_path);

			lfs_log_error(
			        "[ERROR] rename ENOENT diagnostics: src_exists=%d src_parent_exists=%d dst_exists=%d dst_parent_exists=%d cancel_requested=%d\n",
			        src_exists, src_parent_exists, dst_exists,
			        dst_parent_exists, lfs_shutdown_requested());
		}
#ifdef _WIN32
		lfs_log_error(
		        "[ERROR] Win32 rename GetLastError=%lu\n",
		        (unsigned long)GetLastError());
#endif
		errno = rename_errno;
		goto cleanup;
	}

	/*
	 * SUCCESS
	 */
	goto done;
	/*
	 * ----------------------------------------------------
	 * Cleanup block — ALWAYS EXECUTED
	 * ----------------------------------------------------
	 */
cleanup:
	lfs_log_error(
	        "[ERROR] LFS download failed for %s\n",
	        la ? la->full_path : "(null)");
	git_error_set(GIT_ERROR_FILTER,
	        "lfs: download failed for '%s' (oid=%s)",
	        la && la->path ? la->path : "(unknown)",
	        la && la->lfs_oid ? la->lfs_oid : "(unknown)");
	lfs_notify_transfer_error(
	        la ? la->full_path : NULL,
	        la ? la->lfs_oid : NULL,
	        "lfs: download failed");
done:
	/* Close stream if open */
	if (ftpfile.stream) {
		fclose(ftpfile.stream);
		ftpfile.stream = NULL;
	}

	/* Free temporary file name */
	free(tmp_out_file);
	/* Libgit2 strings */
	git_str_dispose(&lfs_info_url);
	git_str_dispose(&lfs_info_data);
	git_str_dispose(&res_str);
	/* Free memory buffer for batch response */
	free(response.response);
	/* cURL cleanup */
	if (info_curl)
		curl_easy_cleanup(info_curl);
	if (dl_curl)
		curl_easy_cleanup(dl_curl);
	if (chunk)
		curl_slist_free_all(chunk);

	/* Free payload */
	if (la)
		lfs_attrs_delete(la);

#ifdef GIT_LFS_PROGRESS
	fflush(stdout);
#endif
	fflush(stderr);
}

/*
 * git_lfs_filter_free
 * --------------------
 * Frees filter instance and performs CURL cleanup.
 */
static void git_lfs_filter_free(git_filter *filter)
{
	git__free(filter);
}

/*
 * lfs_resume_env_init_once
 * -------------------------
 * Runs environment configuration initializer exactly once per process.
 */
static void lfs_resume_env_init_once(void)
{
#ifdef _WIN32
	InitOnceExecuteOnce(&lfs_once, lfs_once_cb_win, NULL, NULL);
#else
	pthread_once(&lfs_once, lfs_once_cb_posix);
#endif
}

/*
 * git_lfs_filter_new
 * -------------------
 * Creates and initializes the LFS filter struct used by libgit2.
 *
 * Returns:
 *   Pointer to new git_filter struct, or NULL on allocation error.
 */
git_filter *git_lfs_filter_new(void)
{
	git_filter *f = git__calloc(1, sizeof(git_filter));
	if (f == NULL)
		return NULL;

	/* Initialize env-config exactly once per process */
	lfs_resume_env_init_once();

	f->version = GIT_FILTER_VERSION;
	f->attributes = "lfs";
	f->shutdown = git_lfs_filter_free;
	f->stream = lfs_stream;
	f->check = lfs_check;
	f->cleanup = lfs_transfer;

	return f;
}
