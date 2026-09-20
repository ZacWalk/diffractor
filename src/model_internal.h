// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Internal declarations shared between model.c and model_selection.c.

#ifndef DF_MODEL_INTERNAL_H
#define DF_MODEL_INTERNAL_H

#include "model.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Video preview thumbnail dimensions. */
static const ld_size DF_VIDEO_PREVIEW_SIZE = {256, 256};

/* Whether hardware video decoding may be used for the current settings and crash guards. */
bool df_av_can_use_hw(void);

/* Collects up to DF_HISTORY_AROUND_MAX non-folder file paths surrounding the current selection
   (items after the selection nearest-first, then items before it). Used when recording or
   stepping history so Back/Forward can land nearby if the selected items are gone. */
void df_view_state_selection_surroundings(const df_view_state* self, dd_string out[DF_HISTORY_AROUND_MAX],
                                          size_t* out_count);

/* Completes a pending Back/Forward landing once the search finishes: if nothing from the entry's
   selection survived, selects the first surviving path from history_landing.around. */
void df_view_state_land_after_history(df_view_state* self, const df_search* search);

/* Resolves the next and previous sibling folders for the current folder scope on DF_QUEUE_SCAN_FOLDER. */
void df_view_state_refresh_sibling_folders(df_view_state* self);

/* Replaces self->bulk_change, retaining the new block and releasing the old one. */
void df_view_state_keep_bulk_change(df_view_state* self, const struct df_bulk_change* change);

/* Converts an item's selection state in the listing and updates its ui_state byte. */
void df_view_state_set_item_selected(df_item* item, bool selected);

/* Releases the detached file handles when the last guard ends (UI thread). */
void df_view_state_release_detached_file_handles(df_view_state* self, bool reopen_display);

#ifdef __cplusplus
}
#endif

#endif
