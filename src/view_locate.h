// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Location assignment task view. Provides a map-based interface for setting
// GPS coordinates on selected items, with place search and reverse geocoding, plus
// "Places from nearby photos" review grouping unplaced items near dated geotagged photos.

#ifndef DF_VIEW_LOCATE_H
#define DF_VIEW_LOCATE_H

#include "df_base.h"
#include "model_index_summary.h"
#include "model_location.h"
#include "model_locations.h"
#include "ui_view.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_bulk_change;
struct df_item;

typedef struct df_location_suggestion_view
{
	const df_location_suggestion* p;
	size_t len;
} df_location_suggestion_view;

/* View operations table registered in app.c for DF_VIEW_TYPE_LOCATE. */
extern const df_view_ops df_view_locate_ops;

/* Whether Locate offers item (metadata editable, and not hidden by locate_only_without_location).
   Reads item and settings. UI thread. */
bool df_locate_offers(const struct df_item* item);

/* Builds the bulk change placing each group's items at that group's photo coordinate, with
   Undo removing the coordinate. Caller releases returned block with df_bulk_change_release.
   Any thread. */
const struct df_bulk_change* df_nearby_places_change(df_location_suggestion_view groups);

/* Starts Add location for ticked nearby groups or the selected items offered by the strip.
   A true result is not confirmation that the asynchronous write succeeded. UI thread. */
bool df_locate_view_run(void);

/* Steps only after every target was written and the selection is still current. UI thread. */
void df_locate_view_run_and_next(bool forward);

/* Whether Add location can run right now. UI thread. */
bool df_locate_view_can_run(void);

/* Whether Add location and step can run right now (false during nearby review). UI thread. */
bool df_locate_view_can_run_and_step(void);

/* Opens the Places from nearby photos review for the current selection. UI thread. */
void df_locate_view_review_nearby(void);

/* Opens the review on the last Locate bulk change with Undo ready (from Recent changes). UI thread. */
void df_locate_view_review_nearby_undo(void);

/* Closes the nearby review and returns to placing the selection. UI thread. */
void df_locate_view_close_nearby_review(void);

/* Whether the nearby review is currently open. UI thread. */
bool df_locate_view_reviews_nearby(void);

/* Whether Undo is available for the nearby review's bulk change. UI thread. */
bool df_locate_view_can_undo_nearby(void);

/* Undoes the nearby review's bulk change and re-evaluates groups. UI thread. */
void df_locate_view_undo_nearby(void);

/* Sets the map location and resolved place explicitly from loc. UI thread. */
void df_locate_view_update_location(const df_location* loc);

/* Returns the currently selected location state. Valid for process lifetime. UI thread. */
const df_selected_location* df_locate_view_location(void);

/* Resets Locate view module state (for tests). UI thread. */
void df_locate_view_reset(void);
void df_locate_view_start_place_search_for_tests(dd_string query);
size_t df_locate_view_completion_count_for_tests(void);
/* Whether the nearby review still searches, showing Searching. */
bool df_locate_view_finds_nearby_for_tests(void);
size_t df_locate_view_tick_all_for_tests(void);
/* Gives the map's canvas a size, tells the view it was resized, and returns the size the map then draws at. */
ld_size df_locate_view_map_size_for_tests(ld_size canvas);

#ifdef __cplusplus
}
#endif

#endif
