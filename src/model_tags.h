// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tag management utilities. Provides df_tag_set for managing keyword
// collections with add/remove operations and string formatting, and df_same_tag, whether two spellings name one tag.

#ifndef DF_MODEL_TAGS_H
#define DF_MODEL_TAGS_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct df_tag_set
{
	df_array tags; /* elements are dd_string (interned) */
} df_tag_set;

/* Initializes an empty tag set. Writes self. */
void df_tag_set_init(df_tag_set* self);

/* Frees the tag set's array. Writes self. */
void df_tag_set_free(df_tag_set* self);

/* Clears all tags while keeping capacity. Writes self. */
void df_tag_set_clear(df_tag_set* self);

/* Replaces dst's contents with a copy of src's tags. Writes dst, reads src. */
dd_status df_tag_set_copy(df_tag_set* dst, const df_tag_set* src);

/* Parses a separator-delimited tag string (quote-aware) and appends the tags, sorted. Writes self. */
dd_status df_tag_set_parse(df_tag_set* self, dd_string tags);

/* Appends tags from a view of strings and sorts. Writes self. */
dd_status df_tag_set_append(df_tag_set* self, dd_view_string tags);

/* Appends one tag (interned) without sorting or deduplicating. Writes self. */
dd_status df_tag_set_add_one(df_tag_set* self, dd_string tag);

/* Sorts tags case-insensitively and removes case-insensitive duplicates. Writes self. */
dd_status df_tag_set_make_unique(df_tag_set* self);

/* Adds all tags from other and makes unique. Writes self, reads other. */
dd_status df_tag_set_add(df_tag_set* self, const df_tag_set* other);

/* Removes any tag present in other (case-insensitive). Writes self, reads other. */
dd_status df_tag_set_remove(df_tag_set* self, const df_tag_set* other);

/* Whether a and b have the exact same tags in order. Reads a and b. */
bool df_tag_set_equal(const df_tag_set* a, const df_tag_set* b);

static inline size_t df_tag_set_size(const df_tag_set* self)
{
	return self->tags.count;
}

static inline bool df_tag_set_is_empty(const df_tag_set* self)
{
	return self->tags.count == 0;
}

static inline dd_string df_tag_set_at(const df_tag_set* self, size_t i)
{
	return *(const dd_string*)df_array_at(&self->tags, i);
}

/* Joins tags into out with join separator and optional quoting, returning a view of out. */
dd_string df_tag_set_to_string(const df_tag_set* self, dd_string join, bool quote, dd_slice_u8 out);

/* Whether two spellings name one tag: whatever their case or Unicode form, as a search for one finds the other. */
bool df_same_tag(dd_string a, dd_string b);

#ifdef __cplusplus
}
#endif

#endif
