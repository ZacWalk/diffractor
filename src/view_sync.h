// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Folder synchronization view. Compares local folders against a remote folder, reviews
// every copy and delete, and runs the reviewed plan.

#ifndef DF_VIEW_SYNC_H
#define DF_VIEW_SYNC_H

#include "app_util.h"
#include "ui_view.h"
#include "view_list.h"

#ifdef __cplusplus
extern "C"
{
#endif

extern const df_view_ops df_view_sync_ops;

/* Whether Analyze has both a local source and a remote path. UI thread. */
bool df_sync_can_analyze(const df_view_state* s);

/* Whether a valid plan with at least one action is ready to run. UI thread. */
bool df_sync_can_run(void);

/* Starts an async comparison of the local and remote trees. UI thread. */
void df_sync_analyze(df_view_state* s);

/* Runs the reviewed sync plan (confirming permanent deletions first). UI thread. */
void df_sync_run(df_view_state* s);

/* Populates the review table from analysis_result and marks the plan valid. UI thread. */
void df_sync_update_rows(df_view_state* s, const df_sync_analysis_result* analysis_result);

/* Resets module state (for tests). UI thread. */
void df_sync_reset(void);

#ifdef __cplusplus
}
#endif

#endif
