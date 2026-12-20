// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Counts the words in names and text for the index's summaries of a collection, leaving out
// numbers, cameras' numbered file names and filler words; and decodes the character references in XML text,
// which media managers' .nfo files are read through.

#include "util_text.h"

#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"

static bool is_ascii_punct_or_space(uint8_t c)
{
	if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v')
	{
		return true;
	}
	if ((c >= 33u && c <= 47u) || (c >= 58u && c <= 64u) || (c >= 91u && c <= 96u) || (c >= 123u && c <= 126u))
	{
		return true;
	}
	return false;
}

static bool is_num_token(dd_string text)
{
	if (text.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < text.len; i++)
	{
		if (text.p[i] < '0' || text.p[i] > '9')
		{
			return false;
		}
	}
	return true;
}

static bool is_num_token_with_prefix(dd_string text, dd_string prefix)
{
	if (text.len < prefix.len)
	{
		return false;
	}
	if (memcmp(text.p, prefix.p, prefix.len) != 0)
	{
		return false;
	}
	const dd_string rest = {text.p + prefix.len, text.len - prefix.len};
	return is_num_token(rest);
}

static bool is_wanted_word(dd_string text)
{
	if (text.len <= 2)
	{
		return false;
	}
	if (is_num_token(text))
	{
		return false;
	}
	if (is_num_token_with_prefix(text, df_cs("DSC")))
	{
		return false;
	}
	if (is_num_token_with_prefix(text, df_cs("DSCF")))
	{
		return false;
	}
	if (is_num_token_with_prefix(text, df_cs("Image")))
	{
		return false;
	}
	if (is_num_token_with_prefix(text, df_cs("IMG_")))
	{
		return false;
	}
	if (is_num_token_with_prefix(text, df_cs("IMGP")))
	{
		return false;
	}
	if (is_num_token_with_prefix(text, df_cs("MVI_")))
	{
		return false;
	}
	if (is_num_token_with_prefix(text, df_cs("PIC_")))
	{
		return false;
	}
	if (is_num_token_with_prefix(text, df_cs("SN")))
	{
		return false;
	}
	if (df_text_ieq(text, df_cs("and")))
	{
		return false;
	}
	return true;
}

void df_text_word_counts_init(df_text_word_counts* c)
{
	LD_CHECK(c != NULL);
	df_hash_init(&c->index);
	df_array_init(&c->entries, sizeof(df_text_word_count));
	dd_arena_init_growable(&c->arena, df_alloc(), 4096);
}

void df_text_word_counts_free(df_text_word_counts* c)
{
	LD_CHECK(c != NULL);
	df_hash_free(&c->index);
	df_array_free(&c->entries);
	dd_arena_free(&c->arena);
}

void df_text_word_counts_clear(df_text_word_counts* c)
{
	LD_CHECK(c != NULL);
	df_hash_clear(&c->index);
	df_array_clear(&c->entries);
	dd_arena_free(&c->arena);
	dd_arena_init_growable(&c->arena, df_alloc(), 4096);
}

static dd_status add_word_count(df_text_word_counts* counts, dd_string word)
{
	const uint64_t key = df_hash_string_nocase(word);
	uint64_t existing_idx = 0;

	if (df_hash_get(&counts->index, key, &existing_idx))
	{
		df_text_word_count* entry = (df_text_word_count*)df_array_at(&counts->entries, (size_t)existing_idx);
		entry->count += 1;
		return DD_OK;
	}

	uint8_t* copy = (uint8_t*)dd_arena_alloc(&counts->arena, word.len + 1u, 1);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	memcpy(copy, word.p, word.len);
	copy[word.len] = 0;

	const size_t new_idx = counts->entries.count;
	df_text_word_count* entry = (df_text_word_count*)df_array_push(&counts->entries);
	if (entry == NULL)
	{
		return DD_NO_MEMORY;
	}
	entry->word.p = copy;
	entry->word.len = word.len;
	entry->count = 1;

	return df_hash_put(&counts->index, key, (uint64_t)new_idx);
}

dd_status df_text_count_ranges(df_text_word_counts* counts, dd_string text)
{
	LD_CHECK(counts != NULL);
	if (text.len == 0)
	{
		return DD_OK;
	}

	size_t split_start = SIZE_MAX;
	size_t split_len = 0;

	for (size_t i = 0; i < text.len; i++)
	{
		if (!is_ascii_punct_or_space(text.p[i]))
		{
			if (split_start == SIZE_MAX)
			{
				split_start = i;
			}
			split_len += 1;
		}
		else
		{
			if (split_start != SIZE_MAX && split_len > 0)
			{
				const dd_string raw = {text.p + split_start, split_len};
				const dd_string part = txt_str_trim(raw);
				if (part.len > 0 && is_wanted_word(part))
				{
					const dd_status st = add_word_count(counts, part);
					if (st != DD_OK)
					{
						return st;
					}
				}
			}
			split_start = SIZE_MAX;
			split_len = 0;
		}
	}

	if (split_start != SIZE_MAX && split_len > 0)
	{
		const dd_string raw = {text.p + split_start, split_len};
		const dd_string last = txt_str_trim(raw);
		if (last.len > 0 && is_wanted_word(last))
		{
			const dd_status st = add_word_count(counts, last);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}

	return DD_OK;
}

static bool parse_uint_digits(dd_string digits, bool hex, uint32_t* out)
{
	if (digits.len == 0)
	{
		return false;
	}
	uint64_t val = 0;
	const uint64_t base = hex ? 16u : 10u;
	for (size_t i = 0; i < digits.len; i++)
	{
		const uint8_t c = digits.p[i];
		uint32_t d = 0;
		if (c >= '0' && c <= '9')
		{
			d = (uint32_t)(c - '0');
		}
		else if (hex && c >= 'a' && c <= 'f')
		{
			d = (uint32_t)(c - 'a' + 10);
		}
		else if (hex && c >= 'A' && c <= 'F')
		{
			d = (uint32_t)(c - 'A' + 10);
		}
		else
		{
			return false;
		}
		val = val * base + d;
		if (val >= UINT32_C(0x110000))
		{
			return false;
		}
	}
	*out = (uint32_t)val;
	return true;
}

static size_t decode_xml_entities_into(dd_string text, dd_slice_u8 dst)
{
	size_t out_len = 0;

	for (size_t i = 0; i < text.len;)
	{
		if (text.p[i] != '&')
		{
			if (out_len < dst.len)
			{
				dst.p[out_len] = text.p[i];
			}
			out_len++;
			i++;
			continue;
		}

		const size_t max_scan = (text.len - i) < 11u ? (text.len - i) : 11u;
		size_t semicolon = SIZE_MAX;
		for (size_t k = 1; k < max_scan; k++)
		{
			if (text.p[i + k] == ';')
			{
				semicolon = k;
				break;
			}
		}

		if (semicolon == SIZE_MAX)
		{
			if (out_len < dst.len)
			{
				dst.p[out_len] = text.p[i];
			}
			out_len++;
			i++;
			continue;
		}

		const size_t end = i + semicolon;
		const dd_string entity = {text.p + i + 1u, end - i - 1u};
		uint8_t single = 0;
		bool is_single = false;

		if (dd_string_eq(entity, df_cs("amp")))
		{
			single = '&';
			is_single = true;
		}
		else if (dd_string_eq(entity, df_cs("lt")))
		{
			single = '<';
			is_single = true;
		}
		else if (dd_string_eq(entity, df_cs("gt")))
		{
			single = '>';
			is_single = true;
		}
		else if (dd_string_eq(entity, df_cs("quot")))
		{
			single = '"';
			is_single = true;
		}
		else if (dd_string_eq(entity, df_cs("apos")))
		{
			single = '\'';
			is_single = true;
		}

		if (is_single)
		{
			if (out_len < dst.len)
			{
				dst.p[out_len] = single;
			}
			out_len++;
		}
		else if (entity.len > 1u && entity.p[0] == '#')
		{
			const bool hex = entity.p[1] == 'x' || entity.p[1] == 'X';
			const size_t start = hex ? 2u : 1u;
			const dd_string digits = {entity.p + start, entity.len - start};
			uint32_t code = 0;
			if (parse_uint_digits(digits, hex, &code) && code > 0 && code < UINT32_C(0x110000) &&
			    (code < UINT32_C(0xD800) || code > UINT32_C(0xDFFF)))
			{
				uint8_t utf8[4];
				const size_t n = txt_utf8_encode(code, dd_slice_of(utf8, sizeof utf8));
				for (size_t k = 0; k < n; k++)
				{
					if (out_len < dst.len)
					{
						dst.p[out_len] = utf8[k];
					}
					out_len++;
				}
			}
		}
		else
		{
			const size_t raw_len = end - i + 1u;
			for (size_t k = 0; k < raw_len; k++)
			{
				if (out_len < dst.len)
				{
					dst.p[out_len] = text.p[i + k];
				}
				out_len++;
			}
		}

		i = end + 1u;
	}

	return out_len;
}

dd_string df_decode_xml_entities(dd_string text, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return df_string_empty();
	}
	const dd_slice_u8 body = {out.p, out.len - 1u};
	size_t written = decode_xml_entities_into(text, body);
	if (written > body.len)
	{
		const dd_string full = {out.p, body.len};
		written = txt_utf8_prev(full, body.len);
	}
	out.p[written] = 0;
	const dd_string result = {out.p, written};
	return result;
}

dd_status df_decode_xml_entities_arena(dd_string text, dd_arena* arena, dd_string* out)
{
	LD_CHECK(arena != NULL);
	LD_CHECK(out != NULL);

	const dd_slice_u8 empty = {NULL, 0};
	const size_t needed = decode_xml_entities_into(text, empty);
	uint8_t* buf = (uint8_t*)dd_arena_alloc(arena, needed + 1u, 1);
	if (buf == NULL)
	{
		return DD_NO_MEMORY;
	}
	(void)decode_xml_entities_into(text, dd_slice_of(buf, needed));
	buf[needed] = 0;
	out->p = buf;
	out->len = needed;
	return DD_OK;
}
