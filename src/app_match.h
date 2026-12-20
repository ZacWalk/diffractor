// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Auto-complete matching logic for search. Implements folder, text, and fuzzy matching
// with highlight support for the search box dropdown suggestions, and builds ui_choice rows
// with formatted item counts.

#ifndef DF_APP_MATCH_H
#define DF_APP_MATCH_H

#include "app_icons.h"
#include "app_text.h"
#include "df_base.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/text/fuzzy.h"
#include "libdesktop/ui/event.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	/* Maximum highlight spans recorded per completion candidate. */
	DF_MATCH_MAX_SPANS = 32
};

/* Highlight spans in a matched completion string, ordered by byte offset. */
typedef struct df_match_highlights
{
	txt_fuzzy_span spans[DF_MATCH_MAX_SPANS];
	size_t count;
} df_match_highlights;

/* One completion candidate produced by search autocomplete. Strings are views into the caller's or interned storage. */
typedef struct df_match_candidate
{
	bool is_folder;
	bool has_count;
	bool drop_when_empty;
	bool raw_edit_text;
	dd_string folder;
	dd_string text;
	dd_string lead;
	dd_string label;
	dd_string person_name;
	df_match_highlights highlights;
	int32_t weight;
	df_icon icon;
	uint64_t count;
} df_match_candidate;

typedef struct df_match_candidate_view
{
	const df_match_candidate* p;
	size_t len;
} df_match_candidate_view;

/* Matches every non-empty query part against text: single-character parts match the start of text (or the character
   after the last path separator when is_path is true); multi-character parts match case-insensitively anywhere in
   text. Writes sorted byte spans to out_match (may be NULL). Reads queries and text. Any thread. */
bool df_find_auto_complete(dd_view_string queries, dd_string text, bool is_path, df_match_highlights* out_match);

/* Fuzzy-matches a prepared libdesktop query against label and description (e.g. file name and folder), returning true
   when every term matches. Writes score and optional highlight spans. Scratch is restored before returning. Any
   thread. */
bool df_find_fuzzy_auto_complete(const txt_fuzzy_query* query, dd_string label, dd_string description,
                                 uint8_t separator, dd_arena* scratch, int32_t* out_score,
                                 df_match_highlights* out_label_match, df_match_highlights* out_desc_match);

/* Copies lead into out, appending a trailing space when lead is non-empty and does not already end in whitespace.
   Returns a view of out (zero-terminated). Reads lead, writes out. Any thread. */
dd_string df_auto_complete_lead(dd_string lead, dd_slice_u8 out);

/* Builds the edit-box text for a completion candidate into out and returns a view of out (zero-terminated). Folder
   paths containing spaces are quoted unless raw_edit_text is true. Reads lead and text, writes out. Any thread. */
dd_string df_auto_complete_edit_text(dd_string lead, dd_string text, bool is_folder, bool raw_edit_text,
                                     dd_slice_u8 out);

/* Formats a candidate's item count into out (empty when !has_count or count == 0) and returns a view of out.
   Writes out. Any thread. */
dd_string df_format_match_count(uint64_t count, bool has_count, dd_slice_u8 out);

/* Returns the icon representing a search string without probing the file system. Reads text. Any thread. */
df_icon df_search_icon(dd_string text);

typedef struct df_highlight_slice
{
	draw_text_highlight* p;
	size_t len;
} df_highlight_slice;

/* Converts match into draw_text_highlight entries with offset added to each span's byte offset. Writes up to out.len
   entries into out and returns the number written. Reads match, writes out. Any thread. */
size_t df_make_highlights(const df_match_highlights* match, draw_color highlight_clr, size_t offset,
                          df_highlight_slice out);

/* Appends one ui_choice row for candidate to reply (UI_Q_COMPLETIONS), formatting text into text_buf and count into
   detail_buf. Reads candidate, writes reply, text_buf, detail_buf. UI thread. */
dd_status df_match_reply_choice(ui_reply* reply, const df_match_candidate* candidate, uint64_t item_id,
                                dd_slice_u8 text_buf, dd_slice_u8 detail_buf);

#ifdef __cplusplus
}
#endif

#endif
