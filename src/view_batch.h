// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared preview and processing view for batch conversion, metadata, and date tools.

#ifndef DF_VIEW_BATCH_H
#define DF_VIEW_BATCH_H

#include "app_text.h"
#include "app_util.h"
#include "ui_view.h"
#include "view_list.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum df_batch_tool_mode
{
	DF_BATCH_MODE_CONVERT = 0,
	DF_BATCH_MODE_METADATA,
	DF_BATCH_MODE_ADJUST_DATE
} df_batch_tool_mode;

extern const df_view_ops df_view_batch_ops;

enum
{
	DF_BATCH_ID_SPLIT = 100,
	DF_BATCH_ID_SCROLL,
	DF_BATCH_ID_MODE_SWITCH,
	DF_BATCH_ID_CONV_INFO,
	DF_BATCH_ID_CONV_FOLDER,
	DF_BATCH_ID_CONV_FOLDER_BROWSE,
	DF_BATCH_ID_CONV_FORMAT_RADIO,
	DF_BATCH_ID_CONV_LIMIT_CHECK,
	DF_BATCH_ID_CONV_MAX_SIDE,
	DF_BATCH_ID_CONV_COLLISION_RADIO,
	DF_BATCH_ID_CONV_FORMAT_SWITCH,
	DF_BATCH_ID_CONV_JPEG_QUALITY,
	DF_BATCH_ID_CONV_WEBP_QUALITY,
	DF_BATCH_ID_CONV_WEBP_LOSSLESS,
	DF_BATCH_ID_CONV_JXL_QUALITY,
	DF_BATCH_ID_CONV_JXL_LOSSLESS,
	DF_BATCH_ID_CONV_AVIF_QUALITY,
	DF_BATCH_ID_CONV_AVIF_LOSSLESS,
	DF_BATCH_ID_META_INFO
};

/* The longest side Convert writes a row at, or 0 to keep its size. An image already within the limit
   keeps its own size, as the review shows it, rather than being enlarged to the limit; one whose size is
   not known yet takes the limit, so a large one is still reduced. Any thread. */
int32_t df_convert_max_side(ld_size dimensions, int32_t max_side);

void df_batch_set_mode(df_batch_tool_mode value);
df_batch_tool_mode df_batch_mode(void);

/* Edit description: Edit metadata, opening with the keyboard in Description. UI thread. */
void df_batch_focus_description_on_opening(void);

/* Test helpers matching C++ batch_tool_view. UI thread. */
void df_batch_new_start_for_tests(int64_t value);

typedef struct df_batch_metadata_fields_shown
{
	char title[DF_LINE_CAP];
	char comment[DF_MESSAGE_CAP];
	int32_t year;
	bool title_mixed;
} df_batch_metadata_fields_shown;

df_batch_metadata_fields_shown df_batch_metadata_fields_for_tests(void);
void df_batch_type_title_for_tests(df_view_state* s, dd_string text);

/* Runs the active batch operation (convert, metadata, or adjust date). UI thread. */
void df_batch_run(df_view_state* s);

/* Toolbar text for the Run button in the current mode. UI thread. */
dd_string df_batch_run_text(void);

/* Encoding settings cannot move a destination, so they re-describe the reviewed rows instead of
   paying for a fresh existence probe of every one of them. UI thread. */
void df_batch_refresh_encode_settings(df_view_state* s);

bool df_batch_can_run(void);
dd_string df_batch_run_blocked_reason(dd_slice_u8 out);
bool df_batch_can_refresh(void);

/* Resets module state (for tests). UI thread. */
void df_batch_reset(void);

df_view_list* df_batch_list_for_test(void);

#ifdef __cplusplus
}
#endif

#endif
