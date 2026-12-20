// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: MD5 hash algorithm implementation. Computes 128-bit message digests
// for data integrity verification and identifier generation.

#ifndef DF_CRYPTO_MD5_H
#define DF_CRYPTO_MD5_H

#include "df_base.h"

enum
{
	DF_MD5_DIGEST_SIZE = 16
};

typedef struct df_md5
{
	bool finalized;
	uint32_t state[4];
	uint32_t count[2]; /* number of bits, mod 2^64 */
	uint8_t buffer[64];
	uint8_t digest[DF_MD5_DIGEST_SIZE];
} df_md5;

/* Initializes an MD5 context for a new digest. */
void df_md5_init(df_md5* ctx);

/* Feeds data into ctx. Returns DD_INVALID_ARGUMENT if ctx was already finalized. */
dd_status df_md5_update(df_md5* ctx, dd_view_u8 data);

/* Finalizes ctx, writes the 16-byte digest into ctx->digest (and out_digest if non-NULL), and zeroes sensitive state.
   Returns DD_INVALID_ARGUMENT if ctx was already finalized. */
dd_status df_md5_finalize(df_md5* ctx, uint8_t out_digest[DF_MD5_DIGEST_SIZE]);

/* Convenience one-shot: hashes data and writes the 16-byte digest to out_digest. */
void df_md5_bytes(dd_view_u8 data, uint8_t out_digest[DF_MD5_DIGEST_SIZE]);

#endif
