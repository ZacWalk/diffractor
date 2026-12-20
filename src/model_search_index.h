// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The search index - an immutable snapshot of the collection laid out to answer a search a set
// at a time - and its evaluation. Items are numbered in path order, the distinct values free-text and tag
// terms read are mapped to the items holding them, rating and label terms are answered once per value,
// date terms once per day and folder terms once per folder, and a search's terms become sets combined through
// the same steps the matcher applies to one item, so an answer from here is the answer a scan of every item
// gives. index_state builds and publishes it and scans the folders that changed since it was read.

#ifndef DF_MODEL_SEARCH_INDEX_H
#define DF_MODEL_SEARCH_INDEX_H

#include "df_base.h"
#include "model_items.h"
#include "model_postings.h"
#include "model_search.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_location_cache;
struct df_faces_overview;

enum
{
	DF_SEARCH_INDEX_FORMAT_SIG_CAP = 256
};

/* ---- Document bitset ----------------------------------------------------------------------------------------- */

/* A set of search index documents, one bit per document. Single-owner unless copied. */
typedef struct df_doc_set
{
	df_array words; /* uint64_t */
	uint32_t size;
} df_doc_set;

/* Initializes an empty doc_set (allocates nothing). Writes self. */
void df_doc_set_init(df_doc_set* self);

/* Allocates words for size documents, all zeroed unless fill is true. Writes self. */
dd_status df_doc_set_create(df_doc_set* self, uint32_t size, bool fill);

/* Frees self's words and resets it to empty. Writes self. */
void df_doc_set_free(df_doc_set* self);

/* Makes dst a copy of src (dst must be initialized). Returns DD_NO_MEMORY on failure, leaving dst unchanged. */
dd_status df_doc_set_copy(df_doc_set* dst, const df_doc_set* src);

static inline uint32_t df_doc_set_size(const df_doc_set* self)
{
	return self->size;
}

static inline void df_doc_set_set(df_doc_set* self, uint32_t doc)
{
	uint64_t* w = (uint64_t*)self->words.p;
	w[doc >> 6] |= UINT64_C(1) << (doc & 63u);
}

static inline void df_doc_set_reset(df_doc_set* self, uint32_t doc)
{
	uint64_t* w = (uint64_t*)self->words.p;
	w[doc >> 6] &= ~(UINT64_C(1) << (doc & 63u));
}

static inline bool df_doc_set_test(const df_doc_set* self, uint32_t doc)
{
	const uint64_t* w = (const uint64_t*)self->words.p;
	return ((w[doc >> 6] >> (doc & 63u)) & 1u) != 0;
}

/* Sets [first, first + count) in self. Writes self. */
void df_doc_set_set_range(df_doc_set* self, uint32_t first, uint32_t count);

/* Resets [first, first + count) in self. Writes self. */
void df_doc_set_reset_range(df_doc_set* self, uint32_t first, uint32_t count);

/* Intersects self with other in place (self->size must equal other->size). Reads other, writes self. */
void df_doc_set_intersect(df_doc_set* self, const df_doc_set* other);

/* Unites self with other in place (self->size must equal other->size). Reads other, writes self. */
void df_doc_set_unite(df_doc_set* self, const df_doc_set* other);

/* Inverts all bits in [0, size). Writes self. */
void df_doc_set_invert(df_doc_set* self);

/* Whether any bit is set. Reads self. */
bool df_doc_set_any(const df_doc_set* self);

/* Population count of set bits. Reads self. */
uint64_t df_doc_set_count(const df_doc_set* self);

/* The documents in both self and other, counted without building the intersection. Reads self and other. */
uint64_t df_doc_set_count_and(const df_doc_set* self, const df_doc_set* other);

typedef void df_doc_set_fn(void* ctx, uint32_t doc);

/* Invokes fn(ctx, doc) for each set bit in ascending order, up to limit calls (UINT32_MAX for all). Reads self. */
void df_doc_set_for_each(const df_doc_set* self, df_doc_set_fn* fn, void* ctx, uint32_t limit);

/* Capacity in bytes held by self's word buffer. Reads self. */
size_t df_doc_set_byte_size(const df_doc_set* self);

/* ---- Value-to-document postings ------------------------------------------------------------------------------ */

/* Each value's documents, ascending, held contiguously. */
typedef struct df_value_docs
{
	df_array offsets; /* uint32_t: value_count + 1 */
	df_array docs;    /* uint32_t */
} df_value_docs;

void df_value_docs_init(df_value_docs* self);
void df_value_docs_free(df_value_docs* self);

/* View over value's sorted document ids. Valid while self is alive. */
dd_view_u32 df_value_docs_docs(const df_value_docs* self, uint32_t value);

/* Sets all documents for value in set. Reads self, writes set. */
void df_value_docs_add_to(const df_value_docs* self, df_doc_set* set, uint32_t value);

/* Allocated byte size of self's arrays. Reads self. */
size_t df_value_docs_byte_size(const df_value_docs* self);

typedef struct df_value_doc_pair
{
	uint32_t value;
	uint32_t doc;
} df_value_doc_pair;

/* Collects (value, document) pairs in document order and lays them out as df_value_docs, each value's
   documents ascending and each document once. */
typedef struct df_value_docs_builder
{
	df_array pairs; /* df_value_doc_pair */
} df_value_docs_builder;

void df_value_docs_builder_init(df_value_docs_builder* self);
void df_value_docs_builder_free(df_value_docs_builder* self);
dd_status df_value_docs_builder_add(df_value_docs_builder* self, uint32_t value, uint32_t doc);
dd_status df_value_docs_builder_freeze(df_value_docs_builder* self, uint32_t value_count, df_value_docs* out);

/* ---- Collision-safe folded-key map --------------------------------------------------------------------------- */

typedef struct df_search_key_entry
{
	dd_view_u8 key; /* bytes in key_arena */
	uint32_t id;
	uint32_t next; /* index in entries, or UINT32_MAX */
} df_search_key_entry;

typedef struct df_search_key_map
{
	df_hash buckets;  /* df_hash_bytes(key) -> head index in entries */
	df_array entries; /* df_search_key_entry */
} df_search_key_map;

/* ---- Search index snapshot ----------------------------------------------------------------------------------- */

typedef struct df_search_index_folder_item
{
	dd_string path;              /* interned */
	const df_index_folder* node; /* retained by caller */
} df_search_index_folder_item;

typedef struct df_search_index_folder_list
{
	const df_search_index_folder_item* p;
	size_t len;
} df_search_index_folder_list;

typedef struct df_search_index_folder_entry
{
	dd_string path;              /* interned */
	const df_index_folder* node; /* retained by the snapshot */
	uint64_t revision;
	uint32_t first_doc;
	uint32_t doc_count;
} df_search_index_folder_entry;

typedef struct df_search_index_folder_entry_view
{
	const df_search_index_folder_entry* p;
	size_t len;
} df_search_index_folder_entry_view;

typedef struct df_search_index_property_groups
{
	df_value_docs docs;
	df_array representatives; /* uint32_t */
} df_search_index_property_groups;

/* Immutable snapshot of the collection. Built on DF_QUEUE_INDEX_SEARCH_SINGLE with no index lock held,
   published and retained under summary_rw, then evaluated without it. */
typedef struct df_search_index
{
	df_shared shared; /* kind DF_SHARED_SEARCH_INDEX */

	df_array folders;       /* df_search_index_folder_entry */
	df_hash folder_by_node; /* (uintptr_t)node -> folder index */
	df_hash folder_by_path; /* df_hash_string_nocase(path) -> folder index */
	df_array files;         /* const df_index_file* into retained folder blocks */
	df_array doc_folder;    /* uint32_t */
	df_doc_set listed_docs;

	dd_arena key_arena;

	df_array text_values; /* dd_string (interned) */
	df_value_docs text_docs;
	df_trigram_index text_trigrams;

	df_search_key_map formatted_ids;
	df_value_docs formatted_docs;
	char format_signature[DF_SEARCH_INDEX_FORMAT_SIG_CAP];
	size_t format_signature_len;

	df_search_key_map split_ids;
	df_value_docs split_docs;

	df_array person_names; /* dd_string in key_arena */
	df_value_docs person_docs;

	df_search_key_map tag_ids;
	df_value_docs tag_docs;

	df_search_index_property_groups ratings;
	df_search_index_property_groups labels;

	df_array date_keys;   /* uint32_t, 3 per document (original, created, modified) */
	df_array date_values; /* int64_t wall-clock instant */
	uint32_t date_day;

	uint64_t generation;
	uint64_t location_version;
	size_t bytes;
} df_search_index;

typedef bool df_search_index_abandon_fn(void* ctx);

/* Retains/releases an immutable search_index snapshot. Any thread. */
const df_search_index* df_search_index_retain(const df_search_index* index);
void df_search_index_release(const df_search_index* index);

/* Reads every collection folder in folders and builds an immutable snapshot in *out (refs 1).
   If abandon(abandon_ctx) returns true, stops early and sets *out = NULL with DD_OK.
   Runs on DF_QUEUE_INDEX_SEARCH_SINGLE with no index lock held. */
dd_status df_search_index_build(df_search_index_folder_list folders, struct df_location_cache* locations,
                                uint64_t generation, df_search_index_abandon_fn* abandon, void* abandon_ctx,
                                const df_search_index** out);

/* Writes the current locale/format/timezone signature into out and returns a view of it. Any thread. */
dd_string df_search_index_current_format_signature(dd_slice_u8 out);

static inline uint32_t df_search_index_doc_count(const df_search_index* self)
{
	return (uint32_t)self->files.count;
}

static inline uint64_t df_search_index_generation(const df_search_index* self)
{
	return self->generation;
}

static inline uint64_t df_search_index_location_version(const df_search_index* self)
{
	return self->location_version;
}

static inline size_t df_search_index_byte_size(const df_search_index* self)
{
	return self->bytes;
}

static inline dd_string df_search_index_format_signature(const df_search_index* self)
{
	return dd_string_make((const uint8_t*)self->format_signature, self->format_signature_len);
}

static inline df_search_index_folder_entry_view df_search_index_folders(const df_search_index* self)
{
	df_search_index_folder_entry_view v = {(const df_search_index_folder_entry*)self->folders.p, self->folders.count};
	return v;
}

static inline const df_doc_set* df_search_index_listed_docs(const df_search_index* self)
{
	return &self->listed_docs;
}

static inline uint32_t df_search_index_date_day(const df_search_index* self)
{
	return self->date_day;
}

bool df_search_index_folder_of(const df_search_index* self, const df_index_folder* node, uint32_t* out_folder);
bool df_search_index_find_folder(const df_search_index* self, dd_string path, uint32_t* out_folder);
bool df_search_index_find_doc(const df_search_index* self, uint32_t folder, dd_string name, uint32_t* out_doc);

static inline uint32_t df_search_index_doc_folder(const df_search_index* self, uint32_t doc)
{
	return ((const uint32_t*)self->doc_folder.p)[doc];
}

static inline const df_index_file* df_search_index_file(const df_search_index* self, uint32_t doc)
{
	return ((const df_index_file* const*)self->files.p)[doc];
}

static inline const df_item_metadata* df_search_index_metadata(const df_search_index* self, uint32_t doc)
{
	const df_index_file* f = df_search_index_file(self, doc);
	return f->has_metadata ? &f->metadata : NULL;
}

/* Writes doc's full path into out and returns a view of it. Reads self. */
dd_string df_search_index_path(const df_search_index* self, uint32_t doc, dd_slice_u8 out);

/* Whether term is answered from the snapshot's value tables rather than per-document matching. Reads self and term. */
bool df_search_index_is_indexed_term(const df_search_index* self, const df_search_term* term, bool formats_current,
                                     bool dates_current);

/* Evaluates one term into *out_docs (initialized by caller; created/filled by this call). Any thread. */
dd_status df_search_index_evaluate_term(const df_search_index* self, df_search_matcher* matcher,
                                        const df_search_term* term, const df_doc_set* within, bool formats_current,
                                        bool dates_current, const df_cancel* cancel, uint32_t cancel_gen,
                                        df_doc_set* out_docs);

/* ---- Search index view --------------------------------------------------------------------------------------- */

/* Which of a snapshot's folders still hold exactly what it read, against one listing of the index. */
typedef struct df_search_index_view
{
	df_array clean; /* uint8_t */
	df_doc_set clean_docs;
	uint64_t clean_doc_count;
	uint64_t collection_doc_count;
	df_array unclean_folders; /* uint32_t: positions in folders */
	df_array live_nodes;      /* const df_index_folder*: retained per index folder */
} df_search_index_view;

dd_status df_search_index_view_init(df_search_index_view* self, const df_search_index* index,
                                    df_search_index_folder_list folders);
void df_search_index_view_free(df_search_index_view* self);

bool df_search_index_view_is_clean(const df_search_index_view* self, const df_search_index* index,
                                   const df_index_folder* node);

static inline bool df_search_index_view_is_clean_entry(const df_search_index_view* self, uint32_t folder)
{
	return ((const uint8_t*)self->clean.p)[folder] != 0;
}

static inline dd_view_u32 df_search_index_view_unclean_folders(const df_search_index_view* self)
{
	dd_view_u32 v = {(const uint32_t*)self->unclean_folders.p, self->unclean_folders.count};
	return v;
}

static inline const df_doc_set* df_search_index_view_clean_docs(const df_search_index_view* self)
{
	return &self->clean_docs;
}

static inline uint64_t df_search_index_view_clean_doc_count(const df_search_index_view* self)
{
	return self->clean_doc_count;
}

static inline uint64_t df_search_index_view_collection_doc_count(const df_search_index_view* self)
{
	return self->collection_doc_count;
}

static inline uint64_t df_search_index_view_stale_doc_count(const df_search_index_view* self,
                                                            const df_search_index* index)
{
	return (uint64_t)df_search_index_doc_count(index) - self->clean_doc_count +
	       (self->collection_doc_count - self->clean_doc_count);
}

static inline bool df_search_index_view_is_useful(const df_search_index_view* self)
{
	return self->clean_doc_count * 2 >= self->collection_doc_count;
}

/* ---- Search index evaluator ---------------------------------------------------------------------------------- */

typedef struct df_search_index_cached_leaf
{
	df_search_term term;
	df_search_presence_mask required_presence;
	bool can_match_folder;
	df_doc_set docs;
} df_search_index_cached_leaf;

typedef struct df_search_index_cached_eligible
{
	df_search_presence_mask required_presence;
	bool can_match_folder;
	df_doc_set docs;
} df_search_index_cached_eligible;

/* Answers searches against one snapshot and one view of it, caching repeated terms and presence filters. */
typedef struct df_search_index_evaluator
{
	const df_search_index* index; /* retained */
	df_search_index_view view;
	bool formats_current;
	bool dates_current;
	df_doc_set base;
	df_array leaves;                             /* df_search_index_cached_leaf */
	const struct df_faces_overview* leaf_people; /* retained */
	df_array eligible;                           /* df_search_index_cached_eligible */
} df_search_index_evaluator;

dd_status df_search_index_evaluator_init(df_search_index_evaluator* self, const df_search_index* index,
                                         df_search_index_folder_list folders);
void df_search_index_evaluator_free(df_search_index_evaluator* self);

static inline const df_search_index* df_search_index_evaluator_index(const df_search_index_evaluator* self)
{
	return self->index;
}

static inline const df_search_index_view* df_search_index_evaluator_view(const df_search_index_evaluator* self)
{
	return &self->view;
}

static inline bool df_search_index_evaluator_is_useful(const df_search_index_evaluator* self)
{
	return df_search_index_view_is_useful(&self->view);
}

/* Evaluates matcher's search against the snapshot into *out_docs (initialized by caller). Single-threaded per
   evaluator instance. */
dd_status df_search_index_evaluator_evaluate(df_search_index_evaluator* self, df_search_matcher* matcher,
                                             const df_cancel* cancel, uint32_t cancel_gen, df_doc_set* out_docs);

#ifdef __cplusplus
}
#endif

#endif
