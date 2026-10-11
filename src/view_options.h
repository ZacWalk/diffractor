// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Options view: every setting the user can change, on one page that fills the window.
// The page edits a copy of the settings, which Save options and close commits and Cancel discards;
// Close, Escape and closing Diffractor ask first when the copy holds changes. Options opens it at
// its top; the sidebar's own Customise sidebar link opens it at the Sidebar section.

#ifndef DF_VIEW_OPTIONS_H
#define DF_VIEW_OPTIONS_H

#include "app_settings.h"
#include "df_base.h"
#include "libdesktop/platform/system.h"
#include "ui_view.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum df_options_section
{
	DF_OPTIONS_SECTION_TOP = 0,
	DF_OPTIONS_SECTION_SIDEBAR
} df_options_section;

typedef enum df_options_leave_choice
{
	DF_OPTIONS_LEAVE_STAY = 0,
	DF_OPTIONS_LEAVE_SAVE,
	DF_OPTIONS_LEAVE_DISCARD
} df_options_leave_choice;

typedef struct df_options_screen_choice
{
	char id[64];
	char name[128];
} df_options_screen_choice;

typedef struct df_options_local_folders
{
	dd_string pictures;
	dd_string video;
	dd_string music;
	dd_string dropbox_photos;
	dd_string onedrive_pictures;
	dd_string onedrive_video;
	dd_string onedrive_music;
} df_options_local_folders;

/* View operations table for the Options view (DF_VIEW_TYPE_OPTIONS). */
extern const df_view_ops df_view_options_ops;

/* Starts editing a fresh copy of df_setting() and switches to DF_VIEW_TYPE_OPTIONS at section. UI thread. */
void df_view_options_open(df_options_section section);

/* Commits edited options to df_setting(), triggers needed invalidations/reloads, and returns to Items. UI thread. */
void df_view_options_save(void);

/* Discards edited options without prompting and returns to Items. UI thread. */
void df_view_options_cancel(void);

/* Opens the online Options documentation URL. UI thread. */
void df_view_options_help(void);

/* Returns true if the Options page holds unsaved changes. UI thread. */
bool df_view_options_has_changes(void);

/* Appends interned dd_string folder paths named by collection and local into out_folders (df_array of dd_string).
   Any thread. */
dd_status df_collection_root_folders(const df_settings_index* collection, const df_options_local_folders* local,
                                     df_array* out_folders);

/* Appends interned dd_string folder paths whose library type Options offers into out_folders (df_array of dd_string).
   Any thread. */
dd_status df_library_type_folders(const df_settings_index* collection, const df_options_local_folders* local,
                                  df_array* out_folders);

/* Builds sorted, disambiguated screen choices from all into out_choices (df_array of df_options_screen_choice).
   Any thread. */
dd_status df_screen_choices(pf_monitor_slice all, df_array* out_choices);

/* Copies only the settings edited by Options from `from` to `to`, clamping slideshow_delay and seek_step. Any thread. */
void df_apply_edited_options(const df_settings* from, df_settings* to);

/* Returns true if any setting edited by Options differs between `a` and `b`. Any thread. */
bool df_edited_options_differ(const df_settings* a, const df_settings* b);

/* Test hooks for Options view. UI thread. */
void df_view_options_open_for_test(void);
void df_view_options_set_leave_prompt_for_test(df_options_leave_choice (*fn)(void));
df_settings* df_view_options_editing_for_test(void);
dd_string df_view_options_favorite_searches_for_test(void);
void df_view_options_set_favorite_searches_for_test(dd_string text);
void df_view_options_set_media_pause_for_test(void (*pause_fn)(void* ctx), void (*resume_fn)(void* ctx), void* ctx);
bool df_view_options_folder_subfolders_for_test(dd_string folder, bool* out_subfolders);
bool df_view_options_set_folder_subfolders_for_test(dd_string folder, bool subfolders);
void df_view_options_set_more_folders_for_test(dd_string text);
uint64_t df_view_options_folder_token_for_test(void);

#ifdef __cplusplus
}
#endif

#endif
