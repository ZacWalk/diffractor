// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Cryptographic utilities facade. Provides HMAC-SHA1, CRC32C, FNV-1a hashing and a DCT
// perceptual image hash, used throughout the application.

#ifndef DF_CRYPTO_H
#define DF_CRYPTO_H

#include "df_base.h"
#include "libdesktop/text/number.h"

/* Side of the grayscale reduction df_perceptual_hash consumes. */
enum
{
	DF_PHASH_EXTENT = 32,
	DF_PHASH_PIXELS = 32 * 32
};

/* Bit 0 is never set by a real hash - the DC coefficient it would come from is excluded - so it is
   free to mark an image that was hashed and declined. Callers that persist a hash need to tell
   that apart from "not hashed yet", or they re-read the same picture forever. */
static const uint64_t DF_PHASH_DECLINED = UINT64_C(1);

/* A 64-bit DCT perceptual hash of a 32x32 grayscale reduction, for recognising the same picture
   across a re-encode or a resize. Returns 0 when the image carries too little detail to identify
   it - a blank frame, a solid colour or a plain scanned page - because at that point every such
   image hashes alike and the answer would be confident and wrong. 0 therefore means "no opinion",
   never "matches another zero". */
uint64_t df_perceptual_hash(dd_view_u8 gray);

/* The same picture rotated is a different bitmap, so a quarter turn cannot be recovered from a
   finished hash: it permutes the DCT coefficients and flips the sign of half of them, and a
   "greater than median" bit cannot carry a sign. The four orientations are therefore hashed from
   the pixels and kept together. Index 0 is the picture as stored; each following entry is one
   further quarter turn clockwise. */
typedef struct df_phash_rotations
{
	uint64_t h[4];
} df_phash_rotations;

df_phash_rotations df_perceptual_hash_rotations(dd_view_u8 gray);

static inline bool df_phash_is_usable(uint64_t h)
{
	return h > DF_PHASH_DECLINED;
}

static inline int32_t df_phash_distance(uint64_t left, uint64_t right)
{
	uint64_t x = left ^ right;
	x = x - ((x >> 1) & UINT64_C(0x5555555555555555));
	x = (x & UINT64_C(0x3333333333333333)) + ((x >> 2) & UINT64_C(0x3333333333333333));
	x = (x + (x >> 4)) & UINT64_C(0x0f0f0f0f0f0f0f0f);
	return (int32_t)((x * UINT64_C(0x0101010101010101)) >> 56);
}

/* The closest the two pictures come in any orientation. Only one side needs its rotations: the
   four orientations of the right are the complete orbit, so every relative turn is covered. */
static inline int32_t df_phash_rotations_distance(uint64_t left, df_phash_rotations right)
{
	int32_t result = 64;
	for (size_t i = 0; i < 4; i++)
	{
		if (df_phash_is_usable(right.h[i]))
		{
			const int32_t d = df_phash_distance(left, right.h[i]);
			if (d < result)
			{
				result = d;
			}
		}
	}
	return result;
}

/* Base64-encoded HMAC-SHA1 of data using key_bytes, written into out (needs at least 29 bytes with NUL). */
dd_string df_hmac_sha1(dd_string key_bytes, dd_string data, dd_slice_u8 out);

/* CRC-32C (Castagnoli) via libdesktop. */
static inline uint32_t df_crc32c(dd_view_u8 bytes)
{
	return txt_number_crc32c(bytes);
}

/* 32-bit FNV-1a hash builder over lowercased UTF-8 codepoints and integers. */
typedef struct df_hash_gen
{
	uint32_t h;
} df_hash_gen;

void df_hash_gen_init(df_hash_gen* g);
void df_hash_gen_str(df_hash_gen* g, dd_string s);
void df_hash_gen_i32(df_hash_gen* g, int32_t n);
void df_hash_gen_u32(df_hash_gen* g, uint32_t n);
void df_hash_gen_u64(df_hash_gen* g, uint64_t n);

static inline uint32_t df_hash_gen_result(const df_hash_gen* g)
{
	return g->h;
}

#endif
