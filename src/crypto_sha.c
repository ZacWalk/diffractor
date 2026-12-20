// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SHA-1 and SHA-256 hash algorithm implementations. Computes secure
// message digests for authentication and data integrity.

#include "crypto_sha.h"

enum
{
	SHA1_DIGEST_INTS = 5,
	SHA1_BLOCK_INTS = 16,
	SHA1_BLOCK_BYTES = 64,
	SHA256_BLOCK_SIZE = 64
};

static inline uint32_t sha1_rol(uint32_t value, uint32_t bits)
{
	return (value << bits) | (value >> (32u - bits));
}

static inline uint32_t sha1_blk(uint32_t block[SHA1_BLOCK_INTS], size_t i)
{
	uint32_t v = block[(i + 13u) & 15u] ^ block[(i + 8u) & 15u] ^ block[(i + 2u) & 15u] ^ block[i & 15u];
	block[i & 15u] = sha1_rol(v, 1u);
	return block[i & 15u];
}

static inline void sha1_r0(uint32_t v, uint32_t* w, uint32_t x, uint32_t y, uint32_t* z, const uint32_t block[16],
                           size_t i)
{
	*z += ((*w & (x ^ y)) ^ y) + block[i] + UINT32_C(0x5a827999) + sha1_rol(v, 5u);
	*w = sha1_rol(*w, 30u);
}

static inline void sha1_r1(uint32_t v, uint32_t* w, uint32_t x, uint32_t y, uint32_t* z, uint32_t block[16], size_t i)
{
	*z += ((*w & (x ^ y)) ^ y) + sha1_blk(block, i) + UINT32_C(0x5a827999) + sha1_rol(v, 5u);
	*w = sha1_rol(*w, 30u);
}

static inline void sha1_r2(uint32_t v, uint32_t* w, uint32_t x, uint32_t y, uint32_t* z, uint32_t block[16], size_t i)
{
	*z += (*w ^ x ^ y) + sha1_blk(block, i) + UINT32_C(0x6ed9eba1) + sha1_rol(v, 5u);
	*w = sha1_rol(*w, 30u);
}

static inline void sha1_r3(uint32_t v, uint32_t* w, uint32_t x, uint32_t y, uint32_t* z, uint32_t block[16], size_t i)
{
	*z += (((*w | x) & y) | (*w & x)) + sha1_blk(block, i) + UINT32_C(0x8f1bbcdc) + sha1_rol(v, 5u);
	*w = sha1_rol(*w, 30u);
}

static inline void sha1_r4(uint32_t v, uint32_t* w, uint32_t x, uint32_t y, uint32_t* z, uint32_t block[16], size_t i)
{
	*z += (*w ^ x ^ y) + sha1_blk(block, i) + UINT32_C(0xca62c1d6) + sha1_rol(v, 5u);
	*w = sha1_rol(*w, 30u);
}

static void sha1_buffer_to_block(const uint8_t* buf, uint32_t block[SHA1_BLOCK_INTS])
{
	for (uint32_t i = 0; i < SHA1_BLOCK_INTS; i++)
	{
		block[i] = ((uint32_t)buf[4u * i + 3u]) | ((uint32_t)buf[4u * i + 2u] << 8) |
		           ((uint32_t)buf[4u * i + 1u] << 16) | ((uint32_t)buf[4u * i + 0u] << 24);
	}
}

static void sha1_transform(df_sha1* ctx, uint32_t block[SHA1_BLOCK_INTS])
{
	uint32_t a = ctx->digest[0];
	uint32_t b = ctx->digest[1];
	uint32_t c = ctx->digest[2];
	uint32_t d = ctx->digest[3];
	uint32_t e = ctx->digest[4];

	sha1_r0(a, &b, c, d, &e, block, 0);
	sha1_r0(e, &a, b, c, &d, block, 1);
	sha1_r0(d, &e, a, b, &c, block, 2);
	sha1_r0(c, &d, e, a, &b, block, 3);
	sha1_r0(b, &c, d, e, &a, block, 4);
	sha1_r0(a, &b, c, d, &e, block, 5);
	sha1_r0(e, &a, b, c, &d, block, 6);
	sha1_r0(d, &e, a, b, &c, block, 7);
	sha1_r0(c, &d, e, a, &b, block, 8);
	sha1_r0(b, &c, d, e, &a, block, 9);
	sha1_r0(a, &b, c, d, &e, block, 10);
	sha1_r0(e, &a, b, c, &d, block, 11);
	sha1_r0(d, &e, a, b, &c, block, 12);
	sha1_r0(c, &d, e, a, &b, block, 13);
	sha1_r0(b, &c, d, e, &a, block, 14);
	sha1_r0(a, &b, c, d, &e, block, 15);
	sha1_r1(e, &a, b, c, &d, block, 16);
	sha1_r1(d, &e, a, b, &c, block, 17);
	sha1_r1(c, &d, e, a, &b, block, 18);
	sha1_r1(b, &c, d, e, &a, block, 19);
	sha1_r2(a, &b, c, d, &e, block, 20);
	sha1_r2(e, &a, b, c, &d, block, 21);
	sha1_r2(d, &e, a, b, &c, block, 22);
	sha1_r2(c, &d, e, a, &b, block, 23);
	sha1_r2(b, &c, d, e, &a, block, 24);
	sha1_r2(a, &b, c, d, &e, block, 25);
	sha1_r2(e, &a, b, c, &d, block, 26);
	sha1_r2(d, &e, a, b, &c, block, 27);
	sha1_r2(c, &d, e, a, &b, block, 28);
	sha1_r2(b, &c, d, e, &a, block, 29);
	sha1_r2(a, &b, c, d, &e, block, 30);
	sha1_r2(e, &a, b, c, &d, block, 31);
	sha1_r2(d, &e, a, b, &c, block, 32);
	sha1_r2(c, &d, e, a, &b, block, 33);
	sha1_r2(b, &c, d, e, &a, block, 34);
	sha1_r2(a, &b, c, d, &e, block, 35);
	sha1_r2(e, &a, b, c, &d, block, 36);
	sha1_r2(d, &e, a, b, &c, block, 37);
	sha1_r2(c, &d, e, a, &b, block, 38);
	sha1_r2(b, &c, d, e, &a, block, 39);
	sha1_r3(a, &b, c, d, &e, block, 40);
	sha1_r3(e, &a, b, c, &d, block, 41);
	sha1_r3(d, &e, a, b, &c, block, 42);
	sha1_r3(c, &d, e, a, &b, block, 43);
	sha1_r3(b, &c, d, e, &a, block, 44);
	sha1_r3(a, &b, c, d, &e, block, 45);
	sha1_r3(e, &a, b, c, &d, block, 46);
	sha1_r3(d, &e, a, b, &c, block, 47);
	sha1_r3(c, &d, e, a, &b, block, 48);
	sha1_r3(b, &c, d, e, &a, block, 49);
	sha1_r3(a, &b, c, d, &e, block, 50);
	sha1_r3(e, &a, b, c, &d, block, 51);
	sha1_r3(d, &e, a, b, &c, block, 52);
	sha1_r3(c, &d, e, a, &b, block, 53);
	sha1_r3(b, &c, d, e, &a, block, 54);
	sha1_r3(a, &b, c, d, &e, block, 55);
	sha1_r3(e, &a, b, c, &d, block, 56);
	sha1_r3(d, &e, a, b, &c, block, 57);
	sha1_r3(c, &d, e, a, &b, block, 58);
	sha1_r3(b, &c, d, e, &a, block, 59);
	sha1_r4(a, &b, c, d, &e, block, 60);
	sha1_r4(e, &a, b, c, &d, block, 61);
	sha1_r4(d, &e, a, b, &c, block, 62);
	sha1_r4(c, &d, e, a, &b, block, 63);
	sha1_r4(b, &c, d, e, &a, block, 64);
	sha1_r4(a, &b, c, d, &e, block, 65);
	sha1_r4(e, &a, b, c, &d, block, 66);
	sha1_r4(d, &e, a, b, &c, block, 67);
	sha1_r4(c, &d, e, a, &b, block, 68);
	sha1_r4(b, &c, d, e, &a, block, 69);
	sha1_r4(a, &b, c, d, &e, block, 70);
	sha1_r4(e, &a, b, c, &d, block, 71);
	sha1_r4(d, &e, a, b, &c, block, 72);
	sha1_r4(c, &d, e, a, &b, block, 73);
	sha1_r4(b, &c, d, e, &a, block, 74);
	sha1_r4(a, &b, c, d, &e, block, 75);
	sha1_r4(e, &a, b, c, &d, block, 76);
	sha1_r4(d, &e, a, b, &c, block, 77);
	sha1_r4(c, &d, e, a, &b, block, 78);
	sha1_r4(b, &c, d, e, &a, block, 79);

	ctx->digest[0] += a;
	ctx->digest[1] += b;
	ctx->digest[2] += c;
	ctx->digest[3] += d;
	ctx->digest[4] += e;
	ctx->transforms++;
}

void df_sha1_init(df_sha1* ctx)
{
	LD_CHECK(ctx != NULL);
	ctx->digest[0] = UINT32_C(0x67452301);
	ctx->digest[1] = UINT32_C(0xefcdab89);
	ctx->digest[2] = UINT32_C(0x98badcfe);
	ctx->digest[3] = UINT32_C(0x10325476);
	ctx->digest[4] = UINT32_C(0xc3d2e1f0);
	ctx->transforms = 0;
	ctx->buffer_len = 0;
}

void df_sha1_update(df_sha1* ctx, dd_view_u8 input)
{
	LD_CHECK(ctx != NULL);
	if (input.len == 0)
	{
		return;
	}

	const uint8_t* data = input.p;
	size_t remaining = input.len;

	if (ctx->buffer_len > 0)
	{
		const size_t space = SHA1_BLOCK_BYTES - ctx->buffer_len;
		const size_t fill = remaining < space ? remaining : space;
		memcpy(ctx->buffer + ctx->buffer_len, data, fill);
		ctx->buffer_len += fill;
		data += fill;
		remaining -= fill;

		if (ctx->buffer_len == SHA1_BLOCK_BYTES)
		{
			uint32_t block[SHA1_BLOCK_INTS];
			sha1_buffer_to_block(ctx->buffer, block);
			sha1_transform(ctx, block);
			ctx->buffer_len = 0;
		}
	}

	while (remaining >= SHA1_BLOCK_BYTES)
	{
		uint32_t block[SHA1_BLOCK_INTS];
		sha1_buffer_to_block(data, block);
		sha1_transform(ctx, block);
		data += SHA1_BLOCK_BYTES;
		remaining -= SHA1_BLOCK_BYTES;
	}

	if (remaining > 0)
	{
		memcpy(ctx->buffer, data, remaining);
		ctx->buffer_len = remaining;
	}
}

void df_sha1_final(df_sha1* ctx, uint8_t digest_result[DF_SHA1_DIGEST_SIZE])
{
	LD_CHECK(ctx != NULL);
	LD_CHECK(digest_result != NULL);

	const uint64_t total_bits = (ctx->transforms * SHA1_BLOCK_BYTES + ctx->buffer_len) * 8u;
	ctx->buffer[ctx->buffer_len++] = 0x80;
	const size_t orig_size = ctx->buffer_len;

	while (ctx->buffer_len < SHA1_BLOCK_BYTES)
	{
		ctx->buffer[ctx->buffer_len++] = 0x00;
	}

	uint32_t block[SHA1_BLOCK_INTS];
	sha1_buffer_to_block(ctx->buffer, block);

	if (orig_size > SHA1_BLOCK_BYTES - 8u)
	{
		sha1_transform(ctx, block);
		for (uint32_t i = 0; i < SHA1_BLOCK_INTS - 2u; i++)
		{
			block[i] = 0;
		}
	}

	block[SHA1_BLOCK_INTS - 1] = (uint32_t)total_bits;
	block[SHA1_BLOCK_INTS - 2] = (uint32_t)(total_bits >> 32);
	sha1_transform(ctx, block);

	for (size_t i = 0; i < SHA1_DIGEST_INTS; i++)
	{
		const uint32_t v = ctx->digest[i];
		digest_result[i * 4u + 0u] = (uint8_t)(v >> 24);
		digest_result[i * 4u + 1u] = (uint8_t)(v >> 16);
		digest_result[i * 4u + 2u] = (uint8_t)(v >> 8);
		digest_result[i * 4u + 3u] = (uint8_t)v;
	}

	df_sha1_init(ctx);
}

/* ---- SHA-256 ------------------------------------------------------------------------------------------------- */

static inline uint32_t sha2_rotr(uint32_t x, uint32_t n)
{
	return (x >> n) | (x << (32u - n));
}

static inline uint32_t sha2_ch(uint32_t x, uint32_t y, uint32_t z)
{
	return (x & y) ^ (~x & z);
}

static inline uint32_t sha2_maj(uint32_t x, uint32_t y, uint32_t z)
{
	return (x & y) ^ (x & z) ^ (y & z);
}

static inline uint32_t sha256_f1(uint32_t x)
{
	return sha2_rotr(x, 2u) ^ sha2_rotr(x, 13u) ^ sha2_rotr(x, 22u);
}

static inline uint32_t sha256_f2(uint32_t x)
{
	return sha2_rotr(x, 6u) ^ sha2_rotr(x, 11u) ^ sha2_rotr(x, 25u);
}

static inline uint32_t sha256_f3(uint32_t x)
{
	return sha2_rotr(x, 7u) ^ sha2_rotr(x, 18u) ^ (x >> 3);
}

static inline uint32_t sha256_f4(uint32_t x)
{
	return sha2_rotr(x, 17u) ^ sha2_rotr(x, 19u) ^ (x >> 10);
}

static inline void sha2_unpack32(uint32_t x, uint8_t* str)
{
	str[3] = (uint8_t)x;
	str[2] = (uint8_t)(x >> 8);
	str[1] = (uint8_t)(x >> 16);
	str[0] = (uint8_t)(x >> 24);
}

static inline uint32_t sha2_pack32(const uint8_t* str)
{
	return ((uint32_t)str[3]) | ((uint32_t)str[2] << 8) | ((uint32_t)str[1] << 16) | ((uint32_t)str[0] << 24);
}

// clang-format off
static const uint32_t SHA256_K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
	0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
	0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
	0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
	0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
	0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
	0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
	0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
	0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};
// clang-format on

static void sha256_transform(df_sha256* ctx, const uint8_t* message, size_t block_nb)
{
	uint32_t w[64];
	uint32_t wv[8];

	for (size_t i = 0; i < block_nb; i++)
	{
		const uint8_t* sub_block = message + (i << 6);
		for (size_t j = 0; j < 16; j++)
		{
			w[j] = sha2_pack32(&sub_block[j << 2]);
		}
		for (size_t j = 16; j < 64; j++)
		{
			w[j] = sha256_f4(w[j - 2]) + w[j - 7] + sha256_f3(w[j - 15]) + w[j - 16];
		}
		for (size_t j = 0; j < 8; j++)
		{
			wv[j] = ctx->h[j];
		}
		for (size_t j = 0; j < 64; j++)
		{
			const uint32_t t1 = wv[7] + sha256_f2(wv[4]) + sha2_ch(wv[4], wv[5], wv[6]) + SHA256_K[j] + w[j];
			const uint32_t t2 = sha256_f1(wv[0]) + sha2_maj(wv[0], wv[1], wv[2]);
			wv[7] = wv[6];
			wv[6] = wv[5];
			wv[5] = wv[4];
			wv[4] = wv[3] + t1;
			wv[3] = wv[2];
			wv[2] = wv[1];
			wv[1] = wv[0];
			wv[0] = t1 + t2;
		}
		for (size_t j = 0; j < 8; j++)
		{
			ctx->h[j] += wv[j];
		}
	}
}

void df_sha256_init(df_sha256* ctx)
{
	LD_CHECK(ctx != NULL);
	ctx->h[0] = UINT32_C(0x6a09e667);
	ctx->h[1] = UINT32_C(0xbb67ae85);
	ctx->h[2] = UINT32_C(0x3c6ef372);
	ctx->h[3] = UINT32_C(0xa54ff53a);
	ctx->h[4] = UINT32_C(0x510e527f);
	ctx->h[5] = UINT32_C(0x9b05688c);
	ctx->h[6] = UINT32_C(0x1f83d9ab);
	ctx->h[7] = UINT32_C(0x5be0cd19);
	ctx->tot_len = 0;
	ctx->len = 0;
}

void df_sha256_update(df_sha256* ctx, dd_view_u8 cs)
{
	LD_CHECK(ctx != NULL);
	if (cs.len == 0)
	{
		return;
	}

	const size_t len = cs.len;
	const uint8_t* input = cs.p;
	const size_t tmp_len = SHA256_BLOCK_SIZE - ctx->len;
	size_t rem_len = len < tmp_len ? len : tmp_len;

	memcpy(&ctx->block[ctx->len], input, rem_len);

	if (ctx->len + len < SHA256_BLOCK_SIZE)
	{
		ctx->len += len;
		return;
	}

	const size_t new_len = len - rem_len;
	const size_t block_nb = new_len / SHA256_BLOCK_SIZE;
	const uint8_t* shifted_message = input + rem_len;

	sha256_transform(ctx, ctx->block, 1);
	sha256_transform(ctx, shifted_message, block_nb);

	rem_len = new_len % SHA256_BLOCK_SIZE;
	if (rem_len > 0)
	{
		memcpy(ctx->block, &shifted_message[block_nb << 6], rem_len);
	}

	ctx->len = rem_len;
	ctx->tot_len += (block_nb + 1u) << 6;
}

void df_sha256_final(df_sha256* ctx, uint8_t digest[DF_SHA256_DIGEST_SIZE])
{
	LD_CHECK(ctx != NULL);
	LD_CHECK(digest != NULL);

	const size_t block_nb = 1u + ((SHA256_BLOCK_SIZE - 9u < (ctx->len % SHA256_BLOCK_SIZE)) ? 1u : 0u);
	const uint64_t len_b = ((uint64_t)ctx->tot_len + ctx->len) << 3;
	const size_t pm_len = block_nb << 6;

	memset(ctx->block + ctx->len, 0, pm_len - ctx->len);
	ctx->block[ctx->len] = 0x80;

	sha2_unpack32((uint32_t)(len_b >> 32), ctx->block + pm_len - 8);
	sha2_unpack32((uint32_t)len_b, ctx->block + pm_len - 4);
	sha256_transform(ctx, ctx->block, block_nb);

	for (size_t i = 0; i < 8; i++)
	{
		sha2_unpack32(ctx->h[i], &digest[i << 2]);
	}

	df_sha256_init(ctx);
}

static dd_string bytes_to_hex(dd_view_u8 bytes, dd_slice_u8 out)
{
	static const char hex[] = "0123456789abcdef";
	if (out.len == 0)
	{
		return df_string_empty();
	}
	const size_t max_bytes = (out.len - 1u) / 2u;
	const size_t count = bytes.len < max_bytes ? bytes.len : max_bytes;
	for (size_t i = 0; i < count; i++)
	{
		out.p[i * 2u] = (uint8_t)hex[bytes.p[i] >> 4];
		out.p[i * 2u + 1u] = (uint8_t)hex[bytes.p[i] & 0x0Fu];
	}
	out.p[count * 2u] = 0;
	dd_string r = {out.p, count * 2u};
	return r;
}

dd_string df_to_sha1(dd_string input, dd_slice_u8 out)
{
	df_sha1 checksum;
	uint8_t digest[DF_SHA1_DIGEST_SIZE];
	df_sha1_init(&checksum);
	df_sha1_update(&checksum, dd_string_bytes(input));
	df_sha1_final(&checksum, digest);
	return bytes_to_hex(dd_view_of(digest, sizeof digest), out);
}

dd_string df_to_sha256(dd_string input, dd_slice_u8 out)
{
	df_sha256 checksum;
	uint8_t digest[DF_SHA256_DIGEST_SIZE];
	df_sha256_init(&checksum);
	df_sha256_update(&checksum, dd_string_bytes(input));
	df_sha256_final(&checksum, digest);
	return bytes_to_hex(dd_view_of(digest, sizeof digest), out);
}
