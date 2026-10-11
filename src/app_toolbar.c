// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Title/navigation bar and status bar views. Defines the static ui_def tables,
// state blocks, callbacks, and sync logic for DF_SLOT_TITLE and DF_SLOT_STATUS.

#include "app_toolbar.h"

#include "app.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_info_bubble.h"
#include "app_search.h"
#include "app_settings.h"
#include "app_sidebar.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "app_version.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/post.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/number.h"
#include "libdesktop/ui/controls.h"
#include "model.h"
#include "model_index.h"
#include "ui_controls.h"
#include "ui_elements.h"
#include "ui_view.h"
#include "util_interfaces.h"
#include "view_faces.h"
#include "view_items.h"

#include <stdio.h>
#include <string.h>

enum
{
	DF_TOOLBAR_MAX_ENTRIES = 16,
	DF_TOOLBAR_UNDO_CAP = 2048,
	DF_TITLE_TIMER_BRAND = DF_TITLE_BRAND_NAME + 1,
	DF_TITLE_NAVIGATION,
	DF_STATUS_LEADING = DF_STATUS_EDIT_PREVIEW + 1,
	DF_STATUS_ITEMS,
	DF_STATUS_TASK,
	DF_TITLE_BRAND_INTERVAL_MS = 33,
	DF_TITLE_SIDE_WIDTH = 136,
	DF_TITLE_LOGO = 32,
	DF_TITLE_ADDRESS_ROOM = 160,
	DF_TITLE_PAD = 8,
	DF_TITLE_GAP = 12,
	DF_TITLE_GROUP_GAP = 8,
	DF_TITLE_NAV_GAP = 4,
	DF_TITLE_NAV_BUTTON = 32,
	DF_TITLE_CAPTION_BUTTON = 40,
	DF_TITLE_BUTTON_HEIGHT = 36,
	DF_STATUS_BUTTON_HEIGHT = 24,
	DF_STATUS_TASK_WIDTH = 140,
	DF_STATUS_TASK_MAX_WIDTH = 320,
	DF_STATUS_TASK_FONT = 16,
	DF_STATUS_MORE_WIDTH = 32,
	DF_STATUS_GAP = 8,
	DF_STATUS_PAD = 12,
	DF_STATUS_FILTER_WIDTH = 128,
	DF_STATUS_SIZE_WIDTH = 84,
	DF_STATUS_FACE_FILTER_WIDTH = 150,
	DF_STATUS_FACE_SIZE_WIDTH = 100,
	DF_STATUS_PROGRESS_WIDTH = 140,
	DF_STATUS_TASK_GAP = 2
};

typedef struct df_toolbar_button_item
{
	uint32_t command;
	uint32_t reserved;
	ui_button_state button;
	char text[DF_NAME_CAP];
} df_toolbar_button_item;

typedef struct df_title_view
{
	ui_view view;
	ui_box_state bar;
	ui_box_state brand;
	ui_box_state navigation;
	ui_canvas_state brand_icon;
	df_app_logo logo;
	ui_label_state brand_name;
	bool brand_shown;
	bool brand_pressed;
	ui_button_state sidebar;
	ui_button_state new_version;
	ui_button_state back;
	ui_button_state forward;
	ui_button_state parent;
	ui_button_state refresh;
	ui_label_state view_title;
	char view_title_text[DF_LINE_CAP];
	ui_edit_state address;
	char address_text[DF_PATH_CAP];
	char address_undo[DF_TOOLBAR_UNDO_CAP];
	ui_button_state favorite;
	ui_button_state prev_folder;
	ui_button_state next_folder;
	ui_button_state explore;
	ui_button_state faces;
	ui_button_state menu;
	ui_repeat_state top_repeat;
	df_toolbar_button_item top_items[DF_TOOLBAR_MAX_ENTRIES];
	ui_button_state minimise;
	ui_button_state maximise;
	ui_button_state close;
	ui_button_state close_view;
	bool address_focused;
	bool completions_waiting; /* answered inside the title view's callback, and listed once it returns */
	char address_original[DF_PATH_CAP];
} df_title_view;

typedef struct df_status_view
{
	ui_view view;
	ui_box_state bar;
	ui_box_state leading;
	ui_box_state items;
	ui_box_state task;
	ui_button_state other_screen;
	ui_button_state options;
	ui_button_state tools;
	ui_button_state playback;
	ui_button_state recent_changes;
	ui_button_state open;
	char open_text[DF_LINE_CAP];
	ui_button_state explore_places;
	ui_button_state explore_calendar;
	ui_button_state zoom_out;
	ui_button_state zoom_in;
	ui_edit_state face_filter;
	char face_filter_text[DF_LINE_CAP];
	char face_filter_undo[DF_TOOLBAR_UNDO_CAP];
	ui_slider_state face_size;
	ui_label_state status;
	char status_text[DF_LINE_CAP];
	ui_progress_state progress;
	ui_label_state totals;
	char totals_text[DF_LINE_CAP];
	ui_slider_state item_size;
	ui_edit_state item_filter;
	char item_filter_text[DF_LINE_CAP];
	char item_filter_undo[DF_TOOLBAR_UNDO_CAP];
	ui_button_state item_photos;
	ui_button_state item_videos;
	ui_button_state item_audio;
	ui_button_state item_recursive;
	ui_button_state item_group;
	char item_photos_text[32];
	char item_videos_text[32];
	char item_audio_text[32];
	char item_group_text[DF_LINE_CAP];
	ui_button_state more;
	ui_button_state edit_preview;
	df_view_bars bars;
	ui_repeat_state bottom_repeat;
	df_toolbar_button_item bottom_items[DF_TOOLBAR_MAX_ENTRIES];
	ui_button_state cancel;
	uint32_t focused_filter; /* 0: none, 1: items, 2: faces */
	char filter_original[DF_LINE_CAP];
	bool progress_shown;
	bool item_size_dragging;
	bool face_size_dragging;
} df_status_view;

// clang-format off
static const ui_def title_def[] = {
	{.kind = UI_ROW, .children = 4, .id = DF_TITLE_BAR, .height = 48, .pad_x = DF_TITLE_PAD, .gap = DF_TITLE_GAP,
	 .state = offsetof(df_title_view, bar), .flags = UI_CAPTION | UI_CHROME},
	{.kind = UI_ROW, .children = 2, .id = DF_TITLE_BRAND, .gap = DF_TITLE_GROUP_GAP, .align = UI_ALIGN_CENTRE,
	 .state = offsetof(df_title_view, brand)},
	{.kind = UI_CANVAS, .id = DF_TITLE_BRAND_ICON, .width = DF_TITLE_LOGO, .height = DF_TITLE_LOGO,
	 .state = offsetof(df_title_view, brand_icon)},
	{.kind = UI_LABEL, .id = DF_TITLE_BRAND_NAME, .text = DD_STR("Diffractor"), .style = UI_TEXT_HEADING,
	 .width = DF_TITLE_SIDE_WIDTH - DF_TITLE_LOGO - DF_TITLE_GROUP_GAP, .state = offsetof(df_title_view, brand_name)},
	{.kind = UI_COLUMN, .children = 1, .id = DF_TITLE_NAVIGATION, .grow = 1,
	 .state = offsetof(df_title_view, navigation)},
	{.kind = UI_ROW, .children = 3, .width = 1040, .height = DF_TITLE_BUTTON_HEIGHT, .gap = DF_TITLE_GROUP_GAP, .align = UI_ALIGN_CENTRE},
	{.kind = UI_ROW, .children = 6, .gap = DF_TITLE_NAV_GAP},
	{.kind = UI_BUTTON, .id = DF_TITLE_SIDEBAR, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, sidebar),
	 .icon = DF_ICON_NAVIGATION, .command = DF_CMD_VIEW_SHOW_SIDEBAR, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_NEW_VERSION, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, new_version),
	 .icon = DF_ICON_LIGHTBULB, .command = DF_CMD_INFO_NEW_VERSION, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = DF_TITLE_BACK, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, back),
	 .icon = DF_ICON_BACK, .command = DF_CMD_BROWSE_BACK, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_FORWARD, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, forward),
	 .icon = DF_ICON_NEXT, .command = DF_CMD_BROWSE_FORWARD, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_PARENT, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, parent),
	 .icon = DF_ICON_PARENT, .command = DF_CMD_BROWSE_PARENT, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_REFRESH, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, refresh),
	 .icon = DF_ICON_REFRESH, .command = DF_CMD_REFRESH, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_EDIT, .id = DF_TITLE_ADDRESS, .grow = 1, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, address),
	 .buffer = offsetof(df_title_view, address_text), .capacity = sizeof(((df_title_view*)0)->address_text),
	 .extra = offsetof(df_title_view, address_undo), .extra_capacity = sizeof(((df_title_view*)0)->address_undo),
	 .text = DD_STR("Search or folder"), .style = UI_EDIT_PATH, .flags = UI_EDIT_LIGHT},
	{.kind = UI_ROW, .children = 6, .gap = DF_TITLE_NAV_GAP},
	{.kind = UI_BUTTON, .id = DF_TITLE_FAVORITE, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, favorite),
	 .icon = DF_ICON_STAR, .command = DF_CMD_FAVORITE, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS | UI_TOOLTIP},
	{.kind = UI_BUTTON, .id = DF_TITLE_PREV_FOLDER, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, prev_folder),
	 .icon = DF_ICON_LEFT, .command = DF_CMD_BROWSE_PREVIOUS_FOLDER, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_NEXT_FOLDER, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, next_folder),
	 .icon = DF_ICON_RIGHT, .command = DF_CMD_BROWSE_NEXT_FOLDER, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_EXPLORE, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, explore),
	 .icon = DF_ICON_WORLD, .command = DF_CMD_EXPLORE, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_FACES, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, faces),
	 .icon = DF_ICON_ALBUM_ARTIST, .command = DF_CMD_FACES, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_MENU, .width = DF_TITLE_NAV_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, menu),
	 .icon = DF_ICON_MORE, .group = DF_MENU_MAIN, .style = UI_BUTTON_MENU, .flags = UI_NO_FOCUS | UI_BUTTON_ICON_ONLY},
	{.kind = UI_LABEL, .id = DF_TITLE_VIEW_TITLE, .grow = 1, .state = offsetof(df_title_view, view_title),
	 .buffer = offsetof(df_title_view, view_title_text),
	 .capacity = sizeof(((df_title_view*)0)->view_title_text), .style = UI_TEXT_STRONG, .flags = UI_HIDDEN},
	{.kind = UI_ROW, .children = 5, .min_width = DF_TITLE_SIDE_WIDTH, .gap = 2,
	 .align = UI_ALIGN_CENTRE | UI_JUSTIFY_END},
	{.kind = UI_REPEAT, .children = 1, .id = DF_TITLE_TOP_REPEAT, .gap = 0,
	 .state = offsetof(df_title_view, top_repeat), .extra = offsetof(df_title_view, top_items),
	 .extra_capacity = sizeof(((df_title_view*)0)->top_items), .stride = sizeof(df_toolbar_button_item),
	 .style = UI_REPEAT_ROW},
	{.kind = UI_BUTTON, .id = DF_TITLE_TOP_BUTTON,
	 .state = offsetof(df_title_view, top_items) + offsetof(df_toolbar_button_item, button),
	 .buffer = offsetof(df_title_view, top_items) + offsetof(df_toolbar_button_item, text),
	 .capacity = sizeof(((df_toolbar_button_item*)0)->text),
	 .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_MINIMISE, .width = DF_TITLE_CAPTION_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, minimise),
	 .icon = DF_ICON_MINIMIZE, .command = UI_CMD_MINIMISE, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_TITLE_MAXIMISE, .width = DF_TITLE_CAPTION_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, maximise),
	 .icon = DF_ICON_MAXIMIZE, .command = UI_CMD_MAXIMISE, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS,
	 .restore_icon = DF_ICON_RESTORE},
	{.kind = UI_BUTTON, .id = DF_TITLE_CLOSE, .width = DF_TITLE_CAPTION_BUTTON, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, close),
	 .label = DF_T_COMMAND_APP_EXIT, .icon = DF_ICON_CLOSE, .command = UI_CMD_CLOSE,
	 .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS | UI_TOOLTIP},
	{.kind = UI_BUTTON, .id = DF_TITLE_CLOSE_VIEW, .height = DF_TITLE_BUTTON_HEIGHT,
	 .state = offsetof(df_title_view, close_view), .icon = DF_ICON_BACK,
	 .command = DF_CMD_VIEW_CLOSE, .style = UI_BUTTON_FLAT,
	 .flags = UI_NO_FOCUS | UI_HIDDEN}
};

static const ui_def status_def[] = {
	{.kind = UI_ROW, .children = 6, .id = DF_STATUS_BAR, .height = 36, .pad_x = DF_STATUS_PAD, .gap = DF_STATUS_GAP,
	 .align = UI_ALIGN_CENTRE, .state = offsetof(df_status_view, bar), .flags = UI_CHROME},
	{.kind = UI_ROW, .children = 12, .id = DF_STATUS_LEADING, .gap = DF_STATUS_TASK_GAP,
	 .state = offsetof(df_status_view, leading)},
	{.kind = UI_BUTTON, .id = DF_STATUS_OTHER_SCREEN, .state = offsetof(df_status_view, other_screen),
	 .icon = DF_ICON_OTHER_SCREEN, .command = DF_CMD_VIEW_OTHER_SCREEN, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS | UI_HIDDEN | UI_TOOLTIP},
	{.kind = UI_BUTTON, .id = DF_STATUS_OPTIONS, .state = offsetof(df_status_view, options),
	 .icon = DF_ICON_SETTINGS, .command = DF_CMD_OPTIONS, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_STATUS_TOOLS, .state = offsetof(df_status_view, tools),
	 .command = DF_CMD_MENU_TOOLS, .group = DF_MENU_TOOLS_TOOLBAR, .style = UI_BUTTON_MENU,
	 .flags = UI_NO_FOCUS | UI_BUTTON_ICON_ONLY},
	{.kind = UI_BUTTON, .id = DF_STATUS_PLAYBACK, .state = offsetof(df_status_view, playback),
	 .command = DF_CMD_PLAYBACK_MENU, .group = DF_MENU_PLAYBACK, .style = UI_BUTTON_MENU,
	 .flags = UI_NO_FOCUS | UI_BUTTON_ICON_ONLY},
	{.kind = UI_BUTTON, .id = DF_STATUS_RECENT_CHANGES, .state = offsetof(df_status_view, recent_changes),
	 .command = DF_CMD_MENU_RECENT_CHANGES, .group = DF_MENU_RECENT_CHANGES, .style = UI_BUTTON_MENU,
	 .flags = UI_NO_FOCUS | UI_BUTTON_ICON_ONLY},
	{.kind = UI_BUTTON, .id = DF_STATUS_OPEN, .state = offsetof(df_status_view, open),
	 .buffer = offsetof(df_status_view, open_text), .capacity = sizeof(((df_status_view*)0)->open_text),
	 .command = DF_CMD_MENU_OPEN_STATUS, .group = DF_MENU_OPEN_STATUS, .style = UI_BUTTON_MENU, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_STATUS_EXPLORE_PLACES, .state = offsetof(df_status_view, explore_places),
	 .icon = DF_ICON_WORLD, .command = DF_CMD_EXPLORE_PLACES, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = DF_STATUS_EXPLORE_CALENDAR, .state = offsetof(df_status_view, explore_calendar),
	 .icon = DF_ICON_TODAY, .command = DF_CMD_EXPLORE_CALENDAR, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = DF_STATUS_ZOOM_OUT, .state = offsetof(df_status_view, zoom_out),
	 .icon = DF_ICON_ZOOM_OUT, .command = DF_CMD_VIEW_ZOOM_OUT, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = DF_STATUS_ZOOM_IN, .state = offsetof(df_status_view, zoom_in),
	 .icon = DF_ICON_ZOOM_IN, .command = DF_CMD_VIEW_ZOOM_IN, .style = UI_BUTTON_ICON,
	 .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_EDIT, .id = DF_STATUS_FACE_FILTER, .width = DF_STATUS_FACE_FILTER_WIDTH, .min_width = 80,
	 .state = offsetof(df_status_view, face_filter), .buffer = offsetof(df_status_view, face_filter_text),
	 .capacity = sizeof(((df_status_view*)0)->face_filter_text), .extra = offsetof(df_status_view, face_filter_undo),
	 .extra_capacity = sizeof(((df_status_view*)0)->face_filter_undo), .label = DF_T_FACES_FILTER,
	 .style = UI_EDIT_SEARCH, .flags = UI_HIDDEN},
	{.kind = UI_SLIDER, .id = DF_STATUS_FACE_SIZE, .label = DF_T_TOOLTIP_THUMBNAIL_SIZE, .width = DF_STATUS_FACE_SIZE_WIDTH, .min_width = 56,
	 .state = offsetof(df_status_view, face_size), .style = UI_SLIDER_HORIZONTAL,
	 .flags = UI_NO_FOCUS | UI_HIDDEN, .min = DF_FACES_MIN_TILE_SIZE, .max = DF_FACES_MAX_TILE_SIZE, .step = 4.0},
	{.kind = UI_LABEL, .id = DF_STATUS_TEXT, .grow = 1, .state = offsetof(df_status_view, status),
	 .buffer = offsetof(df_status_view, status_text), .capacity = sizeof(((df_status_view*)0)->status_text),
	 .flags = UI_TOOLTIP},
	{.kind = UI_PROGRESS, .id = DF_STATUS_PROGRESS, .width = DF_STATUS_PROGRESS_WIDTH, .state = offsetof(df_status_view, progress),
	 .flags = UI_HIDDEN, .max = 1.0},
	{.kind = UI_ROW, .children = 8, .id = DF_STATUS_ITEMS, .gap = DF_STATUS_TASK_GAP, .state = offsetof(df_status_view, items)},
	{.kind = UI_SLIDER, .id = DF_STATUS_ITEM_SIZE, .label = DF_T_TOOLTIP_THUMBNAIL_SIZE, .width = DF_STATUS_SIZE_WIDTH, .state = offsetof(df_status_view, item_size),
	 .style = UI_SLIDER_HORIZONTAL, .flags = UI_NO_FOCUS | UI_TOOLTIP, .min = 0.0, .max = DF_ITEM_SCALE_POSITION_MAX, .step = 1.0},
	{.kind = UI_EDIT, .id = DF_STATUS_ITEM_FILTER, .width = DF_STATUS_FILTER_WIDTH, .min_width = 80,
	 .state = offsetof(df_status_view, item_filter), .buffer = offsetof(df_status_view, item_filter_text),
	 .capacity = sizeof(((df_status_view*)0)->item_filter_text), .extra = offsetof(df_status_view, item_filter_undo),
	 .extra_capacity = sizeof(((df_status_view*)0)->item_filter_undo), .label = DF_T_FILTER,
	 .style = UI_EDIT_SEARCH, .flags = UI_EDIT_LIGHT},
	{.kind = UI_BUTTON, .id = DF_STATUS_ITEM_PHOTOS, .state = offsetof(df_status_view, item_photos),
	 .buffer = offsetof(df_status_view, item_photos_text), .capacity = sizeof(((df_status_view*)0)->item_photos_text),
	 .command = DF_CMD_FILTER_PHOTOS, .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_STATUS_ITEM_VIDEOS, .state = offsetof(df_status_view, item_videos),
	 .buffer = offsetof(df_status_view, item_videos_text), .capacity = sizeof(((df_status_view*)0)->item_videos_text),
	 .command = DF_CMD_FILTER_VIDEOS, .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_STATUS_ITEM_AUDIO, .state = offsetof(df_status_view, item_audio),
	 .buffer = offsetof(df_status_view, item_audio_text), .capacity = sizeof(((df_status_view*)0)->item_audio_text),
	 .command = DF_CMD_FILTER_AUDIO, .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_STATUS_ITEM_RECURSIVE, .state = offsetof(df_status_view, item_recursive),
	 .command = DF_CMD_BROWSE_RECURSIVE, .style = UI_BUTTON_ICON, .flags = UI_NO_FOCUS},
	{.kind = UI_LABEL, .id = DF_STATUS_TOTALS, .state = offsetof(df_status_view, totals),
	 .buffer = offsetof(df_status_view, totals_text), .capacity = sizeof(((df_status_view*)0)->totals_text),
	 .flags = UI_TOOLTIP},
	{.kind = UI_BUTTON, .id = DF_STATUS_ITEM_GROUP, .state = offsetof(df_status_view, item_group),
	 .buffer = offsetof(df_status_view, item_group_text), .capacity = sizeof(((df_status_view*)0)->item_group_text),
	 .command = DF_CMD_MENU_GROUP_TOOLBAR, .group = DF_MENU_GROUP_TOOLBAR, .style = UI_BUTTON_MENU, .flags = UI_NO_FOCUS},
	{.kind = UI_ROW, .children = 3, .id = DF_STATUS_TASK, .gap = DF_STATUS_TASK_GAP,
	 .state = offsetof(df_status_view, task)},
	{.kind = UI_BUTTON, .id = DF_STATUS_MORE, .width = DF_STATUS_MORE_WIDTH, .height = DF_STATUS_BUTTON_HEIGHT,
	 .state = offsetof(df_status_view, more), .command = DF_CMD_MENU_BAR_MORE, .group = DF_MENU_BAR_MORE,
	 .icon = DF_ICON_MORE, .style = UI_BUTTON_MENU, .flags = UI_BUTTON_ICON_ONLY | UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_BUTTON, .id = DF_STATUS_EDIT_PREVIEW, .height = DF_STATUS_BUTTON_HEIGHT,
	 .state = offsetof(df_status_view, edit_preview), .command = DF_CMD_EDIT_ITEM_PREVIEW,
	 .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS | UI_HIDDEN},
	{.kind = UI_REPEAT, .children = 1, .id = DF_STATUS_BOTTOM_REPEAT, .gap = DF_STATUS_TASK_GAP,
	 .state = offsetof(df_status_view, bottom_repeat), .extra = offsetof(df_status_view, bottom_items),
	 .extra_capacity = sizeof(((df_status_view*)0)->bottom_items), .stride = sizeof(df_toolbar_button_item),
	 .style = UI_REPEAT_ROW},
	{.kind = UI_BUTTON, .id = DF_STATUS_BOTTOM_BUTTON,
	 .state = offsetof(df_status_view, bottom_items) + offsetof(df_toolbar_button_item, button),
	 .buffer = offsetof(df_status_view, bottom_items) + offsetof(df_toolbar_button_item, text),
	 .capacity = sizeof(((df_toolbar_button_item*)0)->text),
	 .max_width = DF_STATUS_TASK_MAX_WIDTH, .height = DF_STATUS_BUTTON_HEIGHT,
	 .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON, .id = DF_STATUS_CANCEL, .state = offsetof(df_status_view, cancel),
	 .icon = DF_ICON_CANCEL, .label = DF_T_COMMAND_CANCEL_OPERATION, .command = DF_CMD_VIEW_CANCEL,
	 .style = UI_BUTTON_FLAT, .flags = UI_NO_FOCUS | UI_HIDDEN}
};
// clang-format on

static df_title_view title_state = {
	.view = {.def = title_def,
             .count = (uint32_t)(sizeof title_def / sizeof title_def[0]),
             .size = (uint32_t)sizeof title_state,
             .name = DD_STR("title")},
};

static df_status_view status_state = {
	.view = {.def = status_def,
             .count = (uint32_t)(sizeof status_def / sizeof status_def[0]),
             .size = (uint32_t)sizeof status_state,
             .name = DD_STR("status")},
};

ui_view* df_toolbar_title_view(void)
{
	return &title_state.view;
}

ui_view* df_toolbar_status_view(void)
{
	return &status_state.view;
}

static void icon_only(ui_button_state* button, bool compact)
{
	if (compact)
	{
		button->control.flags |= UI_BUTTON_ICON_ONLY;
	}
	else
	{
		button->control.flags &= ~(uint64_t)UI_BUTTON_ICON_ONLY;
	}
}

/* Admit in priority order. A group that misses its budget also excludes lower priorities. */
static bool fits(int32_t* room, int32_t cost)
{
	*room -= cost;
	return *room >= 0;
}

static bool has_entry_control(const df_bar_entry* entries, uint32_t count, df_bar_control ctrl)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		if ((df_bar_control)entries[i].control == ctrl)
		{
			return true;
		}
	}
	return false;
}

static bool has_entry_command(const df_bar_entry* entries, uint32_t count, df_command cmd)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		if ((df_command)entries[i].command == cmd)
		{
			return true;
		}
	}
	return false;
}

static void set_repeat_button(df_toolbar_button_item* item, df_command cmd)
{
	/* The slot owns its layout and damage history even when a different command moves into it. */
	item->command = (uint32_t)cmd;
	item->button.icon = df_command_icon(cmd);
	item->button.control.flags &= ~((uint64_t)UI_DISABLED | UI_BUTTON_ICON_ONLY);
	if (!df_command_enabled(cmd))
	{
		item->button.control.flags |= UI_DISABLED;
	}
	item->button.checked = df_command_checked(cmd) ? 1u : 0u;
	df_text_copy(dd_slice_of((uint8_t*)item->text, sizeof item->text), df_command_toolbar_text(cmd));
}

static uint32_t fill_repeat_buttons(df_toolbar_button_item* out_items, const df_bar_entry* entries, uint32_t count,
                                    bool skip_window_buttons, df_command bound_button)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < count && n < DF_TOOLBAR_MAX_ENTRIES; ++i)
	{
		const uint32_t cmd = entries[i].command;
		if (cmd == 0 || cmd == (uint32_t)bound_button)
		{
			continue;
		}
		if (skip_window_buttons && (cmd == DF_CMD_VIEW_MAXIMIZE || cmd == DF_CMD_VIEW_RESTORE ||
		                            cmd == DF_CMD_VIEW_MINIMIZE || cmd == DF_CMD_VIEW_CLOSE))
		{
			continue;
		}
		if (!df_command_visible((df_command)cmd))
		{
			continue;
		}
		set_repeat_button(&out_items[n++], (df_command)cmd);
	}
	return n;
}

static ui_metrics task_button_metrics(void);
static int32_t task_button_width(dd_string label, bool has_icon, const ui_metrics* metrics);

static void title_navigation(float width)
{
	static const struct
	{
		uint32_t id;
		df_command command;
		uint32_t pair;
	} shortcuts[] = {
		{DF_TITLE_SIDEBAR, DF_CMD_VIEW_SHOW_SIDEBAR, 0},
		{DF_TITLE_PARENT, DF_CMD_BROWSE_PARENT, 0},
		{DF_TITLE_FORWARD, DF_CMD_BROWSE_FORWARD, 0},
		{DF_TITLE_REFRESH, DF_CMD_REFRESH, 0},
		{DF_TITLE_FAVORITE, DF_CMD_FAVORITE, 0},
		{DF_TITLE_PREV_FOLDER, DF_CMD_BROWSE_PREVIOUS_FOLDER, DF_TITLE_NEXT_FOLDER},
		{DF_TITLE_EXPLORE, DF_CMD_EXPLORE, 0},
		{DF_TITLE_FACES, DF_CMD_FACES, 0},
		{DF_TITLE_NEW_VERSION, DF_CMD_INFO_NEW_VERSION, 0},
	};
	const bool nav = title_state.brand_shown;
	int32_t room = (width > 0 ? (int32_t)width : INT32_MAX) - 2 * (DF_TITLE_PAD + DF_TITLE_GAP) - DF_TITLE_LOGO -
	               DF_TITLE_SIDE_WIDTH - 2 * (DF_TITLE_NAV_BUTTON + DF_TITLE_GROUP_GAP) - DF_TITLE_ADDRESS_ROOM;
	ui_view* view = &title_state.view;
	for (size_t i = 0; i < sizeof shortcuts / sizeof shortcuts[0]; ++i)
	{
		const bool pair = shortcuts[i].pair != 0;
		const bool show = nav && df_command_visible(shortcuts[i].command) &&
		                  (!pair || df_command_visible(DF_CMD_BROWSE_NEXT_FOLDER)) &&
		                  fits(&room, (pair ? 2 : 1) * (DF_TITLE_NAV_BUTTON + DF_TITLE_NAV_GAP));
		ui_show(view, shortcuts[i].id, show);
		if (pair)
		{
			ui_show(view, shortcuts[i].pair, show);
		}
	}
	ui_show(view, DF_TITLE_BRAND, true);
	ui_show(view, DF_TITLE_BRAND_NAME, nav && room >= DF_TITLE_SIDE_WIDTH - DF_TITLE_LOGO);
	ui_show(view, DF_TITLE_NAVIGATION, nav);
	ui_show(view, DF_TITLE_BACK, nav);
	ui_show(view, DF_TITLE_ADDRESS, nav);
	ui_show(view, DF_TITLE_MENU, nav);
	ui_show(view, DF_TITLE_VIEW_TITLE, !nav);
	ui_show(view, DF_TITLE_TOP_REPEAT, !nav && title_state.top_repeat.count > 0);
	ui_show(view, DF_TITLE_MINIMISE, nav);
	ui_show(view, DF_TITLE_CLOSE, nav);
	ui_show(view, DF_TITLE_CLOSE_VIEW, !nav);
	if (!nav)
	{
		const ui_metrics metrics = task_button_metrics();
		const int32_t close = task_button_width(df_command_text(DF_CMD_VIEW_CLOSE), true, &metrics);
		icon_only(&title_state.close_view, width > 0 && (int32_t)width < 2 * (DF_TITLE_PAD + DF_TITLE_GAP) +
		                                                                     DF_TITLE_LOGO + DF_TITLE_CAPTION_BUTTON +
		                                                                     2 + close);
	}
}

static ui_metrics task_button_metrics(void)
{
	ui_window* w = df_frame_window();
	const ui_app_def* tables = w != NULL ? ui_window_tables(w) : NULL;
	ui_theme theme;
	if (tables != NULL && tables->theme != NULL)
	{
		ui_theme_resolve(tables->theme, &theme);
	}
	else
	{
		ui_theme_defaults(true, &theme);
	}
	return theme.metrics;
}

static int32_t label_width(dd_string label)
{
	if (label.len == 0)
	{
		return 0;
	}
	uint8_t plain[DF_NAME_CAP];
	label = ui_mnemonic_parse(label, dd_slice_of(plain, sizeof plain)).text;
	draw_text_cache* cache = pf_text_cache();
	draw_font font = 0;
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = df_cs("sans-serif");
	desc.size = (float)DF_STATUS_TASK_FONT;
	desc.weight = 400;
	ld_size size = {0, 0};
	if (cache == NULL || draw_font_make(cache, &desc, &font) != DD_OK ||
	    draw_text_measure(cache, font, DRAW_TEXT_SINGLE_LINE, label, INT32_MAX, 0, &size) != DD_OK)
	{
		return DF_STATUS_TASK_WIDTH;
	}
	return size.width;
}

static int32_t task_button_width(dd_string label, bool has_icon, const ui_metrics* metrics)
{
	if (label.len == 0)
	{
		return metrics->control;
	}
	const int32_t icon_width = has_icon ? metrics->icon + metrics->gap : 0;
	const int32_t width = label_width(label) + 2 * metrics->pad_x + icon_width;
	return width < DF_STATUS_TASK_MAX_WIDTH ? width : DF_STATUS_TASK_MAX_WIDTH;
}

/* Fills the task buttons and keeps the last of them that fit in width, the first giving way to More. */
static uint32_t layout_task_buttons(const df_view_bars* bars, int32_t width, bool* preview, bool* slider)
{
	df_toolbar_button_item* items = status_state.bottom_items;
	const bool has_preview = has_entry_command(bars->bottom, bars->bottom_count, DF_CMD_EDIT_ITEM_PREVIEW) &&
	                         df_command_visible(DF_CMD_EDIT_ITEM_PREVIEW);
	const uint32_t count = fill_repeat_buttons(items, bars->bottom, bars->bottom_count, false,
	                                           DF_CMD_EDIT_ITEM_PREVIEW);
	const ui_metrics metrics = task_button_metrics();
	const int32_t preview_width = has_preview ? task_button_width(df_command_toolbar_text(DF_CMD_EDIT_ITEM_PREVIEW),
	                                                              true, &metrics) +
	                                                (count > 0 ? DF_STATUS_TASK_GAP : 0)
	                                          : 0;
	int32_t widths[DF_TOOLBAR_MAX_ENTRIES];
	int32_t total = preview_width;
	for (uint32_t i = 0; i < count; ++i)
	{
		widths[i] = task_button_width(df_cs(items[i].text), items[i].button.icon != 0, &metrics);
		total += widths[i] + (i != 0 ? DF_STATUS_TASK_GAP : 0);
	}
	const int32_t last = count > 0 ? widths[count - 1] : preview_width;
	const int32_t primary = last +
	                        (count > 1 || (count > 0 && has_preview) ? DF_STATUS_MORE_WIDTH + DF_STATUS_TASK_GAP : 0);
	*slider = *slider && width >= primary + DF_STATUS_FACE_SIZE_WIDTH + DF_STATUS_TASK_GAP;
	if (*slider)
	{
		width -= DF_STATUS_FACE_SIZE_WIDTH + DF_STATUS_TASK_GAP;
	}
	*preview = has_preview;
	uint32_t keep = count;
	if (count + (has_preview ? 1u : 0u) > 1 && total > width)
	{
		int32_t room = width - DF_STATUS_MORE_WIDTH - DF_STATUS_TASK_GAP;
		if (has_preview && count > 0)
		{
			*preview = preview_width + widths[count - 1] <= room;
			room -= *preview ? preview_width : 0;
		}
		int32_t used = 0;
		keep = 0;
		for (uint32_t i = count; i > 0; --i)
		{
			const int32_t next = used + widths[i - 1] + (keep != 0 ? DF_STATUS_TASK_GAP : 0);
			if (keep != 0 && next > room)
			{
				break;
			}
			used = next;
			++keep;
		}
	}
	const uint32_t drop = count - keep;
	uint32_t overflow[DF_TOOLBAR_MAX_ENTRIES + 1];
	uint32_t overflow_count = 0;
	if (has_preview && !*preview)
	{
		overflow[overflow_count++] = DF_CMD_EDIT_ITEM_PREVIEW;
	}
	for (uint32_t i = 0; i < drop; ++i)
	{
		overflow[overflow_count++] = items[i].command;
	}
	df_commands_set_overflow_list((df_command_list){overflow, overflow_count});
	for (uint32_t i = 0; drop > 0 && i < keep; ++i)
	{
		set_repeat_button(&items[i], (df_command)items[i + drop].command);
	}
	if (keep > 0 && primary > width && items[keep - 1].button.icon != 0)
	{
		icon_only(&items[keep - 1].button, true);
	}
	status_state.bottom_repeat.count = keep;
	return overflow_count;
}

static void items_layout(const df_view_bars* bars, bool active, int32_t room, const ui_metrics* metrics)
{
	ui_view* view = &status_state.view;
	const int32_t icon = metrics->control;
	const int32_t step = icon + DF_STATUS_TASK_GAP;
	/* Reserve the filter and a readable selection summary before adding shortcuts, then labels. */
	room -= DF_STATUS_FILTER_WIDTH + 2 * icon;
	const bool playback = active && df_command_visible(DF_CMD_PLAYBACK_MENU) &&
	                      has_entry_command(bars->bottom_leading, bars->bottom_leading_count, DF_CMD_PLAYBACK_MENU);
	ui_show(view, DF_STATUS_PLAYBACK, playback);
	room -= playback ? icon : 0;
	const struct
	{
		uint32_t id;
		df_command command;
		int32_t cost;
		bool leading;
	} shortcuts[] = {
		{DF_STATUS_ITEM_GROUP, DF_CMD_MENU_GROUP_TOOLBAR, step, false},
		{DF_STATUS_ITEM_RECURSIVE, DF_CMD_BROWSE_RECURSIVE, step, false},
		{DF_STATUS_OPEN, DF_CMD_MENU_OPEN_STATUS, step, true},
		{DF_STATUS_OPTIONS, DF_CMD_OPTIONS, step, true},
		{DF_STATUS_TOOLS, DF_CMD_MENU_TOOLS, step, true},
		{DF_STATUS_RECENT_CHANGES, DF_CMD_MENU_RECENT_CHANGES, step, true},
		{DF_STATUS_OTHER_SCREEN, DF_CMD_VIEW_OTHER_SCREEN, step, true},
	};
	bool leading = playback;
	const bool types = active && fits(&room, 3 * step);
	ui_show(view, DF_STATUS_ITEM_PHOTOS, types);
	ui_show(view, DF_STATUS_ITEM_VIDEOS, types);
	ui_show(view, DF_STATUS_ITEM_AUDIO, types);
	for (size_t i = 0; i < sizeof shortcuts / sizeof shortcuts[0]; ++i)
	{
		const bool left = shortcuts[i].leading;
		const df_command cmd = shortcuts[i].command;
		const bool show = active && df_command_visible(cmd) &&
		                  has_entry_command(left ? bars->bottom_leading : bars->bottom,
		                                    left ? bars->bottom_leading_count : bars->bottom_count, cmd) &&
		                  fits(&room, shortcuts[i].cost);
		ui_show(view, shortcuts[i].id, show);
		leading |= left && show;
	}
	if (active)
	{
		ui_show(view, DF_STATUS_LEADING, leading);
	}
	ui_show(view, DF_STATUS_ITEM_FILTER, active);
	ui_show(view, DF_STATUS_ITEM_SIZE,
	        active && has_entry_control(bars->bottom, bars->bottom_count, DF_BAR_CONTROL_ITEM_SIZE) &&
	            fits(&room, DF_STATUS_SIZE_WIDTH + DF_STATUS_TASK_GAP));
	const dd_string group = df_command_toolbar_text(DF_CMD_MENU_GROUP_TOOLBAR);
	const dd_string open = df_command_toolbar_text(DF_CMD_MENU_OPEN_STATUS);
	df_text_copy(dd_slice_of(status_state.open_text, sizeof status_state.open_text), open);
	df_text_copy(dd_slice_of(status_state.item_group_text, sizeof status_state.item_group_text), group);
	const int32_t extra = 2 * metrics->pad_x + metrics->icon + metrics->gap - icon;
	const int32_t menu = extra + metrics->gap + (3 * metrics->icon + 3) / 4;
	const bool counts = types && fits(&room, 3 * extra + label_width(df_cs(status_state.item_photos_text)) +
	                                             label_width(df_cs(status_state.item_videos_text)) +
	                                             label_width(df_cs(status_state.item_audio_text)));
	icon_only(&status_state.item_photos, !counts);
	icon_only(&status_state.item_videos, !counts);
	icon_only(&status_state.item_audio, !counts);
	ui_show(view, DF_STATUS_TOTALS,
	        active && has_entry_control(bars->bottom, bars->bottom_count, DF_BAR_CONTROL_ITEM_TOTALS) &&
	            fits(&room, label_width(df_cs(status_state.totals_text)) + DF_STATUS_TASK_GAP));
	icon_only(&status_state.item_group, !active || !fits(&room, menu + label_width(group)));
	icon_only(&status_state.open, !active || !fits(&room, menu + label_width(open)));
}

static int32_t explore_layout(const df_view_bars* bars, bool active, const ui_metrics* metrics)
{
	static const struct
	{
		uint32_t id;
		df_command command;
	} buttons[] = {
		{DF_STATUS_EXPLORE_PLACES, DF_CMD_EXPLORE_PLACES},
		{DF_STATUS_EXPLORE_CALENDAR, DF_CMD_EXPLORE_CALENDAR},
		{DF_STATUS_ZOOM_OUT, DF_CMD_VIEW_ZOOM_OUT},
		{DF_STATUS_ZOOM_IN, DF_CMD_VIEW_ZOOM_IN},
	};
	int32_t width = 0;
	for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; ++i)
	{
		const df_command cmd = buttons[i].command;
		const bool show = active && df_command_visible(cmd) &&
		                  has_entry_command(bars->bottom_leading, bars->bottom_leading_count, cmd);
		ui_show(&status_state.view, buttons[i].id, show);
		if (show)
		{
			width += metrics->control + (width == 0 ? 0 : DF_STATUS_TASK_GAP);
		}
	}
	return width;
}

static void status_layout(float width)
{
	const uint32_t previous_count = status_state.bottom_repeat.count;
	const df_view_bars* bars = &status_state.bars;
	const bool processing = status_state.progress_shown;
	const bool item_bar = !processing &&
	                      has_entry_control(bars->bottom, bars->bottom_count, DF_BAR_CONTROL_ITEM_FILTER);
	const bool face_filter = !processing && has_entry_control(bars->bottom_leading, bars->bottom_leading_count,
	                                                          DF_BAR_CONTROL_FACE_FILTER);
	bool face_size = !processing &&
	                 has_entry_control(bars->bottom_leading, bars->bottom_leading_count, DF_BAR_CONTROL_FACE_SIZE);
	const bool task = !processing && !item_bar && bars->bottom_count > 0;
	const ui_metrics metrics = task_button_metrics();
	const int32_t room = (width > 0 ? (int32_t)width : INT32_MAX) - 2 * (DF_STATUS_PAD + DF_STATUS_GAP);
	const int32_t explore = explore_layout(bars, !processing && !item_bar, &metrics);
	const int32_t task_width = room - explore - (face_filter ? DF_STATUS_FACE_FILTER_WIDTH : 0);
	bool preview = false;
	const bool more = task && layout_task_buttons(bars, task_width, &preview, &face_size) > 0;
	if (!task)
	{
		status_state.bottom_repeat.count = 0;
		df_commands_set_overflow_list((df_command_list){NULL, 0});
	}
	ui_view* view = &status_state.view;
	if (previous_count != status_state.bottom_repeat.count)
	{
		ui_update(view, DF_STATUS_BOTTOM_REPEAT);
	}
	items_layout(bars, item_bar, room, &metrics);
	if (!item_bar)
	{
		ui_show(view, DF_STATUS_LEADING, explore > 0 || face_filter || face_size);
	}
	ui_show(view, DF_STATUS_FACE_FILTER, face_filter);
	ui_show(view, DF_STATUS_FACE_SIZE, face_size);
	icon_only(&status_state.cancel,
	          processing && room < DF_STATUS_PROGRESS_WIDTH +
	                                   task_button_width(df_command_text(DF_CMD_VIEW_CANCEL), true, &metrics));
	ui_show(view, DF_STATUS_PROGRESS, processing);
	ui_show(view, DF_STATUS_ITEMS, item_bar);
	ui_show(view, DF_STATUS_TASK, preview || status_state.bottom_repeat.count > 0);
	ui_show(view, DF_STATUS_EDIT_PREVIEW, preview);
	ui_show(view, DF_STATUS_MORE, more);
	ui_show(view, DF_STATUS_CANCEL, processing);
}

void df_toolbar_layout_for_test(const df_view_bars* bars, bool processing, float width)
{
	title_state.brand_shown = bars->navigation;
	status_state.bars = *bars;
	status_state.progress_shown = processing;
	title_navigation(width);
	status_layout(width);
}

/* Writes what the active view says it is doing to the status bar's block. */
static void status_text_sync(df_view_state* s, const df_view_ops* ops)
{
	const df_view_progress prog = (ops != NULL && ops->progress != NULL) ? ops->progress(s) : (df_view_progress){0};
	const bool processing = prog.shown;
	status_state.progress_shown = processing;

	if (ops != NULL && ops->status != NULL)
	{
		const dd_string st = ops->status(s);
		if (processing && prog.total > 0)
		{
			char combined[DF_LINE_CAP];
			(void)snprintf(combined, sizeof combined, "%.*s%s%" PRId64 " / %" PRId64, (int)st.len, (const char*)st.p,
			               st.len > 0 ? "  " : "", prog.done, prog.total);
			df_text_copy(dd_slice_of((uint8_t*)status_state.status_text, sizeof status_state.status_text),
			             dd_string_cstr(combined));
		}
		else
		{
			df_text_copy(dd_slice_of((uint8_t*)status_state.status_text, sizeof status_state.status_text), st);
		}
	}
	else
	{
		status_state.status_text[0] = '\0';
	}

	status_state.progress.indeterminate = (prog.shown && prog.total <= 0) ? 1u : 0u;
	status_state.progress.value = (prog.total > 0) ? (double)prog.done / (double)prog.total : 0.0;
}

void df_toolbar_sync_status(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	const bool processing = status_state.progress_shown;
	status_text_sync(s, df_frame_view_ops(s->view_mode));
	if (ui_view_shown(&status_state.view))
	{
		if (processing != status_state.progress_shown)
		{
			status_layout(status_state.view.bounds.width);
		}
		ui_update(&status_state.view, 0);
	}
}

void df_toolbar_sync(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}

	const df_view_ops* ops = df_frame_view_ops(s->view_mode);
	df_view_bars bars_storage;
	memset(&bars_storage, 0, sizeof bars_storage);
	const df_view_bars* bars = (ops != NULL && ops->bars != NULL) ? ops->bars(s) : &bars_storage;
	if (bars == NULL)
	{
		bars = &bars_storage;
	}

	/* ---- Title bar ---- */
	const bool nav = bars->navigation;
	title_state.brand_shown = nav;
	if (!nav && ops != NULL && ops->title != NULL)
	{
		/* The native window title includes the brand; the bar already has its logo. */
		dd_string title = ops->title(s);
		const dd_string prefix = DD_STR("Diffractor: ");
		if (title.len >= prefix.len && memcmp(title.p, prefix.p, prefix.len) == 0)
		{
			title = dd_string_make(title.p + prefix.len, title.len - prefix.len);
		}
		df_text_copy(dd_slice_of((uint8_t*)title_state.view_title_text, sizeof title_state.view_title_text), title);
	}
	else
	{
		title_state.view_title_text[0] = '\0';
	}

	/* A refresh keeps the draft, but navigation replaces both the draft and Escape's destination. */
	char search_buf[DF_PATH_CAP];
	const dd_string search = df_search_text(&s->search, dd_slice_of(search_buf, sizeof search_buf));
	if (!title_state.address_focused || !dd_string_eq(search, df_cs(title_state.address_original)))
	{
		df_text_copy(dd_slice_of(title_state.address_text, sizeof title_state.address_text), search);
		if (title_state.address_focused)
		{
			df_text_copy(dd_slice_of(title_state.address_original, sizeof title_state.address_original), search);
		}
	}

	title_state.top_repeat.count = nav ? 0u
	                                   : fill_repeat_buttons(title_state.top_items, bars->top, bars->top_count, true,
	                                                         DF_CMD_NONE);

	if (ui_view_shown(&title_state.view))
	{
		title_navigation(title_state.view.bounds.width);
		ui_update(&title_state.view, 0);
	}

	/* ---- Status bar ---- */
	status_text_sync(s, ops);
	status_state.bars = *bars;

	(void)df_format_items_totals(&s->summary_shown, df_index_state_is_init_complete(s->item_index),
	                             dd_slice_of((uint8_t*)status_state.totals_text, sizeof status_state.totals_text));
	df_text_copy(dd_slice_of(status_state.item_photos_text, sizeof status_state.item_photos_text),
	             df_command_toolbar_text(DF_CMD_FILTER_PHOTOS));
	df_text_copy(dd_slice_of(status_state.item_videos_text, sizeof status_state.item_videos_text),
	             df_command_toolbar_text(DF_CMD_FILTER_VIDEOS));
	df_text_copy(dd_slice_of(status_state.item_audio_text, sizeof status_state.item_audio_text),
	             df_command_toolbar_text(DF_CMD_FILTER_AUDIO));
	if (!status_state.item_size_dragging)
	{
		status_state.item_size.value = (double)df_settings_item_scale_slider_position(df_setting());
	}
	if (!status_state.face_size_dragging)
	{
		status_state.face_size.value = (double)df_setting()->faces.tile_size;
	}

	if (status_state.focused_filter != 1)
	{
		const dd_string ft = df_filter_text(&s->filter);
		df_text_copy(dd_slice_of((uint8_t*)status_state.item_filter_text, sizeof status_state.item_filter_text), ft);
	}
	if (s->view_mode == DF_VIEW_TYPE_FACES && status_state.focused_filter != 2)
	{
		df_text_copy(dd_slice_of(status_state.face_filter_text, sizeof status_state.face_filter_text),
		             df_view_faces_filter_text());
	}

	if (ui_view_shown(&status_state.view))
	{
		status_layout(status_state.view.bounds.width);
		ui_update(&status_state.view, 0);
	}
}

void df_toolbar_focus_search(void)
{
	if (ui_view_shown(&title_state.view) && ui_focus(&title_state.view, DF_TITLE_ADDRESS))
	{
		/* What is typed next replaces the address, rather than following it. */
		(void)ui_command_run(title_state.view.window, UI_CMD_SELECT_ALL, 0, UI_VIA_KEY);
	}
}

void df_toolbar_list_completions(void)
{
	title_state.completions_waiting = !df_edit_list_completions(&title_state.view, DF_TITLE_ADDRESS);
	if (title_state.completions_waiting)
	{
		ui_view* client = ui_window_view(title_state.view.window, DF_SLOT_CLIENT);
		if (client != NULL)
		{
			/* Refused, the list waits for the next answer. */
			(void)pf_post(client, DF_POST_TOKEN_LIST_COMPLETIONS, client->generation, df_bytes_empty());
		}
	}
}

void df_toolbar_list_waiting_completions(void)
{
	if (title_state.completions_waiting)
	{
		title_state.completions_waiting = false;
		(void)df_edit_list_completions(&title_state.view, DF_TITLE_ADDRESS);
	}
}

void df_toolbar_focus_filter(void)
{
	if (!ui_view_shown(&status_state.view))
	{
		return;
	}
	const df_view_state* s = df_view_state_instance();
	if (s->view_mode == DF_VIEW_TYPE_FACES)
	{
		ui_focus(&status_state.view, DF_STATUS_FACE_FILTER);
	}
	else if (s->view_mode == DF_VIEW_TYPE_ITEMS)
	{
		ui_focus(&status_state.view, DF_STATUS_ITEM_FILTER);
	}
}

dd_string df_toolbar_address_text(void)
{
	return df_text_of(dd_view_of((const uint8_t*)title_state.address_text, sizeof title_state.address_text));
}

void df_toolbar_set_address_text(dd_string text)
{
	df_text_copy(dd_slice_of((uint8_t*)title_state.address_text, sizeof title_state.address_text), text);
	if (ui_view_shown(&title_state.view))
	{
		ui_update(&title_state.view, DF_TITLE_ADDRESS);
	}
}

static void step_brand(ui_view* view)
{
	pf_window_info info;
	if (!title_state.brand_shown || pf_window_get(DF_WINDOW_MAIN, &info) != DD_OK || info.occluded)
	{
		return;
	}
	const bool animate = info.gpu && df_render_animations_enabled();
	const bool busy = df_jobs_running_read() != 0;
	const bool plasma = (animate || busy || title_state.logo.hover ||
	                     df_app_logo_plasma_is_active(&title_state.logo)) &&
	                    df_app_logo_step_plasma(&title_state.logo, (double)df_now_ms() / 1000.0, busy, animate);
	if (df_app_logo_step_background(&title_state.logo) || plasma)
	{
		ui_update(view, DF_TITLE_BRAND_ICON);
	}
}

uint32_t df_toolbar_title_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	df_view_state* s = df_view_state_instance();

	switch (e->type)
	{
	case UI_Q_TOOLTIP:
		if (e->id == DF_TITLE_FAVORITE && s)
		{
			char path[DF_PATH_CAP], tip[DF_PATH_CAP];
			const dd_string search = df_search_text(&s->search, dd_slice_of(path, sizeof path));
			(void)ui_reply_text(reply, df_format1(df_tt(s->search_is_favorite ? DF_T_FAVORITE_REMOVE_FMT
			                                                                  : DF_T_FAVORITE_ADD_FMT),
			                                      search, dd_slice_of(tip, sizeof tip)));
			(void)ui_reply_detail(reply, df_tt(DF_T_FAVORITE_INFO));
			return UI_ANSWERED;
		}
		break;
	case UI_EV_OPENED:
		df_app_logo_init(&title_state.logo, true, true, 1.0);
		df_app_logo_set_text(&title_state.logo, (dd_string){0});
		title_state.brand_icon.wants = UI_CANVAS_HOVER | UI_CANVAS_POINTER;
		(void)ui_view_timer(view, DF_TITLE_TIMER_BRAND, DF_TITLE_BRAND_INTERVAL_MS);
		break;

	case UI_EV_CLOSED:
		df_info_bubble_close();
		df_app_logo_free_graphics_resources(&title_state.logo);
		break;

	case UI_EV_RESIZED:
		title_navigation(e->in.size.width);
		ui_update(view, 0);
		return UI_DONE;

	case UI_EV_PAINT:
		if (e->id == DF_TITLE_BRAND_ICON)
		{
			df_app_logo_paint(&title_state.logo, &e->in.paint, title_state.brand_icon.control.bounds, (draw_color){0},
			                  1.0f);
			return UI_DONE;
		}
		break;

	case UI_EV_POINTER:
		if (e->id == DF_TITLE_BRAND_ICON &&
		    (e->in.input.kind == UI_IN_POINTER_MOVE || e->in.input.kind == UI_IN_POINTER_LEAVE))
		{
			if (df_app_logo_hover(&title_state.logo, e->in.input.kind == UI_IN_POINTER_MOVE))
			{
				title_state.brand_pressed = false;
				df_info_bubble_hover(view, DF_TITLE_BRAND_ICON, title_state.logo.hover);
				step_brand(view);
			}
			return UI_DONE;
		}
		if (e->id == DF_TITLE_BRAND_ICON && e->in.input.button == UI_POINTER_LEFT)
		{
			const bool clicked = e->in.input.kind == UI_IN_POINTER_UP && title_state.brand_pressed;
			title_state.brand_pressed = e->in.input.kind == UI_IN_POINTER_DOWN;
			df_info_bubble_close();
			if (clicked)
			{
				df_frame_invoke(DF_CMD_VIEW_HELP);
			}
			return UI_DONE;
		}
		break;

	case UI_EV_TIMER:
		if (e->id == DF_TITLE_TIMER_BRAND)
		{
			step_brand(view);
			df_info_bubble_tick(df_now_ms());
			return UI_DONE;
		}
		break;

	case UI_EV_PRESS:
		if (e->id == DF_TITLE_TOP_BUTTON && (size_t)e->item < title_state.top_repeat.count)
		{
			const df_command cmd = (df_command)title_state.top_items[e->item].command;
			df_frame_invoke(cmd);
			return UI_DONE;
		}
		break;

	case UI_EV_FOCUS:
		if (e->id == DF_TITLE_ADDRESS)
		{
			if (e->in.value != 0)
			{
				title_state.address_focused = true;
				df_text_copy(dd_slice_of((uint8_t*)title_state.address_original, sizeof title_state.address_original),
				             df_toolbar_address_text());
				if (s != NULL)
				{
					/* The address in the box is a place, not a question: what is offered first is where to go. */
					df_search_auto_complete_init(s);
					df_search_auto_complete_request(s, (dd_string){0});
				}
			}
			else
			{
				title_state.address_focused = false;
				df_search_auto_complete_clear();
			}
			return UI_DONE;
		}
		break;

	case UI_EV_CHANGE:
		if (e->id == DF_TITLE_ADDRESS)
		{
			/* A completion chosen changes the text too, and is opened or completed on by what follows. */
			df_search_auto_complete_request(s, e->in.text);
			return UI_DONE;
		}
		break;

	case UI_Q_COMPLETIONS:
		if (e->id == DF_TITLE_ADDRESS)
		{
			return df_search_auto_complete_answer(reply);
		}
		break;

	case UI_EV_COMMIT:
		if (e->id == DF_TITLE_ADDRESS)
		{
			char chosen[DF_PATH_CAP];
			const dd_string text = df_search_auto_complete_chosen(e->item, e->in.text,
			                                                      dd_slice_of(chosen, sizeof chosen));
			title_state.address_focused = false;
			df_search_auto_complete_clear();
			df_view_state_open_text(s, text);
			df_frame_focus_view();
			return UI_DONE;
		}
		break;

	case UI_EV_CANCEL:
		if (e->id == DF_TITLE_ADDRESS)
		{
			title_state.address_focused = false;
			df_search_auto_complete_clear();
			df_toolbar_set_address_text(dd_string_cstr(title_state.address_original));
			df_frame_focus_view();
			return UI_DONE;
		}
		break;

	case UI_Q_MENU:
		if (df_commands_query_menu((uint32_t)e->in.value, e->item, reply))
		{
			return UI_ANSWERED;
		}
		break;

	case UI_Q_WHY:
		if (df_commands_query_why((df_command)e->id, reply))
		{
			return UI_ANSWERED;
		}
		break;

	default: break;
	}

	return df_frame_common_event(view, e, reply);
}

uint32_t df_toolbar_status_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	df_view_state* s = df_view_state_instance();

	switch (e->type)
	{
	case UI_EV_RESIZED:
		status_layout(e->in.size.width);
		ui_update(view, 0);
		return UI_DONE;

	case UI_EV_PRESS:
		if (e->id == DF_STATUS_BOTTOM_BUTTON && (size_t)e->item < status_state.bottom_repeat.count)
		{
			const df_command cmd = (df_command)status_state.bottom_items[e->item].command;
			df_frame_invoke(cmd);
			return UI_DONE;
		}
		break;

	case UI_EV_FOCUS:
		if (e->id == DF_STATUS_ITEM_FILTER || e->id == DF_STATUS_FACE_FILTER)
		{
			if (e->in.value != 0)
			{
				status_state.focused_filter = e->id == DF_STATUS_FACE_FILTER ? 2u : 1u;
				const char* src = e->id == DF_STATUS_FACE_FILTER ? status_state.face_filter_text
				                                                 : status_state.item_filter_text;
				df_text_copy(dd_slice_of((uint8_t*)status_state.filter_original, sizeof status_state.filter_original),
				             dd_string_cstr(src));
			}
			else
			{
				status_state.focused_filter = 0;
			}
			return UI_DONE;
		}
		break;

	case UI_EV_CHANGE:
		if (e->id == DF_STATUS_ITEM_FILTER)
		{
			df_filter_wildcard(&s->filter, e->in.text);
			df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
			return UI_DONE;
		}
		if (e->id == DF_STATUS_ITEM_SIZE)
		{
			status_state.item_size_dragging = true;
			df_settings_set_item_scale_position(df_setting(), (int32_t)e->in.number);
			df_view_items_sync_thumbnail_size();
			return UI_DONE;
		}
		if (e->id == DF_STATUS_FACE_FILTER)
		{
			df_view_faces_filter_people(s, e->in.text);
			return UI_DONE;
		}
		if (e->id == DF_STATUS_FACE_SIZE)
		{
			status_state.face_size_dragging = true;
			df_view_faces_set_tile_size(s, (int32_t)e->in.number);
			return UI_DONE;
		}
		break;

	case UI_EV_COMMIT:
		if (e->id == DF_STATUS_ITEM_FILTER || e->id == DF_STATUS_FACE_FILTER)
		{
			status_state.focused_filter = 0;
			df_frame_focus_view();
			return UI_DONE;
		}
		if (e->id == DF_STATUS_ITEM_SIZE)
		{
			status_state.item_size_dragging = false;
			df_settings_set_item_scale_position(df_setting(), (int32_t)e->in.number);
			df_view_items_sync_thumbnail_size();
			df_frame_focus_view();
			return UI_DONE;
		}
		if (e->id == DF_STATUS_FACE_SIZE)
		{
			status_state.face_size_dragging = false;
			df_view_faces_set_tile_size(s, (int32_t)e->in.number);
			df_frame_focus_view();
			return UI_DONE;
		}
		break;

	case UI_EV_CANCEL:
		if (e->id == DF_STATUS_ITEM_FILTER)
		{
			status_state.focused_filter = 0;
			const dd_string orig = dd_string_cstr(status_state.filter_original);
			df_text_copy(dd_slice_of((uint8_t*)status_state.item_filter_text, sizeof status_state.item_filter_text),
			             orig);
			df_filter_wildcard(&s->filter, orig);
			ui_update(&status_state.view, DF_STATUS_ITEM_FILTER);
			df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
			df_frame_focus_view();
			return UI_DONE;
		}
		if (e->id == DF_STATUS_FACE_FILTER)
		{
			status_state.focused_filter = 0;
			const dd_string orig = dd_string_cstr(status_state.filter_original);
			df_text_copy(dd_slice_of((uint8_t*)status_state.face_filter_text, sizeof status_state.face_filter_text),
			             orig);
			df_view_faces_filter_people(s, orig);
			ui_update(&status_state.view, DF_STATUS_FACE_FILTER);
			df_frame_focus_view();
			return UI_DONE;
		}
		break;

	case UI_Q_TOOLTIP:
		if (e->id == DF_STATUS_OTHER_SCREEN && df_frame_other_screen_shown())
		{
			(void)ui_reply_text(reply, df_tt(DF_T_OTHER_SCREEN_SHOWN));
			(void)ui_reply_detail(reply, df_tt(DF_T_TOOLTIP_OTHER_SCREEN));
			return UI_ANSWERED;
		}
		if (e->id == DF_STATUS_ITEM_SIZE)
		{
			(void)ui_reply_text(reply, df_tt(DF_T_TOOLTIP_THUMBNAIL_SIZE));
			return UI_ANSWERED;
		}
		if (e->id == DF_STATUS_TOTALS)
		{
			(void)ui_reply_text(reply, dd_string_cstr(status_state.totals_text));
			if (s && s->search.selector_count == 1 && df_search_is_showing_folder(&s->search))
				(void)ui_reply_detail(reply,
				                      df_tt(s->search_is_in_collection ? DF_T_COLLECTION_IN : DF_T_COLLECTION_NOT_IN));
			return UI_ANSWERED;
		}
		if (e->id == DF_STATUS_TEXT)
		{
			(void)ui_reply_text(reply, dd_string_cstr(status_state.status_text));
			return UI_ANSWERED;
		}
		break;

	case UI_Q_MENU:
		if (df_commands_query_menu((uint32_t)e->in.value, e->item, reply))
		{
			return UI_ANSWERED;
		}
		break;

	case UI_Q_WHY:
		if (df_commands_query_why((df_command)e->id, reply))
		{
			return UI_ANSWERED;
		}
		break;

	default: break;
	}

	return df_frame_common_event(view, e, reply);
}

df_command df_toolbar_running_task_cancel_command_for_test(void)
{
	for (size_t i = 0; i < sizeof status_def / sizeof status_def[0]; ++i)
	{
		if (status_def[i].id == DF_STATUS_CANCEL)
		{
			return (df_command)status_def[i].command;
		}
	}
	return DF_CMD_NONE;
}

uint32_t df_toolbar_layout_bottom_for_width(const df_view_bars* bars, int32_t width, uint32_t* out_cmds, size_t out_cap)
{
	bool preview = false;
	bool slider = false;
	const uint32_t drop = layout_task_buttons(bars, width, &preview, &slider);
	uint32_t shown = 0;
	if (drop > 0 && shown < out_cap)
	{
		out_cmds[shown++] = (uint32_t)DF_CMD_MENU_BAR_MORE;
	}
	if (preview && shown < out_cap)
	{
		out_cmds[shown++] = DF_CMD_EDIT_ITEM_PREVIEW;
	}
	for (uint32_t i = 0; i < status_state.bottom_repeat.count && shown < out_cap; ++i)
	{
		out_cmds[shown++] = status_state.bottom_items[i].command;
	}
	return shown;
}
