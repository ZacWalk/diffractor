// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: File import workflow. Manages importing files from cameras,
// devices, and folders with duplicate detection and organization.

#ifndef DF_VIEW_IMPORT_H
#define DF_VIEW_IMPORT_H

#include "app_util.h"
#include "ui_view.h"
#include "view_list.h"

#ifdef __cplusplus
extern "C"
{
#endif

extern const df_view_ops df_view_import_ops;

/* Whether Analyze has a selected source and a destination folder. UI thread. */
bool df_import_can_analyze(void);

/* Whether a valid plan with at least one import and no blocking collision is ready to run. UI thread. */
bool df_import_can_run(void);

/* Starts an async scan and import analysis (staging portable device files if needed). UI thread. */
void df_import_analyze(df_view_state* s);

/* Runs the reviewed import plan (confirming overwrites when Replace is chosen). UI thread. */
void df_import_run(df_view_state* s);

/* Populates the review table from analysis_result and options, and marks the plan valid. UI thread. */
void df_import_update_rows(df_view_state* s, const df_import_analysis_result* analysis_result,
                           const df_import_options* options);

/* Updates the status line during device staging if generation matches the active processing run. UI thread. */
void df_import_show_progress(uint64_t generation, dd_string text);

/* Resets module state (for tests). UI thread. */
void df_import_reset(void);

#ifdef __cplusplus
}
#endif

#endif
