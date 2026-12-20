// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Batch rename workflow. Implements rename templates with metadata substitution,
// preview, sequential numbering, collision handling, and grouped sidecar recovery.

#ifndef DF_VIEW_RENAME_H
#define DF_VIEW_RENAME_H

#include "app_util.h"
#include "df_base.h"
#include "ui_view.h"
#include "view_list.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* View operations table for the Rename task view (DF_VIEW_TYPE_RENAME). */
extern const df_view_ops df_view_rename_ops;

/* Executes the reviewed rename plan on DF_QUEUE_WORK if df_view_rename_can_run() is true. UI thread. */
void df_view_rename_run(void);

/* Returns true when an analysis is current and df_can_rename_items passes. UI thread. */
bool df_view_rename_can_run(void);

/* Formats why Run is currently disabled into out (empty if Run is available or not applicable).
   Returned view points into out. UI thread. */
dd_string df_view_rename_run_blocked_reason(dd_slice_u8 out);

/* Test hook called after each file/folder move during rename execution. NULL clears it. UI thread. */
void df_view_rename_set_after_move_for_test(void (*fn)(dd_string source, dd_string destination));

df_view_list* df_view_rename_list_for_test(void);
ui_table_state* df_view_rename_table_for_test(void);

#ifdef __cplusplus
}
#endif

#endif
