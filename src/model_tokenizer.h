// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Search query tokenizer. Parses search input text into structured parts
// with modifiers, scopes, and terms for the search engine.

#ifndef DF_MODEL_TOKENIZER_H
#define DF_MODEL_TOKENIZER_H

#include "df_base.h"
#include "model_search.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct df_search_part
{
	df_search_term_modifier modifier;
	bool literal;
	bool confirmed_person;
	/* the user wrote a comma before this part, which binds it to the preceding term */
	bool after_comma;
	dd_string scope;
	dd_string term;
} df_search_part;

static inline bool df_search_part_is_empty(const df_search_part* const p)
{
	return p->scope.len == 0 && p->term.len == 0;
}

static inline void df_search_part_clear(df_search_part* const p)
{
	memset(p, 0, sizeof *p);
	p->modifier.positive = true;
	p->modifier.logical_op = DF_SEARCH_BOOL_NONE;
}

static inline bool df_tokenizer_is_delimiter_char(const uint8_t c)
{
	return c == '#' || c == ':' || c == ',' || c == ';' || c == '|' || c == '(' || c == ')';
}

typedef struct df_search_part_slice
{
	df_search_part* p;
	size_t len;
} df_search_part_slice;

/* Parses text into df_search_part records appended to out_parts (an initialized df_array of df_search_part).
   scope and term are dd_string views into text, except when a quoted token contains doubled-quote escapes, which are
   unescaped into scratch (may be null if unescaping is not needed). */
dd_status df_search_tokenize(dd_string text, df_array* out_parts, dd_arena* scratch);

/* Parses text into a caller-supplied slice of parts. *out_count receives the number of parts parsed;
   returns DD_TOO_SMALL if more than out_parts.len parts are present. */
dd_status df_search_tokenize_fixed(dd_string text, df_search_part_slice out_parts, size_t* out_count,
                                   dd_arena* scratch);

#ifdef __cplusplus
}
#endif

#endif
