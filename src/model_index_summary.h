// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The index summary and the vocabulary built from it: histograms, the location heat map
// and matrix, the items taken where and when that lend a place to those taken nearby in time, the
// collection as the Explore view reads it, distinct words and property values, collection folder
// totals, and the auto-complete answers the address box asks for.

#ifndef DF_MODEL_INDEX_SUMMARY_H
#define DF_MODEL_INDEX_SUMMARY_H

#include "df_base.h"
#include "libdesktop/text/wildcard.h"
#include "model_index.h"
#include "model_items.h"
#include "model_location.h"
#include "model_postings.h"
#include "model_property.h"
#include "util_text.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_index_state;
struct df_location_cache;

enum
{
	DF_AUTOCOMPLETE_MAX_PARTS = 16
};

/* ---- Location matrix ----------------------------------------------------------------------------------------- */

/* ---- Dated locations and nearby place suggestions ------------------------------------------------------------ */

void df_location_suggestion_init(df_location_suggestion* self);

/* ---- Index histograms (immutable df_shared block) ------------------------------------------------------------ */

typedef struct df_location_group_entry
{
	uint32_t id;
	df_location_group group;
} df_location_group_entry;

/* ---- Index metadata summary (immutable df_shared block) ------------------------------------------------------ */

typedef struct df_tag_companion_count
{
	dd_string tag; /* interned */
	int32_t count;
} df_tag_companion_count;

typedef struct df_tag_companion_map
{
	df_array entries; /* df_tag_companion_entry */
	df_hash by_key;   /* df_hash_string_nocase(tag) -> index */
} df_tag_companion_map;

typedef struct df_distinct_prop_strings
{
	df_array strings; /* dd_string (interned) */
	df_hash seen;     /* df_hash_string_nocase(s) -> 1 */
} df_distinct_prop_strings;

/* Shared immutable list of unique interned folder paths. */
typedef struct df_shared_folders
{
	df_shared shared; /* kind DF_SHARED_INDEX_FOLDER_LIST */
	df_array folders; /* dd_string (interned) */
	df_hash by_key;   /* df_hash_string_nocase(path) -> 1 */
} df_shared_folders;

df_shared_folders* df_shared_folders_make(void);
const df_shared_folders* df_shared_folders_retain(const df_shared_folders* f);
void df_shared_folders_release(const df_shared_folders* f);

/* ---- Auto-complete results and folder totals ----------------------------------------------------------------- */

/* ---- index_state summary and auto-complete operations -------------------------------------------------------- */

#ifdef __cplusplus
}
#endif

#endif
