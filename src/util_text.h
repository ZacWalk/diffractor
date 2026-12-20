// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Counting the words in names and text for the index's summaries of a collection, and decoding the
// character references XML text carries; util_text.c says which words count.

#ifndef DF_UTIL_TEXT_H
#define DF_UTIL_TEXT_H

#include "df_base.h"

typedef struct df_text_word_count
{
	dd_string word;
	int32_t count;
} df_text_word_count;

/* Case-insensitive word frequency table backed by df_hash + df_array + dd_arena. */
typedef struct df_text_word_counts
{
	df_hash index;    /* df_hash_string_nocase(word) -> 1-based or 0-based index into entries */
	df_array entries; /* df_text_word_count */
	dd_arena arena;   /* copies of distinct words */
} df_text_word_counts;

void df_text_word_counts_init(df_text_word_counts* c);
void df_text_word_counts_free(df_text_word_counts* c);
void df_text_word_counts_clear(df_text_word_counts* c);

/* Counts wanted words in text into counts. */
dd_status df_text_count_ranges(df_text_word_counts* counts, dd_string text);

/* XML text with its references decoded: the five named ones (&amp;, &lt;, &gt;, &quot;, &apos;) and numeric
   ones (&#...; and &#x...;). Anything else is left as written, and a reference naming no character is dropped.
   Written into out (truncated at a UTF-8 boundary if it does not fit, NUL-terminated). */
dd_string df_decode_xml_entities(dd_string text, dd_slice_u8 out);

/* Same as df_decode_xml_entities, allocating the decoded string in arena. */
dd_status df_decode_xml_entities_arena(dd_string text, dd_arena* arena, dd_string* out);

#endif
