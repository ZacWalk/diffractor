// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Command table, state evaluation, menus, keyboard accelerators, and handlers for all
// application commands (app_commands.cpp and app_toolbar.cpp).

#include "app_commands.h"

#include "app.h"
#include "app_command_status.h"
#include "app_dialogs.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "app_toolbar.h"
#include "app_util.h"
#include "app_version.h"
#include "av_player.h"
#include "df_async.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/platform/audio.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/agent.h"
#include "model.h"
#include "model_bulk_change.h"
#include "model_display.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_related.h"
#include "platform_media_shell.h"
#include "ui_dialog.h"
#include "view_batch.h"
#include "view_edit.h"
#include "view_explore.h"
#include "view_faces.h"
#include "view_import.h"
#include "view_items.h"
#include "view_locate.h"
#include "view_movie.h"
#include "view_options.h"
#include "view_rename.h"
#include "view_sync.h"
#include "view_tag_review.h"
#include "view_tags.h"

#include <stdio.h>
#include <string.h>

enum
{
	DF_MAX_TRACK_COMMANDS = 64,
	DF_MAX_DYNAMIC_ACTIONS = 64
};

/* ---- Module state -------------------------------------------------------------------------------------------- */

typedef struct df_dynamic_action
{
	uint32_t section;
	uint64_t item;
	dd_string text; /* interned */
} df_dynamic_action;

static uint8_t cmd_states[DF_COMMAND_COUNT];
static char cmd_disabled_reasons[DF_COMMAND_COUNT][DF_LINE_CAP];
static char cmd_toolbar_text[DF_COMMAND_COUNT][DF_LINE_CAP];
static bool cmd_has_toolbar_text[DF_COMMAND_COUNT];
static uint32_t cmd_icons[DF_COMMAND_COUNT];

static uint32_t track_commands_buf[DF_MAX_TRACK_COMMANDS];
static size_t track_commands_len = 0;

#define DF_PLAYBACK_AUDIO_BASE UINT64_C(32)
#define DF_PLAYBACK_VIDEO_BASE UINT64_C(0x100000020)
#define DF_PLAYBACK_SUBTITLE_BASE UINT64_C(0x200000020)

static uint32_t overflow_commands_buf[DF_MAX_TRACK_COMMANDS];
static size_t overflow_commands_len = 0;

static const int32_t df_media_volumes[5] = {1000, 750, 500, 250, 0};
static const df_icon df_volume_icons[5] = {DF_ICON_VOLUME3, DF_ICON_VOLUME2, DF_ICON_VOLUME1, DF_ICON_VOLUME0,
                                           DF_ICON_MUTE};

/* ---- Command table ------------------------------------------------------------------------------------------- */

// clang-format off
static const ui_command cmd_table[DF_COMMAND_COUNT] = {
	[DF_CMD_NONE] = {.id = DF_CMD_NONE},
	[DF_CMD_BROWSE_BACK] = {
		.id = DF_CMD_BROWSE_BACK, .label = DF_T_COMMAND_BROWSE_BACK, .name = DD_STR("browse_back"),
		.icon = DF_ICON_BACK, .keys = {UI_KEY_BACKSPACE, UI_MOD_ALT | UI_KEY_LEFT},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_FORWARD] = {
		.id = DF_CMD_BROWSE_FORWARD, .label = DF_T_COMMAND_BROWSE_FORWARD, .name = DD_STR("browse_forward"),
		.icon = DF_ICON_NEXT, .keys = {UI_MOD_ALT | UI_KEY_RIGHT},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_NEXT_FOLDER] = {
		.id = DF_CMD_BROWSE_NEXT_FOLDER, .label = DF_T_COMMAND_BROWSE_NEXT_FOLDER, .name = DD_STR("browse_next_folder"),
		.icon = DF_ICON_RIGHT, .keys = {UI_MOD_ALT | UI_MOD_CTRL | UI_KEY_RIGHT},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_NEXT_GROUP] = {
		.id = DF_CMD_BROWSE_NEXT_GROUP, .label = DF_T_COMMAND_BROWSE_NEXT_GROUP, .name = DD_STR("browse_next_group"),
		.keys = {UI_KEY_PAGE_DOWN}, .group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_NEXT_ITEM] = {
		.id = DF_CMD_BROWSE_NEXT_ITEM, .label = DF_T_COMMAND_BROWSE_NEXT_ITEM, .name = DD_STR("browse_next_item"),
		.icon = DF_ICON_RIGHT, .group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_NEXT_ITEM_EXTEND] = {
		.id = DF_CMD_BROWSE_NEXT_ITEM_EXTEND, .label = DF_T_COMMAND_BROWSE_NEXT_ITEM_EXTEND,
		.name = DD_STR("browse_next_item_extend"), .icon = DF_ICON_RIGHT, .keys = {UI_MOD_SHIFT | UI_KEY_RIGHT},
		.group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_OPEN_CONTAININGFOLDER] = {
		.id = DF_CMD_BROWSE_OPEN_CONTAININGFOLDER, .label = DF_T_COMMAND_SHOW_IN_FOLDER,
		.name = DD_STR("browse_open_containingfolder"), .keys = {UI_MOD_SHIFT | UI_MOD_CTRL | 'O'},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_LAUNCH
	},
	[DF_CMD_BROWSE_OPEN_GOOGLEMAP] = {
		.id = DF_CMD_BROWSE_OPEN_GOOGLEMAP, .label = DF_T_COMMAND_OPEN_GOOGLE_MAP,
		.name = DD_STR("browse_open_googlemap"), .icon = DF_ICON_LOCATION,
		.group = DF_CMD_GROUP_OPEN, .tier = UI_AGENT_TIER_LAUNCH
	},
	[DF_CMD_BROWSE_OPEN_IN_FILE_BROWSER] = {
		.id = DF_CMD_BROWSE_OPEN_IN_FILE_BROWSER, .label = DF_T_COMMAND_SHOW_IN_FILE_BROWSER,
		.name = DD_STR("browse_open_in_file_browser"), .keys = {UI_MOD_SHIFT | UI_KEY_ENTER},
		.group = DF_CMD_GROUP_OPEN, .tier = UI_AGENT_TIER_LAUNCH
	},
	[DF_CMD_BROWSE_PARENT] = {
		.id = DF_CMD_BROWSE_PARENT, .label = DF_T_COMMAND_BROWSE_PARENT, .name = DD_STR("browse_parent"),
		.icon = DF_ICON_PARENT, .keys = {UI_MOD_ALT | UI_KEY_UP},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_PREVIOUS_FOLDER] = {
		.id = DF_CMD_BROWSE_PREVIOUS_FOLDER, .label = DF_T_COMMAND_BROWSE_PREVIOUS_FOLDER,
		.name = DD_STR("browse_previous_folder"), .icon = DF_ICON_LEFT,
		.keys = {UI_MOD_ALT | UI_MOD_CTRL | UI_KEY_LEFT}, .group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_PREVIOUS_GROUP] = {
		.id = DF_CMD_BROWSE_PREVIOUS_GROUP, .label = DF_T_COMMAND_BROWSE_PREVIOUS_GROUP,
		.name = DD_STR("browse_previous_group"), .keys = {UI_KEY_PAGE_UP},
		.group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_PREVIOUS_ITEM] = {
		.id = DF_CMD_BROWSE_PREVIOUS_ITEM, .label = DF_T_COMMAND_BROWSE_PREVIOUS_ITEM,
		.name = DD_STR("browse_previous_item"), .icon = DF_ICON_LEFT,
		.group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_PREVIOUS_ITEM_EXTEND] = {
		.id = DF_CMD_BROWSE_PREVIOUS_ITEM_EXTEND, .label = DF_T_COMMAND_BROWSE_PREVIOUS_ITEM_EXTEND,
		.name = DD_STR("browse_previous_item_extend"), .icon = DF_ICON_LEFT, .keys = {UI_MOD_SHIFT | UI_KEY_LEFT},
		.group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_RECURSIVE] = {
		.id = DF_CMD_BROWSE_RECURSIVE, .label = DF_T_COMMAND_FLATTEN, .name = DD_STR("browse_recursive"),
		.icon = DF_ICON_RECURSIVE, .keys = {UI_MOD_CTRL | (UI_KEY_F1 + 8)}, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_BROWSE_SEARCH] = {
		.id = DF_CMD_BROWSE_SEARCH, .label = DF_T_COMMAND_FILE_SEARCH, .name = DD_STR("browse_search"),
		.icon = DF_ICON_SEARCH, .keys = {UI_MOD_CTRL | 'F', (UI_KEY_F1 + 2)},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EDIT_COPY] = {
		.id = DF_CMD_EDIT_COPY, .label = DF_T_COMMAND_EDIT_COPY, .name = DD_STR("edit_copy"),
		.icon = DF_ICON_EDIT_COPY, .keys = {UI_MOD_CTRL | 'C', UI_MOD_CTRL | UI_KEY_INSERT},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_EDIT_COPY_ITEM_PATH] = {
		.id = DF_CMD_EDIT_COPY_ITEM_PATH, .label = DF_T_COMMAND_EDIT_COPY_ITEM_PATH,
		.name = DD_STR("edit_copy_item_path"), .icon = DF_ICON_EDIT_COPY,
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_EDIT_CUT] = {
		.id = DF_CMD_EDIT_CUT, .label = DF_T_COMMAND_EDIT_CUT, .name = DD_STR("edit_cut"),
		.icon = DF_ICON_EDIT_CUT, .keys = {UI_MOD_CTRL | 'X', UI_MOD_SHIFT | UI_KEY_DELETE},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_EDIT_ITEM_AUTO_COLOR] = {
		.id = DF_CMD_EDIT_ITEM_AUTO_COLOR, .label = DF_T_COMMAND_AUTO_COLOR, .name = DD_STR("edit_item_auto_color"),
		.tip = DF_T_TOOLTIP_AUTO_COLOR, .icon = DF_ICON_LIGHTBULB,
		.group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EDIT_ITEM_AUTO_DOCUMENT] = {
		.id = DF_CMD_EDIT_ITEM_AUTO_DOCUMENT, .label = DF_T_COMMAND_AUTO_DOCUMENT,
		.name = DD_STR("edit_item_auto_document"), .tip = DF_T_TOOLTIP_AUTO_DOCUMENT, .icon = DF_ICON_SCAN_TEXT,
		.group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EDIT_ITEM_AUTO_STRAIGHTEN] = {
		.id = DF_CMD_EDIT_ITEM_AUTO_STRAIGHTEN, .label = DF_T_COMMAND_AUTO_STRAIGHTEN,
		.name = DD_STR("edit_item_auto_straighten"), .tip = DF_T_TOOLTIP_AUTO_STRAIGHTEN, .icon = DF_ICON_LIGHTBULB,
		.group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EDIT_ITEM_PREVIEW] = {
		.id = DF_CMD_EDIT_ITEM_PREVIEW, .label = DF_T_COMMAND_EDIT_PREVIEW, .name = DD_STR("edit_item_preview"),
		.tip = DF_T_TOOLTIP_EDIT_PREVIEW, .icon = DF_ICON_PREVIEW,
		.flags = UI_COMMAND_CHECKABLE | UI_COMMAND_TEXT, .group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EDIT_ITEM_COLOR_RESET] = {
		.id = DF_CMD_EDIT_ITEM_COLOR_RESET, .label = DF_T_COMMAND_COLOR_RESET, .name = DD_STR("edit_item_color_reset"),
		.tip = DF_T_TOOLTIP_COLOR_RESET, .icon = DF_ICON_UNDO,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EDIT_ITEM_SAVE] = {
		.id = DF_CMD_EDIT_ITEM_SAVE, .label = DF_T_COMMAND_SAVE, .name = DD_STR("edit_item_save"),
		.icon = DF_ICON_SAVE, .keys = {UI_MOD_ALT | UI_KEY_ENTER}, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_EDIT_ITEM_SAVE_AND_CLOSE] = {
		.id = DF_CMD_EDIT_ITEM_SAVE_AND_CLOSE, .label = DF_T_COMMAND_SAVE_AND_CLOSE,
		.name = DD_STR("edit_item_save_and_close"), .icon = DF_ICON_SAVE, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_EDIT_ITEM_SAVE_AND_NEXT] = {
		.id = DF_CMD_EDIT_ITEM_SAVE_AND_NEXT, .label = DF_T_COMMAND_SAVE_AND_NEXT,
		.name = DD_STR("edit_item_save_and_next"), .tip = DF_T_COMMAND_SAVE_AND_NEXT_TOOLTIP,
		.icon = DF_ICON_NEXT_IMAGE, .keys = {UI_MOD_ALT | UI_KEY_RIGHT}, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_EDIT_ITEM_SAVE_AND_PREV] = {
		.id = DF_CMD_EDIT_ITEM_SAVE_AND_PREV, .label = DF_T_COMMAND_SAVE_AND_BACK,
		.name = DD_STR("edit_item_save_and_prev"), .tip = DF_T_COMMAND_SAVE_AND_BACK_TOOLTIP,
		.icon = DF_ICON_BACK_IMAGE, .keys = {UI_MOD_ALT | UI_KEY_LEFT}, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_EDIT_ITEM_SAVE_AS] = {
		.id = DF_CMD_EDIT_ITEM_SAVE_AS, .label = DF_T_COMMAND_SAVE_AS, .name = DD_STR("edit_item_save_as"),
		.icon = DF_ICON_SAVE_COPY, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_EDIT_ITEM, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_EDIT_PASTE] = {
		.id = DF_CMD_EDIT_PASTE, .label = DF_T_COMMAND_EDIT_PASTE, .name = DD_STR("edit_paste"),
		.icon = DF_ICON_EDIT_PASTE, .keys = {UI_MOD_CTRL | 'V', UI_MOD_SHIFT | UI_KEY_INSERT},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_ENGLISH] = {
		.id = DF_CMD_ENGLISH, .text = DD_STR("English"), .name = DD_STR("english"),
		.tooltip = DD_STR("English language"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EXIT] = {
		.id = DF_CMD_EXIT, .label = DF_T_COMMAND_APP_EXIT, .name = DD_STR("exit"),
		.icon = DF_ICON_CLOSE, .group = DF_CMD_GROUP_HELP, .tier = UI_AGENT_TIER_REFUSED,
		.role = UI_COMMAND_ROLE_QUIT
	},
	[DF_CMD_EXPLORE] = {
		.id = DF_CMD_EXPLORE, .label = DF_T_COMMAND_EXPLORE, .name = DD_STR("explore"),
		.icon = DF_ICON_WORLD, .keys = {(UI_KEY_F1 + 3)},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EXPLORE_ITEM] = {
		.id = DF_CMD_EXPLORE_ITEM, .label = DF_T_COMMAND_EXPLORE_ITEM, .name = DD_STR("explore_item"),
		.icon = DF_ICON_WORLD, .group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EXPLORE_PLACES] = {
		.id = DF_CMD_EXPLORE_PLACES, .label = DF_T_PLACES_TITLE, .name = DD_STR("explore_places"),
		.icon = DF_ICON_WORLD, .flags = UI_COMMAND_RADIO | UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_EXPLORE_CALENDAR] = {
		.id = DF_CMD_EXPLORE_CALENDAR, .label = DF_T_EXPLORE_CALENDAR, .name = DD_STR("explore_calendar"),
		.icon = DF_ICON_TODAY, .flags = UI_COMMAND_RADIO | UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FACE_CONFIRM] = {
		.id = DF_CMD_FACE_CONFIRM, .label = DF_T_BUTTON_CONFIRM, .name = DD_STR("face_confirm"),
		.tip = DF_T_FACES_CONFIRM_HINT, .icon = DF_ICON_CHECK, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_DELETE] = {
		.id = DF_CMD_FACE_DELETE, .label = DF_T_COMMAND_DELETE, .name = DD_STR("face_delete"),
		.tip = DF_T_FACES_DELETE_HINT, .icon = DF_ICON_DEL,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_FOLLOW_PLACEMENT] = {
		.id = DF_CMD_FACE_FOLLOW_PLACEMENT, .label = DF_T_FACES_PERSON_NAME, .name = DD_STR("face_follow_placement"),
		.icon = DF_ICON_PERSON, .flags = UI_COMMAND_TEXT, .group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FACE_UNDO_PLACEMENT] = {
		.id = DF_CMD_FACE_UNDO_PLACEMENT, .label = DF_T_MENU_UNDO, .name = DD_STR("face_undo_placement"),
		.tip = DF_T_FACES_UNDO_HINT, .icon = DF_ICON_UNDO, .flags = UI_COMMAND_HIGHLIGHT | UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_EXPORT] = {
		.id = DF_CMD_FACE_EXPORT, .label = DF_T_COMMAND_FACE_EXPORT, .name = DD_STR("face_export"),
		.icon = DF_ICON_SAVE, .group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_OPEN_IN_FOLDER] = {
		.id = DF_CMD_FACE_OPEN_IN_FOLDER, .label = DF_T_COMMAND_FACE_OPEN_IN_FOLDER,
		.name = DD_STR("face_open_in_folder"), .icon = DF_ICON_OPEN_ITEMS,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FACE_HIDE] = {
		.id = DF_CMD_FACE_HIDE, .label = DF_T_COMMAND_FACE_HIDE, .name = DD_STR("face_hide"),
		.tip = DF_T_FACES_HIDE_HINT, .icon = DF_ICON_CANCEL, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_IMPORT] = {
		.id = DF_CMD_FACE_IMPORT, .label = DF_T_COMMAND_FACE_IMPORT, .name = DD_STR("face_import"),
		.icon = DF_ICON_IMPORT, .group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_NAME] = {
		.id = DF_CMD_FACE_NAME, .label = DF_T_FACES_NAME_FACES, .name = DD_STR("face_name"),
		.icon = DF_ICON_NEXT, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_NAME_PICTURE] = {
		.id = DF_CMD_FACE_NAME_PICTURE, .label = DF_T_FACES_NAME_FACE, .name = DD_STR("face_name_picture"),
		.tip = DF_T_FACES_NAME_FACE_HINT, .icon = DF_ICON_PERSON, .keys = {UI_MOD_CTRL | (UI_KEY_F1 + 1)},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_NOT_A_FACE] = {
		.id = DF_CMD_FACE_NOT_A_FACE, .label = DF_T_COMMAND_FACE_NOT_A_FACE, .name = DD_STR("face_not_a_face"),
		.tip = DF_T_FACES_NOT_A_FACE_HINT, .icon = DF_ICON_BLOCK, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_REJECT] = {
		.id = DF_CMD_FACE_REJECT, .label = DF_T_FACES_REJECT, .name = DD_STR("face_reject"),
		.tip = DF_T_FACES_REJECT_HINT, .icon = DF_ICON_REMOVE2, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_RENAME_PERSON] = {
		.id = DF_CMD_FACE_RENAME_PERSON, .label = DF_T_COMMAND_FACE_RENAME_PERSON,
		.name = DD_STR("face_rename_person"), .tip = DF_T_FACES_RENAME_HINT, .icon = DF_ICON_RENAME, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_PERSON_SEARCH] = {
		.id = DF_CMD_FACE_PERSON_SEARCH, .label = DF_T_COMMAND_FACE_PERSON_SEARCH,
		.name = DD_STR("face_person_search"), .icon = DF_ICON_PERSON, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FACE_PERSON_YEARS] = {
		.id = DF_CMD_FACE_PERSON_YEARS, .label = DF_T_COMMAND_FACE_PERSON_YEARS,
		.name = DD_STR("face_person_years"), .icon = DF_ICON_TIME,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FACE_SAVE_NAMES] = {
		.id = DF_CMD_FACE_SAVE_NAMES, .label = DF_T_COMMAND_FACE_SAVE_NAMES, .name = DD_STR("face_save_names"),
		.icon = DF_ICON_SAVE, .group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACE_SEARCH] = {
		.id = DF_CMD_FACE_SEARCH, .label = DF_T_FACE_SEARCH, .name = DD_STR("face_search"),
		.tip = DF_T_FACES_SEARCH_TOOLTIP, .icon = DF_ICON_SEARCH, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FACE_SHOW_AGAIN] = {
		.id = DF_CMD_FACE_SHOW_AGAIN, .label = DF_T_COMMAND_FACE_SHOW_AGAIN, .name = DD_STR("face_show_again"),
		.tip = DF_T_FACES_SHOW_HINT, .icon = DF_ICON_PREVIEW, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_FACES] = {
		.id = DF_CMD_FACES, .label = DF_T_COMMAND_FACES, .name = DD_STR("faces"),
		.icon = DF_ICON_ALBUM_ARTIST, .keys = {(UI_KEY_F1 + 7)},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FAVORITE] = {
		.id = DF_CMD_FAVORITE, .label = DF_T_COMMAND_FAVORITE, .name = DD_STR("favorite"),
		.icon = DF_ICON_STAR, .group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FAVORITE_TAGS] = {
		.id = DF_CMD_FAVORITE_TAGS, .label = DF_T_CUSTOMISE_TAGS_TITLE, .name = DD_STR("favorite_tags"),
		.icon = DF_ICON_TAG, .group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FILTER_ITEMS] = {
		.id = DF_CMD_FILTER_ITEMS, .label = DF_T_COMMAND_FILTER_ITEMS, .name = DD_STR("filter_items"),
		.icon = DF_ICON_SEARCH, .keys = {UI_MOD_CTRL | (UI_KEY_F1 + 2)},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FILTER_AUDIO] = {
		.id = DF_CMD_FILTER_AUDIO, .label = DF_T_COMMAND_FILTER_AUDIO, .name = DD_STR("filter_audio"),
		.icon = DF_ICON_AUDIO, .flags = UI_COMMAND_CHECKABLE | UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FILTER_PHOTOS] = {
		.id = DF_CMD_FILTER_PHOTOS, .label = DF_T_COMMAND_FILTER_PHOTOS, .name = DD_STR("filter_photos"),
		.icon = DF_ICON_PHOTO, .flags = UI_COMMAND_CHECKABLE | UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_FILTER_VIDEOS] = {
		.id = DF_CMD_FILTER_VIDEOS, .label = DF_T_COMMAND_FILTER_VIDEOS, .name = DD_STR("filter_videos"),
		.icon = DF_ICON_VIDEO, .flags = UI_COMMAND_CHECKABLE | UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_ALBUM] = {
		.id = DF_CMD_GROUP_ALBUM, .label = DF_T_COMMAND_GROUP_ALBUM, .name = DD_STR("group_album"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_ARTIST] = {
		.id = DF_CMD_GROUP_ARTIST, .label = DF_T_COMMAND_GROUP_ARTIST, .name = DD_STR("group_artist"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_ASPECT_RATIO] = {
		.id = DF_CMD_GROUP_ASPECT_RATIO, .label = DF_T_COMMAND_GROUP_ASPECT_RATIO, .name = DD_STR("group_aspect_ratio"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_CAMERA] = {
		.id = DF_CMD_GROUP_CAMERA, .label = DF_T_COMMAND_GROUP_CAMERA, .name = DD_STR("group_camera"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_CREATED] = {
		.id = DF_CMD_GROUP_CREATED, .label = DF_T_COMMAND_GROUP_CREATED, .name = DD_STR("group_created"),
		.keys = {UI_MOD_SHIFT | UI_MOD_CTRL | 'K'}, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_ORIGINAL] = {
		.id = DF_CMD_GROUP_ORIGINAL, .label = DF_T_COMMAND_GROUP_ORIGINAL, .name = DD_STR("group_original"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_EXTENSION] = {
		.id = DF_CMD_GROUP_EXTENSION, .label = DF_T_COMMAND_GROUP_EXTENSION, .name = DD_STR("group_extension"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_FILE_TYPE] = {
		.id = DF_CMD_GROUP_FILE_TYPE, .label = DF_T_COMMAND_GROUP_FILE_TYPE, .name = DD_STR("group_file_type"),
		.keys = {UI_MOD_CTRL | 'K'}, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_FOLDER] = {
		.id = DF_CMD_GROUP_FOLDER, .label = DF_T_COMMAND_GROUP_FOLDER, .name = DD_STR("group_folder"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_GENRE] = {
		.id = DF_CMD_GROUP_GENRE, .label = DF_T_COMMAND_GROUP_GENRE, .name = DD_STR("group_genre"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_LOCATION] = {
		.id = DF_CMD_GROUP_LOCATION, .label = DF_T_COMMAND_GROUP_LOCATION, .name = DD_STR("group_location"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_MODIFIED] = {
		.id = DF_CMD_GROUP_MODIFIED, .label = DF_T_COMMAND_GROUP_MODIFIED, .name = DD_STR("group_modified"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_PIXELS] = {
		.id = DF_CMD_GROUP_PIXELS, .label = DF_T_COMMAND_GROUP_RESOLUTION, .name = DD_STR("group_pixels"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_PRESENCE] = {
		.id = DF_CMD_GROUP_PRESENCE, .label = DF_T_COMMAND_GROUP_PRESENCE, .name = DD_STR("group_presence"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_RATING] = {
		.id = DF_CMD_GROUP_RATING, .label = DF_T_COMMAND_GROUP_RATING, .name = DD_STR("group_rating"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_SHUFFLE] = {
		.id = DF_CMD_GROUP_SHUFFLE, .label = DF_T_COMMAND_GROUP_SHUFFLE, .name = DD_STR("group_shuffle"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_SIZE] = {
		.id = DF_CMD_GROUP_SIZE, .label = DF_T_COMMAND_GROUP_SIZE, .name = DD_STR("group_size"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_TOGGLE] = {
		.id = DF_CMD_GROUP_TOGGLE, .label = DF_T_COMMAND_TOGGLE_GROUP_BY, .name = DD_STR("group_toggle"),
		.keys = {UI_MOD_ALT | UI_KEY_DOWN}, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_GROUP_YEAR] = {
		.id = DF_CMD_GROUP_YEAR, .label = DF_T_COMMAND_GROUP_YEAR, .name = DD_STR("group_year"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_GROUP_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_IMPORT_ANALYZE] = {
		.id = DF_CMD_IMPORT_ANALYZE, .label = DF_T_ANALYZE, .name = DD_STR("import_analyze"),
		.icon = DF_ICON_REFRESH, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_IMPORT_RUN] = {
		.id = DF_CMD_IMPORT_RUN, .label = DF_T_COMMAND_IMPORT, .name = DD_STR("import_run"),
		.icon = DF_ICON_PLAY, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_LOCATE_RUN] = {
		.id = DF_CMD_LOCATE_RUN, .label = DF_T_COMMAND_LOCATE, .name = DD_STR("locate_run"),
		.icon = DF_ICON_PLAY, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_LOCATE_UNDO] = {
		.id = DF_CMD_LOCATE_UNDO, .label = DF_T_MENU_UNDO, .name = DD_STR("locate_undo"),
		.tip = DF_T_BULK_UNDO_INFO, .icon = DF_ICON_UNDO, .flags = UI_COMMAND_HIGHLIGHT | UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_INFO_NEW_VERSION] = {
		.id = DF_CMD_INFO_NEW_VERSION, .label = DF_T_COMMAND_NEW_VERSION, .name = DD_STR("info_new_version"),
		.tip = DF_T_UPDATE_AVAILABLE, .icon = DF_ICON_LIGHTBULB, .flags = UI_COMMAND_HIGHLIGHT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_REFUSED
	},
	[DF_CMD_INFO_CHECK_FOR_UPDATES] = {
		.id = DF_CMD_INFO_CHECK_FOR_UPDATES, .label = DF_T_COMMAND_CHECK_FOR_UPDATES,
		.name = DD_STR("info_check_for_updates"), .icon = DF_ICON_LIGHTBULB,
		.group = DF_CMD_GROUP_HELP, .tier = UI_AGENT_TIER_NETWORK
	},
	[DF_CMD_KEYBOARD] = {
		.id = DF_CMD_KEYBOARD, .label = DF_T_COMMAND_KEYBOARD, .name = DD_STR("keyboard"),
		.icon = DF_ICON_KEYBOARD, .keys = {UI_MOD_CTRL | UI_KEY_F1},
		.group = DF_CMD_GROUP_HELP, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_LABEL_APPROVED] = {
		.id = DF_CMD_LABEL_APPROVED, .label = DF_T_COMMAND_LABEL_APPROVED, .name = DD_STR("label_approved"),
		.icon = DF_ICON_CHECK, .keys = {'8'},
		.group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_LABEL_NONE] = {
		.id = DF_CMD_LABEL_NONE, .label = DF_T_COMMAND_LABEL_NONE, .name = DD_STR("label_none"),
		.group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_LABEL_REVIEW] = {
		.id = DF_CMD_LABEL_REVIEW, .label = DF_T_COMMAND_LABEL_REVIEW, .name = DD_STR("label_review"),
		.icon = DF_ICON_QUESTION, .keys = {'9'},
		.group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_LABEL_SECOND] = {
		.id = DF_CMD_LABEL_SECOND, .label = DF_T_COMMAND_LABEL_SECOND, .name = DD_STR("label_second"),
		.icon = DF_ICON_STAR, .keys = {'7'},
		.group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_LABEL_SELECT] = {
		.id = DF_CMD_LABEL_SELECT, .label = DF_T_COMMAND_LABEL_SELECT, .name = DD_STR("label_select"),
		.icon = DF_ICON_FLAG, .keys = {'6'},
		.group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_LABEL_TO_DO] = {
		.id = DF_CMD_LABEL_TO_DO, .label = DF_T_COMMAND_LABEL_TO_DO, .name = DD_STR("label_to_do"),
		.icon = DF_ICON_BULLET, .keys = {'P'},
		.group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_LARGE_FONT] = {
		.id = DF_CMD_LARGE_FONT, .label = DF_T_COMMAND_VIEW_LARGE_FONT, .name = DD_STR("large_font"),
		.flags = UI_COMMAND_CHECKABLE, .group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_DISPLAY_OPTIONS] = {
		.id = DF_CMD_MENU_DISPLAY_OPTIONS, .label = DF_T_COMMAND_DISPLAY_OPTIONS,
		.name = DD_STR("menu_display_options"), .group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_ZOOM] = {
		.id = DF_CMD_MENU_ZOOM, .label = DF_T_COMMAND_ZOOM_PRESETS, .name = DD_STR("menu_zoom"),
		.icon = DF_ICON_OVERVIEW, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_ZOOM_NAVIGATOR] = {
		.id = DF_CMD_MENU_ZOOM_NAVIGATOR, .label = DF_T_COMMAND_ZOOM_NAVIGATOR, .name = DD_STR("menu_zoom_navigator"),
		.icon = DF_ICON_OVERVIEW, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_GROUP] = {
		.id = DF_CMD_MENU_GROUP, .label = DF_T_COMMAND_MENU_GROUP_SORT, .name = DD_STR("menu_group"),
		.tip = DF_T_GROUP_SORT_TOOLTIP,
		.icon = DF_ICON_GROUP, .group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_GROUP_TOOLBAR] = {
		.id = DF_CMD_MENU_GROUP_TOOLBAR, .label = DF_T_COMMAND_VIEW_SORT, .name = DD_STR("menu_group_toolbar"),
		.icon = DF_ICON_GROUP, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_LANGUAGE] = {
		.id = DF_CMD_MENU_LANGUAGE, .label = DF_T_COMMAND_LANGUAGE, .name = DD_STR("menu_language"),
		.tip = DF_T_TOOLTIP_LANGUAGE, .icon = DF_ICON_LANGUAGE,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_MAIN] = {
		.id = DF_CMD_MENU_MAIN, .label = DF_T_COMMAND_VIEW_MENU, .name = DD_STR("menu_main"),
		.tip = DF_T_TOOLTIP_VIEW_MENU, .icon = DF_ICON_MORE,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_BAR_MORE] = {
		.id = DF_CMD_MENU_BAR_MORE, .label = DF_T_TOOLTIP_VIEW_MENU, .name = DD_STR("menu_bar_more"),
		.icon = DF_ICON_MORE, .group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_NAVIGATE] = {
		.id = DF_CMD_MENU_NAVIGATE, .label = DF_T_COMMAND_NAVIGATE, .name = DD_STR("menu_navigate"),
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_OPEN] = {
		.id = DF_CMD_MENU_OPEN, .label = DF_T_COMMAND_OPEN, .name = DD_STR("menu_open"),
		.tip = DF_T_TOOLTIP_OPEN, .icon = DF_ICON_OPEN_ONE, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_OPEN_STATUS] = {
		.id = DF_CMD_MENU_OPEN_STATUS, .label = DF_T_COMMAND_OPEN, .name = DD_STR("menu_open_status"),
		.tip = DF_T_TOOLTIP_OPEN, .icon = DF_ICON_OPEN_ONE, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_OPTIONS] = {
		.id = DF_CMD_MENU_OPTIONS, .label = DF_T_OPTIONS_TITLE, .name = DD_STR("menu_options"),
		.icon = DF_ICON_SETTINGS, .group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_PLAYBACK] = {
		.id = DF_CMD_MENU_PLAYBACK, .label = DF_T_COMMAND_PLAYBACK_TOOLBAR, .name = DD_STR("menu_playback"),
		.tip = DF_T_COMMAND_PLAYBACK_MENU, .icon = DF_ICON_MEDIA_OPTIONS, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_RATE_OR_LABEL] = {
		.id = DF_CMD_MENU_RATE_OR_LABEL, .label = DF_T_COMMAND_VIEW_RATE_LABEL, .name = DD_STR("menu_rate_or_label"),
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_RECENT_CHANGES] = {
		.id = DF_CMD_MENU_RECENT_CHANGES, .label = DF_T_COMMAND_RECENT_CHANGES,
		.name = DD_STR("menu_recent_changes"), .tip = DF_T_TOOLTIP_RECENT_CHANGES, .icon = DF_ICON_YESTERDAY,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_SELECT] = {
		.id = DF_CMD_MENU_SELECT, .label = DF_T_COMMAND_VIEW_SELECT, .name = DD_STR("menu_select"),
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_TOOLS] = {
		.id = DF_CMD_MENU_TOOLS, .label = DF_T_COMMAND_TOOLS, .name = DD_STR("menu_tools"),
		.tip = DF_T_TOOLTIP_TOOLS, .icon = DF_ICON_TOOLS,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_MENU_TOOLS_TOOLBAR] = {
		.id = DF_CMD_MENU_TOOLS_TOOLBAR, .label = DF_T_COMMAND_TOOLS, .name = DD_STR("menu_tools_toolbar"),
		.tip = DF_T_TOOLTIP_TOOLS, .icon = DF_ICON_TOOLS, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_OPTION_HIGHLIGHT_LARGE_ITEMS] = {
		.id = DF_CMD_OPTION_HIGHLIGHT_LARGE_ITEMS, .label = DF_T_COMMAND_HIGHLIGHT_LARGE_ITEMS,
		.name = DD_STR("option_highlight_large_items"), .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_OPTION_SCALE_UP] = {
		.id = DF_CMD_OPTION_SCALE_UP, .label = DF_T_COMMAND_SCALE_UP, .name = DD_STR("option_scale_up"),
		.tip = DF_T_TOOLTIP_SCALE_UP, .icon = DF_ICON_FIT,
		.keys = {UI_MOD_SHIFT | UI_MOD_CTRL | (UI_KEY_F1 + 10)}, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_OPTION_SHOW_ROTATED] = {
		.id = DF_CMD_OPTION_SHOW_ROTATED, .label = DF_T_ITEM_ORIENTED, .name = DD_STR("option_show_rotated"),
		.icon = DF_ICON_ORIENTATION, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_OPTION_TOGGLE_DETAILS] = {
		.id = DF_CMD_OPTION_TOGGLE_DETAILS, .label = DF_T_COMMAND_TOGGLE_DETAILS,
		.name = DD_STR("option_toggle_details"), .tip = DF_T_TOOLTIP_TOGGLE_DETAILS_ALL,
		.icon = DF_ICON_DETAILS, .keys = {'K'}, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_OPTION_TOGGLE_ITEM_SIZE] = {
		.id = DF_CMD_OPTION_TOGGLE_ITEM_SIZE, .label = DF_T_COMMAND_TOGGLE_ITEM_SIZE,
		.name = DD_STR("option_toggle_item_size"), .icon = DF_ICON_ZOOM_IN,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_OPTIONS] = {
		.id = DF_CMD_OPTIONS, .label = DF_T_OPTIONS_TITLE, .name = DD_STR("options"),
		.icon = DF_ICON_SETTINGS, .keys = {(UI_KEY_F1 + 5)},
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ, .role = UI_COMMAND_ROLE_SETTINGS
	},
	[DF_CMD_OPTIONS_CANCEL] = {
		.id = DF_CMD_OPTIONS_CANCEL, .label = DF_T_COMMAND_CANCEL_OPERATION, .name = DD_STR("options_cancel"),
		.icon = DF_ICON_CANCEL, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_OPTIONS_HELP] = {
		.id = DF_CMD_OPTIONS_HELP, .label = DF_T_COMMAND_OPTIONS_HELP, .name = DD_STR("options_help"),
		.icon = DF_ICON_QUESTION, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_LAUNCH
	},
	[DF_CMD_OPTIONS_SAVE] = {
		.id = DF_CMD_OPTIONS_SAVE, .label = DF_T_COMMAND_OPTIONS_SAVE, .name = DD_STR("options_save"),
		.icon = DF_ICON_SAVE, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_OPTIONS_SIDEBAR] = {
		.id = DF_CMD_OPTIONS_SIDEBAR, .label = DF_T_COMMAND_CUSTOMISE, .name = DD_STR("options_sidebar"),
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PIN_ITEM] = {
		.id = DF_CMD_PIN_ITEM, .label = DF_T_COMMAND_PIN, .name = DD_STR("pin_item"),
		.tip = DF_T_TOOLTIP_PIN, .icon = DF_ICON_PIN, .keys = {'A'}, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAY] = {
		.id = DF_CMD_PLAY, .label = DF_T_COMMAND_PLAY, .name = DD_STR("play"),
		.tip = DF_T_TOOLTIP_PLAY, .icon = DF_ICON_PLAY, .keys = {UI_KEY_SPACE}, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_AUTO_PLAY] = {
		.id = DF_CMD_PLAYBACK_AUTO_PLAY, .label = DF_T_COMMAND_AUTOPLAY, .name = DD_STR("playback_auto_play"),
		.icon = DF_ICON_PLAY, .keys = {UI_MOD_CTRL | (UI_KEY_F1 + 6)}, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_AUTO_ADVANCE] = {
		.id = DF_CMD_PLAYBACK_AUTO_ADVANCE, .label = DF_T_COMMAND_AUTO_ADVANCE,
		.name = DD_STR("playback_auto_advance"), .tip = DF_T_AUTO_ADVANCE_HELP, .icon = DF_ICON_NEXT_IMAGE,
		.flags = UI_COMMAND_CHECKABLE, .group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_LAST_PLAYED_POS] = {
		.id = DF_CMD_PLAYBACK_LAST_PLAYED_POS, .label = DF_T_COMMAND_LAST_PLAYED_POS,
		.name = DD_STR("playback_last_played_pos"), .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_MENU] = {
		.id = DF_CMD_PLAYBACK_MENU, .label = DF_T_COMMAND_PLAYBACK_MENU, .name = DD_STR("playback_menu"),
		.icon = DF_ICON_MEDIA_OPTIONS, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS] = {
		.id = DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS, .label = DF_T_COMMAND_OTHER_SCREEN_CAPTIONS,
		.name = DD_STR("playback_other_screen_captions"), .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_REPEAT_ALL] = {
		.id = DF_CMD_PLAYBACK_REPEAT_ALL, .label = DF_T_COMMAND_REPEAT_ALL, .name = DD_STR("playback_repeat_all"),
		.tip = DF_T_REPEAT_HELP, .icon = DF_ICON_REPEAT_ALL, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_REPEAT_NONE] = {
		.id = DF_CMD_PLAYBACK_REPEAT_NONE, .label = DF_T_COMMAND_REPEAT_NONE, .name = DD_STR("playback_repeat_none"),
		.tip = DF_T_REPEAT_OFF_HELP, .icon = DF_ICON_REPEAT_NONE, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_REPEAT_ONE] = {
		.id = DF_CMD_PLAYBACK_REPEAT_ONE, .label = DF_T_COMMAND_REPEAT_ONE, .name = DD_STR("playback_repeat_one"),
		.tip = DF_T_REPEAT_ONE_HELP, .icon = DF_ICON_REPEAT_ONE, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_SEEK_BACK] = {
		.id = DF_CMD_PLAYBACK_SEEK_BACK, .label = DF_T_COMMAND_SEEK_BACK, .name = DD_STR("playback_seek_back"),
		.keys = {UI_KEY_COMMA}, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_SEEK_FORWARD] = {
		.id = DF_CMD_PLAYBACK_SEEK_FORWARD, .label = DF_T_COMMAND_SEEK_FORWARD,
		.name = DD_STR("playback_seek_forward"), .keys = {UI_KEY_PERIOD},
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_VOLUME_TOGGLE] = {
		.id = DF_CMD_PLAYBACK_VOLUME_TOGGLE, .label = DF_T_COMMAND_TOGGLE_VOLUME,
		.name = DD_STR("playback_volume_toggle"), .icon = DF_ICON_VOLUME3, .keys = {(UI_KEY_F1 + 6)},
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_VOLUME0] = {
		.id = DF_CMD_PLAYBACK_VOLUME0, .label = DF_T_COMMAND_VOLUME0, .name = DD_STR("playback_volume0"),
		.icon = DF_ICON_MUTE, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_VOLUME100] = {
		.id = DF_CMD_PLAYBACK_VOLUME100, .label = DF_T_COMMAND_VOLUME100, .name = DD_STR("playback_volume100"),
		.icon = DF_ICON_VOLUME3, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_VOLUME200] = {
		.id = DF_CMD_PLAYBACK_VOLUME200, .label = DF_T_COMMAND_VOLUME200, .name = DD_STR("playback_volume200"),
		.icon = DF_ICON_VOLUME3, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_VOLUME25] = {
		.id = DF_CMD_PLAYBACK_VOLUME25, .label = DF_T_COMMAND_VOLUME25, .name = DD_STR("playback_volume25"),
		.icon = DF_ICON_VOLUME0, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_VOLUME50] = {
		.id = DF_CMD_PLAYBACK_VOLUME50, .label = DF_T_COMMAND_VOLUME50, .name = DD_STR("playback_volume50"),
		.icon = DF_ICON_VOLUME1, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PLAYBACK_VOLUME75] = {
		.id = DF_CMD_PLAYBACK_VOLUME75, .label = DF_T_COMMAND_VOLUME75, .name = DD_STR("playback_volume75"),
		.icon = DF_ICON_VOLUME2, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_PRINT] = {
		.id = DF_CMD_PRINT, .label = DF_T_COMMAND_PRINT, .name = DD_STR("print"),
		.icon = DF_ICON_PRINT, .group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_RATE_1] = {
		.id = DF_CMD_RATE_1, .label = DF_T_COMMAND_RATE_1, .name = DD_STR("rate_1"),
		.keys = {'1'}, .group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_RATE_2] = {
		.id = DF_CMD_RATE_2, .label = DF_T_COMMAND_RATE_2, .name = DD_STR("rate_2"),
		.keys = {'2'}, .group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_RATE_3] = {
		.id = DF_CMD_RATE_3, .label = DF_T_COMMAND_RATE_3, .name = DD_STR("rate_3"),
		.keys = {'3'}, .group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_RATE_4] = {
		.id = DF_CMD_RATE_4, .label = DF_T_COMMAND_RATE_4, .name = DD_STR("rate_4"),
		.keys = {'4'}, .group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_RATE_5] = {
		.id = DF_CMD_RATE_5, .label = DF_T_COMMAND_RATE_5, .name = DD_STR("rate_5"),
		.keys = {'5'}, .group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_RATE_NONE] = {
		.id = DF_CMD_RATE_NONE, .label = DF_T_COMMAND_RATE_0, .name = DD_STR("rate_none"),
		.keys = {'0'}, .group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_RATE_REJECTED] = {
		.id = DF_CMD_RATE_REJECTED, .label = DF_T_COMMAND_RATE_REJECTED, .name = DD_STR("rate_rejected"),
		.icon = DF_ICON_CANCEL, .keys = {UI_MOD_ALT | UI_KEY_DELETE, 'M'},
		.group = DF_CMD_GROUP_RATE_FLAG, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_REFRESH] = {
		.id = DF_CMD_REFRESH, .label = DF_T_COMMAND_REFRESH, .name = DD_STR("refresh"),
		.icon = DF_ICON_REFRESH, .keys = {(UI_KEY_F1 + 4)},
		.group = DF_CMD_GROUP_NAVIGATION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_REPEAT_TOGGLE] = {
		.id = DF_CMD_REPEAT_TOGGLE, .label = DF_T_COMMAND_REPEAT_TOGGLE, .name = DD_STR("repeat_toggle"),
		.icon = DF_ICON_REPEAT_ALL, .keys = {UI_MOD_CTRL | 'L'},
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SEARCH_RELATED] = {
		.id = DF_CMD_SEARCH_RELATED, .label = DF_T_COMMAND_RELATED, .name = DD_STR("search_related"),
		.tip = DF_T_TOOLTIP_RELATED, .icon = DF_ICON_COMPARE, .keys = {'R'},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SELECT_ALL] = {
		.id = DF_CMD_SELECT_ALL, .label = DF_T_COMMAND_SELECT_ALL, .name = DD_STR("select_all"),
		.keys = {UI_MOD_CTRL | 'A'}, .group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SELECT_INVERT] = {
		.id = DF_CMD_SELECT_INVERT, .label = DF_T_COMMAND_SELECT_INVERT, .name = DD_STR("select_invert"),
		.keys = {UI_MOD_CTRL | 'D'}, .group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SELECT_NOTHING] = {
		.id = DF_CMD_SELECT_NOTHING, .label = DF_T_COMMAND_SELECT_NOTHING, .name = DD_STR("select_nothing"),
		.keys = {UI_MOD_CTRL | 'U'}, .group = DF_CMD_GROUP_SELECTION, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SHOW_RAW_NOW] = {
		.id = DF_CMD_SHOW_RAW_NOW, .label = DF_T_SHOW_RAW_NOW, .name = DD_STR("show_raw_now"),
		.icon = DF_ICON_PREVIEW, .group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SHOW_RAW_PREVIEW] = {
		.id = DF_CMD_SHOW_RAW_PREVIEW, .label = DF_T_PREVIEW_SHOW_PREVIEW, .name = DD_STR("show_raw_preview"),
		.icon = DF_ICON_PREVIEW, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SLIDESHOW] = {
		.id = DF_CMD_SLIDESHOW, .label = DF_T_COMMAND_SLIDESHOW, .name = DD_STR("slideshow"),
		.tip = DF_T_TOOLTIP_SLIDESHOW, .icon = DF_ICON_SLIDESHOW, .keys = {UI_MOD_SHIFT | UI_KEY_SPACE},
		.flags = UI_COMMAND_CHECKABLE, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_DATE_CREATED] = {
		.id = DF_CMD_SORT_DATE_CREATED, .label = DF_T_COMMAND_SORT_DATE_CREATED,
		.name = DD_STR("sort_date_created"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_SORT_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_DATE_ORIGINAL] = {
		.id = DF_CMD_SORT_DATE_ORIGINAL, .label = DF_T_COMMAND_SORT_DATE_ORIGINAL,
		.name = DD_STR("sort_date_original"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_SORT_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_DATE_MODIFIED] = {
		.id = DF_CMD_SORT_DATE_MODIFIED, .label = DF_T_COMMAND_SORT_DATE_MODIFIED,
		.name = DD_STR("sort_date_modified"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_SORT_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_DATES_ASCENDING] = {
		.id = DF_CMD_SORT_DATES_ASCENDING, .label = DF_T_COMMAND_SORT_DATES_ASCENDING,
		.name = DD_STR("sort_dates_ascending"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_DATES_DESCENDING] = {
		.id = DF_CMD_SORT_DATES_DESCENDING, .label = DF_T_COMMAND_SORT_DATES_DESCENDING,
		.name = DD_STR("sort_dates_descending"), .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_DEF] = {
		.id = DF_CMD_SORT_DEF, .label = DF_T_COMMAND_SORT_DEF, .name = DD_STR("sort_def"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_SORT_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_NAME] = {
		.id = DF_CMD_SORT_NAME, .label = DF_T_COMMAND_SORT_NAME, .name = DD_STR("sort_name"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_SORT_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_NAMES_ASCENDING] = {
		.id = DF_CMD_SORT_NAMES_ASCENDING, .label = DF_T_COMMAND_SORT_NAMES_ASCENDING,
		.name = DD_STR("sort_names_ascending"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_NAMES_DESCENDING] = {
		.id = DF_CMD_SORT_NAMES_DESCENDING, .label = DF_T_COMMAND_SORT_NAMES_DESCENDING,
		.name = DD_STR("sort_names_descending"), .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_SIZE] = {
		.id = DF_CMD_SORT_SIZE, .label = DF_T_COMMAND_SORT_SIZE, .name = DD_STR("sort_size"),
		.flags = UI_COMMAND_RADIO, .group = DF_CMD_GROUP_SORT_BY, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_SIZES_ASCENDING] = {
		.id = DF_CMD_SORT_SIZES_ASCENDING, .label = DF_T_COMMAND_SORT_SIZES_ASCENDING,
		.name = DD_STR("sort_sizes_ascending"), .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SORT_SIZES_DESCENDING] = {
		.id = DF_CMD_SORT_SIZES_DESCENDING, .label = DF_T_COMMAND_SORT_SIZES_DESCENDING,
		.name = DD_STR("sort_sizes_descending"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SYNC_ANALYZE] = {
		.id = DF_CMD_SYNC_ANALYZE, .label = DF_T_ANALYZE, .name = DD_STR("sync_analyze"),
		.icon = DF_ICON_REFRESH, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_SYNC_RUN] = {
		.id = DF_CMD_SYNC_RUN, .label = DF_T_COMMAND_SYNC, .name = DD_STR("sync_run"),
		.icon = DF_ICON_PLAY, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TAGS_RUN] = {
		.id = DF_CMD_TAGS_RUN, .label = DF_T_COMMAND_APPLY_TAGS, .name = DD_STR("tags_run"),
		.icon = DF_ICON_TAG, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TAGS_UNDO] = {
		.id = DF_CMD_TAGS_UNDO, .label = DF_T_MENU_UNDO, .name = DD_STR("tags_undo"),
		.tip = DF_T_BULK_UNDO_INFO, .icon = DF_ICON_UNDO, .flags = UI_COMMAND_HIGHLIGHT | UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_ADJUST_DATE] = {
		.id = DF_CMD_TOOL_ADJUST_DATE, .label = DF_T_COMMAND_ADJUST_DATE, .name = DD_STR("tool_adjust_date"),
		.icon = DF_ICON_TIME, .keys = {UI_MOD_SHIFT | UI_MOD_CTRL | 'D'},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_BURN] = {
		.id = DF_CMD_TOOL_BURN, .label = DF_T_COMMAND_BURN, .name = DD_STR("tool_burn"),
		.icon = DF_ICON_DISK, .group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_CONVERT] = {
		.id = DF_CMD_TOOL_CONVERT, .label = DF_T_COMMAND_CONVERT_OR_RESIZE, .name = DD_STR("tool_convert"),
		.icon = DF_ICON_CONVERT, .keys = {UI_MOD_CTRL | (UI_KEY_F1 + 7)},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_COPY_TO_FOLDER] = {
		.id = DF_CMD_TOOL_COPY_TO_FOLDER, .label = DF_T_COMMAND_COPY, .name = DD_STR("tool_copy_to_folder"),
		.icon = DF_ICON_COPY_TO_FOLDER, .keys = {UI_MOD_SHIFT | UI_MOD_CTRL | 'C'},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_DELETE] = {
		.id = DF_CMD_TOOL_DELETE, .label = DF_T_COMMAND_DELETE, .name = DD_STR("tool_delete"),
		.icon = DF_ICON_DEL, .keys = {UI_KEY_DELETE},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_DESKTOP_BACKGROUND] = {
		.id = DF_CMD_TOOL_DESKTOP_BACKGROUND, .label = DF_T_COMMAND_DESKTOP_BACKGROUND,
		.name = DD_STR("tool_desktop_background"), .icon = DF_ICON_WALLPAPER,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_EDIT] = {
		.id = DF_CMD_TOOL_EDIT, .label = DF_T_COMMAND_EDIT, .name = DD_STR("tool_edit"),
		.tip = DF_T_TOOLTIP_EDIT1, .icon = DF_ICON_EDIT, .keys = {'E'},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_EDIT_DESCRIPTION] = {
		.id = DF_CMD_TOOL_EDIT_DESCRIPTION, .label = DF_T_COMMAND_EDIT_METADATA,
		.name = DD_STR("tool_edit_description"), .icon = DF_ICON_EDIT_METADATA,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_EDIT_METADATA] = {
		.id = DF_CMD_TOOL_EDIT_METADATA, .label = DF_T_COMMAND_EDIT_METADATA, .name = DD_STR("tool_edit_metadata"),
		.icon = DF_ICON_EDIT_METADATA, .keys = {UI_MOD_CTRL | 'E'},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_EJECT] = {
		.id = DF_CMD_TOOL_EJECT, .label = DF_T_COMMAND_EJECT, .name = DD_STR("tool_eject"),
		.icon = DF_ICON_EJECT, .keys = {UI_MOD_SHIFT | UI_MOD_CTRL | 'E'},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_FILE_PROPERTIES] = {
		.id = DF_CMD_TOOL_FILE_PROPERTIES, .label = DF_T_COMMAND_FILE_PROPERTIES,
		.name = DD_STR("tool_file_properties"), .icon = DF_ICON_DOCUMENT_INFORMATION,
		.keys = {UI_MOD_SHIFT | UI_MOD_CTRL | UI_KEY_ENTER},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_IMPORT] = {
		.id = DF_CMD_TOOL_IMPORT, .label = DF_T_COMMAND_IMPORT, .name = DD_STR("tool_import"),
		.icon = DF_ICON_IMPORT, .keys = {(UI_KEY_F1 + 8)},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_LOCATE] = {
		.id = DF_CMD_TOOL_LOCATE, .label = DF_T_COMMAND_LOCATE, .name = DD_STR("tool_locate"),
		.icon = DF_ICON_LOCATION, .keys = {'L'},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_MOVE_TO_FOLDER] = {
		.id = DF_CMD_TOOL_MOVE_TO_FOLDER, .label = DF_T_COMMAND_MOVE, .name = DD_STR("tool_move_to_folder"),
		.icon = DF_ICON_MOVE_TO_FOLDER, .keys = {UI_MOD_SHIFT | UI_MOD_CTRL | 'X'},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_MOVIE] = {
		.id = DF_CMD_TOOL_MOVIE, .label = DF_T_COMMAND_MOVIE, .name = DD_STR("tool_movie"),
		.tip = DF_T_TOOLTIP_MOVIE, .icon = DF_ICON_VIDEO,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_MOVIE_ADD] = {
		.id = DF_CMD_TOOL_MOVIE_ADD, .label = DF_T_COMMAND_MOVIE_ADD, .name = DD_STR("tool_movie_add"),
		.icon = DF_ICON_ADD, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_MOVIE_ADD_TEXT] = {
		.id = DF_CMD_TOOL_MOVIE_ADD_TEXT, .label = DF_T_COMMAND_MOVIE_ADD_TEXT,
		.name = DD_STR("tool_movie_add_text"), .tip = DF_T_TOOLTIP_MOVIE_ADD_TEXT,
		.icon = DF_ICON_RENAME, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_MOVIE_OPEN] = {
		.id = DF_CMD_TOOL_MOVIE_OPEN, .label = DF_T_COMMAND_MOVIE_OPEN, .name = DD_STR("tool_movie_open"),
		.icon = DF_ICON_FOLDER, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_MOVIE_RELINK] = {
		.id = DF_CMD_TOOL_MOVIE_RELINK, .label = DF_T_COMMAND_MOVIE_RELINK, .name = DD_STR("tool_movie_relink"),
		.tip = DF_T_TOOLTIP_MOVIE_RELINK, .icon = DF_ICON_LINK, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_MOVIE_REMOVE] = {
		.id = DF_CMD_TOOL_MOVIE_REMOVE, .label = DF_T_COMMAND_MOVIE_REMOVE, .name = DD_STR("tool_movie_remove"),
		.icon = DF_ICON_DEL, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_MOVIE_RENDER] = {
		.id = DF_CMD_TOOL_MOVIE_RENDER, .label = DF_T_COMMAND_MOVIE_RENDER, .name = DD_STR("tool_movie_render"),
		.tip = DF_T_TOOLTIP_MOVIE_RENDER, .icon = DF_ICON_MOVIES, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_MOVIE_SAVE] = {
		.id = DF_CMD_TOOL_MOVIE_SAVE, .label = DF_T_COMMAND_MOVIE_SAVE, .name = DD_STR("tool_movie_save"),
		.icon = DF_ICON_SAVE, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_MOVIE_SELECT_ALL] = {
		.id = DF_CMD_TOOL_MOVIE_SELECT_ALL, .label = DF_T_COMMAND_SELECT_ALL,
		.name = DD_STR("tool_movie_select_all"), .group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_MOVIE_SEND_TO_END] = {
		.id = DF_CMD_TOOL_MOVIE_SEND_TO_END, .label = DF_T_COMMAND_MOVIE_SEND_TO_END,
		.name = DD_STR("tool_movie_send_to_end"), .icon = DF_ICON_RIGHT,
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_NEW_FOLDER] = {
		.id = DF_CMD_TOOL_NEW_FOLDER, .label = DF_T_COMMAND_NEW_FOLDER, .name = DD_STR("tool_new_folder"),
		.icon = DF_ICON_NEW_FOLDER, .keys = {UI_MOD_CTRL | 'N'},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_OPEN_WITH] = {
		.id = DF_CMD_TOOL_OPEN_WITH, .label = DF_T_COMMAND_OPEN_WITH, .name = DD_STR("tool_open_with"),
		.icon = DF_ICON_OPEN_ONE, .keys = {UI_MOD_CTRL | UI_KEY_ENTER},
		.group = DF_CMD_GROUP_OPEN, .tier = UI_AGENT_TIER_LAUNCH
	},
	[DF_CMD_TOOL_REFRESH] = {
		.id = DF_CMD_TOOL_REFRESH, .label = DF_T_COMMAND_REFRESH, .name = DD_STR("tool_refresh"),
		.icon = DF_ICON_REFRESH, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_RENAME] = {
		.id = DF_CMD_TOOL_RENAME, .label = DF_T_COMMAND_RENAME, .name = DD_STR("tool_rename"),
		.icon = DF_ICON_RENAME, .keys = {(UI_KEY_F1 + 1)},
		.group = DF_CMD_GROUP_FILE_MANAGEMENT, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_ROTATE_ANTICLOCKWISE] = {
		.id = DF_CMD_TOOL_ROTATE_ANTICLOCKWISE, .label = DF_T_COMMAND_ROTATE_ANTICLOCKWISE,
		.name = DD_STR("tool_rotate_anticlockwise"), .icon = DF_ICON_ROTATE_ANTICLOCKWISE,
		.keys = {UI_KEY_LEFT_BRACKET}, .group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_ROTATE_CLOCKWISE] = {
		.id = DF_CMD_TOOL_ROTATE_CLOCKWISE, .label = DF_T_COMMAND_ROTATE_CLOCKWISE,
		.name = DD_STR("tool_rotate_clockwise"), .icon = DF_ICON_ROTATE_CLOCKWISE,
		.keys = {UI_KEY_RIGHT_BRACKET}, .group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_ROTATE_RESET] = {
		.id = DF_CMD_TOOL_ROTATE_RESET, .label = DF_T_COMMAND_ROTATE_RESET, .name = DD_STR("tool_rotate_reset"),
		.tip = DF_T_TOOLTIP_ROTATE_RESET, .icon = DF_ICON_UNDO,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_RUN] = {
		.id = DF_CMD_TOOL_RUN, .label = DF_T_COMMAND_RENAME_FILES, .name = DD_STR("tool_run"),
		.icon = DF_ICON_PLAY, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_SAVE_CURRENT_VIDEO_FRAME] = {
		.id = DF_CMD_TOOL_SAVE_CURRENT_VIDEO_FRAME, .label = DF_T_COMMAND_CAPTURE,
		.name = DD_STR("tool_save_current_video_frame"), .icon = DF_ICON_PHOTO, .keys = {UI_MOD_CTRL | 'S'},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_SCAN] = {
		.id = DF_CMD_TOOL_SCAN, .label = DF_T_COMMAND_SCAN, .name = DD_STR("tool_scan"),
		.icon = DF_ICON_SCANNER, .group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_REFUSED
	},
	[DF_CMD_TOOL_SHARE] = {
		.id = DF_CMD_TOOL_SHARE, .label = DF_T_COMMAND_SHARE, .name = DD_STR("tool_share"),
		.icon = DF_ICON_SHARE, .keys = {(UI_KEY_F1 + 9)},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_WRITE
	},
	[DF_CMD_TOOL_SYNC] = {
		.id = DF_CMD_TOOL_SYNC, .label = DF_T_COMMAND_SYNC, .name = DD_STR("tool_sync"),
		.icon = DF_ICON_SYNC, .keys = {UI_MOD_SHIFT | UI_MOD_CTRL | (UI_KEY_F1 + 8)},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_TOOL_TAG] = {
		.id = DF_CMD_TOOL_TAG, .label = DF_T_PROP_NAME_TAG, .name = DD_STR("tool_tag"),
		.tip = DF_T_TOOLTIP_TAG_WITH, .icon = DF_ICON_TAG, .keys = {'T'},
		.group = DF_CMD_GROUP_TOOLS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VERBOSE_METADATA] = {
		.id = DF_CMD_VERBOSE_METADATA, .label = DF_T_SHOW_VERBOSE_METADATA, .name = DD_STR("verbose_metadata"),
		.icon = DF_ICON_VERBOSE_METADATA, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_CANCEL] = {
		.id = DF_CMD_VIEW_CANCEL, .label = DF_T_COMMAND_CANCEL_OPERATION, .name = DD_STR("view_cancel"),
		.icon = DF_ICON_CANCEL, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_CLOSE] = {
		.id = DF_CMD_VIEW_CLOSE, .label = DF_T_COMMAND_CLOSE, .name = DD_STR("view_close"),
		.icon = DF_ICON_CLOSE, .keys = {UI_MOD_CTRL | (UI_KEY_F1 + 3)}, .flags = UI_COMMAND_TEXT,
		.group = DF_CMD_GROUP_NONE, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_FAVORITE_TAGS] = {
		.id = DF_CMD_VIEW_FAVORITE_TAGS, .label = DF_T_COMMAND_FAVORITE_TAGS, .name = DD_STR("view_favorite_tags"),
		.icon = DF_ICON_TAG, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_FULLSCREEN] = {
		.id = DF_CMD_VIEW_FULLSCREEN, .label = DF_T_COMMAND_FULLSCREEN, .name = DD_STR("view_fullscreen"),
		.tip = DF_T_TOOLTIP_FULLSCREEN, .icon = DF_ICON_FULLSCREEN,
		.keys = {(UI_KEY_F1 + 10), UI_MOD_SHIFT | UI_MOD_CTRL | UI_KEY_SPACE}, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_HELP] = {
		.id = DF_CMD_VIEW_HELP, .label = DF_T_COMMAND_VIEW_HELP, .name = DD_STR("view_help"),
		.icon = DF_ICON_QUESTION, .keys = {UI_KEY_F1},
		.group = DF_CMD_GROUP_HELP, .tier = UI_AGENT_TIER_LAUNCH, .role = UI_COMMAND_ROLE_ABOUT
	},
	[DF_CMD_VIEW_ITEMS] = {
		.id = DF_CMD_VIEW_ITEMS, .label = DF_T_COMMAND_VIEW_ITEMS, .name = DD_STR("view_items"),
		.icon = DF_ICON_ITEMS, .keys = {UI_MOD_SHIFT | UI_MOD_CTRL | 'N'}, .flags = UI_COMMAND_CHECKABLE,
		.group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_MAXIMIZE] = {
		.id = DF_CMD_VIEW_MAXIMIZE, .label = DF_T_COMMAND_MAXIMIZE, .name = DD_STR("view_maximize"),
		.icon = DF_ICON_MAXIMIZE, .group = DF_CMD_GROUP_HELP, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_MINIMIZE] = {
		.id = DF_CMD_VIEW_MINIMIZE, .label = DF_T_COMMAND_MINIMIZE, .name = DD_STR("view_minimize"),
		.icon = DF_ICON_MINIMIZE, .group = DF_CMD_GROUP_HELP, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_RESTORE] = {
		.id = DF_CMD_VIEW_RESTORE, .label = DF_T_COMMAND_RESTORE, .name = DD_STR("view_restore"),
		.icon = DF_ICON_RESTORE, .group = DF_CMD_GROUP_HELP, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_SHOW_SIDEBAR] = {
		.id = DF_CMD_VIEW_SHOW_SIDEBAR, .label = DF_T_COMMAND_NAV_BAR, .name = DD_STR("view_show_sidebar"),
		.tip = DF_T_TOOLTIP_NAV_BAR, .icon = DF_ICON_NAVIGATION, .keys = {UI_MOD_SHIFT | (UI_KEY_F1 + 3)},
		.flags = UI_COMMAND_CHECKABLE, .group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_OTHER_SCREEN] = {
		.id = DF_CMD_VIEW_OTHER_SCREEN, .label = DF_T_COMMAND_OTHER_SCREEN, .name = DD_STR("view_other_screen"),
		.tip = DF_T_TOOLTIP_OTHER_SCREEN, .icon = DF_ICON_OTHER_SCREEN, .keys = {UI_MOD_SHIFT | (UI_KEY_F1 + 10)},
		.flags = UI_COMMAND_CHECKABLE, .group = DF_CMD_GROUP_OPTIONS, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM] = {
		.id = DF_CMD_VIEW_ZOOM, .label = DF_T_COMMAND_ZOOM, .name = DD_STR("view_zoom"),
		.icon = DF_ICON_ZOOM_IN, .keys = {'Z'},
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_FIT] = {
		.id = DF_CMD_VIEW_ZOOM_FIT, .label = DF_T_COMMAND_ZOOM_FIT, .name = DD_STR("view_zoom_fit"),
		.icon = DF_ICON_FIT, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_FIT_WIDTH] = {
		.id = DF_CMD_VIEW_ZOOM_FIT_WIDTH, .label = DF_T_COMMAND_ZOOM_FIT_WIDTH,
		.name = DD_STR("view_zoom_fit_width"), .icon = DF_ICON_FIT, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_FILL] = {
		.id = DF_CMD_VIEW_ZOOM_FILL, .label = DF_T_COMMAND_ZOOM_FILL, .name = DD_STR("view_zoom_fill"),
		.icon = DF_ICON_FIT, .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_TOGGLE_FIT] = {
		.id = DF_CMD_VIEW_ZOOM_TOGGLE_FIT, .label = DF_T_COMMAND_ZOOM_FIT, .name = DD_STR("view_zoom_toggle_fit"),
		.icon = DF_ICON_FIT, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_IN] = {
		.id = DF_CMD_VIEW_ZOOM_IN, .label = DF_T_COMMAND_ZOOM_IN, .name = DD_STR("view_zoom_in"),
		.icon = DF_ICON_ZOOM_IN, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_PANE_FLIP] = {
		.id = DF_CMD_VIEW_ZOOM_PANE_FLIP, .label = DF_T_COMMAND_ZOOM_FLIP, .name = DD_STR("view_zoom_pane_flip"),
		.icon = DF_ICON_SWAP, .keys = {UI_KEY_TAB},
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_OUT] = {
		.id = DF_CMD_VIEW_ZOOM_OUT, .label = DF_T_COMMAND_ZOOM_OUT, .name = DD_STR("view_zoom_out"),
		.icon = DF_ICON_ZOOM_OUT, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_100] = {
		.id = DF_CMD_VIEW_ZOOM_100, .label = DF_T_COMMAND_ZOOM_100, .name = DD_STR("view_zoom_100"),
		.icon = DF_ICON_ONE_TO_ONE, .group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_NAVIGATOR_AUTO_HIDE] = {
		.id = DF_CMD_VIEW_ZOOM_NAVIGATOR_AUTO_HIDE, .label = DF_T_COMMAND_ZOOM_NAVIGATOR_AUTO_HIDE,
		.name = DD_STR("view_zoom_navigator_auto_hide"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	},
	[DF_CMD_VIEW_ZOOM_NAVIGATOR_OFF] = {
		.id = DF_CMD_VIEW_ZOOM_NAVIGATOR_OFF, .label = DF_T_COMMAND_ZOOM_NAVIGATOR_OFF,
		.name = DD_STR("view_zoom_navigator_off"), .flags = UI_COMMAND_RADIO,
		.group = DF_CMD_GROUP_MEDIA_PLAYBACK, .tier = UI_AGENT_TIER_READ
	}
};

_Static_assert(sizeof cmd_table / sizeof cmd_table[0] == DF_COMMAND_COUNT, "cmd_table count mismatch");

/* ---- Menus --------------------------------------------------------------------------------------------------- */

static const ui_menu_entry menu_main_entries[] = {
	{.command = DF_CMD_VIEW_FULLSCREEN},
	{.command = DF_CMD_VIEW_OTHER_SCREEN},
	{.command = DF_CMD_PLAY},
	{.command = DF_CMD_SLIDESHOW},
	{.command = DF_CMD_BROWSE_SEARCH},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_NAVIGATE},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_OPEN},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_TOOLS},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_RATE_OR_LABEL},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_SELECT},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_GROUP},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_OPTIONS},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_TOOL_IMPORT},
	{.command = DF_CMD_TOOL_SYNC},
	{.command = DF_CMD_TOOL_SCAN},
	{.command = DF_CMD_REFRESH},
	{.command = DF_CMD_TOOL_NEW_FOLDER},
	{.command = DF_CMD_FAVORITE},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_EDIT_CUT},
	{.command = DF_CMD_EDIT_COPY},
	{.command = DF_CMD_EDIT_PASTE},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_KEYBOARD},
	{.command = DF_CMD_VIEW_HELP},
	{.command = DF_CMD_INFO_NEW_VERSION},
	{.command = DF_CMD_INFO_CHECK_FOR_UPDATES},
	{.command = DF_CMD_EXIT},
};

static const ui_menu_entry menu_items_entries[] = {
	{.command = DF_CMD_EDIT_CUT},
	{.command = DF_CMD_EDIT_COPY},
	{.command = DF_CMD_EDIT_PASTE},
	{.command = DF_CMD_TOOL_RENAME},
	{.command = DF_CMD_TOOL_DELETE},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_NAVIGATE},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_OPEN},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_TOOLS},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_RATE_OR_LABEL},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_SELECT},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_GROUP},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_DISPLAY_OPTIONS},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_TOOL_COPY_TO_FOLDER},
	{.command = DF_CMD_TOOL_MOVE_TO_FOLDER},
	{.command = DF_CMD_EDIT_COPY_ITEM_PATH},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_REFRESH},
	{.command = DF_CMD_TOOL_NEW_FOLDER},
};

static const ui_menu_entry menu_items_space_entries[] = {
	{.command = DF_CMD_EDIT_PASTE},
	{.command = DF_CMD_TOOL_NEW_FOLDER},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_NAVIGATE},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_SELECT},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_GROUP},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_DISPLAY_OPTIONS},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_REFRESH},
};

static const ui_menu_entry menu_media_entries[] = {
	{.command = DF_CMD_EDIT_CUT},
	{.command = DF_CMD_EDIT_COPY},
	{.command = DF_CMD_TOOL_RENAME},
	{.command = DF_CMD_TOOL_DELETE},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_PLAY},
	{.command = DF_CMD_SLIDESHOW},
	{.command = DF_CMD_VIEW_FULLSCREEN},
	{.command = DF_CMD_VIEW_OTHER_SCREEN},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_BROWSE_PREVIOUS_ITEM},
	{.command = DF_CMD_BROWSE_NEXT_ITEM},
	{.command = DF_CMD_BROWSE_PREVIOUS_GROUP},
	{.command = DF_CMD_BROWSE_NEXT_GROUP},
	{.command = DF_CMD_EXPLORE_ITEM},
	{.command = DF_CMD_FACE_NAME_PICTURE},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_ZOOM},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_OPEN},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_TOOLS},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_RATE_OR_LABEL},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_PLAYBACK},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_DISPLAY_OPTIONS},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_TOOL_COPY_TO_FOLDER},
	{.command = DF_CMD_TOOL_MOVE_TO_FOLDER},
	{.command = DF_CMD_EDIT_COPY_ITEM_PATH},
};

static const ui_menu_entry menu_media_details_entries[] = {
	{.command = DF_CMD_EDIT_CUT},
	{.command = DF_CMD_EDIT_COPY},
	{.command = DF_CMD_TOOL_RENAME},
	{.command = DF_CMD_TOOL_DELETE},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_TOOL_EDIT_METADATA},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_RATE_OR_LABEL},
	{.command = DF_CMD_VERBOSE_METADATA},
	{.command = DF_CMD_EXPLORE_ITEM},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_OPEN},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_TOOLS},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_TOOL_COPY_TO_FOLDER},
	{.command = DF_CMD_TOOL_MOVE_TO_FOLDER},
	{.command = DF_CMD_EDIT_COPY_ITEM_PATH},
	{.command = DF_CMD_TOOL_FILE_PROPERTIES},
};

static const ui_menu_entry menu_sidebar_entries[] = {
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_SIDEBAR_ROWS},
	{.command = DF_CMD_REFRESH},
	{.command = DF_CMD_TOOL_EJECT},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_OPTIONS_SIDEBAR},
	{.command = DF_CMD_OPTIONS},
	{.command = DF_CMD_FAVORITE_TAGS},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_VIEW_SHOW_SIDEBAR},
	{.command = DF_CMD_VIEW_FAVORITE_TAGS},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_LARGE_FONT},
};

static const ui_menu_entry menu_commands_entries[] = {
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_COMMANDS},
};

static const ui_menu_entry menu_group_entries[] = {
	{.command = DF_CMD_GROUP_ALBUM},
	{.command = DF_CMD_GROUP_YEAR},
	{.command = DF_CMD_GROUP_ARTIST},
	{.command = DF_CMD_GROUP_GENRE},
	{.command = DF_CMD_GROUP_ASPECT_RATIO},
	{.command = DF_CMD_GROUP_CAMERA},
	{.command = DF_CMD_GROUP_CREATED},
	{.command = DF_CMD_GROUP_ORIGINAL},
	{.command = DF_CMD_GROUP_MODIFIED},
	{.command = DF_CMD_GROUP_EXTENSION},
	{.command = DF_CMD_GROUP_FILE_TYPE},
	{.command = DF_CMD_GROUP_LOCATION},
	{.command = DF_CMD_GROUP_PIXELS},
	{.command = DF_CMD_GROUP_PRESENCE},
	{.command = DF_CMD_GROUP_RATING},
	{.command = DF_CMD_GROUP_SIZE},
	{.command = DF_CMD_GROUP_FOLDER},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_SORT_DEF},
	{.command = DF_CMD_SORT_NAME},
	{.command = DF_CMD_SORT_SIZE},
	{.command = DF_CMD_SORT_DATE_CREATED},
	{.command = DF_CMD_SORT_DATE_ORIGINAL},
	{.command = DF_CMD_SORT_DATE_MODIFIED},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_SORT_DATES_DESCENDING},
	{.command = DF_CMD_SORT_NAMES_DESCENDING},
	{.command = DF_CMD_SORT_SIZES_ASCENDING},
	{.command = DF_CMD_GROUP_SHUFFLE},
	{.command = DF_CMD_GROUP_TOGGLE},
};

static const ui_menu_entry menu_sort_entries[] = {
	{.command = DF_CMD_SORT_DEF},
	{.command = DF_CMD_SORT_NAME},
	{.command = DF_CMD_SORT_SIZE},
	{.command = DF_CMD_SORT_DATE_CREATED},
	{.command = DF_CMD_SORT_DATE_ORIGINAL},
	{.command = DF_CMD_SORT_DATE_MODIFIED},
};

static const ui_menu_entry menu_playback_entries[] = {
	{.command = DF_CMD_PLAYBACK_VOLUME200},
	{.command = DF_CMD_PLAYBACK_VOLUME100},
	{.command = DF_CMD_PLAYBACK_VOLUME75},
	{.command = DF_CMD_PLAYBACK_VOLUME50},
	{.command = DF_CMD_PLAYBACK_VOLUME25},
	{.command = DF_CMD_PLAYBACK_VOLUME0},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_PLAYBACK_AUTO_PLAY},
	{.command = DF_CMD_PLAYBACK_AUTO_ADVANCE},
	{.command = DF_CMD_PLAYBACK_LAST_PLAYED_POS},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_PLAYBACK_REPEAT_ALL},
	{.command = DF_CMD_PLAYBACK_REPEAT_ONE},
	{.command = DF_CMD_PLAYBACK_REPEAT_NONE},
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_PLAYBACK},
};

static const ui_menu_entry menu_open_entries[] = {
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_OPEN},
	{.command = DF_CMD_TOOL_OPEN_WITH},
	{.command = DF_CMD_BROWSE_OPEN_CONTAININGFOLDER},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_BROWSE_OPEN_GOOGLEMAP},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_BROWSE_OPEN_IN_FILE_BROWSER},
	{.command = DF_CMD_TOOL_FILE_PROPERTIES},
};

static const ui_menu_entry menu_tools_entries[] = {
	{.command = DF_CMD_TOOL_EDIT},
	{.command = DF_CMD_TOOL_MOVIE},
	{.command = DF_CMD_TOOL_TAG},
	{.command = DF_CMD_TOOL_LOCATE},
	{.command = DF_CMD_TOOL_ADJUST_DATE},
	{.command = DF_CMD_TOOL_EDIT_METADATA},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_TOOL_ROTATE_ANTICLOCKWISE},
	{.command = DF_CMD_TOOL_ROTATE_CLOCKWISE},
	{.command = DF_CMD_TOOL_CONVERT},
	{.command = DF_CMD_TOOL_SAVE_CURRENT_VIDEO_FRAME},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_SEARCH_RELATED},
	{.command = DF_CMD_TOOL_DESKTOP_BACKGROUND},
	{.command = DF_CMD_TOOL_SHARE},
	{.command = DF_CMD_TOOL_BURN},
	{.command = DF_CMD_PRINT},
};

static const ui_menu_entry menu_tools_toolbar_entries[] = {
	{.command = DF_CMD_TOOL_EDIT},
	{.command = DF_CMD_TOOL_MOVIE},
	{.command = DF_CMD_TOOL_TAG},
	{.command = DF_CMD_TOOL_LOCATE},
	{.command = DF_CMD_TOOL_ADJUST_DATE},
	{.command = DF_CMD_TOOL_EDIT_METADATA},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_TOOL_ROTATE_ANTICLOCKWISE},
	{.command = DF_CMD_TOOL_ROTATE_CLOCKWISE},
	{.command = DF_CMD_TOOL_CONVERT},
	{.command = DF_CMD_TOOL_SAVE_CURRENT_VIDEO_FRAME},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_SEARCH_RELATED},
	{.command = DF_CMD_TOOL_DESKTOP_BACKGROUND},
	{.command = DF_CMD_TOOL_SHARE},
	{.command = DF_CMD_TOOL_BURN},
	{.command = DF_CMD_PRINT},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_TOOL_DELETE},
	{.command = DF_CMD_TOOL_RENAME},
	{.command = DF_CMD_TOOL_COPY_TO_FOLDER},
	{.command = DF_CMD_TOOL_MOVE_TO_FOLDER},
};

static const ui_menu_entry menu_rate_or_label_entries[] = {
	{.command = DF_CMD_RATE_1},
	{.command = DF_CMD_RATE_2},
	{.command = DF_CMD_RATE_3},
	{.command = DF_CMD_RATE_4},
	{.command = DF_CMD_RATE_5},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_RATE_NONE},
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_GRADING},
};

static const ui_menu_entry menu_navigate_entries[] = {
	{.command = DF_CMD_BROWSE_PARENT},
	{.command = DF_CMD_BROWSE_BACK},
	{.command = DF_CMD_BROWSE_FORWARD},
	{.command = DF_CMD_BROWSE_PREVIOUS_FOLDER},
	{.command = DF_CMD_BROWSE_NEXT_FOLDER},
	{.command = DF_CMD_BROWSE_PREVIOUS_GROUP},
	{.command = DF_CMD_BROWSE_NEXT_GROUP},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_BROWSE_RECURSIVE},
	{.command = DF_CMD_FILTER_PHOTOS},
	{.command = DF_CMD_FILTER_VIDEOS},
	{.command = DF_CMD_FILTER_AUDIO},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_EXPLORE},
	{.command = DF_CMD_FACES},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_RECENT_CHANGES},
};

static const ui_menu_entry menu_select_entries[] = {
	{.command = DF_CMD_BROWSE_PREVIOUS_ITEM},
	{.command = DF_CMD_BROWSE_PREVIOUS_ITEM_EXTEND},
	{.command = DF_CMD_BROWSE_NEXT_ITEM},
	{.command = DF_CMD_BROWSE_NEXT_ITEM_EXTEND},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_SELECT_ALL},
	{.command = DF_CMD_SELECT_INVERT},
	{.command = DF_CMD_SELECT_NOTHING},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_PIN_ITEM},
};

static const ui_menu_entry menu_display_options_entries[] = {
	{.command = DF_CMD_OPTION_SCALE_UP},
	{.command = DF_CMD_OPTION_SHOW_ROTATED},
	{.command = DF_CMD_OPTION_HIGHLIGHT_LARGE_ITEMS},
	{.command = DF_CMD_VERBOSE_METADATA},
	{.command = DF_CMD_SHOW_RAW_PREVIEW},
	{.command = DF_CMD_SHOW_RAW_NOW},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_LARGE_FONT},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_VIEW_SHOW_SIDEBAR},
	{.command = DF_CMD_OPTION_TOGGLE_ITEM_SIZE},
	{.command = DF_CMD_OPTION_TOGGLE_DETAILS},
};

static const ui_menu_entry menu_zoom_entries[] = {
	{.command = DF_CMD_VIEW_ZOOM},
	{.kind = UI_MENU_SEPARATOR},
	{.command = DF_CMD_VIEW_ZOOM_FIT},
	{.command = DF_CMD_VIEW_ZOOM_FIT_WIDTH},
	{.command = DF_CMD_VIEW_ZOOM_FILL},
	{.command = DF_CMD_VIEW_ZOOM_100},
	{.command = DF_CMD_VIEW_ZOOM_IN},
	{.command = DF_CMD_VIEW_ZOOM_OUT},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_ZOOM},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_ZOOM_NAVIGATOR},
};

static const ui_menu_entry menu_zoom_navigator_entries[] = {
	{.command = DF_CMD_VIEW_ZOOM_NAVIGATOR_AUTO_HIDE},
	{.command = DF_CMD_VIEW_ZOOM_NAVIGATOR_OFF},
};

static const ui_menu_entry menu_options_entries[] = {
	{.command = DF_CMD_OPTIONS},
	{.command = DF_CMD_FAVORITE_TAGS},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_DISPLAY_OPTIONS},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_PLAYBACK},
	{.kind = UI_MENU_SUBMENU, .menu = DF_MENU_LANGUAGE},
};

static const ui_menu_entry menu_language_entries[] = {
	{.command = DF_CMD_ENGLISH},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_LANGUAGE},
};

static const ui_menu_entry menu_recent_changes_entries[] = {
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_RECENT_CHANGES},
};

static const ui_menu_entry menu_bar_more_entries[] = {
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_BAR_MORE},
};

static const ui_menu_entry menu_description_links_entries[] = {
	{.kind = UI_MENU_DYNAMIC, .command = DF_DYN_MENU_DESCRIPTION_LINKS},
};

static const ui_menu menus_table[] = {
	{.id = DF_MENU_MAIN,
	 .label = DF_T_COMMAND_VIEW_MENU,
	 .entries = menu_main_entries,
	 .entry_count = (uint32_t)(sizeof menu_main_entries / sizeof menu_main_entries[0])},
	{.id = DF_MENU_ITEMS,
	 .entries = menu_items_entries,
	 .entry_count = (uint32_t)(sizeof menu_items_entries / sizeof menu_items_entries[0])},
	{.id = DF_MENU_ITEMS_SPACE,
	 .entries = menu_items_space_entries,
	 .entry_count = (uint32_t)(sizeof menu_items_space_entries / sizeof menu_items_space_entries[0])},
	{.id = DF_MENU_MEDIA,
	 .entries = menu_media_entries,
	 .entry_count = (uint32_t)(sizeof menu_media_entries / sizeof menu_media_entries[0])},
	{.id = DF_MENU_MEDIA_DETAILS,
	 .entries = menu_media_details_entries,
	 .entry_count = (uint32_t)(sizeof menu_media_details_entries / sizeof menu_media_details_entries[0])},
	{.id = DF_MENU_SIDEBAR,
	 .entries = menu_sidebar_entries,
	 .entry_count = (uint32_t)(sizeof menu_sidebar_entries / sizeof menu_sidebar_entries[0])},
	{.id = DF_MENU_COMMANDS,
	 .entries = menu_commands_entries,
	 .entry_count = (uint32_t)(sizeof menu_commands_entries / sizeof menu_commands_entries[0])},
	{.id = DF_MENU_GROUP,
	 .label = DF_T_COMMAND_MENU_GROUP_SORT,
	 .entries = menu_group_entries,
	 .entry_count = (uint32_t)(sizeof menu_group_entries / sizeof menu_group_entries[0])},
	{.id = DF_MENU_GROUP_TOOLBAR,
	 .label = DF_T_COMMAND_VIEW_SORT,
	 .entries = menu_group_entries,
	 .entry_count = (uint32_t)(sizeof menu_group_entries / sizeof menu_group_entries[0])},
	{.id = DF_MENU_SORT,
	 .label = DF_T_COMMAND_VIEW_SORT,
	 .entries = menu_sort_entries,
	 .entry_count = (uint32_t)(sizeof menu_sort_entries / sizeof menu_sort_entries[0])},
	{.id = DF_MENU_PLAYBACK,
	 .label = DF_T_COMMAND_PLAYBACK_MENU,
	 .entries = menu_playback_entries,
	 .entry_count = (uint32_t)(sizeof menu_playback_entries / sizeof menu_playback_entries[0])},
	{.id = DF_MENU_OPEN,
	 .label = DF_T_COMMAND_OPEN,
	 .entries = menu_open_entries,
	 .entry_count = (uint32_t)(sizeof menu_open_entries / sizeof menu_open_entries[0])},
	{.id = DF_MENU_OPEN_STATUS,
	 .label = DF_T_COMMAND_OPEN,
	 .entries = menu_open_entries,
	 .entry_count = (uint32_t)(sizeof menu_open_entries / sizeof menu_open_entries[0])},
	{.id = DF_MENU_TOOLS,
	 .label = DF_T_COMMAND_TOOLS,
	 .entries = menu_tools_entries,
	 .entry_count = (uint32_t)(sizeof menu_tools_entries / sizeof menu_tools_entries[0])},
	{.id = DF_MENU_TOOLS_TOOLBAR,
	 .label = DF_T_COMMAND_TOOLS,
	 .entries = menu_tools_toolbar_entries,
	 .entry_count = (uint32_t)(sizeof menu_tools_toolbar_entries / sizeof menu_tools_toolbar_entries[0])},
	{.id = DF_MENU_RATE_OR_LABEL,
	 .label = DF_T_COMMAND_VIEW_RATE_LABEL,
	 .entries = menu_rate_or_label_entries,
	 .entry_count = (uint32_t)(sizeof menu_rate_or_label_entries / sizeof menu_rate_or_label_entries[0])},
	{.id = DF_MENU_NAVIGATE,
	 .label = DF_T_COMMAND_NAVIGATE,
	 .entries = menu_navigate_entries,
	 .entry_count = (uint32_t)(sizeof menu_navigate_entries / sizeof menu_navigate_entries[0])},
	{.id = DF_MENU_SELECT,
	 .label = DF_T_COMMAND_VIEW_SELECT,
	 .entries = menu_select_entries,
	 .entry_count = (uint32_t)(sizeof menu_select_entries / sizeof menu_select_entries[0])},
	{.id = DF_MENU_DISPLAY_OPTIONS,
	 .label = DF_T_COMMAND_DISPLAY_OPTIONS,
	 .entries = menu_display_options_entries,
	 .entry_count = (uint32_t)(sizeof menu_display_options_entries / sizeof menu_display_options_entries[0])},
	{.id = DF_MENU_ZOOM,
	 .label = DF_T_COMMAND_ZOOM_PRESETS,
	 .entries = menu_zoom_entries,
	 .entry_count = (uint32_t)(sizeof menu_zoom_entries / sizeof menu_zoom_entries[0])},
	{.id = DF_MENU_ZOOM_NAVIGATOR,
	 .label = DF_T_COMMAND_ZOOM_NAVIGATOR,
	 .entries = menu_zoom_navigator_entries,
	 .entry_count = (uint32_t)(sizeof menu_zoom_navigator_entries / sizeof menu_zoom_navigator_entries[0])},
	{.id = DF_MENU_OPTIONS,
	 .label = DF_T_OPTIONS_TITLE,
	 .entries = menu_options_entries,
	 .entry_count = (uint32_t)(sizeof menu_options_entries / sizeof menu_options_entries[0])},
	{.id = DF_MENU_LANGUAGE,
	 .label = DF_T_COMMAND_LANGUAGE,
	 .entries = menu_language_entries,
	 .entry_count = (uint32_t)(sizeof menu_language_entries / sizeof menu_language_entries[0])},
	{.id = DF_MENU_RECENT_CHANGES,
	 .label = DF_T_COMMAND_RECENT_CHANGES,
	 .entries = menu_recent_changes_entries,
	 .entry_count = (uint32_t)(sizeof menu_recent_changes_entries / sizeof menu_recent_changes_entries[0])},
	{.id = DF_MENU_BAR_MORE,
	 .label = DF_T_TOOLTIP_VIEW_MENU,
	 .entries = menu_bar_more_entries,
	 .entry_count = (uint32_t)(sizeof menu_bar_more_entries / sizeof menu_bar_more_entries[0])},
	{.id = DF_MENU_DESCRIPTION_LINKS,
	 .entries = menu_description_links_entries,
	 .entry_count = 1},
};

static ui_app_def app_def = {
	.name = DD_STR("Diffractor"),
	.command_count = DF_COMMAND_COUNT - 1,
	.commands = &cmd_table[1],
	.command_states = &cmd_states[1],
	.menus = menus_table,
	.menu_count = (uint32_t)(sizeof menus_table / sizeof menus_table[0]),
};
// clang-format on

const ui_app_def* df_ui_app(void)
{
	app_def.strings = df_text_table();
	app_def.string_count = DF_TEXT_COUNT;
	return &app_def;
}

/* ---- State helpers and accessors ----------------------------------------------------------------------------- */

static void set_cmd_enable(df_command id, bool enable)
{
	if (enable)
	{
		cmd_states[id] &= (uint8_t)(~UI_COMMAND_DISABLED);
	}
	else
	{
		cmd_states[id] |= UI_COMMAND_DISABLED;
	}
}

static void set_cmd_checked(df_command id, bool checked)
{
	if (checked)
	{
		cmd_states[id] |= UI_COMMAND_CHECKED;
	}
	else
	{
		cmd_states[id] &= (uint8_t)(~UI_COMMAND_CHECKED);
	}
}

static void set_cmd_visible(df_command id, bool visible)
{
	if (visible)
	{
		cmd_states[id] &= (uint8_t)(~UI_COMMAND_HIDDEN);
	}
	else
	{
		cmd_states[id] |= UI_COMMAND_HIDDEN;
	}
}

static void set_disabled_reason(df_command id, dd_string reason)
{
	if (df_command_enabled(id) || reason.len == 0)
	{
		cmd_disabled_reasons[id][0] = '\0';
	}
	else
	{
		df_text_copy(dd_slice_of((uint8_t*)cmd_disabled_reasons[id], sizeof cmd_disabled_reasons[id]), reason);
	}
}

static void update_toolbar_text(df_command id, dd_string text)
{
	const dd_string current = df_command_toolbar_text(id);
	if (!dd_string_eq(text, current))
	{
		df_text_copy(dd_slice_of((uint8_t*)cmd_toolbar_text[id], sizeof cmd_toolbar_text[id]), text);
		cmd_has_toolbar_text[id] = true;
		df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT);
	}
}

bool df_command_enabled(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return false;
	}
	return (cmd_states[id] & UI_COMMAND_DISABLED) == 0;
}

bool df_command_checked(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return false;
	}
	return (cmd_states[id] & UI_COMMAND_CHECKED) != 0;
}

bool df_command_visible(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return false;
	}
	return (cmd_states[id] & UI_COMMAND_HIDDEN) == 0;
}

dd_string df_command_name(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return (dd_string){0};
	}
	return cmd_table[id].name;
}

dd_string df_command_text(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return (dd_string){0};
	}
	if (cmd_table[id].label != 0)
	{
		return df_tt((df_text_id)cmd_table[id].label);
	}
	return cmd_table[id].text;
}

dd_string df_command_toolbar_text(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return (dd_string){0};
	}
	if (cmd_has_toolbar_text[id])
	{
		return dd_string_cstr(cmd_toolbar_text[id]);
	}
	if ((cmd_table[id].flags & UI_COMMAND_TEXT) == 0)
	{
		return df_string_empty();
	}
	return df_command_text(id);
}

dd_string df_command_disabled_reason(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return (dd_string){0};
	}
	return dd_string_cstr(cmd_disabled_reasons[id]);
}

uint32_t df_command_icon(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return 0;
	}
	if (cmd_icons[id] != 0)
	{
		return cmd_icons[id];
	}
	return cmd_table[id].icon;
}

df_command df_command_from_name(dd_string name)
{
	if (name.len == 0)
	{
		return DF_CMD_NONE;
	}
	for (uint32_t i = 1; i < DF_COMMAND_COUNT; ++i)
	{
		if (dd_string_eq(cmd_table[i].name, name))
		{
			return (df_command)i;
		}
	}
	return DF_CMD_NONE;
}

uint32_t df_command_group_of(df_command id)
{
	if ((uint32_t)id >= DF_COMMAND_COUNT)
	{
		return DF_CMD_GROUP_NONE;
	}
	return cmd_table[id].group;
}

df_icon df_commands_sound_icon(void)
{
	const int32_t v = df_setting()->media_volume;
	for (size_t i = 0; i < sizeof df_media_volumes / sizeof df_media_volumes[0]; ++i)
	{
		if (v >= df_media_volumes[i])
		{
			return df_volume_icons[i];
		}
	}
	return DF_ICON_MUTE;
}

df_icon df_commands_repeat_toggle_icon(void)
{
	const df_repeat_mode r = df_setting()->repeat;
	if (r == DF_REPEAT_ONE)
	{
		return DF_ICON_REPEAT_ONE;
	}
	if (r == DF_REPEAT_ALL)
	{
		return DF_ICON_REPEAT_ALL;
	}
	return DF_ICON_REPEAT_NONE;
}

void df_commands_toggle_volume(void)
{
	df_settings* st = df_setting();
	int32_t v = st->media_volume;
	if (v == 0)
	{
		v = df_media_volumes[0];
	}
	else
	{
		for (size_t i = 0; i < sizeof df_media_volumes / sizeof df_media_volumes[0]; ++i)
		{
			if (v > df_media_volumes[i])
			{
				v = df_media_volumes[i];
				break;
			}
		}
	}
	st->media_volume = df_clamp_i32(v, 0, DF_MEDIA_VOLUME_BOOST);
	cmd_icons[DF_CMD_PLAYBACK_VOLUME_TOGGLE] = (uint32_t)df_commands_sound_icon();
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
}

df_command df_commands_task_view_run_command(const df_view_state* s)
{
	if (s == NULL || df_dialog_is_open())
	{
		return DF_CMD_NONE;
	}
	switch (s->view_mode)
	{
	case DF_VIEW_TYPE_RENAME:
	case DF_VIEW_TYPE_BATCH: return DF_CMD_TOOL_RUN;
	case DF_VIEW_TYPE_IMPORT: return DF_CMD_IMPORT_RUN;
	case DF_VIEW_TYPE_SYNC: return DF_CMD_SYNC_RUN;
	case DF_VIEW_TYPE_LOCATE: return DF_CMD_LOCATE_RUN;
	case DF_VIEW_TYPE_TAGS:
		return df_tag_review_is_open() && df_tag_review_reviews_undo() ? DF_CMD_TAGS_UNDO : DF_CMD_TAGS_RUN;
	case DF_VIEW_TYPE_NONE:
	case DF_VIEW_TYPE_ITEMS:
	case DF_VIEW_TYPE_MEDIA:
	case DF_VIEW_TYPE_EDIT:
	case DF_VIEW_TYPE_MOVIE:
	case DF_VIEW_TYPE_EXPLORE:
	case DF_VIEW_TYPE_FACES:
	case DF_VIEW_TYPE_OPTIONS: return DF_CMD_NONE;
	}
	return DF_CMD_NONE;
}

/* ---- State evaluation (port of update_button_state) -------------------------------------------------------- */

static bool all_groups_show_details(const df_view_state* s)
{
	for (size_t i = 0; i < s->listing.groups.count; ++i)
	{
		const df_item_group* group = df_array_at(&s->listing.groups, i);
		if (group->display != DF_ITEM_GROUP_DISPLAY_DETAIL)
		{
			return false;
		}
	}
	return s->listing.groups.count != 0;
}

static df_texture_state* current_raw(const df_display_state* display)
{
	if (!display || display->selected_texture2) return NULL;
	df_texture_state* photo = display->selected_texture1;
	return photo && df_texture_state_can_preview(photo) ? photo : NULL;
}

void df_commands_update_state(void)
{
	df_view_state* s = df_view_state_instance();
	const df_settings* st = df_setting();
	const df_view_type view_mode = s->view_mode;
	const df_view_ops* ops = df_frame_view_ops(view_mode);
	const df_view_progress prog = (ops != NULL && ops->progress != NULL) ? ops->progress(s) : (df_view_progress){0};
	const bool view_processing = prog.shown;

	const df_selection_status_result sel_status = df_view_state_selection_status(s);
	const bool is_playing = sel_status.is_playing;
	const bool is_playing_media = sel_status.is_playing_media;
	const bool can_play_media = sel_status.can_play_media;
	const bool is_slideshow = sel_status.is_slideshow;
	const bool can_zoom = sel_status.can_zoom;
	const struct df_display_state* display = s->display;

	const ui_window* w = df_frame_window();
	pf_window_info winfo = {0};
	const bool is_maximized = w != NULL && pf_window_get(DF_WINDOW_MAIN, &winfo) == DD_OK && winfo.maximised;
	const bool is_idle = !df_dialog_is_open();
	const bool is_edit_view = is_idle && view_mode == DF_VIEW_TYPE_EDIT;
	const bool is_items_view = is_idle && view_mode == DF_VIEW_TYPE_ITEMS;
	const bool is_media_view = is_idle && view_mode == DF_VIEW_TYPE_MEDIA;
	const bool is_media_or_items_view = is_idle && (view_mode == DF_VIEW_TYPE_ITEMS || view_mode == DF_VIEW_TYPE_MEDIA);
	const bool has_selection = is_media_or_items_view && !df_item_set_is_empty(&s->selected);

	bool has_movie_selection = false;
	if (is_media_or_items_view)
	{
		for (size_t i = 0; i < s->selected.items.count; ++i)
		{
			const df_item* item = (const df_item*)df_array_at(&s->selected.items, i);
			if (item != NULL && item->ft != NULL && df_is_movie_source(item->ft))
			{
				has_movie_selection = true;
				break;
			}
		}
	}

	const bool is_single_media_selection = is_media_or_items_view && sel_status.has_single_media_selection;
	const df_process_result local_files_result = df_view_state_selection_process_result(s, DF_PROCESS_LOCAL_FILE);
	const df_process_result local_items_result =
		df_view_state_selection_process_result(s, DF_PROCESS_LOCAL_FILE_OR_FOLDER);
	const df_process_result save_metadata_result = df_view_state_selection_process_result(s,
	                                                                                      DF_PROCESS_CAN_SAVE_METADATA);
	const df_process_result save_pixels_result = df_view_state_selection_process_result(s, DF_PROCESS_CAN_SAVE_PIXELS);
	const df_process_result photos_only_result = df_view_state_selection_process_result(s, DF_PROCESS_PHOTOS_ONLY);

	const bool can_process_local_files = is_media_or_items_view && df_process_result_success(&local_files_result);
	const bool can_process_local_items = is_media_or_items_view && df_process_result_success(&local_items_result);
	const bool can_save_metadata = is_media_or_items_view && df_process_result_success(&save_metadata_result);
	const bool can_save_pixels = is_media_or_items_view && df_process_result_success(&save_pixels_result);

	const df_item* command_item = df_view_state_command_item(s);
	const bool is_displaying_item = is_media_or_items_view && command_item != NULL;
	const bool search_has_selector = df_search_has_selector(&s->search);
	const bool has_save_folder = df_search_is_showing_folder(&s->search);

	/* Update commands: always present in table, hidden at run time when df_package_updates() is true. */
	if (df_package_updates())
	{
		set_cmd_visible(DF_CMD_INFO_NEW_VERSION, false);
		set_cmd_enable(DF_CMD_INFO_NEW_VERSION, false);
		set_cmd_visible(DF_CMD_INFO_CHECK_FOR_UPDATES, false);
		set_cmd_enable(DF_CMD_INFO_CHECK_FOR_UPDATES, false);
	}
	else
	{
		const int64_t now_days = (int64_t)txt_date_to_days((txt_date){(uint64_t)sys_utc_now()});
		const df_app_version cur_v = df_app_version_parse(df_app_version_text());
		const df_app_version avail_v = df_app_version_parse(dd_string_cstr(st->available_version));
		const bool new_version_avail = is_media_or_items_view && df_app_version_compare(cur_v, avail_v) < 0 &&
		                               now_days >= (int64_t)st->min_show_update_day;
		const bool show_new_version = is_media_or_items_view && (st->force_available_version || new_version_avail);
		set_cmd_visible(DF_CMD_INFO_NEW_VERSION, !is_edit_view && show_new_version);
		set_cmd_enable(DF_CMD_INFO_NEW_VERSION, is_media_or_items_view);
		set_cmd_visible(DF_CMD_INFO_CHECK_FOR_UPDATES, true);
		set_cmd_enable(DF_CMD_INFO_CHECK_FOR_UPDATES, true);
	}

	set_cmd_visible(DF_CMD_VIEW_MAXIMIZE, !is_maximized);
	set_cmd_visible(DF_CMD_VIEW_RESTORE, is_maximized);
	set_cmd_visible(DF_CMD_VIEW_SHOW_SIDEBAR, !is_edit_view);

	pf_monitor mons[8];
	size_t mon_count = 0;
	(void)pf_monitors((pf_monitor_slice){mons, sizeof mons / sizeof mons[0]}, &mon_count);
	const bool has_other_screen = mon_count > 1;
	set_cmd_visible(DF_CMD_VIEW_OTHER_SCREEN, has_other_screen);
	set_cmd_enable(DF_CMD_VIEW_OTHER_SCREEN, has_other_screen);
	set_cmd_visible(DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS, has_other_screen);
	set_cmd_visible(DF_CMD_BROWSE_FORWARD, !is_edit_view);

	set_cmd_enable(DF_CMD_EXPLORE, is_media_or_items_view);
	set_cmd_enable(DF_CMD_EXPLORE_ITEM,
	               is_media_or_items_view && command_item != NULL && df_item_has_explore_place_or_time(command_item));

	{
		const bool in_explore = is_idle && view_mode == DF_VIEW_TYPE_EXPLORE && df_explore_person().len == 0;
		const bool calendar = df_explore_current_lens() == DF_EXPLORE_LENS_CALENDAR;
		set_cmd_enable(DF_CMD_EXPLORE_PLACES, in_explore);
		set_cmd_checked(DF_CMD_EXPLORE_PLACES, !calendar);
		set_cmd_enable(DF_CMD_EXPLORE_CALENDAR, in_explore);
		set_cmd_checked(DF_CMD_EXPLORE_CALENDAR, calendar);
	}

	set_cmd_enable(DF_CMD_FACES, is_media_or_items_view || (is_idle && view_mode == DF_VIEW_TYPE_EXPLORE));
	{
		uint8_t cmd_path_buf[DF_PATH_CAP];
		const dd_string cmd_path = is_displaying_item
		                               ? df_item_path(command_item, dd_slice_of(cmd_path_buf, sizeof cmd_path_buf))
		                               : (dd_string){0};
		const df_picture_face_target pic_target = is_displaying_item ? df_only_face_on_picture(s, cmd_path)
		                                                             : (df_picture_face_target){0};
		const bool can_name_pic = is_displaying_item && pic_target.has_face;
		set_cmd_enable(DF_CMD_FACE_NAME_PICTURE, can_name_pic);
		set_disabled_reason(DF_CMD_FACE_NAME_PICTURE,
		                    can_name_pic ? (dd_string){0}
		                                 : (pic_target.refusal.len > 0 ? pic_target.refusal
		                                                               : df_tt(DF_T_FACES_NAME_PICTURE_ONE)));
	}
	{
		const bool is_faces_view = is_idle && view_mode == DF_VIEW_TYPE_FACES;
		set_cmd_enable(DF_CMD_FACE_RENAME_PERSON, is_faces_view && df_view_faces_can_rename(s));
		uint8_t dest_buf[DF_NAME_CAP];
		const dd_string dest = is_faces_view
		                           ? df_view_faces_placement_destination(s, dd_slice_of(dest_buf, sizeof dest_buf))
		                           : (dd_string){0};
		update_toolbar_text(DF_CMD_FACE_FOLLOW_PLACEMENT, dest);
		set_cmd_enable(DF_CMD_FACE_FOLLOW_PLACEMENT, dest.len > 0);
		const bool undo_placement = is_faces_view && df_view_faces_can_undo_placement(s);
		set_cmd_enable(DF_CMD_FACE_UNDO_PLACEMENT, undo_placement);
		set_cmd_enable(DF_CMD_FACE_HIDE, is_faces_view && df_view_faces_can_hide(s));
		set_cmd_enable(DF_CMD_FACE_NOT_A_FACE, is_faces_view && df_view_faces_can_mark_not_a_face(s));
		set_cmd_enable(DF_CMD_FACE_SHOW_AGAIN, is_faces_view && df_view_faces_can_show_again(s));
		set_cmd_enable(DF_CMD_FACE_REJECT, is_faces_view && df_view_faces_can_reject(s));
		set_cmd_enable(DF_CMD_FACE_NAME, is_faces_view && df_view_faces_can_name_faces(s));
		set_cmd_enable(DF_CMD_FACE_CONFIRM, is_faces_view && df_view_faces_can_confirm(s));
		set_cmd_enable(DF_CMD_FACE_DELETE, is_faces_view && df_view_faces_can_delete_pictures());
		update_toolbar_text(DF_CMD_FACE_DELETE,
		                    is_faces_view ? df_view_faces_delete_text() : df_tt(DF_T_COMMAND_DELETE));
		update_toolbar_text(DF_CMD_FACE_CONFIRM,
		                    is_faces_view ? df_view_faces_confirm_text() : df_tt(DF_T_BUTTON_CONFIRM));
		update_toolbar_text(DF_CMD_FACE_REJECT, is_faces_view ? df_view_faces_remove_text() : df_tt(DF_T_FACES_REJECT));
		set_cmd_enable(DF_CMD_FACE_SEARCH, is_faces_view && df_view_faces_can_search_face());
		set_cmd_enable(DF_CMD_FACE_PERSON_SEARCH, is_faces_view && df_view_faces_can_search_person());
		set_cmd_enable(DF_CMD_FACE_PERSON_YEARS, is_faces_view && df_view_faces_years_person().len > 0);
		set_cmd_enable(DF_CMD_FACE_OPEN_IN_FOLDER, is_faces_view && df_view_faces_can_open_in_folder());
		set_disabled_reason(DF_CMD_FACE_SEARCH, df_tt(DF_T_FACES_SEARCH_DISABLED));
		set_disabled_reason(DF_CMD_FACE_PERSON_SEARCH, df_tt(DF_T_FACES_PERSON_SEARCH_DISABLED));
		set_disabled_reason(DF_CMD_FACE_PERSON_YEARS, df_tt(DF_T_FACES_PERSON_SEARCH_DISABLED));
		set_disabled_reason(DF_CMD_FACE_OPEN_IN_FOLDER, df_tt(DF_T_FACES_OPEN_IN_FOLDER_DISABLED));
		set_cmd_enable(DF_CMD_FACE_SAVE_NAMES, false);
		set_cmd_enable(DF_CMD_FACE_EXPORT, is_faces_view);
		set_cmd_enable(DF_CMD_FACE_IMPORT, is_faces_view && df_face_search_can_change_book(s->item_index->faces));

		static const df_command face_vis_cmds[] = {
			DF_CMD_FACE_FOLLOW_PLACEMENT, DF_CMD_FACE_UNDO_PLACEMENT, DF_CMD_FACE_CONFIRM, DF_CMD_FACE_REJECT,
			DF_CMD_FACE_RENAME_PERSON,    DF_CMD_FACE_NAME,           DF_CMD_FACE_SEARCH,  DF_CMD_FACE_PERSON_SEARCH,
			DF_CMD_FACE_PERSON_YEARS,     DF_CMD_FACE_SHOW_AGAIN,     DF_CMD_FACE_HIDE,    DF_CMD_FACE_NOT_A_FACE,
			DF_CMD_FACE_DELETE,
		};
		for (size_t i = 0; i < sizeof face_vis_cmds / sizeof face_vis_cmds[0]; ++i)
		{
			set_cmd_visible(face_vis_cmds[i], df_command_enabled(face_vis_cmds[i]));
		}
	}

	set_cmd_enable(DF_CMD_BROWSE_BACK,
	               df_view_state_can_browse_history(s) && df_history_state_can_browse_back(&s->history));
	set_cmd_enable(DF_CMD_BROWSE_FORWARD,
	               df_view_state_can_browse_history(s) && df_history_state_can_browse_forward(&s->history));

	const bool can_step = is_media_or_items_view && s->display_items.items.count > 0;
	const df_item* first_item = can_step ? df_view_state_end_item(s, false) : NULL;
	const df_item* last_item = can_step ? df_view_state_end_item(s, true) : NULL;
	const bool at_start = can_step && st->stop_at_ends && first_item != NULL && first_item->key == s->focus_key;
	const bool at_end = can_step && st->stop_at_ends && last_item != NULL && last_item->key == s->focus_key;

	set_cmd_enable(DF_CMD_BROWSE_NEXT_FOLDER, is_items_view && df_view_state_has_next_path(s, true));
	set_cmd_enable(DF_CMD_BROWSE_NEXT_GROUP, is_media_or_items_view && s->display_items.items.count > 0);
	set_cmd_enable(DF_CMD_BROWSE_NEXT_ITEM, can_step && !at_end);
	set_cmd_enable(DF_CMD_BROWSE_NEXT_ITEM_EXTEND, is_media_or_items_view && s->display_items.items.count > 0);
	set_cmd_enable(DF_CMD_BROWSE_OPEN_CONTAININGFOLDER, is_media_or_items_view && is_displaying_item);
	set_cmd_enable(DF_CMD_BROWSE_OPEN_GOOGLEMAP, is_media_or_items_view && df_view_state_has_gps(s));
	set_cmd_enable(DF_CMD_BROWSE_OPEN_IN_FILE_BROWSER, is_media_or_items_view && has_selection);
	set_cmd_enable(DF_CMD_BROWSE_PARENT, is_media_view || (is_items_view && s->parent_search.has_parent));
	set_cmd_enable(DF_CMD_BROWSE_PREVIOUS_FOLDER, is_items_view && df_view_state_has_next_path(s, false));
	set_cmd_enable(DF_CMD_BROWSE_PREVIOUS_GROUP, is_media_or_items_view && s->display_items.items.count > 0);
	set_cmd_enable(DF_CMD_BROWSE_PREVIOUS_ITEM, can_step && !at_start);
	set_cmd_enable(DF_CMD_BROWSE_PREVIOUS_ITEM_EXTEND, is_media_or_items_view && s->display_items.items.count > 0);

	set_disabled_reason(DF_CMD_BROWSE_NEXT_ITEM, can_step && !df_command_enabled(DF_CMD_BROWSE_NEXT_ITEM)
	                                                 ? df_tt(DF_T_OPTIONS_STOP_AT_ENDS)
	                                                 : (dd_string){0});
	set_disabled_reason(DF_CMD_BROWSE_PREVIOUS_ITEM, can_step && !df_command_enabled(DF_CMD_BROWSE_PREVIOUS_ITEM)
	                                                     ? df_tt(DF_T_OPTIONS_STOP_AT_ENDS)
	                                                     : (dd_string){0});

	set_cmd_enable(DF_CMD_BROWSE_RECURSIVE, is_items_view && search_has_selector);
	set_cmd_enable(DF_CMD_BROWSE_SEARCH, is_items_view);
	set_cmd_enable(DF_CMD_EDIT_COPY, can_process_local_items);
	set_cmd_enable(DF_CMD_EDIT_COPY_ITEM_PATH, can_process_local_items);
	set_cmd_enable(DF_CMD_EDIT_CUT, can_process_local_items);

	const bool can_edit_pixels = is_edit_view && df_edit_view_can_edit_pixels();
	set_cmd_enable(DF_CMD_EDIT_ITEM_AUTO_COLOR, can_edit_pixels);
	set_cmd_enable(DF_CMD_EDIT_ITEM_AUTO_DOCUMENT, can_edit_pixels);
	set_cmd_enable(DF_CMD_EDIT_ITEM_AUTO_STRAIGHTEN, can_edit_pixels);
	set_cmd_enable(DF_CMD_EDIT_ITEM_PREVIEW, can_edit_pixels);
	set_cmd_enable(DF_CMD_EDIT_ITEM_COLOR_RESET, can_edit_pixels);
	const bool can_save_edit = is_edit_view && s->edit_item_key != 0 && df_edit_view_has_changes();
	set_cmd_enable(DF_CMD_EDIT_ITEM_SAVE, can_save_edit);
	set_cmd_enable(DF_CMD_EDIT_ITEM_SAVE_AND_CLOSE, can_save_edit);

	const bool can_locate = view_mode == DF_VIEW_TYPE_LOCATE && df_locate_view_can_run_and_step();
	set_cmd_enable(DF_CMD_EDIT_ITEM_SAVE_AND_NEXT, is_edit_view || can_locate);
	set_cmd_enable(DF_CMD_EDIT_ITEM_SAVE_AND_PREV, is_edit_view || can_locate);
	const bool locate_view = view_mode == DF_VIEW_TYPE_LOCATE;
	update_toolbar_text(DF_CMD_EDIT_ITEM_SAVE_AND_PREV,
	                    locate_view ? df_tt(DF_T_COMMAND_LOCATE_AND_BACK) : df_tt(DF_T_COMMAND_SAVE_AND_BACK));
	update_toolbar_text(DF_CMD_EDIT_ITEM_SAVE_AND_NEXT,
	                    locate_view ? df_tt(DF_T_COMMAND_LOCATE_AND_NEXT) : df_tt(DF_T_COMMAND_SAVE_AND_NEXT));

	const bool edits_av = is_edit_view && df_edit_view_edits_av();
	set_cmd_enable(DF_CMD_EDIT_ITEM_SAVE_AS, can_edit_pixels || edits_av);
	set_cmd_enable(DF_CMD_EDIT_PASTE, is_items_view && has_save_folder);
	set_cmd_enable(DF_CMD_ENGLISH, true);
	set_cmd_enable(DF_CMD_EXIT, is_media_or_items_view && !s->is_full_screen);
	set_cmd_enable(DF_CMD_FAVORITE, is_media_or_items_view && !df_search_is_empty(&s->search));

	const bool filtering_faces = view_mode == DF_VIEW_TYPE_FACES;
	set_cmd_enable(DF_CMD_FILTER_ITEMS, is_items_view || (is_idle && filtering_faces));
	set_cmd_enable(DF_CMD_FILTER_AUDIO, is_items_view);
	set_cmd_enable(DF_CMD_FILTER_PHOTOS, is_items_view);
	set_cmd_enable(DF_CMD_FILTER_VIDEOS, is_items_view);

	const bool can_group = is_items_view && df_view_state_effective_group_order(s) == s->group_order;
	static const df_command group_cmds[] = {
		DF_CMD_GROUP_ALBUM,        DF_CMD_GROUP_YEAR,      DF_CMD_GROUP_ARTIST,   DF_CMD_GROUP_GENRE,
		DF_CMD_GROUP_ASPECT_RATIO, DF_CMD_GROUP_CAMERA,    DF_CMD_GROUP_CREATED,  DF_CMD_GROUP_ORIGINAL,
		DF_CMD_GROUP_EXTENSION,    DF_CMD_GROUP_FILE_TYPE, DF_CMD_GROUP_FOLDER,   DF_CMD_GROUP_LOCATION,
		DF_CMD_GROUP_MODIFIED,     DF_CMD_GROUP_PIXELS,    DF_CMD_GROUP_PRESENCE, DF_CMD_GROUP_RATING,
		DF_CMD_GROUP_SHUFFLE,      DF_CMD_GROUP_SIZE,      DF_CMD_GROUP_TOGGLE,
	};
	for (size_t i = 0; i < sizeof group_cmds / sizeof group_cmds[0]; ++i)
	{
		set_cmd_enable(group_cmds[i], can_group);
	}

	set_cmd_enable(DF_CMD_IMPORT_ANALYZE,
	               view_mode == DF_VIEW_TYPE_IMPORT && !view_processing && df_import_can_analyze());
	set_cmd_enable(DF_CMD_IMPORT_RUN, view_mode == DF_VIEW_TYPE_IMPORT && !view_processing && df_import_can_run());

	set_cmd_enable(DF_CMD_KEYBOARD, true);
	set_cmd_enable(DF_CMD_LABEL_APPROVED, can_save_metadata);
	set_cmd_enable(DF_CMD_LABEL_NONE, can_save_metadata);
	set_cmd_enable(DF_CMD_LABEL_REVIEW, can_save_metadata);
	set_cmd_enable(DF_CMD_LABEL_SECOND, can_save_metadata);
	set_cmd_enable(DF_CMD_LABEL_SELECT, can_save_metadata);
	set_cmd_enable(DF_CMD_LABEL_TO_DO, can_save_metadata);
	set_cmd_enable(DF_CMD_LARGE_FONT, true);
	set_cmd_enable(DF_CMD_MENU_DISPLAY_OPTIONS, true);
	set_cmd_enable(DF_CMD_MENU_GROUP, true);
	set_cmd_enable(DF_CMD_MENU_GROUP_TOOLBAR, true);
	set_cmd_enable(DF_CMD_MENU_LANGUAGE, true);
	set_cmd_enable(DF_CMD_MENU_MAIN, true);
	set_cmd_enable(DF_CMD_MENU_BAR_MORE, true);
	set_cmd_enable(DF_CMD_MENU_NAVIGATE, true);
	set_cmd_enable(DF_CMD_MENU_OPEN, has_selection);
	set_cmd_enable(DF_CMD_MENU_OPEN_STATUS, has_selection);
	set_cmd_enable(DF_CMD_MENU_OPTIONS, true);
	set_cmd_enable(DF_CMD_MENU_PLAYBACK, is_media_or_items_view);
	set_cmd_enable(DF_CMD_MENU_RATE_OR_LABEL, can_save_metadata);
	set_cmd_enable(DF_CMD_MENU_RECENT_CHANGES, s->session_change_count > 0 || s->bulk_change != NULL);
	set_cmd_enable(DF_CMD_MENU_SELECT, true);
	set_cmd_enable(DF_CMD_MENU_TOOLS, has_selection);
	set_cmd_enable(DF_CMD_MENU_TOOLS_TOOLBAR, has_selection);

	set_cmd_enable(DF_CMD_OPTION_HIGHLIGHT_LARGE_ITEMS, is_items_view);
	set_cmd_enable(DF_CMD_OPTION_SCALE_UP, is_media_or_items_view);
	set_cmd_enable(DF_CMD_OPTION_SHOW_ROTATED, is_media_or_items_view);
	set_cmd_enable(DF_CMD_OPTION_TOGGLE_DETAILS, is_items_view && s->listing.groups.count != 0);
	set_cmd_enable(DF_CMD_OPTION_TOGGLE_ITEM_SIZE, is_items_view);
	set_cmd_enable(DF_CMD_OPTIONS, is_media_or_items_view);
	set_cmd_enable(DF_CMD_OPTIONS_SIDEBAR, is_media_or_items_view);
	set_cmd_enable(DF_CMD_OPTIONS_SAVE, view_mode == DF_VIEW_TYPE_OPTIONS);
	set_cmd_enable(DF_CMD_OPTIONS_CANCEL, view_mode == DF_VIEW_TYPE_OPTIONS);
	set_cmd_enable(DF_CMD_OPTIONS_HELP, view_mode == DF_VIEW_TYPE_OPTIONS);
	set_cmd_enable(DF_CMD_FAVORITE_TAGS, is_media_or_items_view || view_mode == DF_VIEW_TYPE_TAGS);
	set_cmd_enable(DF_CMD_PIN_ITEM, is_media_or_items_view && (s->pin_item_key != 0 || s->focus_key != 0));

	const bool is_av_edit_view = view_mode == DF_VIEW_TYPE_EDIT && df_edit_view_edits_av();
	set_cmd_enable(DF_CMD_PLAY, (is_media_or_items_view || is_av_edit_view) && (can_play_media || is_playing));
	const bool can_seek_steps = (is_media_or_items_view || is_av_edit_view) && df_view_state_can_seek_steps(s);
	set_cmd_enable(DF_CMD_PLAYBACK_SEEK_BACK, can_seek_steps);
	set_cmd_enable(DF_CMD_PLAYBACK_SEEK_FORWARD, can_seek_steps);
	set_cmd_enable(DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SLIDESHOW, is_media_or_items_view && df_view_state_can_slideshow(s));
	set_cmd_enable(DF_CMD_PLAYBACK_AUTO_PLAY, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_AUTO_ADVANCE, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_LAST_PLAYED_POS, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_MENU, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_REPEAT_ALL, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_REPEAT_NONE, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_REPEAT_ONE, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_VOLUME_TOGGLE, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_VOLUME0, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_VOLUME100, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_VOLUME200, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_VOLUME25, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_VOLUME50, is_media_or_items_view);
	set_cmd_enable(DF_CMD_PLAYBACK_VOLUME75, is_media_or_items_view);

	const bool can_print = df_platform_can_print();
	set_cmd_visible(DF_CMD_PRINT, can_print);
	set_cmd_enable(DF_CMD_PRINT, can_process_local_files && can_print);

	set_cmd_enable(DF_CMD_RATE_1, can_save_metadata);
	set_cmd_enable(DF_CMD_RATE_2, can_save_metadata);
	set_cmd_enable(DF_CMD_RATE_3, can_save_metadata);
	set_cmd_enable(DF_CMD_RATE_4, can_save_metadata);
	set_cmd_enable(DF_CMD_RATE_5, can_save_metadata);
	set_cmd_enable(DF_CMD_RATE_NONE, can_save_metadata);
	set_cmd_enable(DF_CMD_RATE_REJECTED, can_save_metadata);
	set_cmd_enable(DF_CMD_REFRESH, true);

	const bool is_batch_view = view_mode == DF_VIEW_TYPE_BATCH;
	set_cmd_visible(DF_CMD_TOOL_REFRESH, is_batch_view);
	set_cmd_enable(DF_CMD_TOOL_REFRESH, is_batch_view && df_batch_can_refresh());
	set_cmd_enable(DF_CMD_TOOL_RUN,
	               !view_processing && ((view_mode == DF_VIEW_TYPE_RENAME && df_view_rename_can_run()) ||
	                                    (view_mode == DF_VIEW_TYPE_BATCH && df_batch_can_run())));
	update_toolbar_text(DF_CMD_TOOL_RUN, is_batch_view ? df_batch_run_text() : df_tt(DF_T_COMMAND_RENAME_FILES));

	set_cmd_enable(DF_CMD_LOCATE_RUN, view_mode == DF_VIEW_TYPE_LOCATE && df_locate_view_can_run());
	set_cmd_enable(DF_CMD_LOCATE_UNDO, view_mode == DF_VIEW_TYPE_LOCATE && df_locate_view_can_undo_nearby());

	set_cmd_enable(DF_CMD_REPEAT_TOGGLE, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SEARCH_RELATED, is_media_or_items_view && is_displaying_item);
	set_cmd_enable(DF_CMD_SELECT_ALL, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SELECT_INVERT, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SELECT_NOTHING, is_media_or_items_view && (has_selection || s->focus_key != 0));
	set_cmd_enable(DF_CMD_SHOW_RAW_PREVIEW, is_media_or_items_view);
	const df_texture_state* raw = current_raw(display);
	set_cmd_visible(DF_CMD_SHOW_RAW_NOW, is_media_or_items_view && raw != NULL);
	set_cmd_enable(DF_CMD_SHOW_RAW_NOW, is_media_or_items_view && raw && df_texture_state_is_preview(raw) &&
	                                        !df_texture_state_is_preview_rendering(raw));
	if (raw)
		set_disabled_reason(DF_CMD_SHOW_RAW_NOW,
		                    df_tt(df_texture_state_is_preview_rendering(raw) ? DF_T_PREVIEW_RENDERING
		                                                                     : DF_T_PREVIEW_RENDERED));

	set_cmd_enable(DF_CMD_SORT_DATE_CREATED, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_DATE_ORIGINAL, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_DATE_MODIFIED, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_DATES_ASCENDING, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_DATES_DESCENDING, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_NAMES_ASCENDING, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_NAMES_DESCENDING, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_SIZES_ASCENDING, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_SIZES_DESCENDING, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_DEF, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_NAME, is_media_or_items_view);
	set_cmd_enable(DF_CMD_SORT_SIZE, is_media_or_items_view);

	set_cmd_enable(DF_CMD_SYNC_ANALYZE, view_mode == DF_VIEW_TYPE_SYNC && !view_processing && df_sync_can_analyze(s));
	set_cmd_enable(DF_CMD_SYNC_RUN, view_mode == DF_VIEW_TYPE_SYNC && !view_processing && df_sync_can_run());

	const bool tags_review_shown = view_mode == DF_VIEW_TYPE_TAGS && df_tag_review_is_open();
	set_cmd_enable(DF_CMD_TAGS_RUN, view_mode == DF_VIEW_TYPE_TAGS && !view_processing &&
	                                    (tags_review_shown ? df_tag_review_can_run() : df_tags_can_run()));
	set_cmd_enable(DF_CMD_TAGS_UNDO, tags_review_shown && !view_processing && df_tag_review_can_undo(s));

	set_cmd_enable(DF_CMD_TOOL_ADJUST_DATE, can_save_metadata);
	const bool has_burner = df_has_burner();
	set_cmd_visible(DF_CMD_TOOL_BURN, has_burner);
	set_cmd_enable(DF_CMD_TOOL_BURN, has_selection && has_burner);
	set_cmd_enable(DF_CMD_TOOL_CONVERT, is_media_or_items_view && df_process_result_success(&photos_only_result));
	set_cmd_enable(DF_CMD_TOOL_COPY_TO_FOLDER, can_process_local_items);
	set_cmd_enable(DF_CMD_TOOL_DELETE, can_process_local_items);

	const bool can_wallpaper = df_can_set_desktop_wallpaper();
	set_cmd_visible(DF_CMD_TOOL_DESKTOP_BACKGROUND, can_wallpaper);
	set_cmd_enable(DF_CMD_TOOL_DESKTOP_BACKGROUND, is_media_or_items_view && sel_status.showing_image && can_wallpaper);

	set_cmd_enable(DF_CMD_TOOL_EDIT, is_media_or_items_view && df_view_state_can_edit_media(s));
	set_cmd_enable(DF_CMD_TOOL_EDIT_DESCRIPTION, can_save_metadata);
	set_cmd_enable(DF_CMD_TOOL_EDIT_METADATA, can_save_metadata);

	const bool can_share = df_platform_can_share_files() || df_platform_can_send_mail();
	set_cmd_visible(DF_CMD_TOOL_SHARE, can_share);
	set_cmd_enable(DF_CMD_TOOL_SHARE, can_process_local_files && can_share);

	const bool can_eject = df_platform_can_eject();
	set_cmd_visible(DF_CMD_TOOL_EJECT, can_eject);
	set_cmd_enable(DF_CMD_TOOL_EJECT, can_eject);

	const bool can_props = df_platform_can_show_file_properties();
	set_cmd_visible(DF_CMD_TOOL_FILE_PROPERTIES, can_props);
	set_cmd_enable(DF_CMD_TOOL_FILE_PROPERTIES, has_selection && can_props);

	set_cmd_enable(DF_CMD_TOOL_IMPORT, is_media_or_items_view);
	set_cmd_enable(DF_CMD_TOOL_LOCATE, can_save_metadata);
	set_cmd_enable(DF_CMD_TOOL_MOVE_TO_FOLDER, can_process_local_items);

	const bool is_movie_view = view_mode == DF_VIEW_TYPE_MOVIE;
	set_cmd_enable(DF_CMD_TOOL_MOVIE, is_media_or_items_view && (has_movie_selection || df_movie_view_has_clips()));
	const bool movie_io = is_movie_view && df_movie_view_project_io_active();
	const bool movie_editable = is_movie_view && !movie_io && !view_processing;
	set_cmd_enable(DF_CMD_TOOL_MOVIE_ADD, movie_editable);
	set_cmd_enable(DF_CMD_TOOL_MOVIE_ADD_TEXT, movie_editable);
	set_cmd_enable(DF_CMD_TOOL_MOVIE_OPEN, movie_editable);
	set_cmd_enable(DF_CMD_TOOL_MOVIE_SAVE, is_movie_view && !movie_io && df_movie_view_can_save_project());
	set_cmd_enable(DF_CMD_TOOL_MOVIE_REMOVE, movie_editable && df_movie_view_has_clips());
	set_cmd_enable(DF_CMD_TOOL_MOVIE_SEND_TO_END, movie_editable && df_movie_view_has_clips());
	set_cmd_enable(DF_CMD_TOOL_MOVIE_SELECT_ALL, is_movie_view && df_movie_view_has_clips());

	const bool movie_missing = is_movie_view && df_movie_view_has_missing_clips();
	set_cmd_visible(DF_CMD_TOOL_MOVIE_RELINK, movie_missing);
	set_cmd_enable(DF_CMD_TOOL_MOVIE_RELINK, movie_editable && movie_missing);

	const bool can_write_movies = df_frame_can_write_movies();
	set_cmd_visible(DF_CMD_TOOL_MOVIE_RENDER, can_write_movies);
	set_cmd_enable(DF_CMD_TOOL_MOVIE_RENDER,
	               is_movie_view && !view_processing && can_write_movies && df_movie_view_can_render());

	set_cmd_enable(DF_CMD_TOOL_NEW_FOLDER, is_media_or_items_view && has_save_folder);
	set_cmd_enable(DF_CMD_TOOL_OPEN_WITH, has_selection);
	set_cmd_enable(DF_CMD_TOOL_RENAME, can_process_local_items);
	/* In the edit view the rotate commands turn the edit, as its geometry row's buttons do; elsewhere they rotate the
	   selected files. */
	const bool can_rotate = can_save_pixels || can_edit_pixels;
	set_cmd_enable(DF_CMD_TOOL_ROTATE_ANTICLOCKWISE, can_rotate);
	set_cmd_enable(DF_CMD_TOOL_ROTATE_CLOCKWISE, can_rotate);
	set_cmd_enable(DF_CMD_TOOL_ROTATE_RESET, is_edit_view);
	set_cmd_enable(DF_CMD_TOOL_SAVE_CURRENT_VIDEO_FRAME, is_single_media_selection);

	const bool can_scan = df_can_scan();
	set_cmd_visible(DF_CMD_TOOL_SCAN, can_scan);
	set_cmd_enable(DF_CMD_TOOL_SCAN, is_media_or_items_view && can_scan);

	set_cmd_enable(DF_CMD_TOOL_SYNC, is_media_or_items_view);
	set_cmd_enable(DF_CMD_TOOL_TAG, can_save_metadata);
	set_cmd_enable(DF_CMD_VERBOSE_METADATA, is_media_or_items_view);

	set_cmd_enable(DF_CMD_VIEW_CLOSE,
	               (view_mode != DF_VIEW_TYPE_ITEMS && view_mode != DF_VIEW_TYPE_MEDIA) || s->is_full_screen);
	set_cmd_enable(DF_CMD_VIEW_CANCEL, view_processing);
	set_cmd_visible(DF_CMD_VIEW_CANCEL, view_processing);

	set_cmd_enable(DF_CMD_VIEW_FAVORITE_TAGS, is_media_or_items_view);
	set_cmd_enable(DF_CMD_VIEW_FULLSCREEN, is_media_or_items_view);
	set_cmd_enable(DF_CMD_VIEW_HELP, true);
	set_cmd_enable(DF_CMD_VIEW_ITEMS, view_mode != DF_VIEW_TYPE_ITEMS);
	set_cmd_enable(DF_CMD_VIEW_MAXIMIZE, true);
	set_cmd_enable(DF_CMD_VIEW_MINIMIZE, true);
	set_cmd_enable(DF_CMD_VIEW_RESTORE, true);
	set_cmd_enable(DF_CMD_VIEW_SHOW_SIDEBAR, is_items_view);

	set_cmd_enable(DF_CMD_VIEW_ZOOM, is_media_or_items_view && can_zoom);
	set_cmd_enable(DF_CMD_VIEW_ZOOM_FIT, is_media_or_items_view && can_zoom);
	set_cmd_enable(DF_CMD_VIEW_ZOOM_FIT_WIDTH, is_media_or_items_view && can_zoom);
	set_cmd_enable(DF_CMD_VIEW_ZOOM_FILL, is_media_or_items_view && can_zoom);
	set_cmd_enable(DF_CMD_VIEW_ZOOM_TOGGLE_FIT, is_media_or_items_view && can_zoom);

	const bool is_explore_globe = is_idle && view_mode == DF_VIEW_TYPE_EXPLORE &&
	                              df_explore_current_lens() != DF_EXPLORE_LENS_CALENDAR;
	set_cmd_enable(DF_CMD_VIEW_ZOOM_IN, is_explore_globe || (is_media_or_items_view && can_zoom));
	set_cmd_enable(DF_CMD_VIEW_ZOOM_OUT, is_explore_globe || (is_media_or_items_view && can_zoom));
	set_cmd_enable(DF_CMD_VIEW_ZOOM_PANE_FLIP,
	               is_media_or_items_view && display != NULL && df_display_state_is_comparison(display) && can_zoom);
	set_cmd_enable(DF_CMD_VIEW_ZOOM_100, is_media_or_items_view && can_zoom);
	set_cmd_enable(DF_CMD_MENU_ZOOM, is_media_or_items_view && can_zoom);
	set_cmd_enable(DF_CMD_MENU_ZOOM_NAVIGATOR, is_media_or_items_view && can_zoom);
	set_cmd_enable(DF_CMD_VIEW_ZOOM_NAVIGATOR_AUTO_HIDE, is_media_or_items_view && can_zoom);
	set_cmd_enable(DF_CMD_VIEW_ZOOM_NAVIGATOR_OFF, is_media_or_items_view && can_zoom);

	/* Disabled reasons from selection process results */
	if (is_media_or_items_view && !df_process_result_success(&save_metadata_result))
	{
		char rbuf[DF_LINE_CAP];
		const dd_string r = df_process_result_to_string(&save_metadata_result,
		                                                dd_slice_of((uint8_t*)rbuf, sizeof rbuf));
		static const df_command md_cmds[] = {
			DF_CMD_MENU_RATE_OR_LABEL,
			DF_CMD_RATE_1,
			DF_CMD_RATE_2,
			DF_CMD_RATE_3,
			DF_CMD_RATE_4,
			DF_CMD_RATE_5,
			DF_CMD_RATE_NONE,
			DF_CMD_RATE_REJECTED,
			DF_CMD_LABEL_APPROVED,
			DF_CMD_LABEL_NONE,
			DF_CMD_LABEL_REVIEW,
			DF_CMD_LABEL_SECOND,
			DF_CMD_LABEL_SELECT,
			DF_CMD_LABEL_TO_DO,
			DF_CMD_TOOL_ADJUST_DATE,
			DF_CMD_TOOL_EDIT_DESCRIPTION,
			DF_CMD_TOOL_EDIT_METADATA,
			DF_CMD_TOOL_LOCATE,
			DF_CMD_TOOL_TAG,
		};
		for (size_t i = 0; i < sizeof md_cmds / sizeof md_cmds[0]; ++i)
		{
			set_disabled_reason(md_cmds[i], r);
		}
	}
	if (is_media_or_items_view && !df_process_result_success(&save_pixels_result))
	{
		char rbuf[DF_LINE_CAP];
		const dd_string r = df_process_result_to_string(&save_pixels_result, dd_slice_of((uint8_t*)rbuf, sizeof rbuf));
		set_disabled_reason(DF_CMD_TOOL_ROTATE_ANTICLOCKWISE, r);
		set_disabled_reason(DF_CMD_TOOL_ROTATE_CLOCKWISE, r);
	}
	if (is_media_or_items_view && !df_process_result_success(&photos_only_result))
	{
		char rbuf[DF_LINE_CAP];
		const dd_string r = df_process_result_to_string(&photos_only_result, dd_slice_of((uint8_t*)rbuf, sizeof rbuf));
		set_disabled_reason(DF_CMD_TOOL_CONVERT, r);
	}
	if (is_media_or_items_view && !df_process_result_success(&local_files_result))
	{
		char rbuf[DF_LINE_CAP];
		const dd_string r = df_process_result_to_string(&local_files_result, dd_slice_of((uint8_t*)rbuf, sizeof rbuf));
		set_disabled_reason(DF_CMD_PRINT, r);
		set_disabled_reason(DF_CMD_TOOL_SHARE, r);
	}
	if (is_media_or_items_view && !df_process_result_success(&local_items_result))
	{
		char rbuf[DF_LINE_CAP];
		const dd_string r = df_process_result_to_string(&local_items_result, dd_slice_of((uint8_t*)rbuf, sizeof rbuf));
		static const df_command li_cmds[] = {
			DF_CMD_TOOL_COPY_TO_FOLDER,
			DF_CMD_TOOL_DELETE,
			DF_CMD_TOOL_MOVE_TO_FOLDER,
			DF_CMD_TOOL_RENAME,
			DF_CMD_EDIT_COPY,
			DF_CMD_EDIT_COPY_ITEM_PATH,
			DF_CMD_EDIT_CUT,
		};
		for (size_t i = 0; i < sizeof li_cmds / sizeof li_cmds[0]; ++i)
		{
			set_disabled_reason(li_cmds[i], r);
		}
	}

	set_disabled_reason(DF_CMD_TOOL_EDIT,
	                    df_command_enabled(DF_CMD_TOOL_EDIT) ? (dd_string){0} : df_tt(DF_T_NOT_SUPPORTED_PHOTO_EDIT));
	{
		const dd_string analyze_reason = view_processing ? df_tt(DF_T_PROCESSING_FILES) : (dd_string){0};
		set_disabled_reason(DF_CMD_IMPORT_ANALYZE, analyze_reason);
		set_disabled_reason(DF_CMD_SYNC_ANALYZE, analyze_reason);
	}

	if (view_mode == DF_VIEW_TYPE_BATCH)
	{
		uint8_t reason_buf[DF_LINE_CAP];
		set_disabled_reason(DF_CMD_TOOL_RUN, df_batch_run_blocked_reason(dd_slice_of(reason_buf, sizeof reason_buf)));
	}
	else if (view_mode == DF_VIEW_TYPE_RENAME)
	{
		uint8_t reason_buf[DF_LINE_CAP];
		set_disabled_reason(DF_CMD_TOOL_RUN,
		                    df_view_rename_run_blocked_reason(dd_slice_of(reason_buf, sizeof reason_buf)));
	}
	else
	{
		set_disabled_reason(DF_CMD_TOOL_RUN, (dd_string){0});
	}

	set_disabled_reason(DF_CMD_TAGS_RUN, (view_mode == DF_VIEW_TYPE_TAGS && !tags_review_shown && !view_processing &&
	                                      df_tags_showing_results())
	                                         ? df_tt(DF_T_RUN_NEEDS_REFRESH)
	                                         : (dd_string){0});

	/* Checked states */
	set_cmd_checked(DF_CMD_PLAYBACK_AUTO_PLAY, st->auto_play);
	set_cmd_checked(DF_CMD_PLAYBACK_AUTO_ADVANCE, st->auto_advance);
	set_cmd_checked(DF_CMD_PLAYBACK_LAST_PLAYED_POS, st->last_played_pos);
	set_cmd_checked(DF_CMD_PLAYBACK_REPEAT_ONE, st->repeat == DF_REPEAT_ONE);
	set_cmd_checked(DF_CMD_PLAYBACK_REPEAT_ALL, st->repeat == DF_REPEAT_ALL);
	set_cmd_checked(DF_CMD_PLAYBACK_REPEAT_NONE, st->repeat == DF_REPEAT_NONE);
	set_cmd_checked(DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS, st->other_screen_captions);
	set_cmd_checked(DF_CMD_PLAY, is_playing_media);
	set_cmd_checked(DF_CMD_SLIDESHOW, is_slideshow);

	set_cmd_checked(DF_CMD_PIN_ITEM, s->pin_item_key != 0);
	set_cmd_checked(DF_CMD_OPTION_HIGHLIGHT_LARGE_ITEMS, st->highlight_large_items);
	set_cmd_checked(DF_CMD_SORT_DATES_DESCENDING, st->sort_dates_descending);
	set_cmd_checked(DF_CMD_SORT_DATES_ASCENDING, !st->sort_dates_descending);
	set_cmd_checked(DF_CMD_SORT_NAMES_DESCENDING, st->sort_names_descending);
	set_cmd_checked(DF_CMD_SORT_NAMES_ASCENDING, !st->sort_names_descending);
	set_cmd_checked(DF_CMD_SORT_SIZES_ASCENDING, st->sort_sizes_ascending);
	set_cmd_checked(DF_CMD_SORT_SIZES_DESCENDING, !st->sort_sizes_ascending);
	set_cmd_checked(DF_CMD_VIEW_SHOW_SIDEBAR, st->show_sidebar);
	set_cmd_checked(DF_CMD_VIEW_OTHER_SCREEN, st->show_other_screen);
	set_cmd_checked(DF_CMD_OPTION_SCALE_UP, st->scale_up);
	set_cmd_checked(DF_CMD_OPTION_SHOW_ROTATED, st->show_rotated);
	set_cmd_checked(DF_CMD_VERBOSE_METADATA, st->verbose_metadata);
	set_cmd_checked(DF_CMD_SHOW_RAW_PREVIEW, st->raw_preview);
	set_cmd_checked(DF_CMD_VIEW_ZOOM_NAVIGATOR_AUTO_HIDE, st->zoom_navigator == DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE);
	set_cmd_checked(DF_CMD_VIEW_ZOOM_NAVIGATOR_OFF, st->zoom_navigator == DF_ZOOM_NAVIGATOR_MODE_OFF);

	const df_zoom_scale_mode zmode = display != NULL
	                                     ? df_zoom_view_state_mode(df_display_state_current_zoom_state(display))
	                                     : DF_ZOOM_SCALE_FIT;
	set_cmd_checked(DF_CMD_VIEW_ZOOM_FIT, display != NULL && zmode == DF_ZOOM_SCALE_FIT);
	set_cmd_checked(DF_CMD_VIEW_ZOOM_FIT_WIDTH, display != NULL && zmode == DF_ZOOM_SCALE_FIT_WIDTH);
	set_cmd_checked(DF_CMD_VIEW_ZOOM_FILL, display != NULL && zmode == DF_ZOOM_SCALE_FILL);
	set_cmd_checked(DF_CMD_EDIT_ITEM_PREVIEW, is_edit_view && df_edit_view_preview_mode());
	set_cmd_checked(DF_CMD_VIEW_ITEMS, view_mode == DF_VIEW_TYPE_ITEMS);
	set_cmd_checked(DF_CMD_BROWSE_RECURSIVE, df_search_has_recursive_selector(&s->search));
	set_cmd_checked(DF_CMD_FILTER_PHOTOS, df_filter_has_group(&s->filter, &df_file_group_photo));
	set_cmd_checked(DF_CMD_FILTER_VIDEOS, df_filter_has_group(&s->filter, &df_file_group_video));
	set_cmd_checked(DF_CMD_FILTER_AUDIO, df_filter_has_group(&s->filter, &df_file_group_audio));
	set_cmd_checked(DF_CMD_LARGE_FONT, st->large_font);
	set_cmd_checked(DF_CMD_VIEW_FULLSCREEN, s->is_full_screen);
	set_cmd_checked(DF_CMD_OPTION_TOGGLE_DETAILS, all_groups_show_details(s));
	set_cmd_checked(DF_CMD_VIEW_FAVORITE_TAGS, st->sidebar.show_favorite_tags_only);

	set_cmd_checked(DF_CMD_GROUP_ALBUM, s->group_order == DF_GROUP_BY_ALBUM_SHOW);
	set_cmd_checked(DF_CMD_GROUP_YEAR, s->group_order == DF_GROUP_BY_YEAR);
	set_cmd_checked(DF_CMD_GROUP_ARTIST, s->group_order == DF_GROUP_BY_ARTIST);
	set_cmd_checked(DF_CMD_GROUP_GENRE, s->group_order == DF_GROUP_BY_GENRE);
	set_cmd_checked(DF_CMD_GROUP_ASPECT_RATIO, s->group_order == DF_GROUP_BY_ASPECT_RATIO);
	set_cmd_checked(DF_CMD_GROUP_CAMERA, s->group_order == DF_GROUP_BY_CAMERA);
	set_cmd_checked(DF_CMD_GROUP_CREATED, s->group_order == DF_GROUP_BY_DATE_CREATED);
	set_cmd_checked(DF_CMD_GROUP_ORIGINAL, s->group_order == DF_GROUP_BY_DATE_ORIGINAL);
	set_cmd_checked(DF_CMD_GROUP_PRESENCE, s->group_order == DF_GROUP_BY_PRESENCE);
	set_cmd_checked(DF_CMD_GROUP_FILE_TYPE, s->group_order == DF_GROUP_BY_FILE_TYPE);
	set_cmd_checked(DF_CMD_GROUP_LOCATION, s->group_order == DF_GROUP_BY_LOCATION);
	set_cmd_checked(DF_CMD_GROUP_MODIFIED, s->group_order == DF_GROUP_BY_DATE_MODIFIED);
	set_cmd_checked(DF_CMD_GROUP_PIXELS, s->group_order == DF_GROUP_BY_RESOLUTION);
	set_cmd_checked(DF_CMD_GROUP_RATING, s->group_order == DF_GROUP_BY_RATING_LABEL);
	set_cmd_checked(DF_CMD_GROUP_SHUFFLE, s->group_order == DF_GROUP_BY_SHUFFLE);
	set_cmd_checked(DF_CMD_GROUP_SIZE, s->group_order == DF_GROUP_BY_SIZE);
	set_cmd_checked(DF_CMD_GROUP_EXTENSION, s->group_order == DF_GROUP_BY_EXTENSION);
	set_cmd_checked(DF_CMD_GROUP_FOLDER, s->group_order == DF_GROUP_BY_FOLDER);

	set_cmd_checked(DF_CMD_SORT_DEF, s->sort_order == DF_SORT_BY_DEF);
	set_cmd_checked(DF_CMD_SORT_NAME, s->sort_order == DF_SORT_BY_NAME);
	set_cmd_checked(DF_CMD_SORT_SIZE, s->sort_order == DF_SORT_BY_SIZE);
	set_cmd_checked(DF_CMD_SORT_DATE_CREATED, s->sort_order == DF_SORT_BY_DATE_CREATED);
	set_cmd_checked(DF_CMD_SORT_DATE_ORIGINAL, s->sort_order == DF_SORT_BY_DATE_ORIGINAL);
	set_cmd_checked(DF_CMD_SORT_DATE_MODIFIED, s->sort_order == DF_SORT_BY_DATE_MODIFIED);

	set_cmd_checked(DF_CMD_ENGLISH, df_text_ieq(df_text_language(), df_cs("en")));
	set_cmd_checked(DF_CMD_PLAYBACK_VOLUME200, st->media_volume == DF_MEDIA_VOLUME_BOOST);
	set_cmd_checked(DF_CMD_PLAYBACK_VOLUME100, st->media_volume == df_media_volumes[0]);
	set_cmd_checked(DF_CMD_PLAYBACK_VOLUME75, st->media_volume == df_media_volumes[1]);
	set_cmd_checked(DF_CMD_PLAYBACK_VOLUME50, st->media_volume == df_media_volumes[2]);
	set_cmd_checked(DF_CMD_PLAYBACK_VOLUME25, st->media_volume == df_media_volumes[3]);
	set_cmd_checked(DF_CMD_PLAYBACK_VOLUME0, st->media_volume == df_media_volumes[4]);

	cmd_icons[DF_CMD_PLAY] = is_playing_media ? DF_ICON_PAUSE : DF_ICON_PLAY;
	cmd_icons[DF_CMD_SLIDESHOW] = is_slideshow ? DF_ICON_PAUSE : DF_ICON_SLIDESHOW;
	cmd_icons[DF_CMD_VIEW_FULLSCREEN] = s->is_full_screen ? DF_ICON_FULLSCREEN_EXIT : DF_ICON_FULLSCREEN;
	cmd_icons[DF_CMD_PLAYBACK_VOLUME_TOGGLE] = (uint32_t)df_commands_sound_icon();
	cmd_icons[DF_CMD_REPEAT_TOGGLE] = (uint32_t)df_commands_repeat_toggle_icon();
	cmd_icons[DF_CMD_FAVORITE] = s->search_is_favorite ? DF_ICON_STAR_SOLID : DF_ICON_STAR;

	{
		char sum_buf[DF_LINE_CAP];
		const dd_string summary_text = df_format_items_summary(df_view_state_effective_group_order(s), s->sort_order,
		                                                       &s->summary_shown,
		                                                       df_index_state_is_init_complete(s->item_index),
		                                                       dd_slice_of((uint8_t*)sum_buf, sizeof sum_buf));
		update_toolbar_text(DF_CMD_MENU_GROUP_TOOLBAR, summary_text);

		uint8_t cnt_buf[64];
		size_t cnt_len = 0;
		(void)txt_str_format_count(df_view_state_count_total(s, &df_file_group_photo), true,
		                           dd_slice_of(cnt_buf, sizeof cnt_buf), &cnt_len);
		update_toolbar_text(DF_CMD_FILTER_PHOTOS, dd_string_make(cnt_buf, cnt_len));
		(void)txt_str_format_count(df_view_state_count_total(s, &df_file_group_video), true,
		                           dd_slice_of(cnt_buf, sizeof cnt_buf), &cnt_len);
		update_toolbar_text(DF_CMD_FILTER_VIDEOS, dd_string_make(cnt_buf, cnt_len));
		(void)txt_str_format_count(df_view_state_count_total(s, &df_file_group_audio), true,
		                           dd_slice_of(cnt_buf, sizeof cnt_buf), &cnt_len);
		update_toolbar_text(DF_CMD_FILTER_AUDIO, dd_string_make(cnt_buf, cnt_len));
	}

	if (view_mode == DF_VIEW_TYPE_ITEMS)
	{
		char sel_buf[DF_LINE_CAP];
		const dd_string sel_text = df_format_selection_summary(&s->selected,
		                                                       dd_slice_of((uint8_t*)sel_buf, sizeof sel_buf));
		if (sel_text.len == 0)
		{
			update_toolbar_text(DF_CMD_MENU_OPEN_STATUS, df_tt(DF_T_COMMAND_OPEN));
		}
		else
		{
			char open_buf[DF_LINE_CAP];
			const dd_string open_lbl = df_tt(DF_T_COMMAND_OPEN);
			(void)snprintf(open_buf, sizeof open_buf, "%.*s \xC2\xB7 %.*s", (int)open_lbl.len, (const char*)open_lbl.p,
			               (int)sel_text.len, (const char*)sel_text.p);
			update_toolbar_text(DF_CMD_MENU_OPEN_STATUS, dd_string_cstr(open_buf));
		}
	}

	if (w != NULL)
	{
		ui_commands_changed(df_frame_window());
	}
}

/* ---- Utility helpers ported from app_commands.cpp ------------------------------------------------------------ */

bool df_can_process_selection_or_explain(const df_view_state* s, dd_string title, df_process_items_type type)
{
	const df_process_result res = df_view_state_selection_process_result(s, type);
	if (df_process_result_success(&res))
	{
		return true;
	}
	const dd_allocator* alloc = df_alloc();
	uint8_t* msg_buf = dd_alloc(alloc, DF_MESSAGE_CAP);
	if (msg_buf == NULL)
	{
		(void)df_dialog_message(DF_ICON_ERROR, title, dd_status_name(DD_NO_MEMORY), NULL, NULL);
		return false;
	}
	const dd_string msg = df_process_result_to_string(&res, dd_slice_of(msg_buf, DF_MESSAGE_CAP));
	(void)df_dialog_message(DF_ICON_ERROR, title, msg, NULL, NULL);
	dd_free(alloc, msg_buf, DF_MESSAGE_CAP);
	return false;
}

dd_string df_selected_external_tool_target(const df_item_set* selected_items)
{
	if (selected_items == NULL || selected_items->items.count != 1 || df_item_set_has_folders(selected_items))
	{
		return (dd_string){0};
	}
	const df_item* first = df_item_set_at(selected_items, 0);
	if (first == NULL)
	{
		return (dd_string){0};
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string p = df_item_path(first, dd_slice_of(path_buf, sizeof path_buf));
	return p.len > 0 ? df_intern(p) : (dd_string){0};
}

df_quadd df_rotate_command_crop_bounds(ld_size dimensions, dd_orientation stored_orientation,
                                       draw_simple_transform transform, bool show_rotated)
{
	const dd_orientation current_orientation = show_rotated ? stored_orientation : DD_ORIENTATION_TOP_LEFT;
	const df_quadd q = df_quadd_from_size(dimensions);
	const draw_simple_transform t = draw_orientation_transform(current_orientation);
	draw_simple_transform inv = t;
	if (t == DRAW_SIMPLE_ROT_90)
	{
		inv = DRAW_SIMPLE_ROT_270;
	}
	else if (t == DRAW_SIMPLE_ROT_270)
	{
		inv = DRAW_SIMPLE_ROT_90;
	}
	const df_quadd unrotated = df_quadd_transform(q, inv);
	return df_quadd_transform(unrotated, transform);
}

static void record_copy_or_move(df_view_state* s, df_icon icon, dd_string title, dd_view_string files,
                                dd_view_string folders, dd_view_string made_files, dd_view_string made_folders,
                                bool is_move)
{
	const bool pairs = files.len == made_files.len && folders.len == made_folders.len;

	df_array made_items;
	df_array_init(&made_items, sizeof(dd_string));

	for (size_t i = 0; i < made_files.len; ++i)
	{
		bool is_sidecar = false;
		if (pairs)
		{
			for (size_t j = 0; j < files.len; ++j)
			{
				if (df_index_state_is_sidecar_of(s->item_index, files.p[j], files.p[i]))
				{
					is_sidecar = true;
					break;
				}
			}
		}
		if (!is_sidecar)
		{
			dd_string* dst = (dd_string*)df_array_push(&made_items);
			if (dst != NULL)
			{
				*dst = made_files.p[i];
			}
		}
	}

	if (is_move && pairs)
	{
		df_array moved_folders;
		df_array_init(&moved_folders, sizeof(df_folder_move));
		for (size_t i = 0; i < folders.len; ++i)
		{
			df_folder_move* m = (df_folder_move*)df_array_push(&moved_folders);
			if (m != NULL)
			{
				m->from = folders.p[i];
				m->to = made_folders.p[i];
			}
		}
		const df_folder_move_view folder_moves = {(const df_folder_move*)moved_folders.p, moved_folders.count};
		df_index_state_paths_moved_folders(s->item_index, folder_moves);
		df_view_state_move_changed_folders(s, folder_moves);
		df_array_free(&moved_folders);

		df_array moved_files;
		df_array_init(&moved_files, sizeof(df_folder_move));
		for (size_t i = 0; i < files.len; ++i)
		{
			df_folder_move* m = (df_folder_move*)df_array_push(&moved_files);
			if (m != NULL)
			{
				m->from = files.p[i];
				m->to = made_files.p[i];
			}
		}
		const df_folder_move_view file_moves = {(const df_folder_move*)moved_files.p, moved_files.count};
		df_index_state_paths_moved_files(s->item_index, file_moves);
		df_array_free(&moved_files);
		df_view_state_move_changed_files(s, files, made_files);
	}

	df_view_state_record_change(s, icon, title, (dd_view_string){(const dd_string*)made_items.p, made_items.count});
	df_array_free(&made_items);
}

void df_record_dropped_files(df_view_state* s, df_icon icon, dd_string title, dd_view_string given,
                             dd_view_u8 given_is_folder, dd_view_string made_files, dd_view_string made_folders,
                             bool is_move)
{
	(void)made_folders;
	if (given.len == 0 || given.len != made_files.len || given.len != given_is_folder.len)
	{
		df_view_state_record_change(s, icon, title, made_files);
		return;
	}

	df_array files;
	df_array folders;
	df_array landed_files;
	df_array landed_folders;
	df_array_init(&files, sizeof(dd_string));
	df_array_init(&folders, sizeof(dd_string));
	df_array_init(&landed_files, sizeof(dd_string));
	df_array_init(&landed_folders, sizeof(dd_string));

	for (size_t i = 0; i < given.len; ++i)
	{
		if (given_is_folder.p[i] != 0)
		{
			dd_string* f = (dd_string*)df_array_push(&folders);
			dd_string* lf = (dd_string*)df_array_push(&landed_folders);
			if (f != NULL) *f = given.p[i];
			if (lf != NULL) *lf = made_files.p[i];
		}
		else
		{
			dd_string* f = (dd_string*)df_array_push(&files);
			dd_string* lf = (dd_string*)df_array_push(&landed_files);
			if (f != NULL) *f = given.p[i];
			if (lf != NULL) *lf = made_files.p[i];
		}
	}

	record_copy_or_move(s, icon, title, (dd_view_string){(const dd_string*)files.p, files.count},
	                    (dd_view_string){(const dd_string*)folders.p, folders.count},
	                    (dd_view_string){(const dd_string*)landed_files.p, landed_files.count},
	                    (dd_view_string){(const dd_string*)landed_folders.p, landed_folders.count}, is_move);

	df_array_free(&files);
	df_array_free(&folders);
	df_array_free(&landed_files);
	df_array_free(&landed_folders);
}

dd_status df_folders_among(dd_view_string paths, df_array* out_is_folder)
{
	if (out_is_folder == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	df_array_clear(out_is_folder);
	for (size_t i = 0; i < paths.len; ++i)
	{
		uint8_t* slot = (uint8_t*)df_array_push(out_is_folder);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		sys_file_info fi;
		const dd_status st = sys_path_info(paths.p[i], &fi, NULL);
		*slot = (st == DD_OK && fi.kind == SYS_KIND_DIRECTORY) ? 1u : 0u;
	}
	return DD_OK;
}

/* ---- Dynamic menu queries ------------------------------------------------------------------------------------ */

void df_commands_set_track_list(df_command_list commands)
{
	track_commands_len = df_min_size(commands.len, DF_MAX_TRACK_COMMANDS);
	if (track_commands_len > 0 && commands.p != NULL)
	{
		memcpy(track_commands_buf, commands.p, track_commands_len * sizeof(uint32_t));
	}
}

void df_commands_set_overflow_list(df_command_list commands)
{
	overflow_commands_len = df_min_size(commands.len, DF_MAX_TRACK_COMMANDS);
	if (overflow_commands_len > 0 && commands.p != NULL)
	{
		memcpy(overflow_commands_buf, commands.p, overflow_commands_len * sizeof(uint32_t));
	}
}

df_command_list df_commands_overflow_list_for_test(void)
{
	return (df_command_list){overflow_commands_buf, overflow_commands_len};
}

static void add_command_list_choices(ui_reply* reply, const uint32_t* ids, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		const uint32_t id = ids[i];
		if (id == 0)
		{
			ui_choice sep = {.flags = UI_CHOICE_SEPARATOR};
			(void)ui_reply_choice(reply, &sep);
			continue;
		}
		if (!df_command_visible((df_command)id))
		{
			continue;
		}
		ui_choice c;
		memset(&c, 0, sizeof c);
		c.command = id;
		c.text = df_command_text((df_command)id);
		c.icon = df_command_icon((df_command)id);
		if (!df_command_enabled((df_command)id))
		{
			c.flags |= UI_CHOICE_DISABLED;
		}
		if (df_command_checked((df_command)id))
		{
			c.flags |= UI_CHOICE_CHECKED;
		}
		(void)ui_reply_choice(reply, &c);
	}
}

static const dd_string grading_labels[DF_COMMAND_COUNT] = {
	[DF_CMD_LABEL_SELECT] = DD_STR("Select"),     [DF_CMD_LABEL_SECOND] = DD_STR("Second"),
	[DF_CMD_LABEL_APPROVED] = DD_STR("Approved"), [DF_CMD_LABEL_REVIEW] = DD_STR("Review"),
	[DF_CMD_LABEL_TO_DO] = DD_STR("To Do"),
};

df_grading_summary df_selection_grading(const df_item_set* selected)
{
	df_grading_summary summary = {0};
	if (!df_item_set_is_empty(selected))
	{
		const df_item* first = df_item_set_at(selected, 0);
		summary.label = df_item_label(first);
		summary.all_starred = first->rating > 0;
		for (size_t i = 1; i < df_item_set_count(selected) && (summary.all_starred || summary.label.len != 0); ++i)
		{
			const df_item* item = df_item_set_at(selected, i);
			if (item->rating <= 0) summary.all_starred = false;
			if (summary.label.len != 0 && !df_text_ieq(summary.label, df_item_label(item)))
			{
				summary.label = df_string_empty();
			}
		}
	}
	return summary;
}

static void grading_choices(const df_item_set* selected, ui_reply* reply)
{
	static const df_command ids[] = {DF_CMD_RATE_REJECTED,  DF_CMD_LABEL_SELECT, DF_CMD_LABEL_SECOND,
	                                 DF_CMD_LABEL_APPROVED, DF_CMD_LABEL_REVIEW, DF_CMD_LABEL_TO_DO,
	                                 DF_CMD_LABEL_NONE};
	const df_grading_summary summary = df_selection_grading(selected);
	for (size_t i = 0; i < sizeof ids / sizeof ids[0]; ++i)
	{
		const df_command id = ids[i];
		if (i == 1 && ui_reply_choice(reply, &(ui_choice){.flags = UI_CHOICE_SEPARATOR}) != DD_OK) break;
		if (!df_command_visible(id)) continue;
		char keys[64], detail[DF_LINE_CAP] = {0};
		const dd_slice_u8 buf = dd_slice_of(detail, sizeof detail);
		const bool enabled = df_command_enabled(id);
		if (enabled && id == DF_CMD_RATE_REJECTED && summary.all_starred)
		{
			df_text_copy(buf, df_tt(DF_T_LABEL_REJECT_REPLACES_RATING));
		}
		else if (enabled && grading_labels[id].len != 0 && summary.label.len != 0 &&
		         !df_text_ieq(summary.label, grading_labels[id]))
		{
			df_format1(df_tt(DF_T_LABEL_REPLACES_FMT), df_format_label(summary.label), buf);
		}
		const dd_string shortcut = ui_command_keys_text(&cmd_table[id], dd_slice_of(keys, sizeof keys));
		if (shortcut.len != 0 && detail[0] != 0) df_text_append(buf, df_cs("  "));
		const ui_choice choice = {.command = id,
		                          .text = df_command_text(id),
		                          .icon = df_command_icon(id),
		                          .detail = df_text_append(buf, shortcut),
		                          .flags = enabled ? 0u : UI_CHOICE_DISABLED};
		const dd_status status = ui_reply_choice(reply, &choice);
		if (status != DD_OK)
		{
			df_log(df_cs("Rate or Label"), dd_status_name(status));
			break;
		}
	}
}

bool df_commands_query_menu(uint32_t section, uint64_t item, ui_reply* reply)
{
	(void)item;
	df_view_state* s = df_view_state_instance();

	switch (section)
	{
	case DF_DYN_MENU_COMMANDS: add_command_list_choices(reply, track_commands_buf, track_commands_len); return true;
	case DF_DYN_MENU_GRADING: grading_choices(&s->selected, reply); return true;

	case DF_DYN_MENU_BAR_MORE:
		add_command_list_choices(reply, overflow_commands_buf, overflow_commands_len);
		return true;

	case DF_DYN_MENU_RECENT_CHANGES:
		for (size_t i = 0; i < s->session_change_count; ++i)
		{
			const df_session_change* ch = &s->session_changes[i];
			char cnt_buf[128];
			const dd_string cnt_str = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)ch->paths.count, 0,
			                                           dd_slice_of((uint8_t*)cnt_buf, sizeof cnt_buf));
			char row_buf[DF_LINE_CAP];
			const dd_slice_u8 row = dd_slice_of(row_buf, sizeof row_buf);
			(void)df_text_copy(row, df_cs(ch->what));
			(void)df_text_append(row, df_cs(" \xC2\xB7 "));
			ui_choice c = {.text = df_text_append(row, cnt_str),
			               .command = DF_CMD_MENU_RECENT_CHANGES,
			               .icon = (uint32_t)ch->icon,
			               .item = (uint64_t)i + 1u};
			(void)ui_reply_choice(reply, &c);
		}
		if (s->bulk_change != NULL)
		{
			ui_choice sep = {.flags = UI_CHOICE_SEPARATOR};
			(void)ui_reply_choice(reply, &sep);
			const dd_string undo_lbl = df_tt(DF_T_BUTTON_CANCEL_OPERATION);
			char row_buf[DF_LINE_CAP];
			(void)snprintf(row_buf, sizeof row_buf, "%.*s", (int)undo_lbl.len, (const char*)undo_lbl.p);
			ui_choice c = {.text = dd_string_cstr(row_buf),
			               .command = DF_CMD_MENU_RECENT_CHANGES,
			               .icon = DF_ICON_UNDO,
			               .item = DF_RECENT_CHANGES_BULK_ITEM};
			(void)ui_reply_choice(reply, &c);
		}
		return true;

	case DF_DYN_MENU_ZOOM:
	{
		static const double ladder[] = {0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 3.0, 4.0};
		const int32_t current_scale = s->display != NULL ? df_display_state_zoom_scale_percent(s->display) : 0;
		const bool can_z = s->display != NULL && df_display_state_can_zoom(s->display);
		for (size_t i = 0; i < sizeof ladder / sizeof ladder[0]; ++i)
		{
			const int32_t pct = (int32_t)(ladder[i] * 100.0 + 0.5);
			char txt[32];
			(void)snprintf(txt, sizeof txt, "%d%%", (int)pct);
			ui_choice c = {
				.text = dd_string_cstr(txt),
				.command = DF_CMD_MENU_ZOOM,
				.item = (uint64_t)pct,
				.flags = (uint32_t)((current_scale == pct ? UI_CHOICE_CHECKED : 0u) |
			                        (!can_z ? UI_CHOICE_DISABLED : 0u)),
			};
			(void)ui_reply_choice(reply, &c);
		}
		if (s->display != NULL && df_display_state_is_comparison(s->display))
		{
			ui_choice sep = {.flags = UI_CHOICE_SEPARATOR};
			(void)ui_reply_choice(reply, &sep);
			ui_choice flip = {
				.text = df_command_text(DF_CMD_VIEW_ZOOM_PANE_FLIP),
				.command = DF_CMD_VIEW_ZOOM_PANE_FLIP,
				.icon = DF_ICON_SWAP,
			};
			(void)ui_reply_choice(reply, &flip);
		}
		return true;
	}

	case DF_DYN_MENU_PLAYBACK:
	{
		if (df_command_visible(DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS))
		{
			ui_choice sep = {.flags = UI_CHOICE_SEPARATOR};
			(void)ui_reply_choice(reply, &sep);
			ui_choice other = {
				.text = df_command_text(DF_CMD_VIEW_OTHER_SCREEN),
				.command = DF_CMD_VIEW_OTHER_SCREEN,
				.icon = DF_ICON_OTHER_SCREEN,
				.flags = df_command_checked(DF_CMD_VIEW_OTHER_SCREEN) ? UI_CHOICE_CHECKED : 0u,
			};
			(void)ui_reply_choice(reply, &other);
			ui_choice caps = {
				.text = df_command_text(DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS),
				.command = DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS,
				.flags = df_command_checked(DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS) ? UI_CHOICE_CHECKED : 0u,
			};
			(void)ui_reply_choice(reply, &caps);
		}
		pf_audio_device devs[16];
		size_t dev_count = 0;
		if (pf_audio_devices((pf_audio_device_slice){devs, 16}, &dev_count) == DD_OK && dev_count > 0)
		{
			ui_choice sep = {.flags = UI_CHOICE_SEPARATOR};
			(void)ui_reply_choice(reply, &sep);
			ui_choice hdr = {.text = df_tt(DF_T_AUDIO_OUTPUT_TITLE), .flags = UI_CHOICE_HEADING};
			(void)ui_reply_choice(reply, &hdr);
			for (size_t i = 0; i < dev_count && i < 16; ++i)
			{
				ui_choice c = {
					.text = dd_string_cstr(devs[i].name),
					.command = DF_CMD_MENU_PLAYBACK,
					.item = (uint64_t)i + 1u,
					.flags = devs[i].current ? UI_CHOICE_CHECKED : 0u,
				};
				(void)ui_reply_choice(reply, &c);
			}
		}
		const df_display_state* d = df_view_state_instance()->display;
		if (d == NULL || !df_display_state_is_one(d) || d->session == NULL)
		{
			return true;
		}
		if (d->player_media_info.has_multiple_audio_streams)
		{
			const ui_choice sep = {.flags = UI_CHOICE_SEPARATOR};
			const ui_choice heading = {.text = df_tt(DF_T_AUDIO_TRACKS_TITLE), .flags = UI_CHOICE_HEADING};
			(void)ui_reply_choice(reply, &sep);
			(void)ui_reply_choice(reply, &heading);
			int32_t number = 0;
			for (size_t i = 0; i < d->player_media_info.streams.count; ++i)
			{
				const df_av_stream_info* stream = df_array_at(&d->player_media_info.streams, i);
				if (stream->type == DF_AV_STREAM_AUDIO)
				{
					char label[DF_LINE_CAP];
					const ui_choice row = {
						.text = df_format_audio_stream_name(stream, ++number, dd_slice_of(label, sizeof label)),
						.command = DF_CMD_MENU_PLAYBACK,
						.item = DF_PLAYBACK_AUDIO_BASE + (uint64_t)stream->index,
						.flags = stream->is_playing ? UI_CHOICE_CHECKED : 0u,
					};
					(void)ui_reply_choice(reply, &row);
				}
			}
		}
		size_t videos = 0;
		for (size_t i = 0; i < d->player_media_info.streams.count; ++i)
		{
			const df_av_stream_info* stream = df_array_at(&d->player_media_info.streams, i);
			videos += stream->type == DF_AV_STREAM_VIDEO && !stream->is_attached_picture ? 1u : 0u;
		}
		if (videos > 1)
		{
			const ui_choice sep = {.flags = UI_CHOICE_SEPARATOR};
			const ui_choice heading = {.text = df_tt(DF_T_COMMAND_FILTER_VIDEOS), .flags = UI_CHOICE_HEADING};
			(void)ui_reply_choice(reply, &sep);
			(void)ui_reply_choice(reply, &heading);
			size_t number = 0;
			for (size_t i = 0; i < d->player_media_info.streams.count; ++i)
			{
				const df_av_stream_info* stream = df_array_at(&d->player_media_info.streams, i);
				if (stream->type == DF_AV_STREAM_VIDEO && !stream->is_attached_picture)
				{
					const dd_string name = stream->title.len > 0 ? stream->title : stream->codec;
					char label[DF_LINE_CAP];
					(void)snprintf(label, sizeof label, "%zu. %.*s", ++number, (int)name.len,
					               name.len > 0 ? (const char*)name.p : "");
					const ui_choice row = {
						.text = df_cs(label),
						.command = DF_CMD_MENU_PLAYBACK,
						.item = DF_PLAYBACK_VIDEO_BASE + (uint64_t)stream->index,
						.flags = stream->is_playing ? UI_CHOICE_CHECKED : 0u,
					};
					(void)ui_reply_choice(reply, &row);
				}
			}
		}
		df_subtitle_state sub = {0};
		df_array_init(&sub.offers, sizeof(df_subtitle_offer));
		if (df_av_session_subtitle_info(d->session, &sub) && sub.offers.count != 0)
		{
			const ui_choice sep = {.flags = UI_CHOICE_SEPARATOR};
			const ui_choice heading = {.text = df_tt(DF_T_SUBTITLES_TITLE), .flags = UI_CHOICE_HEADING};
			const df_subtitle_choice none = df_subtitle_choice_none();
			const ui_choice off = {
				.text = df_tt(DF_T_SUBTITLES_OFF),
				.command = DF_CMD_MENU_PLAYBACK,
				.item = DF_PLAYBACK_SUBTITLE_BASE,
				.flags = df_subtitle_choice_equal(&sub.choice, &none) ? UI_CHOICE_CHECKED : 0u,
			};
			(void)ui_reply_choice(reply, &sep);
			(void)ui_reply_choice(reply, &heading);
			(void)ui_reply_choice(reply, &off);
			for (size_t i = 0; i < sub.offers.count; ++i)
			{
				const df_subtitle_offer* offer = df_array_at(&sub.offers, i);
				char label[DF_LINE_CAP];
				const ui_choice row = {
					.text = df_format_subtitle_name(offer, (int32_t)(i + 1u), dd_slice_of(label, sizeof label)),
					.command = DF_CMD_MENU_PLAYBACK,
					.item = off.item + i + 1u,
					.flags = df_subtitle_choice_equal(&sub.choice, &offer->choice) ? UI_CHOICE_CHECKED : 0u,
				};
				(void)ui_reply_choice(reply, &row);
			}
		}
		df_array_free(&sub.offers);
		return true;
	}

	case DF_DYN_MENU_LANGUAGE:
	{
		const dd_view_string codes = df_text_languages();
		for (size_t i = 0; i < codes.len; ++i)
		{
			const ui_choice choice = {.text = df_language_name(codes.p[i]),
			                          .command = DF_CMD_MENU_LANGUAGE,
			                          .item = i + 1,
			                          .flags = df_text_ieq(codes.p[i], df_text_language()) ? UI_CHOICE_CHECKED : 0u};
			const dd_status st = ui_reply_choice(reply, &choice);
			if (st != DD_OK)
			{
				df_log(df_cs("Language menu"), dd_status_name(st));
				break;
			}
		}
		return true;
	}
	case DF_DYN_MENU_OPEN: return true;

	default: return false;
	}
}

bool df_commands_query_why(df_command id, ui_reply* reply)
{
	const dd_string reason = df_command_disabled_reason(id);
	if (reason.len == 0)
	{
		return false;
	}
	(void)ui_reply_text(reply, reason);
	return true;
}

bool df_commands_run_dynamic(uint32_t section, uint64_t item)
{
	df_view_state* s = df_view_state_instance();
	if (section == DF_DYN_MENU_LANGUAGE)
	{
		const dd_view_string codes = df_text_languages();
		if (item == 0 || item > codes.len)
		{
			return false;
		}
		df_frame_select_language(codes.p[item - 1]);
		return true;
	}
	if (section == DF_DYN_MENU_PLAYBACK && item != 0)
	{
		if (item <= 16u)
		{
			pf_audio_device devices[16];
			size_t count = 0;
			if (pf_audio_devices((pf_audio_device_slice){devices, 16}, &count) == DD_OK && item <= count)
			{
				const dd_string id = dd_string_cstr(devices[item - 1u].id);
				df_view_state_change_audio_device(s, id);
				df_text_copy(dd_slice_of(df_setting()->sound_device, sizeof df_setting()->sound_device), id);
				df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE);
			}
			return true;
		}
		df_display_state* d = s->display;
		if (d == NULL || !df_display_state_is_one(d) || d->session == NULL)
		{
			return true;
		}
		if (item >= DF_PLAYBACK_SUBTITLE_BASE)
		{
			df_subtitle_state sub = {0};
			df_array_init(&sub.offers, sizeof(df_subtitle_offer));
			if (df_av_session_subtitle_info(d->session, &sub))
			{
				const uint64_t index = item - DF_PLAYBACK_SUBTITLE_BASE;
				if (index <= sub.offers.count)
				{
					const df_subtitle_offer* offer = index != 0 ? df_array_at(&sub.offers, (size_t)(index - 1u)) : NULL;
					const df_subtitle_choice choice = offer != NULL ? offer->choice : df_subtitle_choice_none();
					df_view_state_change_subtitles(s, &choice);
				}
			}
			df_array_free(&sub.offers);
		}
		else
		{
			for (size_t i = 0; i < d->player_media_info.streams.count; ++i)
			{
				const df_av_stream_info* stream = df_array_at(&d->player_media_info.streams, i);
				if (stream->is_playing)
				{
					continue;
				}
				if (stream->type == DF_AV_STREAM_AUDIO && item == DF_PLAYBACK_AUDIO_BASE + (uint64_t)stream->index)
				{
					df_view_state_change_tracks(s, -1, stream->index);
					break;
				}
				if (stream->type == DF_AV_STREAM_VIDEO && !stream->is_attached_picture &&
				    item == DF_PLAYBACK_VIDEO_BASE + (uint64_t)stream->index)
				{
					df_view_state_change_tracks(s, stream->index, -1);
					break;
				}
			}
		}
		return true;
	}
	if (section == DF_DYN_MENU_RECENT_CHANGES)
	{
		if (item == DF_RECENT_CHANGES_BULK_ITEM)
		{
			df_frame_open_bulk_change();
			return true;
		}
		if (item > 0 && item <= s->session_change_count)
		{
			const df_session_change* ch = &s->session_changes[item - 1u];
			df_view_state_open_changed(s, (dd_view_string){(const dd_string*)ch->paths.p, ch->paths.count});
			return true;
		}
	}
	else if (section == DF_DYN_MENU_ZOOM && item > 0 && s->display != NULL)
	{
		df_display_state_zoom_scale(s->display, (double)item / 100.0);
		return true;
	}
	return false;
}

/* ---- Non-blocking dialog continuations for command handlers -------------------------------------------------- */

typedef struct df_rename_dialog_ctx
{
	char name[DF_NAME_CAP];
	uint64_t item_key;
} df_rename_dialog_ctx;

static df_rename_dialog_ctx rename_ctx;

static const ui_form_field rename_form_fields[] = {
	{.label = DF_T_RENAME_LABEL,
     .type = UI_TYPE_CHARS,
     .at = offsetof(df_rename_dialog_ctx, name),
     .size = sizeof(((df_rename_dialog_ctx*)0)->name)},
};

static void on_rename_dialog(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK)
	{
		return;
	}
	df_view_state* s = df_view_state_instance();
	const dd_string new_name = dd_string_cstr(rename_ctx.name);
	df_detach_file_handles detach;
	df_detach_file_handles_begin(&detach, s);

	dd_error err = {0};
	const dd_status res = df_view_state_rename_item(s, rename_ctx.item_key, new_name, &err);
	df_detach_file_handles_end(&detach);

	if (res != DD_OK)
	{
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_RENAME),
		                        err.text[0] != '\0' ? dd_string_cstr(err.text) : df_tt(DF_T_ERROR_RENAME_FAILED), NULL,
		                        NULL);
	}
}

typedef struct df_favorite_dialog_ctx
{
	char title[DF_LINE_CAP];
	char search_text[DF_PATH_CAP];
} df_favorite_dialog_ctx;

static df_favorite_dialog_ctx favorite_ctx;

static const ui_form_field favorite_form_fields[] = {
	{.label = DF_T_FAVORITE_TITLE,
     .type = UI_TYPE_CHARS,
     .at = offsetof(df_favorite_dialog_ctx, title),
     .size = sizeof(((df_favorite_dialog_ctx*)0)->title)},
};

static void favorite_searches_changed(df_view_state* s)
{
	df_view_state_update_search_is_favorite_or_collection_root(s);
	df_frame_invalidate_view(DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_OPTIONS_SAVE);
}

static void on_favorite_dialog(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK)
	{
		return;
	}
	df_view_state* s = df_view_state_instance();
	df_favorite_search* fav = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (fav == NULL)
	{
		df_log(df_cs("Add favorite"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	const dd_string title = txt_str_trim(dd_string_cstr(favorite_ctx.title));
	fav->path = df_intern(dd_string_cstr(favorite_ctx.search_text));
	fav->title = title.len != 0 ? df_intern(title) : fav->path;
	fav->heading = false;
	favorite_searches_changed(s);
}

static void on_burn_dialog(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK)
	{
		return;
	}
	const df_view_state* s = df_view_state_instance();
	df_array files;
	df_array folders;
	df_array_init(&files, sizeof(dd_string));
	df_array_init(&folders, sizeof(dd_string));
	bool burned = df_item_set_file_paths(&s->selected, true, &files) == DD_OK &&
	              df_item_set_folder_paths(&s->selected, &folders) == DD_OK;
	if (burned)
	{
		burned = df_burn_to_cd(dd_view_string_make((const dd_string*)files.p, files.count),
		                       dd_view_string_make((const dd_string*)folders.p, folders.count));
	}
	df_array_free(&files);
	df_array_free(&folders);
	if (!burned)
	{
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_BURN_TITLE), df_tt(DF_T_BURN_FAILED), NULL, NULL);
	}
}

static void on_favorite_tags_dialog(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK)
	{
		return;
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_OPTIONS_SAVE | DF_VIEW_INVALID_COMMAND_STATE |
	                         DF_VIEW_INVALID_TOOLTIP);
}

static void on_picture_face_named(void* ctx, df_picture_named result)
{
	(void)ctx;
	df_view_state* s = df_view_state_instance();
	if (result.named)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE);
	}
	if (result.next)
	{
		df_view_state_select_next(s, true, false, false);
	}
}

/* ---- Command handlers ---------------------------------------------------------------------------------------- */

static void rate_items_invoke(df_view_state* s, int32_t rating)
{
	const dd_allocator* alloc = df_alloc();
	df_metadata_edits* edits = dd_alloc(alloc, sizeof *edits);
	if (edits == NULL)
	{
		df_log(df_cs("Rating"), df_cs("could not allocate metadata edits"));
		return;
	}
	df_metadata_edits_init(edits);
	edits->has_rating = true;
	edits->rating = rating;
	df_command_status* st = df_command_status_create(DF_ICON_STAR, df_tt(DF_T_PROP_NAME_RATING),
	                                                 s->selected.items.count, (dd_string){0}, NULL, NULL);
	df_view_state_modify_items(s, NULL, DF_ICON_STAR, df_tt(DF_T_PROP_NAME_RATING), &s->selected, edits);
	if (st != NULL)
	{
		df_command_status_complete(st, (dd_string){0});
		df_command_status_release(st);
	}
	df_metadata_edits_free(edits);
	dd_free(alloc, edits, sizeof *edits);
}

static void label_items_invoke(df_view_state* s, dd_string label)
{
	bool all_set = label.len > 0 && s->selected.items.count > 0;
	if (all_set)
	{
		for (size_t i = 0; i < s->selected.items.count; ++i)
		{
			const df_item* item = (const df_item*)df_array_at(&s->selected.items, i);
			if (item == NULL || !df_text_ieq(df_item_label(item), label))
			{
				all_set = false;
				break;
			}
		}
	}
	const dd_allocator* alloc = df_alloc();
	df_metadata_edits* edits = dd_alloc(alloc, sizeof *edits);
	if (edits == NULL)
	{
		df_log(df_cs("Label"), df_cs("could not allocate metadata edits"));
		return;
	}
	df_metadata_edits_init(edits);
	edits->has_label = true;
	(void)df_text_copy(dd_slice_of(edits->label, sizeof edits->label), all_set ? df_string_empty() : label);
	df_command_status* st = df_command_status_create(DF_ICON_FLAG, df_tt(DF_T_PROP_NAME_LABEL), s->selected.items.count,
	                                                 (dd_string){0}, NULL, NULL);
	df_view_state_modify_items(s, NULL, DF_ICON_FLAG, df_tt(DF_T_PROP_NAME_LABEL), &s->selected, edits);
	if (st != NULL)
	{
		df_command_status_complete(st, (dd_string){0});
		df_command_status_release(st);
	}
	df_metadata_edits_free(edits);
	dd_free(alloc, edits, sizeof *edits);
}

typedef struct df_rotate_task_ctx
{
	draw_simple_transform transform;
} df_rotate_task_ctx;

static df_rotate_task_ctx clockwise = {DRAW_SIMPLE_ROT_90};
static df_rotate_task_ctx anticlockwise = {DRAW_SIMPLE_ROT_270};

static bool rotate_make_edits(void* ctx, dd_string path, df_item_edits* out)
{
	const df_rotate_task_ctx* rotation = ctx;
	ld_size dims = {0, 0};
	dd_orientation stored_orient = DD_ORIENTATION_TOP_LEFT;
	df_files ff;
	df_files_init(&ff);
	df_file_load_result lr = df_files_load(&ff, path, false, DF_DECODE_INTENT_EDIT);
	if (!lr.success)
	{
		df_file_load_result_free(&lr);
		df_files_free(&ff);
		return false;
	}
	dims = df_file_load_result_dimensions(&lr);
	stored_orient = df_file_load_result_orientation(&lr);
	df_file_load_result_free(&lr);
	df_files_free(&ff);

	const dd_orientation cur_orient = df_setting()->show_rotated ? stored_orient : DD_ORIENTATION_TOP_LEFT;
	const df_quadd crop = df_rotate_command_crop_bounds(dims, stored_orient, rotation->transform,
	                                                    df_setting()->show_rotated);
	if (cur_orient != DD_ORIENTATION_TOP_LEFT)
	{
		out->metadata.has_orientation = true;
		out->metadata.orientation = DD_ORIENTATION_TOP_LEFT;
	}
	out->image.crop = crop;
	return true;
}

static void rotate_apply(df_view_state* s, draw_simple_transform t)
{
	const df_icon icon = t == DRAW_SIMPLE_ROT_90 ? DF_ICON_ROTATE_CLOCKWISE : DF_ICON_ROTATE_ANTICLOCKWISE;
	const dd_string title = df_tt(t == DRAW_SIMPLE_ROT_90 ? DF_T_COMMAND_ROTATE_CLOCKWISE
	                                                      : DF_T_COMMAND_ROTATE_ANTICLOCKWISE);

	df_batch_edit_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.process_type = DF_PROCESS_CAN_SAVE_PIXELS;
	spec.encode_params = df_make_file_encode_params();
	spec.changes_presentation = true;
	spec.change_icon = icon;
	df_text_copy(dd_slice_of((uint8_t*)spec.change_title, sizeof spec.change_title), title);
	spec.make_edits = rotate_make_edits;
	spec.ctx = t == DRAW_SIMPLE_ROT_90 ? &clockwise : &anticlockwise;

	df_view_state_modify_items_batch(s, NULL, &s->selected, &spec);
}

static struct
{
	uint32_t generation;
	draw_simple_transform transform;
	bool confirm_single;
} rotate_review;

static void rotate_review_done(void* ctx, uint32_t button)
{
	df_view_state* s = df_view_state_instance();
	if (button != DF_DIALOG_OK || s != ctx || s->selection_generation != rotate_review.generation) return;
	if (s->selected.items.count == 1 && df_setting()->confirm_rotations != rotate_review.confirm_single)
	{
		df_setting()->confirm_rotations = rotate_review.confirm_single;
		df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE);
	}
	rotate_apply(s, rotate_review.transform);
}

static void rotate_preview(const ui_paint_event* paint, ld_rect before, ld_rect after)
{
	df_view_state* s = df_view_state_instance();
	if (s && s->selection_generation == rotate_review.generation && s->selected.items.count == 1)
		df_view_items_paint_rotation(paint, s, before, after, rotate_review.transform);
}

static void rotate_invoke(df_view_state* s, draw_simple_transform t)
{
	if (df_dialog_is_open()) return;
	df_view_state_pause(s);
	const bool right = t == DRAW_SIMPLE_ROT_90;
	const dd_string title = df_tt(right ? DF_T_COMMAND_ROTATE_CLOCKWISE : DF_T_COMMAND_ROTATE_ANTICLOCKWISE);
	if (!df_can_process_selection_or_explain(s, title, DF_PROCESS_CAN_SAVE_PIXELS)) return;
	const bool single = s->selected.items.count == 1;
	if (single && !df_setting()->confirm_rotations)
	{
		rotate_apply(s, t);
		return;
	}
	rotate_review.generation = s->selection_generation;
	rotate_review.transform = t;
	rotate_review.confirm_single = df_setting()->confirm_rotations;
	static const ui_form_field field = {.label = DF_T_ROTATE_CONFIRM_SINGLE,
	                                    .type = UI_TYPE_BOOL,
	                                    .size = sizeof(bool)};
	char msg[DF_MESSAGE_CAP];
	const df_dialog_spec dialog = {
		.title = title,
		.icon = right ? DF_ICON_ROTATE_CLOCKWISE : DF_ICON_ROTATE_ANTICLOCKWISE,
		.text = df_format_plural_named(DF_P_ROTATE_INFO_FMT, df_item_set_first_name(&s->selected),
	                                   (int64_t)s->selected.items.count, 0, 0, dd_slice_of(msg, sizeof msg)),
		.form_fields = single ? &field : NULL,
		.form_field_count = single ? 1u : 0u,
		.form_struct = &rotate_review.confirm_single,
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL},
		.button_text = {df_tt(DF_T_BUTTON_ROTATE), df_tt(DF_T_BUTTON_CANCEL)},
		.default_button = DF_DIALOG_OK,
	};
	const df_dialog_extra_row pair = {.kind = DF_DIALOG_EXTRA_BEFORE_AFTER, .data.before_after = rotate_preview};
	const dd_status status = df_dialog_show_ex(&dialog, (df_dialog_extra_list){&pair, single ? 1u : 0u},
	                                           rotate_review_done, s);
	if (status != DD_OK) df_log(title, dd_status_name(status));
}

static void new_folder_invoke(df_view_state* s)
{
	if (!df_search_is_showing_folder(&s->search))
	{
		return;
	}
	char base_buf[DF_PATH_CAP];
	const dd_string folder = df_view_state_save_path(s, dd_slice_of((uint8_t*)base_buf, sizeof base_buf));
	const dd_string def_name = df_tt(DF_T_NEW_FOLDER_NAME);

	char new_path[DF_PATH_CAP];
	(void)snprintf(new_path, sizeof new_path, "%.*s%c%.*s", (int)folder.len, (const char*)folder.p,
	               (char)df_path_separator(), (int)def_name.len, (const char*)def_name.p);

	int32_t i = 2;
	sys_file_info fi;
	while (sys_path_info(dd_string_cstr(new_path), &fi, NULL) == DD_OK && i < 100)
	{
		(void)snprintf(new_path, sizeof new_path, "%.*s%c%.*s %d", (int)folder.len, (const char*)folder.p,
		               (char)df_path_separator(), (int)def_name.len, (const char*)def_name.p, (int)i);
		++i;
	}

	dd_error err = {0};
	if (sys_dir_create_chain(dd_string_cstr(new_path), &err) != DD_OK)
	{
		(void)df_dialog_message(DF_ICON_FOLDER, df_tt(DF_T_NEW_FOLDER_TITLE),
		                        err.text[0] != '\0' ? dd_string_cstr(err.text) : df_tt(DF_T_RESULT_FAILED), NULL, NULL);
	}
	else
	{
		const dd_string sel = df_intern(dd_string_cstr(new_path));
		df_view_state_open(s, &s->search, (dd_view_string){&sel, 1});
	}
}

static void copy_item_path_invoke(const df_view_state* s)
{
	const dd_allocator* alloc = df_alloc();
	char* buf = dd_alloc(alloc, DF_MESSAGE_CAP);
	if (buf == NULL)
	{
		df_log(df_cs("Copy Path"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	const dd_slice_u8 text = dd_slice_of(buf, DF_MESSAGE_CAP);
	buf[0] = '\0';
	for (size_t i = 0; i < s->selected.items.count; ++i)
	{
		const df_item* item = df_item_set_at(&s->selected, i);
		if (item == NULL)
		{
			continue;
		}
		uint8_t pbuf[DF_PATH_CAP];
		const dd_string ip = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
		if (buf[0] != '\0')
		{
			(void)df_text_append(text, df_cs("\r\n"));
		}
		(void)df_text_append(text, ip);
	}
	if (buf[0] != '\0')
	{
		const pf_clip_data data = {.text = dd_string_cstr(buf)};
		(void)pf_clipboard_set(&data);
	}
	dd_free(alloc, buf, DF_MESSAGE_CAP);
}

static void cut_copy_invoke(const df_view_state* s, bool is_move)
{
	const dd_string title = df_tt(is_move ? DF_T_COMMAND_EDIT_CUT : DF_T_COMMAND_EDIT_COPY);
	if (!df_can_process_selection_or_explain(s, title, DF_PROCESS_LOCAL_FILE_OR_FOLDER))
	{
		return;
	}
	df_array paths;
	df_array_init(&paths, sizeof(dd_string));
	for (size_t i = 0; i < s->selected.items.count; ++i)
	{
		const df_item* item = df_item_set_at(&s->selected, i);
		if (item != NULL)
		{
			uint8_t pbuf[DF_PATH_CAP];
			const dd_string ip = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
			dd_string* p = (dd_string*)df_array_push(&paths);
			if (p != NULL) *p = df_intern(ip);
		}
	}
	const pf_clip_data data = {
		.files = {(const dd_string*)paths.p, paths.count},
		.move = is_move,
	};
	(void)pf_clipboard_set(&data);
	df_array_free(&paths);
}

typedef struct df_picture_paste
{
	df_ui_parcel parcel;
	df_text_id title;
	const df_image* image;
	uint32_t selection_generation;
	char folder[DF_PATH_CAP];
	char path[DF_PATH_CAP];
	char error[DF_MESSAGE_CAP];
} df_picture_paste;

static void picture_paste_free(void* block)
{
	df_picture_paste* paste = block;
	df_image_release(paste->image);
	dd_free(df_alloc(), paste, sizeof *paste);
}

static void picture_paste_done(df_ui_parcel* parcel)
{
	df_picture_paste* paste = (df_picture_paste*)parcel;
	df_view_state* s = df_view_state_instance();
	const dd_string title = df_tt(paste->title);
	if (paste->error[0])
	{
		df_log(title, df_cs(paste->error));
		(void)df_dialog_message(DF_ICON_ERROR, title, df_tt(DF_T_ERROR_SAVE_IMAGE), NULL, NULL);
	}
	else
	{
		const dd_string made = df_intern(df_cs(paste->path));
		const dd_view_string paths = {&made, 1};
		df_view_state_record_change(s, DF_ICON_EDIT_PASTE, title, paths);
		if (s->view_mode == DF_VIEW_TYPE_ITEMS && df_search_is_showing_folder(&s->search) &&
		    dd_string_eq(s->search.selectors[0].folder, df_cs(paste->folder)))
		{
			if (s->selection_generation == paste->selection_generation) df_view_state_open(s, &s->search, paths);
			else df_frame_invalidate_view(DF_VIEW_INVALID_REFRESH_ITEMS);
		}
	}
	picture_paste_free(paste);
}

static void picture_paste_worker(void* block)
{
	df_picture_paste* paste = block;
	const dd_slice_u8 error = dd_slice_of(paste->error, sizeof paste->error);
	df_encoded_image* png = df_save_png(paste->image, NULL, NULL, NULL);
	if (png)
	{
		sys_file_info info;
		if (sys_path_info(df_cs(paste->path), &info, NULL) == DD_OK)
		{
			char next[DF_PATH_CAP];
			const dd_string path = df_next_free_destination(df_cs(paste->path), dd_slice_of(next, sizeof next));
			df_text_copy(dd_slice_of(paste->path, sizeof paste->path), path);
		}
		(void)df_save_file_replacing(df_cs(paste->path), df_encoded_image_data(png), true, error);
		df_encoded_image_release(png);
	}
	else df_text_copy(error, df_cs("PNG encoding failed"));
	df_ui_post_parcel(&paste->parcel, picture_paste_done);
}

static dd_status queue_picture(const df_view_state* s, const df_image* image, df_text_id filename)
{
	if (!image || !df_search_is_showing_folder(&s->search)) return DD_INVALID_ARGUMENT;
	df_picture_paste* paste = dd_alloc(df_alloc(), sizeof *paste);
	if (!paste) return DD_NO_MEMORY;
	memset(paste, 0, sizeof *paste);
	paste->selection_generation = s->selection_generation;
	paste->title = filename == DF_T_DROPPED_FILE_NAME ? DF_T_SAVE_NEW_PHOTO : DF_T_COMMAND_EDIT_PASTE;
	const dd_string folder = s->search.selectors[0].folder;
	const dd_string stem = df_tt(filename);
	char name[DF_NAME_CAP];
	const int n = snprintf(name, sizeof name, "%.*s.png", (int)stem.len, (const char*)stem.p);
	if (!folder.len || n <= 0 || (size_t)n >= sizeof name || strpbrk(name, "\\/:") ||
	    !df_path_combine(folder, df_cs(name), dd_slice_of(paste->path, sizeof paste->path)).len)
	{
		dd_free(df_alloc(), paste, sizeof *paste);
		return DD_INVALID_ARGUMENT;
	}
	df_text_copy(dd_slice_of(paste->folder, sizeof paste->folder), folder);
	paste->image = df_image_retain(image);
	return df_async_post_owned(DF_QUEUE_WORK, picture_paste_worker, paste, picture_paste_free);
}

static dd_status paste_picture(const df_view_state* s)
{
	if (!df_search_is_showing_folder(&s->search)) return DD_INVALID_ARGUMENT;
	ld_size size;
	dd_status status = pf_clipboard_image_size(&size);
	if (status != DD_OK) return status;
	if (df_files_exceeds_decode_budget(size, 4)) return DD_LIMIT;
	df_image* image = df_image_create(DD_PIXEL_BGRA8, size.width, size.height);
	if (!image) return DD_NO_MEMORY;
	status = pf_clipboard_image(image->pixels);
	if (status == DD_OK) status = queue_picture(s, image, DF_T_PASTED_FILE_NAME);
	df_image_release(image);
	return status;
}

uint32_t df_picture_drop(const df_view_state* s, const ui_event* e)
{
	const ui_drop* drop = &e->in.drop;
	const dd_image_view* image = drop->image;
	if (!image || drop->local || drop->paths.len || !(drop->effects & UI_EFFECT_COPY) ||
	    s->view_mode != DF_VIEW_TYPE_ITEMS || !df_search_is_showing_folder(&s->search) || df_frame_file_op_pending())
		return UI_EFFECT_NONE;
	if (e->type == UI_Q_DROP) return UI_EFFECT_COPY;
	dd_status status = DD_LIMIT;
	if (image->pixels && image->format == DD_PIXEL_BGRA8 &&
	    !df_files_exceeds_decode_budget((ld_size){image->width, image->height}, 4))
	{
		df_image* copy = df_image_copy(*image);
		status = copy ? queue_picture(s, copy, DF_T_DROPPED_FILE_NAME) : DD_NO_MEMORY;
		df_image_release(copy);
	}
	if (status == DD_OK) return UI_EFFECT_COPY;
	const dd_string title = df_tt(DF_T_SAVE_NEW_PHOTO);
	df_log(title, dd_status_name(status));
	(void)df_dialog_message(DF_ICON_ERROR, title, df_tt(DF_T_ERROR_SAVE_IMAGE), NULL, NULL);
	return UI_EFFECT_NONE;
}

static void edit_paste_invoke(df_view_state* s)
{
	const uint32_t fmts = pf_clipboard_formats();
	if ((fmts & PF_CLIP_FILES) == 0)
	{
		if (fmts & PF_CLIP_IMAGE)
		{
			const dd_status result = paste_picture(s);
			if (result != DD_OK)
			{
				df_log(df_tt(DF_T_COMMAND_EDIT_PASTE), dd_status_name(result));
				(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_EDIT_PASTE), df_tt(DF_T_ERROR_SAVE_IMAGE),
				                        NULL, NULL);
			}
		}
		return;
	}
	const dd_allocator* alloc = df_alloc();
	dd_pack pack = {.alloc = alloc};
	const pf_paths_block* block = NULL;
	const dd_status status = pf_clipboard_files(&pack, &block);
	if (status != DD_OK || block == NULL)
	{
		if (status != DD_NOT_FOUND)
		{
			df_log(df_cs("Paste"), df_cs("could not read clipboard files"));
		}
		return;
	}
	const bool is_move = (block->flags & PF_PATHS_MOVE) != 0;
	char dest_buf[DF_PATH_CAP];
	const dd_string dest = df_view_state_save_path(s, dd_slice_of((uint8_t*)dest_buf, sizeof dest_buf));

	df_detach_file_handles detach;
	df_detach_file_handles_begin(&detach, s);

	df_array pasted_paths;
	df_array_init(&pasted_paths, sizeof(dd_string));
	const size_t count = pf_paths_count(block);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string src = pf_paths_at(block, i);
		const dd_string leaf = sys_path_file_name(src);
		char dst_path[DF_PATH_CAP];
		(void)df_path_combine(dest, leaf, dd_slice_of((uint8_t*)dst_path, sizeof dst_path));
		sys_transfer_result tr = {0};
		const dd_status st = is_move ? sys_move_item(src, dd_string_cstr(dst_path), NULL, &scratch, &tr, NULL)
		                             : sys_copy_file(src, dd_string_cstr(dst_path), NULL, &scratch, &tr, NULL);
		if (st == DD_OK)
		{
			dd_string* p = (dd_string*)df_array_push(&pasted_paths);
			if (p != NULL) *p = df_intern(dd_string_cstr(dst_path));
		}
	}
	dd_arena_free(&scratch);

	if (pasted_paths.count > 0)
	{
		df_detach_file_handles_keep_display_closed(&detach);
		const dd_view_string made = {(const dd_string*)pasted_paths.p, pasted_paths.count};
		df_view_state_record_change(s, DF_ICON_EDIT_PASTE, df_tt(DF_T_COMMAND_EDIT_PASTE), made);
		df_view_state_open(s, &s->search, made);
	}
	df_detach_file_handles_end(&detach);
	df_array_free(&pasted_paths);
	if (pack.allocated)
	{
		dd_block_free(&block->header, alloc);
	}
}

static void toggle_details_invoke(df_view_state* s)
{
	if (s->listing.groups.count == 0)
	{
		return;
	}
	const df_item_group_display new_display = all_groups_show_details(s) ? DF_ITEM_GROUP_DISPLAY_ICONS
	                                                                     : DF_ITEM_GROUP_DISPLAY_DETAIL;
	const df_group_by grouping = df_view_state_effective_group_order(s);
	for (size_t i = 0; i < s->detail_choices.count; ++i)
	{
		df_detail_choice_entry* entry = (df_detail_choice_entry*)df_array_at(&s->detail_choices, i);
		if (entry->grouping == grouping)
		{
			entry->choice.has_display = false;
		}
	}
	for (size_t i = 0; i < s->listing.groups.count; ++i)
	{
		df_item_group* g = (df_item_group*)df_array_at(&s->listing.groups, i);
		g->display = new_display;
		df_settings_set_detail_display(df_setting(), g->key.type, new_display == DF_ITEM_GROUP_DISPLAY_DETAIL);
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE |
	                         DF_VIEW_INVALID_OPTIONS_SAVE);
}

static void setting_toggle(bool* val)
{
	*val = !(*val);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_APP_LAYOUT);
}

/* ---- Main command dispatcher --------------------------------------------------------------------------------- */

bool df_commands_run(df_command id, uint64_t item)
{
	(void)item;
	df_view_state* s = df_view_state_instance();
	df_settings* st = df_setting();

	switch (id)
	{
	case DF_CMD_NONE: return false;

	case DF_CMD_BROWSE_BACK: df_view_state_browse_back(s); return true;
	case DF_CMD_BROWSE_FORWARD: df_view_state_browse_forward(s); return true;
	case DF_CMD_BROWSE_NEXT_FOLDER: df_view_state_open_next_path(s, true); return true;
	case DF_CMD_BROWSE_PREVIOUS_FOLDER: df_view_state_open_next_path(s, false); return true;
	case DF_CMD_BROWSE_NEXT_GROUP:
	{
		const df_item* g = df_view_state_next_group_item(s, true);
		if (g != NULL) df_view_state_select_item(s, g->key, false, false, false);
		return true;
	}
	case DF_CMD_BROWSE_PREVIOUS_GROUP:
	{
		const df_item* g = df_view_state_next_group_item(s, false);
		if (g != NULL) df_view_state_select_item(s, g->key, false, false, false);
		return true;
	}
	case DF_CMD_BROWSE_NEXT_ITEM: df_view_state_select_next(s, true, false, false); return true;
	case DF_CMD_BROWSE_NEXT_ITEM_EXTEND: df_view_state_select_next(s, true, false, true); return true;
	case DF_CMD_BROWSE_PREVIOUS_ITEM: df_view_state_select_next(s, false, false, false); return true;
	case DF_CMD_BROWSE_PREVIOUS_ITEM_EXTEND: df_view_state_select_next(s, false, false, true); return true;

	case DF_CMD_BROWSE_OPEN_CONTAININGFOLDER:
	{
		const df_item* ci = df_view_state_command_item(s);
		if (ci != NULL)
		{
			uint8_t pbuf[DF_PATH_CAP];
			const dd_string ci_path = df_item_path(ci, dd_slice_of(pbuf, sizeof pbuf));
			const dd_string sel = df_intern(ci_path);
			df_search folder_search = {0};
			df_search_init(&folder_search);
			const df_item_selector folder_sel = df_item_selector_make(sys_path_folder(ci_path), false, (dd_string){0});
			df_search_add_selector(&folder_search, &folder_sel);
			df_view_state_open(s, &folder_search, (dd_view_string){&sel, 1});
		}
		return true;
	}
	case DF_CMD_BROWSE_OPEN_GOOGLEMAP: df_view_state_open_gps_on_google_maps(s); return true;
	case DF_CMD_BROWSE_OPEN_IN_FILE_BROWSER:
	{
		const df_item* ci = df_view_state_command_item(s);
		if (ci != NULL)
		{
			uint8_t pbuf[DF_PATH_CAP];
			const dd_string ci_path = df_item_path(ci, dd_slice_of(pbuf, sizeof pbuf));
			(void)sys_reveal_path(ci_path, NULL);
		}
		return true;
	}
	case DF_CMD_BROWSE_PARENT:
		if (s->view_mode != DF_VIEW_TYPE_ITEMS)
		{
			df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
		}
		else if (s->parent_search.has_parent)
		{
			const dd_view_string sel = s->parent_search.selection_file.len > 0
			                               ? (dd_view_string){&s->parent_search.selection_file, 1}
			                               : (dd_view_string){0};
			df_view_state_open(s, &s->parent_search.parent, sel);
		}
		return true;

	case DF_CMD_BROWSE_RECURSIVE:
		if (df_search_has_selector(&s->search))
		{
			df_search next = s->search;
			if (df_search_has_recursive_selector(&next))
			{
				df_search_remove_recursive(&next);
			}
			else
			{
				df_search_set_recursive(&next, true);
			}
			df_view_state_open(s, &next, (dd_view_string){0});
		}
		return true;

	case DF_CMD_BROWSE_SEARCH: df_toolbar_focus_search(); return true;
	case DF_CMD_EDIT_COPY: cut_copy_invoke(s, false); return true;
	case DF_CMD_EDIT_COPY_ITEM_PATH: copy_item_path_invoke(s); return true;
	case DF_CMD_EDIT_CUT: cut_copy_invoke(s, true); return true;
	case DF_CMD_EDIT_PASTE: edit_paste_invoke(s); return true;

	case DF_CMD_EDIT_ITEM_AUTO_COLOR: df_edit_view_auto_color(); return true;
	case DF_CMD_EDIT_ITEM_AUTO_DOCUMENT: df_edit_view_auto_document(); return true;
	case DF_CMD_EDIT_ITEM_AUTO_STRAIGHTEN: df_edit_view_auto_straighten(); return true;
	case DF_CMD_EDIT_ITEM_PREVIEW: df_edit_view_toggle_preview(); return true;
	case DF_CMD_EDIT_ITEM_COLOR_RESET: df_edit_view_color_reset(); return true;
	case DF_CMD_EDIT_ITEM_SAVE:
		if (s->view_mode == DF_VIEW_TYPE_LOCATE) df_locate_view_run();
		else df_edit_view_save_current();
		return true;
	case DF_CMD_EDIT_ITEM_SAVE_AND_CLOSE: df_edit_view_save_and_close(); return true;
	case DF_CMD_EDIT_ITEM_SAVE_AND_NEXT:
		if (s->view_mode == DF_VIEW_TYPE_LOCATE) df_locate_view_run_and_next(true);
		else df_edit_view_save_and_next(true);
		return true;
	case DF_CMD_EDIT_ITEM_SAVE_AND_PREV:
		if (s->view_mode == DF_VIEW_TYPE_LOCATE) df_locate_view_run_and_next(false);
		else df_edit_view_save_and_next(false);
		return true;
	case DF_CMD_EDIT_ITEM_SAVE_AS: df_edit_view_save_as(); return true;

	case DF_CMD_ENGLISH: df_frame_select_language(df_cs("en")); return true;

	case DF_CMD_EXIT:
	{
		ui_window* window = df_frame_window();
		/* The views cannot be asked whether the window may close while this runs in one's callback: ui asks them after. */
		if (window != NULL && ui_command_run(window, UI_CMD_CLOSE, 0, UI_VIA_NONE) != DD_OK)
		{
			df_log(df_cs("app"), df_cs("Could not close the main window"));
		}
		return true;
	}

	case DF_CMD_EXPLORE: df_explore_open(s); return true;
	case DF_CMD_EXPLORE_ITEM:
	{
		const df_item* ci = df_view_state_command_item(s);
		if (ci != NULL)
		{
			uint8_t pbuf[DF_PATH_CAP];
			df_explore_show_item(s, df_item_path(ci, dd_slice_of(pbuf, sizeof pbuf)));
		}
		return true;
	}
	case DF_CMD_EXPLORE_PLACES: df_explore_show_lens(s, DF_EXPLORE_LENS_PLACES); return true;
	case DF_CMD_EXPLORE_CALENDAR: df_explore_show_lens(s, DF_EXPLORE_LENS_CALENDAR); return true;

	case DF_CMD_FACE_CONFIRM: df_view_faces_confirm(s); return true;
	case DF_CMD_FACE_DELETE: df_view_faces_delete_pictures(s); return true;
	case DF_CMD_FACE_FOLLOW_PLACEMENT: df_view_faces_follow_placement(s); return true;
	case DF_CMD_FACE_UNDO_PLACEMENT: df_view_faces_undo_placement(s); return true;
	case DF_CMD_FACE_EXPORT: df_view_faces_export_data(s); return true;
	case DF_CMD_FACE_OPEN_IN_FOLDER: df_view_faces_open_in_folder(s); return true;
	case DF_CMD_FACE_HIDE: df_view_faces_hide(s, true); return true;
	case DF_CMD_FACE_IMPORT: df_view_faces_import_data(s); return true;
	case DF_CMD_FACE_NAME: df_view_faces_name_faces(s); return true;
	case DF_CMD_FACE_NAME_PICTURE:
	{
		const df_item* ci = df_view_state_command_item(s);
		if (ci != NULL)
		{
			uint8_t pbuf[DF_PATH_CAP];
			const dd_string p = df_item_path(ci, dd_slice_of(pbuf, sizeof pbuf));
			const df_picture_face_target target = df_only_face_on_picture(s, p);
			if (target.has_face)
			{
				df_name_picture_face(s, target.face, DF_PICTURE_NAMING_ANYONE, true, on_picture_face_named, NULL);
			}
		}
		return true;
	}
	case DF_CMD_FACE_NOT_A_FACE: df_view_faces_mark_not_a_face(s); return true;
	case DF_CMD_FACE_REJECT: df_view_faces_reject(s); return true;
	case DF_CMD_FACE_RENAME_PERSON: df_view_faces_rename(s); return true;
	case DF_CMD_FACE_PERSON_SEARCH: df_view_faces_search_person(s); return true;
	case DF_CMD_FACE_PERSON_YEARS:
	{
		const dd_string p = df_view_faces_years_person();
		if (p.len > 0) df_explore_open_person(s, p);
		return true;
	}
	case DF_CMD_FACE_SAVE_NAMES: df_view_faces_save_names(s); return true;
	case DF_CMD_FACE_SEARCH: df_view_faces_search_face(s); return true;
	case DF_CMD_FACE_SHOW_AGAIN: df_view_faces_hide(s, false); return true;
	case DF_CMD_FACES:
		if (s->has_pending_face)
		{
			s->has_pending_face = false;
			df_view_faces_open_at_face(s, s->pending_face);
		}
		else if (s->has_pending_faces_folder)
		{
			s->has_pending_faces_folder = false;
			df_view_faces_review_folder(s, s->pending_faces_folder);
		}
		else if (s->has_pending_faces_person)
		{
			s->has_pending_faces_person = false;
			df_view_faces_open(s, dd_string_cstr(s->pending_faces_person));
		}
		else
		{
			df_view_faces_open(s, (dd_string){0});
		}
		return true;

	case DF_CMD_FAVORITE:
		if (df_search_is_empty(&s->search))
		{
			return false;
		}
		if (s->search_is_favorite)
		{
			for (size_t i = st->favorite_searches.count; i > 0; --i)
			{
				const df_favorite_search* fav = (const df_favorite_search*)df_array_at(&st->favorite_searches, i - 1u);
				if (!fav->heading && fav->path.len > 0 && df_search_can_be_read_from(&s->search, fav->path))
				{
					df_array_remove(&st->favorite_searches, i - 1u);
				}
			}
			favorite_searches_changed(s);
		}
		else
		{
			char sbuf[DF_PATH_CAP];
			const dd_string stext = df_search_text(&s->search, dd_slice_of((uint8_t*)sbuf, sizeof sbuf));
			df_text_copy(dd_slice_of((uint8_t*)favorite_ctx.search_text, sizeof favorite_ctx.search_text), stext);
			favorite_ctx.title[0] = '\0';
			if (s->search.selector_count == 1)
			{
				const df_item_selector* sel = &s->search.selectors[0];
				df_text_copy(dd_slice_of((uint8_t*)favorite_ctx.title, sizeof favorite_ctx.title),
				             sys_path_file_name(sel->folder));
			}
			char msg[DF_LINE_CAP];
			const dd_string msg_s = df_format1(df_tt(DF_T_FAVORITE_ADD_FMT), stext,
			                                   dd_slice_of((uint8_t*)msg, sizeof msg));
			const df_dialog_spec spec = {
				.title = df_tt(DF_T_COMMAND_FAVORITE),
				.icon = DF_ICON_STAR_SOLID,
				.text = msg_s,
				.form_fields = favorite_form_fields,
				.form_field_count = 1,
				.form_struct = &favorite_ctx,
				.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0},
				.default_button = DF_DIALOG_OK,
			};
			(void)df_dialog_show(&spec, on_favorite_dialog, NULL);
		}
		return true;

	case DF_CMD_FAVORITE_TAGS:
	{
		char words[DF_LINE_CAP];
		const dd_slice_u8 suggestions = dd_slice_of(words, sizeof words);
		df_text_copy(suggestions, df_tt(DF_T_DEFAULT_FAVORITE_TAGS));
		const df_dialog_spec spec = {
			.title = df_tt(DF_T_CUSTOMISE_TAGS_TITLE),
			.icon = DF_ICON_TAG,
			.text = df_tt(DF_T_CUSTOMISE_TAGS_HELP),
			.multiline_text = dd_slice_of(st->favorite_tags, sizeof st->favorite_tags),
			.multiline_label = DF_T_PROP_NAME_TAG,
			.suggestions_label = DF_T_TAGS_WORKFLOW_LABEL,
			.suggestions = df_text_append(
				suggestions,
				df_cs(" Approved Archive Client Draft Final Progress Review Published Rejected Rights Select Todo")),
			.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0},
			.default_button = DF_DIALOG_OK,
		};
		const dd_status status = df_dialog_show(&spec, on_favorite_tags_dialog, NULL);
		if (status != DD_OK)
		{
			df_log(df_cs("favorite tags dialog"), dd_status_name(status));
		}
		return true;
	}

	case DF_CMD_FILTER_ITEMS: df_toolbar_focus_filter(); return true;
	case DF_CMD_FILTER_AUDIO:
		df_filter_toggle(&s->filter, &df_file_group_audio);
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_GROUP_LAYOUT);
		return true;
	case DF_CMD_FILTER_PHOTOS:
		df_filter_toggle(&s->filter, &df_file_group_photo);
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_GROUP_LAYOUT);
		return true;
	case DF_CMD_FILTER_VIDEOS:
		df_filter_toggle(&s->filter, &df_file_group_video);
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_GROUP_LAYOUT);
		return true;

	case DF_CMD_GROUP_ALBUM: df_view_state_set_group_order(s, true, DF_GROUP_BY_ALBUM_SHOW, false, 0); return true;
	case DF_CMD_GROUP_ARTIST: df_view_state_set_group_order(s, true, DF_GROUP_BY_ARTIST, false, 0); return true;
	case DF_CMD_GROUP_ASPECT_RATIO:
		df_view_state_set_group_order(s, true, DF_GROUP_BY_ASPECT_RATIO, false, 0);
		return true;
	case DF_CMD_GROUP_CAMERA: df_view_state_set_group_order(s, true, DF_GROUP_BY_CAMERA, false, 0); return true;
	case DF_CMD_GROUP_CREATED: df_view_state_set_group_order(s, true, DF_GROUP_BY_DATE_CREATED, false, 0); return true;
	case DF_CMD_GROUP_ORIGINAL:
		df_view_state_set_group_order(s, true, DF_GROUP_BY_DATE_ORIGINAL, false, 0);
		return true;
	case DF_CMD_GROUP_EXTENSION: df_view_state_set_group_order(s, true, DF_GROUP_BY_EXTENSION, false, 0); return true;
	case DF_CMD_GROUP_FILE_TYPE: df_view_state_set_group_order(s, true, DF_GROUP_BY_FILE_TYPE, false, 0); return true;
	case DF_CMD_GROUP_FOLDER: df_view_state_set_group_order(s, true, DF_GROUP_BY_FOLDER, false, 0); return true;
	case DF_CMD_GROUP_GENRE: df_view_state_set_group_order(s, true, DF_GROUP_BY_GENRE, false, 0); return true;
	case DF_CMD_GROUP_LOCATION: df_view_state_set_group_order(s, true, DF_GROUP_BY_LOCATION, false, 0); return true;
	case DF_CMD_GROUP_MODIFIED:
		df_view_state_set_group_order(s, true, DF_GROUP_BY_DATE_MODIFIED, false, 0);
		return true;
	case DF_CMD_GROUP_PIXELS: df_view_state_set_group_order(s, true, DF_GROUP_BY_RESOLUTION, false, 0); return true;
	case DF_CMD_GROUP_PRESENCE: df_view_state_set_group_order(s, true, DF_GROUP_BY_PRESENCE, false, 0); return true;
	case DF_CMD_GROUP_RATING: df_view_state_set_group_order(s, true, DF_GROUP_BY_RATING_LABEL, false, 0); return true;
	case DF_CMD_GROUP_SHUFFLE: df_view_state_set_group_order(s, true, DF_GROUP_BY_SHUFFLE, false, 0); return true;
	case DF_CMD_GROUP_SIZE: df_view_state_set_group_order(s, true, DF_GROUP_BY_SIZE, false, 0); return true;
	case DF_CMD_GROUP_TOGGLE: df_view_state_toggle_group_order(s); return true;
	case DF_CMD_GROUP_YEAR: df_view_state_set_group_order(s, true, DF_GROUP_BY_YEAR, false, 0); return true;

	case DF_CMD_IMPORT_ANALYZE: df_import_analyze(s); return true;
	case DF_CMD_IMPORT_RUN: df_import_run(s); return true;
	case DF_CMD_LOCATE_RUN: df_locate_view_run(); return true;
	case DF_CMD_LOCATE_UNDO: df_locate_view_undo_nearby(); return true;

	case DF_CMD_INFO_NEW_VERSION:
	case DF_CMD_INFO_CHECK_FOR_UPDATES:
		if (!df_package_updates())
		{
			df_show_update_dialog(s);
		}
		return true;

	case DF_CMD_KEYBOARD: df_show_keyboard_reference(); return true;

	case DF_CMD_LABEL_APPROVED:
	case DF_CMD_LABEL_NONE:
	case DF_CMD_LABEL_REVIEW:
	case DF_CMD_LABEL_SECOND:
	case DF_CMD_LABEL_SELECT:
	case DF_CMD_LABEL_TO_DO: label_items_invoke(s, grading_labels[id]); return true;

	case DF_CMD_LARGE_FONT:
		st->large_font = !st->large_font;
		df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT);
		return true;

	case DF_CMD_MENU_ZOOM: return item == 0 || df_commands_run_dynamic(DF_DYN_MENU_ZOOM, item);
	case DF_CMD_MENU_LANGUAGE: return item == 0 || df_commands_run_dynamic(DF_DYN_MENU_LANGUAGE, item);
	case DF_CMD_MENU_RECENT_CHANGES: return item == 0 || df_commands_run_dynamic(DF_DYN_MENU_RECENT_CHANGES, item);
	case DF_CMD_MENU_DISPLAY_OPTIONS:
	case DF_CMD_MENU_ZOOM_NAVIGATOR:
	case DF_CMD_MENU_GROUP:
	case DF_CMD_MENU_GROUP_TOOLBAR:
	case DF_CMD_MENU_MAIN:
	case DF_CMD_MENU_BAR_MORE:
	case DF_CMD_MENU_NAVIGATE:
	case DF_CMD_MENU_OPEN:
	case DF_CMD_MENU_OPEN_STATUS:
	case DF_CMD_MENU_OPTIONS:
	case DF_CMD_MENU_RATE_OR_LABEL:
	case DF_CMD_MENU_SELECT:
	case DF_CMD_MENU_TOOLS:
	case DF_CMD_MENU_TOOLS_TOOLBAR:
	case DF_CMD_PLAYBACK_MENU: return true;
	case DF_CMD_MENU_PLAYBACK: return item == 0 || df_commands_run_dynamic(DF_DYN_MENU_PLAYBACK, item);

	case DF_CMD_OPTION_HIGHLIGHT_LARGE_ITEMS:
		st->highlight_large_items = !st->highlight_large_items;
		df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE | DF_VIEW_INVALID_COMMAND_STATE |
		                         DF_VIEW_INVALID_OPTIONS_SAVE);
		return true;
	case DF_CMD_OPTION_SCALE_UP: setting_toggle(&st->scale_up); return true;
	case DF_CMD_OPTION_SHOW_ROTATED: setting_toggle(&st->show_rotated); return true;
	case DF_CMD_OPTION_TOGGLE_DETAILS: toggle_details_invoke(s); return true;
	case DF_CMD_OPTION_TOGGLE_ITEM_SIZE:
		df_settings_step_item_scale(st, 1, true);
		df_view_items_sync_thumbnail_size();
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
		return true;

	case DF_CMD_OPTIONS: df_view_options_open(DF_OPTIONS_SECTION_TOP); return true;
	case DF_CMD_OPTIONS_CANCEL: df_view_options_cancel(); return true;
	case DF_CMD_OPTIONS_HELP: df_view_options_help(); return true;
	case DF_CMD_OPTIONS_SAVE: df_view_options_save(); return true;
	case DF_CMD_OPTIONS_SIDEBAR: df_view_options_open(DF_OPTIONS_SECTION_SIDEBAR); return true;

	case DF_CMD_PIN_ITEM:
		if (s->pin_item_key != 0)
		{
			s->pin_item_key = 0;
			df_view_state_load_display_state(s);
		}
		else
		{
			df_item* focused = df_listing_find(&s->listing, s->focus_key);
			if (focused != NULL)
			{
				s->pin_item_key = focused->key;
				focused->ui_state |= UI_ITEM_SELECTED;
				if (!df_view_state_update_selection(s))
				{
					df_view_state_load_display_state(s);
				}
			}
		}
		df_view_items_sync_selection(s);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
		                         DF_VIEW_INVALID_COMMAND_STATE);
		return true;

	case DF_CMD_PLAY: df_view_state_play(s); return true;
	case DF_CMD_PLAYBACK_AUTO_PLAY: st->auto_play = !st->auto_play; return true;
	case DF_CMD_PLAYBACK_AUTO_ADVANCE: st->auto_advance = !st->auto_advance; return true;
	case DF_CMD_PLAYBACK_LAST_PLAYED_POS: st->last_played_pos = !st->last_played_pos; return true;
	case DF_CMD_PLAYBACK_OTHER_SCREEN_CAPTIONS:
		st->other_screen_captions = !st->other_screen_captions;
		df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_COMMAND_STATE);
		return true;
	case DF_CMD_PLAYBACK_REPEAT_ALL: st->repeat = DF_REPEAT_ALL; return true;
	case DF_CMD_PLAYBACK_REPEAT_NONE: st->repeat = DF_REPEAT_NONE; return true;
	case DF_CMD_PLAYBACK_REPEAT_ONE: st->repeat = DF_REPEAT_ONE; return true;
	case DF_CMD_PLAYBACK_SEEK_BACK: df_view_state_seek_steps(s, -1); return true;
	case DF_CMD_PLAYBACK_SEEK_FORWARD: df_view_state_seek_steps(s, 1); return true;
	case DF_CMD_PLAYBACK_VOLUME_TOGGLE: df_commands_toggle_volume(); return true;
	case DF_CMD_PLAYBACK_VOLUME0: st->media_volume = df_media_volumes[4]; return true;
	case DF_CMD_PLAYBACK_VOLUME25: st->media_volume = df_media_volumes[3]; return true;
	case DF_CMD_PLAYBACK_VOLUME50: st->media_volume = df_media_volumes[2]; return true;
	case DF_CMD_PLAYBACK_VOLUME75: st->media_volume = df_media_volumes[1]; return true;
	case DF_CMD_PLAYBACK_VOLUME100: st->media_volume = df_media_volumes[0]; return true;
	case DF_CMD_PLAYBACK_VOLUME200: st->media_volume = DF_MEDIA_VOLUME_BOOST; return true;

	case DF_CMD_PRINT:
		if (df_can_process_selection_or_explain(s, df_tt(DF_T_PRINT_TITLE), DF_PROCESS_LOCAL_FILE))
		{
			df_platform_print(&s->selected);
		}
		return true;

	case DF_CMD_RATE_1: rate_items_invoke(s, 1); return true;
	case DF_CMD_RATE_2: rate_items_invoke(s, 2); return true;
	case DF_CMD_RATE_3: rate_items_invoke(s, 3); return true;
	case DF_CMD_RATE_4: rate_items_invoke(s, 4); return true;
	case DF_CMD_RATE_5: rate_items_invoke(s, 5); return true;
	case DF_CMD_RATE_NONE: rate_items_invoke(s, 0); return true;
	case DF_CMD_RATE_REJECTED:
	{
		bool all_rejected = s->selected.items.count > 0;
		for (size_t i = 0; i < s->selected.items.count; ++i)
		{
			const df_item* it = df_item_set_at(&s->selected, i);
			if (it == NULL || it->rating != -1)
			{
				all_rejected = false;
				break;
			}
		}
		rate_items_invoke(s, all_rejected ? 0 : -1);
		return true;
	}

	case DF_CMD_REFRESH: df_frame_reload(); return true;

	case DF_CMD_REPEAT_TOGGLE:
		if (st->repeat == DF_REPEAT_ALL) st->repeat = DF_REPEAT_ONE;
		else if (st->repeat == DF_REPEAT_ONE) st->repeat = DF_REPEAT_NONE;
		else st->repeat = DF_REPEAT_ALL;
		df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE);
		return true;

	case DF_CMD_SEARCH_RELATED:
	{
		const df_item* ci = df_view_state_command_item(s);
		if (ci != NULL)
		{
			df_related_info rel = {0};
			df_related_info_load(&rel, ci);
			df_search rel_search = {0};
			df_search_init(&rel_search);
			df_search_set_related(&rel_search, &rel);
			df_view_state_open(s, &rel_search, (dd_view_string){0});
		}
		return true;
	}

	case DF_CMD_SELECT_ALL:
		if (s->view_mode == DF_VIEW_TYPE_FACES) df_view_faces_select_all(s);
		else df_view_state_select_all(s);
		return true;
	case DF_CMD_SELECT_INVERT: df_view_state_select_inverse(s); return true;
	case DF_CMD_SELECT_NOTHING: df_view_state_select_nothing(s); return true;

	case DF_CMD_SHOW_RAW_NOW:
	{
		df_texture_state* photo = current_raw(s->display);
		if (!photo || !df_texture_state_is_preview(photo) || df_texture_state_is_preview_rendering(photo)) return false;
		df_texture_state_load_raw(photo);
		return true;
	}
	case DF_CMD_SHOW_RAW_PREVIEW:
		setting_toggle(&st->raw_preview);
		if (!st->raw_preview && current_raw(s->display)) (void)df_commands_run(DF_CMD_SHOW_RAW_NOW, 0);
		df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS);
		return true;

	case DF_CMD_SLIDESHOW: df_view_state_toggle_slideshow(s); return true;

	case DF_CMD_SORT_DATE_CREATED:
		df_view_state_set_group_order(s, false, 0, true, DF_SORT_BY_DATE_CREATED);
		return true;
	case DF_CMD_SORT_DATE_ORIGINAL:
		df_view_state_set_group_order(s, false, 0, true, DF_SORT_BY_DATE_ORIGINAL);
		return true;
	case DF_CMD_SORT_DATE_MODIFIED:
		df_view_state_set_group_order(s, false, 0, true, DF_SORT_BY_DATE_MODIFIED);
		return true;
	case DF_CMD_SORT_DEF: df_view_state_set_group_order(s, false, 0, true, DF_SORT_BY_DEF); return true;
	case DF_CMD_SORT_NAME: df_view_state_set_group_order(s, false, 0, true, DF_SORT_BY_NAME); return true;
	case DF_CMD_SORT_SIZE: df_view_state_set_group_order(s, false, 0, true, DF_SORT_BY_SIZE); return true;

	case DF_CMD_SORT_DATES_DESCENDING: setting_toggle(&st->sort_dates_descending); return true;
	case DF_CMD_SORT_DATES_ASCENDING:
		st->sort_dates_descending = false;
		setting_toggle(&st->sort_dates_descending);
		st->sort_dates_descending = false;
		return true;
	case DF_CMD_SORT_NAMES_DESCENDING: setting_toggle(&st->sort_names_descending); return true;
	case DF_CMD_SORT_NAMES_ASCENDING:
		st->sort_names_descending = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT);
		return true;
	case DF_CMD_SORT_SIZES_ASCENDING: setting_toggle(&st->sort_sizes_ascending); return true;
	case DF_CMD_SORT_SIZES_DESCENDING:
		st->sort_sizes_ascending = false;
		df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT);
		return true;

	case DF_CMD_SYNC_ANALYZE: df_sync_analyze(s); return true;
	case DF_CMD_SYNC_RUN: df_sync_run(s); return true;

	case DF_CMD_TAGS_RUN:
		if (df_tag_review_is_open()) df_tag_review_run(s);
		else df_tags_run(s);
		return true;
	case DF_CMD_TAGS_UNDO: df_tag_review_do_undo(s); return true;

	case DF_CMD_TOOL_ADJUST_DATE:
		df_batch_set_mode(DF_BATCH_MODE_ADJUST_DATE);
		df_view_state_set_view_mode(s, DF_VIEW_TYPE_BATCH);
		return true;

	case DF_CMD_TOOL_BURN:
		df_view_state_pause(s);
		if (df_can_process_selection_or_explain(s, df_tt(DF_T_BURN_TITLE), DF_PROCESS_LOCAL_FILE_OR_FOLDER))
		{
			char text[DF_LINE_CAP];
			const dd_slice_u8 message = dd_slice_of(text, sizeof text);
			df_format_plural_named(DF_P_BURN_INFO_FMT, df_item_set_first_name(&s->selected),
			                       (int64_t)s->selected.items.count, df_item_set_file_size(&s->selected), 0, message);
			df_text_append(message, df_cs("\n\n"));
			df_text_append(message, df_tt(DF_T_BURN_HELP));
			(void)df_dialog_confirm(DF_ICON_DISK, df_tt(DF_T_BURN_TITLE), df_cs(text), df_tt(DF_T_BURN_STAGE),
			                        on_burn_dialog, NULL);
		}
		return true;

	case DF_CMD_TOOL_CONVERT:
		df_batch_set_mode(DF_BATCH_MODE_CONVERT);
		df_view_state_set_view_mode(s, DF_VIEW_TYPE_BATCH);
		return true;

	case DF_CMD_TOOL_COPY_TO_FOLDER:
	case DF_CMD_TOOL_MOVE_TO_FOLDER:
	{
		const bool is_move = id == DF_CMD_TOOL_MOVE_TO_FOLDER;
		df_view_state_pause(s);
		if (df_can_process_selection_or_explain(s, df_tt(is_move ? DF_T_COMMAND_MOVE : DF_T_COMMAND_COPY),
		                                        DF_PROCESS_LOCAL_FILE_OR_FOLDER))
		{
			df_copy_move_invoke(s, is_move);
		}
		return true;
	}

	case DF_CMD_TOOL_DELETE: df_frame_delete_items(&s->selected); return true;
	case DF_CMD_TOOL_DESKTOP_BACKGROUND: df_desktop_background_invoke(s); return true;
	case DF_CMD_TOOL_EDIT:
		/* A queued selection invalidation can still be pending when the shortcut arrives. */
		(void)df_view_state_update_selection(s);
		if (df_view_state_can_edit_media(s)) df_view_state_set_view_mode(s, DF_VIEW_TYPE_EDIT);
		return true;
	case DF_CMD_TOOL_EDIT_DESCRIPTION:
		df_batch_focus_description_on_opening();
		df_batch_set_mode(DF_BATCH_MODE_METADATA);
		df_view_state_set_view_mode(s, DF_VIEW_TYPE_BATCH);
		return true;
	case DF_CMD_TOOL_EDIT_METADATA:
		df_batch_set_mode(DF_BATCH_MODE_METADATA);
		df_view_state_set_view_mode(s, DF_VIEW_TYPE_BATCH);
		return true;
	case DF_CMD_TOOL_EJECT: df_eject_invoke(s); return true;
	case DF_CMD_TOOL_FILE_PROPERTIES:
		if (df_can_process_selection_or_explain(s, df_tt(DF_T_OPEN_PROPERTIES_TITLE), DF_PROCESS_LOCAL_FILE_OR_FOLDER))
		{
			df_array prop_paths;
			df_array_init(&prop_paths, sizeof(dd_string));
			(void)df_item_set_file_paths(&s->selected, false, &prop_paths);
			(void)df_item_set_folder_paths(&s->selected, &prop_paths);
			df_show_file_properties(df_frame_window(),
			                        (dd_view_string){(const dd_string*)prop_paths.p, prop_paths.count});
			df_array_free(&prop_paths);
		}
		return true;
	case DF_CMD_TOOL_IMPORT: df_view_state_set_view_mode(s, DF_VIEW_TYPE_IMPORT); return true;
	case DF_CMD_TOOL_LOCATE:
		if (df_can_process_selection_or_explain(s, df_tt(DF_T_COMMAND_LOCATE), DF_PROCESS_CAN_SAVE_METADATA))
		{
			df_view_state_set_view_mode(s, DF_VIEW_TYPE_LOCATE);
		}
		return true;
	case DF_CMD_TOOL_MOVIE: df_view_state_set_view_mode(s, DF_VIEW_TYPE_MOVIE); return true;
	case DF_CMD_TOOL_MOVIE_ADD: df_movie_view_add_files(); return true;
	case DF_CMD_TOOL_MOVIE_ADD_TEXT: df_movie_view_add_text_screen(); return true;
	case DF_CMD_TOOL_MOVIE_OPEN: df_movie_view_open_project(); return true;
	case DF_CMD_TOOL_MOVIE_RELINK: df_movie_view_relink_missing(); return true;
	case DF_CMD_TOOL_MOVIE_REMOVE: df_movie_view_remove_current(); return true;
	case DF_CMD_TOOL_MOVIE_RENDER: df_movie_view_render_movie(); return true;
	case DF_CMD_TOOL_MOVIE_SAVE: df_movie_view_save_project(); return true;
	case DF_CMD_TOOL_MOVIE_SELECT_ALL: df_movie_view_select_all(); return true;
	case DF_CMD_TOOL_MOVIE_SEND_TO_END: df_movie_view_send_selection_to_end(); return true;
	case DF_CMD_TOOL_NEW_FOLDER: new_folder_invoke(s); return true;
	case DF_CMD_TOOL_OPEN_WITH: df_open_with_invoke(s); return true;
	case DF_CMD_TOOL_REFRESH:
		if (s->view_mode == DF_VIEW_TYPE_BATCH) df_batch_refresh_encode_settings(s);
		return true;
	case DF_CMD_TOOL_RENAME:
		df_view_state_pause(s);
		if (df_can_process_selection_or_explain(s, df_tt(DF_T_COMMAND_RENAME), DF_PROCESS_LOCAL_FILE_OR_FOLDER))
		{
			if (s->selected.items.count > 1)
			{
				df_view_state_set_view_mode(s, DF_VIEW_TYPE_RENAME);
			}
			else if (s->selected.items.count == 1)
			{
				const df_item* it = df_item_set_at(&s->selected, 0);
				if (it != NULL)
				{
					uint8_t pbuf[DF_PATH_CAP];
					const dd_string it_path = df_item_path(it, dd_slice_of(pbuf, sizeof pbuf));
					rename_ctx.item_key = it->key;
					df_text_copy(dd_slice_of((uint8_t*)rename_ctx.name, sizeof rename_ctx.name), df_path_stem(it_path));
					const df_dialog_spec spec = {
						.title = df_tt(DF_T_COMMAND_RENAME),
						.icon = DF_ICON_RENAME,
						.form_fields = rename_form_fields,
						.form_field_count = 1,
						.form_struct = &rename_ctx,
						.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0},
						.default_button = DF_DIALOG_OK,
					};
					(void)df_dialog_show(&spec, on_rename_dialog, NULL);
				}
			}
		}
		return true;

	case DF_CMD_TOOL_ROTATE_ANTICLOCKWISE:
		if (s->view_mode == DF_VIEW_TYPE_EDIT) df_edit_view_rotate_anticlockwise();
		else rotate_invoke(s, DRAW_SIMPLE_ROT_270);
		return true;
	case DF_CMD_TOOL_ROTATE_CLOCKWISE:
		if (s->view_mode == DF_VIEW_TYPE_EDIT) df_edit_view_rotate_clockwise();
		else rotate_invoke(s, DRAW_SIMPLE_ROT_90);
		return true;
	case DF_CMD_TOOL_ROTATE_RESET: df_edit_view_rotate_reset(); return true;
	case DF_CMD_TOOL_RUN:
		if (s->view_mode == DF_VIEW_TYPE_BATCH) df_batch_run(s);
		else df_view_rename_run();
		return true;
	case DF_CMD_TOOL_SAVE_CURRENT_VIDEO_FRAME: df_capture_invoke(s); return true;
	case DF_CMD_TOOL_SCAN: df_scan_invoke(s); return true;
	case DF_CMD_TOOL_SHARE: df_share_invoke(s); return true;
	case DF_CMD_TOOL_SYNC: df_view_state_set_view_mode(s, DF_VIEW_TYPE_SYNC); return true;
	case DF_CMD_TOOL_TAG: df_view_state_set_view_mode(s, DF_VIEW_TYPE_TAGS); return true;

	case DF_CMD_VERBOSE_METADATA:
		setting_toggle(&st->verbose_metadata);
		df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS);
		return true;

	case DF_CMD_VIEW_CANCEL:
	{
		const df_view_ops* ops = df_frame_view_ops(s->view_mode);
		if (ops != NULL && ops->cancel_operation != NULL) ops->cancel_operation(s);
		return true;
	}
	case DF_CMD_VIEW_CLOSE:
		if (df_dialog_is_open())
		{
			/* Escape, with a modal dialog up that left it: never the view behind the dialog. */
			return true;
		}
		if (s->is_full_screen)
		{
			df_frame_toggle_full_screen();
			return true;
		}
		/* fall through */
	case DF_CMD_VIEW_ITEMS:
	{
		const df_view_ops* ops = df_frame_view_ops(s->view_mode);
		if (ops != NULL && ops->exit != NULL) ops->exit(s);
		return true;
	}
	case DF_CMD_VIEW_FAVORITE_TAGS:
		st->sidebar.show_favorite_tags_only = !st->sidebar.show_favorite_tags_only;
		df_frame_invalidate_view(DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_OPTIONS_SAVE |
		                         DF_VIEW_INVALID_COMMAND_STATE);
		return true;
	case DF_CMD_VIEW_FULLSCREEN: df_frame_toggle_full_screen(); return true;
	case DF_CMD_VIEW_HELP: df_about_invoke(s); return true;
	case DF_CMD_VIEW_MAXIMIZE: (void)pf_window_command(DF_WINDOW_MAIN, PF_CMD_MAXIMISE); return true;
	case DF_CMD_VIEW_MINIMIZE: (void)pf_window_command(DF_WINDOW_MAIN, PF_CMD_MINIMISE); return true;
	case DF_CMD_VIEW_RESTORE: (void)pf_window_command(DF_WINDOW_MAIN, PF_CMD_RESTORE); return true;
	case DF_CMD_VIEW_SHOW_SIDEBAR:
		setting_toggle(&st->show_sidebar);
		df_frame_update_bars();
		return true;
	case DF_CMD_VIEW_OTHER_SCREEN:
		st->show_other_screen = !st->show_other_screen;
		df_frame_update_other_screen();
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
		return true;

	case DF_CMD_VIEW_ZOOM:
		if (s->display != NULL && df_display_state_can_zoom(s->display)) df_display_state_toggle_zoom(s->display);
		return true;
	case DF_CMD_VIEW_ZOOM_FIT:
		if (s->display != NULL && df_display_state_can_zoom(s->display)) df_display_state_set_zoom(s->display, false);
		return true;
	case DF_CMD_VIEW_ZOOM_FIT_WIDTH:
		if (s->display != NULL && df_display_state_can_zoom(s->display))
			df_display_state_zoom_fit_variant(s->display, DF_ZOOM_SCALE_FIT_WIDTH);
		return true;
	case DF_CMD_VIEW_ZOOM_FILL:
		if (s->display != NULL && df_display_state_can_zoom(s->display))
			df_display_state_zoom_fit_variant(s->display, DF_ZOOM_SCALE_FILL);
		return true;
	case DF_CMD_VIEW_ZOOM_TOGGLE_FIT:
		if (s->display != NULL && df_display_state_can_zoom(s->display)) df_display_state_toggle_zoom_fit(s->display);
		return true;
	case DF_CMD_VIEW_ZOOM_IN:
		if (s->view_mode == DF_VIEW_TYPE_EXPLORE) df_explore_step_globe_zoom(1);
		else if (s->display != NULL && df_display_state_can_zoom(s->display))
			df_display_state_adjust_zoom_scale(s->display, 1);
		return true;
	case DF_CMD_VIEW_ZOOM_PANE_FLIP:
		if (s->display != NULL) df_display_state_flip_zoom_pane(s->display);
		return true;
	case DF_CMD_VIEW_ZOOM_OUT:
		if (s->view_mode == DF_VIEW_TYPE_EXPLORE) df_explore_step_globe_zoom(-1);
		else if (s->display != NULL && df_display_state_can_zoom(s->display))
			df_display_state_adjust_zoom_scale(s->display, -1);
		return true;
	case DF_CMD_VIEW_ZOOM_100:
		if (s->display != NULL && df_display_state_can_zoom(s->display)) df_display_state_zoom_100(s->display);
		return true;
	case DF_CMD_VIEW_ZOOM_NAVIGATOR_AUTO_HIDE:
		st->zoom_navigator = DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE;
		if (s->display != NULL) df_display_state_mark_zoom_activity(s->display);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_CONTROLLER);
		return true;
	case DF_CMD_VIEW_ZOOM_NAVIGATOR_OFF:
		st->zoom_navigator = DF_ZOOM_NAVIGATOR_MODE_OFF;
		if (s->display != NULL) df_display_state_mark_zoom_activity(s->display);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_CONTROLLER);
		return true;
	}

	return false;
}

bool df_commands_is_bound(df_command id)
{
	return id > DF_CMD_NONE && (int32_t)id < DF_COMMAND_COUNT;
}

const df_chrome_icons* df_chrome_icons_get(void)
{
	static const df_chrome_icons icons = {
		.check = DF_ICON_CHECK,
		.checkbox_off = DF_ICON_CHECKBOX_OFF,
		.checkbox_on = DF_ICON_CHECKBOX_ON,
		.radio_off = DF_ICON_RADIO_OFF,
		.radio_on = DF_ICON_RADIO_ON,
		.close = DF_ICON_CLOSE,
		.maximize = DF_ICON_MAXIMIZE,
		.minimize = DF_ICON_MINIMIZE,
		.restore = DF_ICON_RESTORE,
	};
	return &icons;
}

uint16_t df_normalize_numpad(uint16_t key)
{
	if (key >= PF_KEY_NUMPAD_0 && key <= (uint16_t)(PF_KEY_NUMPAD_0 + 9))
	{
		return (uint16_t)('0' + (key - PF_KEY_NUMPAD_0));
	}
	return key;
}

df_command df_close_shortcut_target(const df_view_state* s)
{
	if (s == NULL)
	{
		return DF_CMD_NONE;
	}
	if (!df_view_state_is_items_or_media_view(s))
	{
		return DF_CMD_VIEW_CLOSE;
	}
	if (s->is_full_screen)
	{
		return DF_CMD_VIEW_FULLSCREEN;
	}
	const df_display_state* display = s->display;
	if (display != NULL && (df_display_state_is_zoom_mode(display) || df_display_state_is_playing_slideshow(display)))
	{
		return DF_CMD_NONE;
	}
	return DF_CMD_EXIT;
}

dd_string df_command_shortcut_hint(const df_view_state* s, df_command cmd_id, dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	uint8_t kbuf[64];
	dd_string accel = df_string_empty();
	if (cmd_id == DF_CMD_EXIT && df_close_shortcut_target(s) == DF_CMD_EXIT)
	{
		const df_display_state* display = s != NULL ? s->display : NULL;
		if (display == NULL || !df_display_state_is_running_c64(display))
		{
			accel = ui_key_text(UI_MOD_CTRL | (UI_KEY_F1 + 3), dd_slice_of(kbuf, sizeof kbuf));
		}
	}
	if (accel.len == 0)
	{
		const ui_command* cmd = ui_app_command(df_ui_app(), (uint32_t)cmd_id);
		if (cmd != NULL)
		{
			accel = ui_command_keys_text(cmd, dd_slice_of(kbuf, sizeof kbuf));
		}
	}
	if (accel.len == 0)
	{
		return df_string_empty();
	}
	const dd_string press = df_tt(DF_T_KEYBOARD_ACCELERATOR_PRESS);
	const int n = snprintf((char*)out.p, out.len, "%.*s %.*s", (int)press.len, (const char*)press.p, (int)accel.len,
	                       (const char*)accel.p);
	if (n <= 0)
	{
		return df_string_empty();
	}
	const size_t len = (size_t)n < out.len ? (size_t)n : out.len - 1;
	return dd_string_make(out.p, len);
}
