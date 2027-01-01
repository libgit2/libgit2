/*
 * Copyright (C) the libgit2 contributors. All rights reserved.
 *
 * This file is part of libgit2, distributed under the GNU GPL v2 with
 * a Linking Exception. For full terms see the included COPYING file.
 */
#ifndef INCLUDE_checksum_h__
#define INCLUDE_checksum_h__

#include "git2_util.h"

#include <zlib.h>

GIT_INLINE(uint32_t) git__crc32_update(
	uint32_t crc,
	const unsigned char *data,
	size_t len)
{
	uInt chunk_len;

	while (len > 0) {
		chunk_len = (uInt)min(len, INT_MAX);
		crc = (uint32_t)crc32(crc, data, chunk_len);

		data += chunk_len;
		len -= chunk_len;
	}

	return crc;
}

#endif
