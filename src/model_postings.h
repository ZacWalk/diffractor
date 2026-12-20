// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Compressed posting lists and the trigram index. Encodes a strictly increasing list of
// document (item) ids as delta + variable-byte (VByte) bytes; the trigram index built on top of it
// narrows a substring to the few values that could contain it, for prediction in the address box and
// for the search index's free-text terms (model_search_index.h); the boolean set operations and the
// term inverted index above them are implemented and tested.

#ifndef DF_MODEL_POSTINGS_H
#define DF_MODEL_POSTINGS_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Appends v to out (stride 1) using unsigned LEB128 / variable-byte encoding. */
dd_status df_append_varint(df_array* out, uint32_t v);

/* Reads one varint starting at *pos in bytes, advancing *pos past it. */
uint32_t df_read_varint(dd_view_u8 bytes, size_t* pos);

/* A compressed posting list: the sorted, de-duplicated set of item ids that contain a
   given term, stored as delta-encoded varints. Building expects ids in increasing order. */
typedef struct df_posting_list
{
	df_array bytes; /* uint8_t */
	uint32_t last;
	uint32_t count;
	bool has_last;
} df_posting_list;

typedef void df_posting_fn(void* ctx, uint32_t id);

void df_posting_list_init(df_posting_list* self);
void df_posting_list_free(df_posting_list* self);
void df_posting_list_clear(df_posting_list* self);

/* Appends the next id. Ids must be strictly increasing; duplicates/out-of-order are ignored. */
dd_status df_posting_list_add(df_posting_list* self, uint32_t id);

static inline uint32_t df_posting_list_count(const df_posting_list* self)
{
	return self->count;
}

static inline bool df_posting_list_empty(const df_posting_list* self)
{
	return self->count == 0;
}

static inline size_t df_posting_list_byte_size(const df_posting_list* self)
{
	return self->bytes.count;
}

static inline dd_view_u8 df_posting_list_bytes(const df_posting_list* self)
{
	return df_array_bytes(&self->bytes);
}

/* Materialises the ids into out (df_array of uint32_t, cleared first). */
dd_status df_posting_list_to_array(const df_posting_list* self, df_array* out);

/* Invokes fn(ctx, id) for each posting in ascending order without materialising an array. */
void df_posting_list_for_each(const df_posting_list* self, df_posting_fn* fn, void* ctx);

/* Builds self from sorted_ids. */
dd_status df_posting_list_from_sorted(df_posting_list* self, dd_view_u32 sorted_ids);

/* Boolean composition over sorted id views into out (df_array of uint32_t, cleared first). */
dd_status df_postings_intersect(dd_view_u32 a, dd_view_u32 b, df_array* out);
dd_status df_postings_union(dd_view_u32 a, dd_view_u32 b, df_array* out);
dd_status df_postings_difference(dd_view_u32 a, dd_view_u32 b, df_array* out);

/* Minimal in-memory inverted index: term -> compressed posting list. */
typedef struct df_inverted_term
{
	dd_string term; /* interned */
	df_posting_list postings;
} df_inverted_term;

typedef struct df_inverted_index
{
	df_array terms; /* df_inverted_term */
	df_hash by_key; /* nocase hash -> index in terms */
	uint32_t doc_count;
} df_inverted_index;

void df_inverted_index_init(df_inverted_index* self);
void df_inverted_index_free(df_inverted_index* self);
dd_status df_inverted_index_add_document(df_inverted_index* self, uint32_t id, dd_view_string terms);

static inline size_t df_inverted_index_term_count(const df_inverted_index* self)
{
	return self->terms.count;
}

/* Materialises sorted item ids containing term into out (df_array of uint32_t, cleared first). */
dd_status df_inverted_index_find(const df_inverted_index* self, dd_string term, df_array* out);
size_t df_inverted_index_byte_size(const df_inverted_index* self);

typedef void df_trigram_fn(void* ctx, uint64_t key);

/* Invokes fn(ctx, key) for each case-folded trigram (3 code points, 21 bits each) of text. */
void df_for_each_trigram(dd_string text, df_trigram_fn* fn, void* ctx);

/* Substring-search accelerator: maps each case-folded trigram to the posting list of item ids. */
typedef struct df_trigram_entry
{
	uint64_t gram;
	uint32_t offset;
	uint32_t count;
} df_trigram_entry;

typedef struct df_trigram_pending
{
	uint64_t gram;
	uint32_t id;
} df_trigram_pending;

typedef struct df_trigram_index
{
	df_array pending;  /* df_trigram_pending */
	df_array grams;    /* df_trigram_entry */
	df_array postings; /* uint8_t */
	uint32_t doc_count;
} df_trigram_index;

void df_trigram_index_init(df_trigram_index* self);
void df_trigram_index_free(df_trigram_index* self);

/* Indexes document id (ids must be added in ascending order). */
dd_status df_trigram_index_add(df_trigram_index* self, uint32_t id, dd_string text);
size_t df_trigram_index_byte_size(const df_trigram_index* self);

/* Collapses pending entries into the frozen queryable form. Call once after the last add. */
dd_status df_trigram_index_freeze(df_trigram_index* self);

/* Writes candidate ids that may contain query into out_ids (df_array of uint32_t, cleared first),
   and sets *out_has_candidates to true. Sets *out_has_candidates to false when not frozen or when
   query is shorter than a trigram and a full scan is required. */
dd_status df_trigram_index_candidates(const df_trigram_index* self, dd_string query, bool* out_has_candidates,
                                      df_array* out_ids);

#ifdef __cplusplus
}
#endif

#endif
