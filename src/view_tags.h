// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tagging workflow view. Adds and removes tags across the visibly selected set
// using the same selector, preview, run and results steps as the other task views, completing each tag typed from
// the tags the collection holds.

#ifndef DF_VIEW_TAGS_H
#define DF_VIEW_TAGS_H

#include "model_tags.h"
#include "ui_view.h"
#include "view_list.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_view_state;

extern const df_view_ops df_view_tags_ops;

/* One entry of the tag action field: the tag (interned) and whether it is being added (true) or removed. */
typedef struct df_tag_action
{
	dd_string tag; /* interned */
	bool positive;
} df_tag_action;

typedef struct df_tag_action_view
{
	const df_tag_action* p;
	size_t len;
} df_tag_action_view;

/* Parses text into df_tag_action records appended to out_actions (initialized df_array of df_tag_action).
   Keeps the last modifier seen for a tag and matches tags case-insensitively. Any thread. */
dd_status df_parse_tag_actions(dd_string text, df_array* out_actions);

/* Serializes actions into out, quoting any tag that contains white space or delimiter characters.
   Returns a view of out. Any thread. */
dd_string df_serialize_tag_actions(df_tag_action_view actions, dd_slice_u8 out);

/* The tags known to the collection, and how many items hold each, as completion ranks them. */
typedef struct df_tag_vocab_entry
{
	dd_string tag; /* interned */
	uint64_t count;
} df_tag_vocab_entry;

typedef struct df_tag_vocab_view
{
	const df_tag_vocab_entry* p;
	size_t len;
} df_tag_vocab_view;

/* Fills out_vocab (initialized df_array of df_tag_vocab_entry) with the collection's tags, then favourite and recent
   ones, leaving out leave_out (e.g. a tag being renamed). UI thread. */
dd_status df_collection_tag_vocabulary(const struct df_view_state* state, dd_string leave_out, df_array* out_vocab);

/* Appends up to 20 completing tags (dd_string, interned) to out_offers (initialized df_array of dd_string).
   Any thread. */
dd_status df_tags_completing(dd_string typed, df_tag_vocab_view known, df_array* out_offers);

/* Completes the tag being typed at caret in text, writing the replacement start byte offset to *out_start and
   appending quoted completion strings (dd_string, interned) to out_offers. Any thread. */
dd_status df_complete_tag_at(dd_string text, size_t caret, df_tag_vocab_view known, size_t* out_start,
                             df_array* out_offers);

/* Whether Tags has a valid selection and at least one add/remove action ready to run. UI thread. */
bool df_tags_can_run(void);

/* Runs the tag add/remove operation across the selected items. UI thread. */
void df_tags_run(struct df_view_state* s);

bool df_tags_showing_results(void);

/* Resets module state (for tests). UI thread. */
void df_tags_reset(void);

#ifdef __cplusplus
}
#endif

#endif
