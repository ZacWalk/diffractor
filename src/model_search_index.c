// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Building the search index snapshot and answering searches from it. Every answer either comes
// from a value table read with the very predicate the matcher applies to that value, or from the matcher
// itself - asked once for each value or day a group of documents shares, or about each document - so the
// snapshot finds exactly what a scan finds.

#include "model_search_index.h"

#include "files.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "model_faces_groups.h"
#include "model_locations.h"

#include <stdio.h>

enum
{
	DF_NO_METADATA = UINT32_MAX,
	/* Enough for every row of a sidebar refresh or the predictions of a keystroke to share their terms,
	   and small enough that a large collection's sets cannot accumulate. */
	DF_MAX_CACHED_LEAVES = 64,
	/* The distinct presence requirements of one pass's searches are a handful. */
	DF_MAX_CACHED_ELIGIBLE = 16
};

static const uint32_t DF_NO_VALUE = UINT32_MAX;

/* ---- Portable C17 bit helpers -------------------------------------------------------------------------------- */

static uint32_t popcount64(uint64_t x)
{
	x = x - ((x >> 1) & UINT64_C(0x5555555555555555));
	x = (x & UINT64_C(0x3333333333333333)) + ((x >> 2) & UINT64_C(0x3333333333333333));
	x = (x + (x >> 4)) & UINT64_C(0x0f0f0f0f0f0f0f0f);
	return (uint32_t)((x * UINT64_C(0x0101010101010101)) >> 56);
}

static uint32_t ctz64(uint64_t x)
{
	LD_CHECK(x != 0);
	uint32_t n = 0;
	if ((x & UINT64_C(0x00000000FFFFFFFF)) == 0)
	{
		n += 32;
		x >>= 32;
	}
	if ((x & UINT64_C(0x000000000000FFFF)) == 0)
	{
		n += 16;
		x >>= 16;
	}
	if ((x & UINT64_C(0x00000000000000FF)) == 0)
	{
		n += 8;
		x >>= 8;
	}
	if ((x & UINT64_C(0x000000000000000F)) == 0)
	{
		n += 4;
		x >>= 4;
	}
	if ((x & UINT64_C(0x0000000000000003)) == 0)
	{
		n += 2;
		x >>= 2;
	}
	if ((x & UINT64_C(0x0000000000000001)) == 0)
	{
		n += 1;
	}
	return n;
}

/* ---- df_doc_set ---------------------------------------------------------------------------------------------- */

static void doc_set_clear_tail(df_doc_set* self)
{
	const uint32_t bits = self->size % 64u;
	if (bits != 0 && self->words.count > 0)
	{
		uint64_t* w = (uint64_t*)self->words.p;
		w[self->words.count - 1] &= (UINT64_C(1) << bits) - 1u;
	}
}

void df_doc_set_init(df_doc_set* self)
{
	df_array_init(&self->words, sizeof(uint64_t));
	self->size = 0;
}

dd_status df_doc_set_create(df_doc_set* self, uint32_t size, bool fill)
{
	df_doc_set_init(self);
	self->size = size;
	const size_t word_count = ((size_t)size + 63u) / 64u;
	if (word_count == 0)
	{
		return DD_OK;
	}
	const dd_status st = df_array_reserve(&self->words, word_count);
	if (st != DD_OK)
	{
		self->size = 0;
		return st;
	}
	self->words.count = word_count;
	memset(self->words.p, fill ? 0xFF : 0x00, word_count * sizeof(uint64_t));
	if (fill)
	{
		doc_set_clear_tail(self);
	}
	return DD_OK;
}

void df_doc_set_free(df_doc_set* self)
{
	df_array_free(&self->words);
	self->size = 0;
}

dd_status df_doc_set_copy(df_doc_set* dst, const df_doc_set* src)
{
	const dd_status st = df_array_copy(&dst->words, &src->words);
	if (st == DD_OK)
	{
		dst->size = src->size;
	}
	return st;
}

void df_doc_set_set_range(df_doc_set* self, uint32_t first, uint32_t count)
{
	if (count == 0)
	{
		return;
	}
	uint64_t* words = (uint64_t*)self->words.p;
	const uint32_t last = first + count - 1u;
	const uint32_t first_word = first >> 6;
	const uint32_t last_word = last >> 6;
	const uint64_t first_mask = (~UINT64_C(0)) << (first & 63u);
	const uint64_t last_mask = (~UINT64_C(0)) >> (63u - (last & 63u));

	if (first_word == last_word)
	{
		words[first_word] |= first_mask & last_mask;
		return;
	}

	words[first_word] |= first_mask;
	for (uint32_t w = first_word + 1u; w < last_word; ++w)
	{
		words[w] = ~UINT64_C(0);
	}
	words[last_word] |= last_mask;
}

void df_doc_set_reset_range(df_doc_set* self, uint32_t first, uint32_t count)
{
	if (count == 0)
	{
		return;
	}
	uint64_t* words = (uint64_t*)self->words.p;
	const uint32_t last = first + count - 1u;
	const uint32_t first_word = first >> 6;
	const uint32_t last_word = last >> 6;
	const uint64_t first_mask = (~UINT64_C(0)) << (first & 63u);
	const uint64_t last_mask = (~UINT64_C(0)) >> (63u - (last & 63u));

	if (first_word == last_word)
	{
		words[first_word] &= ~(first_mask & last_mask);
		return;
	}

	words[first_word] &= ~first_mask;
	for (uint32_t w = first_word + 1u; w < last_word; ++w)
	{
		words[w] = 0;
	}
	words[last_word] &= ~last_mask;
}

void df_doc_set_intersect(df_doc_set* self, const df_doc_set* other)
{
	LD_CHECK(self->size == other->size);
	const size_t n = df_min_size(self->words.count, other->words.count);
	uint64_t* a = (uint64_t*)self->words.p;
	const uint64_t* b = (const uint64_t*)other->words.p;
	for (size_t i = 0; i < n; ++i)
	{
		a[i] &= b[i];
	}
}

void df_doc_set_unite(df_doc_set* self, const df_doc_set* other)
{
	LD_CHECK(self->size == other->size);
	const size_t n = df_min_size(self->words.count, other->words.count);
	uint64_t* a = (uint64_t*)self->words.p;
	const uint64_t* b = (const uint64_t*)other->words.p;
	for (size_t i = 0; i < n; ++i)
	{
		a[i] |= b[i];
	}
}

void df_doc_set_invert(df_doc_set* self)
{
	uint64_t* w = (uint64_t*)self->words.p;
	for (size_t i = 0; i < self->words.count; ++i)
	{
		w[i] = ~w[i];
	}
	doc_set_clear_tail(self);
}

bool df_doc_set_any(const df_doc_set* self)
{
	const uint64_t* w = (const uint64_t*)self->words.p;
	for (size_t i = 0; i < self->words.count; ++i)
	{
		if (w[i] != 0)
		{
			return true;
		}
	}
	return false;
}

uint64_t df_doc_set_count(const df_doc_set* self)
{
	uint64_t result = 0;
	const uint64_t* w = (const uint64_t*)self->words.p;
	for (size_t i = 0; i < self->words.count; ++i)
	{
		result += popcount64(w[i]);
	}
	return result;
}

uint64_t df_doc_set_count_and(const df_doc_set* self, const df_doc_set* other)
{
	LD_CHECK(self->size == other->size);
	const size_t n = df_min_size(self->words.count, other->words.count);
	const uint64_t* a = (const uint64_t*)self->words.p;
	const uint64_t* b = (const uint64_t*)other->words.p;
	uint64_t result = 0;
	for (size_t i = 0; i < n; ++i)
	{
		result += popcount64(a[i] & b[i]);
	}
	return result;
}

void df_doc_set_for_each(const df_doc_set* self, df_doc_set_fn* fn, void* ctx, uint32_t limit)
{
	if (limit == 0)
	{
		return;
	}
	const uint64_t* words = (const uint64_t*)self->words.p;
	for (size_t w = 0; w < self->words.count; ++w)
	{
		uint64_t bits = words[w];
		while (bits != 0)
		{
			fn(ctx, (uint32_t)(w * 64u + ctz64(bits)));
			if (--limit == 0)
			{
				return;
			}
			bits &= bits - 1u;
		}
	}
}

size_t df_doc_set_byte_size(const df_doc_set* self)
{
	return self->words.capacity * sizeof(uint64_t);
}

/* ---- df_value_docs & df_value_docs_builder ------------------------------------------------------------------- */

void df_value_docs_init(df_value_docs* self)
{
	df_array_init(&self->offsets, sizeof(uint32_t));
	df_array_init(&self->docs, sizeof(uint32_t));
}

void df_value_docs_free(df_value_docs* self)
{
	df_array_free(&self->offsets);
	df_array_free(&self->docs);
}

dd_view_u32 df_value_docs_docs(const df_value_docs* self, uint32_t value)
{
	const uint32_t* offs = (const uint32_t*)self->offsets.p;
	const uint32_t* docs = (const uint32_t*)self->docs.p;
	const uint32_t begin = offs[value];
	const uint32_t end = offs[value + 1u];
	dd_view_u32 v = {docs + begin, (size_t)(end - begin)};
	return v;
}

void df_value_docs_add_to(const df_value_docs* self, df_doc_set* set, uint32_t value)
{
	const dd_view_u32 v = df_value_docs_docs(self, value);
	for (size_t i = 0; i < v.len; ++i)
	{
		df_doc_set_set(set, v.p[i]);
	}
}

size_t df_value_docs_byte_size(const df_value_docs* self)
{
	return (self->offsets.capacity + self->docs.capacity) * sizeof(uint32_t);
}

void df_value_docs_builder_init(df_value_docs_builder* self)
{
	df_array_init(&self->pairs, sizeof(df_value_doc_pair));
}

void df_value_docs_builder_free(df_value_docs_builder* self)
{
	df_array_free(&self->pairs);
}

dd_status df_value_docs_builder_add(df_value_docs_builder* self, uint32_t value, uint32_t doc)
{
	df_value_doc_pair* p = (df_value_doc_pair*)df_array_push(&self->pairs);
	if (p == NULL)
	{
		return DD_NO_MEMORY;
	}
	p->value = value;
	p->doc = doc;
	return DD_OK;
}

dd_status df_value_docs_builder_freeze(df_value_docs_builder* self, uint32_t value_count, df_value_docs* out)
{
	df_value_docs_init(out);
	const size_t off_count = (size_t)value_count + 1u;
	if (df_array_reserve(&out->offsets, off_count) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	out->offsets.count = off_count;
	memset(out->offsets.p, 0, off_count * sizeof(uint32_t));
	uint32_t* offsets = (uint32_t*)out->offsets.p;

	const df_value_doc_pair* pairs = (const df_value_doc_pair*)self->pairs.p;
	const size_t pair_count = self->pairs.count;

	for (size_t i = 0; i < pair_count; ++i)
	{
		++offsets[pairs[i].value + 1u];
	}

	for (size_t i = 1; i < off_count; ++i)
	{
		offsets[i] += offsets[i - 1u];
	}

	df_array cursor;
	df_array_init(&cursor, sizeof(uint32_t));
	if (df_array_copy(&cursor, &out->offsets) != DD_OK)
	{
		df_array_free(&cursor);
		df_value_docs_free(out);
		return DD_NO_MEMORY;
	}

	if (pair_count > 0 && df_array_reserve(&out->docs, pair_count) != DD_OK)
	{
		df_array_free(&cursor);
		df_value_docs_free(out);
		return DD_NO_MEMORY;
	}
	out->docs.count = pair_count;
	uint32_t* docs = (uint32_t*)out->docs.p;
	uint32_t* cur = (uint32_t*)cursor.p;

	for (size_t i = 0; i < pair_count; ++i)
	{
		docs[cur[pairs[i].value]++] = pairs[i].doc;
	}

	df_array_free(&cursor);
	df_array_free(&self->pairs);

	/* Pairs arrive in document order, so each value's documents are already ascending and a value read
	   twice from one document - a name that is also its file_name field - sits beside itself. */
	uint32_t write_pos = 0;
	for (uint32_t value = 0; value < value_count; ++value)
	{
		const uint32_t begin = offsets[value];
		const uint32_t end = offsets[value + 1u];
		offsets[value] = write_pos;
		uint32_t last = DF_NO_VALUE;

		for (uint32_t i = begin; i < end; ++i)
		{
			if (docs[i] != last)
			{
				last = docs[i];
				docs[write_pos++] = last;
			}
		}
	}

	offsets[value_count] = write_pos;
	out->docs.count = write_pos;
	return DD_OK;
}

/* ---- Collision-safe key map ---------------------------------------------------------------------------------- */

static void key_map_init(df_search_key_map* m)
{
	df_hash_init(&m->buckets);
	df_array_init(&m->entries, sizeof(df_search_key_entry));
}

static void key_map_free(df_search_key_map* m)
{
	df_hash_free(&m->buckets);
	df_array_free(&m->entries);
}

static bool key_map_find(const df_search_key_map* m, dd_view_u8 key, uint32_t* out_id)
{
	const uint64_t h = df_hash_bytes(key);
	uint64_t head = 0;
	if (!df_hash_get(&m->buckets, h, &head))
	{
		return false;
	}
	const df_search_key_entry* entries = (const df_search_key_entry*)m->entries.p;
	uint32_t idx = (uint32_t)head;
	while (idx != DF_NO_VALUE)
	{
		const df_search_key_entry* e = &entries[idx];
		if (e->key.len == key.len && (key.len == 0 || memcmp(e->key.p, key.p, key.len) == 0))
		{
			*out_id = e->id;
			return true;
		}
		idx = e->next;
	}
	return false;
}

static dd_status key_map_intern(df_search_key_map* m, dd_arena* arena, dd_view_u8 key, uint32_t* out_id)
{
	uint32_t existing = 0;
	if (key_map_find(m, key, &existing))
	{
		*out_id = existing;
		return DD_OK;
	}

	uint8_t* copy = NULL;
	if (key.len > 0)
	{
		copy = (uint8_t*)dd_arena_alloc(arena, key.len, 1);
		if (copy == NULL)
		{
			return DD_NO_MEMORY;
		}
		memcpy(copy, key.p, key.len);
	}

	const uint32_t new_idx = (uint32_t)m->entries.count;
	const uint64_t h = df_hash_bytes(key);
	uint64_t head = 0;
	const uint32_t prev_head = df_hash_get(&m->buckets, h, &head) ? (uint32_t)head : DF_NO_VALUE;

	df_search_key_entry* e = (df_search_key_entry*)df_array_push(&m->entries);
	if (e == NULL)
	{
		return DD_NO_MEMORY;
	}
	e->key.p = copy;
	e->key.len = key.len;
	e->id = new_idx;
	e->next = prev_head;

	if (df_hash_put(&m->buckets, h, (uint64_t)new_idx) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	*out_id = new_idx;
	return DD_OK;
}

static size_t key_map_bytes(const df_search_key_map* m)
{
	size_t result = m->buckets.capacity * sizeof(df_hash_slot) + m->entries.capacity * sizeof(df_search_key_entry);
	const df_search_key_entry* entries = (const df_search_key_entry*)m->entries.p;
	for (size_t i = 0; i < m->entries.count; ++i)
	{
		result += entries[i].key.len;
	}
	return result;
}

/* ---- Build helpers ------------------------------------------------------------------------------------------- */

static dd_string format_size_str(uint64_t bytes, dd_slice_u8 out)
{
	const df_fmt_arg arg = df_arg_size(bytes);
	const df_fmt_args args = {&arg, 1};
	return df_format(df_cs("{}"), args, out);
}

static dd_status fold_key_to_slice(dd_string text, uint8_t* stack_buf, size_t stack_cap, df_array* scratch,
                                   dd_view_u8* out_view)
{
	size_t needed = 0;
	dd_status st = df_search_fold_key(text, dd_slice_of(stack_buf, stack_cap), &needed);
	if (st == DD_OK)
	{
		out_view->p = stack_buf;
		out_view->len = needed;
		return DD_OK;
	}
	if (st != DD_TOO_SMALL)
	{
		return st;
	}
	st = df_array_reserve(scratch, needed);
	if (st != DD_OK)
	{
		return st;
	}
	scratch->count = needed;
	st = df_search_fold_key(text, dd_slice_of(scratch->p, needed), &needed);
	if (st == DD_OK)
	{
		out_view->p = scratch->p;
		out_view->len = needed;
	}
	return st;
}

/* A file size as txt_number_round_size reads it: the unit and the size in tenths of it. */
typedef struct size_key
{
	const uint8_t* unit;
	uint64_t tenths;
} size_key;

typedef struct size_memo_entry
{
	size_key key;
	uint32_t formatted_id;
	uint32_t next;
} size_memo_entry;

typedef struct size_memo_map
{
	df_hash buckets;
	df_array entries; /* size_memo_entry */
} size_memo_map;

static uint64_t hash_size_key(size_key k)
{
	return df_hash_combine(k.tenths ^ UINT64_C(0x9e3779b97f4a7c15), (uint64_t)(uintptr_t)k.unit);
}

typedef struct id_vec_entry
{
	uint32_t key;
	uint32_t offset;
	uint32_t count;
} id_vec_entry;

typedef struct id_vec_memo
{
	df_hash map;      /* key -> index in entries */
	df_array entries; /* id_vec_entry */
	df_array ids;     /* uint32_t */
} id_vec_memo;

static void id_vec_memo_init(id_vec_memo* m)
{
	df_hash_init(&m->map);
	df_array_init(&m->entries, sizeof(id_vec_entry));
	df_array_init(&m->ids, sizeof(uint32_t));
}

static void id_vec_memo_free(id_vec_memo* m)
{
	df_hash_free(&m->map);
	df_array_free(&m->entries);
	df_array_free(&m->ids);
}

static int32_t cmp_folder_item(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_search_index_folder_item* fa = (const df_search_index_folder_item*)a;
	const df_search_index_folder_item* fb = (const df_search_index_folder_item*)b;
	return txt_icmp(fa->path, fb->path);
}

static int32_t utc_to_local_or_utc(int64_t utc)
{
	(void)utc;
	return 0;
}

static int64_t convert_utc_to_local(int64_t utc)
{
	int64_t local = 0;
	if (sys_utc_to_local(utc, &local) != DD_OK)
	{
		return utc;
	}
	return local;
}

dd_string df_search_index_current_format_signature(dd_slice_u8 out)
{
	const df_file_type_ref picture = df_files_file_type_from_name(df_cs("a.jpg"));
	const df_file_type_ref video = df_files_file_type_from_name(df_cs("a.mp4"));

	char sbuf[64];
	char p0[64];
	char p1[64];
	char p2[64];
	char p3[64];
	char ar[64];

	const dd_string s_size = format_size_str(1536u, dd_slice_of((uint8_t*)sbuf, sizeof sbuf));
	const dd_string s_p0 = df_format_pixels((ld_size){0, 0}, picture, dd_slice_of((uint8_t*)p0, sizeof p0));
	const dd_string s_p1 = df_format_pixels((ld_size){100, 100}, picture, dd_slice_of((uint8_t*)p1, sizeof p1));
	const dd_string s_p2 = df_format_pixels((ld_size){500, 500}, picture, dd_slice_of((uint8_t*)p2, sizeof p2));
	const dd_string s_p3 = df_format_pixels((ld_size){1920, 1080}, video, dd_slice_of((uint8_t*)p3, sizeof p3));
	const dd_string s_ar = df_format_audio_sample_rate(44100u, dd_slice_of((uint8_t*)ar, sizeof ar));

	const txt_day d1 = {2024, 1, 15, 12, 0, 0};
	const txt_day d2 = {2024, 7, 15, 12, 0, 0};
	const int64_t l1 = convert_utc_to_local((int64_t)txt_date_from_day(d1).intervals);
	const int64_t l2 = convert_utc_to_local((int64_t)txt_date_from_day(d2).intervals);

	(void)utc_to_local_or_utc(0);

	const int n = snprintf((char*)out.p, out.len, "%.*s|%.*s|%.*s|%.*s|%.*s|%.*s|%" PRId64 "|%" PRId64, (int)s_size.len,
	                       (const char*)s_size.p, (int)s_p0.len, (const char*)s_p0.p, (int)s_p1.len,
	                       (const char*)s_p1.p, (int)s_p2.len, (const char*)s_p2.p, (int)s_p3.len, (const char*)s_p3.p,
	                       (int)s_ar.len, (const char*)s_ar.p, l1, l2);
	if (n <= 0)
	{
		return df_string_empty();
	}
	const size_t len = (size_t)n < out.len ? (size_t)n : (out.len > 0 ? out.len - 1u : 0);
	return dd_string_make(out.p, len);
}

/* ---- Snapshot release ---------------------------------------------------------------------------------------- */

static void search_index_release(df_shared* s)
{
	df_search_index* idx = (df_search_index*)s;
	const df_search_index_folder_entry* folders = (const df_search_index_folder_entry*)idx->folders.p;
	for (size_t i = 0; i < idx->folders.count; ++i)
	{
		df_index_folder_release(folders[i].node);
	}
	df_array_free(&idx->folders);
	df_hash_free(&idx->folder_by_node);
	df_hash_free(&idx->folder_by_path);
	df_array_free(&idx->files);
	df_array_free(&idx->doc_folder);
	df_doc_set_free(&idx->listed_docs);

	df_array_free(&idx->text_values);
	df_value_docs_free(&idx->text_docs);
	df_trigram_index_free(&idx->text_trigrams);

	key_map_free(&idx->formatted_ids);
	df_value_docs_free(&idx->formatted_docs);

	key_map_free(&idx->split_ids);
	df_value_docs_free(&idx->split_docs);

	df_array_free(&idx->person_names);
	df_value_docs_free(&idx->person_docs);

	key_map_free(&idx->tag_ids);
	df_value_docs_free(&idx->tag_docs);

	df_value_docs_free(&idx->ratings.docs);
	df_array_free(&idx->ratings.representatives);
	df_value_docs_free(&idx->labels.docs);
	df_array_free(&idx->labels.representatives);

	df_array_free(&idx->date_keys);
	df_array_free(&idx->date_values);

	dd_arena_free(&idx->key_arena);
}

static void search_index_init_empty(df_search_index* idx)
{
	df_array_init(&idx->folders, sizeof(df_search_index_folder_entry));
	df_hash_init(&idx->folder_by_node);
	df_hash_init(&idx->folder_by_path);
	df_array_init(&idx->files, sizeof(const df_index_file*));
	df_array_init(&idx->doc_folder, sizeof(uint32_t));
	df_doc_set_init(&idx->listed_docs);
	dd_arena_init_growable(&idx->key_arena, df_alloc(), 16384u);

	df_array_init(&idx->text_values, sizeof(dd_string));
	df_value_docs_init(&idx->text_docs);
	df_trigram_index_init(&idx->text_trigrams);

	key_map_init(&idx->formatted_ids);
	df_value_docs_init(&idx->formatted_docs);

	key_map_init(&idx->split_ids);
	df_value_docs_init(&idx->split_docs);

	df_array_init(&idx->person_names, sizeof(dd_string));
	df_value_docs_init(&idx->person_docs);

	key_map_init(&idx->tag_ids);
	df_value_docs_init(&idx->tag_docs);

	df_value_docs_init(&idx->ratings.docs);
	df_array_init(&idx->ratings.representatives, sizeof(uint32_t));
	df_value_docs_init(&idx->labels.docs);
	df_array_init(&idx->labels.representatives, sizeof(uint32_t));

	df_array_init(&idx->date_keys, sizeof(uint32_t));
	df_array_init(&idx->date_values, sizeof(int64_t));
}

const df_search_index* df_search_index_retain(const df_search_index* index)
{
	return (const df_search_index*)df_shared_retain(index != NULL ? &index->shared : NULL);
}

void df_search_index_release(const df_search_index* index)
{
	df_shared_release(index != NULL ? &index->shared : NULL);
}

/* ---- Snapshot build ------------------------------------------------------------------------------------------ */

typedef struct build_ctx
{
	df_search_index* index;
	df_hash text_ids; /* (uintptr_t)dd_string.p -> text_id */
	df_value_docs_builder text_docs;
	df_value_docs_builder formatted_docs;
	df_value_docs_builder split_docs;
	df_value_docs_builder tag_docs;
	df_search_key_map person_ids;
	df_value_docs_builder person_docs;
	df_hash rating_ids;
	df_hash label_ids;
	df_value_docs_builder rating_docs;
	df_value_docs_builder label_docs;
	df_hash date_ids; /* (uint64_t)days + 1 -> date_id */
	size_memo_map size_memo;
	df_array format_memos; /* df_hash */
	df_array split_memos;  /* id_vec_memo */
	id_vec_memo tag_memo;
	id_vec_memo people_memo;
	df_gps_search_names gps_names;
	df_array fold_scratch;
} build_ctx;

static void build_ctx_init(build_ctx* bc, df_search_index* index)
{
	memset(bc, 0, sizeof *bc);
	bc->index = index;
	df_hash_init(&bc->text_ids);
	df_value_docs_builder_init(&bc->text_docs);
	df_value_docs_builder_init(&bc->formatted_docs);
	df_value_docs_builder_init(&bc->split_docs);
	df_value_docs_builder_init(&bc->tag_docs);
	key_map_init(&bc->person_ids);
	df_value_docs_builder_init(&bc->person_docs);
	df_hash_init(&bc->rating_ids);
	df_hash_init(&bc->label_ids);
	df_value_docs_builder_init(&bc->rating_docs);
	df_value_docs_builder_init(&bc->label_docs);
	df_hash_init(&bc->date_ids);
	df_hash_init(&bc->size_memo.buckets);
	df_array_init(&bc->size_memo.entries, sizeof(size_memo_entry));
	df_array_init(&bc->format_memos, sizeof(df_hash));
	df_array_init(&bc->split_memos, sizeof(id_vec_memo));
	id_vec_memo_init(&bc->tag_memo);
	id_vec_memo_init(&bc->people_memo);
	df_gps_search_names_init(&bc->gps_names);
	df_array_init(&bc->fold_scratch, 1);
}

static void build_ctx_free(build_ctx* bc)
{
	df_hash_free(&bc->text_ids);
	df_value_docs_builder_free(&bc->text_docs);
	df_value_docs_builder_free(&bc->formatted_docs);
	df_value_docs_builder_free(&bc->split_docs);
	df_value_docs_builder_free(&bc->tag_docs);
	key_map_free(&bc->person_ids);
	df_value_docs_builder_free(&bc->person_docs);
	df_hash_free(&bc->rating_ids);
	df_hash_free(&bc->label_ids);
	df_value_docs_builder_free(&bc->rating_docs);
	df_value_docs_builder_free(&bc->label_docs);
	df_hash_free(&bc->date_ids);
	df_hash_free(&bc->size_memo.buckets);
	df_array_free(&bc->size_memo.entries);
	for (size_t i = 0; i < bc->format_memos.count; ++i)
	{
		df_hash_free(&((df_hash*)bc->format_memos.p)[i]);
	}
	df_array_free(&bc->format_memos);
	for (size_t i = 0; i < bc->split_memos.count; ++i)
	{
		id_vec_memo_free(&((id_vec_memo*)bc->split_memos.p)[i]);
	}
	df_array_free(&bc->split_memos);
	id_vec_memo_free(&bc->tag_memo);
	id_vec_memo_free(&bc->people_memo);
	df_gps_search_names_free(&bc->gps_names);
	df_array_free(&bc->fold_scratch);
}

static dd_status bc_add_text(build_ctx* bc, dd_string value, uint32_t doc)
{
	if (value.len == 0)
	{
		return DD_OK;
	}
	const uint64_t key = (uint64_t)(uintptr_t)value.p;
	uint64_t id = 0;
	if (!df_hash_get(&bc->text_ids, key, &id))
	{
		id = (uint64_t)bc->index->text_values.count;
		dd_string* slot = (dd_string*)df_array_push(&bc->index->text_values);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = value;
		if (df_hash_put(&bc->text_ids, key, id) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
	}
	return df_value_docs_builder_add(&bc->text_docs, (uint32_t)id, doc);
}

static dd_status bc_group(df_hash* ids, df_array* representatives, df_value_docs_builder* docs, uint64_t key,
                          uint32_t doc)
{
	uint64_t id = 0;
	if (!df_hash_get(ids, key, &id))
	{
		id = (uint64_t)representatives->count;
		uint32_t* rep = (uint32_t*)df_array_push(representatives);
		if (rep == NULL)
		{
			return DD_NO_MEMORY;
		}
		*rep = doc;
		if (df_hash_put(ids, key, id) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
	}
	return df_value_docs_builder_add(docs, (uint32_t)id, doc);
}

static dd_status bc_date_id(build_ctx* bc, int64_t date, uint32_t* out_id)
{
	const txt_date td = {(uint64_t)(date > 0 ? date : 0)};
	const uint64_t key = (uint64_t)txt_date_to_days(td) + 1u;
	uint64_t id = 0;
	if (!df_hash_get(&bc->date_ids, key, &id))
	{
		id = (uint64_t)bc->index->date_values.count;
		int64_t* slot = (int64_t*)df_array_push(&bc->index->date_values);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = date;
		if (df_hash_put(&bc->date_ids, key, id) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
	}
	*out_id = (uint32_t)id;
	return DD_OK;
}

static dd_status bc_formatted_id(build_ctx* bc, dd_string text, uint32_t* out_id)
{
	if (text.len == 0)
	{
		*out_id = DF_NO_VALUE;
		return DD_OK;
	}
	uint8_t stack_buf[512];
	dd_view_u8 folded;
	const dd_status st = fold_key_to_slice(text, stack_buf, sizeof stack_buf, &bc->fold_scratch, &folded);
	if (st != DD_OK)
	{
		return st;
	}
	return key_map_intern(&bc->index->formatted_ids, &bc->index->key_arena, folded, out_id);
}

static dd_status search_index_populate(df_search_index* index, build_ctx* bc, const df_array* members,
                                       struct df_location_cache* locations, df_search_index_abandon_fn* abandon,
                                       void* abandon_ctx, bool* out_abandoned)
{
	*out_abandoned = false;
	const df_text_format_field_view format_fields = df_text_format_fields();
	const df_text_split_field_view split_fields = df_text_split_fields();
	const df_text_contains_field_view contains_fields = df_text_contains_fields();
	const df_search_index_folder_item* member_items = (const df_search_index_folder_item*)members->p;
	dd_status status = DD_OK;

	for (size_t mi = 0; mi < members->count; ++mi)
	{
		if (abandon != NULL && abandon(abandon_ctx))
		{
			*out_abandoned = true;
			return DD_OK;
		}

		const dd_string path = member_items[mi].path;
		const df_index_folder* node = member_items[mi].node;
		const uint32_t folder_idx = (uint32_t)index->folders.count;
		const uint64_t revision = node->search_revision;
		const uint32_t first_doc = (uint32_t)index->files.count;

		for (size_t fi = 0; fi < node->file_count; ++fi)
		{
			const df_index_file* file = &node->files[fi];
			const uint32_t doc = (uint32_t)index->files.count;
			const df_item_metadata* md = file->has_metadata ? &file->metadata : NULL;
			const df_item_details* details = df_item_details_of(md);

			status = bc_add_text(bc, df_interned_text(file->name), doc);
			if (status != DD_OK)
			{
				return status;
			}

			const uint64_t rating_key = md != NULL ? ((uint64_t)(uint16_t)md->rating + 1u) : (uint64_t)DF_NO_METADATA;
			const uint64_t label_key = (md != NULL && df_interned_text(details->label).len > 0)
			                               ? (uint64_t)(uintptr_t)df_interned_text(details->label).p
			                               : (uint64_t)DF_NO_METADATA;

			status = bc_group(&bc->rating_ids, &index->ratings.representatives, &bc->rating_docs, rating_key, doc);
			if (status != DD_OK)
			{
				return status;
			}
			status = bc_group(&bc->label_ids, &index->labels.representatives, &bc->label_docs, label_key, doc);
			if (status != DD_OK)
			{
				return status;
			}

			const df_date_term_keys dates = df_date_term_keys_of(DF_DATE_PARTS_ANY, file, md);
			uint32_t dk0 = 0;
			uint32_t dk1 = 0;
			uint32_t dk2 = 0;
			if ((status = bc_date_id(bc, dates.original, &dk0)) != DD_OK ||
			    (status = bc_date_id(bc, dates.created, &dk1)) != DD_OK ||
			    (status = bc_date_id(bc, dates.modified, &dk2)) != DD_OK)
			{
				return status;
			}
			uint32_t* dkp0 = (uint32_t*)df_array_push(&index->date_keys);
			uint32_t* dkp1 = (uint32_t*)df_array_push(&index->date_keys);
			uint32_t* dkp2 = (uint32_t*)df_array_push(&index->date_keys);
			if (dkp0 == NULL || dkp1 == NULL || dkp2 == NULL)
			{
				return DD_NO_MEMORY;
			}
			*dkp0 = dk0;
			*dkp1 = dk1;
			*dkp2 = dk2;

			/* Rounded size memoization */
			const txt_number_size rounded = txt_number_round_size(file->size);
			const size_key sk = {rounded.unit.p, rounded.n * 10u + rounded.dec};
			const uint64_t sk_hash = hash_size_key(sk);
			uint64_t head = 0;
			uint32_t fmt_id = DF_NO_VALUE;
			bool found_size = false;
			if (df_hash_get(&bc->size_memo.buckets, sk_hash, &head))
			{
				const size_memo_entry* entries = (const size_memo_entry*)bc->size_memo.entries.p;
				uint32_t idx = (uint32_t)head;
				while (idx != DF_NO_VALUE)
				{
					if (entries[idx].key.unit == sk.unit && entries[idx].key.tenths == sk.tenths)
					{
						fmt_id = entries[idx].formatted_id;
						found_size = true;
						break;
					}
					idx = entries[idx].next;
				}
			}
			if (!found_size)
			{
				char sbuf[64];
				const dd_string formatted_size = format_size_str(file->size, dd_slice_of((uint8_t*)sbuf, sizeof sbuf));
				status = bc_formatted_id(bc, formatted_size, &fmt_id);
				if (status != DD_OK)
				{
					return status;
				}
				const uint32_t new_idx = (uint32_t)bc->size_memo.entries.count;
				size_memo_entry* e = (size_memo_entry*)df_array_push(&bc->size_memo.entries);
				if (e == NULL)
				{
					return DD_NO_MEMORY;
				}
				e->key = sk;
				e->formatted_id = fmt_id;
				e->next = df_hash_get(&bc->size_memo.buckets, sk_hash, &head) ? (uint32_t)head : DF_NO_VALUE;
				if ((status = df_hash_put(&bc->size_memo.buckets, sk_hash, (uint64_t)new_idx)) != DD_OK)
				{
					return status;
				}
			}
			if (fmt_id != DF_NO_VALUE)
			{
				if ((status = df_value_docs_builder_add(&bc->formatted_docs, fmt_id, doc)) != DD_OK)
				{
					return status;
				}
			}

			if (md != NULL)
			{
				if (df_item_metadata_has_gps(md) && locations != NULL)
				{
					const df_gps_search_names_result names = df_gps_search_names_at(&bc->gps_names, locations,
					                                                                md->coordinate);
					for (size_t ni = 0; ni < 5u; ++ni)
					{
						if (names.items[ni].len > 0)
						{
							if ((status = bc_add_text(bc, names.items[ni], doc)) != DD_OK)
							{
								return status;
							}
						}
					}
				}
				if (locations != NULL)
				{
					const uint32_t parent_id = df_gps_search_names_parent_of(&bc->gps_names, locations,
					                                                         df_interned_text(md->location_place),
					                                                         df_interned_text(md->location_state),
					                                                         df_interned_text(md->location_country));
					if (parent_id != 0u)
					{
						const df_location loc = df_location_cache_find_by_id(locations, parent_id);
						if ((status = bc_add_text(bc, loc.place, doc)) != DD_OK)
						{
							return status;
						}
					}
				}

				for (size_t ci = 0; ci < contains_fields.len; ++ci)
				{
					const df_text_contains_field* field = &contains_fields.p[ci];
					const dd_string val = df_text_field_at(md, field->in_details, field->offset);
					if (val.len > 0)
					{
						if ((status = bc_add_text(bc, val, doc)) != DD_OK)
						{
							return status;
						}
					}
				}

				for (size_t fi2 = 0; fi2 < format_fields.len; ++fi2)
				{
					const df_text_format_field* field = &format_fields.p[fi2];
					const uint64_t inputs = field->inputs(md, file->ft);
					const uint64_t memo_key = inputs == 0 ? UINT64_MAX : inputs;
					df_hash* memo = &((df_hash*)bc->format_memos.p)[fi2];
					uint64_t fid64 = 0;
					uint32_t fid = DF_NO_VALUE;
					if (df_hash_get(memo, memo_key, &fid64))
					{
						fid = (uint32_t)fid64;
					}
					else
					{
						char fbuf[256];
						const dd_string formatted = field->format(md, file->ft,
						                                          dd_slice_of((uint8_t*)fbuf, sizeof fbuf));
						if ((status = bc_formatted_id(bc, formatted, &fid)) != DD_OK)
						{
							return status;
						}
						if ((status = df_hash_put(memo, memo_key, (uint64_t)fid)) != DD_OK)
						{
							return status;
						}
					}
					if (fid != DF_NO_VALUE)
					{
						if ((status = df_value_docs_builder_add(&bc->formatted_docs, fid, doc)) != DD_OK)
						{
							return status;
						}
					}
				}

				for (size_t si = 0; si < split_fields.len; ++si)
				{
					const df_text_split_field* field = &split_fields.p[si];
					const dd_string val = df_text_field_at(md, field->in_details, field->offset);
					if (val.len == 0)
					{
						continue;
					}
					id_vec_memo* memo = &((id_vec_memo*)bc->split_memos.p)[si];
					const uint64_t mkey = (uint64_t)(uintptr_t)val.p;
					uint64_t eidx = 0;
					if (!df_hash_get(&memo->map, mkey, &eidx))
					{
						eidx = (uint64_t)memo->entries.count;
						id_vec_entry* entry = (id_vec_entry*)df_array_push(&memo->entries);
						if (entry == NULL)
						{
							return DD_NO_MEMORY;
						}
						entry->key = (uint32_t)eidx;
						entry->offset = (uint32_t)memo->ids.count;
						entry->count = 0;

						dd_string stack_parts[64];
						size_t part_count = 0;
						dd_status sst = txt_str_split(val, true, field->separator, (dd_slice_string){stack_parts, 64},
						                              &part_count);
						dd_string* parts_ptr = stack_parts;
						df_array heap_parts;
						df_array_init(&heap_parts, sizeof(dd_string));
						if (sst == DD_TOO_SMALL)
						{
							if (df_array_reserve(&heap_parts, part_count) != DD_OK)
							{
								df_array_free(&heap_parts);
								return DD_NO_MEMORY;
							}
							heap_parts.count = part_count;
							parts_ptr = (dd_string*)heap_parts.p;
							sst = txt_str_split(val, true, field->separator, (dd_slice_string){parts_ptr, part_count},
							                    &part_count);
						}
						for (size_t pi = 0; pi < part_count; ++pi)
						{
							uint8_t fstack[256];
							dd_view_u8 fview;
							if ((status = fold_key_to_slice(parts_ptr[pi], fstack, sizeof fstack, &bc->fold_scratch,
							                                &fview)) != DD_OK)
							{
								df_array_free(&heap_parts);
								return status;
							}
							uint32_t sid = 0;
							if ((status = key_map_intern(&index->split_ids, &index->key_arena, fview, &sid)) != DD_OK)
							{
								df_array_free(&heap_parts);
								return status;
							}
							uint32_t* id_slot = (uint32_t*)df_array_push(&memo->ids);
							if (id_slot == NULL)
							{
								df_array_free(&heap_parts);
								return DD_NO_MEMORY;
							}
							*id_slot = sid;
							++((id_vec_entry*)memo->entries.p)[eidx].count;
						}
						df_array_free(&heap_parts);
						if ((status = df_hash_put(&memo->map, mkey, eidx)) != DD_OK)
						{
							return status;
						}
					}
					const id_vec_entry* entry = &((const id_vec_entry*)memo->entries.p)[eidx];
					const uint32_t* ids = (const uint32_t*)memo->ids.p + entry->offset;
					for (uint32_t pi = 0; pi < entry->count; ++pi)
					{
						if ((status = df_value_docs_builder_add(&bc->split_docs, ids[pi], doc)) != DD_OK)
						{
							return status;
						}
					}
				}

				if (df_interned_text(md->tags).len > 0)
				{
					const uint64_t mkey = (uint64_t)(uintptr_t)df_interned_text(md->tags).p;
					uint64_t eidx = 0;
					if (!df_hash_get(&bc->tag_memo.map, mkey, &eidx))
					{
						eidx = (uint64_t)bc->tag_memo.entries.count;
						id_vec_entry* entry = (id_vec_entry*)df_array_push(&bc->tag_memo.entries);
						if (entry == NULL)
						{
							return DD_NO_MEMORY;
						}
						entry->key = (uint32_t)eidx;
						entry->offset = (uint32_t)bc->tag_memo.ids.count;
						entry->count = 0;

						dd_string stack_parts[64];
						size_t part_count = 0;
						dd_status sst = txt_str_split(df_interned_text(md->tags), true, NULL,
						                              (dd_slice_string){stack_parts, 64}, &part_count);
						dd_string* parts_ptr = stack_parts;
						df_array heap_parts;
						df_array_init(&heap_parts, sizeof(dd_string));
						if (sst == DD_TOO_SMALL)
						{
							if (df_array_reserve(&heap_parts, part_count) != DD_OK)
							{
								df_array_free(&heap_parts);
								return DD_NO_MEMORY;
							}
							heap_parts.count = part_count;
							parts_ptr = (dd_string*)heap_parts.p;
							sst = txt_str_split(df_interned_text(md->tags), true, NULL,
							                    (dd_slice_string){parts_ptr, part_count}, &part_count);
						}
						for (size_t pi = 0; pi < part_count; ++pi)
						{
							uint8_t fstack[256];
							dd_view_u8 fview;
							const dd_string trimmed = txt_str_trim(parts_ptr[pi]);
							if ((status = fold_key_to_slice(trimmed, fstack, sizeof fstack, &bc->fold_scratch,
							                                &fview)) != DD_OK)
							{
								df_array_free(&heap_parts);
								return status;
							}
							uint32_t tid = 0;
							if ((status = key_map_intern(&index->tag_ids, &index->key_arena, fview, &tid)) != DD_OK)
							{
								df_array_free(&heap_parts);
								return status;
							}
							uint32_t* id_slot = (uint32_t*)df_array_push(&bc->tag_memo.ids);
							if (id_slot == NULL)
							{
								df_array_free(&heap_parts);
								return DD_NO_MEMORY;
							}
							*id_slot = tid;
							++((id_vec_entry*)bc->tag_memo.entries.p)[eidx].count;
						}
						df_array_free(&heap_parts);
						if ((status = df_hash_put(&bc->tag_memo.map, mkey, eidx)) != DD_OK)
						{
							return status;
						}
					}
					const id_vec_entry* entry = &((const id_vec_entry*)bc->tag_memo.entries.p)[eidx];
					const uint32_t* ids = (const uint32_t*)bc->tag_memo.ids.p + entry->offset;
					for (uint32_t pi = 0; pi < entry->count; ++pi)
					{
						if ((status = df_value_docs_builder_add(&bc->tag_docs, ids[pi], doc)) != DD_OK)
						{
							return status;
						}
					}
				}

				if (df_interned_text(md->people).len > 0)
				{
					const uint64_t mkey = (uint64_t)(uintptr_t)df_interned_text(md->people).p;
					uint64_t eidx = 0;
					if (!df_hash_get(&bc->people_memo.map, mkey, &eidx))
					{
						eidx = (uint64_t)bc->people_memo.entries.count;
						id_vec_entry* entry = (id_vec_entry*)df_array_push(&bc->people_memo.entries);
						if (entry == NULL)
						{
							return DD_NO_MEMORY;
						}
						entry->key = (uint32_t)eidx;
						entry->offset = (uint32_t)bc->people_memo.ids.count;
						entry->count = 0;

						dd_string stack_parts[64];
						size_t part_count = 0;
						dd_status sst = txt_str_split(df_interned_text(md->people), true, NULL,
						                              (dd_slice_string){stack_parts, 64}, &part_count);
						dd_string* parts_ptr = stack_parts;
						df_array heap_parts;
						df_array_init(&heap_parts, sizeof(dd_string));
						if (sst == DD_TOO_SMALL)
						{
							if (df_array_reserve(&heap_parts, part_count) != DD_OK)
							{
								df_array_free(&heap_parts);
								return DD_NO_MEMORY;
							}
							heap_parts.count = part_count;
							parts_ptr = (dd_string*)heap_parts.p;
							sst = txt_str_split(df_interned_text(md->people), true, NULL,
							                    (dd_slice_string){parts_ptr, part_count}, &part_count);
						}
						for (size_t pi = 0; pi < part_count; ++pi)
						{
							const dd_string trimmed = txt_str_trim(parts_ptr[pi]);
							const size_t before_count = bc->person_ids.entries.count;
							uint32_t pid = 0;
							const dd_view_u8 pbytes = {trimmed.p, trimmed.len};
							if ((status = key_map_intern(&bc->person_ids, &index->key_arena, pbytes, &pid)) != DD_OK)
							{
								df_array_free(&heap_parts);
								return status;
							}
							if (bc->person_ids.entries.count > before_count)
							{
								const df_search_key_entry* pe = &(
									(const df_search_key_entry*)bc->person_ids.entries.p)[pid];
								dd_string* pslot = (dd_string*)df_array_push(&index->person_names);
								if (pslot == NULL)
								{
									df_array_free(&heap_parts);
									return DD_NO_MEMORY;
								}
								*pslot = dd_string_make(pe->key.p, pe->key.len);
							}
							uint32_t* id_slot = (uint32_t*)df_array_push(&bc->people_memo.ids);
							if (id_slot == NULL)
							{
								df_array_free(&heap_parts);
								return DD_NO_MEMORY;
							}
							*id_slot = pid;
							++((id_vec_entry*)bc->people_memo.entries.p)[eidx].count;
						}
						df_array_free(&heap_parts);
						if ((status = df_hash_put(&bc->people_memo.map, mkey, eidx)) != DD_OK)
						{
							return status;
						}
					}
					const id_vec_entry* entry = &((const id_vec_entry*)bc->people_memo.entries.p)[eidx];
					const uint32_t* ids = (const uint32_t*)bc->people_memo.ids.p + entry->offset;
					for (uint32_t pi = 0; pi < entry->count; ++pi)
					{
						if ((status = df_value_docs_builder_add(&bc->person_docs, ids[pi], doc)) != DD_OK)
						{
							return status;
						}
					}
				}
			}

			const df_index_file** fslot = (const df_index_file**)df_array_push(&index->files);
			uint32_t* dfslot = (uint32_t*)df_array_push(&index->doc_folder);
			if (fslot == NULL || dfslot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*fslot = file;
			*dfslot = folder_idx;
		}

		if ((status = df_hash_put(&index->folder_by_node, (uint64_t)(uintptr_t)node, (uint64_t)folder_idx)) != DD_OK ||
		    (status = df_hash_put(&index->folder_by_path, df_hash_string_nocase(path), (uint64_t)folder_idx)) != DD_OK)
		{
			return status;
		}

		df_search_index_folder_entry* fe = (df_search_index_folder_entry*)df_array_push(&index->folders);
		if (fe == NULL)
		{
			return DD_NO_MEMORY;
		}
		fe->path = path;
		fe->node = df_index_folder_retain(node);
		fe->revision = revision;
		fe->first_doc = first_doc;
		fe->doc_count = (uint32_t)index->files.count - first_doc;
	}

	if ((status = df_doc_set_create(&index->listed_docs, (uint32_t)index->files.count, true)) != DD_OK)
	{
		return status;
	}
	const df_index_file* const* files_arr = (const df_index_file* const*)index->files.p;
	for (uint32_t doc = 0; doc < (uint32_t)index->files.count; ++doc)
	{
		if ((files_arr[doc]->flags & DF_INDEX_ITEM_IS_SIDECAR) != 0u)
		{
			df_doc_set_reset(&index->listed_docs, doc);
		}
	}

	if ((status = df_value_docs_builder_freeze(&bc->text_docs, (uint32_t)index->text_values.count,
	                                           &index->text_docs)) != DD_OK ||
	    (status = df_value_docs_builder_freeze(&bc->formatted_docs, (uint32_t)index->formatted_ids.entries.count,
	                                           &index->formatted_docs)) != DD_OK ||
	    (status = df_value_docs_builder_freeze(&bc->split_docs, (uint32_t)index->split_ids.entries.count,
	                                           &index->split_docs)) != DD_OK ||
	    (status = df_value_docs_builder_freeze(&bc->tag_docs, (uint32_t)index->tag_ids.entries.count,
	                                           &index->tag_docs)) != DD_OK ||
	    (status = df_value_docs_builder_freeze(&bc->person_docs, (uint32_t)index->person_names.count,
	                                           &index->person_docs)) != DD_OK ||
	    (status = df_value_docs_builder_freeze(&bc->rating_docs, (uint32_t)index->ratings.representatives.count,
	                                           &index->ratings.docs)) != DD_OK ||
	    (status = df_value_docs_builder_freeze(&bc->label_docs, (uint32_t)index->labels.representatives.count,
	                                           &index->labels.docs)) != DD_OK)
	{
		return status;
	}

	const dd_string* text_vals = (const dd_string*)index->text_values.p;
	for (uint32_t id = 0; id < (uint32_t)index->text_values.count; ++id)
	{
		if ((id & 0xfffu) == 0u && abandon != NULL && abandon(abandon_ctx))
		{
			*out_abandoned = true;
			return DD_OK;
		}
		const dd_string value = text_vals[id];
		uint8_t nfc_first[512];
		dd_arena nfc_scratch;
		dd_arena_init_growable_over(&nfc_scratch, dd_slice_of(nfc_first, sizeof nfc_first), df_alloc(), 0);
		const dd_string normalized = df_nfc_for_match(value, &nfc_scratch);
		status = df_trigram_index_add(&index->text_trigrams, id, normalized.len == 0 ? value : normalized);
		dd_arena_free(&nfc_scratch);
		if (status != DD_OK)
		{
			return status;
		}
	}

	if ((status = df_trigram_index_freeze(&index->text_trigrams)) != DD_OK)
	{
		return status;
	}

	size_t person_name_bytes = index->person_names.capacity * sizeof(dd_string);
	const dd_string* pnames = (const dd_string*)index->person_names.p;
	for (size_t i = 0; i < index->person_names.count; ++i)
	{
		person_name_bytes += pnames[i].len;
	}

	index->bytes = sizeof(df_search_index) + index->folders.capacity * sizeof(df_search_index_folder_entry) +
	               index->folder_by_node.capacity * sizeof(df_hash_slot) +
	               index->folder_by_path.capacity * sizeof(df_hash_slot) +
	               index->files.capacity * sizeof(const df_index_file*) +
	               index->doc_folder.capacity * sizeof(uint32_t) + df_doc_set_byte_size(&index->listed_docs) +
	               index->text_values.capacity * sizeof(dd_string) + df_value_docs_byte_size(&index->text_docs) +
	               df_trigram_index_byte_size(&index->text_trigrams) + key_map_bytes(&index->formatted_ids) +
	               df_value_docs_byte_size(&index->formatted_docs) + key_map_bytes(&index->split_ids) +
	               df_value_docs_byte_size(&index->split_docs) + key_map_bytes(&index->tag_ids) +
	               df_value_docs_byte_size(&index->tag_docs) + person_name_bytes +
	               df_value_docs_byte_size(&index->person_docs) + df_value_docs_byte_size(&index->ratings.docs) +
	               index->ratings.representatives.capacity * sizeof(uint32_t) +
	               df_value_docs_byte_size(&index->labels.docs) +
	               index->labels.representatives.capacity * sizeof(uint32_t) +
	               index->date_keys.capacity * sizeof(uint32_t) + index->date_values.capacity * sizeof(int64_t);

	return DD_OK;
}

dd_status df_search_index_build(df_search_index_folder_list folders, struct df_location_cache* locations,
                                uint64_t generation, df_search_index_abandon_fn* abandon, void* abandon_ctx,
                                const df_search_index** out)
{
	*out = NULL;

	df_search_index* index = (df_search_index*)df_shared_alloc(sizeof(df_search_index), DF_SHARED_SEARCH_INDEX,
	                                                           search_index_release);
	if (index == NULL)
	{
		return DD_NO_MEMORY;
	}
	search_index_init_empty(index);

	index->generation = generation;
	index->location_version = locations != NULL ? df_location_cache_search_names_version(locations) : 0;
	const dd_string sig = df_search_index_current_format_signature(
		dd_slice_of((uint8_t*)index->format_signature, sizeof index->format_signature));
	index->format_signature_len = sig.len;
	const txt_date now_td = {(uint64_t)sys_utc_now()};
	index->date_day = txt_date_to_days(now_td);

	df_array members;
	df_array_init(&members, sizeof(df_search_index_folder_item));
	size_t doc_estimate = 0;

	for (size_t i = 0; i < folders.len; ++i)
	{
		const df_search_index_folder_item* item = &folders.p[i];
		if (item->node != NULL && item->node->is_in_collection)
		{
			df_search_index_folder_item* dst = (df_search_index_folder_item*)df_array_push(&members);
			if (dst == NULL)
			{
				df_array_free(&members);
				df_search_index_release(index);
				return DD_NO_MEMORY;
			}
			*dst = *item;
			doc_estimate += item->node->file_count;
		}
	}

	if (df_array_sort(&members, cmp_folder_item, NULL) != DD_OK)
	{
		df_array_free(&members);
		df_search_index_release(index);
		return DD_NO_MEMORY;
	}

	if (df_array_reserve(&index->folders, members.count) != DD_OK ||
	    df_array_reserve(&index->files, doc_estimate) != DD_OK ||
	    df_array_reserve(&index->doc_folder, doc_estimate) != DD_OK ||
	    df_array_reserve(&index->date_keys, doc_estimate * 3u) != DD_OK)
	{
		df_array_free(&members);
		df_search_index_release(index);
		return DD_NO_MEMORY;
	}

	build_ctx bc;
	build_ctx_init(&bc, index);

	const df_text_format_field_view format_fields = df_text_format_fields();
	const df_text_split_field_view split_fields = df_text_split_fields();

	if (df_array_reserve(&bc.format_memos, format_fields.len) != DD_OK ||
	    df_array_reserve(&bc.split_memos, split_fields.len) != DD_OK)
	{
		build_ctx_free(&bc);
		df_array_free(&members);
		df_search_index_release(index);
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < format_fields.len; ++i)
	{
		df_hash* h = (df_hash*)df_array_push(&bc.format_memos);
		df_hash_init(h);
	}
	for (size_t i = 0; i < split_fields.len; ++i)
	{
		id_vec_memo* m = (id_vec_memo*)df_array_push(&bc.split_memos);
		id_vec_memo_init(m);
	}

	bool abandoned = false;
	const dd_status status = search_index_populate(index, &bc, &members, locations, abandon, abandon_ctx, &abandoned);
	build_ctx_free(&bc);
	df_array_free(&members);
	if (status != DD_OK || abandoned)
	{
		df_search_index_release(index);
		*out = NULL;
		return status;
	}
	*out = index;
	return DD_OK;
}

/* ---- Snapshot queries ---------------------------------------------------------------------------------------- */

bool df_search_index_folder_of(const df_search_index* self, const df_index_folder* node, uint32_t* out_folder)
{
	if (node == NULL)
	{
		return false;
	}
	uint64_t val = 0;
	if (!df_hash_get(&self->folder_by_node, (uint64_t)(uintptr_t)node, &val))
	{
		return df_search_index_find_folder(self, node->path, out_folder);
	}
	*out_folder = (uint32_t)val;
	return true;
}

bool df_search_index_find_folder(const df_search_index* self, dd_string path, uint32_t* out_folder)
{
	uint64_t val = 0;
	if (!df_hash_get(&self->folder_by_path, df_hash_string_nocase(path), &val))
	{
		return false;
	}
	const uint32_t idx = (uint32_t)val;
	const df_search_index_folder_entry* fe = &((const df_search_index_folder_entry*)self->folders.p)[idx];
	if (txt_icmp(fe->path, path) != 0)
	{
		return false;
	}
	*out_folder = idx;
	return true;
}

bool df_search_index_find_doc(const df_search_index* self, uint32_t folder, dd_string name, uint32_t* out_doc)
{
	const df_search_index_folder_entry* entry = &((const df_search_index_folder_entry*)self->folders.p)[folder];
	const df_index_file* const* files = (const df_index_file* const*)self->files.p;
	uint32_t lo = entry->first_doc;
	uint32_t hi = entry->first_doc + entry->doc_count;

	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2u;
		if (txt_icmp(df_interned_text(files[mid]->name), name) < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}

	if (lo == entry->first_doc + entry->doc_count || txt_icmp(df_interned_text(files[lo]->name), name) != 0)
	{
		return false;
	}
	*out_doc = lo;
	return true;
}

dd_string df_search_index_path(const df_search_index* self, uint32_t doc, dd_slice_u8 out)
{
	const uint32_t folder_idx = df_search_index_doc_folder(self, doc);
	const dd_string folder = ((const df_search_index_folder_entry*)self->folders.p)[folder_idx].path;
	const dd_string name = df_interned_text(df_search_index_file(self, doc)->name);
	return df_path_combine(folder, name, out);
}

static const df_search_index_property_groups* groups_of(const df_search_index* self, const df_search_term* term)
{
	if (term->type != DF_SEARCH_TERM_VALUE)
	{
		return NULL;
	}
	if (term->key == DF_PROP_RATING)
	{
		return &self->ratings;
	}
	if (term->key == DF_PROP_LABEL)
	{
		return &self->labels;
	}
	return NULL;
}

bool df_search_index_is_indexed_term(const df_search_index* self, const df_search_term* term, bool formats_current,
                                     bool dates_current)
{
	if (groups_of(self, term) != NULL)
	{
		return true;
	}
	if (df_search_term_is_date(term))
	{
		return dates_current;
	}
	/* A folder's documents are numbered together, so a folder term is answered a folder at a time. */
	if (term->type == DF_SEARCH_TERM_FOLDER)
	{
		return true;
	}

	/* An empty or wildcard term matches by other rules than equality and containment, so the documents
	   are asked one by one. */
	if (term->text.len == 0 || term->is_wildcard)
	{
		return false;
	}
	if (term->type == DF_SEARCH_TERM_TEXT)
	{
		return formats_current;
	}

	/* A tag: term compares equality, which no ordering modifier changes the meaning of. */
	return term->type == DF_SEARCH_TERM_VALUE && (term->key == DF_PROP_TAG || term->key == DF_PROP_PERSON) &&
	       !term->modifiers.greater_than && !term->modifiers.less_than;
}

static dd_status evaluate_groups(const df_search_index* self, const df_search_index_property_groups* groups,
                                 df_search_matcher* matcher, const df_search_term* term, df_doc_set* out_docs)
{
	const dd_status st = df_doc_set_create(out_docs, df_search_index_doc_count(self), false);
	if (st != DD_OK)
	{
		return st;
	}
	const uint32_t* reps = (const uint32_t*)groups->representatives.p;
	const df_search_index_folder_entry* folders = (const df_search_index_folder_entry*)self->folders.p;

	for (uint32_t id = 0; id < (uint32_t)groups->representatives.count; ++id)
	{
		const uint32_t doc = reps[id];
		const dd_string folder_path = folders[df_search_index_doc_folder(self, doc)].path;
		const df_index_file* file = df_search_index_file(self, doc);
		const df_item_metadata* md = df_search_index_metadata(self, doc);
		const df_search_result r = df_search_matcher_match_term_md(matcher, folder_path, file, md, term);
		if (df_search_result_is_match(&r))
		{
			df_value_docs_add_to(&groups->docs, out_docs, id);
		}
	}
	return DD_OK;
}

static bool date_term_found_c(df_date_parts_prop target, uint32_t k_orig, uint32_t k_created, uint32_t k_modified,
                              const df_search_index* self, df_search_matcher* matcher, const df_search_term* term,
                              int8_t* answers)
{
	const int64_t* date_vals = (const int64_t*)self->date_values.p;
	uint32_t keys[3];
	size_t count = 0;

	switch (target)
	{
	case DF_DATE_PARTS_ORIGINAL:
		keys[0] = k_orig;
		count = 1;
		break;
	case DF_DATE_PARTS_CREATED:
		keys[0] = k_created;
		count = 1;
		break;
	case DF_DATE_PARTS_MODIFIED:
		keys[0] = k_modified;
		count = 1;
		break;
	case DF_DATE_PARTS_ANY:
		keys[0] = k_orig;
		keys[1] = k_created;
		keys[2] = k_modified;
		count = 3;
		break;
	}

	for (size_t i = 0; i < count; ++i)
	{
		const uint32_t id = keys[i];
		if (answers[id] < 0)
		{
			answers[id] = df_search_matcher_date_key_matches(matcher, term, date_vals[id]) ? 1 : 0;
		}
		if (answers[id] != 0)
		{
			return true;
		}
	}
	return false;
}

static dd_status evaluate_dates(const df_search_index* self, df_search_matcher* matcher, const df_search_term* term,
                                df_doc_set* out_docs)
{
	const uint32_t doc_count = df_search_index_doc_count(self);
	dd_status st = df_doc_set_create(out_docs, doc_count, false);
	if (st != DD_OK)
	{
		return st;
	}

	df_array answers;
	df_array_init(&answers, sizeof(int8_t));
	if (self->date_values.count > 0)
	{
		if ((st = df_array_reserve(&answers, self->date_values.count)) != DD_OK)
		{
			df_doc_set_free(out_docs);
			return st;
		}
		answers.count = self->date_values.count;
		memset(answers.p, 0xFF, self->date_values.count);
	}

	int8_t* ans = (int8_t*)answers.p;
	const uint32_t* dkeys = (const uint32_t*)self->date_keys.p;
	const df_date_parts_prop target = term->date_val.target;
	const bool positive = term->modifiers.positive;

	for (uint32_t doc = 0; doc < doc_count; ++doc)
	{
		const uint32_t* k = dkeys + (size_t)doc * 3u;
		if (date_term_found_c(target, k[0], k[1], k[2], self, matcher, term, ans) == positive)
		{
			df_doc_set_set(out_docs, doc);
		}
	}

	df_array_free(&answers);
	return DD_OK;
}

typedef struct face_found_ctx
{
	const df_search_index* index;
	df_doc_set* result;
} face_found_ctx;

static void on_face_found(void* ctx, dd_string path)
{
	face_found_ctx* fc = (face_found_ctx*)ctx;
	/* Split path into folder and name */
	size_t slash = path.len;
	while (slash > 0 && path.p[slash - 1u] != '\\' && path.p[slash - 1u] != '/')
	{
		--slash;
	}
	if (slash == 0)
	{
		return;
	}
	const dd_string folder = dd_string_make(path.p, slash - 1u);
	const dd_string name = dd_string_make(path.p + slash, path.len - slash);
	uint32_t folder_idx = 0;
	uint32_t doc = 0;
	if (df_search_index_find_folder(fc->index, folder, &folder_idx) &&
	    df_search_index_find_doc(fc->index, folder_idx, name, &doc))
	{
		df_doc_set_set(fc->result, doc);
	}
}

static void add_people(const df_search_index* self, df_doc_set* result, const df_search_matcher* matcher,
                       const df_search_term* term, const df_cancel* cancel, uint32_t cancel_gen)
{
	const dd_string* pnames = (const dd_string*)self->person_names.p;
	const df_search_index_folder_entry* folders = (const df_search_index_folder_entry*)self->folders.p;

	for (uint32_t id = 0; id < (uint32_t)self->person_names.count; ++id)
	{
		if ((id & 255u) == 0u && cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			return;
		}
		const dd_string canonical = df_search_matcher_canonical_person(matcher, pnames[id]);
		if (!df_term_names_person(term, canonical))
		{
			continue;
		}
		const dd_view_u32 docs = df_value_docs_docs(&self->person_docs, id);
		for (size_t di = 0; di < docs.len; ++di)
		{
			const uint32_t doc = docs.p[di];
			const dd_string folder_path = folders[df_search_index_doc_folder(self, doc)].path;
			const dd_string file_name = df_interned_text(df_search_index_file(self, doc)->name);
			if (df_search_matcher_file_name_allowed(matcher, folder_path, file_name, pnames[id]))
			{
				df_doc_set_set(result, doc);
			}
		}
	}

	face_found_ctx fc = {self, result};
	df_search_matcher_for_each_face_named(matcher, term, cancel, cancel_gen, on_face_found, &fc);
}

static dd_status evaluate_text(const df_search_index* self, const df_search_matcher* matcher,
                               const df_search_term* term, const df_cancel* cancel, uint32_t cancel_gen,
                               df_doc_set* out_docs)
{
	dd_status st = df_doc_set_create(out_docs, df_search_index_doc_count(self), false);
	if (st != DD_OK)
	{
		return st;
	}

	const dd_string query = term->nfc_text.len > 0 ? term->nfc_text : term->text;
	df_array candidates;
	df_array_init(&candidates, sizeof(uint32_t));
	bool has_candidates = false;

	st = df_trigram_index_candidates(&self->text_trigrams, query, &has_candidates, &candidates);
	if (st != DD_OK)
	{
		df_array_free(&candidates);
		df_doc_set_free(out_docs);
		return st;
	}

	const dd_string* text_vals = (const dd_string*)self->text_values.p;
	uint32_t checked = 0;

	if (has_candidates)
	{
		const uint32_t* cids = (const uint32_t*)candidates.p;
		for (size_t i = 0; i < candidates.count; ++i)
		{
			const uint32_t id = cids[i];
			if (df_text_term_contains(term, text_vals[id]))
			{
				df_value_docs_add_to(&self->text_docs, out_docs, id);
			}
			if ((++checked & 0xfffu) == 0u && cancel != NULL && df_cancelled(cancel, cancel_gen))
			{
				df_array_free(&candidates);
				return DD_OK;
			}
		}
	}
	else
	{
		for (uint32_t id = 0; id < (uint32_t)self->text_values.count; ++id)
		{
			if (df_text_term_contains(term, text_vals[id]))
			{
				df_value_docs_add_to(&self->text_docs, out_docs, id);
			}
			if ((++checked & 0xfffu) == 0u && cancel != NULL && df_cancelled(cancel, cancel_gen))
			{
				df_array_free(&candidates);
				return DD_OK;
			}
		}
	}
	df_array_free(&candidates);

	uint8_t fstack[256];
	df_array fscratch;
	df_array_init(&fscratch, 1);
	dd_view_u8 fkey;
	st = fold_key_to_slice(term->text, fstack, sizeof fstack, &fscratch, &fkey);
	if (st != DD_OK)
	{
		df_array_free(&fscratch);
		df_doc_set_free(out_docs);
		return st;
	}

	uint32_t id = 0;
	if (key_map_find(&self->formatted_ids, fkey, &id))
	{
		df_value_docs_add_to(&self->formatted_docs, out_docs, id);
	}
	if (key_map_find(&self->split_ids, fkey, &id))
	{
		df_value_docs_add_to(&self->split_docs, out_docs, id);
	}
	df_array_free(&fscratch);

	add_people(self, out_docs, matcher, term, cancel, cancel_gen);

	const df_search_index_folder_entry* folders = (const df_search_index_folder_entry*)self->folders.p;
	for (size_t i = 0; i < self->folders.count; ++i)
	{
		const dd_string folder_name = folders[i].path;
		const bool decides = df_search_matcher_text_term_matches_folder(matcher, term, folder_name) ||
		                     (!term->modifiers.positive && df_text_term_contains(term, folder_name));
		if (decides)
		{
			df_doc_set_set_range(out_docs, folders[i].first_doc, folders[i].doc_count);
		}
	}

	if (!term->modifiers.positive)
	{
		df_doc_set_invert(out_docs);
	}
	return DD_OK;
}

static dd_status evaluate_tag(const df_search_index* self, const df_search_term* term, df_doc_set* out_docs)
{
	dd_status st = df_doc_set_create(out_docs, df_search_index_doc_count(self), false);
	if (st != DD_OK)
	{
		return st;
	}

	uint8_t fstack[256];
	df_array fscratch;
	df_array_init(&fscratch, 1);
	dd_view_u8 fkey;
	st = fold_key_to_slice(term->text, fstack, sizeof fstack, &fscratch, &fkey);
	if (st != DD_OK)
	{
		df_array_free(&fscratch);
		df_doc_set_free(out_docs);
		return st;
	}

	uint32_t id = 0;
	if (key_map_find(&self->tag_ids, fkey, &id))
	{
		df_value_docs_add_to(&self->tag_docs, out_docs, id);
	}
	df_array_free(&fscratch);

	if (!term->modifiers.positive)
	{
		df_doc_set_invert(out_docs);
	}
	return DD_OK;
}

static dd_status evaluate_folder(const df_search_index* self, const df_search_term* term, df_doc_set* out_docs)
{
	const dd_status st = df_doc_set_create(out_docs, df_search_index_doc_count(self), false);
	if (st != DD_OK)
	{
		return st;
	}

	const bool names_files = df_item_selector_has_wildcard(&term->folder_val);
	const df_search_index_folder_entry* folders = (const df_search_index_folder_entry*)self->folders.p;

	for (size_t i = 0; i < self->folders.count; ++i)
	{
		const dd_string folder_name = folders[i].path;
		if (!names_files)
		{
			if (df_folder_term_holds(term, folder_name, df_string_empty()))
			{
				df_doc_set_set_range(out_docs, folders[i].first_doc, folders[i].doc_count);
			}
			continue;
		}
		for (uint32_t doc = folders[i].first_doc; doc < folders[i].first_doc + folders[i].doc_count; ++doc)
		{
			if (df_folder_term_holds(term, folder_name, df_interned_text(df_search_index_file(self, doc)->name)))
			{
				df_doc_set_set(out_docs, doc);
			}
		}
	}

	if (!term->modifiers.positive)
	{
		df_doc_set_invert(out_docs);
	}
	return DD_OK;
}

typedef struct evaluate_each_ctx
{
	const df_search_index* index;
	const df_search_index_view* view;
	df_search_matcher* matcher;
	const df_search_term* term;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_doc_set* result;
	uint32_t checked;
	bool cancelled;
} evaluate_each_ctx;

static void evaluate_each_cb(void* ctx, uint32_t doc)
{
	evaluate_each_ctx* ec = (evaluate_each_ctx*)ctx;
	if (ec->cancelled)
	{
		return;
	}
	if ((++ec->checked & 0xfffu) == 0u && ec->cancel != NULL && df_cancelled(ec->cancel, ec->cancel_gen))
	{
		ec->cancelled = true;
		return;
	}
	const df_search_index_folder_entry* folders = (const df_search_index_folder_entry*)ec->index->folders.p;
	const uint32_t fi = df_search_index_doc_folder(ec->index, doc);
	const dd_string folder_name = folders[fi].path;
	const df_index_folder* live_node = (ec->view != NULL && fi < ec->view->live_nodes.count)
	                                       ? ((const df_index_folder* const*)ec->view->live_nodes.p)[fi]
	                                       : NULL;
	const df_index_file* file = live_node != NULL ? &live_node->files[doc - folders[fi].first_doc]
	                                              : df_search_index_file(ec->index, doc);
	const df_item_metadata* md = df_search_index_metadata(ec->index, doc);
	const df_search_result r = df_search_matcher_match_term_md(ec->matcher, folder_name, file, md, ec->term);
	if (df_search_result_is_match(&r))
	{
		df_doc_set_set(ec->result, doc);
	}
}

static dd_status evaluate_each(const df_search_index* self, const df_search_index_view* view,
                               df_search_matcher* matcher, const df_search_term* term, const df_doc_set* within,
                               const df_cancel* cancel, uint32_t cancel_gen, df_doc_set* out_docs)
{
	const dd_status st = df_doc_set_create(out_docs, df_search_index_doc_count(self), false);
	if (st != DD_OK)
	{
		return st;
	}
	evaluate_each_ctx ec = {self, view, matcher, term, cancel, cancel_gen, out_docs, 0, false};
	df_doc_set_for_each(within, evaluate_each_cb, &ec, UINT32_MAX);
	return DD_OK;
}

static dd_status evaluate_term_in_view(const df_search_index* self, const df_search_index_view* view,
                                       df_search_matcher* matcher, const df_search_term* term, const df_doc_set* within,
                                       bool formats_current, bool dates_current, const df_cancel* cancel,
                                       uint32_t cancel_gen, df_doc_set* out_docs)
{
	const df_search_index_property_groups* groups = groups_of(self, term);
	if (groups != NULL)
	{
		return evaluate_groups(self, groups, matcher, term, out_docs);
	}
	if (df_search_term_is_date(term))
	{
		return dates_current ? evaluate_dates(self, matcher, term, out_docs)
		                     : evaluate_each(self, view, matcher, term, within, cancel, cancel_gen, out_docs);
	}
	if (term->type == DF_SEARCH_TERM_FOLDER)
	{
		return evaluate_folder(self, term, out_docs);
	}
	if (df_search_index_is_indexed_term(self, term, formats_current, dates_current))
	{
		if (term->key == DF_PROP_PERSON)
		{
			const dd_status st = df_doc_set_create(out_docs, df_search_index_doc_count(self), false);
			if (st != DD_OK)
			{
				return st;
			}
			add_people(self, out_docs, matcher, term, cancel, cancel_gen);
			if (!term->modifiers.positive)
			{
				df_doc_set_invert(out_docs);
			}
			return DD_OK;
		}
		return term->type == DF_SEARCH_TERM_TEXT ? evaluate_text(self, matcher, term, cancel, cancel_gen, out_docs)
		                                         : evaluate_tag(self, term, out_docs);
	}
	return evaluate_each(self, view, matcher, term, within, cancel, cancel_gen, out_docs);
}

dd_status df_search_index_evaluate_term(const df_search_index* self, df_search_matcher* matcher,
                                        const df_search_term* term, const df_doc_set* within, bool formats_current,
                                        bool dates_current, const df_cancel* cancel, uint32_t cancel_gen,
                                        df_doc_set* out_docs)
{
	return evaluate_term_in_view(self, NULL, matcher, term, within, formats_current, dates_current, cancel, cancel_gen,
	                             out_docs);
}

/* ---- df_search_index_view ------------------------------------------------------------------------------------ */

dd_status df_search_index_view_init(df_search_index_view* self, const df_search_index* index,
                                    df_search_index_folder_list folders)
{
	df_array_init(&self->clean, sizeof(uint8_t));
	df_doc_set_init(&self->clean_docs);
	self->clean_doc_count = 0;
	self->collection_doc_count = 0;
	df_array_init(&self->unclean_folders, sizeof(uint32_t));
	df_array_init(&self->live_nodes, sizeof(const df_index_folder*));

	if (index->folders.count > 0)
	{
		if (df_array_reserve(&self->clean, index->folders.count) != DD_OK ||
		    df_array_reserve(&self->live_nodes, index->folders.count) != DD_OK)
		{
			df_search_index_view_free(self);
			return DD_NO_MEMORY;
		}
		self->clean.count = index->folders.count;
		memset(self->clean.p, 0, index->folders.count);
		self->live_nodes.count = index->folders.count;
		memset(self->live_nodes.p, 0, index->folders.count * sizeof(const df_index_folder*));
	}

	if (df_doc_set_create(&self->clean_docs, df_search_index_doc_count(index), false) != DD_OK)
	{
		df_search_index_view_free(self);
		return DD_NO_MEMORY;
	}

	uint8_t* clean_arr = (uint8_t*)self->clean.p;
	const df_search_index_folder_entry* idx_folders = (const df_search_index_folder_entry*)index->folders.p;

	for (uint32_t position = 0; position < (uint32_t)folders.len; ++position)
	{
		const df_index_folder* node = folders.p[position].node;
		if (node == NULL || !node->is_in_collection)
		{
			continue;
		}

		self->collection_doc_count += node->file_count;

		uint32_t entry = 0;
		if (!df_search_index_folder_of(index, node, &entry) || idx_folders[entry].revision != node->search_revision)
		{
			uint32_t* slot = (uint32_t*)df_array_push(&self->unclean_folders);
			if (slot == NULL)
			{
				df_search_index_view_free(self);
				return DD_NO_MEMORY;
			}
			*slot = position;
			continue;
		}

		clean_arr[entry] = 1u;
		if (entry < self->live_nodes.count)
		{
			const df_index_folder** live = (const df_index_folder**)self->live_nodes.p;
			df_index_folder_release(live[entry]);
			live[entry] = df_index_folder_retain(node);
		}
		df_doc_set_set_range(&self->clean_docs, idx_folders[entry].first_doc, idx_folders[entry].doc_count);
		self->clean_doc_count += idx_folders[entry].doc_count;
	}

	return DD_OK;
}

void df_search_index_view_free(df_search_index_view* self)
{
	const df_index_folder* const* live = (const df_index_folder* const*)self->live_nodes.p;
	for (size_t i = 0; i < self->live_nodes.count; ++i)
	{
		df_index_folder_release(live[i]);
	}
	df_array_free(&self->live_nodes);
	df_array_free(&self->clean);
	df_doc_set_free(&self->clean_docs);
	df_array_free(&self->unclean_folders);
	self->clean_doc_count = 0;
	self->collection_doc_count = 0;
}

bool df_search_index_view_is_clean(const df_search_index_view* self, const df_search_index* index,
                                   const df_index_folder* node)
{
	uint32_t entry = 0;
	if (!df_search_index_folder_of(index, node, &entry))
	{
		return false;
	}
	return ((const uint8_t*)self->clean.p)[entry] != 0;
}

/* ---- df_search_index_evaluator ------------------------------------------------------------------------------- */

dd_status df_search_index_evaluator_init(df_search_index_evaluator* self, const df_search_index* index,
                                         df_search_index_folder_list folders)
{
	memset(self, 0, sizeof *self);
	self->index = df_search_index_retain(index);
	df_doc_set_init(&self->base);
	df_array_init(&self->leaves, sizeof(df_search_index_cached_leaf));
	df_array_init(&self->eligible, sizeof(df_search_index_cached_eligible));

	dd_status st = df_search_index_view_init(&self->view, index, folders);
	if (st != DD_OK)
	{
		df_search_index_evaluator_free(self);
		return st;
	}

	char cur_sig[DF_SEARCH_INDEX_FORMAT_SIG_CAP];
	const dd_string cur = df_search_index_current_format_signature(dd_slice_of((uint8_t*)cur_sig, sizeof cur_sig));
	self->formats_current = dd_string_eq(df_search_index_format_signature(index), cur);
	const txt_date now_td = {(uint64_t)sys_utc_now()};
	self->dates_current = self->formats_current && index->date_day == txt_date_to_days(now_td);

	st = df_doc_set_copy(&self->base, &self->view.clean_docs);
	if (st != DD_OK)
	{
		df_search_index_evaluator_free(self);
		return st;
	}
	df_doc_set_intersect(&self->base, &index->listed_docs);
	return DD_OK;
}

static void clear_leaves(df_search_index_evaluator* self)
{
	df_search_index_cached_leaf* leaves = (df_search_index_cached_leaf*)self->leaves.p;
	for (size_t i = 0; i < self->leaves.count; ++i)
	{
		df_doc_set_free(&leaves[i].docs);
	}
	df_array_clear(&self->leaves);
}

void df_search_index_evaluator_free(df_search_index_evaluator* self)
{
	clear_leaves(self);
	df_array_free(&self->leaves);

	df_search_index_cached_eligible* elig = (df_search_index_cached_eligible*)self->eligible.p;
	for (size_t i = 0; i < self->eligible.count; ++i)
	{
		df_doc_set_free(&elig[i].docs);
	}
	df_array_free(&self->eligible);

	if (self->leaf_people != NULL)
	{
		df_overview_release((const struct df_overview*)self->leaf_people);
		self->leaf_people = NULL;
	}

	df_doc_set_free(&self->base);
	df_search_index_view_free(&self->view);
	df_search_index_release(self->index);
	self->index = NULL;
}

typedef struct eligible_filter_ctx
{
	const df_search_index* index;
	const df_search_index_view* view;
	const df_search_matcher* matcher;
	df_doc_set* result;
} eligible_filter_ctx;

static void eligible_filter_cb(void* ctx, uint32_t doc)
{
	eligible_filter_ctx* ec = (eligible_filter_ctx*)ctx;
	const df_search_index_folder_entry* folders = (const df_search_index_folder_entry*)ec->index->folders.p;
	const uint32_t fi = df_search_index_doc_folder(ec->index, doc);
	const df_index_folder* live_node = (ec->view != NULL && fi < ec->view->live_nodes.count)
	                                       ? ((const df_index_folder* const*)ec->view->live_nodes.p)[fi]
	                                       : NULL;
	const df_index_file* file = live_node != NULL ? &live_node->files[doc - folders[fi].first_doc]
	                                              : df_search_index_file(ec->index, doc);
	if (!df_search_matcher_can_contain(ec->matcher, file->search_presence))
	{
		df_doc_set_reset(ec->result, doc);
	}
}

static dd_status eligible_docs(df_search_index_evaluator* self, const df_search_matcher* matcher, df_doc_set* out)
{
	const df_search_presence_mask required = matcher->required_presence;
	if (required == 0)
	{
		return df_doc_set_copy(out, &self->base);
	}

	const bool can_match_folder = matcher->can_match_folder;
	const df_search_index_cached_eligible* elig = (const df_search_index_cached_eligible*)self->eligible.p;
	for (size_t i = 0; i < self->eligible.count; ++i)
	{
		if (elig[i].required_presence == required && elig[i].can_match_folder == can_match_folder)
		{
			return df_doc_set_copy(out, &elig[i].docs);
		}
	}

	dd_status st = df_doc_set_copy(out, &self->base);
	if (st != DD_OK)
	{
		return st;
	}

	const df_search_index_folder_entry* folders = (const df_search_index_folder_entry*)self->index->folders.p;
	const df_index_folder* const* live = (const df_index_folder* const*)self->view.live_nodes.p;
	for (size_t i = 0; i < self->index->folders.count; ++i)
	{
		const df_index_folder* node = (live != NULL && i < self->view.live_nodes.count && live[i] != NULL)
		                                  ? live[i]
		                                  : folders[i].node;
		if (!can_match_folder && !df_search_matcher_can_contain(matcher, node->search_presence_summary))
		{
			df_doc_set_reset_range(out, folders[i].first_doc, folders[i].doc_count);
		}
	}

	eligible_filter_ctx ec = {self->index, &self->view, matcher, out};
	df_doc_set_for_each(out, eligible_filter_cb, &ec, UINT32_MAX);

	if (self->eligible.count < DF_MAX_CACHED_ELIGIBLE)
	{
		df_search_index_cached_eligible* slot = (df_search_index_cached_eligible*)df_array_push(&self->eligible);
		if (slot != NULL)
		{
			slot->required_presence = required;
			slot->can_match_folder = can_match_folder;
			df_doc_set_init(&slot->docs);
			if (df_doc_set_copy(&slot->docs, out) != DD_OK)
			{
				df_array_remove(&self->eligible, self->eligible.count - 1u);
			}
		}
	}

	return DD_OK;
}

static dd_status leaf_docs(df_search_index_evaluator* self, df_search_matcher* matcher, const df_search_term* term,
                           const df_doc_set* within, bool within_is_eligible, const df_cancel* cancel,
                           uint32_t cancel_gen, df_doc_set* out)
{
	df_search_term key = *term;
	key.modifiers.logical_op = DF_SEARCH_BOOL_NONE;
	key.modifiers.begin_group = 0;
	key.modifiers.end_group = 0;

	const df_search_presence_mask required = matcher->required_presence;
	const bool can_match_folder = matcher->can_match_folder;

	const df_search_index_cached_leaf* leaves = (const df_search_index_cached_leaf*)self->leaves.p;
	for (size_t i = 0; i < self->leaves.count; ++i)
	{
		if (leaves[i].required_presence == required && leaves[i].can_match_folder == can_match_folder &&
		    df_search_term_eq(&leaves[i].term, &key))
		{
			return df_doc_set_copy(out, &leaves[i].docs);
		}
	}

	const bool indexed = df_search_index_is_indexed_term(self->index, term, self->formats_current, self->dates_current);
	const dd_status st = evaluate_term_in_view(self->index, &self->view, matcher, term, within, self->formats_current,
	                                           self->dates_current, cancel, cancel_gen, out);
	if (st != DD_OK)
	{
		return st;
	}

	const bool cancelled = cancel != NULL && df_cancelled(cancel, cancel_gen);
	if ((indexed || within_is_eligible) && !cancelled)
	{
		if (self->leaves.count >= DF_MAX_CACHED_LEAVES)
		{
			df_doc_set_free(&((df_search_index_cached_leaf*)self->leaves.p)[0].docs);
			df_array_remove(&self->leaves, 0);
		}
		df_search_index_cached_leaf* slot = (df_search_index_cached_leaf*)df_array_push(&self->leaves);
		if (slot != NULL)
		{
			slot->term = key;
			slot->required_presence = required;
			slot->can_match_folder = can_match_folder;
			df_doc_set_init(&slot->docs);
			if (df_doc_set_copy(&slot->docs, out) != DD_OK)
			{
				df_array_remove(&self->leaves, self->leaves.count - 1u);
			}
		}
	}

	return DD_OK;
}

typedef struct combine_eval_ctx
{
	df_search_index_evaluator* eval;
	df_search_matcher* matcher;
	const df_doc_set* eligible;
	const df_cancel* cancel;
	uint32_t cancel_gen;
} combine_eval_ctx;

static void combine_leaf(void* ctx, const df_search_term* term, void* out_value)
{
	combine_eval_ctx* cc = (combine_eval_ctx*)ctx;
	df_doc_set* out = (df_doc_set*)out_value;
	df_doc_set_init(out);
	if (leaf_docs(cc->eval, cc->matcher, term, cc->eligible, true, cc->cancel, cc->cancel_gen, out) != DD_OK)
	{
		(void)df_doc_set_create(out, df_search_index_doc_count(cc->eval->index), false);
	}
}

static void combine_and_into(void* ctx, void* state, const void* value)
{
	(void)ctx;
	df_doc_set_intersect((df_doc_set*)state, (const df_doc_set*)value);
}

static void combine_or_into(void* ctx, void* state, const void* value)
{
	(void)ctx;
	df_doc_set_unite((df_doc_set*)state, (const df_doc_set*)value);
}

static void combine_identity(void* ctx, void* out_value)
{
	combine_eval_ctx* cc = (combine_eval_ctx*)ctx;
	df_doc_set* out = (df_doc_set*)out_value;
	df_doc_set_init(out);
	(void)df_doc_set_create(out, df_search_index_doc_count(cc->eval->index), true);
}

static void combine_init_empty(void* ctx, void* out_value)
{
	(void)ctx;
	df_doc_set_init((df_doc_set*)out_value);
}

static void combine_free_value(void* ctx, void* value)
{
	(void)ctx;
	df_doc_set_free((df_doc_set*)value);
}

static void combine_move_value(void* ctx, void* dst, void* src)
{
	(void)ctx;
	*(df_doc_set*)dst = *(df_doc_set*)src;
	df_doc_set_init((df_doc_set*)src);
}

dd_status df_search_index_evaluator_evaluate(df_search_index_evaluator* self, df_search_matcher* matcher,
                                             const df_cancel* cancel, uint32_t cancel_gen, df_doc_set* out_docs)
{
	df_doc_set_init(out_docs);

	if (matcher->face_people != (const struct df_overview*)self->leaf_people)
	{
		clear_leaves(self);
		if (self->leaf_people != NULL)
		{
			df_overview_release((const struct df_overview*)self->leaf_people);
		}
		self->leaf_people = (const struct df_faces_overview*)(matcher->face_people != NULL
		                                                          ? df_overview_retain(matcher->face_people)
		                                                          : NULL);
	}

	const size_t term_count = matcher->search.term_count;
	if (term_count == 0)
	{
		return df_doc_set_create(out_docs, df_search_index_doc_count(self->index), false);
	}

	df_doc_set eligible;
	df_doc_set_init(&eligible);
	dd_status st = eligible_docs(self, matcher, &eligible);
	if (st != DD_OK)
	{
		return st;
	}

	bool is_conjunction = true;
	for (size_t i = 0; i < term_count; ++i)
	{
		const df_search_term* t = &matcher->search.terms[i];
		if (t->modifiers.begin_group != 0 || t->modifiers.end_group != 0 ||
		    t->modifiers.logical_op == DF_SEARCH_BOOL_OR)
		{
			is_conjunction = false;
			break;
		}
	}

	if (is_conjunction)
	{
		const df_search_term* ordered[DF_SEARCH_MAX_TERMS];
		size_t out_idx = 0;
		for (size_t i = 0; i < term_count; ++i)
		{
			if (df_search_index_is_indexed_term(self->index, &matcher->search.terms[i], self->formats_current,
			                                    self->dates_current))
			{
				ordered[out_idx++] = &matcher->search.terms[i];
			}
		}
		for (size_t i = 0; i < term_count; ++i)
		{
			if (!df_search_index_is_indexed_term(self->index, &matcher->search.terms[i], self->formats_current,
			                                     self->dates_current))
			{
				ordered[out_idx++] = &matcher->search.terms[i];
			}
		}

		df_doc_set result = eligible;
		bool narrowed = false;

		for (size_t i = 0; i < term_count; ++i)
		{
			if ((cancel != NULL && df_cancelled(cancel, cancel_gen)) || !df_doc_set_any(&result))
			{
				break;
			}
			df_doc_set leaf;
			df_doc_set_init(&leaf);
			st = leaf_docs(self, matcher, ordered[i], &result, !narrowed, cancel, cancel_gen, &leaf);
			if (st != DD_OK)
			{
				df_doc_set_free(&result);
				return st;
			}
			df_doc_set_intersect(&result, &leaf);
			df_doc_set_free(&leaf);
			narrowed = true;
		}

		*out_docs = result;
		return DD_OK;
	}

	combine_eval_ctx cc = {self, matcher, &eligible, cancel, cancel_gen};
	df_combine_ops ops;
	ops.leaf = combine_leaf;
	ops.and_into = combine_and_into;
	ops.or_into = combine_or_into;
	ops.identity = combine_identity;
	ops.init_empty = combine_init_empty;
	ops.free_value = combine_free_value;
	ops.move_value = combine_move_value;
	ops.value_size = sizeof(df_doc_set);
	ops.ctx = &cc;

	df_doc_set result;
	df_doc_set_init(&result);
	st = df_combine_search_terms(matcher->search.terms, term_count, &ops, &result);
	if (st != DD_OK)
	{
		df_doc_set_free(&eligible);
		df_doc_set_free(&result);
		return st;
	}

	df_doc_set_intersect(&result, &eligible);
	df_doc_set_free(&eligible);
	*out_docs = result;
	return DD_OK;
}
