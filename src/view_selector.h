// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Compact horizontal item selector used by edit and locate workflows, shown in DF_SLOT_STRIP,
// picked from by the pointer or, once Tab has brought the keyboard to it, by the arrows and Enter;
// its scroll bar maps the items and marks the selection.

#ifndef DF_VIEW_SELECTOR_H
#define DF_VIEW_SELECTOR_H

#include "df_base.h"
#include "files.h"
#include "libdesktop/ui/def.h"
#include "model_items.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef bool df_selector_filter_fn(void* ctx, const df_item* item);

/* Returns the selector strip's ui_view block (shown in DF_SLOT_STRIP) and its callback. UI thread. */
ui_view* df_view_selector_view(void);
uint32_t df_view_selector_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* Sets the optional item filter for the strip. UI thread. */
void df_view_selector_set_filter(df_selector_filter_fn* fn, void* ctx);

/* Activates / deactivates the strip for DF_SLOT_STRIP. UI thread. */
void df_view_selector_activate(ld_size extent);
void df_view_selector_deactivate(void);

/* Rebuilds strip items from the current listing. UI thread. */
void df_view_selector_refresh(void);
void df_view_selector_items_changed(bool path_changed);
void df_view_selector_display_changed(void);

/* Enables or disables interaction (disabled while a task run is active). UI thread. */
void df_view_selector_enable(bool enabled);
bool df_view_selector_is_enabled(void);
bool df_view_selector_has_items(void);

/* Scrolls the strip to reveal item_key. UI thread. */
void df_view_selector_make_visible(uint64_t item_key);

/* Selection anchor and range helpers for Shift-click selection. UI thread. */
void df_view_selector_reset_selection_anchor(void);
void df_view_selector_set_selection_anchor(uint64_t item_key);
dd_status df_view_selector_selection_range(uint64_t item_key, df_item_set* out);

/* Computes destination rectangle for a thumbnail inside image_bounds with orientation. Pure. */
ld_rect df_view_selector_thumbnail_destination(ld_size texture_dimensions, ld_rect image_bounds,
                                               dd_orientation orientation, bool show_rotated);

typedef struct df_selector_rebuild_stats
{
	size_t lookup_entries;
	size_t probes;
	size_t reused;
	size_t preserved_markers;
} df_selector_rebuild_stats;

typedef struct df_selector_resource_stats
{
	size_t before;
	size_t after_retire;
	size_t after_stale_publish;
	size_t after_reentry_publish;
} df_selector_resource_stats;

df_selector_rebuild_stats df_view_selector_test_rebuild_reuse(size_t retained_count);
df_selector_resource_stats df_view_selector_test_resource_retirement(size_t item_count, ld_size extent,
                                                                     int32_t item_width, int32_t scroll_x);

struct df_view_state;
void df_view_selector_set_model_for_tests(struct df_view_state* vs);
size_t df_view_selector_scrollbar_mark_count_for_test(void);
bool df_view_selector_can_scroll_for_tests(void);
ld_rect df_view_selector_scrollbar_bounds_for_tests(void);
ld_rect df_view_selector_scrollbar_thumb_bounds_for_tests(void);
void df_view_selector_scrollbar_to_for_tests(int32_t x);
size_t df_view_selector_scrollbar_marks_for_tests(ld_rect* out_marks, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
