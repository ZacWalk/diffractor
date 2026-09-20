// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Compressed posting lists, inverted index, and trigram index implementation.

#include "model_postings.h"

#include "libdesktop/text/compare.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/text/wildcard.h"

dd_status df_append_varint(df_array* out, uint32_t v)
{
	while (v >= 0x80u)
	{
		uint8_t* slot = (uint8_t*)df_array_push(out);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = (uint8_t)(v | 0x80u);
		v >>= 7;
	}

	uint8_t* last = (uint8_t*)df_array_push(out);
	if (last == NULL)
	{
		return DD_NO_MEMORY;
	}
	*last = (uint8_t)v;
	return DD_OK;
}

uint32_t df_read_varint(dd_view_u8 bytes, size_t* pos)
{
	uint32_t v = 0;
	uint32_t shift = 0;

	while (*pos < bytes.len)
	{
		const uint8_t b = bytes.p[(*pos)++];
		v |= (uint32_t)(b & 0x7fu) << shift;
		if ((b & 0x80u) == 0)
		{
			break;
		}
		shift += 7;
		if (shift >= 32)
		{
			break;
		}
	}

	return v;
}

void df_posting_list_init(df_posting_list* self)
{
	df_array_init(&self->bytes, sizeof(uint8_t));
	self->last = 0;
	self->count = 0;
	self->has_last = false;
}

void df_posting_list_free(df_posting_list* self)
{
	df_array_free(&self->bytes);
	self->last = 0;
	self->count = 0;
	self->has_last = false;
}

void df_posting_list_clear(df_posting_list* self)
{
	df_array_clear(&self->bytes);
	self->last = 0;
	self->count = 0;
	self->has_last = false;
}

dd_status df_posting_list_add(df_posting_list* self, uint32_t id)
{
	uint32_t delta = id;
	if (self->has_last)
	{
		if (id <= self->last)
		{
			return DD_OK;
		}
		delta = id - self->last;
	}

	const dd_status st = df_append_varint(&self->bytes, delta);
	if (st != DD_OK)
	{
		return st;
	}

	self->last = id;
	self->has_last = true;
	self->count += 1;
	return DD_OK;
}

dd_status df_posting_list_to_array(const df_posting_list* self, df_array* out)
{
	df_array_clear(out);
	const dd_status st = df_array_reserve(out, self->count);
	if (st != DD_OK)
	{
		return st;
	}

	const dd_view_u8 view = df_array_bytes(&self->bytes);
	size_t pos = 0;
	uint32_t prev = 0;
	bool first = true;

	while (pos < view.len)
	{
		const uint32_t delta = df_read_varint(view, &pos);
		prev = first ? delta : prev + delta;
		first = false;
		uint32_t* slot = (uint32_t*)df_array_push(out);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = prev;
	}

	return DD_OK;
}

void df_posting_list_for_each(const df_posting_list* self, df_posting_fn* fn, void* ctx)
{
	const dd_view_u8 view = df_array_bytes(&self->bytes);
	size_t pos = 0;
	uint32_t prev = 0;
	bool first = true;

	while (pos < view.len)
	{
		const uint32_t delta = df_read_varint(view, &pos);
		prev = first ? delta : prev + delta;
		first = false;
		fn(ctx, prev);
	}
}

dd_status df_posting_list_from_sorted(df_posting_list* self, dd_view_u32 sorted_ids)
{
	df_posting_list_clear(self);
	for (size_t i = 0; i < sorted_ids.len; ++i)
	{
		const dd_status st = df_posting_list_add(self, sorted_ids.p[i]);
		if (st != DD_OK)
		{
			return st;
		}
	}
	return DD_OK;
}

dd_status df_postings_intersect(dd_view_u32 a, dd_view_u32 b, df_array* out)
{
	df_array_clear(out);
	const dd_status st = df_array_reserve(out, df_min_size(a.len, b.len));
	if (st != DD_OK)
	{
		return st;
	}

	size_t i = 0;
	size_t j = 0;
	while (i < a.len && j < b.len)
	{
		if (a.p[i] < b.p[j])
		{
			++i;
		}
		else if (b.p[j] < a.p[i])
		{
			++j;
		}
		else
		{
			uint32_t* slot = (uint32_t*)df_array_push(out);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = a.p[i];
			++i;
			++j;
		}
	}
	return DD_OK;
}

dd_status df_postings_union(dd_view_u32 a, dd_view_u32 b, df_array* out)
{
	df_array_clear(out);
	const dd_status st = df_array_reserve(out, a.len + b.len);
	if (st != DD_OK)
	{
		return st;
	}

	size_t i = 0;
	size_t j = 0;
	while (i < a.len && j < b.len)
	{
		uint32_t val = 0;
		if (a.p[i] < b.p[j])
		{
			val = a.p[i++];
		}
		else if (b.p[j] < a.p[i])
		{
			val = b.p[j++];
		}
		else
		{
			val = a.p[i++];
			++j;
		}
		uint32_t* slot = (uint32_t*)df_array_push(out);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = val;
	}

	while (i < a.len)
	{
		uint32_t* slot = (uint32_t*)df_array_push(out);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = a.p[i++];
	}
	while (j < b.len)
	{
		uint32_t* slot = (uint32_t*)df_array_push(out);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = b.p[j++];
	}
	return DD_OK;
}

dd_status df_postings_difference(dd_view_u32 a, dd_view_u32 b, df_array* out)
{
	df_array_clear(out);
	const dd_status st = df_array_reserve(out, a.len);
	if (st != DD_OK)
	{
		return st;
	}

	size_t i = 0;
	size_t j = 0;
	while (i < a.len)
	{
		if (j >= b.len || a.p[i] < b.p[j])
		{
			uint32_t* slot = (uint32_t*)df_array_push(out);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = a.p[i++];
		}
		else if (b.p[j] < a.p[i])
		{
			++j;
		}
		else
		{
			++i;
			++j;
		}
	}
	return DD_OK;
}

void df_inverted_index_init(df_inverted_index* self)
{
	df_array_init(&self->terms, sizeof(df_inverted_term));
	df_hash_init(&self->by_key);
	self->doc_count = 0;
}

void df_inverted_index_free(df_inverted_index* self)
{
	for (size_t i = 0; i < self->terms.count; ++i)
	{
		df_inverted_term* t = (df_inverted_term*)df_array_at(&self->terms, i);
		df_posting_list_free(&t->postings);
	}
	df_array_free(&self->terms);
	df_hash_free(&self->by_key);
	self->doc_count = 0;
}

static df_inverted_term* find_inverted_term(const df_inverted_index* self, dd_string term)
{
	const uint64_t h = df_hash_string_nocase(term);
	uint64_t idx = 0;
	if (df_hash_get(&self->by_key, h, &idx))
	{
		df_inverted_term* candidate = (df_inverted_term*)df_array_at(&self->terms, (size_t)idx);
		if (txt_icmp(candidate->term, term) == 0)
		{
			return candidate;
		}
	}
	for (size_t i = 0; i < self->terms.count; ++i)
	{
		df_inverted_term* t = (df_inverted_term*)df_array_at(&self->terms, i);
		if (txt_icmp(t->term, term) == 0)
		{
			return t;
		}
	}
	return NULL;
}

dd_status df_inverted_index_add_document(df_inverted_index* self, uint32_t id, dd_view_string terms)
{
	for (size_t i = 0; i < terms.len; ++i)
	{
		const dd_string term = terms.p[i];
		df_inverted_term* entry = find_inverted_term(self, term);
		if (entry == NULL)
		{
			const size_t new_idx = self->terms.count;
			entry = (df_inverted_term*)df_array_push(&self->terms);
			if (entry == NULL)
			{
				return DD_NO_MEMORY;
			}
			entry->term = df_intern(term);
			df_posting_list_init(&entry->postings);
			const uint64_t h = df_hash_string_nocase(entry->term);
			const dd_status hst = df_hash_put(&self->by_key, h, (uint64_t)new_idx);
			if (hst != DD_OK)
			{
				return hst;
			}
		}
		const dd_status st = df_posting_list_add(&entry->postings, id);
		if (st != DD_OK)
		{
			return st;
		}
	}

	const uint32_t next_doc = id == UINT32_MAX ? id : id + 1u;
	if (next_doc > self->doc_count)
	{
		self->doc_count = next_doc;
	}
	return DD_OK;
}

dd_status df_inverted_index_find(const df_inverted_index* self, dd_string term, df_array* out)
{
	df_array_clear(out);
	const df_inverted_term* entry = find_inverted_term(self, term);
	if (entry == NULL)
	{
		return DD_OK;
	}
	return df_posting_list_to_array(&entry->postings, out);
}

size_t df_inverted_index_byte_size(const df_inverted_index* self)
{
	size_t total = 0;
	for (size_t i = 0; i < self->terms.count; ++i)
	{
		const df_inverted_term* t = (const df_inverted_term*)df_array_at(&self->terms, i);
		total += df_posting_list_byte_size(&t->postings);
	}
	return total;
}

void df_for_each_trigram(dd_string text, df_trigram_fn* fn, void* ctx)
{
	uint32_t a = 0;
	uint32_t b = 0;
	int32_t filled = 0;
	size_t pos = 0;

	while (pos < text.len)
	{
		const uint32_t cp = txt_utf8_pop(text, &pos);
		const uint32_t c = txt_normalize_for_compare(cp);

		if (filled >= 2)
		{
			const uint64_t key = ((uint64_t)a << 42) | ((uint64_t)b << 21) | (uint64_t)c;
			fn(ctx, key);
		}
		else
		{
			++filled;
		}

		a = b;
		b = c;
	}
}

void df_trigram_index_init(df_trigram_index* self)
{
	df_array_init(&self->pending, sizeof(df_trigram_pending));
	df_array_init(&self->grams, sizeof(df_trigram_entry));
	df_array_init(&self->postings, sizeof(uint8_t));
	self->doc_count = 0;
}

void df_trigram_index_free(df_trigram_index* self)
{
	df_array_free(&self->pending);
	df_array_free(&self->grams);
	df_array_free(&self->postings);
	self->doc_count = 0;
}

typedef struct trigram_add_ctx
{
	df_trigram_index* index;
	uint32_t id;
	dd_status status;
} trigram_add_ctx;

static void on_add_trigram(void* ctx_in, uint64_t key)
{
	trigram_add_ctx* ctx = (trigram_add_ctx*)ctx_in;
	if (ctx->status != DD_OK)
	{
		return;
	}
	df_trigram_pending* slot = (df_trigram_pending*)df_array_push(&ctx->index->pending);
	if (slot == NULL)
	{
		ctx->status = DD_NO_MEMORY;
		return;
	}
	slot->gram = key;
	slot->id = ctx->id;
}

dd_status df_trigram_index_add(df_trigram_index* self, uint32_t id, dd_string text)
{
	trigram_add_ctx ctx = {self, id, DD_OK};
	df_for_each_trigram(text, on_add_trigram, &ctx);
	if (ctx.status != DD_OK)
	{
		return ctx.status;
	}
	const uint32_t next_doc = id == UINT32_MAX ? id : id + 1u;
	if (next_doc > self->doc_count)
	{
		self->doc_count = next_doc;
	}
	return DD_OK;
}

size_t df_trigram_index_byte_size(const df_trigram_index* self)
{
	return self->pending.capacity * sizeof(df_trigram_pending) + self->grams.capacity * sizeof(df_trigram_entry) +
	       self->postings.capacity;
}

static dd_status sort_by_gram(df_array* v)
{
	enum
	{
		PASSES = sizeof(uint64_t)
	};
	const size_t n = v->count;
	if (n < 2)
	{
		return DD_OK;
	}

	const dd_allocator* alloc = df_alloc();
	size_t (*counts)[256] = dd_alloc(alloc, PASSES * sizeof *counts);
	if (counts == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(counts, 0, PASSES * sizeof *counts);

	const df_trigram_pending* items = (const df_trigram_pending*)v->p;
	for (size_t i = 0; i < n; ++i)
	{
		const uint64_t g = items[i].gram;
		for (size_t p = 0; p < PASSES; ++p)
		{
			++counts[p][(uint8_t)(g >> (p * 8))];
		}
	}

	df_array scratch;
	df_array_init(&scratch, sizeof(df_trigram_pending));

	for (size_t p = 0; p < PASSES; ++p)
	{
		const df_trigram_pending* cur = (const df_trigram_pending*)v->p;
		const uint8_t first_byte = (uint8_t)(cur[0].gram >> (p * 8));
		if (counts[p][first_byte] == n)
		{
			continue;
		}

		if (scratch.count != n)
		{
			const dd_status st = df_array_reserve(&scratch, n);
			if (st != DD_OK)
			{
				df_array_free(&scratch);
				dd_free(alloc, counts, PASSES * sizeof *counts);
				return st;
			}
			scratch.count = n;
		}

		size_t at[256];
		size_t offset = 0;
		for (size_t b = 0; b < 256; ++b)
		{
			at[b] = offset;
			offset += counts[p][b];
		}

		df_trigram_pending* dst = (df_trigram_pending*)scratch.p;
		for (size_t i = 0; i < n; ++i)
		{
			const uint8_t byte_val = (uint8_t)(cur[i].gram >> (p * 8));
			dst[at[byte_val]++] = cur[i];
		}

		const df_array tmp = *v;
		*v = scratch;
		scratch = tmp;
	}

	df_array_free(&scratch);
	dd_free(alloc, counts, PASSES * sizeof *counts);
	return DD_OK;
}

dd_status df_trigram_index_freeze(df_trigram_index* self)
{
	const dd_status sort_st = sort_by_gram(&self->pending);
	if (sort_st != DD_OK)
	{
		return sort_st;
	}

	df_array_clear(&self->grams);
	df_array_clear(&self->postings);
	const dd_status res_st = df_array_reserve(&self->postings, self->pending.count);
	if (res_st != DD_OK)
	{
		return res_st;
	}

	const df_trigram_pending* pending = (const df_trigram_pending*)self->pending.p;
	size_t i = 0;
	while (i < self->pending.count)
	{
		const uint64_t gram = pending[i].gram;
		const uint32_t offset = (uint32_t)self->postings.count;
		uint32_t count = 0;
		uint32_t last = 0;

		while (i < self->pending.count && pending[i].gram == gram)
		{
			const uint32_t id = pending[i].id;
			++i;

			if (count != 0 && id <= last)
			{
				continue;
			}

			const dd_status vst = df_append_varint(&self->postings, count == 0 ? id : id - last);
			if (vst != DD_OK)
			{
				return vst;
			}
			last = id;
			++count;
		}

		df_trigram_entry* entry = (df_trigram_entry*)df_array_push(&self->grams);
		if (entry == NULL)
		{
			return DD_NO_MEMORY;
		}
		entry->gram = gram;
		entry->offset = offset;
		entry->count = count;
	}

	df_array_free(&self->pending);
	return DD_OK;
}

typedef struct trigram_collect_ctx
{
	df_array* qgrams;
	dd_status status;
} trigram_collect_ctx;

static void on_collect_qgram(void* ctx_in, uint64_t key)
{
	trigram_collect_ctx* ctx = (trigram_collect_ctx*)ctx_in;
	if (ctx->status != DD_OK)
	{
		return;
	}
	uint64_t* slot = (uint64_t*)df_array_push(ctx->qgrams);
	if (slot == NULL)
	{
		ctx->status = DD_NO_MEMORY;
		return;
	}
	*slot = key;
}

static int32_t cmp_u64(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint64_t va = *(const uint64_t*)a;
	const uint64_t vb = *(const uint64_t*)b;
	if (va != vb)
	{
		return va < vb ? -1 : 1;
	}
	return 0;
}

static int32_t cmp_entry_count(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_trigram_entry* ea = *(const df_trigram_entry* const*)a;
	const df_trigram_entry* eb = *(const df_trigram_entry* const*)b;
	if (ea->count != eb->count)
	{
		return ea->count < eb->count ? -1 : 1;
	}
	return 0;
}

static const df_trigram_entry* find_gram(const df_trigram_entry* grams, size_t count, uint64_t key)
{
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (grams[mid].gram < key)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo < count && grams[lo].gram == key)
	{
		return &grams[lo];
	}
	return NULL;
}

dd_status df_trigram_index_candidates(const df_trigram_index* self, dd_string query, bool* out_has_candidates,
                                      df_array* out_ids)
{
	*out_has_candidates = false;
	df_array_clear(out_ids);

	if (self->pending.count > 0)
	{
		return DD_OK;
	}

	df_array qgrams;
	df_array_init(&qgrams, sizeof(uint64_t));
	trigram_collect_ctx ctx = {&qgrams, DD_OK};
	df_for_each_trigram(query, on_collect_qgram, &ctx);
	if (ctx.status != DD_OK)
	{
		df_array_free(&qgrams);
		return ctx.status;
	}

	if (qgrams.count == 0)
	{
		df_array_free(&qgrams);
		return DD_OK;
	}

	const dd_status sort_st = df_array_sort(&qgrams, cmp_u64, NULL);
	if (sort_st != DD_OK)
	{
		df_array_free(&qgrams);
		return sort_st;
	}

	uint64_t* qitems = (uint64_t*)qgrams.p;
	size_t unique_count = 1;
	for (size_t i = 1; i < qgrams.count; ++i)
	{
		if (qitems[i] != qitems[unique_count - 1])
		{
			qitems[unique_count++] = qitems[i];
		}
	}
	qgrams.count = unique_count;

	df_array lists;
	df_array_init(&lists, sizeof(const df_trigram_entry*));
	const dd_status res_st = df_array_reserve(&lists, unique_count);
	if (res_st != DD_OK)
	{
		df_array_free(&lists);
		df_array_free(&qgrams);
		return res_st;
	}

	const df_trigram_entry* grams = (const df_trigram_entry*)self->grams.p;
	for (size_t i = 0; i < unique_count; ++i)
	{
		const df_trigram_entry* found = find_gram(grams, self->grams.count, qitems[i]);
		if (found == NULL)
		{
			/* Trigram absent -> 0 candidates. */
			*out_has_candidates = true;
			df_array_free(&lists);
			df_array_free(&qgrams);
			return DD_OK;
		}
		const df_trigram_entry** slot = (const df_trigram_entry**)df_array_push(&lists);
		*slot = found;
	}

	const dd_status lsort_st = df_array_sort(&lists, cmp_entry_count, NULL);
	if (lsort_st != DD_OK)
	{
		df_array_free(&lists);
		df_array_free(&qgrams);
		return lsort_st;
	}

	const df_trigram_entry** sorted_lists = (const df_trigram_entry**)lists.p;
	const dd_view_u8 postings = df_array_bytes(&self->postings);

	/* Materialise smallest list first. */
	{
		const df_trigram_entry* first = sorted_lists[0];
		const dd_status r0 = df_array_reserve(out_ids, first->count);
		if (r0 != DD_OK)
		{
			df_array_free(&lists);
			df_array_free(&qgrams);
			return r0;
		}
		size_t pos = first->offset;
		uint32_t prev = 0;
		for (uint32_t i = 0; i < first->count; ++i)
		{
			const uint32_t delta = df_read_varint(postings, &pos);
			prev = i == 0 ? delta : prev + delta;
			uint32_t* slot = (uint32_t*)df_array_push(out_ids);
			*slot = prev;
		}
	}

	df_array next;
	df_array_init(&next, sizeof(uint32_t));

	for (size_t li = 1; li < lists.count && out_ids->count > 0; ++li)
	{
		const df_trigram_entry* e = sorted_lists[li];
		df_array_clear(&next);
		const dd_status rn = df_array_reserve(&next, df_min_size(out_ids->count, (size_t)e->count));
		if (rn != DD_OK)
		{
			df_array_free(&next);
			df_array_free(&lists);
			df_array_free(&qgrams);
			return rn;
		}

		const uint32_t* cur = (const uint32_t*)out_ids->p;
		const size_t cur_len = out_ids->count;
		size_t r = 0;
		size_t pos = e->offset;
		uint32_t prev = 0;

		for (uint32_t i = 0; i < e->count; ++i)
		{
			const uint32_t delta = df_read_varint(postings, &pos);
			prev = i == 0 ? delta : prev + delta;

			while (r < cur_len && cur[r] < prev)
			{
				++r;
			}
			if (r < cur_len && cur[r] == prev)
			{
				uint32_t* slot = (uint32_t*)df_array_push(&next);
				*slot = prev;
				++r;
			}
		}

		const df_array tmp = *out_ids;
		*out_ids = next;
		next = tmp;
	}

	df_array_free(&next);
	df_array_free(&lists);
	df_array_free(&qgrams);
	*out_has_candidates = true;
	return DD_OK;
}
