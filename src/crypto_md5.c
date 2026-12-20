// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: MD5 hash algorithm implementation. Computes 128-bit message digests
// for data integrity verification.

#include "crypto_md5.h"

#include "libdesktop/sys/system.h"

enum
{
	MD5_S11 = 7,
	MD5_S12 = 12,
	MD5_S13 = 17,
	MD5_S14 = 22,
	MD5_S21 = 5,
	MD5_S22 = 9,
	MD5_S23 = 14,
	MD5_S24 = 20,
	MD5_S31 = 4,
	MD5_S32 = 11,
	MD5_S33 = 16,
	MD5_S34 = 23,
	MD5_S41 = 6,
	MD5_S42 = 10,
	MD5_S43 = 15,
	MD5_S44 = 21
};

static inline uint32_t md5_rotl(uint32_t x, uint32_t n)
{
	return (x << n) | (x >> (32u - n));
}

static inline uint32_t md5_f(uint32_t x, uint32_t y, uint32_t z)
{
	return (x & y) | (~x & z);
}

static inline uint32_t md5_g(uint32_t x, uint32_t y, uint32_t z)
{
	return (x & z) | (y & ~z);
}

static inline uint32_t md5_h(uint32_t x, uint32_t y, uint32_t z)
{
	return x ^ y ^ z;
}

static inline uint32_t md5_i(uint32_t x, uint32_t y, uint32_t z)
{
	return y ^ (x | ~z);
}

static inline void md5_ff(uint32_t* a, uint32_t b, uint32_t c, uint32_t d, uint32_t x, uint32_t s, uint32_t ac)
{
	*a += md5_f(b, c, d) + x + ac;
	*a = md5_rotl(*a, s) + b;
}

static inline void md5_gg(uint32_t* a, uint32_t b, uint32_t c, uint32_t d, uint32_t x, uint32_t s, uint32_t ac)
{
	*a += md5_g(b, c, d) + x + ac;
	*a = md5_rotl(*a, s) + b;
}

static inline void md5_hh(uint32_t* a, uint32_t b, uint32_t c, uint32_t d, uint32_t x, uint32_t s, uint32_t ac)
{
	*a += md5_h(b, c, d) + x + ac;
	*a = md5_rotl(*a, s) + b;
}

static inline void md5_ii(uint32_t* a, uint32_t b, uint32_t c, uint32_t d, uint32_t x, uint32_t s, uint32_t ac)
{
	*a += md5_i(b, c, d) + x + ac;
	*a = md5_rotl(*a, s) + b;
}

static void md5_encode(uint8_t* output, const uint32_t* input, size_t len)
{
	for (size_t i = 0, j = 0; j < len; i++, j += 4)
	{
		output[j] = (uint8_t)(input[i] & 0xffu);
		output[j + 1] = (uint8_t)((input[i] >> 8) & 0xffu);
		output[j + 2] = (uint8_t)((input[i] >> 16) & 0xffu);
		output[j + 3] = (uint8_t)((input[i] >> 24) & 0xffu);
	}
}

static void md5_decode(uint32_t* output, const uint8_t* input, size_t len)
{
	for (size_t i = 0, j = 0; j < len; i++, j += 4)
	{
		output[i] = (uint32_t)input[j] | ((uint32_t)input[j + 1] << 8) | ((uint32_t)input[j + 2] << 16) |
		            ((uint32_t)input[j + 3] << 24);
	}
}

static void md5_transform(df_md5* ctx, const uint8_t* block)
{
	uint32_t a = ctx->state[0];
	uint32_t b = ctx->state[1];
	uint32_t c = ctx->state[2];
	uint32_t d = ctx->state[3];
	uint32_t x[16];

	LD_CHECK(!ctx->finalized);
	md5_decode(x, block, 64);

	/* Round 1 */
	md5_ff(&a, b, c, d, x[0], MD5_S11, UINT32_C(0xd76aa478));
	md5_ff(&d, a, b, c, x[1], MD5_S12, UINT32_C(0xe8c7b756));
	md5_ff(&c, d, a, b, x[2], MD5_S13, UINT32_C(0x242070db));
	md5_ff(&b, c, d, a, x[3], MD5_S14, UINT32_C(0xc1bdceee));
	md5_ff(&a, b, c, d, x[4], MD5_S11, UINT32_C(0xf57c0faf));
	md5_ff(&d, a, b, c, x[5], MD5_S12, UINT32_C(0x4787c62a));
	md5_ff(&c, d, a, b, x[6], MD5_S13, UINT32_C(0xa8304613));
	md5_ff(&b, c, d, a, x[7], MD5_S14, UINT32_C(0xfd469501));
	md5_ff(&a, b, c, d, x[8], MD5_S11, UINT32_C(0x698098d8));
	md5_ff(&d, a, b, c, x[9], MD5_S12, UINT32_C(0x8b44f7af));
	md5_ff(&c, d, a, b, x[10], MD5_S13, UINT32_C(0xffff5bb1));
	md5_ff(&b, c, d, a, x[11], MD5_S14, UINT32_C(0x895cd7be));
	md5_ff(&a, b, c, d, x[12], MD5_S11, UINT32_C(0x6b901122));
	md5_ff(&d, a, b, c, x[13], MD5_S12, UINT32_C(0xfd987193));
	md5_ff(&c, d, a, b, x[14], MD5_S13, UINT32_C(0xa679438e));
	md5_ff(&b, c, d, a, x[15], MD5_S14, UINT32_C(0x49b40821));

	/* Round 2 */
	md5_gg(&a, b, c, d, x[1], MD5_S21, UINT32_C(0xf61e2562));
	md5_gg(&d, a, b, c, x[6], MD5_S22, UINT32_C(0xc040b340));
	md5_gg(&c, d, a, b, x[11], MD5_S23, UINT32_C(0x265e5a51));
	md5_gg(&b, c, d, a, x[0], MD5_S24, UINT32_C(0xe9b6c7aa));
	md5_gg(&a, b, c, d, x[5], MD5_S21, UINT32_C(0xd62f105d));
	md5_gg(&d, a, b, c, x[10], MD5_S22, UINT32_C(0x02441453));
	md5_gg(&c, d, a, b, x[15], MD5_S23, UINT32_C(0xd8a1e681));
	md5_gg(&b, c, d, a, x[4], MD5_S24, UINT32_C(0xe7d3fbc8));
	md5_gg(&a, b, c, d, x[9], MD5_S21, UINT32_C(0x21e1cde6));
	md5_gg(&d, a, b, c, x[14], MD5_S22, UINT32_C(0xc33707d6));
	md5_gg(&c, d, a, b, x[3], MD5_S23, UINT32_C(0xf4d50d87));
	md5_gg(&b, c, d, a, x[8], MD5_S24, UINT32_C(0x455a14ed));
	md5_gg(&a, b, c, d, x[13], MD5_S21, UINT32_C(0xa9e3e905));
	md5_gg(&d, a, b, c, x[2], MD5_S22, UINT32_C(0xfcefa3f8));
	md5_gg(&c, d, a, b, x[7], MD5_S23, UINT32_C(0x676f02d9));
	md5_gg(&b, c, d, a, x[12], MD5_S24, UINT32_C(0x8d2a4c8a));

	/* Round 3 */
	md5_hh(&a, b, c, d, x[5], MD5_S31, UINT32_C(0xfffa3942));
	md5_hh(&d, a, b, c, x[8], MD5_S32, UINT32_C(0x8771f681));
	md5_hh(&c, d, a, b, x[11], MD5_S33, UINT32_C(0x6d9d6122));
	md5_hh(&b, c, d, a, x[14], MD5_S34, UINT32_C(0xfde5380c));
	md5_hh(&a, b, c, d, x[1], MD5_S31, UINT32_C(0xa4beea44));
	md5_hh(&d, a, b, c, x[4], MD5_S32, UINT32_C(0x4bdecfa9));
	md5_hh(&c, d, a, b, x[7], MD5_S33, UINT32_C(0xf6bb4b60));
	md5_hh(&b, c, d, a, x[10], MD5_S34, UINT32_C(0xbebfbc70));
	md5_hh(&a, b, c, d, x[13], MD5_S31, UINT32_C(0x289b7ec6));
	md5_hh(&d, a, b, c, x[0], MD5_S32, UINT32_C(0xeaa127fa));
	md5_hh(&c, d, a, b, x[3], MD5_S33, UINT32_C(0xd4ef3085));
	md5_hh(&b, c, d, a, x[6], MD5_S34, UINT32_C(0x04881d05));
	md5_hh(&a, b, c, d, x[9], MD5_S31, UINT32_C(0xd9d4d039));
	md5_hh(&d, a, b, c, x[12], MD5_S32, UINT32_C(0xe6db99e5));
	md5_hh(&c, d, a, b, x[15], MD5_S33, UINT32_C(0x1fa27cf8));
	md5_hh(&b, c, d, a, x[2], MD5_S34, UINT32_C(0xc4ac5665));

	/* Round 4 */
	md5_ii(&a, b, c, d, x[0], MD5_S41, UINT32_C(0xf4292244));
	md5_ii(&d, a, b, c, x[7], MD5_S42, UINT32_C(0x432aff97));
	md5_ii(&c, d, a, b, x[14], MD5_S43, UINT32_C(0xab9423a7));
	md5_ii(&b, c, d, a, x[5], MD5_S44, UINT32_C(0xfc93a039));
	md5_ii(&a, b, c, d, x[12], MD5_S41, UINT32_C(0x655b59c3));
	md5_ii(&d, a, b, c, x[3], MD5_S42, UINT32_C(0x8f0ccc92));
	md5_ii(&c, d, a, b, x[10], MD5_S43, UINT32_C(0xffeff47d));
	md5_ii(&b, c, d, a, x[1], MD5_S44, UINT32_C(0x85845dd1));
	md5_ii(&a, b, c, d, x[8], MD5_S41, UINT32_C(0x6fa87e4f));
	md5_ii(&d, a, b, c, x[15], MD5_S42, UINT32_C(0xfe2ce6e0));
	md5_ii(&c, d, a, b, x[6], MD5_S43, UINT32_C(0xa3014314));
	md5_ii(&b, c, d, a, x[13], MD5_S44, UINT32_C(0x4e0811a1));
	md5_ii(&a, b, c, d, x[4], MD5_S41, UINT32_C(0xf7537e82));
	md5_ii(&d, a, b, c, x[11], MD5_S42, UINT32_C(0xbd3af235));
	md5_ii(&c, d, a, b, x[2], MD5_S43, UINT32_C(0x2ad7d2bb));
	md5_ii(&b, c, d, a, x[9], MD5_S44, UINT32_C(0xeb86d391));

	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;

	sys_secure_zero(dd_slice_of(x, sizeof x));
}

void df_md5_init(df_md5* ctx)
{
	LD_CHECK(ctx != NULL);
	memset(ctx, 0, sizeof *ctx);
	ctx->state[0] = UINT32_C(0x67452301);
	ctx->state[1] = UINT32_C(0xefcdab89);
	ctx->state[2] = UINT32_C(0x98badcfe);
	ctx->state[3] = UINT32_C(0x10325476);
}

dd_status df_md5_update(df_md5* ctx, dd_view_u8 data)
{
	LD_CHECK(ctx != NULL);
	if (ctx->finalized)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (data.len == 0)
	{
		return DD_OK;
	}

	const size_t size = data.len;
	size_t buffer_index = (ctx->count[0] >> 3) & 0x3Fu;

	const uint64_t bit_count_low = (uint64_t)size << 3;
	const uint64_t bit_count_high = (uint64_t)size >> 29;
	const uint32_t low32 = (uint32_t)bit_count_low;

	ctx->count[0] += low32;
	if (ctx->count[0] < low32)
	{
		ctx->count[1]++;
	}
	ctx->count[1] += (uint32_t)bit_count_high;

	const size_t buffer_space = 64u - buffer_index;
	size_t input_index = 0;

	if (size >= buffer_space)
	{
		memcpy(ctx->buffer + buffer_index, data.p, buffer_space);
		md5_transform(ctx, ctx->buffer);

		for (input_index = buffer_space; input_index + 63u < size; input_index += 64u)
		{
			md5_transform(ctx, data.p + input_index);
		}

		buffer_index = 0;
	}

	if (size > input_index)
	{
		memcpy(ctx->buffer + buffer_index, data.p + input_index, size - input_index);
	}

	return DD_OK;
}

dd_status df_md5_finalize(df_md5* ctx, uint8_t out_digest[DF_MD5_DIGEST_SIZE])
{
	// clang-format off
	static const uint8_t PADDING[64] = {
		0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0,    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
	};
	// clang-format on

	LD_CHECK(ctx != NULL);
	if (ctx->finalized)
	{
		return DD_INVALID_ARGUMENT;
	}

	uint8_t bits[8];
	md5_encode(bits, ctx->count, 8);

	const uint32_t index = (ctx->count[0] >> 3) & 0x3Fu;
	const uint32_t pad_len = index < 56u ? 56u - index : 120u - index;
	(void)df_md5_update(ctx, dd_view_of(PADDING, pad_len));
	(void)df_md5_update(ctx, dd_view_of(bits, sizeof bits));

	md5_encode(ctx->digest, ctx->state, DF_MD5_DIGEST_SIZE);
	if (out_digest != NULL)
	{
		memcpy(out_digest, ctx->digest, DF_MD5_DIGEST_SIZE);
	}

	sys_secure_zero(dd_slice_of(ctx->buffer, sizeof ctx->buffer));
	sys_secure_zero(dd_slice_of(ctx->state, sizeof ctx->state));
	sys_secure_zero(dd_slice_of(ctx->count, sizeof ctx->count));

	ctx->finalized = true;
	return DD_OK;
}

void df_md5_bytes(dd_view_u8 data, uint8_t out_digest[DF_MD5_DIGEST_SIZE])
{
	df_md5 ctx;
	df_md5_init(&ctx);
	(void)df_md5_update(&ctx, data);
	(void)df_md5_finalize(&ctx, out_digest);
}
