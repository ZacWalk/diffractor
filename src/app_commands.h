// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application command table, menus, state, keys, and handlers. Declares df_ui_app()
// for libdesktop's ui_app_def, command lookup/state/execution, and menu/why query helpers.

#ifndef DF_APP_COMMANDS_H
#define DF_APP_COMMANDS_H

#include "app_command_ids.h"
#include "app_icons.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/event.h"
#include "model_items.h"
#include "util_interfaces.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_view_state;

/* A list of DF_CMD_* ids (0 is a separator), passed to df_frame_track_menu and overflow menus. */
typedef struct df_command_list
{
	const uint32_t* p;
	size_t len;
} df_command_list;

/* Menu ids for ui_app_def.menus and ui_menu_show. */
typedef enum df_menu
{
	DF_MENU_NONE = 0,
	DF_MENU_MAIN = 1,
	DF_MENU_ITEMS,
	DF_MENU_ITEMS_SPACE,
	DF_MENU_MEDIA,
	DF_MENU_MEDIA_DETAILS,
	DF_MENU_SIDEBAR,
	DF_MENU_COMMANDS,
	DF_MENU_GROUP,
	DF_MENU_GROUP_TOOLBAR,
	DF_MENU_SORT,
	DF_MENU_PLAYBACK,
	DF_MENU_OPEN,
	DF_MENU_OPEN_STATUS,
	DF_MENU_TOOLS,
	DF_MENU_TOOLS_TOOLBAR,
	DF_MENU_RATE_OR_LABEL,
	DF_MENU_NAVIGATE,
	DF_MENU_SELECT,
	DF_MENU_DISPLAY_OPTIONS,
	DF_MENU_ZOOM,
	DF_MENU_ZOOM_NAVIGATOR,
	DF_MENU_OPTIONS,
	DF_MENU_LANGUAGE,
	DF_MENU_RECENT_CHANGES,
	DF_MENU_BAR_MORE,
	DF_MENU_DESCRIPTION_LINKS
} df_menu;

/* Dynamic menu section ids passed in ui_menu_entry.command for UI_MENU_DYNAMIC and answered via UI_Q_MENU. */
enum
{
	DF_DYN_MENU_COMMANDS = 1,
	DF_DYN_MENU_OPEN = 2,
	DF_DYN_MENU_RECENT_CHANGES = 3,
	DF_DYN_MENU_LANGUAGE = 4,
	DF_DYN_MENU_ZOOM = 5,
	DF_DYN_MENU_PLAYBACK = 6,
	DF_DYN_MENU_BAR_MORE = 7,
	DF_DYN_MENU_DESCRIPTION_LINKS = 8,
	DF_DYN_MENU_SIDEBAR_ROWS = 9,
	DF_DYN_MENU_GRADING = 10
};

/* The recent-changes row that opens the running bulk change; the session's changes are rows 1 to their count. */
#define DF_RECENT_CHANGES_BULK_ITEM UINT64_C(0x10000)

/* Command group ids for UI_COMMANDS controls in the title and status bars. */
enum
{
	DF_GROUP_NAV1 = 100,
	DF_GROUP_NAV2 = 101,
	DF_GROUP_NAV3 = 102,
	DF_GROUP_RUNNING = 103
};

/* Returns the static ui_app_def (commands, states, menus, strings, theme). Valid for the process. UI thread. */
const ui_app_def* df_ui_app(void);

/* Runs command id for item (0 for none). Returns true when handled. UI thread. */
bool df_commands_run(df_command id, uint64_t item);

/* Returns true when command id has an action or submenu handler. Any thread. */
bool df_commands_is_bound(df_command id);

/* Evaluates every command's enabled/checked/hidden state and disabled reason, writes the state bytes,
   and notifies ui_commands_changed(df_frame_window()) when a window is open. UI thread. */
void df_commands_update_state(void);

/* Command state and metadata accessors. UI thread. */
bool df_command_enabled(df_command id);
bool df_command_checked(df_command id);
bool df_command_visible(df_command id);
dd_string df_command_name(df_command id);
dd_string df_command_text(df_command id);
dd_string df_command_toolbar_text(df_command id);
dd_string df_command_disabled_reason(df_command id);
uint32_t df_command_icon(df_command id);
df_command df_command_from_name(dd_string name);
uint32_t df_command_group_of(df_command id);

/* Answers UI_Q_MENU for dynamic menu sections and UI_Q_WHY for disabled commands. Returns true if answered. UI thread. */
bool df_commands_query_menu(uint32_t section, uint64_t item, ui_reply* reply);
bool df_commands_query_why(df_command id, ui_reply* reply);

/* Facts shared by every file in the Rate or Label menu's selection. */
typedef struct df_grading_summary
{
	dd_string label;
	bool all_starred;
} df_grading_summary;

df_grading_summary df_selection_grading(const df_item_set* selected);

/* Stores the command list for DF_MENU_COMMANDS / DF_DYN_MENU_COMMANDS (called by df_frame_track_menu)
   and DF_MENU_BAR_MORE / DF_DYN_MENU_BAR_MORE (called by app_toolbar layout). UI thread. */
void df_commands_set_track_list(df_command_list commands);
void df_commands_set_overflow_list(df_command_list commands);
df_command_list df_commands_overflow_list_for_test(void);

/* Accepts external pictures only as copies into the current folder. */
uint32_t df_picture_drop(const struct df_view_state* s, const ui_event* e);

/* Runs a dynamic menu choice: its row carries the menu's command (DF_CMD_MENU_PLAYBACK, DF_CMD_MENU_ZOOM,
   DF_CMD_MENU_LANGUAGE, DF_CMD_MENU_RECENT_CHANGES) and its item, which df_commands_run hands here. UI thread. */
bool df_commands_run_dynamic(uint32_t section, uint64_t item);

/* Checks selection eligibility and opens an error dialog if ineligible. UI thread. */
bool df_can_process_selection_or_explain(const struct df_view_state* s, dd_string title, df_process_items_type type);

/* Configured external tools accept one {item-path}; returns the path when a single non-folder file is selected. */
dd_string df_selected_external_tool_target(const df_item_set* selected_items);

/* Computes normalised crop bounds for a rotation command. */
df_quadd df_rotate_command_crop_bounds(ld_size dimensions, dd_orientation stored_orientation,
                                       draw_simple_transform transform, bool show_rotated);

/* Records pasted or dropped files in session recent changes and updates moved paths in the index.
   given_is_folder holds one uint8_t (0/1) per path in given. UI thread. */
void df_record_dropped_files(struct df_view_state* s, df_icon icon, dd_string title, dd_view_string given,
                             dd_view_u8 given_is_folder, dd_view_string made_files, dd_view_string made_folders,
                             bool is_move);

/* Fills out_is_folder (initialized df_array of uint8_t) with 1 for each path that is a directory, 0 otherwise. */
dd_status df_folders_among(dd_view_string paths, df_array* out_is_folder);

/* Toolbar icon and volume helpers. UI thread. */
df_icon df_commands_sound_icon(void);
df_icon df_commands_repeat_toggle_icon(void);
void df_commands_toggle_volume(void);
df_command df_commands_task_view_run_command(const struct df_view_state* s);

typedef struct df_chrome_icons
{
	uint32_t check;
	uint32_t checkbox_off;
	uint32_t checkbox_on;
	uint32_t radio_off;
	uint32_t radio_on;
	uint32_t close;
	uint32_t maximize;
	uint32_t minimize;
	uint32_t restore;
} df_chrome_icons;

/* Returns the application's window/control chrome glyph indices. */
const df_chrome_icons* df_chrome_icons_get(void);

/* Maps keypad digit keys (PF_KEY_NUMPAD_0..9) to top-row ASCII '0'..'9'; returns other keys unchanged. */
uint16_t df_normalize_numpad(uint16_t key);

df_command df_close_shortcut_target(const struct df_view_state* s);
dd_string df_command_shortcut_hint(const struct df_view_state* s, df_command cmd_id, dd_slice_u8 out);

#ifdef __cplusplus
}
#endif

#endif
