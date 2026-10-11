// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Title/navigation bar and status bar views (app_toolbar.cpp). Owns their static ui_def
// definitions, blocks, callbacks, and sync from df_view_state and the active view's df_view_bars.

#ifndef DF_APP_TOOLBAR_H
#define DF_APP_TOOLBAR_H

#include "app_command_ids.h"
#include "df_base.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "model_items.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_view_state;
struct df_file_group_histogram;
struct df_item_set;

/* Control IDs in the title bar view. */
typedef enum df_title_control_id
{
	DF_TITLE_BAR = 1,
	DF_TITLE_SIDEBAR,
	DF_TITLE_NEW_VERSION,
	DF_TITLE_BACK,
	DF_TITLE_FORWARD,
	DF_TITLE_PARENT,
	DF_TITLE_REFRESH,
	DF_TITLE_VIEW_TITLE,
	DF_TITLE_ADDRESS,
	DF_TITLE_FAVORITE,
	DF_TITLE_PREV_FOLDER,
	DF_TITLE_NEXT_FOLDER,
	DF_TITLE_EXPLORE,
	DF_TITLE_FACES,
	DF_TITLE_MENU,
	DF_TITLE_RIGHT_ROW,
	DF_TITLE_TOP_REPEAT,
	DF_TITLE_TOP_BUTTON,
	DF_TITLE_MINIMISE,
	DF_TITLE_MAXIMISE,
	DF_TITLE_CLOSE_VIEW,
	DF_TITLE_CLOSE,
	DF_TITLE_BRAND,
	DF_TITLE_BRAND_ICON,
	DF_TITLE_BRAND_NAME
} df_title_control_id;

/* Control IDs in the status bar view. */
typedef enum df_status_control_id
{
	DF_STATUS_BAR = 1,
	DF_STATUS_OTHER_SCREEN,
	DF_STATUS_OPTIONS,
	DF_STATUS_TOOLS,
	DF_STATUS_PLAYBACK,
	DF_STATUS_RECENT_CHANGES,
	DF_STATUS_OPEN,
	DF_STATUS_EXPLORE_PLACES,
	DF_STATUS_EXPLORE_CALENDAR,
	DF_STATUS_ZOOM_OUT,
	DF_STATUS_ZOOM_IN,
	DF_STATUS_FACE_FILTER,
	DF_STATUS_FACE_SIZE,
	DF_STATUS_TEXT,
	DF_STATUS_PROGRESS,
	DF_STATUS_TOTALS,
	DF_STATUS_ITEM_SIZE,
	DF_STATUS_ITEM_FILTER,
	DF_STATUS_BOTTOM_REPEAT,
	DF_STATUS_BOTTOM_BUTTON,
	DF_STATUS_CANCEL,
	DF_STATUS_ITEM_PHOTOS,
	DF_STATUS_ITEM_VIDEOS,
	DF_STATUS_ITEM_AUDIO,
	DF_STATUS_ITEM_RECURSIVE,
	DF_STATUS_ITEM_GROUP,
	DF_STATUS_MORE,
	DF_STATUS_EDIT_PREVIEW
} df_status_control_id;

/* Returns the title bar's view block (shown in DF_SLOT_TITLE). UI thread. */
ui_view* df_toolbar_title_view(void);

/* Title bar view callback. UI thread. */
uint32_t df_toolbar_title_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* Returns the status bar's view block (shown in DF_SLOT_STATUS). UI thread. */
ui_view* df_toolbar_status_view(void);

/* Status bar view callback. UI thread. */
uint32_t df_toolbar_status_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* Syncs both bars' blocks from s and the active view's df_view_bars, then calls ui_update. UI thread. */
void df_toolbar_sync(struct df_view_state* s);

/* Syncs only what the active view says it is doing: the status bar's text and progress. UI thread. */
void df_toolbar_sync_status(struct df_view_state* s);

/* Lists what the address box completes to, once the answer has arrived. Background work lands in the title view's own
   callback, where that view cannot be asked for its completions: the list then waits for DF_POST_TOKEN_LIST_COMPLETIONS,
   posted to the client view. UI thread. */
void df_toolbar_list_completions(void);

/* Lists the completions that wait, if any do. The client view's answer to DF_POST_TOKEN_LIST_COMPLETIONS. UI thread. */
void df_toolbar_list_waiting_completions(void);

enum
{
	DF_POST_TOKEN_LIST_COMPLETIONS = 0x44464C43 /* "DFLC" */
};

/* Focuses the address box or the active filter box (items or faces). UI thread. */
void df_toolbar_focus_search(void);
void df_toolbar_focus_filter(void);

/* Reads or writes the address box text. UI thread. */
dd_string df_toolbar_address_text(void);
void df_toolbar_set_address_text(dd_string text);
struct df_view_bars;
void df_toolbar_layout_for_test(const struct df_view_bars* bars, bool processing, float width);
df_command df_toolbar_running_task_cancel_command_for_test(void);
uint32_t df_toolbar_layout_bottom_for_width(const struct df_view_bars* bars, int32_t width, uint32_t* out_cmds,
                                            size_t out_cap);

/* Formatting helpers for the status bar and group toolbar are declared in model_items.h. */

#ifdef __cplusplus
}
#endif

#endif
