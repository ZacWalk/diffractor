// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tags reviewing a tag renamed or removed across the collection, and the undo of the last bulk change, shown in
// place of the selection's review: docs/product.md#a-tag-everywhere and docs/product.md#undoing-a-bulk-change. It lists
// every item holding the tag with what the change leaves it, writes through df_view_state's bulk change so the result
// offers Undo, and completes a new name from the tags the collection holds.

#ifndef DF_VIEW_TAG_REVIEW_H
#define DF_VIEW_TAG_REVIEW_H

#include "files.h"
#include "view_list.h"
#include "view_tags.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_view_state;

/* Issue #157, for a field holding one tag: the known tags that complete what is typed, as df_tags_completing ranks
   them, from its first letter after any leading spaces and only with the caret at its end. Any thread. */
dd_status df_complete_tag_name(dd_string text, size_t caret, df_tag_vocab_view known, size_t* out_start,
                               df_array* out_offers);

/* What renaming a tag, or taking it off, does to one item: the edit written, the edit that puts the item back, and
   its tags after. */
typedef struct df_tag_review_edit
{
	df_metadata_edits written;
	df_metadata_edits undo;
	char after[DF_TAGS_TEXT_CAP];
} df_tag_review_edit;

void df_tag_review_edit_init(df_tag_review_edit* e);
void df_tag_review_edit_free(df_tag_review_edit* e);

/* Plans a tag rename/remove for item_tags. Returns true if the item is changed and populates *out (caller initializes
 *out with df_tag_review_edit_init and frees with df_tag_review_edit_free). Any thread. */
bool df_plan_tag_review(dd_string item_tags, dd_string tag, dd_string new_name, df_tag_review_edit* out);

/* Returns the tag review's ui_view and callback for delegation from view_tags. UI thread. */
ui_view* df_tag_review_view(void);
uint32_t df_tag_review_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* Whether tag review is currently open. UI thread. */
bool df_tag_review_is_open(void);

/* Opens on a tag renamed or removed across the collection. UI thread. */
void df_tag_review_tag(struct df_view_state* s, dd_string tag, bool rename);

/* Opens on the last bulk change, listing what Undo puts back. UI thread. */
void df_tag_review_undo(struct df_view_state* s);

/* Whether the rows show what Undo will put back, waiting for it to be pressed. UI thread. */
bool df_tag_review_reviews_undo(void);

bool df_tag_review_can_run(void);
void df_tag_review_run(struct df_view_state* s);
bool df_tag_review_can_undo(const struct df_view_state* s);
void df_tag_review_do_undo(struct df_view_state* s);

void df_tag_review_activate(struct df_view_state* s, ld_size extent);
void df_tag_review_deactivate(struct df_view_state* s);
void df_tag_review_refresh(struct df_view_state* s);
bool df_tag_review_reviewing(void);
bool df_tag_review_can_exit(void);
bool df_tag_review_confirm_exit(void);
void df_tag_review_exit(struct df_view_state* s);
void df_tag_review_cancel_operation(void);
dd_string df_tag_review_operation_name(void);
dd_string df_tag_review_title(void);
dd_string df_tag_review_status(void);
df_view_progress df_tag_review_progress(void);
struct df_view_list* df_tag_review_list(void);
const df_view_bars* df_tag_review_bars(struct df_view_state* s);

/* Resets module state (for tests). UI thread. */
void df_tag_review_reset(void);
size_t df_tag_review_row_count_for_test(void);

#ifdef __cplusplus
}
#endif

#endif
