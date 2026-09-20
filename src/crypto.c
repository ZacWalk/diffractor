// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Cryptographic utilities including HMAC-SHA1, CRC32C, FNV-1a hashing, and
// DCT perceptual image hashing for duplicate detection and authentication.

#include "crypto.h"

#include "crypto_sha.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/base64.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/utf.h"

#include <math.h>

enum
{
	SHA1_BLOCK_SIZE = 64,
	PHASH_BLOCK = 8
};

static const double PHASH_MIN_DEVIATION = 1.0;
static const double DF_PI = 3.14159265358979323846;

dd_string df_hmac_sha1(dd_string key, dd_string data, dd_slice_u8 out)
{
	df_sha1 sha1;
	uint8_t hash[SHA1_BLOCK_SIZE];
	uint8_t ipad[SHA1_BLOCK_SIZE];
	uint8_t opad[SHA1_BLOCK_SIZE];

	memset(hash, 0, sizeof hash);
	df_sha1_init(&sha1);

	if (key.len > SHA1_BLOCK_SIZE)
	{
		df_sha1_update(&sha1, dd_string_bytes(key));
		df_sha1_final(&sha1, hash);
	}
	else if (key.len > 0)
	{
		memcpy(hash, key.p, key.len);
	}

	for (size_t i = 0; i < SHA1_BLOCK_SIZE; i++)
	{
		ipad[i] = 0x36u ^ hash[i];
		opad[i] = 0x5cu ^ hash[i];
	}

	df_sha1_update(&sha1, dd_view_of(ipad, SHA1_BLOCK_SIZE));
	df_sha1_update(&sha1, dd_string_bytes(data));
	df_sha1_final(&sha1, hash);

	df_sha1_update(&sha1, dd_view_of(opad, SHA1_BLOCK_SIZE));
	df_sha1_update(&sha1, dd_view_of(hash, DF_SHA1_DIGEST_SIZE));
	df_sha1_final(&sha1, hash);

	size_t written = 0;
	if (txt_base64_encode(dd_view_of(hash, DF_SHA1_DIGEST_SIZE), out, &written) != DD_OK)
	{
		return df_string_empty();
	}
	if (written < out.len)
	{
		out.p[written] = 0;
	}
	dd_string result = {out.p, written};
	return result;
}

/* ---- Perceptual hash ----------------------------------------------------------------------------------------- */

static sys_mutex phash_basis_lock;
static bool phash_basis_ready = false;
static double phash_basis_table[PHASH_BLOCK * DF_PHASH_EXTENT];

static const double* phash_basis(void)
{
	sys_mutex_lock_exclusive(&phash_basis_lock);
	if (!phash_basis_ready)
	{
		for (size_t u = 0; u < PHASH_BLOCK; ++u)
		{
			for (size_t x = 0; x < DF_PHASH_EXTENT; ++x)
			{
				const double num = (2.0 * (double)x + 1.0) * (double)u * DF_PI;
				phash_basis_table[u * DF_PHASH_EXTENT + x] = cos(num / (2.0 * (double)DF_PHASH_EXTENT));
			}
		}
		phash_basis_ready = true;
	}
	sys_mutex_unlock_exclusive(&phash_basis_lock);
	return phash_basis_table;
}

uint64_t df_perceptual_hash(dd_view_u8 gray)
{
	if (gray.p == NULL || gray.len < DF_PHASH_PIXELS)
	{
		return 0;
	}

	const double* basis = phash_basis();
	double rows[PHASH_BLOCK * DF_PHASH_EXTENT];
	double row[DF_PHASH_EXTENT];

	for (size_t y = 0; y < DF_PHASH_EXTENT; ++y)
	{
		for (size_t x = 0; x < DF_PHASH_EXTENT; ++x)
		{
			row[x] = (double)gray.p[y * DF_PHASH_EXTENT + x];
		}

		for (size_t u = 0; u < PHASH_BLOCK; ++u)
		{
			double sum = 0.0;
			for (size_t x = 0; x < DF_PHASH_EXTENT; ++x)
			{
				sum += row[x] * basis[u * DF_PHASH_EXTENT + x];
			}
			rows[u * DF_PHASH_EXTENT + y] = sum;
		}
	}

	double coefficients[PHASH_BLOCK * PHASH_BLOCK];

	for (size_t u = 0; u < PHASH_BLOCK; ++u)
	{
		for (size_t v = 0; v < PHASH_BLOCK; ++v)
		{
			double sum = 0.0;
			for (size_t y = 0; y < DF_PHASH_EXTENT; ++y)
			{
				sum += rows[v * DF_PHASH_EXTENT + y] * basis[u * DF_PHASH_EXTENT + y];
			}
			coefficients[u * PHASH_BLOCK + v] = sum;
		}
	}

	enum
	{
		RANKED_COUNT = PHASH_BLOCK * PHASH_BLOCK - 1
	};
	double ranked[RANKED_COUNT];
	memcpy(ranked, coefficients + 1, sizeof ranked);

	/* Insertion sort over 63 doubles to find the exact median element. */
	for (size_t i = 1; i < RANKED_COUNT; ++i)
	{
		const double key = ranked[i];
		size_t j = i;
		while (j > 0 && ranked[j - 1] > key)
		{
			ranked[j] = ranked[j - 1];
			--j;
		}
		ranked[j] = key;
	}

	const double median = ranked[RANKED_COUNT / 2];

	double deviation = 0.0;
	for (size_t i = 1; i < PHASH_BLOCK * PHASH_BLOCK; ++i)
	{
		deviation += fabs(coefficients[i] - median);
	}

	if ((deviation / (double)RANKED_COUNT) < PHASH_MIN_DEVIATION)
	{
		return 0;
	}

	uint64_t result = 0;
	for (size_t i = 1; i < PHASH_BLOCK * PHASH_BLOCK; ++i)
	{
		if (coefficients[i] > median)
		{
			result |= UINT64_C(1) << i;
		}
	}

	return result == 0 ? UINT64_C(2) : result;
}

static void rotate_quarter_turn(uint8_t grid[DF_PHASH_PIXELS])
{
	uint8_t rotated[DF_PHASH_PIXELS];
	for (size_t r = 0; r < DF_PHASH_EXTENT; ++r)
	{
		for (size_t c = 0; c < DF_PHASH_EXTENT; ++c)
		{
			rotated[c * DF_PHASH_EXTENT + (DF_PHASH_EXTENT - 1u - r)] = grid[r * DF_PHASH_EXTENT + c];
		}
	}
	memcpy(grid, rotated, DF_PHASH_PIXELS);
}

df_phash_rotations df_perceptual_hash_rotations(dd_view_u8 gray)
{
	df_phash_rotations result;
	memset(&result, 0, sizeof result);

	if (gray.p == NULL || gray.len < DF_PHASH_PIXELS)
	{
		return result;
	}

	uint8_t grid[DF_PHASH_PIXELS];
	memcpy(grid, gray.p, DF_PHASH_PIXELS);

	for (size_t i = 0; i < 4; ++i)
	{
		result.h[i] = df_perceptual_hash(dd_view_of(grid, DF_PHASH_PIXELS));
		rotate_quarter_turn(grid);
	}

	for (size_t i = 0; i < 4; ++i)
	{
		if (!df_phash_is_usable(result.h[i]))
		{
			memset(&result, 0, sizeof result);
			break;
		}
	}

	return result;
}

/* ---- FNV-1a hash generator ----------------------------------------------------------------------------------- */

static const uint32_t FNV_32_PRIME = UINT32_C(0x01000193);
static const uint32_t FNV_32_INIT = UINT32_C(0x811c9dc5);

void df_hash_gen_init(df_hash_gen* g)
{
	LD_CHECK(g != NULL);
	g->h = FNV_32_INIT;
}

void df_hash_gen_str(df_hash_gen* g, dd_string s)
{
	LD_CHECK(g != NULL);
	size_t pos = 0;
	while (pos < s.len)
	{
		const uint32_t cp = txt_utf8_pop(s, &pos);
		g->h ^= txt_to_lower(cp);
		g->h *= FNV_32_PRIME;
	}
}

void df_hash_gen_i32(df_hash_gen* g, int32_t n)
{
	LD_CHECK(g != NULL);
	g->h ^= (uint32_t)n;
	g->h *= FNV_32_PRIME;
}

void df_hash_gen_u32(df_hash_gen* g, uint32_t n)
{
	LD_CHECK(g != NULL);
	g->h ^= n;
	g->h *= FNV_32_PRIME;
}

void df_hash_gen_u64(df_hash_gen* g, uint64_t n)
{
	LD_CHECK(g != NULL);
	g->h ^= (uint32_t)n;
	g->h *= FNV_32_PRIME;
	g->h ^= (uint32_t)(n >> 32);
	g->h *= FNV_32_PRIME;
}
