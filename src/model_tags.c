// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tag management. Handles tag sets for files, including parsing, merging,
// and comparison of keyword tags used for organization.

#include "model_tags.h"

#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "model_search.h"

static int32_t cmp_tag_nocase(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string* sa = (const dd_string*)a;
	const dd_string* sb = (const dd_string*)b;
	return txt_icmp(*sa, *sb);
}

void df_tag_set_init(df_tag_set* self)
{
	df_array_init(&self->tags, sizeof(dd_string));
}

void df_tag_set_free(df_tag_set* self)
{
	df_array_free(&self->tags);
}

void df_tag_set_clear(df_tag_set* self)
{
	df_array_clear(&self->tags);
}

dd_status df_tag_set_copy(df_tag_set* dst, const df_tag_set* src)
{
	return df_array_copy(&dst->tags, &src->tags);
}

dd_status df_tag_set_append(df_tag_set* self, dd_view_string tags)
{
	for (size_t i = 0; i < tags.len; ++i)
	{
		const dd_string interned = df_intern(tags.p[i]);
		dd_string* slot = (dd_string*)df_array_push(&self->tags);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = interned;
	}
	return df_array_sort(&self->tags, cmp_tag_nocase, NULL);
}

dd_status df_tag_set_parse(df_tag_set* self, dd_string tags)
{
	if (tags.len == 0)
	{
		return DD_OK;
	}

	const size_t n = txt_str_split_count(tags, true, NULL);
	if (n == 0)
	{
		return DD_OK;
	}

	dd_arena scratch = {0};
	scratch.alloc = df_alloc();
	dd_string* parts = (dd_string*)dd_arena_alloc(&scratch, n * sizeof(dd_string), _Alignof(dd_string));
	if (parts == NULL)
	{
		dd_arena_free(&scratch);
		return DD_NO_MEMORY;
	}

	size_t count = 0;
	const dd_status st = txt_str_split(tags, true, NULL, (dd_slice_string){parts, n}, &count);
	if (st != DD_OK)
	{
		dd_arena_free(&scratch);
		return st;
	}

	const dd_status res = df_tag_set_append(self, (dd_view_string){parts, count});
	dd_arena_free(&scratch);
	return res;
}

dd_status df_tag_set_add_one(df_tag_set* self, dd_string tag)
{
	const dd_string interned = df_intern(tag);
	dd_string* slot = (dd_string*)df_array_push(&self->tags);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = interned;
	return DD_OK;
}

dd_status df_tag_set_make_unique(df_tag_set* self)
{
	if (self->tags.count < 2)
	{
		return DD_OK;
	}

	const dd_status st = df_array_sort(&self->tags, cmp_tag_nocase, NULL);
	if (st != DD_OK)
	{
		return st;
	}

	dd_string* items = (dd_string*)self->tags.p;
	size_t write = 1;
	for (size_t read = 1; read < self->tags.count; ++read)
	{
		if (txt_icmp(items[write - 1], items[read]) != 0)
		{
			items[write++] = items[read];
		}
	}
	self->tags.count = write;
	return DD_OK;
}

dd_status df_tag_set_add(df_tag_set* self, const df_tag_set* other)
{
	for (size_t i = 0; i < other->tags.count; ++i)
	{
		const dd_string t = df_tag_set_at(other, i);
		dd_string* slot = (dd_string*)df_array_push(&self->tags);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = t;
	}
	return df_tag_set_make_unique(self);
}

dd_status df_tag_set_remove(df_tag_set* self, const df_tag_set* other)
{
	if (self->tags.count == 0 || other->tags.count == 0)
	{
		return DD_OK;
	}

	df_hash remove_set;
	df_hash_init(&remove_set);

	for (size_t i = 0; i < other->tags.count; ++i)
	{
		const dd_string t = df_tag_set_at(other, i);
		const uint64_t h = df_hash_string_nocase(t);
		const dd_status st = df_hash_put(&remove_set, h, (uint64_t)i);
		if (st != DD_OK)
		{
			df_hash_free(&remove_set);
			return st;
		}
	}

	dd_string* items = (dd_string*)self->tags.p;
	size_t write = 0;
	for (size_t read = 0; read < self->tags.count; ++read)
	{
		const uint64_t h = df_hash_string_nocase(items[read]);
		uint64_t idx = 0;
		bool matched = false;
		if (df_hash_get(&remove_set, h, &idx))
		{
			if (txt_icmp(items[read], df_tag_set_at(other, (size_t)idx)) == 0)
			{
				matched = true;
			}
			else
			{
				for (size_t j = 0; j < other->tags.count; ++j)
				{
					if (txt_icmp(items[read], df_tag_set_at(other, j)) == 0)
					{
						matched = true;
						break;
					}
				}
			}
		}
		if (!matched)
		{
			items[write++] = items[read];
		}
	}
	self->tags.count = write;
	df_hash_free(&remove_set);
	return DD_OK;
}

bool df_tag_set_equal(const df_tag_set* a, const df_tag_set* b)
{
	if (a->tags.count != b->tags.count)
	{
		return false;
	}
	for (size_t i = 0; i < a->tags.count; ++i)
	{
		const dd_string sa = df_tag_set_at(a, i);
		const dd_string sb = df_tag_set_at(b, i);
		if (!dd_string_eq(sa, sb))
		{
			return false;
		}
	}
	return true;
}

dd_string df_tag_set_to_string(const df_tag_set* self, dd_string join, bool quote, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (self->tags.count == 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}

	const dd_view_string parts = {(const dd_string*)self->tags.p, self->tags.count};
	size_t len = 0;
	const dd_slice_u8 writable = {out.p, out.len - 1};
	const dd_status st = txt_str_combine(parts, join, quote, writable, &len);
	if (st == DD_OK)
	{
		out.p[len] = 0;
		return dd_string_make(out.p, len);
	}

	/* Truncated: build into out with txt_str_out and cut at UTF-8 boundary. */
	txt_str_out builder = txt_str_out_make(writable);
	for (size_t i = 0; i < parts.len; ++i)
	{
		txt_str_join(&builder, parts.p[i], join, quote);
	}
	const dd_string built = txt_str_out_text(&builder);
	return df_text_copy(out, built);
}

bool df_same_tag(dd_string a, dd_string b)
{
	uint8_t first[512];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(first, sizeof first), df_alloc(), 0);
	const dd_string na = df_nfc_for_match(a, &scratch);
	const dd_string nb = df_nfc_for_match(b, &scratch);
	const bool same = txt_icmp(na.len > 0 ? na : a, nb.len > 0 ? nb : b) == 0;
	dd_arena_free(&scratch);
	return same;
}
