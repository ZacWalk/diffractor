// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SHA-1 and SHA-256 hash algorithm implementations. Computes secure
// cryptographic digests for data integrity and authentication.

#ifndef DF_CRYPTO_SHA_H
#define DF_CRYPTO_SHA_H

#include "df_base.h"

enum
{
	DF_SHA1_DIGEST_SIZE = 20,
	DF_SHA1_HEX_SIZE = 40,
	DF_SHA256_DIGEST_SIZE = 32,
	DF_SHA256_HEX_SIZE = 64
};

typedef struct df_sha1
{
	uint8_t buffer[64];
	size_t buffer_len;
	uint64_t transforms;
	uint32_t digest[5];
} df_sha1;

void df_sha1_init(df_sha1* ctx);
void df_sha1_update(df_sha1* ctx, dd_view_u8 data);
void df_sha1_final(df_sha1* ctx, uint8_t digest[DF_SHA1_DIGEST_SIZE]);

typedef struct df_sha256
{
	size_t tot_len;
	size_t len;
	uint8_t block[128];
	uint32_t h[8];
} df_sha256;

void df_sha256_init(df_sha256* ctx);
void df_sha256_update(df_sha256* ctx, dd_view_u8 data);
void df_sha256_final(df_sha256* ctx, uint8_t digest[DF_SHA256_DIGEST_SIZE]);

/* Lowercase hex SHA-1 of input, written into out (at least DF_SHA1_HEX_SIZE bytes, or NUL-terminated if room). */
dd_string df_to_sha1(dd_string input, dd_slice_u8 out);

/* Lowercase hex SHA-256 of input, written into out (at least DF_SHA256_HEX_SIZE bytes, or NUL-terminated if room). */
dd_string df_to_sha256(dd_string input, dd_slice_u8 out);

#endif
