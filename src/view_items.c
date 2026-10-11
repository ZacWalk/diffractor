// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Items grid/list view. Displays thumbnails in grid or detail layout, handles selection,
// keyboard navigation, rename in place, drag/drop, context menus, minimap, and scroll tooltips.
// Also builds the selection detail pane, including the verbose metadata block tree, and the stack of
// panels a selection is presented as, which fullscreen shares; and the line above the results that
// says how a search was answered, or that the collection is being read the first time.

#include "view_items.h"
#include "view_media.h"
#include "ui_document.h"

#include "app.h"
#include "app_colors.h"
#include "app_command_ids.h"
#include "app_command_line.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "av_player.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "ui_elements.h"
#include "ui_dialog.h"
#include "ui_controls.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/theme.h"
#include "model_db.h"
#include "model_display.h"
#include "model_index.h"
#include "model_items.h"
#include "model_location.h"
#include "model_property.h"
#include "model_search.h"
#include "platform_media_shell.h"
#include "ui_document.h"
#include "ui_media_monitor.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Control IDs --------------------------------------------------------------------------------------------- */

enum
{
	DF_DESC_FIELDS = 6,
	DF_COMPARE_GAP = 16
};

enum
{
	ID_ROOT_SWITCH = 1,
	ID_ITEMS_SPLIT,
	ID_MEDIA_SCROLL,
	ID_MEDIA_COLUMN,
	ID_MEDIA_SWITCH,
	ID_MEDIA_NONE,
	ID_MEDIA_VIEWER,
	ID_MEDIA_VIDEO,
	ID_MEDIA_COLLAGE,
	ID_MEDIA_MONITOR,
	ID_VIDEO_TRANSPORT,
	ID_VIDEO_PLAY_PAUSE,
	ID_VIDEO_OPTIONS,
	ID_VIDEO_ELAPSED,
	ID_VIDEO_SCRUBBER,
	ID_SELECTION_FORM_TITLE,
	ID_SELECTION_PROPS,
	ID_COMPARISON_TABLE,
	ID_COMPARE_ACTIONS,
	ID_COMPARE_PIN_A,
	ID_COMPARE_PIN_B,
	ID_COMPARE_DELETE_A,
	ID_COMPARE_DELETE_B,
	ID_COMPARE_UNSELECT_A,
	ID_COMPARE_UNSELECT_B,
	ID_COMPARE_EQUALITY,
	ID_DESC_SECTION,
	ID_DESC_TITLE,
	ID_DESC_URLS,
	ID_DESC_COPY,
	ID_DESC_EDIT,
	ID_VERBOSE_SECTION,
	ID_VERBOSE_PANEL,
	ID_VERBOSE_COPY,
	ID_VERBOSE_TREE,
	ID_VERBOSE_TOGGLE,
	ID_ITEMS_PANE,
	ID_READING_LINE,
	ID_NOTICE_ROW,
	ID_NOTICE_TEXT,
	ID_NOTICE_ACTION,
	ID_RELATED_ROW,
	ID_RELATED_TEXT,
	ID_RELATED_PRESENCE,
	ID_PLACES_ROW,
	ID_PLACES_CHIPS,
	ID_PLACES_CHIP_BTN,
	ID_PLACES_HEADER,
	ID_ITEMS_TILES,
	ID_FOOTER_COL,
	ID_FOOTER_SEP,
	ID_EMPTY_DETAIL,
	ID_FOOTER_COPIES_ROW,
	ID_FOOTER_COPIES_TEXT,
	ID_FOOTER_COPIES_LINK,
	ID_EMPTY_ACTIONS,
	ID_EMPTY_ACTION_BTN,
	ID_ZOOM_VIEWER,
	ID_SELECTION_ACTIONS,
	ID_SELECTION_ACTION,
	ID_SELECTION_VIEWING,
	ID_SELECTION_VIEW_ACTION,
	ID_SELECTION_GRADING,
	ID_SELECTION_GRADE_ACTION,
	ID_SELECTION_RULE,
	ID_DESC_ROW,
	ID_DESC_TOGGLE = ID_DESC_ROW + DF_DESC_FIELDS,
	ID_DESC_BODY = ID_DESC_TOGGLE + DF_DESC_FIELDS,
	ID_SELECTION_PANEL = ID_DESC_BODY + DF_DESC_FIELDS,
	ID_MEDIA_C64_FRAME,
	ID_MEDIA_C64_CONTROLS,
	ID_SELECTION_FOLDER,
	ID_READING_NOTICE,
	ID_READING_NOTICE_BACKGROUND,
	ID_EMPTY_STATE,
	ID_EMPTY_ICON,
	ID_VIDEO_DURATION,
	ID_MEDIA_C64_PANEL,
	ID_VIDEO_PAIR_SPACE,
	ID_SELECTION_FOLDER_ROW,
	ID_EMPTY_HEADING,
	ID_FILTER_ROW,
	ID_FILTER_COUNT,
	ID_CLEAR_FILTERS,
	ID_TRACKER_SAMPLES_PANEL,
	ID_TRACKER_SAMPLES,
	ID_TRACKER_INSTRUMENTS_PANEL,
	ID_TRACKER_INSTRUMENTS
};

enum
{
	DF_TIMER_FIRST_READ = 1,
	DF_TIMER_THUMBNAIL_RETRY = 2,
	DF_TIMER_PLAYBACK_TICK = 3,
	DF_MAX_PLACES_CHIPS = 16,
	DF_MAX_EMPTY_ACTIONS = 8,
	DF_MAX_SELECTION_ACTIONS = 16,
	DF_MAX_GRADING_ACTIONS = 6,
	DF_DESC_OPEN_LINK = 0x10000,
	DF_TOGGLE_DETAIL_COLUMN,
	DF_RESET_DETAIL_COLUMNS,
	DF_TITLE_OPEN_LINK,
	DF_TITLE_COPY_LINK,
	DF_TITLE_COPY,
	DF_COLLAGE_PADDING = 8,   /* dips around the collage: the C++ panel's content padding */
	DF_COLLAGE_MIN_CELLS = 6, /* the cells a collage offers however small its area */
	DF_THUMB_CACHE_SLOTS = 512,
	DF_THUMB_CACHE_BUDGET = 64 * 1024 * 1024
};

/* ---- Repeat element structs ---------------------------------------------------------------------------------- */

typedef struct df_chip_item
{
	ui_button_state btn;
	char text[128];
	df_search search;
} df_chip_item;

typedef enum df_empty_action_kind
{
	DF_EMPTY_ADD_FOLDERS,
	DF_EMPTY_SEARCH,
	DF_EMPTY_CLEAR_FILTERS
} df_empty_action_kind;

typedef struct df_empty_action_item
{
	ui_button_state btn;
	char text[128];
	df_empty_action_kind kind;
	df_search search;
} df_empty_action_item;

typedef struct df_selection_action
{
	ui_button_state button;
	char text[DF_NAME_CAP];
	df_command command;
} df_selection_action;

/* ---- Thumbnail texture cache --------------------------------------------------------------------------------- */

/* A texture made from an item's tile surface. The tiles' entries are keyed by the surface's version and whether it was
   turned upright, so a texture is never drawn for another surface or another setting; the hover frame's by the
   item's modified time. */
typedef struct df_thumb_cache_entry
{
	uint64_t key;
	int64_t timestamp;
	uint64_t version;
	bool rotated;
	draw_texture_ref tex;
	ld_size size;
	size_t bytes;
	uint64_t last_used;
	bool occupied;
} df_thumb_cache_entry;

typedef struct df_notice_task
{
	struct df_index_state* index; /* captured on the UI thread: the worker never reads the view's model */
	uint64_t request_id;
	uint64_t view_generation;
	df_search search;
	bool listed_nothing;
	bool reading;
	char language[32];
	uint32_t cancel_gen;
} df_notice_task;

typedef struct df_notice_result
{
	uint64_t request_id;
	uint64_t view_generation;
	df_search_notice_facts facts;
} df_notice_result;

/* ---- Selection property record for UI_PROPERTIES ------------------------------------------------------------- */

typedef struct df_selection_prop_record
{
	uint64_t key;
	dd_string label;
	dd_string value;
	uint32_t icon;
	uint32_t command;
	uint32_t group;
	uint8_t ui_state;
	uint8_t important;
	uint8_t has_link;
	uint8_t interactive;
	df_search link;
} df_selection_prop_record;

typedef struct df_verbose_row
{
	uint64_t key;
	dd_string title;
	dd_string text;
	dd_view_u8 bytes;
	uint32_t hex_lines;
	ld_size picture_size;
	draw_texture_ref texture;
	const df_image* image;
	uint32_t depth;
	uint8_t ui_state;
} df_verbose_row;

typedef struct df_description_row
{
	ui_box_state row;
	ui_button_state toggle;
	ui_label_state body;
	uint8_t summary[384];
	dd_string field_id;
} df_description_row;

enum
{
	DF_GALLERY_DETAIL_COLUMNS = DF_DETAIL_COLUMN_COUNT - 2, /* icon shares Name; Info has no heading */
	DF_GALLERY_NAME_MIN_WIDTH = 220 /* dips: the columns after it give way first, so the names stay readable */
};

typedef struct df_gallery_detail_band
{
	ui_tiles_details spec;
	ui_tiles_detail_column columns[DF_GALLERY_DETAIL_COLUMNS];
	uint32_t available;
	uint32_t types;  /* 1 << df_detail_type of each item */
	uint32_t forced; /* the date the groups are made by, shown whatever the user chose */
} df_gallery_detail_band;

/* ---- View block & module state ------------------------------------------------------------------------------- */

typedef struct df_items_view_block
{
	ui_view view;
	ui_switch_state root_switch;
	ui_split_state items_split;
	ui_scroll_state media_scroll;
	ui_switch_state media_switch;
	ui_spacer_state video_pair_space;
	ui_viewer_state media_viewer;
	ui_picture_state media_video;
	ui_canvas_state media_collage;
	ui_canvas_state media_monitor;
	ui_box_state samples_panel;
	ui_label_state samples_title;
	ui_table_state samples_table;
	ui_box_state instruments_panel;
	ui_label_state instruments_title;
	ui_table_state instruments_table;
	ui_box_state media_c64_panel;
	ui_picture_state media_c64_frame;
	ui_canvas_state media_c64_controls;

	ui_box_state selection_panel;
	ui_box_state video_transport;
	ui_button_state video_play_pause;
	ui_button_state video_options;
	ui_label_state video_elapsed;
	ui_label_state video_duration;
	df_media_clocks clocks;
	ui_slider_state video_scrubber;

	ui_label_state selection_form_title;
	char selection_form_title_buf[128];
	ui_properties_state selection_props;
	ui_box_state selection_folder_row;
	ui_icon_state selection_folder_icon;
	ui_label_state selection_folder;
	char selection_folder_buf[DF_PATH_CAP];
	ui_table_state comparison_table;
	ui_repeat_state selection_viewing;
	df_selection_action selection_view_items[DF_MAX_SELECTION_ACTIONS];
	ui_repeat_state selection_grading;
	df_selection_action selection_grade_items[DF_MAX_GRADING_ACTIONS];
	ui_repeat_state selection_actions;
	df_selection_action selection_action_items[DF_MAX_SELECTION_ACTIONS];
	ui_control selection_rule;

	ui_box_state compare_actions;
	ui_button_state compare_pin_a;
	ui_button_state compare_pin_b;
	ui_button_state compare_delete_a;
	ui_button_state compare_delete_b;
	ui_button_state compare_unselect_a;
	ui_button_state compare_unselect_b;
	char compare_action_text[4][DF_NAME_CAP];
	ui_label_state compare_equality;
	char compare_equality_buf[128];

	ui_box_state desc_section;
	ui_label_state desc_title;
	char desc_title_buf[128];
	ui_button_state desc_urls;
	ui_button_state desc_copy;
	ui_button_state desc_edit;
	df_description_row desc_rows[DF_DESC_FIELDS];
	df_array desc_text;
	df_array desc_pending;
	df_array desc_links;
	uint64_t desc_item;
	uint32_t desc_generation;

	df_preview preview;

	ui_box_state verbose_section;
	ui_box_state verbose_panel;
	ui_label_state verbose_title;
	ui_button_state verbose_copy;
	ui_list_state verbose_tree;
	ui_button_state verbose_toggle;
	char verbose_toggle_buf[128];

	ui_box_state reading_notice;
	ui_canvas_state reading_notice_background;
	ui_label_state reading_line;
	char reading_line_buf[DF_LINE_CAP];
	ui_box_state filter_row;
	ui_label_state filter_count;
	char filter_count_buf[128];
	ui_button_state clear_filters;
	ui_box_state notice_row;
	ui_label_state notice_text;
	char notice_text_buf[DF_LINE_CAP];
	ui_button_state notice_action;
	char notice_action_buf[DF_LINE_CAP];

	ui_box_state related_row;
	ui_label_state related_text;
	char related_text_buf[DF_LINE_CAP];
	ui_label_state related_presence;
	char related_presence_buf[128];

	ui_box_state places_row;
	ui_repeat_state places_chips;
	df_chip_item places_chip_items[DF_MAX_PLACES_CHIPS];
	ui_button_state places_header;
	char places_header_buf[128];

	ui_tiles_state tiles;
	char rename_buf[DF_NAME_CAP];
	uint8_t rename_undo[512];

	ui_box_state footer_col;
	ui_separator_state footer_sep;
	ui_box_state empty_state;
	ui_canvas_state empty_icon;
	ui_label_state empty_heading;
	char empty_heading_buf[128];
	ui_label_state empty_detail;
	char empty_detail_buf[DF_LINE_CAP];
	ui_box_state footer_copies_row;
	ui_label_state footer_copies_text;
	char footer_copies_text_buf[DF_LINE_CAP];
	ui_button_state footer_copies_link;
	ui_repeat_state empty_actions;
	df_empty_action_item empty_action_items[DF_MAX_EMPTY_ACTIONS];

	ui_viewer_state zoom_viewer;
} df_items_view_block;

typedef struct df_items_view_state
{
	df_items_view_block block;
	df_view_state* model;
	const df_view_state* bound_model; /* whose listing ID_ITEMS_TILES is bound over, or NULL */
	bool shown;                       /* between UI_EV_OPENED and UI_EV_CLOSED: the block's bounds are laid out */

	df_array sections;          /* ui_section */
	df_array detail_bands;      /* df_gallery_detail_band, borrowed by the bound sections */
	df_array gallery_templates; /* ui_template, tiles followed by the visible column sets */
	df_array detail_rows;       /* ui_def, borrowed by the templates */
	uint32_t detail_menu_columns;
	uint32_t detail_menu_types;
	uint32_t detail_menu_forced;
	uint32_t detail_menu_generation;
	uint32_t title_link;
	uint64_t staged_item;          /* A nonzero tile key for the coalesced paint pass. */
	uint64_t minimap_pending_item; /* Only the current tooltip's requested thumbnail. */
	bool minimap_picture_ready;
	df_array sel_props;    /* df_selection_prop_record */
	df_array compare_rows; /* df_selection_row */
	df_array verbose_rows; /* df_verbose_row */
	dd_arena verbose_titles;
	uint64_t verbose_key;
	const df_display_state* verbose_display;
	const void* verbose_blocks;
	const void* verbose_streams;
	size_t verbose_block_count;
	size_t verbose_stream_count;
	df_array visible_keys;    /* uint64_t: the items marked VISIBLE, in the order their thumbnails are wanted */
	df_array visible_scratch; /* uint64_t: the window's positions in listing.order while it is built */
	const df_view_state* window_model; /* whose listing the range, the window and its marks are in, or NULL */
	uint32_t range_first;              /* the positions of listing.order the tiles show, collapsed sections included */
	uint32_t range_count;
	uint32_t range_shown; /* how many of those positions show */
	size_t trim_first;    /* the window the last trim kept, and the listing it kept it in */
	size_t trim_count;
	uint64_t trim_generation;
	bool trim_due; /* the tiles have moved half a page from that window, or show another listing */

	df_thumb_cache_entry thumb_cache[DF_THUMB_CACHE_SLOTS];
	size_t thumb_cache_bytes;
	uint64_t thumb_cache_clock;
	df_hash thumb_cache_map; /* item key -> slot index + 1 */
	bool thumb_cache_map_init;
	draw_textures* thumb_cache_textures; /* the table the cache's textures are in; a ref means nothing in another */

	df_search notice_asked_search;
	df_search_notice notice_scratch;
	char drop_destination[DF_PATH_CAP];
	bool notice_asked_nothing;
	bool notice_asked_reading;
	bool has_notice_asked;
	bool has_notice_facts;
	df_search_notice_facts notice_facts;
	uint64_t notice_request;
	df_cancel notice_cancel;
	df_search notice_action_search;
	df_search footer_copies_search;

	bool breakdown_expanded;
	bool reading_line_active;
	bool reading_collection;
	bool reading_in_centre;
	uint32_t empty_glyph;
	double search_due;
	bool search_visible;
	double next_first_read_check;
	double next_thumbnail_retry;
	int32_t scroll_direction;
	uint32_t sel_props_generation;
	uint64_t selection_folder_key;
	uint32_t active_monitor_kind; /* df_media_presentation_kind */
	ld_pointf compare_pointer;    /* in the window's dips, including when the preview pane gives way */
	df_media_monitor_state monitor;
	df_tracker_bank_state bank;
	const df_tracker_tune_details* bank_details; /* Owns the names borrowed by both tables. */
	df_c64_picture_state c64_picture;
	float wheel;          /* notches turned over the picture towards the next item, less those taken */
	df_zoom_nav zoom_nav; /* over the zoom viewer */
} df_items_view_state;

/* ---- View definition ----------------------------------------------------------------------------------------- */

#define DESCRIPTION_ROW(n)                                                                                             \
	{.kind = UI_COLUMN,                                                                                                \
	 .children = 2,                                                                                                    \
	 .id = ID_DESC_ROW + (n),                                                                                          \
	 .gap = DF_GAP_NOTE,                                                                                               \
	 .flags = UI_HIDDEN,                                                                                               \
	 .state = (uint32_t)offsetof(df_items_view_block, desc_rows[n].row)},                                              \
		{.kind = UI_ROW, .children = 1},                                                                               \
		{.kind = UI_BUTTON,                                                                                            \
	     .id = ID_DESC_TOGGLE + (n),                                                                                   \
	     .style = UI_BUTTON_FLAT,                                                                                      \
	     .flags = UI_HIDDEN,                                                                                           \
	     .state = (uint32_t)offsetof(df_items_view_block, desc_rows[n].toggle),                                        \
	     .buffer = (uint32_t)offsetof(df_items_view_block, desc_rows[n].summary),                                      \
	     .capacity = sizeof(((df_description_row*)0)->summary)},                                                       \
	{                                                                                                                  \
		.kind = UI_LABEL, .id = ID_DESC_BODY + (n), .flags = UI_WRAP | UI_SELECTABLE | UI_FOCUSABLE | UI_HIDDEN,       \
		.state = (uint32_t)offsetof(df_items_view_block, desc_rows[n].body)                                            \
	}

static const ui_def items_def[] =
	{{.kind = UI_SWITCH,
      .children = 2,
      .id = ID_ROOT_SWITCH,
      .flags = UI_POINTER,
      .state = offsetof(df_items_view_block, root_switch)},

     /* Child 0: Normal split view (media pane | items pane) */
     {.kind = UI_SPLIT,
      .children = 2,
      .id = ID_ITEMS_SPLIT,
      .style = UI_SPLIT_ROW,
      .flags = UI_SPLIT_RATIO,
      .state = offsetof(df_items_view_block, items_split)},

     /* Left pane: scrollable media & selection column */
     {.kind = UI_SCROLL,
      .children = 1,
      .id = ID_MEDIA_SCROLL,
      .style = UI_SCROLL_VERTICAL,
      .flags = UI_SCROLL_SPLIT_RAIL,
      .state = offsetof(df_items_view_block, media_scroll)},
     {.kind = UI_COLUMN, .children = 8, .pad = 8, .gap = DF_GAP_CONTROL, .align = UI_JUSTIFY_CENTRE},

     {.kind = UI_SWITCH,
      .children = 5,
      .id = ID_MEDIA_SWITCH,
      .min_height = 64,
      .flags = UI_SCROLL_FIT,
      .state = offsetof(df_items_view_block, media_switch)},
     {.kind = UI_SPACER, .id = ID_MEDIA_NONE},
     /* Reserve the scroll-fit budget before either video frame arrives. */
     {.kind = UI_DOCK, .children = 2},
     {.kind = UI_SPACER,
      .id = ID_VIDEO_PAIR_SPACE,
      .height = INT16_MAX,
      .flags = UI_HIDDEN,
      .state = offsetof(df_items_view_block, video_pair_space)},
     {.kind = UI_VIEWER,
      .id = ID_MEDIA_VIEWER,
      .gap = DF_COMPARE_GAP,
      .dock = UI_OVER,
      .style = UI_VIEWER_CLICK_ZOOM | UI_VIEWER_WHEEL_PASS,
      .flags = UI_FOCUSABLE | UI_TOOLTIP,
      .state = offsetof(df_items_view_block, media_viewer)},
     {.kind = UI_PICTURE,
      .id = ID_MEDIA_VIDEO,
      .style = UI_PICTURE_VIDEO,
      .state = offsetof(df_items_view_block, media_video)},
     {.kind = UI_CANVAS,
      .id = ID_MEDIA_COLLAGE,
      .min_height = 120,
      .state = offsetof(df_items_view_block, media_collage)},
     {.kind = UI_CANVAS,
      .id = ID_MEDIA_MONITOR,
      .flags = UI_FOCUSABLE | UI_TOOLTIP,
      .min_height = 120,
      .state = offsetof(df_items_view_block, media_monitor)},
     {.kind = UI_COLUMN,
      .children = 2,
      .id = ID_MEDIA_C64_PANEL,
      .gap = DF_GAP_COMPACT,
      .grow = 1,
      .flags = UI_HIDDEN | UI_SCROLL_FIT,
      .state = offsetof(df_items_view_block, media_c64_panel)},
     {.kind = UI_PICTURE, .id = ID_MEDIA_C64_FRAME, .grow = 1, .state = offsetof(df_items_view_block, media_c64_frame)},
     {.kind = UI_CANVAS,
      .id = ID_MEDIA_C64_CONTROLS,
      .height = 36,
      .flags = UI_FOCUSABLE,
      .state = offsetof(df_items_view_block, media_c64_controls)},

     DF_PREVIEW_ROWS(df_items_view_block, UI_HIDDEN | UI_SCROLL_FIT),
     {.kind = UI_COLUMN,
      .children = 7,
      .id = ID_SELECTION_PANEL,
      .pad = 8,
      .gap = DF_GAP_CONTROL,
      .flags = UI_PANEL | UI_HIDDEN,
      .state = offsetof(df_items_view_block, selection_panel)},
     {.kind = UI_ROW,
      .children = 5,
      .id = ID_VIDEO_TRANSPORT,
      .gap = 4,
      .flags = UI_HIDDEN,
      .state = offsetof(df_items_view_block, video_transport)},
     {.kind = UI_BUTTON,
      .id = ID_VIDEO_PLAY_PAUSE,
      .label = DF_T_COMMAND_PLAY,
      .width = 28,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_PLAY,
      .state = offsetof(df_items_view_block, video_play_pause)},
     {.kind = UI_LABEL,
      .id = ID_VIDEO_ELAPSED,
      .style = UI_TEXT_SMALL,
      .state = offsetof(df_items_view_block, video_elapsed),
      .buffer = offsetof(df_items_view_block, clocks.elapsed),
      .capacity = sizeof(((df_items_view_block*)0)->clocks.elapsed)},
     {.kind = UI_SLIDER,
      .id = ID_VIDEO_SCRUBBER,
      .label = DF_T_TIMELINE_TITLE,
      .style = UI_SLIDER_TIMELINE,
      .flags = UI_TOOLTIP,
      .grow = 1,
      .min = 0.0,
      .max = 1000.0,
      .step = 1.0,
      .state = offsetof(df_items_view_block, video_scrubber)},
     {.kind = UI_LABEL,
      .id = ID_VIDEO_DURATION,
      .style = UI_TEXT_SMALL,
      .state = offsetof(df_items_view_block, video_duration),
      .buffer = offsetof(df_items_view_block, clocks.duration),
      .capacity = sizeof(((df_items_view_block*)0)->clocks.duration)},
     {.kind = UI_BUTTON,
      .id = ID_VIDEO_OPTIONS,
      .label = DF_T_COMMAND_PLAYBACK_MENU,
      .style = UI_BUTTON_MENU,
      .flags = UI_BUTTON_ICON_ONLY | UI_TOOLTIP,
      .icon = DF_ICON_MEDIA_OPTIONS,
      .group = DF_MENU_PLAYBACK,
      .state = offsetof(df_items_view_block, video_options)},
     {.kind = UI_ROW, .children = 4, .gap = 4, .align = UI_JUSTIFY_BETWEEN, .flags = UI_WRAP},
     {.kind = UI_LABEL,
      .id = ID_SELECTION_FORM_TITLE,
      .min_width = 64,
      .style = UI_TEXT_HEADING,
      .flags = UI_HIDDEN | UI_SELECTABLE | UI_FOCUSABLE,
      .state = offsetof(df_items_view_block, selection_form_title),
      .buffer = offsetof(df_items_view_block, selection_form_title_buf),
      .capacity = sizeof(((df_items_view_block*)0)->selection_form_title_buf)},

     {.kind = UI_REPEAT,
      .children = 1,
      .id = ID_SELECTION_VIEWING,
      .style = UI_REPEAT_ROW,
      .gap = 2,
      .flags = UI_WRAP | UI_HIDDEN,
      .state = offsetof(df_items_view_block, selection_viewing),
      .extra = offsetof(df_items_view_block, selection_view_items),
      .extra_capacity = sizeof(((df_items_view_block*)0)->selection_view_items),
      .stride = sizeof(df_selection_action)},
     {.kind = UI_BUTTON,
      .id = ID_SELECTION_VIEW_ACTION,
      .style = UI_BUTTON_FLAT,
      .flags = UI_TOOLTIP,
      .state = offsetof(df_items_view_block, selection_view_items) + offsetof(df_selection_action, button),
      .buffer = offsetof(df_items_view_block, selection_view_items) + offsetof(df_selection_action, text),
      .capacity = sizeof(((df_selection_action*)0)->text)},

     {.kind = UI_REPEAT,
      .children = 1,
      .id = ID_SELECTION_GRADING,
      .style = UI_REPEAT_ROW,
      .gap = 1,
      .flags = UI_WRAP | UI_HIDDEN,
      .state = offsetof(df_items_view_block, selection_grading),
      .extra = offsetof(df_items_view_block, selection_grade_items),
      .extra_capacity = sizeof(((df_items_view_block*)0)->selection_grade_items),
      .stride = sizeof(df_selection_action)},
     {.kind = UI_BUTTON,
      .id = ID_SELECTION_GRADE_ACTION,
      .style = UI_BUTTON_FLAT,
      .width = 18,
      .flags = UI_TOOLTIP | UI_BUTTON_ICON_ONLY,
      .state = offsetof(df_items_view_block, selection_grade_items) + offsetof(df_selection_action, button),
      .buffer = offsetof(df_items_view_block, selection_grade_items) + offsetof(df_selection_action, text),
      .capacity = sizeof(((df_selection_action*)0)->text)},
     {.kind = UI_REPEAT,
      .children = 1,
      .id = ID_SELECTION_ACTIONS,
      .style = UI_REPEAT_ROW,
      .gap = 2,
      .flags = UI_WRAP | UI_HIDDEN,
      .state = offsetof(df_items_view_block, selection_actions),
      .extra = offsetof(df_items_view_block, selection_action_items),
      .extra_capacity = sizeof(((df_items_view_block*)0)->selection_action_items),
      .stride = sizeof(df_selection_action)},
     {.kind = UI_BUTTON,
      .id = ID_SELECTION_ACTION,
      .style = UI_BUTTON_FLAT,
      .flags = UI_TOOLTIP,
      .state = offsetof(df_items_view_block, selection_action_items) + offsetof(df_selection_action, button),
      .buffer = offsetof(df_items_view_block, selection_action_items) + offsetof(df_selection_action, text),
      .capacity = sizeof(((df_selection_action*)0)->text)},
     {.kind = UI_SEPARATOR,
      .id = ID_SELECTION_RULE,
      .flags = UI_HIDDEN,
      .state = offsetof(df_items_view_block, selection_rule)},

     {.kind = UI_PROPERTIES,
      .id = ID_SELECTION_PROPS,
      .style = UI_PROPERTIES_INLINE,
      .flags = UI_HIDDEN,
      .state = offsetof(df_items_view_block, selection_props)},
     {.kind = UI_ROW,
      .children = 2,
      .id = ID_SELECTION_FOLDER_ROW,
      .gap = 4,
      .flags = UI_HIDDEN,
      .state = offsetof(df_items_view_block, selection_folder_row)},
     {.kind = UI_ICON,
      .icon = DF_ICON_FOLDER,
      .flags = UI_DECORATIVE,
      .state = offsetof(df_items_view_block, selection_folder_icon)},
     {.kind = UI_LABEL,
      .id = ID_SELECTION_FOLDER,
      .style = UI_TEXT_LINK,
      .grow = 1,
      .flags = UI_FOCUSABLE | UI_WRAP,
      .state = offsetof(df_items_view_block, selection_folder),
      .buffer = offsetof(df_items_view_block, selection_folder_buf),
      .capacity = sizeof(((df_items_view_block*)0)->selection_folder_buf)},

     {.kind = UI_ROW,
      .children = 7,
      .id = ID_COMPARE_ACTIONS,
      .gap = 6,
      .align = UI_ALIGN_CENTRE,
      .flags = UI_HIDDEN | UI_WRAP,
      .state = offsetof(df_items_view_block, compare_actions)},
     {.kind = UI_BUTTON,
      .id = ID_COMPARE_PIN_A,
      .style = UI_BUTTON_TOGGLE,
      .icon = DF_ICON_PINNED,
      .text = DD_STR("Pin A"),
      .state = offsetof(df_items_view_block, compare_pin_a)},
     {.kind = UI_BUTTON,
      .id = ID_COMPARE_UNSELECT_A,
      .style = UI_BUTTON_FLAT,
      .flags = UI_TOOLTIP,
      .buffer = (uint32_t)offsetof(df_items_view_block, compare_action_text[0]),
      .capacity = DF_NAME_CAP,
      .state = offsetof(df_items_view_block, compare_unselect_a)},
     {.kind = UI_BUTTON,
      .id = ID_COMPARE_DELETE_A,
      .style = UI_BUTTON_FLAT,
      .flags = UI_TOOLTIP,
      .buffer = (uint32_t)offsetof(df_items_view_block, compare_action_text[1]),
      .capacity = DF_NAME_CAP,
      .state = offsetof(df_items_view_block, compare_delete_a)},
     {.kind = UI_BUTTON,
      .id = ID_COMPARE_PIN_B,
      .style = UI_BUTTON_TOGGLE,
      .icon = DF_ICON_PINNED,
      .text = DD_STR("Pin B"),
      .state = offsetof(df_items_view_block, compare_pin_b)},
     {.kind = UI_BUTTON,
      .id = ID_COMPARE_UNSELECT_B,
      .style = UI_BUTTON_FLAT,
      .flags = UI_TOOLTIP,
      .buffer = (uint32_t)offsetof(df_items_view_block, compare_action_text[2]),
      .capacity = DF_NAME_CAP,
      .state = offsetof(df_items_view_block, compare_unselect_b)},
     {.kind = UI_BUTTON,
      .id = ID_COMPARE_DELETE_B,
      .style = UI_BUTTON_FLAT,
      .flags = UI_TOOLTIP,
      .buffer = (uint32_t)offsetof(df_items_view_block, compare_action_text[3]),
      .capacity = DF_NAME_CAP,
      .state = offsetof(df_items_view_block, compare_delete_b)},
     {.kind = UI_LABEL,
      .id = ID_COMPARE_EQUALITY,
      .grow = 1,
      .style = UI_TEXT_MUTED,
      .state = offsetof(df_items_view_block, compare_equality),
      .buffer = offsetof(df_items_view_block, compare_equality_buf),
      .capacity = sizeof(((df_items_view_block*)0)->compare_equality_buf)},

     {.kind = UI_TABLE,
      .id = ID_COMPARISON_TABLE,
      .min_height = 96,
      .flags = UI_HIDDEN | UI_READ_ONLY,
      .state = offsetof(df_items_view_block, comparison_table)},

     {.kind = UI_COLUMN,
      .children = 1 + DF_DESC_FIELDS,
      .id = ID_DESC_SECTION,
      .pad = 12,
      .gap = DF_GAP_CONTROL,
      .flags = UI_PANEL | UI_HIDDEN,
      .state = offsetof(df_items_view_block, desc_section)},
     {.kind = UI_ROW, .children = 4, .gap = 4, .align = UI_ALIGN_CENTRE},
     {.kind = UI_LABEL,
      .id = ID_DESC_TITLE,
      .grow = 1,
      .style = UI_TEXT_STRONG,
      .state = offsetof(df_items_view_block, desc_title),
      .buffer = offsetof(df_items_view_block, desc_title_buf),
      .capacity = sizeof(((df_items_view_block*)0)->desc_title_buf)},
     {.kind = UI_BUTTON,
      .id = ID_DESC_URLS,
      .label = DF_T_OPEN_LINK_CHOOSE,
      .width = 24,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_LINK,
      .flags = UI_TOOLTIP | UI_BUTTON_ICON_ONLY | UI_HIDDEN,
      .state = offsetof(df_items_view_block, desc_urls)},
     {.kind = UI_BUTTON,
      .id = ID_DESC_COPY,
      .label = DF_T_COPY_TO_CLIPBOARD,
      .width = 24,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_EDIT_COPY,
      .flags = UI_TOOLTIP | UI_BUTTON_ICON_ONLY,
      .state = offsetof(df_items_view_block, desc_copy)},
     {.kind = UI_BUTTON,
      .id = ID_DESC_EDIT,
      .width = 24,
      .style = UI_BUTTON_ICON,
      .command = DF_CMD_TOOL_EDIT_DESCRIPTION,
      .flags = UI_TOOLTIP,
      .state = offsetof(df_items_view_block, desc_edit)},
     DESCRIPTION_ROW(0),
     DESCRIPTION_ROW(1),
     DESCRIPTION_ROW(2),
     DESCRIPTION_ROW(3),
     DESCRIPTION_ROW(4),
     DESCRIPTION_ROW(5),

     {.kind = UI_COLUMN,
      .children = 2,
      .id = ID_TRACKER_SAMPLES_PANEL,
      .pad = 8,
      .gap = DF_GAP_COMPACT,
      .flags = UI_PANEL | UI_HIDDEN | UI_SCROLL_DETAIL,
      .state = offsetof(df_items_view_block, samples_panel)},
     {.kind = UI_LABEL,
      .label = DF_T_TRACKER_SAMPLES,
      .style = UI_TEXT_STRONG,
      .state = offsetof(df_items_view_block, samples_title)},
     {.kind = UI_TABLE,
      .id = ID_TRACKER_SAMPLES,
      .height = 224,
      .flags = UI_FOCUSABLE,
      .state = offsetof(df_items_view_block, samples_table)},
     {.kind = UI_COLUMN,
      .children = 2,
      .id = ID_TRACKER_INSTRUMENTS_PANEL,
      .pad = 8,
      .gap = DF_GAP_COMPACT,
      .flags = UI_PANEL | UI_HIDDEN | UI_SCROLL_DETAIL,
      .state = offsetof(df_items_view_block, instruments_panel)},
     {.kind = UI_LABEL,
      .label = DF_T_TRACKER_INSTRUMENTS,
      .style = UI_TEXT_STRONG,
      .state = offsetof(df_items_view_block, instruments_title)},
     {.kind = UI_TABLE,
      .id = ID_TRACKER_INSTRUMENTS,
      .height = 224,
      .flags = UI_FOCUSABLE,
      .state = offsetof(df_items_view_block, instruments_table)},

     {.kind = UI_COLUMN,
      .children = 2,
      .id = ID_VERBOSE_SECTION,
      .gap = DF_GAP_CONTROL,
      .flags = UI_HIDDEN | UI_SCROLL_DETAIL,
      .state = offsetof(df_items_view_block, verbose_section)},
     {.kind = UI_COLUMN,
      .children = 2,
      .id = ID_VERBOSE_PANEL,
      .pad = 8,
      .gap = DF_GAP_CONTROL,
      .flags = UI_PANEL | UI_HIDDEN,
      .state = offsetof(df_items_view_block, verbose_panel)},
     {.kind = UI_ROW, .children = 2, .gap = 4, .align = UI_ALIGN_CENTRE},
     {.kind = UI_LABEL,
      .label = DF_T_METADATA_TITLE,
      .grow = 1,
      .style = UI_TEXT_STRONG,
      .state = offsetof(df_items_view_block, verbose_title)},
     {.kind = UI_BUTTON,
      .id = ID_VERBOSE_COPY,
      .label = DF_T_COPY_TO_CLIPBOARD,
      .width = 24,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_EDIT_COPY,
      .flags = UI_TOOLTIP | UI_BUTTON_ICON_ONLY,
      .state = offsetof(df_items_view_block, verbose_copy)},
     {.kind = UI_LIST,
      .id = ID_VERBOSE_TREE,
      .style = UI_LIST_TREE,
      .flags = UI_SCROLL_CONTENT | UI_WRAP,
      .state = offsetof(df_items_view_block, verbose_tree)},
     {.kind = UI_ROW, .children = 1, .align = UI_JUSTIFY_CENTRE},
     {.kind = UI_BUTTON,
      .id = ID_VERBOSE_TOGGLE,
      .style = UI_BUTTON_LINK,
      .command = DF_CMD_VERBOSE_METADATA,
      .state = offsetof(df_items_view_block, verbose_toggle),
      .buffer = offsetof(df_items_view_block, verbose_toggle_buf),
      .capacity = sizeof(((df_items_view_block*)0)->verbose_toggle_buf)},

     /* Right pane: notices, the tiles grid and footer */
     {.kind = UI_COLUMN, .children = 7, .pad_y = 4},

     {.kind = UI_DOCK,
      .children = 2,
      .id = ID_READING_NOTICE,
      .pad_x = 8,
      .pad_y = 4,
      .flags = UI_HIDDEN,
      .state = offsetof(df_items_view_block, reading_notice)},
     {.kind = UI_CANVAS,
      .id = ID_READING_NOTICE_BACKGROUND,
      .dock = UI_OVER,
      .state = offsetof(df_items_view_block, reading_notice_background)},
     {.kind = UI_COLUMN, .children = 1, .dock = UI_FILL, .pad_x = 12, .pad_y = 8},
     {.kind = UI_LABEL,
      .id = ID_READING_LINE,
      .flags = UI_WRAP,
      .state = offsetof(df_items_view_block, reading_line),
      .buffer = offsetof(df_items_view_block, reading_line_buf),
      .capacity = sizeof(((df_items_view_block*)0)->reading_line_buf)},

     {.kind = UI_ROW,
      .children = 2,
      .id = ID_FILTER_ROW,
      .pad_x = 8,
      .pad_y = 4,
      .gap = 8,
      .align = UI_JUSTIFY_CENTRE,
      .flags = UI_HIDDEN | UI_WRAP,
      .state = offsetof(df_items_view_block, filter_row)},
     {.kind = UI_LABEL,
      .id = ID_FILTER_COUNT,
      .flags = UI_WRAP,
      .style = UI_TEXT_MUTED,
      .state = offsetof(df_items_view_block, filter_count),
      .buffer = offsetof(df_items_view_block, filter_count_buf),
      .capacity = sizeof(((df_items_view_block*)0)->filter_count_buf)},
     {.kind = UI_BUTTON,
      .id = ID_CLEAR_FILTERS,
      .style = UI_BUTTON_LINK,
      .label = DF_T_CLEAR_FILTERS,
      .state = offsetof(df_items_view_block, clear_filters)},

     {.kind = UI_ROW,
      .children = 2,
      .id = ID_NOTICE_ROW,
      .pad_x = 8,
      .pad_y = 4,
      .gap = 8,
      .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE,
      .flags = UI_HIDDEN | UI_WRAP,
      .state = offsetof(df_items_view_block, notice_row)},
     {.kind = UI_LABEL,
      .id = ID_NOTICE_TEXT,
      .flags = UI_WRAP,
      .state = offsetof(df_items_view_block, notice_text),
      .buffer = offsetof(df_items_view_block, notice_text_buf),
      .capacity = sizeof(((df_items_view_block*)0)->notice_text_buf)},
     {.kind = UI_BUTTON,
      .id = ID_NOTICE_ACTION,
      .style = UI_BUTTON_LINK,
      .state = offsetof(df_items_view_block, notice_action),
      .buffer = offsetof(df_items_view_block, notice_action_buf),
      .capacity = sizeof(((df_items_view_block*)0)->notice_action_buf)},

     {.kind = UI_ROW,
      .children = 2,
      .id = ID_RELATED_ROW,
      .pad_x = 8,
      .pad_y = 4,
      .gap = 8,
      .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE,
      .flags = UI_HIDDEN | UI_WRAP,
      .state = offsetof(df_items_view_block, related_row)},
     {.kind = UI_LABEL,
      .id = ID_RELATED_TEXT,
      .flags = UI_WRAP,
      .state = offsetof(df_items_view_block, related_text),
      .buffer = offsetof(df_items_view_block, related_text_buf),
      .capacity = sizeof(((df_items_view_block*)0)->related_text_buf)},
     {.kind = UI_LABEL,
      .id = ID_RELATED_PRESENCE,
      .flags = UI_WRAP,
      .style = UI_TEXT_MUTED,
      .state = offsetof(df_items_view_block, related_presence),
      .buffer = offsetof(df_items_view_block, related_presence_buf),
      .capacity = sizeof(((df_items_view_block*)0)->related_presence_buf)},

     {.kind = UI_ROW,
      .children = 2,
      .id = ID_PLACES_ROW,
      .pad_x = 8,
      .pad_y = 4,
      .gap = 6,
      .align = UI_ALIGN_CENTRE,
      .flags = UI_WRAP | UI_HIDDEN,
      .state = offsetof(df_items_view_block, places_row)},
     {.kind = UI_REPEAT,
      .children = 1,
      .id = ID_PLACES_CHIPS,
      .style = UI_REPEAT_ROW,
      .gap = 6,
      .flags = UI_WRAP,
      .state = offsetof(df_items_view_block, places_chips),
      .extra = offsetof(df_items_view_block, places_chip_items),
      .extra_capacity = sizeof(((df_items_view_block*)0)->places_chip_items),
      .stride = sizeof(df_chip_item)},
     {.kind = UI_BUTTON,
      .id = ID_PLACES_CHIP_BTN,
      .style = UI_BUTTON_FLAT,
      .state = offsetof(df_items_view_block, places_chip_items) + offsetof(df_chip_item, btn),
      .buffer = offsetof(df_items_view_block, places_chip_items) + offsetof(df_chip_item, text),
      .capacity = sizeof(((df_chip_item*)0)->text)},
     {.kind = UI_BUTTON,
      .id = ID_PLACES_HEADER,
      .style = UI_BUTTON_LINK,
      .state = offsetof(df_items_view_block, places_header),
      .buffer = offsetof(df_items_view_block, places_header_buf),
      .capacity = sizeof(((df_items_view_block*)0)->places_header_buf)},

     {.kind = UI_DOCK, .children = 2, .grow = 1},
     {.kind = UI_TILES,
      .id = ID_ITEMS_TILES,
      .dock = UI_FILL,
      .gap = 2,
      .style = UI_TILES_JUSTIFIED | UI_TILES_MINIMAP_TOOLTIP,
      .flags = UI_DROP | UI_DRAG | UI_TILE_CAPTIONS | UI_TILE_TITLE_HEADINGS | UI_POINTER,
      .state = offsetof(df_items_view_block, tiles),
      .buffer = offsetof(df_items_view_block, rename_buf),
      .capacity = sizeof(((df_items_view_block*)0)->rename_buf),
      .extra = offsetof(df_items_view_block, rename_undo),
      .extra_capacity = sizeof(((df_items_view_block*)0)->rename_undo)},

     /* Keep the empty grid bound and focusable under its message. */
     {.kind = UI_COLUMN,
      .children = 3,
      .id = ID_EMPTY_STATE,
      .dock = UI_OVER,
      .pad_x = 12,
      .flags = UI_HIDDEN | UI_DROP,
      .state = offsetof(df_items_view_block, empty_state)},
     {.kind = UI_SPACER, .grow = 5},
     {.kind = UI_COLUMN, .children = 4, .align = UI_ALIGN_CENTRE, .max_width = 440, .gap = 8},
     {.kind = UI_CANVAS,
      .id = ID_EMPTY_ICON,
      .width = 56,
      .height = 56,
      .align = UI_ALIGN_CENTRE,
      .state = offsetof(df_items_view_block, empty_icon)},
     {.kind = UI_LABEL,
      .id = ID_EMPTY_HEADING,
      .style = UI_TEXT_HEADING,
      .flags = UI_WRAP,
      .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE,
      .state = offsetof(df_items_view_block, empty_heading),
      .buffer = offsetof(df_items_view_block, empty_heading_buf),
      .capacity = sizeof(((df_items_view_block*)0)->empty_heading_buf)},
     {.kind = UI_LABEL,
      .id = ID_EMPTY_DETAIL,
      .style = UI_TEXT_MUTED,
      .flags = UI_WRAP,
      .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE,
      .state = offsetof(df_items_view_block, empty_detail),
      .buffer = offsetof(df_items_view_block, empty_detail_buf),
      .capacity = sizeof(((df_items_view_block*)0)->empty_detail_buf)},
     {.kind = UI_REPEAT,
      .children = 1,
      .id = ID_EMPTY_ACTIONS,
      .style = UI_REPEAT_ROW,
      .gap = 8,
      .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE,
      .flags = UI_WRAP,
      .state = offsetof(df_items_view_block, empty_actions),
      .extra = offsetof(df_items_view_block, empty_action_items),
      .extra_capacity = sizeof(((df_items_view_block*)0)->empty_action_items),
      .stride = sizeof(df_empty_action_item)},
     {.kind = UI_BUTTON,
      .id = ID_EMPTY_ACTION_BTN,
      .style = UI_BUTTON_LINK,
      .state = offsetof(df_items_view_block, empty_action_items) + offsetof(df_empty_action_item, btn),
      .buffer = offsetof(df_items_view_block, empty_action_items) + offsetof(df_empty_action_item, text),
      .capacity = sizeof(((df_empty_action_item*)0)->text)},
     {.kind = UI_SPACER, .grow = 7},

     {.kind = UI_COLUMN,
      .children = 2,
      .id = ID_FOOTER_COL,
      .pad = 8,
      .gap = DF_GAP_CONTROL,
      .flags = UI_HIDDEN,
      .state = offsetof(df_items_view_block, footer_col)},
     {.kind = UI_SEPARATOR, .id = ID_FOOTER_SEP, .state = offsetof(df_items_view_block, footer_sep)},
     {.kind = UI_ROW,
      .children = 2,
      .id = ID_FOOTER_COPIES_ROW,
      .gap = 8,
      .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE,
      .flags = UI_WRAP,
      .state = offsetof(df_items_view_block, footer_copies_row)},
     {.kind = UI_LABEL,
      .id = ID_FOOTER_COPIES_TEXT,
      .state = offsetof(df_items_view_block, footer_copies_text),
      .buffer = offsetof(df_items_view_block, footer_copies_text_buf),
      .capacity = sizeof(((df_items_view_block*)0)->footer_copies_text_buf)},
     {.kind = UI_BUTTON,
      .id = ID_FOOTER_COPIES_LINK,
      .style = UI_BUTTON_LINK,
      .label = DF_T_SHOW_ALL_COPIES,
      .state = offsetof(df_items_view_block, footer_copies_link)},

     /* Child 1: Full-client zoom viewer */
     {.kind = UI_VIEWER,
      .id = ID_ZOOM_VIEWER,
      .style = UI_VIEWER_CLICK_ZOOM | UI_VIEWER_WHEEL_PASS,
      .flags = UI_FOCUSABLE,
      .state = offsetof(df_items_view_block, zoom_viewer)}};

/* The view's rows are its own from the start: its controls take updates before any window shows it. */
static df_items_view_state state = {
	.block = {.view = {.def = items_def,
                       .count = (uint32_t)(sizeof items_def / sizeof items_def[0]),
                       .size = sizeof(df_items_view_block),
                       .name = DD_STR("items")}},
};

/* ---- Field tables and templates ------------------------------------------------------------------------------ */

enum
{
	DF_GALLERY_TITLE_FIELD = 2,
	DF_GALLERY_ASPECT_FIELD = 3,
	DF_GALLERY_COLUMN_BASE = 6,
	DF_GALLERY_ICON_FIELD = DF_GALLERY_COLUMN_BASE + DF_DETAIL_COLUMN_COUNT,
	DF_GALLERY_CAPTION_FIELD,

	/* A details row of one line, and of a title above the file name. */
	DF_GALLERY_DETAIL_ROW = 28,
	DF_GALLERY_DETAIL_ROW_STACKED = 44
};

static const ui_def gallery_tile_rows[] =
	{{.kind = UI_COLUMN, .children = 1, .pad = 1, .align = UI_ALIGN_STRETCH},
     {.kind = UI_PICTURE, .grow = 1, .field = DF_GALLERY_ASPECT_FIELD, .style = UI_PICTURE_ICON_FALLBACK}};

static const ui_field items_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_item, key)},
	[DF_GALLERY_TITLE_FIELD -
     1] = {.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_item, name), .flags = UI_FIELD_EDIT},
	[DF_GALLERY_ASPECT_FIELD - 1] = {.use = UI_USE_ASPECT, .type = UI_TYPE_WH32, .at = offsetof(df_item, layout_width)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_item, ui_state)},
	{.use = UI_USE_RATING, .type = UI_TYPE_I32, .at = offsetof(df_item, rating)},
	{.use = UI_USE_COLOR, .type = UI_TYPE_COLOR, .at = offsetof(df_item, gallery_color)},
	/* One-based field = DF_GALLERY_COLUMN_BASE + model column. */
	/* The number sign keeps the heading as narrow as the numbers under it. */
	[DF_GALLERY_COLUMN_BASE + DF_DETAIL_COLUMN_TRACK -
     1] = {.use = UI_USE_COLUMN, .type = UI_TYPE_QUERY, .text = DD_STR("#"), .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_QUERY, .label = DF_T_PROP_NAME_EPISODE, .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_QUERY,
     .label = DF_T_PROP_NAME_YEAR,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_STRING,
     .at = offsetof(df_item, name),
     .label = DF_T_SORT_BY_NAME,
     .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_QUERY, .label = DF_T_PROP_NAME_LABEL, .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_QUERY, .label = DF_T_DUPLICATES, .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_QUERY, .label = DF_T_TABLE_SIDECARS, .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_QUERY,
     .label = DF_T_GROUP_TITLE_ITEMS,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_QUERY,
     .label = DF_T_PROP_NAME_DURATION,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_BYTES,
     .at = offsetof(df_item, size),
     .label = DF_T_PROP_NAME_SIZE,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_QUERY,
     .label = DF_T_PROP_NAME_BITRATE,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_QUERY}, /* Info has no heading. */
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_QUERY,
     .label = DF_T_PROP_NAME_DIMENSIONS,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_QUERY, .label = DF_T_PROP_NAME_PIXELFORMAT, .flags = UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_QUERY,
     .label = DF_T_PROP_NAME_SAMPLERATE,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_QUERY,
     .label = DF_T_PROP_NAME_CREATED,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_QUERY,
     .label = DF_T_PROP_NAME_MODIFIED,
     .flags = UI_FIELD_RIGHT | UI_FIELD_SORT},
	[DF_GALLERY_ICON_FIELD - 1] = {.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(df_item, type_icon)},
	[DF_GALLERY_CAPTION_FIELD - 1] = {.use = UI_USE_SUBTITLE, .type = UI_TYPE_STRING, .at = offsetof(df_item, title)}};

static dd_string detail_column_name(df_detail_column column)
{
	return df_tt(column == DF_DETAIL_COLUMN_TRACK ? DF_T_PROP_NAME_TRACK
	                                              : items_fields[DF_GALLERY_COLUMN_BASE + (int32_t)column - 1].label);
}

static const ui_field sel_prop_fields[] =
	{{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_selection_prop_record, key)},
     {.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_selection_prop_record, label)},
     {.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = offsetof(df_selection_prop_record, value)},
     {.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(df_selection_prop_record, icon)},
     {.use = UI_USE_GROUP,
      .type = UI_TYPE_U32,
      .at = offsetof(df_selection_prop_record, group),
      .flags = UI_FIELD_HIDDEN},
     {.use = UI_USE_LINK, .type = UI_TYPE_BOOL, .at = offsetof(df_selection_prop_record, interactive)},
     {.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_selection_prop_record, ui_state)}};

/* ---- Context menus (REF/view_items.cpp) ---------------------------------------------------------------------- */

static const df_view_menu s_listing_menu = {
	.row = {DF_CMD_EDIT_CUT, DF_CMD_EDIT_COPY, DF_CMD_EDIT_PASTE, DF_CMD_TOOL_RENAME, DF_CMD_TOOL_DELETE},
	.row_count = 5,
	.list =
		{
			DF_CMD_MENU_NAVIGATE,
			DF_CMD_MENU_OPEN,
			DF_CMD_MENU_TOOLS,
			DF_CMD_MENU_RATE_OR_LABEL,
			DF_CMD_MENU_SELECT,
			DF_CMD_MENU_GROUP,
			DF_CMD_MENU_DISPLAY_OPTIONS,
			0,
			DF_CMD_TOOL_COPY_TO_FOLDER,
			DF_CMD_TOOL_MOVE_TO_FOLDER,
			DF_CMD_EDIT_COPY_ITEM_PATH,
			0,
			DF_CMD_REFRESH,
			DF_CMD_TOOL_NEW_FOLDER,
		},
	.list_count = 14,
};

static const df_view_menu s_listing_space_menu = {
	.row = {DF_CMD_EDIT_PASTE, DF_CMD_TOOL_NEW_FOLDER},
	.row_count = 2,
	.list =
		{
			DF_CMD_MENU_NAVIGATE,
			DF_CMD_MENU_SELECT,
			DF_CMD_MENU_GROUP,
			DF_CMD_MENU_DISPLAY_OPTIONS,
			0,
			DF_CMD_REFRESH,
		},
	.list_count = 6,
};

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

static df_view_state* get_model(void)
{
	return state.model != NULL ? state.model : df_view_state_instance();
}

static bool is_reading_collection(const df_index_state* index)
{
	return !df_index_state_is_init_complete(index) || sys_atomic_load_u32(&index->indexing) > 0;
}

static bool is_first_read(df_index_state* index)
{
	return !df_setting()->collection_read && !df_command_line_get()->no_indexing &&
	       df_index_state_has_index_roots(index) && !df_index_state_is_fully_loaded(index);
}

static void format_with_count(dd_string label, bool has_count, uint64_t count, dd_slice_u8 out)
{
	if (!has_count)
	{
		df_text_copy(out, label);
		return;
	}
	const df_fmt_arg args[2] = {df_arg_text(label), df_arg_count((int64_t)count)};
	df_format(df_cs("{} ({})"), (df_fmt_args){args, 2}, out);
}

static bool make_either_search(const df_search* search, df_search* out)
{
	if (df_search_has_selector(search) || df_search_has_related(search) || search->term_count != 2)
	{
		return false;
	}
	const df_search_term* terms = search->terms;
	for (size_t i = 0; i < 2; ++i)
	{
		const df_search_term_modifier m = terms[i].modifiers;
		if (!m.positive || m.logical_op == DF_SEARCH_BOOL_OR || m.begin_group != 0 || m.end_group != 0)
		{
			return false;
		}
	}
	df_search_init(out);
	df_search_term t0 = terms[0];
	df_search_term t1 = terms[1];
	t1.modifiers.logical_op = DF_SEARCH_BOOL_OR;
	(void)df_search_add_term(out, &t0);
	(void)df_search_add_term(out, &t1);
	return true;
}

static bool make_subfolders_search(const df_search* search, df_search* out)
{
	if (!df_search_has_terms(search) || df_search_has_related(search) || search->selector_count != 1)
	{
		return false;
	}
	const df_item_selector* sel = search->selectors;
	if (sel[0].recursive)
	{
		return false;
	}
	*out = *search;
	df_search_set_recursive(out, true);
	return true;
}

typedef struct df_occasion_offer
{
	char name[128];
	df_search search;
} df_occasion_offer;

static bool find_occasion_offer(const df_search* search, dd_string language, df_occasion_offer* out)
{
	if (df_search_has_related(search))
	{
		return false;
	}
	const df_search_term* terms = search->terms;
	const size_t term_count = search->term_count;

	for (size_t i = 0; i < term_count; ++i)
	{
		const df_search_term* word = &terms[i];
		if (word->type != DF_SEARCH_TERM_TEXT || !word->modifiers.positive)
		{
			continue;
		}
		df_search occasion;
		df_search_init(&occasion);
		if (!df_occasion_search_for_word_lang(word->text, language, &occasion) || occasion.term_count == 0)
		{
			continue;
		}

		const df_search_term* added = occasion.terms;
		const size_t added_count = occasion.term_count;
		bool all_asked = true;
		for (size_t a = 0; a < added_count; ++a)
		{
			bool found = false;
			for (size_t t = 0; t < term_count; ++t)
			{
				if (terms[t].type == added[a].type &&
				    memcmp(&terms[t].date_val, &added[a].date_val, sizeof(added[a].date_val)) == 0 &&
				    terms[t].modifiers.positive)
				{
					found = true;
					break;
				}
			}
			if (!found)
			{
				all_asked = false;
				break;
			}
		}
		if (all_asked)
		{
			continue;
		}

		df_search_init(&out->search);
		const df_item_selector* sels = search->selectors;
		for (size_t s = 0; s < search->selector_count; ++s)
		{
			(void)df_search_add_selector(&out->search, &sels[s]);
		}

		const bool alone = term_count == 1;
		for (size_t j = 0; j < term_count; ++j)
		{
			if (j != i)
			{
				(void)df_search_add_term(&out->search, &terms[j]);
				continue;
			}
			df_search_term widened = *word;
			const int32_t closes = widened.modifiers.end_group;
			widened.modifiers.end_group = 0;
			if (!alone)
			{
				widened.modifiers.begin_group += 1;
			}
			(void)df_search_add_term(&out->search, &widened);

			for (size_t k = 0; k < added_count; ++k)
			{
				df_search_term term = added[k];
				if (k == 0)
				{
					term.modifiers.logical_op = DF_SEARCH_BOOL_OR;
					if (added_count > 1)
					{
						term.modifiers.begin_group += 1;
					}
				}
				if (k + 1 == added_count)
				{
					term.modifiers.end_group += (added_count > 1 ? 1 : 0) + (alone ? 0 : 1) + closes;
				}
				(void)df_search_add_term(&out->search, &term);
			}
		}

		dd_string named = {NULL, 0};
		if (added[0].type == DF_SEARCH_TERM_DATE && added[0].date_val.occasion != DF_OCCASION_NONE)
		{
			named = df_occasion_display_name(added[0].date_val.occasion, language);
		}
		df_text_copy(dd_slice_of(out->name, sizeof out->name), named.len > 0 ? named : word->text);
		return true;
	}
	return false;
}

/* ---- Search notice public API -------------------------------------------------------------------------------- */

bool df_search_notice_needs_facts(const df_search* search, bool listed_nothing)
{
	df_search tmp;
	if (listed_nothing)
	{
		if (make_either_search(search, &tmp))
		{
			return true;
		}
		if (make_subfolders_search(search, &tmp))
		{
			return true;
		}
	}
	df_occasion_offer offer;
	if (find_occasion_offer(search, df_text_of(dd_view_of(df_setting()->language, sizeof df_setting()->language)),
	                        &offer))
	{
		return true;
	}
	return false;
}

df_search_notice_facts df_find_search_notice_facts(df_index_state* index, const df_search* search, bool listed_nothing,
                                                   bool reading, dd_string language, const df_cancel* cancel,
                                                   uint32_t cancel_gen)
{
	df_search_notice_facts result;
	memset(&result, 0, sizeof result);
	df_occasion_offer offer;

	if (listed_nothing && !reading)
	{
		if (make_either_search(search, &offer.search))
		{
			const df_search_term* terms = search->terms;
			df_search single_term;
			df_search_init(&single_term);
			(void)df_search_add_term(&single_term, &terms[0]);

			const df_file_group_histogram h0 = df_index_state_count_matches(index, &single_term, cancel, cancel_gen,
			                                                                DF_SEARCH_EXECUTION_AUTOMATIC);
			if (!df_cancelled(cancel, cancel_gen))
			{
				result.has_term_count[0] = true;
				result.term_count[0] = df_file_group_histogram_total_items(&h0).count;
			}
			df_search_init(&single_term);
			(void)df_search_add_term(&single_term, &terms[1]);
			const df_file_group_histogram h1 = df_index_state_count_matches(index, &single_term, cancel, cancel_gen,
			                                                                DF_SEARCH_EXECUTION_AUTOMATIC);
			if (!df_cancelled(cancel, cancel_gen))
			{
				result.has_term_count[1] = true;
				result.term_count[1] = df_file_group_histogram_total_items(&h1).count;
			}
			const df_file_group_histogram he = df_index_state_count_matches(index, &offer.search, cancel, cancel_gen,
			                                                                DF_SEARCH_EXECUTION_AUTOMATIC);
			if (!df_cancelled(cancel, cancel_gen))
			{
				result.has_either_count = true;
				result.either_count = df_file_group_histogram_total_items(&he).count;
			}
		}
	}

	if (listed_nothing)
	{
		if (make_subfolders_search(search, &offer.search))
		{
			const df_item_selector* sels = search->selectors;
			const dd_string folder = sels[0].folder;
			if (df_index_state_knows_folder(index, folder))
			{
				const df_index_folder* node = df_index_items_find(&index->items, folder);
				if (node != NULL)
				{
					result.folder_known = true;
					for (size_t i = 0; i < node->file_count; ++i)
					{
						if ((node->files[i].flags & DF_INDEX_ITEM_IS_SIDECAR) == 0)
						{
							result.folder_has_files = true;
							break;
						}
					}
					result.folder_has_subfolders = node->child_count > 0;
					df_index_folder_release(node);
				}
			}
			if (result.folder_has_subfolders && !reading && df_index_state_is_collection_search(index, &offer.search))
			{
				const df_file_group_histogram hs = df_index_state_count_matches(index, &offer.search, cancel,
				                                                                cancel_gen,
				                                                                DF_SEARCH_EXECUTION_AUTOMATIC);
				if (!df_cancelled(cancel, cancel_gen))
				{
					result.has_subfolders_count = true;
					result.subfolders_count = df_file_group_histogram_total_items(&hs).count;
				}
			}
		}
	}

	if (!reading && !df_search_has_selector(search))
	{
		if (find_occasion_offer(search, language, &offer))
		{
			const df_file_group_histogram hl = df_index_state_count_matches(index, search, cancel, cancel_gen,
			                                                                DF_SEARCH_EXECUTION_AUTOMATIC);
			if (!df_cancelled(cancel, cancel_gen))
			{
				result.has_listed_count = true;
				result.listed_count = df_file_group_histogram_total_items(&hl).count;
			}
			const df_file_group_histogram ho = df_index_state_count_matches(index, &offer.search, cancel, cancel_gen,
			                                                                DF_SEARCH_EXECUTION_AUTOMATIC);
			if (!df_cancelled(cancel, cancel_gen))
			{
				result.has_occasion_count = true;
				result.occasion_count = df_file_group_histogram_total_items(&ho).count;
			}
		}
	}

	return result;
}

bool df_make_search_notice(const df_search* search, bool listed_nothing, const df_search_notice_facts* facts,
                           df_search_notice* out)
{
	memset(out, 0, sizeof *out);
	df_search_init(&out->action_search);

	const dd_string typed = search->raw;
	if (typed.len > 0 && search->unknown_scope_count > 0)
	{
		const df_unknown_scope* scopes = search->unknown_scopes;
		for (size_t i = 0; i < search->unknown_scope_count; ++i)
		{
			char needle[128];
			snprintf(needle, sizeof needle, "%.*s:", (int)scopes[i].scope.len, (const char*)scopes[i].scope.p);
			size_t at = 0;
			if (txt_ifind(typed, df_cs(needle), &at))
			{
				const df_fmt_arg args[2] = {df_arg_text(scopes[i].scope), df_arg_text(scopes[i].term)};
				df_format(df_tt(DF_T_SEARCH_NOTICE_UNKNOWN_SCOPE_FMT), (df_fmt_args){args, 2},
				          dd_slice_of(out->text, sizeof out->text));
				out->has_text = true;
				return true;
			}
		}
	}

	if (facts == NULL)
	{
		return false;
	}

	df_occasion_offer offer;
	if (listed_nothing)
	{
		if (make_either_search(search, &offer.search) && facts->has_term_count[0] && facts->has_term_count[1] &&
		    facts->has_either_count && facts->either_count > 0)
		{
			const df_search_term* terms = search->terms;
			char t0_buf[256];
			char t1_buf[256];
			char c0_buf[256];
			char c1_buf[256];
			const dd_string f0 = df_format_term(&terms[0], dd_slice_of(t0_buf, sizeof t0_buf));
			const dd_string f1 = df_format_term(&terms[1], dd_slice_of(t1_buf, sizeof t1_buf));
			format_with_count(f0, true, facts->term_count[0], dd_slice_of(c0_buf, sizeof c0_buf));
			format_with_count(f1, true, facts->term_count[1], dd_slice_of(c1_buf, sizeof c1_buf));
			const df_fmt_arg args[2] = {df_arg_text(df_cs(c0_buf)), df_arg_text(df_cs(c1_buf))};
			df_format(df_tt(DF_T_SEARCH_NOTICE_BOTH_FMT), (df_fmt_args){args, 2},
			          dd_slice_of(out->text, sizeof out->text));
			format_with_count(df_tt(DF_T_SEARCH_NOTICE_SHOW_EITHER), true, facts->either_count,
			                  dd_slice_of(out->action, sizeof out->action));
			out->action_search = offer.search;
			out->has_text = true;
			out->has_action = true;
			return true;
		}

		if (make_subfolders_search(search, &offer.search) && facts->folder_known && facts->folder_has_subfolders &&
		    (!facts->has_subfolders_count || facts->subfolders_count > 0))
		{
			const df_item_selector* sels = search->selectors;
			const df_text_id fmt_id = facts->folder_has_files ? DF_T_SEARCH_NOTICE_NOT_SUBFOLDERS_FMT
			                                                  : DF_T_SEARCH_NOTICE_ONLY_FOLDERS_FMT;
			const df_fmt_arg args[1] = {df_arg_text(sels[0].folder)};
			df_format(df_tt(fmt_id), (df_fmt_args){args, 1}, dd_slice_of(out->text, sizeof out->text));
			format_with_count(df_tt(DF_T_SEARCH_NOTICE_INCLUDE_SUBFOLDERS), facts->has_subfolders_count,
			                  facts->subfolders_count, dd_slice_of(out->action, sizeof out->action));
			out->action_search = offer.search;
			out->has_text = true;
			out->has_action = true;
			return true;
		}
	}

	const dd_string lang = df_text_of(dd_view_of(df_setting()->language, sizeof df_setting()->language));
	if (find_occasion_offer(search, lang, &offer))
	{
		const uint64_t listed_c = facts->has_listed_count ? facts->listed_count : 0;
		if (!facts->has_occasion_count || facts->occasion_count > listed_c)
		{
			char fmt_buf[DF_LINE_CAP];
			const df_fmt_arg args[1] = {df_arg_text(df_cs(offer.name))};
			df_format(df_tt(DF_T_SEARCH_NOTICE_ALSO_OCCASION_FMT), (df_fmt_args){args, 1},
			          dd_slice_of(fmt_buf, sizeof fmt_buf));
			format_with_count(df_cs(fmt_buf), facts->has_occasion_count, facts->occasion_count,
			                  dd_slice_of(out->action, sizeof out->action));
			out->action_search = offer.search;
			out->has_action = true;
			return true;
		}
	}

	return false;
}

/* ---- Display state helpers ----------------------------------------------------------------------------------- */

static inline bool df_display_is_comparison(const df_display_state* d)
{
	return df_display_state_is_comparison(d);
}

static inline bool df_display_is_multi(const df_display_state* d)
{
	return df_display_state_is_multi(d);
}

static inline bool df_display_is_one(const df_display_state* d)
{
	return df_display_state_is_one(d);
}

static inline bool df_display_is_zoom_mode(const df_display_state* d)
{
	return df_display_state_is_zoom_mode(d);
}

static inline bool df_display_av_open_failed(const df_display_state* d)
{
	return d != NULL && d->av_open_failed;
}

static inline bool df_display_has_document_data(const df_display_state* d)
{
	return d != NULL && d->selected_item_data.count > 0;
}

static inline const df_item* df_display_item1_in(const df_view_state* s, const df_display_state* d)
{
	if (s == NULL || d == NULL || d->item1_key == 0)
	{
		return NULL;
	}
	return df_listing_find(&s->listing, d->item1_key);
}

static inline draw_texture_ref df_display_primary_texture(const df_display_state* d)
{
	if (d == NULL || d->selected_texture1 == NULL)
	{
		return (draw_texture_ref){0};
	}
	return d->selected_texture1->vid_tex.generation != 0 ? d->selected_texture1->vid_tex : d->selected_texture1->tex;
}

static inline ld_size df_display_primary_size(const df_display_state* d)
{
	return (d != NULL && d->selected_texture1 != NULL) ? d->selected_texture1->display_dimensions : (ld_size){0, 0};
}

static inline dd_orientation df_display_primary_orientation(const df_display_state* d)
{
	return (d != NULL && d->selected_texture1 != NULL && df_setting()->show_rotated)
	           ? d->selected_texture1->display_orientation
	           : DD_ORIENTATION_NONE;
}

static inline draw_texture_ref df_display_secondary_texture(const df_display_state* d)
{
	if (d == NULL || d->selected_texture2 == NULL)
	{
		return (draw_texture_ref){0};
	}
	return d->selected_texture2->vid_tex.generation != 0 ? d->selected_texture2->vid_tex : d->selected_texture2->tex;
}

static inline ld_size df_display_secondary_size(const df_display_state* d)
{
	return (d != NULL && d->selected_texture2 != NULL) ? d->selected_texture2->display_dimensions : (ld_size){0, 0};
}

static inline dd_orientation df_display_secondary_orientation(const df_display_state* d)
{
	return (d != NULL && d->selected_texture2 != NULL && df_setting()->show_rotated)
	           ? d->selected_texture2->display_orientation
	           : DD_ORIENTATION_NONE;
}

static inline bool df_display_is_pending(const df_display_state* d)
{
	return d != NULL && d->selected_texture1 != NULL && d->selected_texture1->loading_packed;
}

static inline double df_display_playback_pos(const df_display_state* d)
{
	return df_display_state_playback_position(d, df_av_now()) - df_display_state_media_start(d);
}

static inline double df_display_playback_duration(const df_display_state* d)
{
	return df_display_state_media_end(d) - df_display_state_media_start(d);
}

static dd_string df_display_comparison_equality_text(const df_view_state* s, const df_display_state* d)
{
	const df_item* a = df_listing_find(&s->listing, d->item1_key);
	const df_item* b = df_listing_find(&s->listing, d->item2_key);
	if (a != NULL && b != NULL && a->size == b->size && a->crc32c != 0 && a->crc32c == b->crc32c)
	{
		return df_tt(DF_T_ITEMS_IDENTICAL);
	}
	switch (d->pixel_difference)
	{
	case DRAW_DIFFERENCE_EQUAL: return df_tt(DF_T_PIXELS_IDENTICAL_FILES_NOT_IDENTICAL);
	case DRAW_DIFFERENCE_NOT_EQUAL: return df_tt(DF_T_ITEMS_NOT_IDENTICAL);
	case DRAW_DIFFERENCE_UNKNOWN: break;
	}
	return df_string_empty();
}

static bool verbose_block_visible(const df_metadata_block* block)
{
	return block->values.items.count > 0 || block->raw != NULL || !block->parsed;
}

static bool df_display_has_verbose_metadata(const df_display_state* d)
{
	if (d == NULL)
	{
		return false;
	}
	const df_av_media_info* info = &d->player_media_info;
	for (size_t i = 0; i < info->metadata.count; ++i)
	{
		if (verbose_block_visible(df_array_at(&info->metadata, i)))
		{
			return true;
		}
	}
	return info->streams.count > 0;
}

bool df_display_has_verbose_metadata_for_test(const df_view_state* s, const df_display_state* d)
{
	(void)s;
	return df_display_has_verbose_metadata(d);
}

/* ---- Media presentation classification ----------------------------------------------------------------------- */

df_media_presentation df_classify_media_presentation(const df_view_state* s, const struct df_display_state* display,
                                                     bool fullscreen)
{
	df_media_presentation res;
	memset(&res, 0, sizeof res);
	if (display == NULL)
	{
		return res;
	}

	if (df_display_is_comparison(display))
	{
		const df_item* item = df_display_item1_in(s, display);
		res.kind = DF_MEDIA_PRES_COMPARISON;
		res.picture = item == NULL || !df_file_type_has_trait(item->ft, DF_FILE_TRAIT_VISUALIZE_AUDIO);
		return res;
	}
	if (df_display_is_multi(display))
	{
		/* Several items are never a picture: Fullscreen and the other screen show their collage in the stack. */
		res.kind = DF_MEDIA_PRES_COLLAGE;
		return res;
	}
	if (!df_display_is_one(display))
	{
		return res;
	}

	const df_item* item = df_display_item1_in(s, display);
	if (item == NULL || item->ft == NULL)
	{
		return res;
	}

	const df_file_type_ref ft = item->ft;
	const bool media_unavailable = df_display_av_open_failed(display);
	const bool has_data = df_display_has_document_data(display);

	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP))
	{
		res.kind = DF_MEDIA_PRES_PHOTO;
		res.picture = true;
	}
	else if (df_file_type_has_trait(ft, DF_FILE_TRAIT_SID_TUNE) && !media_unavailable)
	{
		res.kind = DF_MEDIA_PRES_SID;
	}
	else if (df_is_tracker_extension(ft->extension) && !media_unavailable)
	{
		res.kind = DF_MEDIA_PRES_TRACKER;
		res.has_below_bank = !fullscreen;
	}
	else if (df_file_type_has_trait(ft, DF_FILE_TRAIT_VISUALIZE_AUDIO) && !media_unavailable)
	{
		res.kind = DF_MEDIA_PRES_AUDIO;
	}
	else if (df_file_type_has_trait(ft, DF_FILE_TRAIT_AV) && !media_unavailable)
	{
		res.kind = DF_MEDIA_PRES_VIDEO;
		res.picture = true;
	}
	else if (df_file_type_has_trait(ft, DF_FILE_TRAIT_ARCHIVE) && display->c64_media == DF_C64_MEDIA_NONE)
	{
		res.kind = DF_MEDIA_PRES_ARCHIVE;
		if (!fullscreen)
		{
			res.has_below_listing = true;
			res.scrolls = true;
		}
	}
	else if (display->c64_media != DF_C64_MEDIA_NONE || (df_file_type_has_trait(ft, DF_FILE_TRAIT_COMMODORE) &&
	                                                     (!display->c64_unlisted || df_is_c64_cartridge(ft))))
	{
		if (display->c64 != NULL)
		{
			res.kind = DF_MEDIA_PRES_C64_RUNNING;
			res.picture = true;
		}
		else if (display->c64_media != DF_C64_MEDIA_NONE ? display->c64_media == DF_C64_MEDIA_CARTRIDGE
		                                                 : df_is_c64_cartridge(ft))
		{
			res.kind = DF_MEDIA_PRES_C64_CARTRIDGE;
		}
		else
		{
			res.kind = DF_MEDIA_PRES_C64_DISK;
			res.scrolls = true;
		}
	}
	else
	{
		res.kind = DF_MEDIA_PRES_DOCUMENT;
		res.scrolls = true;
		if (has_data)
		{
			res.document_truncated = item->size > (uint64_t)1024 * 1024;
		}
	}

	(void)s;
	return res;
}

/* ---- Thumbnail LRU texture cache ----------------------------------------------------------------------------- */

static void thumb_cache_ensure_init(void)
{
	if (!state.thumb_cache_map_init)
	{
		df_hash_init(&state.thumb_cache_map);
		/* The cache outlives any one window, test or model, so its table is the process's. */
		state.thumb_cache_map.alloc = df_alloc_process();
		state.thumb_cache_map_init = true;
	}
}

static df_thumb_cache_entry hover_frame;
static const draw_textures* hover_frame_textures;
static draw_texture_ref seek_preview_texture;
static const df_image* seek_preview_image;

static void clear_seek_preview_texture(draw_textures* textures)
{
	if (textures != NULL && seek_preview_texture.generation != 0)
	{
		draw_textures_remove(textures, seek_preview_texture);
	}
	seek_preview_texture = (draw_texture_ref){0};
	df_image_release(seek_preview_image);
	seek_preview_image = NULL;
}

static void seek_preview_ready(void* ctx)
{
	ui_tooltip_refresh(ctx, 0);
}

void df_media_timeline_pointer(df_view_state* s, ui_view* view, const ui_event* event)
{
	const bool moving = event->in.input.kind == UI_IN_POINTER_MOVE;
	const int32_t percent = moving ? (int32_t)llround(100.0 * (double)event->in.input.item_fraction) : -1;
	df_display_state_load_seek_preview(s->display, s, percent, seek_preview_ready, view);
	if (!moving)
	{
		clear_seek_preview_texture(s->textures);
	}
	ui_tooltip_refresh(view, event->id);
}

uint32_t df_media_options_tooltip(const df_view_state* s, ui_reply* reply)
{
	(void)ui_reply_text(reply, df_tt(DF_T_COMMAND_PLAYBACK_MENU));
	const df_display_state* d = s ? s->display : NULL;
	int32_t number = 0;
	for (size_t i = 0; d && i < d->player_media_info.streams.count; ++i)
	{
		const df_av_stream_info* stream = df_array_at(&d->player_media_info.streams, i);
		if (stream->type != DF_AV_STREAM_AUDIO) continue;
		++number;
		if (!stream->is_playing) continue;
		char name[DF_LINE_CAP], detail[DF_LINE_CAP];
		const dd_string track = df_format_audio_stream_name(stream, number, dd_slice_of(name, sizeof name));
		(void)ui_reply_detail(reply, df_format1(df_tt(DF_T_AUDIO_TRACK_CURRENT_FMT), track,
		                                        dd_slice_of(detail, sizeof detail)));
		break;
	}
	return UI_ANSWERED;
}

uint32_t df_media_timeline_tooltip(const df_view_state* s, const ui_slider_state* slider, ui_reply* reply)
{
	const df_display_state* d = s->display;
	const ld_rectf b = slider->control.bounds;
	if (d == NULL || b.width <= 0.0f)
	{
		return UI_DEFAULT;
	}
	double duration = df_display_playback_duration(d);
	if (d->is_compare_video)
	{
		double tracks[2];
		df_display_state_compare_video_durations(d, s, tracks);
		duration = fmax(tracks[0], tracks[1]);
	}
	if (duration <= 0.0)
	{
		return UI_DEFAULT;
	}
	const double fraction = df_clamp_f64((slider->pointer_at - b.x) / b.width, 0, 1);
	char time[32];
	(void)ui_reply_text(reply, df_format_duration((int32_t)(fraction * duration), dd_slice_of(time, sizeof time)));
	ui_reply_tooltip_anchor(reply, (ld_rectf){slider->pointer_at, b.y, 1.0f, b.height});
	if (d->hover_surface != seek_preview_image)
	{
		clear_seek_preview_texture(s->textures);
		if (d->hover_surface != NULL && s->textures != NULL)
		{
			const dd_status status = draw_textures_put(s->textures, dd_image_slice_view(d->hover_surface->pixels),
			                                           &seek_preview_texture);
			if (status == DD_OK)
			{
				seek_preview_image = df_image_retain(d->hover_surface);
			}
			else
			{
				df_log(df_cs("seek preview"), dd_status_name(status));
			}
		}
	}
	if (seek_preview_image != NULL)
	{
		ui_reply_picture(reply, seek_preview_texture,
		                 (ld_size){seek_preview_image->pixels.width, seek_preview_image->pixels.height});
	}
	else if (d->seek_preview_pending)
	{
		ui_reply_pending(reply);
	}
	return UI_ANSWERED;
}

static void thumb_cache_evict_slot(draw_textures* textures, size_t slot);

void df_view_items_show_hover_frame(df_view_state* s, uint64_t key, int64_t timestamp, const df_image* frame,
                                    bool poster_changed)
{
	draw_textures* textures = s != NULL ? s->textures : NULL;
	const uint64_t previous = hover_frame.key;
	uint64_t slot = 0;
	if (poster_changed && state.thumb_cache_map_init && df_hash_get(&state.thumb_cache_map, key, &slot) && slot != 0)
	{
		thumb_cache_evict_slot(textures, (size_t)(slot - 1));
	}
	draw_texture_ref fresh = {0};
	if (frame != NULL &&
	    (textures == NULL || draw_textures_put(textures, dd_image_slice_view(frame->pixels), &fresh) != DD_OK))
	{
		return;
	}
	if (textures != NULL && textures == hover_frame_textures && hover_frame.tex.generation != 0)
	{
		draw_textures_remove(textures, hover_frame.tex);
	}
	hover_frame = (df_thumb_cache_entry){.key = key, .timestamp = timestamp, .tex = fresh};
	hover_frame_textures = frame != NULL ? textures : NULL;
	if (frame != NULL)
	{
		hover_frame.size = (ld_size){frame->pixels.width, frame->pixels.height};
	}
	if (ui_view_shown(&state.block.view))
	{
		if (previous != 0 && previous != key)
		{
			ui_changed(&state.block.view, ID_ITEMS_TILES, previous);
		}
		if (key != 0)
		{
			ui_changed(&state.block.view, ID_ITEMS_TILES, key);
		}
	}
}

/* Forgets the texture in slot, and removes it from textures when that is the table it was put in: a ref names nothing
   in another table, and may name another picture there. */
static void thumb_cache_evict_slot(draw_textures* textures, size_t slot)
{
	df_thumb_cache_entry* e = &state.thumb_cache[slot];
	if (!e->occupied)
	{
		return;
	}
	df_hash_remove(&state.thumb_cache_map, e->key);
	if (textures != NULL && textures == state.thumb_cache_textures && e->tex.generation != 0)
	{
		draw_textures_remove(textures, e->tex);
	}
	if (state.thumb_cache_bytes >= e->bytes)
	{
		state.thumb_cache_bytes -= e->bytes;
	}
	else
	{
		state.thumb_cache_bytes = 0;
	}
	memset(e, 0, sizeof *e);
}

/* Forgets every texture, removing each from textures when that is their table, and lets the table go. */
static void thumb_cache_forget_all(draw_textures* textures)
{
	for (size_t i = 0; i < DF_THUMB_CACHE_SLOTS; ++i)
	{
		thumb_cache_evict_slot(textures, i);
	}
	if (state.thumb_cache_map_init)
	{
		df_hash_clear(&state.thumb_cache_map);
	}
	state.thumb_cache_bytes = 0;
	state.thumb_cache_textures = NULL;
}

/* The texture of key's tile made from the surface version names, turned as rotated says, in textures; null when the
   cache has none there. */
static const df_thumb_cache_entry* thumb_cache_lookup(const draw_textures* textures, uint64_t key, uint64_t version,
                                                      bool rotated)
{
	if (textures == NULL || textures != state.thumb_cache_textures)
	{
		return NULL;
	}
	thumb_cache_ensure_init();
	uint64_t slot_plus_1 = 0;
	if (!df_hash_get(&state.thumb_cache_map, key, &slot_plus_1) || slot_plus_1 == 0)
	{
		return NULL;
	}
	const size_t slot = (size_t)(slot_plus_1 - 1);
	if (slot >= DF_THUMB_CACHE_SLOTS)
	{
		return NULL;
	}
	df_thumb_cache_entry* e = &state.thumb_cache[slot];
	if (!e->occupied || e->key != key || e->version != version || e->rotated != rotated ||
	    draw_textures_get(textures, e->tex) == NULL)
	{
		return NULL;
	}
	state.thumb_cache_clock += 1;
	e->last_used = state.thumb_cache_clock;
	return e;
}

/* Whether the tile of key is in the visible window, so its texture is the last to go. */
static bool thumb_cache_key_visible(uint64_t key)
{
	const df_view_state* s = state.window_model;
	const df_item* item = s != NULL ? df_listing_find(&s->listing, key) : NULL;
	return item != NULL && (item->flags & DF_ITEM_VISIBLE) != 0;
}

/* The slot to give up next: the least recently used of the textures whose tiles are out of the visible window, else
   the least recently used of all; SIZE_MAX when the cache is empty. */
static size_t thumb_cache_victim(void)
{
	size_t victim = SIZE_MAX;
	size_t oldest = SIZE_MAX;
	uint64_t victim_clock = UINT64_MAX;
	uint64_t oldest_clock = UINT64_MAX;
	for (size_t i = 0; i < DF_THUMB_CACHE_SLOTS; ++i)
	{
		const df_thumb_cache_entry* e = &state.thumb_cache[i];
		if (!e->occupied)
		{
			continue;
		}
		if (e->last_used < oldest_clock)
		{
			oldest_clock = e->last_used;
			oldest = i;
		}
		if (e->last_used < victim_clock && !thumb_cache_key_visible(e->key))
		{
			victim_clock = e->last_used;
			victim = i;
		}
	}
	return victim != SIZE_MAX ? victim : oldest;
}

/* The source sample that lands at (x, y) of a plane turned by t, cx by cy before the turn: the mapping
   draw_surface_transform makes. */
static void turned_source(draw_simple_transform t, int32_t cx, int32_t cy, int32_t x, int32_t y, int32_t* sx,
                          int32_t* sy)
{
	*sx = x;
	*sy = y;
	switch (t)
	{
	case DRAW_SIMPLE_NONE: break;
	case DRAW_SIMPLE_FLIP_H: *sx = cx - 1 - x; break;
	case DRAW_SIMPLE_ROT_180:
		*sx = cx - 1 - x;
		*sy = cy - 1 - y;
		break;
	case DRAW_SIMPLE_FLIP_V: *sy = cy - 1 - y; break;
	case DRAW_SIMPLE_TRANSPOSE:
		*sx = y;
		*sy = x;
		break;
	case DRAW_SIMPLE_ROT_90:
		*sx = cx - 1 - y;
		*sy = x;
		break;
	case DRAW_SIMPLE_TRANSVERSE:
		*sx = cx - 1 - y;
		*sy = cy - 1 - x;
		break;
	case DRAW_SIMPLE_ROT_270:
		*sx = y;
		*sy = cy - 1 - x;
		break;
	}
}

/* Turns a plane of cx by cy samples, each elem bytes, into dst, which is the plane's size turned by t. */
static void turn_plane(const uint8_t* src, ptrdiff_t src_stride, int32_t cx, int32_t cy, size_t elem,
                       draw_simple_transform t, uint8_t* dst, ptrdiff_t dst_stride)
{
	const bool swaps = draw_simple_transform_swaps(t);
	const int32_t width = swaps ? cy : cx;
	const int32_t height = swaps ? cx : cy;
	for (int32_t y = 0; y < height; ++y)
	{
		uint8_t* const row = dst + (ptrdiff_t)y * dst_stride;
		for (int32_t x = 0; x < width; ++x)
		{
			int32_t sx = 0;
			int32_t sy = 0;
			turned_source(t, cx, cy, x, y, &sx, &sy);
			memcpy(row + (size_t)x * elem, src + (ptrdiff_t)sy * src_stride + (size_t)sx * elem, elem);
		}
	}
}

/* The pixels of view turned as its orientation says, in a new upright image of its format: every plane is turned, so
   planar and grey pictures turn as packed ones do. Null when there is no turn to make or no memory for it. A turn
   keeps the chroma siting, which moves chroma by under a pixel. */
static df_image* turn_upright(const dd_image_view* view)
{
	const draw_simple_transform t = draw_orientation_transform(view->orientation);
	if (t == DRAW_SIMPLE_NONE)
	{
		return NULL;
	}
	const bool swaps = draw_simple_transform_swaps(t);
	df_image* turned = df_image_create(view->format, swaps ? view->height : view->width,
	                                   swaps ? view->width : view->height);
	if (turned == NULL)
	{
		return NULL;
	}
	const size_t elem = dd_pixel_bytes(view->format);
	turn_plane(view->pixels, view->stride, view->width, view->height, elem, t, turned->pixels.pixels,
	           turned->pixels.stride);
	if (dd_pixel_is_planar(view->format))
	{
		const uint8_t* chroma = view->chroma != NULL ? view->chroma : view->pixels + view->stride * view->height;
		const ptrdiff_t chroma_stride = view->chroma != NULL ? view->chroma_stride : view->stride;
		turn_plane(chroma, chroma_stride, (view->width + 1) / 2, (view->height + 1) / 2, elem * 2, t,
		           turned->pixels.chroma, turned->pixels.chroma_stride);
	}
	turned->limited_range = view->limited_range;
	turned->matrix = view->matrix;
	turned->siting = view->siting;
	return turned;
}

/* The size img shows at: its own, or its width and height swapped where show_rotated turns it a quarter turn. */
static ld_size thumb_upright_size(const df_image* img, bool show_rotated)
{
	const bool swaps = show_rotated && draw_simple_transform_swaps(draw_orientation_transform(img->orientation));
	return swaps ? (ld_size){img->pixels.height, img->pixels.width} : (ld_size){img->pixels.width, img->pixels.height};
}

/* Puts img into the texture table as it shows: turned upright where show_rotated asks for its orientation, and marked
   upright either way, as a renderer may refuse a texture that is not, or ignore its orientation. *size is the
   texture's. A picture that could not be turned goes in as it is stored. */
static dd_status thumb_put_upright(draw_textures* textures, const df_image* img, bool show_rotated,
                                   draw_texture_ref* out, ld_size* size)
{
	dd_image_view view = df_image_view(img);
	df_image* turned = NULL;
	if (show_rotated && draw_orientation_transform(view.orientation) != DRAW_SIMPLE_NONE)
	{
		turned = turn_upright(&view);
		if (turned != NULL)
		{
			view = df_image_view(turned);
		}
		else
		{
			df_log_once(df_cs("thumbnail texture"), df_cs("Could not turn a thumbnail upright"));
		}
	}
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	const dd_status st = draw_textures_put(textures, view, out);
	*size = (ld_size){view.width, view.height};
	df_image_release(turned);
	return st;
}

/* Makes the texture of key's tile from img, in place of any the tile had: version and rotated name the surface and the
   setting it was made from. Gives up textures of tiles out of the visible window first to stay within the budget.
   False, the tile keeping no texture, when it could not be made. */
static bool thumb_cache_insert(draw_textures* textures, uint64_t key, uint64_t version, const df_image* img,
                               bool show_rotated)
{
	if (textures == NULL || img == NULL)
	{
		return false;
	}
	thumb_cache_ensure_init();
	if (textures != state.thumb_cache_textures)
	{
		/* Another table: the textures in the last are its to free, and their refs mean nothing in this one. */
		thumb_cache_forget_all(NULL);
		state.thumb_cache_textures = textures;
	}

	uint64_t existing = 0;
	if (df_hash_get(&state.thumb_cache_map, key, &existing) && existing > 0)
	{
		thumb_cache_evict_slot(textures, (size_t)(existing - 1));
	}

	const ld_size upright = thumb_upright_size(img, show_rotated);
	size_t stride = 0;
	size_t img_bytes = 0;
	if (!dd_image_layout(img->pixels.format, upright.width, upright.height, &stride, &img_bytes))
	{
		return false;
	}

	while (state.thumb_cache_bytes + img_bytes > DF_THUMB_CACHE_BUDGET)
	{
		const size_t victim = thumb_cache_victim();
		if (victim == SIZE_MAX)
		{
			break;
		}
		thumb_cache_evict_slot(textures, victim);
	}

	size_t free_slot = SIZE_MAX;
	for (size_t i = 0; i < DF_THUMB_CACHE_SLOTS && free_slot == SIZE_MAX; ++i)
	{
		if (!state.thumb_cache[i].occupied)
		{
			free_slot = i;
		}
	}
	if (free_slot == SIZE_MAX)
	{
		free_slot = thumb_cache_victim();
		thumb_cache_evict_slot(textures, free_slot);
	}

	draw_texture_ref tex = {0, 0};
	ld_size size = {0, 0};
	const dd_status put = thumb_put_upright(textures, img, show_rotated, &tex, &size);
	if (put != DD_OK)
	{
		df_log_once(df_cs("thumbnail texture"), dd_status_name(put));
		return false;
	}
	const dd_status st = df_hash_put(&state.thumb_cache_map, key, (uint64_t)(free_slot + 1));
	if (st != DD_OK)
	{
		draw_textures_remove(textures, tex);
		df_log(df_cs("thumbnail cache"), dd_status_name(st));
		return false;
	}

	state.thumb_cache_clock += 1;
	state.thumb_cache[free_slot] = (df_thumb_cache_entry){.key = key,
	                                                      .version = version,
	                                                      .rotated = show_rotated,
	                                                      .tex = tex,
	                                                      .size = size,
	                                                      .bytes = img_bytes,
	                                                      .last_used = state.thumb_cache_clock,
	                                                      .occupied = true};
	state.thumb_cache_bytes += img_bytes;
	return true;
}

/* ---- Visible window ------------------------------------------------------------------------------------------ */

/* The window is the tiles shown and up to half as many either side, each item of it marked VISIBLE: what the index
   loads thumbnails for, what a trim keeps whatever the budget, and the textures the cache gives up last. Its keys are
   kept in the order their thumbnails are wanted - the page from its middle out, then the side the tiles scroll
   towards - so every mark it makes is one it clears when the tiles move, the view closes or the model goes. */

/* The group holding position pos of l's order, or groups.count when none does. */
static size_t group_of_position(const df_listing* l, size_t pos)
{
	size_t lo = 0;
	size_t hi = l->groups.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const df_item_group* g = (const df_item_group*)df_array_at(&l->groups, mid);
		if ((size_t)g->first + g->count > pos)
		{
			hi = mid;
		}
		else
		{
			lo = mid + 1;
		}
	}
	if (lo < l->groups.count && ((const df_item_group*)df_array_at(&l->groups, lo))->first <= pos)
	{
		return lo;
	}
	return l->groups.count;
}

/* The nearest position to pos that shows - pos itself, or the first past the collapsed groups after it, or before it
   when backwards is set - or SIZE_MAX when none does. */
static size_t shown_position(const df_listing* l, size_t pos, bool backwards)
{
	while (pos < l->order.count)
	{
		const size_t gi = group_of_position(l, pos);
		if (gi == l->groups.count)
		{
			return pos;
		}
		const df_item_group* g = (const df_item_group*)df_array_at(&l->groups, gi);
		if (!g->collapsed)
		{
			return pos;
		}
		if (backwards)
		{
			if (g->first == 0)
			{
				return SIZE_MAX;
			}
			pos = (size_t)g->first - 1;
		}
		else
		{
			pos = (size_t)g->first + g->count;
		}
	}
	return SIZE_MAX;
}

/* Readies a, an array of uint64_t, to take memory from the process's allocator: the window outlives any one test. */
static void ensure_key_array(df_array* a)
{
	if (a->stride == 0)
	{
		df_array_init(a, sizeof(uint64_t));
	}
	if (a->alloc == NULL)
	{
		a->alloc = df_alloc_process();
	}
}

/* Clears the marks the window made and empties it, keeping the range it was made for. */
static void clear_visible_window(void)
{
	const df_view_state* m = state.window_model;
	if (m != NULL)
	{
		for (size_t i = 0; i < state.visible_keys.count; ++i)
		{
			df_item* item = df_listing_find(&m->listing, *(const uint64_t*)df_array_at(&state.visible_keys, i));
			if (item != NULL)
			{
				df_item_set_visible(item, false);
			}
		}
	}
	df_array_clear(&state.visible_keys);
}

/* Adds the item at pos of l's order to the window and marks it; an item the window has no room for is not marked, so
   no mark outlives the window. */
static void window_add(const df_listing* l, uint64_t pos)
{
	df_item* item = df_listing_at_order(l, (size_t)pos);
	if (item == NULL)
	{
		return;
	}
	uint64_t* slot = (uint64_t*)df_array_push(&state.visible_keys);
	if (slot != NULL)
	{
		*slot = item->key;
		df_item_set_visible(item, true);
	}
}

static bool scratch_push(size_t pos)
{
	uint64_t* slot = (uint64_t*)df_array_push(&state.visible_scratch);
	if (slot == NULL)
	{
		return false;
	}
	*slot = pos;
	return true;
}

/* Makes the window of the tiles at positions [first, first + count) of s's order, in place of the last. */
static void update_visible_window(const df_view_state* s, size_t first, size_t count)
{
	clear_visible_window();
	ensure_key_array(&state.visible_keys);
	ensure_key_array(&state.visible_scratch);
	df_array_clear(&state.visible_scratch);
	state.window_model = s;

	const df_listing* l = &s->listing;
	const size_t total = l->order.count;
	const size_t begin = first < total ? first : total;
	const size_t end = count < total - begin ? begin + count : total;

	/* The page's shown positions, then up to half as many before it and after it, nearest first. */
	for (size_t pos = shown_position(l, begin, false); pos < end; pos = shown_position(l, pos + 1, false))
	{
		if (!scratch_push(pos))
		{
			break;
		}
	}
	const size_t n = state.visible_scratch.count;
	const size_t half = (n + 1) / 2;
	for (size_t pos = begin; state.visible_scratch.count < n + half && pos > 0;)
	{
		pos = shown_position(l, pos - 1, true);
		if (pos == SIZE_MAX || !scratch_push(pos))
		{
			break;
		}
	}
	const size_t nb = state.visible_scratch.count - n;
	for (size_t pos = shown_position(l, end, false); pos != SIZE_MAX && state.visible_scratch.count < n + nb + half;
	     pos = shown_position(l, pos + 1, false))
	{
		if (!scratch_push(pos))
		{
			break;
		}
	}
	const size_t na = state.visible_scratch.count - n - nb;

	const uint64_t* page = (const uint64_t*)state.visible_scratch.p;
	const uint64_t* before = page + n;
	const uint64_t* after = before + nb;
	const size_t mid = n / 2;
	for (size_t k = 0; k < n; ++k)
	{
		const size_t step = (k + 1) / 2;
		window_add(l, page[(k & 1u) != 0 ? mid - step : mid + step]);
	}
	if (state.scroll_direction > 0)
	{
		for (size_t i = 0; i < na; ++i)
		{
			window_add(l, after[i]);
		}
		for (size_t i = 0; i < nb; ++i)
		{
			window_add(l, before[i]);
		}
	}
	else if (state.scroll_direction < 0)
	{
		for (size_t i = 0; i < nb; ++i)
		{
			window_add(l, before[i]);
		}
		for (size_t i = 0; i < na; ++i)
		{
			window_add(l, after[i]);
		}
	}
	else
	{
		for (size_t i = 0; i < na || i < nb; ++i)
		{
			if (i < na)
			{
				window_add(l, after[i]);
			}
			if (i < nb)
			{
				window_add(l, before[i]);
			}
		}
	}
	state.range_shown = (uint32_t)n;
}

/* Drops the window, its marks and its range when s, whose listing they are in, goes. */
static void forget_visible_window(const df_view_state* s)
{
	if (state.window_model == s)
	{
		clear_visible_window();
		df_array_free(&state.visible_keys);
		df_array_free(&state.visible_scratch);
		state.window_model = NULL;
		state.range_first = 0;
		state.range_count = 0;
		state.range_shown = 0;
		state.trim_first = 0;
		state.trim_count = 0;
		state.trim_generation = 0;
		state.trim_due = false;
		state.scroll_direction = 0;
	}
}

static bool item_has_images(const df_item* item)
{
	return (item->flags & (DF_ITEM_HAS_THUMBNAIL | DF_ITEM_HAS_COVER_ART)) != 0;
}

static const df_thumb_cache_entry* gallery_thumbnail(draw_textures* textures, uint64_t key, df_tile_surface tile);

/* Whether a thumbnail is on its way to the item, or is read for it once its tile is in the window. */
static bool thumbnail_coming(const df_item* item)
{
	const uint32_t waiting = DF_THUMBNAIL_LOADING | DF_THUMBNAIL_SHELL_PENDING | DF_THUMBNAIL_SHELL_RETRY_PENDING |
	                         DF_THUMBNAIL_DB_QUERY_PENDING | DF_THUMBNAIL_DB_QUERY_IN_FLIGHT;
	const bool has = item_has_images(item);
	if (!has && (item->thumbnail_state & DF_THUMBNAIL_LOAD_FAILED) != 0)
	{
		return false;
	}
	return (item->thumbnail_state & waiting) != 0 || df_item_should_load_thumbnail(item, has) ||
	       df_item_should_load_shell_thumbnail(item, has);
}

uint32_t df_view_items_reply_thumbnail(df_view_state* s, uint64_t key, ui_reply* reply, bool hover)
{
	df_item* item = df_listing_find(&s->listing, key);
	if (item == NULL)
	{
		return UI_DEFAULT;
	}
	if (hover && hover_frame.key == item->key && hover_frame.timestamp == item->modified &&
	    s->textures == hover_frame_textures && draw_textures_get(s->textures, hover_frame.tex) != NULL)
	{
		ui_reply_picture(reply, hover_frame.tex, hover_frame.size);
		return UI_ANSWERED;
	}
	/* Only the index reads the source; this path stages a surface from the stored thumbnail. */
	const df_tile_surface tile = df_item_request_tile_surface(item);
	if (tile.surface != NULL)
	{
		const df_thumb_cache_entry* cached = gallery_thumbnail(s->textures, item->key, tile);
		if (cached != NULL)
		{
			ui_reply_picture(reply, cached->tex, cached->size);
			return UI_ANSWERED;
		}
	}
	const bool coming = tile.surface != NULL || tile.needs_stage || tile.staging || thumbnail_coming(item);
	if (coming)
	{
		ui_reply_pending(reply);
	}
	/* An Items tile still waiting for its picture stays plain; one that will never have a picture shows its type. */
	if (!hover || !coming)
	{
		ui_reply_picture_fallback_icon(reply, (uint32_t)df_item_populate_info(item).icon);
	}
	return UI_ANSWERED;
}

/* What the window still lacks, asked for again: the shell's thumbnails that were generic icons, the decodes that were
   refused - each repainting its tile as it lands - and the reads the index has not planned. */
static void retry_visible_thumbnails(df_view_state* s)
{
	if (state.window_model != s)
	{
		return;
	}
	df_item_set shell;
	df_item_set_init(&shell);
	for (size_t i = 0; i < state.visible_keys.count; ++i)
	{
		df_item* item = df_listing_find(&s->listing, *(const uint64_t*)df_array_at(&state.visible_keys, i));
		if (item == NULL)
		{
			continue;
		}
		if ((item->thumbnail_state & DF_THUMBNAIL_SHELL_RETRY_PENDING) != 0)
		{
			df_item_set_shell_thumbnail_retry_pending(item, false, false);
			if (df_item_should_load_shell_thumbnail(item, item_has_images(item)))
			{
				(void)df_item_set_add(&shell, item);
			}
		}
		if (df_item_tile_surface(item).needs_stage)
		{
			df_item_stage_thumbnail_surface(item, true);
		}
	}
	if (s->item_index != NULL)
	{
		if (!df_item_set_is_empty(&shell))
		{
			df_index_state_queue_scan_offline_thumbnails(s->item_index, &shell, true, DF_VIEW_INVALID_VIEW_REDRAW);
		}
		df_index_state_extend_visible_thumbnails(s->item_index, &state.visible_keys);
	}
	df_item_set_free(&shell);
}

void df_view_items_trim_offscreen(df_view_state* s, bool force)
{
	if (s == NULL || (!force && !state.trim_due && !df_item_thumbnails_need_trim(DF_MAX_THUMBNAIL_BYTES)))
	{
		return;
	}
	/* The range is kept only in the listing it was reported for. */
	const bool ours = state.window_model == s;
	df_thumb_keep keep = {.listing = &s->listing,
	                      .first = ours ? state.range_first : 0,
	                      .count = ours ? state.range_count : 0};
	if (s->display != NULL)
	{
		keep.display_keys[0] = s->display->item1_key;
		keep.display_keys[1] = s->display->item2_key;
	}
	(void)df_item_trim_thumbnails(&keep, DF_MAX_THUMBNAIL_BYTES);
	state.trim_first = keep.first;
	state.trim_count = keep.count;
	state.trim_generation = s->listing.generation;
	state.trim_due = false;
}

uint32_t df_view_items_tiles_id_for_tests(void)
{
	return ID_ITEMS_TILES;
}

/* ---- Background search notice -------------------------------------------------------------------------------- */

static void notice_result_release(void* block)
{
	df_notice_result* res = (df_notice_result*)block;
	dd_free(df_alloc(), res, sizeof *res);
}

static void notice_ui_complete(void* block)
{
	df_notice_result* res = (df_notice_result*)block;

	if (ui_view_shown(&state.block.view) && state.block.view.generation == res->view_generation &&
	    res->request_id == state.notice_request)
	{
		state.notice_facts = res->facts;
		state.has_notice_facts = true;
		df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE);
	}
	notice_result_release(res);
}

static void notice_task_release(void* block)
{
	df_notice_task* task = (df_notice_task*)block;
	dd_free(df_alloc(), task, sizeof *task);
}

static void notice_worker(void* block)
{
	df_notice_task* task = (df_notice_task*)block;

	if (!df_cancelled(&state.notice_cancel, task->cancel_gen))
	{
		const df_search_notice_facts facts = df_find_search_notice_facts(task->index, &task->search,
		                                                                 task->listed_nothing, task->reading,
		                                                                 df_text_of(dd_view_of(task->language,
		                                                                                       sizeof task->language)),
		                                                                 &state.notice_cancel, task->cancel_gen);

		if (!df_cancelled(&state.notice_cancel, task->cancel_gen))
		{
			df_notice_result* res = (df_notice_result*)dd_alloc(df_alloc(), sizeof *res);
			if (res != NULL)
			{
				res->request_id = task->request_id;
				res->view_generation = task->view_generation;
				res->facts = facts;
				/* Refused, the facts are released: the search shows no notice for them. */
				(void)df_ui_post_owned(notice_ui_complete, res, notice_result_release);
			}
		}
	}

	notice_task_release(task);
}

static void ask_search_notice(struct df_index_state* index, const df_search* search, bool listed_nothing, bool reading)
{
	const uint32_t cancel_gen = df_cancel_begin(&state.notice_cancel);
	if (index == NULL || !df_search_notice_needs_facts(search, listed_nothing))
	{
		return;
	}

	df_notice_task* task = (df_notice_task*)dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		return;
	}
	memset(task, 0, sizeof *task);
	task->index = index;
	task->request_id = state.notice_request;
	task->view_generation = state.block.view.generation;
	task->search = *search;
	task->listed_nothing = listed_nothing;
	task->reading = reading;
	df_text_copy(dd_slice_of(task->language, sizeof task->language),
	             df_text_of(dd_view_of(df_setting()->language, sizeof df_setting()->language)));
	task->cancel_gen = cancel_gen;

	/* Refused, the task is released: no notice is computed for the search. */
	(void)df_async_post_owned(DF_QUEUE_QUERY, notice_worker, task, notice_task_release);
}

/* ---- Binding listing to UI_TILES ----------------------------------------------------------------------------- */

void df_view_items_unbind_listing(const df_view_state* s)
{
	df_view_media_unbind_listing(s);
	/* Keyed on the state bound, not state.model: a model can change without a rebind, and the old one's listing must
	   still be let go before it is cleared or freed. */
	if (s != NULL && state.bound_model == s)
	{
		ui_unbind(&state.block.view, ID_ITEMS_TILES);
		state.bound_model = NULL;
		state.staged_item = 0;
		state.minimap_pending_item = 0;
		state.minimap_picture_ready = false;
	}
}

typedef enum gallery_action
{
	GALLERY_REFINE,
	GALLERY_NEW_FOLDER,
	GALLERY_RECURSIVE,
	GALLERY_COLUMNS,
	GALLERY_DETAILS,
	GALLERY_ACTIONS
} gallery_action;

static uint64_t gallery_group_key(df_group_by order, const df_group_key* k)
{
	uint64_t h = df_hash_combine((uint64_t)order, k->type);
	h = df_hash_combine(h, (uint32_t)k->order1);
	h = df_hash_combine(h, (uint32_t)k->order2);
	h = df_hash_combine(h, (uint32_t)k->order3);
	h = df_hash_combine(h, df_hash_string_nocase(k->text1));
	h = df_hash_combine(h, df_hash_string_nocase(k->text2));
	return df_hash_combine(h, df_hash_string_nocase(k->text3));
}

static uint64_t gallery_action_key(uint64_t group, gallery_action action)
{
	const uint64_t key = df_hash_combine(group, (uint64_t)action + 1u);
	return key != 0 ? key : UINT64_MAX;
}

/* A heading has fewer places than there are actions, though no group offers more than fit. */
static void gallery_add_action(ui_section* sec, gallery_action action, dd_string name, uint32_t icon, uint32_t flags)
{
	uint32_t slot = 0;
	while (slot < UI_SECTION_ACTIONS && sec->actions[slot].key != 0)
	{
		++slot;
	}
	LD_CHECK(slot < UI_SECTION_ACTIONS);
	sec->actions[slot] = (ui_section_action){.key = gallery_action_key(sec->key, action),
	                                         .name = name,
	                                         .icon = icon,
	                                         .flags = flags};
}

static dd_string gallery_heading_title(df_view_state* s, const df_item_group* g, df_group_by order)
{
	const df_group_key* k = &g->key;
	if (k->type != DF_GROUP_KEY_GROUPED_VALUE)
	{
		return g->title.len != 0 ? g->title : df_tt(DF_T_GROUP_TITLE_ITEMS);
	}
	uint8_t buf[DF_LINE_CAP];
	ld_string_buf title = ld_string_buf_make(dd_slice_of(buf, sizeof buf));
	if (df_is_date_group_order(order))
	{
		if (k->order1 == 0 || k->order1 == 1)
		{
			return df_tt(k->order1 == 0 ? DF_T_GROUP_TITLE_TODAY : DF_T_GROUP_TITLE_YESTERDAY);
		}
		ld_string_buf_add(&title, txt_month_short_name(df_words(), 100 - k->order2, true));
		ld_string_buf_add(&title, df_cs(" "));
		ld_string_buf_add_u64(&title, (uint32_t)(3000 - k->order1));
	}
	else if (order == DF_GROUP_BY_LOCATION || order == DF_GROUP_BY_CAMERA || order == DF_GROUP_BY_ALBUM_SHOW ||
	         order == DF_GROUP_BY_RESOLUTION)
	{
		const dd_string parts[] = {k->text1, k->text2, k->text3};
		for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
		{
			if (parts[i].len != 0)
			{
				if (ld_string_buf_text(&title).len != 0)
				{
					ld_string_buf_add(&title, df_cs(order == DF_GROUP_BY_RESOLUTION ? ":" : " / "));
				}
				ld_string_buf_add(&title, parts[i]);
			}
		}
		if (order == DF_GROUP_BY_ALBUM_SHOW && k->order3 > 0)
		{
			ld_string_buf_add(&title, df_cs(" / "));
			ld_string_buf_add(&title, df_tt(DF_T_PROP_NAME_SEASON));
			ld_string_buf_add(&title, df_cs(" "));
			ld_string_buf_add_u64(&title, (uint32_t)k->order3);
		}
	}
	else if (order == DF_GROUP_BY_RATING_LABEL)
	{
		const df_item* item = df_listing_at_order(&s->listing, g->first);
		if (item != NULL && item->rating != 0)
		{
			if (item->rating < 0)
			{
				ld_string_buf_add(&title, df_tt(DF_T_COMMAND_RATE_REJECTED));
			}
			else
			{
				for (int32_t i = 0; i < item->rating && i < 5; ++i)
				{
					ld_string_buf_add(&title, dd_string_cstr("\xE2\x98\x85"));
				}
			}
		}
		if (k->text1.len != 0)
		{
			if (ld_string_buf_text(&title).len != 0)
			{
				ld_string_buf_add(&title, df_cs(" / "));
			}
			ld_string_buf_add(&title, k->text1);
		}
	}
	else if (order == DF_GROUP_BY_SHUFFLE)
	{
		return df_tt(DF_T_GROUP_TITLE_SHUFFLE);
	}
	else if (order == DF_GROUP_BY_SIZE && g->scroll_text.len != 0)
	{
		return g->scroll_text;
	}
	const dd_string result = ld_string_buf_text(&title);
	return result.len != 0 ? df_intern(result) : (g->title.len != 0 ? g->title : df_tt(DF_T_GROUP_TITLE_ITEMS));
}

static bool gallery_can_refine(df_group_by order, const df_group_key* k)
{
	if (k->type == DF_GROUP_KEY_GROUPED_NO_VALUE)
	{
		return order == DF_GROUP_BY_EXTENSION || order == DF_GROUP_BY_LOCATION || order == DF_GROUP_BY_RATING_LABEL ||
		       order == DF_GROUP_BY_CAMERA;
	}
	if (k->type != DF_GROUP_KEY_GROUPED_VALUE)
	{
		return false;
	}
	return df_is_date_group_order(order) || order == DF_GROUP_BY_EXTENSION || order == DF_GROUP_BY_LOCATION ||
	       order == DF_GROUP_BY_RATING_LABEL || order == DF_GROUP_BY_CAMERA || order == DF_GROUP_BY_ALBUM_SHOW ||
	       order == DF_GROUP_BY_YEAR || (order == DF_GROUP_BY_FOLDER && k->text1.len != 0);
}

static dd_status gallery_refine(df_view_state* s, const df_item_group* g, df_search* out)
{
	const df_group_by order = df_view_state_effective_group_order(s);
	const df_group_key* k = &g->key;
	*out = s->search;
	if (k->type == DF_GROUP_KEY_GROUPED_NO_VALUE)
	{
		if (order == DF_GROUP_BY_EXTENSION)
		{
			return df_search_add_without_extension(out);
		}
		if (order == DF_GROUP_BY_LOCATION)
		{
			return df_search_add_without_type(out, DF_PROP_LOCATION_COUNTRY);
		}
		if (order == DF_GROUP_BY_RATING_LABEL)
		{
			return df_search_add_without_type(out, DF_PROP_RATING);
		}
		return order == DF_GROUP_BY_CAMERA ? df_search_add_without_type(out, DF_PROP_CAMERA_MODEL) : DD_UNSUPPORTED;
	}
	if (df_is_date_group_order(order))
	{
		const df_date_parts_prop target = order == DF_GROUP_BY_DATE_CREATED    ? DF_DATE_PARTS_CREATED
		                                  : order == DF_GROUP_BY_DATE_MODIFIED ? DF_DATE_PARTS_MODIFIED
		                                                                       : DF_DATE_PARTS_ORIGINAL;
		if (k->order1 <= 1)
		{
			const uint32_t today = df_local_today_days();
			const txt_day day = txt_date_to_day(txt_date_from_days(today - (uint32_t)k->order1));
			return df_search_add_day(out, day.day, day.month, day.year, target);
		}
		return df_search_add_day(out, 0, 100 - k->order2, 3000 - k->order1, target);
	}
	dd_status st = DD_OK;
	switch (order)
	{
	case DF_GROUP_BY_EXTENSION: return df_search_add_extension(out, k->text1);
	case DF_GROUP_BY_FOLDER: df_search_init(out); return df_search_add_selector_text(out, k->text1);
	case DF_GROUP_BY_LOCATION:
		if (k->text3.len != 0)
		{
			st = df_search_add_location_name(out, k->text3, DF_LOCATION_LEVEL_PLACE);
		}
		if (st == DD_OK && k->text2.len != 0)
		{
			st = df_search_add_location_name(out, k->text2, DF_LOCATION_LEVEL_STATE);
		}
		if (st == DD_OK && k->text1.len != 0)
		{
			st = df_search_add_location_name(out, k->text1, DF_LOCATION_LEVEL_COUNTRY);
		}
		return st;
	case DF_GROUP_BY_RATING_LABEL:
		if (k->order1 != 0)
		{
			const df_item* item = df_listing_at_order(&s->listing, g->first);
			if (item == NULL)
			{
				return DD_NOT_FOUND;
			}
			st = df_search_add_prop_int(out, DF_PROP_RATING, item->rating);
		}
		return st == DD_OK && k->text1.len != 0 ? df_search_add_prop_text(out, DF_PROP_LABEL, k->text1) : st;
	case DF_GROUP_BY_CAMERA:
		st = df_search_add_prop_text(out, DF_PROP_CAMERA_MANUFACTURER, k->text1);
		return st == DD_OK && k->text2.len != 0 ? df_search_add_prop_text(out, DF_PROP_CAMERA_MODEL, k->text2) : st;
	case DF_GROUP_BY_ALBUM_SHOW:
		if (k->text1.len != 0)
		{
			st = df_search_add_prop_text(out, k->text1_prop_type, k->text1);
		}
		if (st == DD_OK && k->order3 != 0)
		{
			st = df_search_add_prop_int(out, DF_PROP_SEASON, k->order3);
		}
		return st == DD_OK && k->text2.len != 0 ? df_search_add_prop_text(out, DF_PROP_ALBUM, k->text2) : st;
	case DF_GROUP_BY_YEAR: return df_search_add_prop_int(out, DF_PROP_YEAR, k->order1 < 0 ? -k->order1 : k->order1);
	case DF_GROUP_BY_FILE_TYPE:
	case DF_GROUP_BY_SHUFFLE:
	case DF_GROUP_BY_SIZE:
	case DF_GROUP_BY_DATE_CREATED:
	case DF_GROUP_BY_DATE_MODIFIED:
	case DF_GROUP_BY_DATE_ORIGINAL:
	case DF_GROUP_BY_RESOLUTION:
	case DF_GROUP_BY_PRESENCE:
	case DF_GROUP_BY_ASPECT_RATIO:
	case DF_GROUP_BY_RELATED:
	case DF_GROUP_BY_ARTIST:
	case DF_GROUP_BY_GENRE: break;
	}
	return DD_UNSUPPORTED;
}

static const ui_section_action* gallery_find_action(uint64_t key, size_t* group, gallery_action* action)
{
	for (size_t i = 0; key != 0 && i < state.sections.count; ++i)
	{
		const ui_section* sec = (const ui_section*)df_array_at(&state.sections, i);
		for (uint32_t j = 0; j < UI_SECTION_ACTIONS; ++j)
		{
			if (sec->actions[j].key != key)
			{
				continue;
			}
			for (uint32_t a = 0; a < GALLERY_ACTIONS; ++a)
			{
				if (gallery_action_key(sec->key, (gallery_action)a) == key)
				{
					*group = i;
					*action = (gallery_action)a;
					return &sec->actions[j];
				}
			}
		}
	}
	return NULL;
}

/* Takes the columns the section's items can show as the next menu's; false where there is nothing to choose. */
static bool set_detail_menu(size_t section)
{
	size_t band_index = 0;
	for (size_t i = 0; i < section; ++i)
	{
		band_index += ((const ui_section*)df_array_at(&state.sections, i))->details != NULL;
	}
	if (((const ui_section*)df_array_at(&state.sections, section))->details == NULL)
	{
		return false;
	}
	const df_gallery_detail_band* band = df_array_at(&state.detail_bands, band_index);
	state.detail_menu_columns = band->available & ~df_detail_column_bit(DF_DETAIL_COLUMN_TITLE);
	state.detail_menu_types = band->types;
	state.detail_menu_forced = band->forced;
	++state.detail_menu_generation;
	return state.detail_menu_columns != 0;
}

static void show_detail_menu(ui_view* view, ld_pointf at)
{
	const dd_status result = ui_menu_show(view, DF_MENU_COMMANDS, ID_ITEMS_TILES, DF_TOGGLE_DETAIL_COLUMN, at);
	if (result != DD_OK) df_log(df_cs("details columns"), dd_status_name(result));
}

static bool gallery_press(ui_view* view, df_view_state* s, const ui_event* e)
{
	const uint64_t key = e->item;
	size_t group_index;
	gallery_action action;
	if (gallery_find_action(key, &group_index, &action) == NULL || group_index >= s->listing.groups.count)
	{
		return false;
	}
	df_item_group* g = (df_item_group*)df_array_at(&s->listing.groups, group_index);
	switch (action)
	{
	case GALLERY_REFINE:
	{
		const dd_allocator* alloc = df_alloc();
		df_search* search = dd_alloc(alloc, sizeof *search);
		const dd_status st = search != NULL ? gallery_refine(s, g, search) : DD_NO_MEMORY;
		if (st == DD_OK)
		{
			df_view_state_open(s, search, (dd_view_string){0});
		}
		else
		{
			df_log(df_cs("gallery search"), dd_status_name(st));
		}
		dd_free(alloc, search, sizeof *search);
		break;
	}
	case GALLERY_NEW_FOLDER:
	case GALLERY_RECURSIVE:
	{
		const df_command cmd = action == GALLERY_NEW_FOLDER ? DF_CMD_TOOL_NEW_FOLDER : DF_CMD_BROWSE_RECURSIVE;
		if (df_command_enabled(cmd))
		{
			df_frame_invoke(cmd);
		}
		break;
	}
	case GALLERY_COLUMNS:
		if (set_detail_menu(group_index))
		{
			show_detail_menu(view, e->in.point);
		}
		break;
	case GALLERY_ACTIONS: break;
	case GALLERY_DETAILS:
	{
		const df_item_group_display display = g->display == DF_ITEM_GROUP_DISPLAY_DETAIL ? DF_ITEM_GROUP_DISPLAY_ICONS
		                                                                                 : DF_ITEM_GROUP_DISPLAY_DETAIL;
		const dd_status st = df_view_state_set_group_display(s, g, display);
		if (st == DD_OK)
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE | DF_VIEW_INVALID_COMMAND_STATE);
		}
		else
		{
			df_log(df_cs("gallery display"), dd_status_name(st));
		}
		break;
	}
	}
	return true;
}

static void sync_gallery_rename(const df_view_state* s)
{
	/* With several selected, let F2 reach the app's pattern-rename command instead of editing the focused row. */
	if (s->selected.items.count > 1)
	{
		state.block.tiles.control.flags |= UI_READ_ONLY;
	}
	else
	{
		state.block.tiles.control.flags &= ~(uint32_t)UI_READ_ONLY;
	}
}

static uint16_t gallery_detail_width(const df_detail_group_choice* choice, df_detail_column column)
{
	return choice != NULL ? (uint16_t)df_clamp_f64(round(choice->widths[column]), 0, UINT16_MAX) : 0;
}

static bool has_dimensions(const df_item* item, const df_item_display_info* info)
{
	/* A song's are its cover's. */
	return info->dimensions.width > 0 && info->dimensions.height > 0 &&
	       df_item_detail_type(item) != DF_DETAIL_TYPE_AUDIO;
}

static uint32_t gallery_available_columns(const df_view_state* s, const df_item_group* group, uint32_t* types)
{
	*types = 0;
	uint32_t available = df_detail_column_bit(DF_DETAIL_COLUMN_TITLE);
	const bool related = df_search_has_related(&s->search);
	for (size_t i = 0; i < group->count; ++i)
	{
		const df_item* item = df_listing_at_order(&s->listing, group->first + i);
		if (item == NULL) continue;
		const df_item_display_info info = df_item_populate_info(item);
		*types |= UINT32_C(1) << df_item_detail_type(item);
		if (info.track > 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_TRACK);
		if (info.episode.len != 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_EPISODE);
		if (info.year > 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_YEAR);
		if (info.rating < 0 || info.label.len != 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_FLAG);
		if (!related && df_can_show_duplicates(&info)) available |= df_detail_column_bit(DF_DETAIL_COLUMN_PRESENCE);
		if (info.sidecars > 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_SIDECARS);
		if (info.items > 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_ITEMS);
		if (info.duration > 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_DURATION);
		if (info.size > 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_FILE_SIZE);
		if (info.bitrate.len != 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_BITRATE);
		if (has_dimensions(item, &info)) available |= df_detail_column_bit(DF_DETAIL_COLUMN_DIMENSIONS);
		if (info.pixel_format.len != 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_PIXEL_FORMAT);
		if (info.audio_sample_rate > 0) available |= df_detail_column_bit(DF_DETAIL_COLUMN_AUDIO_SAMPLE_RATE);
		if (df_date_is_valid(s->group_order == DF_GROUP_BY_DATE_CREATED ? info.file_created : info.created))
			available |= df_detail_column_bit(DF_DETAIL_COLUMN_CREATED);
		if (df_date_is_valid(info.modified)) available |= df_detail_column_bit(DF_DETAIL_COLUMN_MODIFIED);
	}
	return available;
}

static void set_gallery_detail_band(df_gallery_detail_band* band, uint64_t group, const df_detail_group_choice* choice,
                                    uint32_t shown)
{
	band->spec = (ui_tiles_details){.columns = band->columns, .flags = UI_TILES_DETAILS_PINNED};
	for (int32_t i = DF_DETAIL_COLUMN_TRACK; i < DF_DETAIL_COLUMN_COUNT; ++i)
	{
		const df_detail_column column = (df_detail_column)i;
		if ((shown & df_detail_column_bit(column)) == 0) continue;
		const bool name = column == DF_DETAIL_COLUMN_TITLE;
		ui_tiles_detail_column* desc = &band->columns[band->spec.count++];
		desc->field = DF_GALLERY_COLUMN_BASE + (uint32_t)i;
		desc->min_width = name ? DF_GALLERY_NAME_MIN_WIDTH : 24;
		desc->children = name ? 2 : 1;
		desc->flags = UI_TILES_DETAIL_SORT | (name ? UI_TILES_DETAIL_FILL : UI_TILES_DETAIL_RESIZE);
		if (column >= DF_DETAIL_COLUMN_PRESENCE && column != DF_DETAIL_COLUMN_PIXEL_FORMAT)
			desc->flags |= UI_TILES_DETAIL_FIRST_DESCENDING;
		const uint64_t key = df_hash_combine(group, UINT64_C(0x44455441494c0000) + desc->field);
		desc->key = key != 0 ? key : UINT64_MAX;
		if ((desc->flags & UI_TILES_DETAIL_RESIZE) != 0)
		{
			desc->width = gallery_detail_width(choice, column);
		}
		if (choice != NULL && choice->sort_column == (int32_t)column)
		{
			band->spec.sort_field = desc->field;
			band->spec.descending = !choice->ascending;
		}
	}
}

static bool gallery_has_titles(const df_view_state* s, const df_item_group* group)
{
	for (size_t i = 0; i < group->count; ++i)
	{
		const df_item* item = df_listing_at_order(&s->listing, group->first + i);
		if (item != NULL && item->title.len != 0)
		{
			return true;
		}
	}
	return false;
}

/* The row and its heading must name the same consecutive children. Build both from the visible fields. */
static dd_status add_gallery_template(const ui_tiles_details* details, bool stacked)
{
	ui_def rows[DF_GALLERY_DETAIL_COLUMNS + 4] = {{.kind = UI_ROW, .gap = 8, .align = UI_ALIGN_CENTRE}};
	uint32_t count = 1;
	for (uint32_t i = 0; i < details->count; ++i)
	{
		const ui_tiles_detail_column* col = &details->columns[i];
		if ((col->flags & UI_TILES_DETAIL_FILL) != 0)
		{
			rows[count++] = (ui_def){.kind = UI_ICON, .field = DF_GALLERY_ICON_FIELD, .width = 24};
			if (stacked)
			{
				rows[count++] = (ui_def){.kind = UI_COLUMN,
				                         .children = 2,
				                         .grow = 1,
				                         .align = UI_ALIGN_STRETCH | UI_JUSTIFY_CENTRE};
				rows[count++] = (ui_def){.kind = UI_LABEL, .field = DF_GALLERY_CAPTION_FIELD};
				rows[count++] = (ui_def){.kind = UI_LABEL, .field = DF_GALLERY_TITLE_FIELD};
				continue;
			}
			rows[count++] = (ui_def){.kind = UI_LABEL, .field = DF_GALLERY_TITLE_FIELD, .grow = 1};
		}
		else
		{
			const bool right = (items_fields[col->field - 1].flags & UI_FIELD_RIGHT) != 0;
			rows[count++] = (ui_def){.kind = UI_LABEL,
			                         .field = (uint16_t)col->field,
			                         .style = UI_TEXT_MUTED,
			                         .align = right ? UI_JUSTIFY_END : UI_JUSTIFY_CENTRE};
		}
	}
	rows[0].children = (uint16_t)(count - (stacked ? 3 : 1));
	ui_template* t = df_array_push(&state.gallery_templates);
	if (t == NULL) return DD_NO_MEMORY;
	*t = (ui_template){.count = count, .height = stacked ? DF_GALLERY_DETAIL_ROW_STACKED : DF_GALLERY_DETAIL_ROW};
	return df_array_append(&state.detail_rows, dd_view_of(rows, count * sizeof rows[0]));
}

static float gallery_zoom(void)
{
	/* The 100-DIP tile template makes zoom the nominal row height, including the gallery's padding. */
	return (float)df_settings_item_scale_dimension(df_setting()) + 4.0f;
}

void df_view_items_sync_thumbnail_size(void)
{
	const float zoom = gallery_zoom();
	if (state.block.tiles.zoom != zoom)
	{
		state.block.tiles.zoom = zoom;
		ui_update(&state.block.view, ID_ITEMS_TILES);
	}
}

static void bind_gallery_listing(df_view_state* s)
{
	state.block.tiles.zoom = gallery_zoom();
	state.block.tiles.minimap = UI_TILES_MINIMAP_ADAPTIVE;

	ui_binding b = {.fields = items_fields,
	                .field_count = sizeof items_fields / sizeof items_fields[0],
	                .records = s->listing.items.p,
	                .count = (uint32_t)s->listing.items.count,
	                .stride = sizeof(df_item),
	                .order = (const uint32_t*)s->listing.order.p,
	                .order_count = (uint32_t)s->listing.order.count,
	                .sections = (const ui_section*)state.sections.p,
	                .section_count = (uint32_t)state.sections.count,
	                .templates = (const ui_template*)state.gallery_templates.p,
	                .template_count = (uint32_t)state.gallery_templates.count,
	                .generation = (uint32_t)s->listing.generation,
	                .tags = {df_array_tag(&s->listing.items), df_array_tag(&s->listing.order),
	                         df_array_tag(&state.sections)}};
	state.block.tiles.items.focus = s->focus_key;
	state.block.tiles.items.anchor = s->selection_anchor_key;
	sync_gallery_rename(s);
	state.block.tiles.gallery_selection = true;
	state.block.tiles.selection_pin_icon = DF_ICON_PINNED;
	state.block.tiles.stop_at_ends = df_setting()->stop_at_ends;
	state.block.tiles.selection_pin = s->pin_item_key;
	const dd_status st = ui_bind(&state.block.view, ID_ITEMS_TILES, b);
	state.bound_model = st == DD_OK ? s : NULL;
	if (st != DD_OK)
	{
		df_log(df_cs("gallery binding"), dd_status_name(st));
	}
}

static uint32_t gallery_color(const df_item* item)
{
	const df_file_group_ref group = item->ft != NULL ? item->ft->group : NULL;
	if (df_item_is_folder(item) || group == &df_file_group_folder)
	{
		return UINT32_C(0xFF54D9FF);
	}
	if (group == &df_file_group_photo)
	{
		return UINT32_C(0xFF94DC80);
	}
	if (group == &df_file_group_video)
	{
		return UINT32_C(0xFFFFB877);
	}
	if (group == &df_file_group_audio)
	{
		return UINT32_C(0xFFFF9FD2);
	}
	return UINT32_C(0xFFCCCCCC);
}

static uint32_t gallery_type_icon(const df_item* item)
{
	if (df_item_is_folder(item))
	{
		return df_item_populate_info(item).icon;
	}
	return (uint32_t)(df_item_is_link(item) ? DF_ICON_DOCUMENT
	                  : item->ft != NULL    ? item->ft->icon
	                                        : df_file_type_other.icon);
}

static void highlight_large_files(const df_listing* listing, const df_item_group* group)
{
	uint64_t smallest = UINT64_MAX;
	uint64_t largest = 0;
	const size_t end = (size_t)group->first + group->count;
	for (size_t i = group->first; i < end; ++i)
	{
		const df_item* item = df_listing_at_order(listing, i);
		if (item != NULL && !df_item_is_folder(item))
		{
			smallest = item->size < smallest ? item->size : smallest;
			largest = item->size > largest ? item->size : largest;
		}
	}
	if (smallest >= largest)
	{
		return;
	}
	const draw_color yellow = draw_color_rgba8(255, 230, 64, 255);
	for (size_t i = group->first; i < end; ++i)
	{
		df_item* item = df_listing_at_order(listing, i);
		if (item != NULL && !df_item_is_folder(item) && item->size > smallest)
		{
			const float rank = (float)((double)(item->size - smallest) / (double)(largest - smallest));
			const draw_color base = draw_color_from_color32(item->gallery_color);
			item->gallery_color = draw_color_to_color32(draw_color_lerp(base, yellow, 0.7f * rank));
		}
	}
}

static void rebuild_sections_and_bind(df_view_state* s)
{
	df_view_items_unbind_listing(s);
	if (state.sections.stride == 0)
	{
		df_array_init(&state.sections, sizeof(ui_section));
		state.sections.alloc = df_alloc_process();
		df_array_init(&state.detail_bands, sizeof(df_gallery_detail_band));
		state.detail_bands.alloc = df_alloc_process();
		df_array_init(&state.gallery_templates, sizeof(ui_template));
		state.gallery_templates.alloc = df_alloc_process();
		df_array_init(&state.detail_rows, sizeof(ui_def));
		state.detail_rows.alloc = df_alloc_process();
	}
	df_array_clear(&state.sections);
	df_array_clear(&state.detail_bands);
	df_array_clear(&state.gallery_templates);
	df_array_clear(&state.detail_rows);
	ui_template* tiles = df_array_push(&state.gallery_templates);
	if (tiles == NULL)
	{
		df_log(df_cs("gallery template"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	*tiles = (ui_template){gallery_tile_rows, 2, 100, 100};

	const size_t group_count = s->listing.groups.count;
	size_t detail_count = 0;
	for (size_t i = 0; i < group_count; ++i)
	{
		const df_item_group* g = df_array_at(&s->listing.groups, i);
		detail_count += g->display == DF_ITEM_GROUP_DISPLAY_DETAIL;
	}
	/* A later push must not move a band after a section has taken its address. */
	const dd_status reserve = df_array_reserve(&state.detail_bands, detail_count);
	if (reserve != DD_OK)
	{
		df_log(df_cs("gallery detail bands"), dd_status_name(reserve));
		return;
	}
	const df_group_by order = df_view_state_effective_group_order(s);
	uint32_t forced = 0;
	if (order == DF_GROUP_BY_DATE_MODIFIED) forced = df_detail_column_bit(DF_DETAIL_COLUMN_MODIFIED);
	if (order == DF_GROUP_BY_DATE_CREATED || order == DF_GROUP_BY_DATE_ORIGINAL)
		forced = df_detail_column_bit(DF_DETAIL_COLUMN_CREATED);
	uint32_t previous = 0;
	bool previous_stacked = false;
	for (size_t i = 0; i < group_count; ++i)
	{
		const df_item_group* g = (const df_item_group*)df_array_at(&s->listing.groups, i);
		ui_section* sec = (ui_section*)df_array_push(&state.sections);
		if (sec == NULL)
		{
			df_log(df_cs("gallery sections"), dd_status_name(DD_NO_MEMORY));
			return;
		}
		memset(sec, 0, sizeof *sec);
		sec->first = g->first;
		sec->count = g->count;
		sec->title = gallery_heading_title(s, g, order);
		sec->icon = g->icon;
		sec->flags = UI_SECTION_STATIC_HEADING | (g->collapsed ? UI_SECTION_COLLAPSED : 0u);
		const uint64_t group = gallery_group_key(order, &g->key);
		sec->key = group != 0 ? group : UINT64_MAX;
		const bool detail = g->display == DF_ITEM_GROUP_DISPLAY_DETAIL;
		bool columns = false;
		if (detail)
		{
			df_gallery_detail_band* band = df_array_push(&state.detail_bands);
			if (band == NULL)
			{
				df_log(df_cs("gallery detail band"), dd_status_name(DD_NO_MEMORY));
				return;
			}
			band->available = gallery_available_columns(s, g, &band->types);
			band->forced = forced;
			const uint32_t shown = band->available & (df_shown_detail_columns(band->types) | forced);
			set_gallery_detail_band(band, sec->key, df_view_state_detail_choice(s, &g->key), shown);
			const bool stacked = gallery_has_titles(s, g);
			if (shown != previous || stacked != previous_stacked)
			{
				const dd_status result = add_gallery_template(&band->spec, stacked);
				if (result != DD_OK)
				{
					df_log(df_cs("gallery detail template"), dd_status_name(result));
					return;
				}
				previous = shown;
				previous_stacked = stacked;
			}
			sec->detail_template = (uint32_t)state.gallery_templates.count;
			sec->details = &band->spec;
			columns = (band->available & ~df_detail_column_bit(DF_DETAIL_COLUMN_TITLE)) != 0;
		}
		if (gallery_can_refine(order, &g->key))
		{
			gallery_add_action(sec, GALLERY_REFINE, sec->title, 0, 0);
		}
		if (g->key.type == DF_GROUP_KEY_FOLDER)
		{
			gallery_add_action(sec, GALLERY_NEW_FOLDER, df_command_text(DF_CMD_TOOL_NEW_FOLDER), DF_ICON_NEW_FOLDER, 0);
			gallery_add_action(sec, GALLERY_RECURSIVE, df_command_text(DF_CMD_BROWSE_RECURSIVE), DF_ICON_RECURSIVE,
			                   UI_SECTION_ACTION_CHECKABLE |
			                       (df_search_has_recursive_selector(&s->search) ? UI_SECTION_ACTION_CHECKED : 0));
		}
		if (columns)
		{
			gallery_add_action(sec, GALLERY_COLUMNS, df_tt(DF_T_DETAIL_COLUMNS_TITLE), DF_ICON_MEDIA_OPTIONS, 0);
		}
		gallery_add_action(sec, GALLERY_DETAILS, df_tt(DF_T_COMMAND_TOGGLE_DETAILS),
		                   detail ? DF_ICON_PHOTO : DF_ICON_DETAILS,
		                   UI_SECTION_ACTION_CHECKABLE | (detail ? UI_SECTION_ACTION_CHECKED : 0));
	}

	/* Only now are all the definitions at their final addresses. */
	size_t first = 0;
	for (size_t i = 1; i < state.gallery_templates.count; ++i)
	{
		ui_template* t = df_array_at(&state.gallery_templates, i);
		t->def = df_array_at(&state.detail_rows, first);
		first += t->count;
	}
	const bool show_rotated = df_setting()->show_rotated;
	for (size_t i = 0; i < s->listing.items.count; ++i)
	{
		df_item* item = (df_item*)df_array_at(&s->listing.items, i);
		item->gallery_color = gallery_color(item);
		item->type_icon = gallery_type_icon(item);
		if ((item->flags & DF_ITEM_LAYOUT_ASPECT_KNOWN) != 0 && item->width > 0 && item->height > 0)
		{
			const bool swaps = show_rotated && dd_orientation_swaps_axes((dd_orientation)item->orientation);
			item->layout_width = swaps ? item->height : item->width;
			item->layout_height = swaps ? item->width : item->height;
		}
		else
		{
			item->layout_width = 0;
			item->layout_height = 0;
		}
	}
	if (df_setting()->highlight_large_items)
	{
		for (size_t i = 0; i < group_count; ++i)
		{
			highlight_large_files(&s->listing, df_array_at(&s->listing.groups, i));
		}
	}
	bind_gallery_listing(s);
}

static bool gallery_detail_event(df_view_state* s, const ui_event* e)
{
	if (s == NULL || s != state.bound_model || e->item == 0)
	{
		return false;
	}
	const bool sort = e->type == UI_EV_SORT;
	const uint32_t field = sort ? e->in.sort.field : e->in.column_resize.field;
	const uint16_t flag = sort ? UI_TILES_DETAIL_SORT : UI_TILES_DETAIL_RESIZE;
	size_t band_index = 0;
	for (size_t i = 0; i < state.sections.count && i < s->listing.groups.count; ++i)
	{
		const ui_section* sec = df_array_at(&state.sections, i);
		if (sec->details == NULL)
		{
			continue;
		}
		df_gallery_detail_band* band = df_array_at(&state.detail_bands, band_index++);
		if (sec->key != e->item)
		{
			continue;
		}
		const df_item_group* group = df_array_at(&s->listing.groups, i);
		for (size_t c = 0; c < band->spec.count; ++c)
		{
			const ui_tiles_detail_column* desc = &band->columns[c];
			if (field != desc->field - 1u || (desc->flags & flag) == 0)
			{
				continue;
			}
			const df_detail_column column = (df_detail_column)(desc->field - DF_GALLERY_COLUMN_BASE);
			if (sort)
			{
				df_view_state_sort_detail_group(s, &group->key, column,
				                                (desc->flags & UI_TILES_DETAIL_FIRST_DESCENDING) == 0);
			}
			else
			{
				df_view_state_size_detail_column(s, &group->key, column, e->in.column_resize.width);
				const uint16_t width = gallery_detail_width(df_view_state_detail_choice(s, &group->key), column);
				if (width != band->columns[c].width)
				{
					/* The control borrows the descriptors and caches their fitted widths. */
					df_view_items_unbind_listing(s);
					band->columns[c].width = width;
					bind_gallery_listing(s);
				}
			}
			return true;
		}
		return false;
	}
	return false;
}

static bool gallery_detail_context(const df_view_state* s, const ui_event* e)
{
	if (s == NULL || s != state.bound_model || e->item == 0) return false;
	for (size_t i = 0; i < state.sections.count; ++i)
	{
		if (((const ui_section*)df_array_at(&state.sections, i))->key == e->item)
		{
			return set_detail_menu(i);
		}
	}
	return false;
}

static dd_status reply_detail_columns(ui_reply* reply)
{
	const ui_choice title = {.text = df_tt(DF_T_DETAIL_COLUMNS_TITLE), .flags = UI_CHOICE_HEADING};
	dd_status result = ui_reply_choice(reply, &title);
	const uint32_t shown = df_shown_detail_columns(state.detail_menu_types) | state.detail_menu_forced;
	const uint64_t generation = (uint64_t)state.detail_menu_generation << 32;
	for (int32_t i = DF_DETAIL_COLUMN_TRACK; i < DF_DETAIL_COLUMN_COUNT && result == DD_OK; ++i)
	{
		const df_detail_column column = (df_detail_column)i;
		const uint32_t bit = df_detail_column_bit(column);
		if ((state.detail_menu_columns & bit) == 0) continue;
		const ui_choice choice = {.text = detail_column_name(column),
		                          .flags = ((shown & bit) != 0 ? UI_CHOICE_CHECKED : 0u) |
		                                   ((state.detail_menu_forced & bit) != 0 ? UI_CHOICE_DISABLED : 0u),
		                          .command = DF_TOGGLE_DETAIL_COLUMN,
		                          .item = generation | (uint32_t)i};
		result = ui_reply_choice(reply, &choice);
	}
	if (result == DD_OK) result = ui_reply_choice(reply, &(ui_choice){.flags = UI_CHOICE_SEPARATOR});
	const ui_choice reset = {.text = df_tt(DF_T_DETAIL_COLUMNS_RESET),
	                         .command = DF_RESET_DETAIL_COLUMNS,
	                         .item = generation};
	return result == DD_OK ? ui_reply_choice(reply, &reset) : result;
}

static dd_string gallery_detail_cell(const df_view_state* s, const df_item* item, df_detail_column column,
                                     dd_slice_u8 out)
{
	const df_item_display_info info = df_item_populate_info(item);
	int32_t count = 0;
	switch (column)
	{
	case DF_DETAIL_COLUMN_TRACK: return df_format_track(info.disk, info.track, out);
	case DF_DETAIL_COLUMN_EPISODE: return info.episode;
	case DF_DETAIL_COLUMN_YEAR: count = info.year; break;
	case DF_DETAIL_COLUMN_FLAG: return info.rating < 0 ? df_tt(DF_T_COMMAND_RATE_REJECTED) : info.label;
	case DF_DETAIL_COLUMN_PRESENCE:
		if (!df_search_has_related(&s->search) && df_can_show_duplicates(&info)) count = info.duplicates;
		break;
	case DF_DETAIL_COLUMN_SIDECARS: count = info.sidecars; break;
	case DF_DETAIL_COLUMN_ITEMS: count = info.items; break;
	case DF_DETAIL_COLUMN_DURATION:
		return info.duration > 0 ? df_format_duration(info.duration, out) : df_string_empty();
	case DF_DETAIL_COLUMN_BITRATE: return info.bitrate;
	case DF_DETAIL_COLUMN_DIMENSIONS:
		return has_dimensions(item, &info) ? df_format_dimensions(info.dimensions, out) : df_string_empty();
	case DF_DETAIL_COLUMN_PIXEL_FORMAT: return info.pixel_format;
	case DF_DETAIL_COLUMN_AUDIO_SAMPLE_RATE:
		return info.audio_sample_rate > 0 ? df_format_audio_sample_rate(info.audio_sample_rate, out)
		                                  : df_string_empty();
	case DF_DETAIL_COLUMN_CREATED:
	case DF_DETAIL_COLUMN_MODIFIED:
	{
		const int64_t created = s->group_order == DF_GROUP_BY_DATE_CREATED ? info.file_created : info.created;
		const int64_t date = column == DF_DETAIL_COLUMN_CREATED ? created : info.modified;
		return df_date_is_valid(date) ? df_format_date(date, out) : df_string_empty();
	}
	case DF_DETAIL_COLUMN_ICON:
	case DF_DETAIL_COLUMN_TITLE:
	case DF_DETAIL_COLUMN_FILE_SIZE:
	case DF_DETAIL_COLUMN_INFO: break;
	}
	if (count <= 0) return df_string_empty();
	const df_fmt_arg arg = df_arg_int(count);
	return df_format(df_cs("{}"), (df_fmt_args){&arg, 1}, out);
}

static const df_thumb_cache_entry* gallery_thumbnail(draw_textures* textures, uint64_t key, df_tile_surface tile)
{
	const bool rotated = df_setting()->show_rotated;
	const df_thumb_cache_entry* cached = thumb_cache_lookup(textures, key, tile.version, rotated);
	if (cached == NULL && thumb_cache_insert(textures, key, tile.version, tile.surface, rotated))
	{
		cached = thumb_cache_lookup(textures, key, tile.version, rotated);
	}
	return cached;
}

void df_view_items_paint_rotation(const ui_paint_event* paint, df_view_state* s, ld_rect before, ld_rect after,
                                  draw_simple_transform turn)
{
	const df_item* selected = df_item_set_at(&s->selected, 0);
	df_item* item = df_listing_find(&s->listing, selected->key);
	if (!item || !s->textures) return;
	const df_tile_surface tile = df_item_request_tile_surface(item);
	const df_thumb_cache_entry* image = gallery_thumbnail(s->textures, item->key, tile);
	if (!image || image->size.width <= 0 || image->size.height <= 0) return;

	for (int i = 0; i < 2; ++i)
	{
		const ld_rect box = i ? after : before;
		const float w = (float)(i ? image->size.height : image->size.width);
		const float h = (float)(i ? image->size.width : image->size.height);
		const float scale = fminf((float)(box.right - box.left) / w, (float)(box.bottom - box.top) / h);
		if (scale <= 0) continue;
		const float x = ((float)(box.left + box.right) - scale * w) / 2;
		const float y = ((float)(box.top + box.bottom) - scale * h) / 2;
		const float r = x + scale * w, b = y + scale * h;
		const draw_quad q = {{x, y}, {r, y}, {r, b}, {x, b}};
		const draw_quad rotated = df_before_after_preview_destination_transform(turn) == DRAW_SIMPLE_ROT_270
		                              ? (draw_quad){q.b, q.c, q.d, q.a}
		                              : (draw_quad){q.d, q.a, q.b, q.c};
		draw_list_image_quad(paint->rec, image->tex, i ? &rotated : &q, (ld_rect){0}, 1.0f, DRAW_SAMPLER_BILINEAR);
	}
}

static void gallery_reply_minimap_picture(ui_reply* reply, const ui_view* view, const df_thumb_cache_entry* entry)
{
	if (entry != NULL)
	{
		const double limit = floor(80.0 * (view->scale > 0.0f ? (double)view->scale : 1.0));
		const double factor = fmin(1.0, limit / fmax(entry->size.width, entry->size.height));
		const ld_size size = {(int32_t)fmax(1.0, round(entry->size.width * factor)),
		                      (int32_t)fmax(1.0, round(entry->size.height * factor))};
		ui_reply_picture(reply, entry->tex, size);
	}
}

static uint32_t gallery_minimap_tooltip(df_view_state* s, const ui_view* view, uint64_t section, ui_reply* reply)
{
	if (s == NULL || s != state.bound_model || section == 0)
	{
		return UI_DEFAULT;
	}
	for (size_t i = 0; i < state.sections.count; ++i)
	{
		const ui_section* sec = df_array_at(&state.sections, i);
		if (sec->key != section)
		{
			continue;
		}
		(void)ui_reply_text(reply, sec->title);
		df_item* candidate = NULL;
		for (uint32_t n = 0; n < sec->count; ++n)
		{
			df_item* item = df_listing_at_order(&s->listing, (size_t)sec->first + n);
			const df_tile_surface tile = df_item_tile_surface(item);
			if (tile.surface != NULL)
			{
				gallery_reply_minimap_picture(reply, view, gallery_thumbnail(s->textures, item->key, tile));
				return UI_ANSWERED;
			}
			if (candidate == NULL && (tile.staging || tile.needs_stage))
			{
				candidate = item;
			}
		}
		if (candidate != NULL)
		{
			state.minimap_pending_item = candidate->key;
			const df_tile_surface tile = df_item_request_tile_surface(candidate);
			if (tile.surface != NULL)
			{
				state.minimap_pending_item = 0;
				gallery_reply_minimap_picture(reply, view, gallery_thumbnail(s->textures, candidate->key, tile));
			}
		}
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

/* ---- Reading line, notice, places row, and footer ------------------------------------------------------------ */

static void paint_empty_icon(const ui_view* view, const ui_paint_event* p)
{
	const draw_font_desc desc = {.family = DD_STR("FluentSystemIcons-Resizable"),
	                             .size = 48.0f * p->scale,
	                             .weight = 400};
	draw_font font = 0;
	if (p->text != NULL && draw_font_make(p->text, &desc, &font) == DD_OK)
	{
		ui_theme theme;
		const ui_app_def* tables = ui_window_tables(view->window);
		ui_theme_resolve(tables->theme != NULL ? tables->theme : &(ui_theme){.dark = 1}, &theme);
		df_draw_icon(p, &theme, font, state.empty_glyph, (ld_rectf){0, 0, 56, 56}, ui_color_draw(theme.text_muted),
		             (draw_color){0});
	}
}

static bool update_reading_line(df_index_state* index)
{
	if (!state.reading_line_active)
	{
		return false;
	}
	const df_index_progress prog = df_index_state_indexing_progress(index);
	const int64_t done = prog.index_item_count > prog.index_item_remaining
	                         ? (int64_t)(prog.index_item_count - prog.index_item_remaining)
	                         : 0;
	char next[DF_LINE_CAP];
	df_format_plural(DF_P_READING_COLLECTION_FMT, done, 0, dd_slice_of(next, sizeof next));
	if (strcmp(next, state.block.reading_line_buf) == 0)
	{
		return false;
	}
	df_text_copy(dd_slice_of(state.block.reading_line_buf, sizeof state.block.reading_line_buf), df_cs(next));
	if (state.reading_in_centre)
	{
		df_text_copy(dd_slice_of(state.block.empty_detail_buf, sizeof state.block.empty_detail_buf), df_cs(next));
		ui_update(&state.block.view, ID_EMPTY_DETAIL);
	}
	ui_update(&state.block.view, ID_READING_LINE);
	return true;
}

static void update_places_and_related_rows(df_view_state* s)
{
	/* Related header row */
	bool show_related = false;
	if (df_search_has_related(&s->search))
	{
		const dd_string name = sys_path_file_name(s->search.related.path);
		if (name.len > 0)
		{
			const df_fmt_arg args[2] = {df_arg_text(df_tt(DF_T_COMMAND_RELATED)), df_arg_text(name)};
			df_format(df_cs("{} | {}"), (df_fmt_args){args, 2},
			          dd_slice_of(state.block.related_text_buf, sizeof state.block.related_text_buf));
			state.block.related_presence_buf[0] = '\0';

			for (size_t i = 0; i < s->search_items.items.count; ++i)
			{
				const df_item* item = df_item_set_at(&s->search_items, i);
				char pbuf[DF_PATH_CAP];
				const dd_string p = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
				if (df_text_ieq(p, s->search.related.path))
				{
					if (item->presence != DF_ITEM_PRESENCE_UNKNOWN)
					{
						df_text_copy(dd_slice_of(state.block.related_presence_buf,
						                         sizeof state.block.related_presence_buf),
						             df_item_presence_text((df_item_presence)item->presence, false));
					}
					break;
				}
			}
			show_related = true;
		}
	}
	ui_show(&state.block.view, ID_RELATED_ROW, show_related);

	/* Places breakdown row */
	const bool has_loc = df_search_has_term_type(&s->search, DF_SEARCH_TERM_LOCATION) ||
	                     df_search_has_term_type(&s->search, DF_SEARCH_TERM_AREA);
	const df_visit_timeline* visits = s->visits;
	const bool want_places = has_loc && s->group_order != DF_GROUP_BY_LOCATION && visits != NULL &&
	                         visits->places.count > 1;
	if (!want_places)
	{
		ui_show(&state.block.view, ID_PLACES_ROW, false);
		return;
	}

	uint32_t total = 0;
	const size_t n = df_min_size(visits->places.count, DF_MAX_PLACES_CHIPS);
	for (size_t i = 0; i < n; ++i)
	{
		const df_visit_place_tally* place = (const df_visit_place_tally*)df_array_at(&visits->places, i);
		total += place->count;
		const df_fmt_arg args[2] = {df_arg_text(df_cs(place->name)), df_arg_count((int64_t)place->count)};
		df_format(df_cs("{}|{}"), (df_fmt_args){args, 2},
		          dd_slice_of(state.block.places_chip_items[i].text, sizeof state.block.places_chip_items[i].text));
		state.block.places_chip_items[i].search = df_visit_place_search(&s->search, place);
	}
	state.block.places_chips.count = (uint32_t)n;

	const df_fmt_arg hargs[2] = {df_arg_text(df_tt(DF_T_PLACES_TITLE)), df_arg_count((int64_t)total)};
	df_format(df_cs("{}|{}"), (df_fmt_args){hargs, 2},
	          dd_slice_of(state.block.places_header_buf, sizeof state.block.places_header_buf));

	const bool collapsed = n > 6 && !state.breakdown_expanded;
	ui_show(&state.block.view, ID_PLACES_CHIPS, !collapsed);
	ui_show(&state.block.view, ID_PLACES_HEADER, collapsed);
	ui_show(&state.block.view, ID_PLACES_ROW, true);
}

static df_empty_action_item* add_empty_action(df_empty_action_kind kind, dd_string label)
{
	if (state.block.empty_actions.count >= DF_MAX_EMPTY_ACTIONS)
	{
		return NULL;
	}
	df_empty_action_item* item = &state.block.empty_action_items[state.block.empty_actions.count++];
	memset(item, 0, sizeof *item);
	df_text_copy(dd_slice_of(item->text, sizeof item->text), label);
	item->kind = kind;
	return item;
}

static void add_empty_action_search(dd_string label, const df_search* search)
{
	df_empty_action_item* item = add_empty_action(DF_EMPTY_SEARCH, label);
	if (item != NULL) item->search = *search;
}

static void add_empty_place_actions(const df_search* search)
{
	const df_search_term* place_term = df_search_single_place_term(search);
	if (place_term != NULL)
	{
		df_search action;
		const double km = place_term->float_val;
		if (km > 0.0)
		{
			char dist_buf[64];
			const dd_string dist = df_format_distance_km(km, dd_slice_of(dist_buf, sizeof dist_buf));
			const df_fmt_arg args[2] = {df_arg_text(dist), df_arg_text(place_term->text)};
			df_format(df_tt(DF_T_NOTHING_WITHIN_FMT), (df_fmt_args){args, 2},
			          dd_slice_of(state.block.empty_detail_buf, sizeof state.block.empty_detail_buf));

			const double wider = df_location_distance_at_detent(df_location_nearest_distance_detent(km) + 1);
			if (wider > km)
			{
				char wbuf[64];
				char abuf[128];
				const dd_string wdist = df_format_distance_km(wider, dd_slice_of(wbuf, sizeof wbuf));
				const df_fmt_arg wargs[1] = {df_arg_text(wdist)};
				df_format(df_tt(DF_T_WIDEN_TO_FMT), (df_fmt_args){wargs, 1}, dd_slice_of(abuf, sizeof abuf));
				action = *search;
				df_search_set_place_distance(&action, wider);
				add_empty_action_search(df_cs(abuf), &action);
			}
		}
		else
		{
			const df_fmt_arg args[1] = {df_arg_text(place_term->text)};
			df_format(df_tt(DF_T_NOTHING_AT_PLACE_FMT), (df_fmt_args){args, 1},
			          dd_slice_of(state.block.empty_detail_buf, sizeof state.block.empty_detail_buf));
		}

		const dd_string typed = place_term->text;
		const uint8_t* comma = memchr(typed.p, ',', typed.len);
		if (comma != NULL)
		{
			dd_string name = {typed.p, (size_t)(comma - typed.p)};
			while (name.len && name.p[name.len - 1] == ' ') --name.len;
			if (name.len)
			{
				char label[DF_LINE_CAP];
				action = *search;
				df_search_set_place_name(&action, name);
				add_empty_action_search(df_format1(df_tt(DF_T_SEARCH_ALL_NAMED_FMT), name,
				                                   dd_slice_of(label, sizeof label)),
				                        &action);
			}
		}

		action = *search;
		df_search_clear_terms(&action);
		(void)df_search_add_without_flag(&action, DF_SEARCH_TERM_HAS_LOCATION);
		add_empty_action_search(df_tt(DF_T_SHOW_WITHOUT_LOCATION), &action);
	}
}

static bool update_footer_copies(const df_view_state* s)
{
	const df_copies_elsewhere copies = df_count_copies_elsewhere(&s->search_items);
	if (copies.here == 0)
	{
		return false;
	}
	state.footer_copies_search = df_copies_elsewhere_search(s->search.selectors[0].folder);
	df_format_plural(DF_P_COPIES_ELSEWHERE_FMT, (int64_t)copies.here, 0,
	                 dd_slice_of(state.block.footer_copies_text_buf, sizeof state.block.footer_copies_text_buf));
	return true;
}

static void clear_listing_filters(df_view_state* s)
{
	df_filter_clear(&s->filter);
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_GROUP_LAYOUT);
}

static void update_notices_and_footer(df_view_state* s)
{
	df_index_state* index = s->item_index;
	if (!df_setting()->collection_read && df_index_state_is_fully_loaded(index) &&
	    df_index_state_has_index_roots(index))
	{
		df_setting()->collection_read = true;
	}

	const bool first_read = is_first_read(index);
	const bool reading = first_read || is_reading_collection(index);
	const bool has_items = s->listing.items.count > 0;
	const size_t total_count = s->search_items.items.count;
	const size_t shown_count = s->display_items.items.count;
	const bool is_searching = sys_atomic_load_u32(&index->searching) > 0;
	const bool has_filtered_out = !is_searching && total_count > shown_count;
	const bool collection = !df_search_has_selector(&s->search);
	state.reading_line_active = first_read;
	state.reading_collection = reading;
	state.reading_in_centre = first_read && !has_items && collection && !has_filtered_out && !is_searching;
	if (first_read) update_reading_line(index);
	else if (reading && has_items)
	{
		df_text_copy(dd_slice_of(state.block.reading_line_buf, sizeof state.block.reading_line_buf),
		             df_tt(DF_T_EXPLORE_READING));
		ui_update(&state.block.view, ID_READING_LINE);
	}
	ui_show(&state.block.view, ID_READING_NOTICE, reading && has_items);

	if (has_filtered_out)
	{
		df_format_plural(DF_P_ITEMS_HIDDEN_FMT, (int64_t)(total_count - shown_count), 0,
		                 dd_slice_of(state.block.filter_count_buf, sizeof state.block.filter_count_buf));
		ui_update(&state.block.view, ID_FILTER_COUNT);
	}
	ui_show(&state.block.view, ID_FILTER_ROW, has_items && has_filtered_out);

	df_search_notice* const notice = &state.notice_scratch;
	bool has_notice = false;
	if (!is_searching)
	{
		const bool listed_nothing = total_count == 0;
		const bool same_q = state.has_notice_asked && state.notice_asked_nothing == listed_nothing &&
		                    state.notice_asked_reading == reading &&
		                    df_search_eq(&state.notice_asked_search, &s->search);
		if (!same_q)
		{
			state.notice_asked_search = s->search;
			state.notice_asked_nothing = listed_nothing;
			state.notice_asked_reading = reading;
			state.has_notice_asked = true;
			state.has_notice_facts = false;
			state.notice_request += 1;
			ask_search_notice(s->item_index, &s->search, listed_nothing, reading);
		}
		has_notice = df_make_search_notice(&s->search, listed_nothing,
		                                   state.has_notice_facts ? &state.notice_facts : NULL, notice);
	}

	if (has_notice && has_items)
	{
		df_text_copy(dd_slice_of(state.block.notice_text_buf, sizeof state.block.notice_text_buf), df_cs(notice->text));
		df_text_copy(dd_slice_of(state.block.notice_action_buf, sizeof state.block.notice_action_buf),
		             df_cs(notice->action));
		df_search_init(&state.notice_action_search);
		if (notice->has_action)
		{
			state.notice_action_search = notice->action_search;
		}
		ui_show(&state.block.view, ID_NOTICE_TEXT, notice->has_text);
		ui_show(&state.block.view, ID_NOTICE_ACTION, notice->has_action);
		ui_show(&state.block.view, ID_NOTICE_ROW, true);
	}
	else
	{
		ui_show(&state.block.view, ID_NOTICE_ROW, false);
	}

	const dd_slice_u8 detail = dd_slice_of(state.block.empty_detail_buf, sizeof state.block.empty_detail_buf);
	state.block.empty_detail_buf[0] = '\0';
	state.block.empty_actions.count = 0;
	df_text_id heading = DF_T_NO_ITEMS_FOUND;
	state.empty_glyph = DF_ICON_SEARCH;
	if (!is_searching || has_items)
	{
		state.search_due = 0;
		state.search_visible = false;
	}

	if (!has_items && is_searching)
	{
		if (!state.search_visible && state.search_due == 0) state.search_due = df_av_now() + 0.3;
		heading = DF_T_SEARCHING_TEXT;
	}
	else if (!has_items && has_filtered_out)
	{
		heading = DF_T_NO_VISIBLE_ITEMS;
		state.empty_glyph = DF_ICON_MEDIA_OPTIONS;
		df_text_copy(detail, df_cs(state.block.filter_count_buf));
		add_empty_action(DF_EMPTY_CLEAR_FILTERS, df_tt(DF_T_CLEAR_FILTERS));
	}
	else if (!has_items && reading && collection)
	{
		heading = DF_T_INDEXING;
		state.empty_glyph = DF_ICON_TIME;
		df_text_copy(detail, first_read ? df_cs(state.block.reading_line_buf) : df_tt(DF_T_INDEXING_MESSAGE));
	}
	else if (!has_items && df_search_is_duplicates(&s->search) && df_index_state_has_index_roots(index) &&
	         df_index_state_finding_duplicates(index))
	{
		heading = DF_T_LOOKING_FOR_COPIES;
		state.empty_glyph = DF_ICON_SET;
		df_text_copy(detail, df_tt(DF_T_FINDING_COPIES));
	}
	else if (!has_items)
	{
		if (has_notice && notice->has_text)
		{
			df_text_copy(detail, df_cs(notice->text));
		}
		else if (df_search_is_folder(&s->search))
		{
			heading = DF_T_FOLDER_IS_EMPTY;
			state.empty_glyph = DF_ICON_FOLDER;
		}
		else
		{
			add_empty_place_actions(&s->search);
		}
		if (has_notice && notice->has_action)
		{
			add_empty_action_search(df_cs(notice->action), &notice->action_search);
		}
		if (collection && state.block.empty_actions.count == 0)
		{
			if (state.block.empty_detail_buf[0] == '\0') df_text_copy(detail, df_tt(DF_T_NOTHING_FOUND2));
			add_empty_action(DF_EMPTY_ADD_FOLDERS, df_tt(DF_T_NOTHING_FOUND_ADD_FOLDERS));
		}
	}

	if (!has_items)
	{
		df_text_copy(dd_slice_of(state.block.empty_heading_buf, sizeof state.block.empty_heading_buf), df_tt(heading));
		ui_show(&state.block.view, ID_EMPTY_DETAIL, state.block.empty_detail_buf[0] != '\0');
		ui_show(&state.block.view, ID_EMPTY_ACTIONS, state.block.empty_actions.count > 0);
		ui_update(&state.block.view, ID_EMPTY_STATE);
	}
	ui_show(&state.block.view, ID_EMPTY_STATE, !has_items && (!is_searching || state.search_visible));

	const bool show_copies = has_items && !is_searching && !reading && df_search_is_folder(&s->search) &&
	                         df_search_is_showing_folder(&s->search) && !df_search_has_related(&s->search) &&
	                         s->search_is_in_collection && update_footer_copies(s);
	ui_show(&state.block.view, ID_FOOTER_COL, show_copies);
	if (show_copies) ui_update(&state.block.view, ID_FOOTER_COL);
}

/* ---- Media & selection panel synchronization ----------------------------------------------------------------- */

void df_view_sync_viewer(ui_viewer_state* v, const struct df_display_state* d, const df_zoom_view_state* zs, double fit,
                         const df_panorama_session* pano)
{
	v->texture = df_display_primary_texture(d);
	v->size = df_display_primary_size(d);
	v->orientation = (uint32_t)df_display_primary_orientation(d);
	v->other = df_display_secondary_texture(d);
	v->other_size = df_display_secondary_size(d);
	v->other_orientation = (uint32_t)df_display_secondary_orientation(d);
	v->pending = df_display_is_pending(d) ? 1u : 0u;
	v->smooth = 1u;

	v->compare = df_display_is_comparison(d) ? UI_COMPARE_SIDE : UI_COMPARE_NONE;

	if (df_zoom_view_state_is_fit(zs) || df_zoom_view_state_is_carried_fit(zs))
	{
		v->fit = UI_VIEWER_FIT;
		v->zoom = (float)zs->scale;
	}
	else
	{
		/* Fit width and fill are scales the model works out for the viewer's pixels: each shows as that zoom. */
		v->fit = UI_VIEWER_ZOOM;
		v->zoom = (float)df_zoom_view_state_effective_scale(zs, fit);
	}
	const bool sideways = dd_orientation_swaps_axes((dd_orientation)v->orientation);
	v->centre = (ld_pointf){(float)(zs->center.x * (double)(sideways ? v->size.height : v->size.width)),
	                        (float)(zs->center.y * (double)(sideways ? v->size.width : v->size.height))};

	if (pano != NULL && !pano->flat)
	{
		/* Until the file's own geometry is read, the session's is assumed from its size: the viewer projects through
		   that, as the model does, and takes the geometry read when it comes. */
		const df_panorama_geometry* g = &pano->geometry;
		v->projection = UI_PROJECT_PANORAMA;
		v->yaw = (float)df_panorama_view_yaw(&pano->view) * 180.0f / (float)DF_PANORAMA_PI;
		v->pitch = (float)df_panorama_view_pitch(&pano->view) * 180.0f / (float)DF_PANORAMA_PI;
		v->fov = (float)df_panorama_view_fov_degrees(&pano->view);
		v->pano_full = (ld_size){g->full_width, g->full_height};
		v->pano_crop = (ld_rect){g->cropped_left, g->cropped_top, g->cropped_left + g->cropped_width,
		                         g->cropped_top + g->cropped_height};
	}
	else
	{
		v->projection = UI_PROJECT_FLAT;
	}
}

bool df_view_zoom_from_viewer(df_zoom_view_state* z, const ui_viewer_state* v)
{
	if (z == NULL || v == NULL || v->size.width <= 0 || v->size.height <= 0)
	{
		return false;
	}
	const bool sideways = dd_orientation_swaps_axes((dd_orientation)v->orientation);
	const df_pointd centre = {(double)v->centre.x / (double)(sideways ? v->size.height : v->size.width),
	                          (double)v->centre.y / (double)(sideways ? v->size.width : v->size.height)};
	if (v->fit == UI_VIEWER_FIT)
	{
		df_zoom_view_state_fit(z);
	}
	else
	{
		df_zoom_view_state_set_explicit(z, v->fit == UI_VIEWER_ACTUAL ? 1.0 : (double)v->zoom, centre);
	}
	return true;
}

const df_panorama_session* df_view_projected_panorama(const df_view_state* s, const struct df_display_state* d)
{
	return s != NULL && d != NULL && df_display_state_is_panorama_projected(d, s) ? &s->common_display_state.panorama
	                                                                              : NULL;
}

void df_view_take_viewer(df_view_state* s, const ui_viewer_state* v)
{
	df_display_state* d = s != NULL ? s->display : NULL;
	if (d == NULL || v == NULL)
	{
		return;
	}
	if (v->projection == UI_PROJECT_PANORAMA)
	{
		/* Turned or zoomed through the sphere: the camera is the session's, so that the next sync keeps it. */
		df_panorama_view* camera = &s->common_display_state.panorama.view;
		df_panorama_view_look_at(camera, (double)v->yaw * DF_PANORAMA_PI / 180.0,
		                         (double)v->pitch * DF_PANORAMA_PI / 180.0);
		if (v->fov > 0.0f)
		{
			df_panorama_view_set_fov(camera, (double)v->fov * DF_PANORAMA_PI / 180.0);
		}
		df_display_state_mark_zoom_activity(d);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_MEDIA_ELEMENTS);
		return;
	}
	const bool comparison = df_display_state_is_comparison(d);
	df_zoom_view_state* z = comparison ? &d->comparison_zoom.primary : &s->common_display_state.zoom;
	d->temporary_zoom = false;
	if (df_view_zoom_from_viewer(z, v))
	{
		if (comparison)
		{
			d->comparison_zoom.secondary = *z;
		}
		else if (v->fit == UI_VIEWER_ACTUAL && df_display_state_declares_equirectangular(d, s))
		{
			/* docs/zoom.md#panoramas: 100% shows a panorama flat, as the press that kept it showed it. */
			s->common_display_state.panorama.flat = true;
		}
		df_display_state_mark_zoom_activity(d);
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_COMMAND_STATE |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS);
}

/* ---- Zoom navigator (docs/zoom.md#the-navigator) ------------------------------------------------------------- */

static ld_rectf zoom_nav_union(ld_rectf a, ld_rectf b)
{
	if (a.width <= 0.0f || a.height <= 0.0f)
	{
		return b;
	}
	if (b.width <= 0.0f || b.height <= 0.0f)
	{
		return a;
	}
	const float x0 = fminf(a.x, b.x);
	const float y0 = fminf(a.y, b.y);
	const float x1 = fmaxf(a.x + a.width, b.x + b.width);
	const float y1 = fmaxf(a.y + a.height, b.y + b.height);
	return (ld_rectf){x0, y0, x1 - x0, y1 - y0};
}

/* Pinned, the navigator stays; else it shows while the pointer moved in the last five seconds. */
static float zoom_nav_target(const df_zoom_nav* nav, const df_view_state* s)
{
	if (df_setting()->zoom_navigator == DF_ZOOM_NAVIGATOR_MODE_PINNED)
	{
		return 1.0f;
	}
	if (nav->other_screen)
	{
		return pf_idle_seconds() < 5.0 ? 1.0f : 0.0f;
	}
	return df_view_state_should_show_overlays(s) ? 1.0f : 0.0f;
}

/* The navigator is the viewer's hold while it can be seen, so the picture under it takes none of the pointer there.
   Faded out, the picture has all of it again. */
static void zoom_nav_hold(const df_zoom_nav* nav, ui_viewer_state* v)
{
	v->hold = nav->shown && nav->alpha.val > 0.01f ? zoom_nav_union(nav->layout.label, nav->layout.panel)
	                                               : (ld_rectf){0.0f, 0.0f, 0.0f, 0.0f};
}

void df_zoom_nav_clear(df_zoom_nav* nav, ui_viewer_state* v)
{
	if (nav != NULL)
	{
		*nav = (df_zoom_nav){0};
	}
	if (v != NULL)
	{
		v->hold = (ld_rectf){0.0f, 0.0f, 0.0f, 0.0f};
		v->hold_cursor = UI_CURSOR_ARROW;
		v->overlay = false;
	}
}

void df_zoom_nav_sync(df_zoom_nav* nav, ui_view* view, uint32_t viewer_id, ui_viewer_state* v, const df_view_state* s,
                      bool other_screen, float top)
{
	if (nav == NULL || v == NULL)
	{
		return;
	}
	const df_display_state* d = s != NULL ? s->display : NULL;
	bool shown = false;
	bool inspect = false;
	if (d != NULL && df_setting()->zoom_navigator != DF_ZOOM_NAVIGATOR_MODE_OFF && !df_display_state_is_comparison(d) &&
	    df_display_state_can_zoom(d))
	{
		inspect = ui_viewer_inspecting(view, viewer_id) || (!other_screen && d->temporary_zoom);
		shown = other_screen ? inspect || df_display_state_other_zoom_magnified(d)
		                     : inspect || df_display_state_zoom(d) || df_display_state_is_panorama_projected(d, s);
	}
	if (!shown)
	{
		df_zoom_nav_clear(nav, v);
		return;
	}
	const bool was_shown = nav->shown;
	nav->shown = true;
	nav->inspect = inspect;
	nav->other_screen = other_screen;
	nav->top = fmaxf(0.0f, top);
	nav->readout_only = inspect || other_screen;
	v->overlay = true;
	const float target = zoom_nav_target(nav, s);
	if (was_shown)
	{
		df_animate_alpha_set_target(&nav->alpha, target);
	}
	else
	{
		/* Shown at once as the zoom starts, it fades as the pointer rests. */
		df_animate_alpha_reset(&nav->alpha, 1.0f, target);
	}
	zoom_nav_hold(nav, v);
}

void df_zoom_nav_tick(df_zoom_nav* nav, ui_view* view, uint32_t viewer_id, ui_viewer_state* v, const df_view_state* s)
{
	if (nav == NULL || v == NULL || !nav->shown)
	{
		return;
	}
	df_animate_alpha_set_target(&nav->alpha, zoom_nav_target(nav, s));
	if (df_animate_alpha_step(&nav->alpha))
	{
		zoom_nav_hold(nav, v);
		ui_update(view, viewer_id);
	}
}

/* The painter lays out in the canvas's dips; the hold and the pointer are in the viewer's, from its top-left. */
static void zoom_nav_shift(df_zoom_overlay_layout* l, float dx, float dy)
{
	ld_rectf* parts[] = {&l->label,  &l->panel, &l->navigator, &l->fit,       &l->out,
	                     &l->actual, &l->in,    &l->options,   &l->projection};
	for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
	{
		if (parts[i]->width > 0.0f && parts[i]->height > 0.0f)
		{
			parts[i]->x += dx;
			parts[i]->y += dy;
		}
	}
}

void df_zoom_nav_paint(df_zoom_nav* nav, const ui_paint_event* p, ui_viewer_state* v, df_view_state* s)
{
	df_display_state* d = s != NULL ? s->display : NULL;
	if (nav == NULL || p == NULL || v == NULL || d == NULL || !nav->shown || p->rec == NULL || p->text == NULL)
	{
		return;
	}
	const float scale = p->scale > 0.0f ? p->scale : 1.0f;
	const ld_sizef px = {(float)(p->pixels.right - p->pixels.left), (float)(p->pixels.bottom - p->pixels.top)};
	const ld_rectf bounds = {(float)p->pixels.left / scale, (float)p->pixels.top / scale, px.width / scale,
	                         px.height / scale};

	const draw_texture_ref tex = df_texture_state_zoom_texture(d->selected_texture1, s->textures, (ld_size){0, 0});
	const dd_image_view* iv = tex.generation != 0 ? draw_textures_info(s->textures, tex) : NULL;

	const bool projected = !nav->other_screen && !nav->inspect && df_display_state_is_panorama_projected(d, s);
	int32_t percent = 0;
	if (nav->inspect)
	{
		percent = (int32_t)lroundf(v->part_scale * 100.0f);
	}
	else if (nav->other_screen)
	{
		percent = df_display_state_other_zoom_percent(d);
	}
	else
	{
		percent = df_display_state_zoom_scale_percent(d);
	}
	ld_rectf shown = v->part;
	double fov = 0.0;
	const df_panorama_session* pano = projected ? df_view_projected_panorama(s, d) : NULL;
	if (pano != NULL)
	{
		fov = df_panorama_view_fov_degrees(&pano->view);
		shown = df_panorama_view_covered_source_fraction(&pano->view, px, &pano->geometry);
	}

	/* The small picture is stored as the viewer's is, and shown turned as the viewer turns it. */
	const df_zoom_overlay_params params = {
		.scale_percent = percent,
		.fov_degrees = fov,
		.is_panorama_projected = projected,
		.is_provisional = df_texture_state_is_provisional(d->selected_texture1, s->textures),
		.has_projection_toggle = !nav->readout_only && df_display_state_declares_equirectangular(d, s),
		.readout_only = nav->readout_only,
		.alpha = nav->alpha.val,
		.shown_fraction = shown,
		.zoom_texture = iv != NULL ? tex : (draw_texture_ref){0, 0},
		.zoom_tex_dims = iv != NULL ? (ld_size){iv->width, iv->height} : (ld_size){0, 0},
		.zoom_tex_orientation = (dd_orientation)v->orientation,
		.navigator_dip = 0,
		.hover = nav->hover,
		.pressed = nav->pressed,
		.preview_text = df_tt(DF_T_COMMAND_EDIT_PREVIEW),
	};

	draw_font text_font = 0;
	draw_font icon_font = 0;
	const draw_font_desc text_desc = {.family = df_cs("Segoe UI"), .size = 13.0f * scale, .weight = 400};
	const draw_font_desc icon_desc = {.family = df_cs("FluentSystemIcons-Resizable"),
	                                  .size = 16.0f * scale,
	                                  .weight = 400};
	draw_font_make(p->text, &text_desc, &text_font);
	draw_font_make(p->text, &icon_desc, &icon_font);
	const ui_window* w = df_frame_window();
	const ui_theme* theme = w != NULL ? ui_window_tables(w)->theme : NULL;
	const ld_rectf room = {bounds.x, bounds.y + nav->top, bounds.width, fmaxf(0.0f, bounds.height - nav->top)};
	df_draw_zoom_overlay(p, theme, text_font, icon_font, room, &params, &nav->layout);
	zoom_nav_shift(&nav->layout, -bounds.x, -bounds.y);
	zoom_nav_hold(nav, v);
}

/* The navigator's picture pressed or dragged over: the zoom centres on that point of the picture, as near it as the
   picture's edges let it. Not while a press inspects the picture, nor through the sphere. */
static void zoom_nav_centre(const df_zoom_nav* nav, df_display_state* d, const df_view_state* s, ld_pointf at)
{
	const ld_rectf n = nav->layout.navigator;
	if (d == NULL || n.width <= 0.0f || n.height <= 0.0f || nav->inspect ||
	    (!nav->other_screen && df_display_state_is_panorama_projected(d, s)))
	{
		return;
	}
	const ld_pointf f = df_zoom_navigator_center((ld_pointf){at.x - n.x, at.y - n.y}, (ld_sizef){n.width, n.height});
	const df_pointd centre = {(double)f.x, (double)f.y};
	if (nav->other_screen)
	{
		df_display_state_other_zoom_center(d, centre);
		df_display_state_mark_zoom_activity(d);
	}
	else
	{
		df_display_state_zoom_center(d, centre);
	}
}

/* A button released over itself. */
static void zoom_nav_act(const df_zoom_nav* nav, ui_view* view, uint32_t viewer_id, const ui_viewer_state* v,
                         df_display_state* d, df_zoom_part part)
{
	if (d == NULL || nav->readout_only || !df_display_state_can_zoom(d))
	{
		return;
	}
	switch (part)
	{
	case DF_ZOOM_PART_FIT: df_display_state_set_zoom(d, false); break;
	case DF_ZOOM_PART_OUT: df_display_state_adjust_zoom_scale(d, -1); break;
	case DF_ZOOM_PART_IN: df_display_state_adjust_zoom_scale(d, 1); break;
	case DF_ZOOM_PART_ACTUAL: df_display_state_zoom_100(d); break;
	case DF_ZOOM_PART_PROJECTION: df_display_state_toggle_panorama_projection(d); break;
	case DF_ZOOM_PART_MORE:
	{
		const ld_rectf o = nav->layout.options;
		(void)ui_menu_show(view, DF_MENU_ZOOM, viewer_id, 0,
		                   (ld_pointf){v->control.bounds.x + o.x, v->control.bounds.y + o.y + o.height});
		return;
	}
	case DF_ZOOM_PART_NONE:
	case DF_ZOOM_PART_THUMB:
	default: return;
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_COMMAND_STATE |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS);
}

static uint32_t zoom_nav_cursor(df_zoom_part part)
{
	switch (part)
	{
	case DF_ZOOM_PART_THUMB: return UI_CURSOR_MOVE;
	case DF_ZOOM_PART_FIT:
	case DF_ZOOM_PART_OUT:
	case DF_ZOOM_PART_ACTUAL:
	case DF_ZOOM_PART_IN:
	case DF_ZOOM_PART_PROJECTION:
	case DF_ZOOM_PART_MORE: return UI_CURSOR_LINK;
	case DF_ZOOM_PART_NONE:
	default: return UI_CURSOR_ARROW;
	}
}

bool df_zoom_nav_pointer(df_zoom_nav* nav, ui_view* view, uint32_t viewer_id, ui_viewer_state* v, df_view_state* s,
                         const ui_input* in)
{
	if (nav == NULL || v == NULL || in == NULL || !nav->shown)
	{
		return false;
	}
	df_display_state* d = s != NULL ? s->display : NULL;
	const uint8_t was_hover = nav->hover;
	const uint8_t was_pressed = nav->pressed;
	const df_zoom_part at = df_zoom_overlay_hit(&nav->layout, in->at);
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
		nav->hover = (uint8_t)at;
		nav->pressed = (uint8_t)at;
		if (at == DF_ZOOM_PART_THUMB)
		{
			zoom_nav_centre(nav, d, s, in->at);
		}
		break;
	case UI_IN_POINTER_MOVE:
		nav->hover = (uint8_t)at;
		if (nav->pressed == DF_ZOOM_PART_THUMB)
		{
			zoom_nav_centre(nav, d, s, in->at);
		}
		break;
	case UI_IN_POINTER_UP:
	{
		const df_zoom_part pressed = (df_zoom_part)nav->pressed;
		nav->pressed = DF_ZOOM_PART_NONE;
		nav->hover = (uint8_t)at;
		if (pressed != DF_ZOOM_PART_NONE && pressed != DF_ZOOM_PART_THUMB && pressed == at)
		{
			zoom_nav_act(nav, view, viewer_id, v, d, pressed);
		}
		break;
	}
	case UI_IN_POINTER_LEAVE:
	case UI_IN_CAPTURE_LOST:
		nav->hover = DF_ZOOM_PART_NONE;
		nav->pressed = DF_ZOOM_PART_NONE;
		break;
	default: return false;
	}
	v->hold_cursor = zoom_nav_cursor((df_zoom_part)(nav->pressed != DF_ZOOM_PART_NONE ? nav->pressed : nav->hover));
	if (nav->hover != was_hover || nav->pressed != was_pressed)
	{
		ui_update(view, viewer_id);
	}
	return true;
}

bool df_view_wheel_navigate(df_view_state* s, float* acc, const ui_input* in)
{
	const uint16_t chords = (uint16_t)(UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_META);
	if (s == NULL || s->display == NULL || acc == NULL || in->kind != UI_IN_WHEEL || in->delta.y == 0.0f ||
	    (in->mods & chords) != 0)
	{
		return false;
	}
	const bool extend = (in->mods & (uint16_t)UI_MOD_SHIFT) != 0;
	*acc = df_clamp_f32(*acc + in->delta.y / 48.0f, -8.0f, 8.0f);
	while (*acc >= 1.0f || *acc <= -1.0f)
	{
		const bool forward = *acc > 0.0f;
		*acc -= forward ? 1.0f : -1.0f;
		df_view_state_select_next(s, forward, false, extend);
	}
	return true;
}

bool df_view_scrolls_at(const ui_control* c, const ui_scroller* sc, ld_pointf at)
{
	return ld_rectf_contains(c->bounds, at) && sc->content.height > (double)sc->viewport.height + 0.5;
}

static void sync_viewer_state(ui_viewer_state* v, const df_view_state* s, const struct df_display_state* d)
{
	const df_zoom_view_state* zs = df_display_state_is_comparison(d) ? &d->comparison_zoom.primary
	                                                                 : &s->common_display_state.zoom;
	df_view_sync_viewer(v, d, zs, df_display_state_zoom_fit_scale(d, DF_ZOOM_PANE_PRIMARY),
	                    df_view_projected_panorama(s, d));
}

static bool selection_is_viewing_action(df_command command)
{
	return command == DF_CMD_SLIDESHOW || command == DF_CMD_PIN_ITEM || command == DF_CMD_OPTION_SHOW_ROTATED ||
	       command == DF_CMD_OPTION_SCALE_UP || command == DF_CMD_VIEW_FULLSCREEN;
}

static void selection_add_action(ui_repeat_state* repeat, df_selection_action* items, uint32_t capacity,
                                 df_command command, uint32_t icon)
{
	if (repeat->count >= capacity || !df_command_visible(command))
	{
		return;
	}
	df_selection_action* action = &items[repeat->count++];
	action->command = command;
	action->button.icon = icon != 0 ? icon : df_command_icon(command);
	const bool icon_only = action->button.icon != 0 && command != DF_CMD_MENU_OPEN &&
	                       command != DF_CMD_MENU_TOOLS_TOOLBAR;
	action->button.control.flags &= ~(uint32_t)(UI_DISABLED | UI_BUTTON_ICON_ONLY);
	action->button.control.flags |= (icon_only ? UI_BUTTON_ICON_ONLY : 0u) |
	                                (df_command_enabled(command) ? 0u : UI_DISABLED);
	df_text_copy(dd_slice_of(action->text, sizeof action->text), df_command_text(command));
}

static const df_selection_action* selection_action_at(const ui_event* e)
{
	if (e->id == ID_SELECTION_VIEW_ACTION && e->item < state.block.selection_viewing.count)
	{
		return &state.block.selection_view_items[e->item];
	}
	if (e->id == ID_SELECTION_ACTION && e->item < state.block.selection_actions.count)
	{
		return &state.block.selection_action_items[e->item];
	}
	if (e->id == ID_SELECTION_GRADE_ACTION && e->item < state.block.selection_grading.count)
	{
		return &state.block.selection_grade_items[e->item];
	}
	return NULL;
}

static dd_string selected_result_folder(const df_view_state* s, const df_item* item)
{
	const df_search* search = &s->search;
	const bool plain_folder = df_search_is_showing_folder(search) && df_search_is_folder(search) &&
	                          !df_item_selector_has_wildcard(&search->selectors[0]) && !df_search_has_related(search);
	if (plain_folder || item == NULL || item->folder == NULL)
	{
		return df_string_empty();
	}
	const dd_string path = item->folder->path;
	if (!df_item_is_folder(item))
	{
		return path;
	}
	const dd_string parent = sys_path_folder(path);
	return parent.len < path.len ? parent : df_string_empty();
}

static void sync_selection_properties(df_view_state* s)
{
	ui_unbind(&state.block.view, ID_SELECTION_FORM_TITLE);
	if (state.sel_props.stride == 0)
	{
		df_array_init(&state.sel_props, sizeof(df_selection_prop_record));
	}
	if (state.block.selection_props.items.binding.fields != NULL)
	{
		ui_unbind(&state.block.view, ID_SELECTION_PROPS);
	}
	df_array_clear(&state.sel_props);
	state.block.selection_viewing.count = 0;
	state.block.selection_grading.count = 0;
	state.block.selection_actions.count = 0;
	const bool one = s->display != NULL && df_display_state_is_one(s->display);
	const df_item* item = one ? df_listing_find(&s->listing, s->display->item1_key) : NULL;
	const df_item* result_item = df_item_set_count(&s->selected) == 1 ? df_item_set_at(&s->selected, 0) : NULL;
	const dd_string folder = selected_result_folder(s, result_item);
	state.selection_folder_key = folder.len != 0 ? result_item->key : 0;
	if (folder.len != 0)
	{
		df_text_copy(dd_slice_of(state.block.selection_folder_buf, sizeof state.block.selection_folder_buf), folder);
		ui_update(&state.block.view, ID_SELECTION_FOLDER);
	}
	ui_show(&state.block.view, ID_SELECTION_FOLDER_ROW, folder.len != 0);
	if (item != NULL)
	{
		const int32_t rating = item->rating;
		selection_add_action(&state.block.selection_grading, state.block.selection_grade_items, DF_MAX_GRADING_ACTIONS,
		                     DF_CMD_MENU_RATE_OR_LABEL, rating < 0 ? DF_ICON_CANCEL : DF_ICON_TAG);
		if (df_file_type_has_trait(item->ft, DF_FILE_TRAIT_EDIT))
		{
			const df_command ratings[] = {DF_CMD_RATE_1, DF_CMD_RATE_2, DF_CMD_RATE_3, DF_CMD_RATE_4, DF_CMD_RATE_5};
			for (int32_t i = 0; i < (int32_t)(sizeof ratings / sizeof ratings[0]); ++i)
			{
				selection_add_action(&state.block.selection_grading, state.block.selection_grade_items,
				                     DF_MAX_GRADING_ACTIONS, rating == i + 1 ? DF_CMD_RATE_NONE : ratings[i],
				                     rating > i ? DF_ICON_STAR_SOLID : DF_ICON_STAR);
			}
		}
	}

	df_array rows;
	df_array_init(&rows, sizeof(df_selection_row));
	const bool comparing = df_display_is_comparison(s->display);
	ui_unbind(&state.block.view, ID_COMPARISON_TABLE);
	df_array_free(&state.compare_rows);
	dd_status result = df_view_state_create_selection_controls(s, false, &rows);
	if (result == DD_OK && comparing)
	{
		static const ui_field columns[] = {
			{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_selection_row, key)},
			{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_selection_row, label)},
			{.use = UI_USE_COLUMN,
		     .type = UI_TYPE_STRING,
		     .at = offsetof(df_selection_row, value),
		     .text = DD_STR("A"),
		     .width = 112},
			{.use = UI_USE_COLUMN,
		     .type = UI_TYPE_STRING,
		     .at = offsetof(df_selection_row, other_value),
		     .text = DD_STR("B"),
		     .width = 112},
		};
		state.compare_rows = rows;
		rows = (df_array){0};
		result = ui_bind(&state.block.view, ID_COMPARISON_TABLE,
		                 (ui_binding){.fields = columns,
		                              .field_count = sizeof columns / sizeof columns[0],
		                              .records = state.compare_rows.p,
		                              .count = (uint32_t)state.compare_rows.count,
		                              .stride = sizeof(df_selection_row),
		                              .generation = state.sel_props_generation + 1,
		                              .tags[0] = df_array_tag(&state.compare_rows)});
	}
	else if (result == DD_OK)
	{
		for (size_t i = 0; i < rows.count; ++i)
		{
			const df_selection_row* r = (const df_selection_row*)df_array_at(&rows, i);
			if (result_item != NULL && (r->command == DF_CMD_BROWSE_OPEN_CONTAININGFOLDER ||
			                            (df_item_is_folder(result_item) && r->icon == DF_ICON_FOLDER && r->has_link)))
			{
				continue;
			}
			const bool action_link = r->value.len == 0 &&
			                         (r->command == DF_CMD_TOOL_LOCATE || r->command == DF_CMD_EXPLORE_ITEM);
			if (action_link && !df_command_visible(r->command))
			{
				continue;
			}
			if (i < 2 && one && r->command == DF_CMD_NONE && dd_string_eq(r->label, df_tt(DF_T_SORT_BY_NAME)) &&
			    r->value.len != 0)
			{
				/* A selection row's value is interned. Bind the whole title, not just the heading buffer's prefix. */
				const dd_status bound = ui_bind_text(&state.block.view, ID_SELECTION_FORM_TITLE, r->value,
				                                     state.sel_props_generation + 1);
				if (bound != DD_OK)
				{
					df_log(df_cs("selection title"), dd_status_name(bound));
					df_text_copy(dd_slice_of(state.block.selection_form_title_buf,
					                         sizeof state.block.selection_form_title_buf),
					             r->value);
				}
				ui_show(&state.block.view, ID_SELECTION_FORM_TITLE, true);
				ui_update(&state.block.view, ID_SELECTION_FORM_TITLE);
				continue;
			}
			if (r->command != DF_CMD_NONE && r->label.len == 0 && r->value.len == 0)
			{
				if (one && selection_is_viewing_action(r->command))
				{
					selection_add_action(&state.block.selection_viewing, state.block.selection_view_items,
					                     DF_MAX_SELECTION_ACTIONS, r->command, (uint32_t)r->icon);
				}
				else
				{
					selection_add_action(&state.block.selection_actions, state.block.selection_action_items,
					                     DF_MAX_SELECTION_ACTIONS, r->command, (uint32_t)r->icon);
				}
				continue;
			}
			df_selection_prop_record* rec = (df_selection_prop_record*)df_array_push(&state.sel_props);
			if (rec == NULL)
			{
				break;
			}
			memset(rec, 0, sizeof *rec);
			rec->key = (uint64_t)i + 1u;
			rec->label = r->label;
			rec->value = r->value;
			rec->icon = (uint32_t)r->icon;
			rec->command = (uint32_t)r->command;
			rec->group = r->group;
			rec->important = r->important ? 1u : 0u;
			rec->has_link = r->has_link ? 1u : 0u;
			rec->interactive = r->has_link || action_link ? 1u : 0u;
			rec->link = r->link;
		}
	}
	df_array_free(&rows);
	if (result != DD_OK)
	{
		df_log(df_cs("selection properties"), dd_status_name(result));
	}
	ui_show(&state.block.view, ID_COMPARISON_TABLE, comparing && result == DD_OK);
	state.sel_props_generation += 1;

	ui_binding b;
	memset(&b, 0, sizeof b);
	b.fields = sel_prop_fields;
	b.field_count = (uint32_t)(sizeof sel_prop_fields / sizeof sel_prop_fields[0]);
	b.records = state.sel_props.p;
	b.count = (uint32_t)state.sel_props.count;
	b.stride = (uint32_t)sizeof(df_selection_prop_record);
	b.generation = state.sel_props_generation;
	b.tags[0] = df_array_tag(&state.sel_props);
	const dd_status bound = ui_bind(&state.block.view, ID_SELECTION_PROPS, b);
	if (bound != DD_OK)
	{
		df_log(df_cs("selection properties"), dd_status_name(bound));
	}
	ui_show(&state.block.view, ID_SELECTION_PROPS, bound == DD_OK && b.count != 0);
	ui_show(&state.block.view, ID_SELECTION_VIEWING, state.block.selection_viewing.count != 0);
	ui_update(&state.block.view, ID_SELECTION_VIEWING);
	ui_show(&state.block.view, ID_SELECTION_GRADING, state.block.selection_grading.count != 0);
	ui_update(&state.block.view, ID_SELECTION_GRADING);
	ui_show(&state.block.view, ID_SELECTION_ACTIONS, state.block.selection_actions.count != 0);
	ui_update(&state.block.view, ID_SELECTION_ACTIONS);
	ui_show(&state.block.view, ID_SELECTION_RULE,
	        (state.block.selection_grading.count != 0 || state.block.selection_actions.count != 0) && bound == DD_OK &&
	            b.count != 0);
}

static dd_status add_verbose_row(uint32_t depth, dd_string title, dd_string text, dd_view_u8 bytes, bool expanded)
{
	df_verbose_row* row = df_array_push(&state.verbose_rows);
	if (row == NULL)
	{
		return DD_NO_MEMORY;
	}
	uint32_t lines;
	if (!dd_size_to_u32(bytes.len / 4 + (bytes.len % 4 != 0 ? 1u : 0u), &lines))
	{
		return DD_LIMIT;
	}
	if (text.len == 0 && bytes.len != 0)
	{
		char size[48];
		snprintf(size, sizeof size, "%zu bytes", bytes.len);
		text = dd_arena_string(&state.verbose_titles, df_cs(size));
		if (text.p == NULL) return DD_NO_MEMORY;
	}
	const dd_string copied = dd_arena_string(&state.verbose_titles, title);
	if (copied.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	*row = (df_verbose_row){.key = state.verbose_rows.count,
	                        .title = copied,
	                        .text = text,
	                        .hex_lines = lines,
	                        .bytes = bytes,
	                        .depth = depth,
	                        .ui_state = expanded ? UI_ITEM_EXPANDED : 0};
	return DD_OK;
}

static dd_string verbose_block_name(df_metadata_standard standard)
{
	switch (standard)
	{
	case DF_METADATA_EXIF: return df_tt(DF_T_EXIF_METADATA_TITLE);
	case DF_METADATA_IPTC: return df_tt(DF_T_IPTC_METADATA_TITLE);
	case DF_METADATA_XMP: return df_tt(DF_T_XMP_METADATA_TITLE);
	case DF_METADATA_RAW: return df_tt(DF_T_RAW_METADATA_TITLE);
	case DF_METADATA_ICC: return df_tt(DF_T_ICC_METADATA_TITLE);
	case DF_METADATA_STRUCTURE: return df_cs("Structure");
	case DF_METADATA_MEDIA:
	case DF_METADATA_FFMPEG: return df_tt(DF_T_MEDIA_METADATA_TITLE);
	}
	return df_tt(DF_T_METADATA_TITLE);
}

static dd_status add_verbose_values(const df_metadata_kv_list* values, uint32_t base_depth, bool open_sections)
{
	for (size_t i = 0; i < values->items.count; ++i)
	{
		const df_metadata_kv* kv = df_array_at(&values->items, i);
		const dd_view_u8 raw = kv->detail_kind == DF_META_DETAIL_BINARY ? kv->detail.binary.bytes : (dd_view_u8){0};
		const uint32_t depth = base_depth + (uint32_t)df_max_i32(kv->depth, 0);
		const bool expanded = kv->open_by_default || (open_sections && kv->container && kv->depth == 0);
		dd_status st = add_verbose_row(depth, kv->key, kv->value, raw, expanded);
		if (st != DD_OK)
		{
			return st;
		}
		df_verbose_row* row = df_array_at(&state.verbose_rows, state.verbose_rows.count - 1);
		if (kv->detail_kind == DF_META_DETAIL_TEXT)
		{
			row->text = kv->detail.text;
		}
		else if (kv->detail_kind == DF_META_DETAIL_IMAGE)
		{
			row->image = kv->detail.image;
			if (row->image != NULL)
			{
				row->picture_size = (ld_size){row->image->pixels.width, row->image->pixels.height};
			}
		}
		else if (kv->detail_kind == DF_META_DETAIL_NUMERIC && kv->detail.numeric.values.len != 0)
		{
			const dd_view_u16 nums = kv->detail.numeric.values;
			const size_t columns = kv->detail.numeric.columns > 0 ? (size_t)kv->detail.numeric.columns : 1;
			size_t capacity;
			if (!dd_mul_size(nums.len, 7, &capacity)) return DD_LIMIT;
			const dd_slice_u8 buf = dd_arena_bytes(&state.verbose_titles, capacity);
			if (buf.p == NULL) return DD_NO_MEMORY;
			txt_str_out text = txt_str_out_make(buf);
			for (size_t j = 0; j < nums.len; ++j)
			{
				char value[16];
				snprintf(value, sizeof value, "%u", (unsigned)nums.p[j]);
				txt_str_join(&text, df_cs(value), df_cs(j % columns == 0 ? "\n" : "  "), false);
			}
			row->text = txt_str_out_text(&text);
		}
	}
	return DD_OK;
}

static dd_status add_verbose_streams(const df_array* streams)
{
	dd_status st = add_verbose_row(0, df_tt(DF_T_PROP_NAME_STREAMS), df_string_empty(), (dd_view_u8){0}, true);
	int32_t audio = 0;
	for (size_t i = 0; i < streams->count && st == DD_OK; ++i)
	{
		const df_av_stream_info* stream = df_array_at(streams, i);
		df_text_id type_id = DF_T_DATA;
		switch (stream->type)
		{
		case DF_AV_STREAM_VIDEO: type_id = DF_T_VIDEO; break;
		case DF_AV_STREAM_AUDIO: type_id = DF_T_AUDIO; break;
		case DF_AV_STREAM_SUBTITLE: type_id = DF_T_SUBTITLE; break;
		case DF_AV_STREAM_DATA:
		default: break;
		}
		const dd_string type = df_tt_prep(df_tt(type_id));
		char name[128], title[DF_LINE_CAP], color[128], rate[64], channels[64], depth[24], rotation[32];
		snprintf(name, sizeof name, "#%d %.*s", (int)stream->index, (int)type.len, type.p);
		dd_string stream_title = stream->type == DF_AV_STREAM_AUDIO
		                             ? df_format_audio_stream_name(stream, ++audio, dd_slice_of(title, sizeof title))
		                             : stream->title;
		if (stream_title.len == 0)
		{
			stream_title = stream->language;
		}
		if (stream_title.len == 0)
		{
			const df_fmt_arg index = df_arg_int(stream->index);
			stream_title = df_format(df_tt(DF_T_STREAM_NAME_FMT), (df_fmt_args){&index, 1},
			                         dd_slice_of(title, sizeof title));
		}
		st = add_verbose_row(1, df_cs(name), df_intern(stream_title), (dd_view_u8){0}, false);
		uint8_t format[DF_LINE_CAP], codec[128];
		txt_str_out f = txt_str_out_make(dd_slice_of(format, sizeof format));
		txt_str_out c = txt_str_out_make(dd_slice_of(codec, sizeof codec));
		txt_str_join(&c, stream->codec, df_cs(" "), false);
		if (stream->type == DF_AV_STREAM_VIDEO)
		{
			txt_str_join(&c, stream->profile, df_cs(" "), false);
			txt_str_join(&f, stream->pixel_format, df_cs("  "), false);
			if (stream->bit_depth > 0)
			{
				snprintf(depth, sizeof depth, "%dbit", (int)stream->bit_depth);
				txt_str_join(&f, df_cs(depth), df_cs("  "), false);
			}
			txt_str_join(&f, df_av_colour_text(stream, dd_slice_of(color, sizeof color)), df_cs("  "), false);
			if (stream->hdr_transfer.len != 0)
			{
				txt_str_join(&f, df_cs("HDR"), df_cs("  "), false);
				txt_str_join(&f, stream->hdr_transfer, df_cs(" "), false);
			}
			txt_str_join(&f, df_av_scan_text(stream), df_cs("  "), false);
		}
		else if (stream->type == DF_AV_STREAM_AUDIO)
		{
			if (stream->audio_sample_rate > 0)
				txt_str_join(&f,
				             df_format_audio_sample_rate((uint32_t)stream->audio_sample_rate,
				                                         dd_slice_of(rate, sizeof rate)),
				             df_cs("  "), false);
			if (stream->audio_channels > 0)
				txt_str_join(&f,
				             df_format_audio_channels(stream->audio_channels, dd_slice_of(channels, sizeof channels)),
				             df_cs("  "), false);
			if (stream->audio_sample_type != DF_AUDIO_SAMPLE_NONE)
				txt_str_join(&f, df_format_audio_sample_type(stream->audio_sample_type), df_cs("  "), false);
		}
		if (stream->rotation != 0)
		{
			snprintf(rotation, sizeof rotation, "rotation=%d", (int)stream->rotation);
			txt_str_join(&f, df_cs(rotation), df_cs("  "), false);
		}
		const dd_string fields[] = {txt_str_out_text(&c), stream->fourcc.len == 4 ? stream->fourcc : df_string_empty(),
		                            txt_str_out_text(&f)};
		const dd_string labels[] = {df_tt(DF_T_TABLE_CODEC), df_cs("FourCC"), df_tt(DF_T_TABLE_FORMAT)};
		for (size_t j = 0; j < sizeof fields / sizeof fields[0] && st == DD_OK; ++j)
		{
			if (fields[j].len > 0) st = add_verbose_row(2, labels[j], df_intern(fields[j]), (dd_view_u8){0}, false);
		}
		if (st == DD_OK)
		{
			st = add_verbose_values(&stream->metadata, 2, false);
		}
	}
	return st;
}

static void release_verbose_pictures(const df_array* rows)
{
	draw_textures* textures = pf_textures();
	for (size_t i = 0; i < rows->count; ++i)
	{
		df_verbose_row* row = df_array_at(rows, i);
		if (textures != NULL && row->texture.generation != 0)
		{
			draw_textures_remove(textures, row->texture);
			row->texture = (draw_texture_ref){0};
		}
	}
}

static uint32_t verbose_detail(const df_array* rows, const ui_event* e, ui_reply* reply)
{
	const uint64_t key = e->type == UI_Q_LINE ? (uint64_t)e->in.value : e->item;
	if (key == 0 || key > rows->count) return UI_DEFAULT;
	df_verbose_row* row = df_array_at(rows, (size_t)key - 1);
	if (e->type == UI_Q_LINE && e->item < row->hex_lines)
	{
		const size_t offset = (size_t)e->item * 4;
		const size_t remaining = row->bytes.len - offset;
		const dd_view_u8 bytes = dd_view_u8_make(row->bytes.p + offset, remaining < 4 ? remaining : 4);
		uint8_t hex[9];
		size_t len = 0;
		dd_status result = txt_str_to_hex(bytes, false, false, dd_slice_of(hex, sizeof hex), &len);
		if (result == DD_OK) result = ui_reply_text(reply, dd_string_make(hex, len));
		if (result == DD_OK) return UI_ANSWERED;
		df_log(df_cs("metadata hex"), dd_status_name(result));
	}
	else if (e->type == UI_Q_PICTURE && row->image != NULL && pf_textures() != NULL)
	{
		if (row->texture.generation == 0)
		{
			const dd_status result = draw_textures_put(pf_textures(), df_image_view(row->image), &row->texture);
			if (result != DD_OK)
			{
				df_log(df_cs("metadata picture"), dd_status_name(result));
				return UI_DEFAULT;
			}
		}
		ui_reply_picture(reply, row->texture, row->picture_size);
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

static void sync_verbose_rows(const df_display_state* display)
{
	const df_av_media_info empty = {0};
	const df_av_media_info* info = display != NULL ? &display->player_media_info : &empty;
	const uint64_t key = display != NULL ? display->item1_key : 0;
	if (display == state.verbose_display && key == state.verbose_key && info->metadata.p == state.verbose_blocks &&
	    info->streams.p == state.verbose_streams && info->metadata.count == state.verbose_block_count &&
	    info->streams.count == state.verbose_stream_count)
	{
		return;
	}
	ui_unbind(&state.block.view, ID_VERBOSE_TREE);
	release_verbose_pictures(&state.verbose_rows);
	if (state.verbose_rows.stride == 0) df_array_init(&state.verbose_rows, sizeof(df_verbose_row));
	df_array_clear(&state.verbose_rows);
	dd_arena_free(&state.verbose_titles);
	if (display != NULL)
	{
		dd_arena_init_growable(&state.verbose_titles, df_alloc(), 4096);
	}
	df_display_state_release(state.verbose_display);
	state.verbose_display = display != NULL ? df_display_state_retain(display) : NULL;
	dd_status st = info->streams.count == 0 ? DD_OK : add_verbose_streams(&info->streams);
	for (size_t i = 0; i < info->metadata.count && st == DD_OK; ++i)
	{
		const df_metadata_block* block = df_array_at(&info->metadata, i);
		if (!verbose_block_visible(block)) continue;
		const dd_string name = verbose_block_name(block->standard);
		const dd_string size = block->bytes ? df_format_magnitude(block->bytes) : df_string_empty();
		size_t count = 0;
		for (size_t j = 0; j < block->values.items.count; ++j)
		{
			const df_metadata_kv* row = df_array_at(&block->values.items, j);
			count += !row->container;
		}
		char buf[256];
		snprintf(buf, sizeof buf, "%.*s  (%.*s%s%zu values%s)", (int)name.len, name.p, (int)size.len,
		         size.len ? size.p : (const uint8_t*)"", size.len ? ", " : "", count,
		         block->parsed ? "" : ", not understood");
		st = add_verbose_row(0, df_cs(buf), df_string_empty(), (dd_view_u8){0}, true);
		const bool xmp = block->standard == DF_METADATA_XMP;
		if (st == DD_OK) st = add_verbose_values(&block->values, 1, xmp);
		if (st == DD_OK && block->raw != NULL && (!xmp || !block->parsed || count == 0))
			st = add_verbose_row(1, df_cs("Raw data"), df_string_empty(), df_bytes_view(block->raw), false);
	}
	if (st == DD_OK && state.verbose_rows.count > 0)
	{
		static const ui_field fields[] = {
			{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_verbose_row, key)},
			{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_verbose_row, title)},
			{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = offsetof(df_verbose_row, text)},
			{.use = UI_USE_BODY, .type = UI_TYPE_U32, .at = offsetof(df_verbose_row, hex_lines)},
			{.use = UI_USE_ASPECT, .type = UI_TYPE_WH32, .at = offsetof(df_verbose_row, picture_size)},
			{.use = UI_USE_DEPTH, .type = UI_TYPE_U32, .at = offsetof(df_verbose_row, depth)},
			{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_verbose_row, ui_state)},
		};
		st = ui_bind(&state.block.view, ID_VERBOSE_TREE,
		             (ui_binding){.fields = fields,
		                          .field_count = sizeof fields / sizeof fields[0],
		                          .records = state.verbose_rows.p,
		                          .count = (uint32_t)state.verbose_rows.count,
		                          .stride = sizeof(df_verbose_row),
		                          .tags[0] = df_array_tag(&state.verbose_rows)});
	}
	if (st != DD_OK)
	{
		df_log(df_cs("verbose metadata"), dd_status_name(st));
		df_array_clear(&state.verbose_rows);
	}
	state.verbose_key = key;
	state.verbose_blocks = info->metadata.p;
	state.verbose_streams = info->streams.p;
	state.verbose_block_count = info->metadata.count;
	state.verbose_stream_count = info->streams.count;
}

static void copy_verbose_metadata(void)
{
	df_array out;
	df_array_init(&out, sizeof(uint8_t));
	dd_status result = DD_OK;
	for (size_t i = 0; i < state.verbose_rows.count && result == DD_OK; ++i)
	{
		const df_verbose_row* row = df_array_at(&state.verbose_rows, i);
		if (out.count != 0) result = df_array_append(&out, dd_string_bytes(df_cs("\r\n")));
		for (uint32_t j = 0; j < row->depth && result == DD_OK; ++j)
			result = df_array_append(&out, dd_string_bytes(df_cs("\t")));
		const dd_string parts[] = {row->title,
		                           row->text.len != 0 && row->title.len != 0 ? df_cs(": ") : df_string_empty(),
		                           row->text};
		for (size_t j = 0; j < sizeof parts / sizeof parts[0] && result == DD_OK; ++j)
			if (parts[j].len != 0) result = df_array_append(&out, dd_string_bytes(parts[j]));
	}
	if (result == DD_OK && out.count != 0)
		result = pf_clipboard_set(&(pf_clip_data){.text = dd_string_make(out.p, out.count)});
	if (result != DD_OK) df_log(df_cs("copy metadata"), dd_status_name(result));
	df_array_free(&out);
}

static size_t selection_description_fields(const df_view_state* s, df_text_field fields[DF_DESC_FIELDS])
{
	const df_display_state* d = s->display;
	const df_item* item = d != NULL && df_display_state_is_one(d) ? df_listing_find(&s->listing, d->item1_key) : NULL;
	const df_item_metadata* md = item != NULL ? df_item_metadata_of(item) : NULL;
	if (md == NULL)
	{
		return 0;
	}
	size_t count = df_descriptive_fields(md, (df_text_field_slice){fields, 3});
	df_windows_difference windows[3];
	const size_t differences = df_windows_differences(md, &d->player_media_info.windows,
	                                                  (df_windows_difference_slice){windows, 3});
	for (size_t i = 0; i < differences; ++i)
	{
		fields[count++] = (df_text_field){windows[i].id, windows[i].name, windows[i].text, false};
	}
	return count;
}

static dd_status description_text(df_array* out, const df_text_field* fields, size_t count, size_t offsets[])
{
	df_array_clear(out);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string prefix[] = {
			i > 0 ? df_cs("\n\n") : df_string_empty(),
			count > 1 ? fields[i].name : df_string_empty(),
			count > 1 ? df_cs(":\n") : df_string_empty(),
		};
		for (size_t j = 0; j < sizeof prefix / sizeof prefix[0]; ++j)
		{
			if (prefix[j].len > 0)
			{
				const dd_status result = df_array_append(out, dd_view_of(prefix[j].p, prefix[j].len));
				if (result != DD_OK)
				{
					return result;
				}
			}
		}
		offsets[i] = out->count;
		const dd_status result = df_array_append(out, dd_view_of(fields[i].text.p, fields[i].text.len));
		if (result != DD_OK)
		{
			return result;
		}
	}
	return DD_OK;
}

static void description_summary(df_description_row* row, const df_text_field* field)
{
	uint8_t buf[sizeof row->summary / 2];
	const dd_slice_u8 out = dd_slice_of(buf, sizeof buf);
	df_text_copy(out, field->name);
	df_text_append(out, df_cs(": "));
	const dd_string text = df_text_append(out, field->duplicate ? df_tt(DF_T_DUPLICATE_TEXT) : field->text);
	size_t written = 0;
	bool space = false;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t ch = text.p[i];
		if (ch <= ' ')
		{
			space = written != 0;
			continue;
		}
		if (space)
		{
			row->summary[written++] = ' ';
			space = false;
		}
		if (ch == '&')
		{
			row->summary[written++] = '&';
		}
		row->summary[written++] = ch;
	}
	row->summary[written] = '\0';
}

static dd_status description_links(df_array* links, dd_string text)
{
	df_array_clear(links);
	size_t count = 0;
	dd_status result = txt_str_url_extract_all(text, (dd_slice_string){NULL, 0}, &count);
	if (result == DD_TOO_SMALL)
	{
		result = df_array_reserve(links, count);
		if (result == DD_OK)
		{
			result = txt_str_url_extract_all(text, (dd_slice_string){(dd_string*)links->p, count}, &count);
			if (result == DD_OK)
			{
				links->count = count;
			}
		}
	}
	return result;
}

static void description_set_open(df_items_view_block* b, uint32_t index, bool open)
{
	b->desc_rows[index].toggle.icon = open ? DF_ICON_DOWN : DF_ICON_RIGHT;
	ui_show(&b->view, ID_DESC_BODY + index, open);
	ui_update(&b->view, ID_DESC_TOGGLE + index);
}

static bool description_rows_match(const df_items_view_block* b, const df_text_field* fields, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		const df_description_row* row = &b->desc_rows[i];
		if (!dd_string_eq(row->field_id, fields[i].id) || row->body.bound.len != fields[i].text.len)
		{
			return false;
		}
	}
	return count == DF_DESC_FIELDS || b->desc_rows[count].field_id.len == 0;
}

static dd_status bind_description_rows(df_items_view_block* b, const df_text_field* fields, const size_t offsets[],
                                       size_t count, bool same_item)
{
	dd_string prior_open[DF_DESC_FIELDS] = {0};
	for (uint32_t i = 0; i < DF_DESC_FIELDS; ++i)
	{
		df_description_row* row = &b->desc_rows[i];
		if (same_item && row->toggle.icon == DF_ICON_DOWN)
		{
			prior_open[i] = row->field_id;
		}
		row->field_id = df_string_empty();
		ui_unbind(&b->view, ID_DESC_BODY + i);
		ui_show(&b->view, ID_DESC_ROW + i, false);
	}
	for (uint32_t i = 0; i < count; ++i)
	{
		df_description_row* row = &b->desc_rows[i];
		const dd_string body = dd_string_make(b->desc_text.p + offsets[i], fields[i].text.len);
		const dd_status result = ui_bind_text(&b->view, ID_DESC_BODY + i, body, b->desc_generation);
		if (result != DD_OK)
		{
			return result;
		}
		bool open = count == 1 || (!same_item && i == 0);
		bool known = false;
		for (size_t j = 0; j < DF_DESC_FIELDS; ++j)
		{
			known |= dd_string_eq(fields[i].id, prior_open[j]);
		}
		row->field_id = fields[i].id;
		description_summary(row, &fields[i]);
		description_set_open(b, i, open || known);
		ui_show(&b->view, ID_DESC_TOGGLE + i, count > 1);
		ui_show(&b->view, ID_DESC_ROW + i, true);
	}
	return DD_OK;
}

static void sync_description(const df_view_state* s)
{
	df_items_view_block* b = &state.block;
	if (b->desc_text.stride == 0)
	{
		df_array_init(&b->desc_text, 1);
		df_array_init(&b->desc_pending, 1);
		df_array_init(&b->desc_links, sizeof(dd_string));
	}
	df_text_field fields[DF_DESC_FIELDS];
	const size_t count = selection_description_fields(s, fields);
	const uint64_t key = count > 0 ? s->display->item1_key : 0;
	size_t offsets[DF_DESC_FIELDS];
	const dd_status result = description_text(&b->desc_pending, fields, count, offsets);
	const dd_string text = dd_string_make(b->desc_pending.p, b->desc_pending.count);
	const dd_string old_text = dd_string_make(b->desc_text.p, b->desc_text.count);
	if (result != DD_OK || key != b->desc_item || !dd_string_eq(text, old_text) ||
	    !description_rows_match(b, fields, count))
	{
		const bool same_item = key == b->desc_item;
		df_array_clear(&b->desc_links);
		b->desc_item = 0;
		b->desc_generation += 1;
		if (result != DD_OK)
		{
			(void)bind_description_rows(b, fields, offsets, 0, false);
			df_log(df_cs("selection description"), dd_status_name(result));
		}
		else
		{
			const df_array old = b->desc_text;
			b->desc_text = b->desc_pending;
			b->desc_pending = old;
			const dd_status bound = bind_description_rows(b, fields, offsets, count, same_item);
			if (bound == DD_OK)
			{
				b->desc_item = key;
				const dd_status links = description_links(&b->desc_links, text);
				if (links != DD_OK)
				{
					df_log(df_cs("description links"), dd_status_name(links));
				}
			}
			else
			{
				df_log(df_cs("description binding"), dd_status_name(bound));
			}
		}
		ui_show(&b->view, ID_DESC_URLS, b->desc_links.count != 0);
		ui_show(&b->view, ID_DESC_SECTION, b->desc_item != 0);
	}
	if (b->desc_item != 0)
	{
		const dd_string title = count == 1 ? fields[0].name : df_tt(DF_T_PROP_NAME_DESCRIPTION);
		if (!dd_string_eq(df_cs(b->desc_title_buf), title))
		{
			df_text_copy(dd_slice_of(b->desc_title_buf, sizeof b->desc_title_buf), title);
			ui_update(&b->view, ID_DESC_TITLE);
		}
	}
}

static void open_description_link(dd_string url, uint16_t via)
{
	if (via == UI_VIA_AGENT)
	{
		ui_agent_options options;
		ui_agent_command_line_options(&df_command_line_get()->agent, &options);
		if (!ui_agent_allows(&options.allow, UI_AGENT_TIER_LAUNCH))
		{
			df_log(df_cs("open description link"), dd_status_name(DD_ACCESS_DENIED));
			return;
		}
	}
	const dd_status result = sys_open_url(url, NULL);
	if (result != DD_OK)
	{
		df_log(df_cs("open description link"), dd_status_name(result));
	}
}

static dd_status reply_description_links(ui_reply* reply, const df_items_view_block* b)
{
	df_array label;
	df_array_init(&label, 1);
	dd_status result = DD_OK;
	for (size_t i = 0; i < b->desc_links.count && result == DD_OK; ++i)
	{
		const dd_string url = *(const dd_string*)df_array_at(&b->desc_links, i);
		dd_string title = url;
		if (memchr(url.p, '&', url.len) != NULL)
		{
			size_t capacity;
			result = dd_mul_size(url.len, 2, &capacity) ? df_array_reserve(&label, capacity) : DD_TOO_LARGE;
			if (result != DD_OK)
			{
				break;
			}
			size_t length = 0;
			for (size_t j = 0; j < url.len; ++j)
			{
				if (url.p[j] == '&')
				{
					label.p[length++] = '&';
				}
				label.p[length++] = url.p[j];
			}
			title = dd_string_make(label.p, length);
		}
		const ui_choice choice = {.text = title,
		                          .icon = DF_ICON_LINK,
		                          .command = DF_DESC_OPEN_LINK,
		                          .item = ((uint64_t)b->desc_generation << 32) | (uint64_t)(i + 1)};
		result = ui_reply_choice(reply, &choice);
	}
	df_array_free(&label);
	return result;
}

/* Match the title label's link numbers, including repeated addresses. */
typedef struct df_title_links
{
	dd_string text;
	txt_str_range ranges[16];
	size_t count;
} df_title_links;

static df_title_links selection_title_links(void)
{
	df_title_links links = {.text = state.block.selection_form_title.bound};
	const txt_str_range_slice ranges = {links.ranges, sizeof links.ranges / sizeof links.ranges[0]};
	if (txt_str_url_ranges(links.text, ranges, &links.count) != DD_OK) links.count = 0;
	return links;
}

static dd_string title_address(const df_title_links* links, size_t index)
{
	const txt_str_range range = links->ranges[index];
	return dd_string_make(links->text.p + range.start, range.end - range.start);
}

static dd_status reply_title_links(ui_reply* reply)
{
	const df_title_links links = selection_title_links();
	const uint64_t generation = (uint64_t)state.sel_props_generation << 32;
	dd_status result = DD_OK;
	if (state.title_link != 0 && state.title_link <= links.count)
	{
		const uint64_t item = generation | state.title_link;
		const ui_choice open = {.text = df_tt(DF_T_OPEN_LINK),
		                        .icon = DF_ICON_LINK,
		                        .command = DF_TITLE_OPEN_LINK,
		                        .item = item};
		const ui_choice address = {.text = df_tt(DF_T_COPY_LINK_ADDRESS),
		                           .icon = DF_ICON_EDIT_COPY,
		                           .command = DF_TITLE_COPY_LINK,
		                           .item = item};
		result = ui_reply_choice(reply, &open);
		if (result == DD_OK) result = ui_reply_choice(reply, &address);
	}
	else
	{
		for (size_t i = 0; i < links.count && result == DD_OK; ++i)
		{
			const dd_string url = title_address(&links, i);
			char escaped[DF_LINE_CAP], label[DF_LINE_CAP];
			size_t len = 0;
			for (size_t j = 0; j < url.len && len + 1 < sizeof escaped; ++j)
			{
				if (url.p[j] == '&') escaped[len++] = '&';
				escaped[len++] = (char)url.p[j];
			}
			const dd_string text = df_format1(df_tt(DF_T_OPEN_LINK_FMT), dd_string_make((const uint8_t*)escaped, len),
			                                  dd_slice_of(label, sizeof label));
			const ui_choice open = {.text = text,
			                        .icon = DF_ICON_LINK,
			                        .command = DF_TITLE_OPEN_LINK,
			                        .item = generation | (uint64_t)(i + 1)};
			result = ui_reply_choice(reply, &open);
		}
	}
	const ui_choice copy = {.text = df_tt(DF_T_COPY_TITLE),
	                        .icon = DF_ICON_EDIT_COPY,
	                        .command = DF_TITLE_COPY,
	                        .item = generation};
	return result == DD_OK ? ui_reply_choice(reply, &copy) : result;
}

static void title_command(const ui_event* e)
{
	if ((e->item >> 32) != state.sel_props_generation) return;
	const df_title_links links = selection_title_links();
	const uint32_t index = (uint32_t)e->item;
	if (links.text.len == 0 || (e->id != DF_TITLE_COPY && (index == 0 || index > links.count))) return;
	const dd_string text = e->id == DF_TITLE_COPY ? links.text : title_address(&links, index - 1);
	if (e->id == DF_TITLE_OPEN_LINK)
	{
		open_description_link(text, e->via);
		return;
	}
	if (e->via == UI_VIA_AGENT)
	{
		ui_agent_options options;
		ui_agent_command_line_options(&df_command_line_get()->agent, &options);
		if (!ui_agent_allows(&options.allow, UI_AGENT_TIER_WRITE)) return;
	}
	const dd_status result = pf_clipboard_set(&(pf_clip_data){.text = text});
	if (result != DD_OK) df_log(df_cs("copy selection title"), dd_status_name(result));
}

static float items_round_px(float v)
{
	return floorf(v + 0.5f);
}

static float compare_split_at(const ui_view* view, const ui_viewer_state* v)
{
	const ld_rectf b = v->control.bounds;
	const float x = state.compare_pointer.x - view->bounds.x - b.x;
	return b.width > 2.0f ? df_clamp_f32(x, 1.0f, b.width - 1.0f) / b.width : 0.5f;
}

/* A viewer lays its pictures out in its pixels, each edge rounded as ui_px_rect rounds it. The model's zoom layout and
   each picture's decode are in the same pixels: the model's anchors then meet the viewer's, and a picture is decoded
   at the size the screen shows it, on a high-DPI screen too. */
ld_sizef df_view_viewer_port(const ui_view* view, const ui_control* ctl)
{
	const float scale = view->scale > 0.0f ? view->scale : 1.0f;
	if (ctl->bounds.width > 0.0f && ctl->bounds.height > 0.0f)
	{
		const ld_rectf b = ctl->bounds;
		return (ld_sizef){items_round_px((b.x + b.width) * scale) - items_round_px(b.x * scale),
		                  items_round_px((b.y + b.height) * scale) - items_round_px(b.y * scale)};
	}
	const float width = view->bounds.width > 0.0f ? view->bounds.width : 1280.0f;
	const float height = view->bounds.height > 0.0f ? view->bounds.height : 720.0f;
	return (ld_sizef){items_round_px(width * scale), items_round_px(height * scale)};
}

/* The photo's viewer - the zoom viewer across the client area while zoomed, else the media pane's - and the model's
   layout of what it shows, from the viewer's bounds now. */
static void sync_pictures(df_view_state* s, df_display_state* d, bool zoomed)
{
	ui_viewer_state* v = zoomed ? &state.block.zoom_viewer : &state.block.media_viewer;
	if (d != NULL)
	{
		const float scale = state.block.view.scale > 0.0f ? state.block.view.scale : 1.0f;
		const bool inspecting = ui_viewer_inspecting(&state.block.view, ID_ZOOM_VIEWER) ||
		                        ui_viewer_inspecting(&state.block.view, ID_MEDIA_VIEWER);
		const df_zoom_view_state* zs = df_display_is_comparison(d) ? &d->comparison_zoom.primary
		                                                           : &s->common_display_state.zoom;
		const float gap = zoomed ? 2.0f : (float)DF_COMPARE_GAP;
		df_display_state_layout_pictures(d, s, zs, df_view_viewer_port(&state.block.view, &v->control), gap * scale,
		                                 inspecting, pf_textures());
	}
	sync_viewer_state(v, s, d);
	if (!zoomed)
	{
		v->overlay = df_display_is_comparison(d) && d->can_zoom && !d->is_compare_video && v->texture.generation != 0 &&
		             v->other.generation != 0;
		v->hold_cursor = UI_CURSOR_SIZE_H;
	}
	else if (d != NULL && d->comparing)
	{
		v->compare = UI_COMPARE_SPLIT;
		v->split = compare_split_at(&state.block.view, v);
		v->fit = UI_VIEWER_FIT;
	}
	if (zoomed && d != NULL)
	{
		df_zoom_nav_sync(&state.zoom_nav, &state.block.view, ID_ZOOM_VIEWER, &state.block.zoom_viewer, s, false, 0.0f);
	}
	else
	{
		df_zoom_nav_clear(&state.zoom_nav, &state.block.zoom_viewer);
	}
	ui_update(&state.block.view, zoomed ? ID_ZOOM_VIEWER : ID_MEDIA_VIEWER);
}

/* After the view or its pixels change size: the picture is laid out again in the viewer's new bounds. */
static void relayout_pictures(df_view_state* s)
{
	df_display_state* d = s != NULL ? s->display : NULL;
	if (d == NULL)
	{
		return;
	}
	if (df_display_is_zoom_mode(d) || d->comparing)
	{
		sync_pictures(s, d, true);
	}
	else if (state.block.root_switch.shown == 0u && state.block.media_switch.shown == 1u)
	{
		sync_pictures(s, d, false);
	}
}

/* docs/zoom.md#the-wheel: the wheel the preview pane's controls leave steps through the items while the pane has no
   column of details to scroll - its end is no edge to fall off into the next item - and always over the zoomed
   picture across the view. */
static bool items_picture_wheel(df_view_state* s, const ui_input* in)
{
	if (!state.shown || in->kind != UI_IN_WHEEL || state.block.preview.display != NULL ||
	    state.active_monitor_kind == DF_MEDIA_PRES_C64_DISK)
	{
		return false;
	}
	if (state.block.root_switch.shown == 0u)
	{
		const ui_scroll_state* pane = &state.block.media_scroll;
		const ui_table_state* table = &state.block.comparison_table;
		if (!ld_rectf_contains(pane->control.bounds, in->at) ||
		    pane->scroll.content.height > (double)pane->scroll.viewport.height + 0.5 ||
		    df_view_scrolls_at(&table->control, &table->items.scroll, in->at))
		{
			return false;
		}
	}
	return df_view_wheel_navigate(s, &state.wheel, in);
}

static bool fit_items_monitor(void)
{
	ui_canvas_state* canvas = &state.block.media_monitor;
	const uint32_t kind = state.active_monitor_kind;
	const bool audio = kind == DF_MEDIA_PRES_AUDIO || kind == DF_MEDIA_PRES_SID || kind == DF_MEDIA_PRES_TRACKER;
	/* Ask for the viewport; UI_SCROLL_FIT leaves room for the same panels it leaves below a photo. */
	const bool commodore = kind == DF_MEDIA_PRES_C64_DISK || kind == DF_MEDIA_PRES_C64_CARTRIDGE;
	const float height = audio || commodore ? state.block.view.bounds.height : 0.0f;
	if (canvas->height_extra == height)
	{
		return false;
	}
	canvas->height_extra = height;
	canvas->height_per_width = height > 0.0f ? 1.0f : 0.0f;
	return true;
}

void df_media_update_timeline(const df_view_state* s, ui_view* view, df_media_clocks* clocks, uint32_t elapsed_id,
                              uint32_t duration_id, uint32_t scrubber_id)
{
	const df_display_state* d = s->display;
	double tracks[2] = {0};
	if (d->is_compare_video)
	{
		df_display_state_compare_video_durations(d, s, tracks);
	}
	const double length = d->is_compare_video ? fmax(tracks[0], tracks[1]) : df_display_playback_duration(d);
	const double elapsed = d->is_compare_video ? length * d->compare_video_pos / 1000.0 : df_display_playback_pos(d);
	if (clocks->elapsed[0] == '\0' || clocks->elapsed_seconds != (int32_t)elapsed)
	{
		clocks->elapsed_seconds = (int32_t)elapsed;
		(void)df_format_duration(clocks->elapsed_seconds, dd_slice_of(clocks->elapsed, sizeof clocks->elapsed));
		ui_update(view, elapsed_id);
	}
	if (clocks->duration[0] == '\0' || clocks->duration_seconds != (int32_t)length)
	{
		clocks->duration_seconds = (int32_t)length;
		(void)df_format_duration(clocks->duration_seconds, dd_slice_of(clocks->duration, sizeof clocks->duration));
		ui_update(view, duration_id);
	}

	ui_slider_state* slider = ui_state(view, scrubber_id);
	slider->wheel_step = length > 0.0 ? 1000.0 * df_setting()->seek_step / length : 0.0;
	bool changed = false;
	for (size_t i = 0; i < 2; ++i)
	{
		const float fraction = length > 0.0 ? (float)(tracks[i] / length) : 0.0f;
		changed = changed || slider->track_fraction[i] != fraction;
		slider->track_fraction[i] = fraction;
	}
	const double value = d->is_compare_video ? (double)d->compare_video_pos
	                     : length > 0.0      ? df_clamp_f64((elapsed / length) * 1000.0, 0.0, 1000.0)
	                                         : 0.0;
	if (!slider->dragging && slider->value != value)
	{
		slider->value = value;
		changed = true;
	}
	const bool seekable = d->is_compare_video || df_display_state_can_seek_steps(d);
	if (((slider->control.flags & UI_DISABLED) == 0) != seekable)
	{
		ui_enable(view, scrubber_id, seekable);
	}
	else if (changed)
	{
		ui_changed(view, scrubber_id, 0);
	}
}

void df_view_items_update_playback(const df_view_state* s)
{
	if (state.block.root_switch.shown != 0 || s->display == NULL ||
	    !(s->display->is_compare_video || df_display_state_can_play_media(s->display)))
	{
		return;
	}
	df_items_view_block* b = &state.block;
	const uint32_t icon = df_display_state_is_playing(s->display) ? DF_ICON_PAUSE : DF_ICON_PLAY;
	if (b->video_play_pause.icon != icon)
	{
		b->video_play_pause.icon = icon;
		ui_update(&b->view, ID_VIDEO_PLAY_PAUSE);
	}
	df_media_update_timeline(s, &b->view, &b->clocks, ID_VIDEO_ELAPSED, ID_VIDEO_DURATION, ID_VIDEO_SCRUBBER);
}

static void sync_tracker_bank(df_tracker_tune_render* tracker)
{
	const df_tracker_tune_details* details = df_tracker_tune_render_details(tracker);
	if (details == state.bank_details)
	{
		df_tracker_tune_details_release(details);
		return;
	}
	ui_view* view = &state.block.view;
	if (state.bank_details != NULL)
	{
		df_tracker_bank_free(&state.bank, view, ID_TRACKER_SAMPLES, ID_TRACKER_INSTRUMENTS);
		df_tracker_tune_details_release(state.bank_details);
	}
	state.bank_details = details;
	if (details != NULL)
	{
		df_tracker_bank_init(&state.bank);
		df_tracker_bank_bind(&state.bank, view, ID_TRACKER_SAMPLES, ID_TRACKER_INSTRUMENTS, details);
	}
	ui_show(view, ID_TRACKER_SAMPLES_PANEL, state.block.samples_table.items.binding.count != 0);
	ui_show(view, ID_TRACKER_INSTRUMENTS_PANEL, state.block.instruments_table.items.binding.count != 0);
}

static void sync_media_pane(df_view_state* s)
{
	df_display_state* d = s->display;
	const bool zoomed = df_display_is_zoom_mode(d) || (d != NULL && d->comparing);
	state.block.root_switch.shown = zoomed ? 1u : 0u;
	ui_update(&state.block.view, ID_ROOT_SWITCH);

	if (zoomed)
	{
		sync_tracker_bank(NULL);
		df_c64_picture_clear(&state.c64_picture, &state.block.view, ID_MEDIA_C64_FRAME);
		df_media_monitor_clear(&state.monitor);
		sync_pictures(s, d, true);
		return;
	}
	df_zoom_nav_clear(&state.zoom_nav, &state.block.zoom_viewer);

	const df_media_presentation pres = df_classify_media_presentation(s, d, false);
	sync_tracker_bank(pres.has_below_bank ? d->tracker : NULL);
	if (state.active_monitor_kind != (uint32_t)pres.kind)
	{
		df_media_monitor_clear(&state.monitor);
	}
	state.active_monitor_kind = (uint32_t)pres.kind;
	if (pres.kind != DF_MEDIA_PRES_C64_RUNNING)
	{
		df_c64_picture_clear(&state.c64_picture, &state.block.view, ID_MEDIA_C64_FRAME);
	}

	switch (pres.kind)
	{
	case DF_MEDIA_PRES_COMPARISON:
		if (!pres.picture)
		{
			state.block.media_switch.shown = 0u;
			break;
		}
		/* fall through */
	case DF_MEDIA_PRES_PHOTO:
		state.block.media_switch.shown = 1u;
		sync_pictures(s, d, false);
		break;
	case DF_MEDIA_PRES_VIDEO:
		state.block.media_switch.shown = 2u;
		df_view_items_video_frame_changed(d);
		break;
	case DF_MEDIA_PRES_COLLAGE:
		state.block.media_switch.shown = 3u;
		state.block.media_collage.updates += 1;
		ui_update(&state.block.view, ID_MEDIA_COLLAGE);
		break;
	case DF_MEDIA_PRES_SID:
	case DF_MEDIA_PRES_TRACKER:
	case DF_MEDIA_PRES_AUDIO:
	case DF_MEDIA_PRES_C64_CARTRIDGE:
	case DF_MEDIA_PRES_C64_DISK:
		state.block.media_switch.shown = 4u;
		(void)fit_items_monitor();
		state.block.media_monitor.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_SNAPSHOT |
		                                  (pres.kind == DF_MEDIA_PRES_C64_CARTRIDGE ||
		                                           pres.kind == DF_MEDIA_PRES_C64_DISK
		                                       ? UI_CANVAS_STEP
		                                       : UI_CANVAS_KEYS);
		state.block.media_monitor.updates += 1;
		ui_update(&state.block.view, ID_MEDIA_MONITOR);
		break;
	case DF_MEDIA_PRES_C64_RUNNING:
		state.block.media_switch.shown = 0u;
		state.block.media_c64_controls.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS | UI_CANVAS_TEXT |
		                                       UI_CANVAS_STEP | UI_CANVAS_SNAPSHOT;
		(void)df_c64_picture_sync(&state.c64_picture, &state.block.view, ID_MEDIA_C64_FRAME, d);
		state.block.media_c64_controls.updates += 1;
		ui_update(&state.block.view, ID_MEDIA_C64_CONTROLS);
		break;
	case DF_MEDIA_PRES_NONE:
	case DF_MEDIA_PRES_ARCHIVE:
	case DF_MEDIA_PRES_DOCUMENT: state.block.media_switch.shown = 0u; break;
	}
	ui_show(&state.block.view, ID_MEDIA_C64_PANEL, pres.kind == DF_MEDIA_PRES_C64_RUNNING);
	ui_show(&state.block.view, ID_MEDIA_SWITCH, state.block.media_switch.shown != 0);
	ui_update(&state.block.view, ID_MEDIA_SWITCH);

	/* Video transport & scrubber */
	const bool compare_video = d != NULL && d->is_compare_video;
	ui_show(&state.block.view, ID_VIDEO_PAIR_SPACE, compare_video);
	const bool show_transport = df_display_state_can_play_media(d) || compare_video;
	df_view_items_update_playback(s);
	ui_show(&state.block.view, ID_VIDEO_PLAY_PAUSE, !compare_video);
	ui_show(&state.block.view, ID_VIDEO_OPTIONS, !compare_video);
	ui_show(&state.block.view, ID_VIDEO_TRANSPORT, show_transport);

	/* Selection form heading */
	if (d != NULL && df_display_is_comparison(d))
	{
		df_text_copy(dd_slice_of(state.block.selection_form_title_buf, sizeof state.block.selection_form_title_buf),
		             df_tt(DF_T_COMPARING_FILES));
		ui_show(&state.block.view, ID_SELECTION_FORM_TITLE, true);
		state.block.compare_pin_a.checked = s->pin_item_key == d->item1_key ? 1u : 0u;
		state.block.compare_pin_b.checked = s->pin_item_key == d->item2_key ? 1u : 0u;
		for (size_t i = 0; i < 4; ++i)
		{
			(void)df_format1(df_tt(i % 2 ? DF_T_DELETE_FMT : DF_T_UNSELECT_FMT), df_cs(i < 2 ? "A" : "B"),
			                 dd_slice_of(state.block.compare_action_text[i], DF_NAME_CAP));
		}
		ui_update(&state.block.view, ID_COMPARE_PIN_A);
		ui_update(&state.block.view, ID_COMPARE_PIN_B);
		df_text_copy(dd_slice_of(state.block.compare_equality_buf, sizeof state.block.compare_equality_buf),
		             df_display_comparison_equality_text(s, d));
		ui_show(&state.block.view, ID_COMPARE_ACTIONS, true);
		ui_update(&state.block.view, ID_COMPARE_EQUALITY);
	}
	else if (d != NULL && !df_item_set_is_empty(&s->selected) && !df_display_state_is_one(d))
	{
		(void)df_format_plural(DF_P_ITEMS_SELECTED_FMT, (int64_t)df_item_set_count(&s->selected), 0,
		                       dd_slice_of(state.block.selection_form_title_buf,
		                                   sizeof state.block.selection_form_title_buf));
		ui_show(&state.block.view, ID_SELECTION_FORM_TITLE, true);
		ui_show(&state.block.view, ID_COMPARE_ACTIONS, false);
	}
	else
	{
		ui_show(&state.block.view, ID_SELECTION_FORM_TITLE, false);
		ui_show(&state.block.view, ID_COMPARE_ACTIONS, false);
	}

	sync_selection_properties(s);
	ui_update(&state.block.view, ID_SELECTION_FORM_TITLE);
	ui_show(&state.block.view, ID_SELECTION_PANEL, d != NULL && !df_item_set_is_empty(&s->selected));
	sync_description(s);

	const bool inspect = pres.kind == DF_MEDIA_PRES_DOCUMENT || pres.has_below_listing;
	const df_item* file = inspect ? df_display_item1_in(s, d) : NULL;
	ui_show(&state.block.view, DF_PREVIEW_PANEL, file != NULL);
	df_preview_sync(&state.block.preview, &state.block.view, file != NULL ? d : NULL,
	                file != NULL ? file->name : df_cs(""), pres.has_below_listing);

	/* Verbose metadata toggle */
	const bool has_verbose = df_display_is_one(d) && df_display_has_verbose_metadata(d);
	sync_verbose_rows(has_verbose && df_setting()->verbose_metadata ? d : NULL);
	if (has_verbose)
	{
		df_text_copy(dd_slice_of(state.block.verbose_toggle_buf, sizeof state.block.verbose_toggle_buf),
		             df_tt(df_setting()->verbose_metadata ? DF_T_HIDE_VERBOSE_METADATA : DF_T_SHOW_VERBOSE_METADATA));
		ui_show(&state.block.view, ID_VERBOSE_PANEL, df_setting()->verbose_metadata && state.verbose_rows.count > 0);
		ui_show(&state.block.view, ID_VERBOSE_SECTION, true);
		ui_update(&state.block.view, ID_VERBOSE_TOGGLE);
	}
	else
	{
		ui_show(&state.block.view, ID_VERBOSE_SECTION, false);
	}
}

static void items_end_comparison(df_view_state* s)
{
	s->display->comparing = false;
	sync_media_pane(s);
	(void)ui_focus(&state.block.view, ID_MEDIA_VIEWER);
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_TOOLTIP);
}

static bool items_cancel_comparison(df_view_state* s)
{
	if (s == NULL || s->display == NULL || !s->display->comparing)
	{
		return false;
	}
	ui_view* view = &state.block.view;
	items_end_comparison(s);
	if (view->window != NULL && view->capture == ID_MEDIA_VIEWER)
	{
		const ui_input lost = {.kind = UI_IN_CAPTURE_LOST};
		(void)ui_window_input(view->window, &lost);
	}
	return true;
}

static void items_comparison_pointer(df_view_state* s, ui_view* view, const ui_input* in)
{
	const ld_rectf b = state.block.media_viewer.control.bounds;
	df_display_state* d = s != NULL ? s->display : NULL;
	if (in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_DOWN)
	{
		state.compare_pointer = (ld_pointf){in->at.x + b.x + view->bounds.x, in->at.y + b.y + view->bounds.y};
	}
	if (d != NULL && d->comparing)
	{
		if (in->kind == UI_IN_CAPTURE_LOST || (in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT))
		{
			items_end_comparison(s);
		}
		else if (in->kind == UI_IN_POINTER_MOVE)
		{
			state.block.zoom_viewer.split = compare_split_at(view, &state.block.zoom_viewer);
			ui_update(view, ID_ZOOM_VIEWER);
		}
	}
	else if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT && d != NULL &&
	         state.block.media_viewer.overlay && !df_display_is_zoom_mode(d))
	{
		/* The fitted viewer still owns capture while the full-client viewer shows the split. */
		d->comparing = true;
		df_display_state_stop_slideshow(d);
		sync_media_pane(s);
		(void)ui_focus(view, ID_ZOOM_VIEWER);
		df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_TOOLTIP);
	}
	else
	{
		ui_update(view, ID_MEDIA_VIEWER);
	}
}

/* ---- Collage & monitor canvas painting ----------------------------------------------------------------------- */

/* The selection's pictures as a collage, as the C++ images_control2 laid them out: as many cells as the area holds at
   96 dips or more each (6 to DF_DISPLAY_MAX_SURFACES), shaped by the pictures (df_layout_collage), each picture cut to
   fill its cell, a cell that counts what does not fit, and the pin's badge on the first cell when the pinned item
   leads. */
void df_view_items_paint_collage(const ui_paint_event* p, df_view_state* s)
{
	df_display_state* d = s->display;
	if (d == NULL)
	{
		return;
	}
	const ld_rect r = p->pixels;
	const int32_t pad = (int32_t)lroundf((float)DF_COLLAGE_PADDING * p->scale);
	const ld_rect bounds = {r.left + pad, r.top + pad, r.right - pad, r.bottom - pad};
	const int32_t bw = bounds.right - bounds.left;
	const int32_t bh = bounds.bottom - bounds.top;
	if (bw <= 0 || bh <= 0)
	{
		return;
	}

	const bool show_rotated = df_setting()->show_rotated;
	const size_t surface_count = d->surfaces.count;
	const int32_t minimum_cell = df_max_i32(1, (int32_t)lroundf(96.0f * p->scale));
	const size_t minimum_area = (size_t)minimum_cell * (size_t)minimum_cell;
	const size_t area_capacity = df_max_size(1u, ((size_t)bw * (size_t)bh) / minimum_area);
	const size_t cell_capacity = df_min_size(df_max_size(area_capacity, DF_COLLAGE_MIN_CELLS),
	                                         (size_t)DF_DISPLAY_MAX_SURFACES);
	const size_t visible_without_overflow = df_min_size(surface_count, cell_capacity);
	const bool has_overflow = d->selection_item_count > visible_without_overflow;
	const size_t shown = df_min_size(surface_count, cell_capacity - (has_overflow ? 1u : 0u));
	const size_t overflow = d->selection_item_count > shown ? d->selection_item_count - shown : 0u;

	ld_size dims[DF_DISPLAY_MAX_SURFACES];
	size_t dim_count = 0;
	for (size_t i = 0; i < shown; ++i)
	{
		const df_image* surface = *(const df_image* const*)df_array_at(&d->surfaces, i);
		ld_size dim = surface != NULL ? (ld_size){surface->pixels.width, surface->pixels.height} : (ld_size){256, 256};
		if (surface != NULL && show_rotated && dd_orientation_swaps_axes(surface->orientation))
		{
			dim = (ld_size){dim.height, dim.width};
		}
		dims[dim_count++] = dim;
	}
	if (has_overflow && dim_count < DF_DISPLAY_MAX_SURFACES)
	{
		dims[dim_count] = dim_count == 0 ? (ld_size){256, 256} : dims[dim_count - 1];
		dim_count += 1;
	}
	ld_rect cells[DF_DISPLAY_MAX_SURFACES];
	const size_t cell_count = df_layout_collage(bounds, (df_size_view){dims, dim_count},
	                                            (df_rect_slice){cells, DF_DISPLAY_MAX_SURFACES});
	const int32_t gutter = df_max_i32(1, (int32_t)lroundf(2.0f * p->scale));
	for (size_t i = 0; i < cell_count; ++i)
	{
		ld_rect* c = &cells[i];
		if (c->right - c->left > gutter * 2 && c->bottom - c->top > gutter * 2)
		{
			*c = (ld_rect){c->left + gutter, c->top + gutter, c->right - gutter, c->bottom - gutter};
		}
	}

	/* The textures are the display's, made again whenever their count is not the pictures': a set published after
	   the first paint is uploaded rather than drawn half against the shorter one. */
	draw_textures* textures = s->textures;
	if (textures != NULL && d->textures.count != surface_count)
	{
		df_display_free_collage_textures(d);
		for (size_t i = 0; i < surface_count; ++i)
		{
			const df_image* surface = *(const df_image* const*)df_array_at(&d->surfaces, i);
			draw_texture_ref ref = {0};
			if (surface != NULL)
			{
				ld_size size = {0, 0};
				if (thumb_put_upright(textures, surface, show_rotated, &ref, &size) != DD_OK)
				{
					ref = (draw_texture_ref){0};
				}
			}
			draw_texture_ref* slot = (draw_texture_ref*)df_array_push(&d->textures);
			if (slot != NULL)
			{
				*slot = ref;
			}
			else if (ref.generation != 0)
			{
				draw_textures_remove(textures, ref);
			}
		}
	}

	const size_t drawn = df_min_size(df_min_size(d->textures.count, shown), cell_count);
	for (size_t i = 0; i < drawn; ++i)
	{
		const draw_texture_ref tex = *(const draw_texture_ref*)df_array_at(&d->textures, i);
		const dd_image_view* view = tex.generation != 0 && textures != NULL ? draw_textures_info(textures, tex) : NULL;
		if (view == NULL || view->width <= 0 || view->height <= 0)
		{
			continue;
		}
		const ld_rect cell = cells[i];
		const bool flip = dd_orientation_swaps_axes(view->orientation);
		const double draw_w = (double)(flip ? cell.bottom - cell.top : cell.right - cell.left);
		const double draw_h = (double)(flip ? cell.right - cell.left : cell.bottom - cell.top);
		/* Cut to fill: the largest centred part of the picture with the cell's shape. */
		const double scale = fmax(draw_w / (double)view->width, draw_h / (double)view->height);
		const double src_w = draw_w / scale;
		const double src_h = draw_h / scale;
		const double src_x = ((double)view->width - src_w) / 2.0;
		const double src_y = ((double)view->height - src_h) / 2.0;
		const ld_rect src = {(int32_t)lround(src_x), (int32_t)lround(src_y), (int32_t)lround(src_x + src_w),
		                     (int32_t)lround(src_y + src_h)};
		const draw_sampler sampler = df_calc_sampler((ld_size){cell.right - cell.left, cell.bottom - cell.top},
		                                             (ld_size){src.right - src.left, src.bottom - src.top},
		                                             view->orientation, false, false);
		draw_list_image(p->rec, tex, cell, src, 0, 1.0f, sampler);
	}

	if (overflow > 0 && cell_count > shown)
	{
		/* With no cell beside it there is nothing for a "+N" to be more than, so while the pictures are still
		   decoding the cell names the whole selection, and becomes the remainder once they arrive. */
		const ld_rect cell = cells[shown];
		ui_theme theme;
		const ui_window* w = df_frame_window();
		const ui_theme* wt = w != NULL ? ui_window_tables(w)->theme : NULL;
		ui_theme_resolve(wt != NULL ? wt : &(ui_theme){.dark = 1}, &theme);
		char text_buf[64];
		dd_string text;
		if (shown == 0)
		{
			text = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)d->selection_item_count, 0,
			                        dd_slice_of(text_buf, sizeof text_buf));
		}
		else
		{
			const int n = snprintf(text_buf, sizeof text_buf, "+%zu", overflow);
			text = dd_string_make((const uint8_t*)text_buf, n > 0 ? (size_t)n : 0u);
		}
		draw_list_fill_rect(p->rec, cell, ui_color_draw(theme.raised));
		draw_font font = 0;
		const draw_font_desc desc = {.family = df_cs("Segoe UI"), .size = 15.0f * p->scale, .weight = 400};
		draw_font_make(p->text, &desc, &font);
		const draw_text_layout* layout = NULL;
		if (font != 0 && text.len > 0 &&
		    draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE_CENTRE, text,
		                           cell.right - cell.left, cell.bottom - cell.top, &layout) == DD_OK &&
		    layout != NULL)
		{
			draw_list_text(p->rec, layout, (ld_point){cell.left, cell.top}, ui_color_draw(theme.text),
			               (draw_highlight_view){NULL, 0});
		}
	}

	/* The pinned item always leads the collage, so its badge sits on the first cell: the pinned glyph on the orange
	   badge every pin mark has. */
	if (s->pin_item_key != 0 && shown > 0 && cell_count > 0 && d->collage_source_keys.count > 0 &&
	    *(const uint64_t*)df_array_at(&d->collage_source_keys, 0) == s->pin_item_key)
	{
		const ld_rect cell = cells[0];
		const int32_t icon = (int32_t)lroundf(16.0f * p->scale);
		const int32_t cxy = df_min_i32(icon * 3 / 2, df_min_i32(cell.right - cell.left, cell.bottom - cell.top));
		const ld_rect badge = {cell.left, cell.top, cell.left + cxy, cell.top + cxy};
		df_draw_pin_badge(p->rec, badge, 1.0f);
		draw_font icon_font = 0;
		const draw_font_desc icon_desc = {.family = df_cs("FluentSystemIcons-Resizable"),
		                                  .size = (float)icon,
		                                  .weight = 400};
		draw_font_make(p->text, &icon_desc, &icon_font);
		uint8_t glyph[8];
		const size_t glyph_len = txt_utf8_encode(DF_ICON_PINNED, dd_slice_of(glyph, sizeof glyph));
		const draw_text_layout* layout = NULL;
		if (icon_font != 0 && glyph_len > 0 &&
		    draw_text_layout_build(p->text, p->scratch, icon_font, DRAW_TEXT_SINGLE_LINE_CENTRE,
		                           dd_string_make(glyph, glyph_len), cxy, cxy, &layout) == DD_OK &&
		    layout != NULL)
		{
			draw_list_text(p->rec, layout, (ld_point){badge.left, badge.top}, draw_color_rgba8(255, 255, 255, 255),
			               (draw_highlight_view){NULL, 0});
		}
	}
}

/* ---- View callback ------------------------------------------------------------------------------------------- */

static uint32_t items_folder_drop(df_view_state* s, const ui_event* e)
{
	const ui_drop* drop = &e->in.drop;
	const df_item* target = df_listing_find(&s->listing, e->item);
	if (!drop->local || df_frame_file_op_pending() || target == NULL || !df_item_is_folder(target) ||
	    drop->paths.len == 0 || drop->paths.len != df_item_set_count(&s->selected))
	{
		return UI_EFFECT_NONE;
	}
	const dd_string dest = df_item_path(target, dd_slice_of(state.drop_destination, sizeof state.drop_destination));
	if (dest.len == 0)
	{
		return UI_EFFECT_NONE;
	}
	for (size_t i = 0; i < drop->paths.len; ++i)
	{
		char path_buf[DF_PATH_CAP];
		const dd_string path = df_item_path(df_item_set_at(&s->selected, i), dd_slice_of(path_buf, sizeof path_buf));
		if (path.len == 0 || txt_icmp(path, drop->paths.p[i]) != 0 || txt_icmp(sys_path_folder(path), dest) == 0)
		{
			return UI_EFFECT_NONE;
		}
		for (dd_string parent = dest; parent.len != 0;)
		{
			if (txt_icmp(path, parent) == 0)
			{
				return UI_EFFECT_NONE;
			}
			const dd_string next = sys_path_folder(parent);
			if (next.len >= parent.len)
			{
				break;
			}
			parent = next;
		}
	}
	const bool copy = (drop->mods & (UI_MOD_CTRL | UI_MOD_META)) != 0;
	const uint32_t effect = drop->effects & (copy ? UI_EFFECT_COPY : UI_EFFECT_MOVE);
	if (effect == UI_EFFECT_NONE || e->type == UI_Q_DROP)
	{
		return effect;
	}
	const df_transfer_request request = {.dest = dest, .is_move = !copy, .collisions = DF_COLLISION_BLOCK_RUN};
	if (df_view_state_queue_selection_transfer(s, &request) != DD_OK)
	{
		char buf[DF_LINE_CAP];
		df_frame_set_status(df_tt(copy ? DF_T_COMMAND_COPY : DF_T_COMMAND_MOVE),
		                    df_format1(df_tt(DF_T_ERROR_CREATE_FILE_FAILED_FMT), dest, dd_slice_of(buf, sizeof buf)));
		return UI_EFFECT_NONE;
	}
	return effect;
}

static uint32_t items_tooltip(df_view_state* s, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (e->id >= ID_COMPARE_DELETE_A && e->id <= ID_COMPARE_UNSELECT_B && s && df_display_is_comparison(s->display))
	{
		const bool first = e->id == ID_COMPARE_DELETE_A || e->id == ID_COMPARE_UNSELECT_A;
		const df_item* item = df_listing_find(&s->listing, first ? s->display->item1_key : s->display->item2_key);
		if (!item) return UI_DEFAULT;
		char tip[DF_LINE_CAP];
		const bool remove = e->id == ID_COMPARE_DELETE_A || e->id == ID_COMPARE_DELETE_B;
		(void)ui_reply_text(reply, df_format1(df_tt(remove ? DF_T_DELETE_FMT : DF_T_UNSELECT_FMT), item->name,
		                                      dd_slice_of(tip, sizeof tip)));
		return UI_ANSWERED;
	}
	if (e->id == ID_MEDIA_VIEWER && state.block.media_viewer.overlay && s->display &&
	    !df_display_is_zoom_mode(s->display))
	{
		(void)ui_reply_text(reply, df_tt(DF_T_COMPARE_TOOLTIP));
		return UI_ANSWERED;
	}
	if (e->id == ID_MEDIA_VIEWER && s->display && !s->display->selected_texture2)
	{
		const df_texture_state* photo = s->display->selected_texture1;
		if (photo && df_texture_state_can_preview(photo) && df_texture_state_is_preview(photo))
		{
			(void)ui_reply_text(reply, df_tt(df_texture_state_is_preview_rendering(photo) ? DF_T_PREVIEW_RENDERING
			                                                                              : DF_T_PREVIEW_SHOWING));
			return UI_ANSWERED;
		}
	}
	if (e->id == ID_DESC_URLS && state.block.desc_links.count == 1)
	{
		char buf[DF_PATH_CAP];
		const dd_string* url = df_array_at(&state.block.desc_links, 0);
		(void)ui_reply_text(reply, df_format1(df_tt(DF_T_OPEN_LINK_FMT), *url, dd_slice_of(buf, sizeof buf)));
		return UI_ANSWERED;
	}
	if (e->id == ID_MEDIA_MONITOR && state.monitor.kind == DF_MEDIA_PRES_TRACKER)
	{
		return df_tracker_monitor_tooltip(&state.monitor.control.tracker, view->scale, e->in.point, reply);
	}
	if (e->id == ID_ITEMS_TILES)
	{
		state.minimap_pending_item = 0;
		state.minimap_picture_ready = false;
		if (e->in.value == UI_TOOLTIP_MINIMAP_SECTION)
		{
			return gallery_minimap_tooltip(s, view, e->item, reply);
		}
	}
	if (e->id == ID_VIDEO_SCRUBBER)
	{
		return df_media_timeline_tooltip(s, &state.block.video_scrubber, reply);
	}
	if (e->id == ID_VIDEO_OPTIONS)
	{
		return df_media_options_tooltip(s, reply);
	}
	const df_selection_action* selection = selection_action_at(e);
	if (selection != NULL)
	{
		if (e->id == ID_SELECTION_GRADE_ACTION && selection->command != DF_CMD_MENU_RATE_OR_LABEL)
		{
			char buf[DF_LINE_CAP];
			const dd_slice_u8 out = dd_slice_of(buf, sizeof buf);
			const int64_t stars = (int64_t)e->item;
			const df_fmt_arg arg = df_arg_int(stars);
			const dd_string tip = selection->command == DF_CMD_RATE_NONE
			                          ? df_format(df_tt(DF_T_RATING_REMOVE_FMT), (df_fmt_args){&arg, 1}, out)
			                          : df_format_plural(DF_P_RATING_SET_FMT, stars, 0, out);
			(void)ui_reply_text(reply, tip);
			const df_item* item = s->display ? df_listing_find(&s->listing, s->display->item1_key) : NULL;
			(void)ui_reply_detail(reply,
			                      df_tt(item && item->rating < 0 ? DF_T_RATING_REPLACES_REJECT : DF_T_RATING_KEYS));
			return UI_ANSWERED;
		}
		(void)ui_reply_text(reply, df_command_text(selection->command));
		return UI_ANSWERED;
	}
	if (e->id == ID_ITEMS_TILES && e->item != 0)
	{
		const df_item* item = df_listing_find(&s->listing, e->item);
		if (item != NULL)
		{
			(void)ui_reply_text(reply, item->title.len > 0 ? item->title : item->name);
			char sbuf[DF_MESSAGE_CAP];
			const dd_slice_u8 detail = dd_slice_of(sbuf, sizeof sbuf);
			const df_fmt_arg sarg = df_arg_size(item->size);
			(void)df_format(df_cs("{}"), (df_fmt_args){&sarg, 1}, detail);
			const df_item_display_info info = df_item_populate_info(item);
			const int64_t dates[] = {info.file_created, info.modified};
			for (size_t i = 0; i < 2; ++i)
			{
				if (!df_date_is_valid(dates[i])) continue;
				char date[128];
				df_text_append(detail, df_cs("\n"));
				df_text_append(detail, df_tt(i ? DF_T_DATES_FILE_MODIFIED : DF_T_DATES_FILE_CREATED));
				df_text_append(detail, df_cs(" "));
				df_text_append(detail, df_format_date(dates[i], dd_slice_of(date, sizeof date)));
			}
			const uint64_t* matches = df_view_state_day_item_count(s, info.created);
			if (matches != NULL)
			{
				char date[128], text[DF_LINE_CAP];
				const df_fmt_arg args[] = {df_arg_count((int64_t)*matches),
				                           df_arg_text(df_format_date(info.created, dd_slice_of(date, sizeof date)))};
				df_text_append(detail, df_cs("\n"));
				df_text_append(detail, df_format(df_tt(DF_T_ITEMS_CREATED_ON_FMT), (df_fmt_args){args, 2},
				                                 dd_slice_of(text, sizeof text)));
			}
			if (df_setting()->show_rotated && item->orientation > DD_ORIENTATION_TOP_LEFT)
			{
				char text[DF_LINE_CAP];
				df_text_append(detail, df_cs("\n"));
				df_text_append(detail, df_format1(df_tt(DF_T_ITEM_ORIENTED_TOOLTIP_FMT),
				                                  df_orientation_to_string((dd_orientation)item->orientation),
				                                  dd_slice_of(text, sizeof text)));
			}
			(void)ui_reply_detail(reply, df_cs(sbuf));
			return UI_ANSWERED;
		}
		size_t group_index;
		gallery_action action;
		const ui_section_action* button = gallery_find_action(e->item, &group_index, &action);
		if (button != NULL)
		{
			(void)ui_reply_text(reply,
			                    action == GALLERY_DETAILS ? df_tt(DF_T_TOOLTIP_TOGGLE_DETAILS_SELECTED) : button->name);
			return UI_ANSWERED;
		}
	}
	return UI_DEFAULT;
}

static uint32_t items_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)view;
	df_view_state* s = get_model();

	switch (e->type)
	{
	case UI_EV_OPENED:
		state.shown = true;
		state.block.items_split.position = (float)df_setting()->item_splitter_pos / (float)DF_ITEM_SPLITTER_MAX;
		ui_update(&state.block.view, ID_ITEMS_SPLIT);
		(void)ui_view_timer(&state.block.view, DF_TIMER_FIRST_READ, 1000);
		(void)ui_view_timer(&state.block.view, DF_TIMER_THUMBNAIL_RETRY, 1500);
		(void)ui_view_timer(&state.block.view, DF_TIMER_PLAYBACK_TICK, 50);
		return UI_DONE;

	case UI_EV_CLOSED:
		state.search_due = 0;
		state.search_visible = false;
		df_preview_clear(&state.block.preview, view);
		sync_tracker_bank(NULL);
		state.shown = false;
		if (s != NULL && s->display != NULL)
		{
			s->display->comparing = false;
		}
		df_c64_picture_clear(&state.c64_picture, view, ID_MEDIA_C64_FRAME);
		df_media_monitor_clear(&state.monitor);
		state.staged_item = 0;
		state.minimap_pending_item = 0;
		state.minimap_picture_ready = false;
		/* The window goes with the tiles: its marks, the index's plan for it, and its memory. */
		clear_visible_window();
		if (s != NULL && s->item_index != NULL)
		{
			df_index_state_clear_visible_thumbnails(s->item_index, &state);
		}
		df_array_free(&state.visible_keys);
		df_array_free(&state.visible_scratch);
		state.window_model = NULL;
		df_view_state_clear_hover_codec(s);
		(void)df_cancel_begin(&state.notice_cancel);
		sync_verbose_rows(NULL);
		df_array_free(&state.verbose_rows);
		ui_unbind(view, ID_COMPARISON_TABLE);
		df_array_free(&state.compare_rows);
		if (state.block.selection_props.items.binding.fields != NULL)
		{
			ui_unbind(view, ID_SELECTION_PROPS);
		}
		df_array_free(&state.sel_props);
		ui_unbind(view, ID_SELECTION_FORM_TITLE);
		state.selection_folder_key = 0;
		for (uint32_t i = 0; i < DF_DESC_FIELDS; ++i)
		{
			ui_unbind(view, ID_DESC_BODY + i);
		}
		df_array_free(&state.block.desc_text);
		df_array_free(&state.block.desc_pending);
		df_array_free(&state.block.desc_links);
		state.block.desc_item = 0;
		ui_show(view, ID_DESC_SECTION, false);
		df_zoom_nav_clear(&state.zoom_nav, &state.block.zoom_viewer);
		return UI_DONE;

	case UI_EV_LINK:
		if (e->id == ID_SELECTION_FORM_TITLE)
		{
			const df_title_links links = selection_title_links();
			for (size_t i = 0; i < links.count; ++i)
			{
				if (dd_string_eq(title_address(&links, i), e->in.text))
				{
					open_description_link(e->in.text, e->via);
					break;
				}
			}
			return UI_DONE;
		}
		if (e->id >= ID_DESC_BODY && e->id < ID_DESC_BODY + DF_DESC_FIELDS)
		{
			for (size_t i = 0; i < state.block.desc_links.count; ++i)
			{
				const dd_string* url = df_array_at(&state.block.desc_links, i);
				if (dd_string_eq(*url, e->in.text))
				{
					open_description_link(*url, e->via);
					break;
				}
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_Q_MENU:
		if (e->id == DF_MENU_COMMANDS && e->in.value == DF_DYN_MENU_COMMANDS && e->item == DF_TITLE_OPEN_LINK)
		{
			const dd_status result = reply_title_links(reply);
			if (result != DD_OK) df_log(df_cs("title links"), dd_status_name(result));
			return UI_ANSWERED;
		}
		if (e->id == DF_MENU_COMMANDS && e->in.value == DF_DYN_MENU_COMMANDS && e->item == DF_TOGGLE_DETAIL_COLUMN)
		{
			const dd_status result = reply_detail_columns(reply);
			if (result != DD_OK) df_log(df_cs("details columns"), dd_status_name(result));
			return UI_ANSWERED;
		}
		if (e->id == DF_MENU_DESCRIPTION_LINKS && e->in.value == DF_DYN_MENU_DESCRIPTION_LINKS &&
		    e->item == state.block.desc_generation)
		{
			const dd_status result = reply_description_links(reply, &state.block);
			if (result != DD_OK)
			{
				df_log(df_cs("description links menu"), dd_status_name(result));
			}
			return UI_ANSWERED;
		}
		return df_frame_common_event(view, e, reply);

	case UI_EV_COMMAND:
		if (e->id == DF_TITLE_OPEN_LINK || e->id == DF_TITLE_COPY_LINK || e->id == DF_TITLE_COPY)
		{
			title_command(e);
			return UI_DONE;
		}
		if (e->id == DF_TOGGLE_DETAIL_COLUMN || e->id == DF_RESET_DETAIL_COLUMNS)
		{
			const uint32_t index = (uint32_t)e->item;
			if (s == NULL || s != state.bound_model || (e->item >> 32) != state.detail_menu_generation) return UI_DONE;
			if (e->id == DF_RESET_DETAIL_COLUMNS)
			{
				df_reset_detail_columns(state.detail_menu_types);
			}
			else
			{
				if (index >= DF_DETAIL_COLUMN_COUNT) return UI_DONE;
				const df_detail_column column = (df_detail_column)index;
				const uint32_t bit = df_detail_column_bit(column);
				if ((state.detail_menu_columns & ~state.detail_menu_forced & bit) == 0) return UI_DONE;
				df_show_detail_column(state.detail_menu_types, column,
				                      (df_shown_detail_columns(state.detail_menu_types) & bit) == 0);
			}
			++state.detail_menu_generation;
			rebuild_sections_and_bind(s);
			df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT |
			                         DF_VIEW_INVALID_OPTIONS_SAVE);
			return UI_DONE;
		}
		if (e->id == DF_DESC_OPEN_LINK)
		{
			const uint32_t index = (uint32_t)e->item;
			if ((e->item >> 32) == state.block.desc_generation && index > 0 && index <= state.block.desc_links.count)
			{
				const dd_string* url = df_array_at(&state.block.desc_links, index - 1);
				open_description_link(*url, e->via);
			}
			return UI_DONE;
		}
		return df_frame_common_event(view, e, reply);

	case UI_EV_TIMER:
		if (e->id == DF_TIMER_FIRST_READ || e->id == DF_TIMER_THUMBNAIL_RETRY)
		{
			df_view_items_tick(s, (double)df_now_ms() / 1000.0);
			return UI_DONE;
		}
		if (e->id == DF_TIMER_PLAYBACK_TICK)
		{
			/* The decoder may publish the bank after the selection was laid out, even if playback is paused. */
			if (state.active_monitor_kind == DF_MEDIA_PRES_TRACKER && state.block.root_switch.shown == 0u &&
			    state.bank_details == NULL && s != NULL && s->display != NULL && s->display->tracker != NULL)
			{
				sync_tracker_bank(s->display->tracker);
			}
			if (state.search_due != 0) df_view_items_tick(s, df_av_now());
			if (s != NULL && state.block.root_switch.shown == 1u)
			{
				df_zoom_nav_tick(&state.zoom_nav, &state.block.view, ID_ZOOM_VIEWER, &state.block.zoom_viewer, s);
			}
			if (s != NULL && s->display != NULL && df_display_state_is_playing(s->display))
			{
				df_view_items_update_playback(s);
				const uint32_t kind = state.active_monitor_kind;
				if (kind == DF_MEDIA_PRES_SID || kind == DF_MEDIA_PRES_TRACKER || kind == DF_MEDIA_PRES_AUDIO)
				{
					if (state.block.root_switch.shown == 0u && state.block.media_switch.shown == 4u &&
					    df_media_monitor_advanced(&state.monitor, s->display))
					{
						ui_changed(view, ID_MEDIA_MONITOR, 0);
					}
				}
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_SELECT:
		if (e->id == ID_ITEMS_TILES)
		{
			s->selection_anchor_key = e->in.selection.anchor;
			if (e->in.selection.focus != 0)
			{
				df_view_state_move_focus(s, e->in.selection.focus);
			}
			(void)df_view_state_update_selection(s);
			sync_gallery_rename(s);
			state.block.tiles.selection_pin = s->pin_item_key;
			df_view_state_stop_slideshow(s);
			df_frame_invalidate_view(DF_VIEW_INVALID_SELECTION_LIST | DF_VIEW_INVALID_COMMAND_STATE);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_OPEN:
		if (df_preview_open(&state.block.preview, s, e->id, e->item)) return UI_DONE;
		if (e->id == ID_SELECTION_PROPS)
		{
			for (size_t i = 0; i < state.sel_props.count; ++i)
			{
				const df_selection_prop_record* rec = df_array_at(&state.sel_props, i);
				if (rec->key != e->item)
				{
					continue;
				}
				if (rec->has_link && !df_search_is_empty(&rec->link))
				{
					df_view_state_open(s, &rec->link, (dd_view_string){NULL, 0});
					return UI_DONE;
				}
				if (rec->interactive && !rec->has_link)
				{
					const df_command cmd = (df_command)rec->command;
					if (df_command_enabled(cmd))
					{
						df_frame_invoke(cmd);
					}
					return UI_DONE;
				}
				break;
			}
			return UI_DEFAULT;
		}
		if (e->id == ID_ITEMS_TILES)
		{
			df_view_state_open_item(s, e->item);
			df_view_state_stop_slideshow(s);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_RENAME:
		if (e->id == ID_ITEMS_TILES)
		{
			df_item* item = df_listing_find(&s->listing, e->item);
			if (item != NULL)
			{
				/* The gallery submits a full title; the model appends the original file extension. */
				dd_string name = e->in.text;
				const dd_string extension = df_item_extension(item);
				if (extension.len != 0)
				{
					const dd_string edited_extension = sys_path_extension(name);
					if (df_text_ieq(edited_extension, extension))
					{
						name.len -= edited_extension.len;
					}
				}
				(void)df_item_rename(item, s->item_index, name);
				df_frame_invalidate_view(DF_VIEW_INVALID_REFRESH_ITEMS);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_RANGE:
		if (e->id == ID_ITEMS_TILES)
		{
			const uint32_t first = e->in.range.first;
			const uint32_t count = e->in.range.count;
			if (first != state.range_first)
			{
				state.scroll_direction = first > state.range_first ? 1 : -1;
			}
			const size_t moved = first > state.trim_first ? first - state.trim_first : state.trim_first - first;
			if (state.window_model != s || s->listing.generation != state.trim_generation ||
			    count != state.trim_count || moved > count / 2)
			{
				state.trim_due = true;
			}
			state.range_first = first;
			state.range_count = count;
			update_visible_window(s, first, count);
			if (s->item_index != NULL)
			{
				df_index_state_load_visible_thumbnails(s->item_index, &state, &state.visible_keys);
			}
			/* The window's surfaces are readied before its tiles scroll in; the shown ones ask for their own. */
			for (size_t i = 0; i < state.visible_keys.count; ++i)
			{
				df_item* item = df_listing_find(&s->listing, *(const uint64_t*)df_array_at(&state.visible_keys, i));
				if (item != NULL && df_item_tile_surface(item).needs_stage)
				{
					df_item_stage_thumbnail_surface(item, false);
				}
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_POINTER:
		if (e->id == ID_MEDIA_MONITOR || e->id == ID_MEDIA_C64_CONTROLS)
		{
			ui_canvas_state* canvas = e->id == ID_MEDIA_MONITOR ? &state.block.media_monitor
			                                                    : &state.block.media_c64_controls;
			const uint32_t result = df_media_monitor_pointer(&state.monitor,
			                                                 (df_media_presentation_kind)state.active_monitor_kind, s,
			                                                 view, canvas, e->id, &e->in.input);
			if (e->id == ID_MEDIA_C64_CONTROLS && (s == NULL || s->display == NULL || s->display->c64 == NULL))
			{
				df_c64_picture_clear(&state.c64_picture, view, ID_MEDIA_C64_FRAME);
			}
			return result;
		}
		if (e->id == 0)
		{
			return items_picture_wheel(s, &e->in.input) ? UI_DONE : UI_DEFAULT;
		}
		if (e->id == ID_ZOOM_VIEWER &&
		    df_zoom_nav_pointer(&state.zoom_nav, view, ID_ZOOM_VIEWER, &state.block.zoom_viewer, s, &e->in.input))
		{
			return UI_DONE;
		}
		if (e->id == ID_MEDIA_VIEWER)
		{
			items_comparison_pointer(s, view, &e->in.input);
			return UI_DONE;
		}
		if (e->id == ID_VIDEO_SCRUBBER)
		{
			df_media_timeline_pointer(s, view, e);
		}
		else if (e->id == ID_ITEMS_TILES)
		{
			const df_item* item = df_listing_find(&s->listing, e->item);
			if (item != NULL && df_file_type_has_trait(item->ft, DF_FILE_TRAIT_PREVIEW_VIDEO))
			{
				const double percent = round(100.0 * (double)e->in.input.item_fraction);
				df_view_state_load_hover_thumb(s, item, percent, 100.0);
			}
			else if (s->hover_thumbnail_request.item_key != 0)
			{
				df_view_state_clear_hover_codec(s);
			}
		}
		return UI_DEFAULT;

	case UI_Q_LINE:
		if (e->id == ID_VERBOSE_TREE) return verbose_detail(&state.verbose_rows, e, reply);
		return df_frame_common_event(view, e, reply);

	case UI_Q_PICTURE:
		if (e->id == ID_VERBOSE_TREE) return verbose_detail(&state.verbose_rows, e, reply);
		if (e->id == ID_ITEMS_TILES)
		{
			return df_view_items_reply_thumbnail(s, e->item, reply, true);
		}
		return UI_DEFAULT;

	case UI_Q_CELL:
		if (e->id == ID_ITEMS_TILES)
		{
			const df_item* item = df_listing_find(&s->listing, e->item);
			if (item == NULL)
			{
				return UI_DEFAULT;
			}
			if (e->in.value < DF_GALLERY_COLUMN_BASE ||
			    e->in.value >= DF_GALLERY_COLUMN_BASE + DF_DETAIL_COLUMN_COUNT - 1)
				return UI_DEFAULT;
			const df_detail_column column = (df_detail_column)(e->in.value - DF_GALLERY_COLUMN_BASE + 1);
			char buf[256];
			(void)ui_reply_text(reply, gallery_detail_cell(s, item, column, dd_slice_of(buf, sizeof buf)));
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_Q_TOOLTIP: return items_tooltip(s, view, e, reply);

	case UI_Q_DRAG:
		if (e->id == ID_ITEMS_TILES)
		{
			for (size_t i = 0; i < df_item_set_count(&s->selected); ++i)
			{
				char buf[DF_PATH_CAP];
				const dd_string path = df_item_path(df_item_set_at(&s->selected, i), dd_slice_of(buf, sizeof buf));
				if (path.len == 0 || ui_reply_path(reply, path) != DD_OK)
				{
					df_log(df_cs("items"), df_cs("The complete selection could not be dragged."));
					return UI_DEFAULT;
				}
			}
			ui_reply_effect(reply, UI_EFFECT_COPY | UI_EFFECT_MOVE | UI_EFFECT_LINK);
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_Q_DROP:
	case UI_EV_DROP:
		if (e->in.drop.image && (e->id == ID_ITEMS_TILES || e->id == ID_EMPTY_STATE))
		{
			ui_reply_effect(reply, df_picture_drop(s, e));
			return UI_ANSWERED;
		}
		if (e->id == ID_ITEMS_TILES)
		{
			ui_reply_effect(reply, items_folder_drop(s, e));
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_EV_CONTEXT:
	{
		if (e->id == ID_SELECTION_FORM_TITLE && state.block.selection_form_title.bound.len != 0)
		{
			state.title_link = e->via == UI_VIA_KEY ? 0 : state.block.selection_form_title.hot_link;
			const dd_status result = ui_menu_show(view, DF_MENU_COMMANDS, e->id, DF_TITLE_OPEN_LINK, e->in.point);
			if (result != DD_OK) df_log(df_cs("title links"), dd_status_name(result));
			return UI_DONE;
		}
		if (e->id == ID_ITEMS_TILES && gallery_detail_context(s, e))
		{
			show_detail_menu(view, e->in.point);
			return UI_DONE;
		}
		const df_view_menu* menu = df_view_items_ops.context_menu(s, e->in.point);
		if (menu != NULL)
		{
			df_command_list cmds = {menu->list, menu->list_count};
			df_frame_track_menu(&state.block.view, e->in.point, cmds);
			return UI_DONE;
		}
		return UI_DEFAULT;
	}

	case UI_EV_TOGGLE:
		if (e->id == ID_COMPARE_PIN_A || e->id == ID_COMPARE_PIN_B)
		{
			if (s != NULL && df_display_is_comparison(s->display))
			{
				const uint64_t key = e->id == ID_COMPARE_PIN_A ? s->display->item1_key : s->display->item2_key;
				s->pin_item_key = s->pin_item_key == key ? 0 : key;
				df_view_items_sync_selection(s);
				df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
				                         DF_VIEW_INVALID_COMMAND_STATE);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_SORT:
		if (e->id == ID_TRACKER_SAMPLES || e->id == ID_TRACKER_INSTRUMENTS)
		{
			return df_tracker_bank_sort(&state.bank, view, e->id, ID_TRACKER_SAMPLES, ID_TRACKER_INSTRUMENTS,
			                            &e->in.sort);
		}
		/* fall through */
	case UI_EV_COLUMN_RESIZE: return e->id == ID_ITEMS_TILES && gallery_detail_event(s, e) ? UI_DONE : UI_DEFAULT;

	case UI_EV_PRESS:
		if (df_preview_press(&state.block.preview, view, e->id)) return UI_DONE;
		{
			if (e->id == ID_SELECTION_FOLDER)
			{
				if (s != NULL && state.selection_folder_key != 0 && df_item_set_count(&s->selected) == 1)
				{
					const df_item* item = df_item_set_at(&s->selected, 0);
					if (item->key == state.selection_folder_key && selected_result_folder(s, item).len != 0)
					{
						uint8_t buf[DF_PATH_CAP];
						df_view_state_open_file(s, df_item_path(item, dd_slice_of(buf, sizeof buf)));
					}
				}
				return UI_DONE;
			}
			const bool unselect = e->id == ID_COMPARE_UNSELECT_A || e->id == ID_COMPARE_UNSELECT_B;
			const bool remove = e->id == ID_COMPARE_DELETE_A || e->id == ID_COMPARE_DELETE_B;
			if (unselect || remove)
			{
				if (s != NULL && df_display_is_comparison(s->display))
				{
					const bool first = e->id == ID_COMPARE_UNSELECT_A || e->id == ID_COMPARE_DELETE_A;
					const uint64_t key = first ? s->display->item1_key : s->display->item2_key;
					if (unselect)
					{
						if (s->pin_item_key == key) s->pin_item_key = 0;
						df_view_state_unselect_item(s, key);
					}
					else
					{
						const df_item* item = df_listing_find(&s->listing, key);
						if (item != NULL)
						{
							df_item_set items;
							df_item_set_init(&items);
							const dd_status result = df_item_set_add(&items, item);
							if (result == DD_OK) df_frame_delete_items(&items);
							else df_log(df_cs("delete comparison item"), dd_status_name(result));
							df_item_set_free(&items);
						}
					}
				}
				return UI_DONE;
			}
			if (e->id == ID_ITEMS_TILES && e->item != 0 && e->item == s->pin_item_key)
			{
				(void)df_commands_run(DF_CMD_PIN_ITEM, 0);
				return UI_DONE;
			}
			if (e->id == ID_ITEMS_TILES && gallery_press(view, s, e))
			{
				return UI_DONE;
			}
			const df_selection_action* action = selection_action_at(e);
			if (action != NULL)
			{
				const df_command cmd = action->command;
				if (df_command_enabled(cmd))
				{
					uint32_t menu = 0;
					if (cmd == DF_CMD_MENU_OPEN)
					{
						menu = DF_MENU_OPEN;
					}
					else if (cmd == DF_CMD_MENU_TOOLS_TOOLBAR)
					{
						menu = DF_MENU_TOOLS_TOOLBAR;
					}
					else if (cmd == DF_CMD_MENU_RATE_OR_LABEL)
					{
						menu = DF_MENU_RATE_OR_LABEL;
					}
					if (menu != 0)
					{
						const ld_rectf r = action->button.control.bounds;
						const dd_status result = ui_menu_show(view, menu, e->id, e->item,
						                                      (ld_pointf){r.x, r.y + r.height});
						if (result != DD_OK)
						{
							df_log(df_cs("selection menu"), dd_status_name(result));
						}
					}
					else
					{
						df_frame_invoke(cmd);
					}
				}
				return UI_DONE;
			}
			if (e->id == ID_VIDEO_PLAY_PAUSE)
			{
				const df_selection_status_result st = df_view_state_selection_status(s);
				if (st.is_playing)
				{
					df_view_state_pause(s);
				}
				else
				{
					df_view_state_play(s);
				}
				return UI_DONE;
			}
			if (e->id == ID_VERBOSE_COPY)
			{
				copy_verbose_metadata();
				return UI_DONE;
			}
			if (e->id == ID_DESC_COPY)
			{
				if (state.block.desc_item != 0)
				{
					const df_array* text = &state.block.desc_text;
					const pf_clip_data clip = {.text = dd_string_make(text->p, text->count)};
					const dd_status result = pf_clipboard_set(&clip);
					if (result != DD_OK)
					{
						df_log(df_cs("copy description"), dd_status_name(result));
					}
				}
				return UI_DONE;
			}
			if (e->id >= ID_DESC_TOGGLE && e->id < ID_DESC_TOGGLE + DF_DESC_FIELDS)
			{
				const uint32_t index = e->id - ID_DESC_TOGGLE;
				description_set_open(&state.block, index, state.block.desc_rows[index].toggle.icon != DF_ICON_DOWN);
				return UI_DONE;
			}
			if (e->id == ID_DESC_URLS)
			{
				if (state.block.desc_links.count > 0)
				{
					const ld_rectf r = state.block.desc_urls.control.bounds;
					const dd_status result = ui_menu_show(view, DF_MENU_DESCRIPTION_LINKS, e->id,
					                                      state.block.desc_generation,
					                                      (ld_pointf){r.x, r.y + r.height});
					if (result != DD_OK)
					{
						df_log(df_cs("description links menu"), dd_status_name(result));
					}
				}
				return UI_DONE;
			}
			if (e->id == ID_NOTICE_ACTION && !df_search_is_empty(&state.notice_action_search))
			{
				df_view_state_open(s, &state.notice_action_search, (dd_view_string){NULL, 0});
				return UI_DONE;
			}
			if (e->id == ID_FOOTER_COPIES_LINK && !df_search_is_empty(&state.footer_copies_search))
			{
				df_view_state_open(s, &state.footer_copies_search, (dd_view_string){NULL, 0});
				return UI_DONE;
			}
			if (e->id == ID_PLACES_HEADER)
			{
				state.breakdown_expanded = true;
				df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE);
				return UI_DONE;
			}
			if (e->id == ID_PLACES_CHIP_BTN && e->item < DF_MAX_PLACES_CHIPS)
			{
				df_view_state_open(s, &state.block.places_chip_items[e->item].search, (dd_view_string){NULL, 0});
				return UI_DONE;
			}
			if (e->id == ID_EMPTY_ACTION_BTN && e->item < state.block.empty_actions.count)
			{
				const df_empty_action_item* act = &state.block.empty_action_items[e->item];
				switch (act->kind)
				{
				case DF_EMPTY_ADD_FOLDERS: df_frame_invoke(DF_CMD_OPTIONS); break;
				case DF_EMPTY_SEARCH: df_view_state_open(s, &act->search, (dd_view_string){NULL, 0}); break;
				case DF_EMPTY_CLEAR_FILTERS: clear_listing_filters(s); break;
				}
				return UI_DONE;
			}
			if (e->id == ID_CLEAR_FILTERS)
			{
				clear_listing_filters(s);
				return UI_DONE;
			}
			return UI_DEFAULT;
		}

	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		if (e->id == ID_ITEMS_SPLIT && e->type == UI_EV_COMMIT)
		{
			df_setting()->item_splitter_pos = (int32_t)lround(e->in.number * DF_ITEM_SPLITTER_MAX);
			return UI_DONE;
		}
		if (e->id == ID_VIDEO_SCRUBBER && s->display != NULL)
		{
			if (s->display->is_compare_video)
			{
				df_display_state_load_compare_preview(s->display, s, (int32_t)llround(e->in.number), 1000);
				df_view_items_update_playback(s);
				return UI_DONE;
			}
			const double dur = df_display_playback_duration(s->display);
			if (dur > 0.0 && s->display->session != NULL)
			{
				df_av_player_seek(s->player, s->display->session,
				                  df_display_state_media_start(s->display) + (e->in.number / 1000.0) * dur,
				                  e->type == UI_EV_CHANGE);
				df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_PAINT:
		if (e->id == ID_EMPTY_ICON)
		{
			paint_empty_icon(view, &e->in.paint);
			return UI_DONE;
		}
		if (e->id == ID_READING_NOTICE_BACKGROUND)
		{
			const ui_paint_event* p = &e->in.paint;
			draw_list_fill_rounded_rect(p->rec, p->pixels, (int32_t)lroundf(6.0f * p->scale),
			                            draw_color_rgba8(45, 120, 199, 32));
			return UI_DONE;
		}
		if (e->id == ID_ZOOM_VIEWER)
		{
			df_zoom_nav_paint(&state.zoom_nav, &e->in.paint, &state.block.zoom_viewer, s);
			return UI_DONE;
		}
		if (e->id == ID_MEDIA_VIDEO)
		{
			const ui_paint_event* p = &e->in.paint;
			df_display_state_draw_subtitles(s->display, p->rec, pf_textures(), p->pixels, p->now, p->scale);
			return UI_DONE;
		}
		if (e->id == ID_MEDIA_COLLAGE)
		{
			df_view_items_paint_collage(&e->in.paint, s);
			return UI_DONE;
		}
		if (e->id == ID_MEDIA_MONITOR || e->id == ID_MEDIA_C64_CONTROLS)
		{
			df_media_monitor_paint(&state.monitor, (df_media_presentation_kind)state.active_monitor_kind, s, view,
			                       &e->in.paint, true);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_STEP:
		if (e->id == ID_MEDIA_C64_CONTROLS)
		{
			df_view_items_c64_frame_changed(s);
			return UI_DONE;
		}
		if (e->id == ID_MEDIA_MONITOR && state.block.root_switch.shown == 0 && state.block.media_switch.shown == 4u)
		{
			state.block.media_monitor.updates += 1;
			ui_update(&state.block.view, ID_MEDIA_MONITOR);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_Q_SNAPSHOT:
		if (e->id == ID_MEDIA_MONITOR && state.monitor.kind == DF_MEDIA_PRES_TRACKER)
		{
			return df_tracker_monitor_snapshot(&state.monitor.control.tracker, reply);
		}
		return UI_DEFAULT;

	case UI_EV_KEY:
		if (e->id == ID_MEDIA_MONITOR && state.monitor.kind == DF_MEDIA_PRES_TRACKER &&
		    df_tracker_monitor_key(&state.monitor.control.tracker, view, &e->in.input) == UI_DONE)
		{
			ui_update(view, e->id);
			return UI_DONE;
		}
		if (e->in.input.key == UI_KEY_ESCAPE && e->in.input.kind == UI_IN_KEY_DOWN && items_cancel_comparison(s))
		{
			return UI_DONE;
		}
		if (e->id == ID_MEDIA_C64_CONTROLS && state.active_monitor_kind == DF_MEDIA_PRES_C64_RUNNING)
		{
			if (df_view_state_c64_key_down(s, e->in.input.key, e->in.input.mods))
			{
				return UI_DONE;
			}
		}
		return df_frame_common_event(view, e, reply);

	case UI_EV_VIEW:
		if ((e->id == ID_ZOOM_VIEWER || e->id == ID_MEDIA_VIEWER) && s != NULL && s->display != NULL)
		{
			df_display_state* d = s->display;
			if (d->comparing)
			{
				sync_pictures(s, d, true);
				return UI_DONE;
			}
			if (ui_viewer_inspecting(&state.block.view, e->id))
			{
				/* A press over the fitted photo inspects it: the zoom viewer takes the press and shows the photo
				   across the client area until it ends. The model's zoom stays as it was until then. */
				if (e->id == ID_MEDIA_VIEWER && !df_display_is_zoom_mode(d))
				{
					d->temporary_zoom = true;
					sync_media_pane(s);
					if (ui_viewer_hand_over(&state.block.view, ID_MEDIA_VIEWER, ID_ZOOM_VIEWER) == DD_OK)
					{
						df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_COMMAND_STATE);
					}
					else
					{
						d->temporary_zoom = false;
						sync_media_pane(s);
					}
				}
				else
				{
					sync_pictures(s, d, df_display_is_zoom_mode(d));
				}
				return UI_DONE;
			}
			df_view_take_viewer(s, e->id == ID_ZOOM_VIEWER ? &state.block.zoom_viewer : &state.block.media_viewer);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_RESIZED:
		df_preview_resize(&state.block.preview, view);
		if (state.block.root_switch.shown == 0u && state.block.media_switch.shown == 4u && fit_items_monitor())
		{
			ui_update(view, ID_MEDIA_MONITOR);
		}
		/* fall through */
	case UI_EV_SCALE: relayout_pictures(s); return df_frame_common_event(view, e, reply);

	default: return df_frame_common_event(view, e, reply);
	}
}

/* ---- df_view_ops implementation ------------------------------------------------------------------------------ */

static ui_view* items_view_ptr(void)
{
	return &state.block.view;
}

bool df_view_items_focus_list(void)
{
	/* A running Commodore 64 hears the arrows, which the list would take to select another file. */
	const bool machine = state.active_monitor_kind == DF_MEDIA_PRES_C64_RUNNING;
	return ui_view_shown(&state.block.view) &&
	       ui_focus(&state.block.view, machine ? ID_MEDIA_C64_CONTROLS : ID_ITEMS_TILES);
}

static void items_activate(df_view_state* s, ld_size extent)
{
	(void)extent;
	state.model = s;
	state.wheel = 0.0f;
	rebuild_sections_and_bind(s);
	update_places_and_related_rows(s);
	update_notices_and_footer(s);
	sync_media_pane(s);
	(void)ui_focus(&state.block.view, ID_ITEMS_TILES);
}

static void items_deactivate(df_view_state* s)
{
	state.search_due = 0;
	state.search_visible = false;
	if (s->display != NULL)
	{
		s->display->comparing = false;
	}
	df_c64_picture_clear(&state.c64_picture, &state.block.view, ID_MEDIA_C64_FRAME);
	for (size_t i = 0; i < s->listing.items.count; ++i)
	{
		df_item* item = (df_item*)df_array_at(&s->listing.items, i);
		df_item_set_visible(item, false);
	}
	clear_visible_window();
	state.window_model = NULL;
	if (s->item_index != NULL)
	{
		df_index_state_clear_visible_thumbnails(s->item_index, &state);
	}
}

static void items_refresh(df_view_state* s)
{
	df_view_state_open(s, &s->search, (dd_view_string){NULL, 0});
}

static void items_update_media_elements(df_view_state* s)
{
	state.model = s;
	sync_media_pane(s);
}

static bool items_key_down(df_view_state* s, uint16_t key, uint16_t mods)
{
	if (s == NULL || s->view_mode != DF_VIEW_TYPE_ITEMS || (mods & UI_MOD_ALT) != 0)
	{
		return false;
	}
	if (s->display != NULL && df_display_state_is_zoom_mode(s->display))
	{
		return false;
	}

	const bool primary = (mods & UI_MOD_CTRL) != 0;
	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	const bool focus_only = primary && !shift;

	if (key == UI_KEY_LEFT)
	{
		if (focus_only)
		{
			df_view_state_focus_next(s, false);
		}
		else
		{
			df_view_state_select_next(s, false, primary, shift);
		}
		return true;
	}
	if (key == UI_KEY_RIGHT)
	{
		if (focus_only)
		{
			df_view_state_focus_next(s, true);
		}
		else
		{
			df_view_state_select_next(s, true, primary, shift);
		}
		return true;
	}
	if (key == UI_KEY_HOME)
	{
		if (focus_only)
		{
			df_view_state_focus_end(s, false);
		}
		else
		{
			df_view_state_select_end(s, false, primary, shift);
		}
		return true;
	}
	if (key == UI_KEY_END)
	{
		if (focus_only)
		{
			df_view_state_focus_end(s, true);
		}
		else
		{
			df_view_state_select_end(s, true, primary, shift);
		}
		return true;
	}
	if (key == UI_KEY_SPACE && primary && !shift)
	{
		df_view_state_toggle_focus(s);
		return true;
	}
	if (key == UI_KEY_UP)
	{
		df_view_state_stop_slideshow(s);
		df_view_items_line_up(primary, shift);
		df_frame_make_visible(s->focus_key);
		return true;
	}
	if (key == UI_KEY_DOWN)
	{
		df_view_state_stop_slideshow(s);
		df_view_items_line_down(primary, shift);
		df_frame_make_visible(s->focus_key);
		return true;
	}
	return false;
}

static void items_items_changed(df_view_state* s, bool path_changed)
{
	state.model = s;
	if (path_changed)
	{
		state.search_due = 0;
		state.search_visible = false;
		/* Another listing: nothing of the last one's window shows until the tiles say what does. */
		clear_visible_window();
		state.range_first = 0;
		state.range_count = 0;
		state.range_shown = 0;
		state.scroll_direction = 1;
	}
	rebuild_sections_and_bind(s);
	update_places_and_related_rows(s);
	update_notices_and_footer(s);
}

static void items_display_changed(df_view_state* s)
{
	state.model = s;
	state.block.media_scroll.scroll.offset = (ui_scroll_point){0.0, 0.0};
	ui_update(&state.block.view, ID_MEDIA_SCROLL);
	sync_media_pane(s);
}

static bool items_escape(df_view_state* s)
{
	return items_cancel_comparison(s);
}

static const df_view_bars items_bars_def = {
	.navigation = true,
	.bottom =
		{
			{.control = DF_BAR_CONTROL_ITEM_SIZE},
			{.control = DF_BAR_CONTROL_ITEM_FILTER},
			{.command = DF_CMD_FILTER_PHOTOS},
			{.command = DF_CMD_FILTER_VIDEOS},
			{.command = DF_CMD_FILTER_AUDIO},
			{.command = DF_CMD_BROWSE_RECURSIVE},
			{.control = DF_BAR_CONTROL_ITEM_TOTALS},
			{.command = DF_CMD_MENU_GROUP_TOOLBAR},
		},
	.bottom_count = 8,
	.bottom_leading =
		{
			{.command = DF_CMD_VIEW_OTHER_SCREEN},
			{.command = DF_CMD_OPTIONS},
			{.command = DF_CMD_MENU_TOOLS},
			{.command = DF_CMD_PLAYBACK_MENU},
			{.command = DF_CMD_MENU_RECENT_CHANGES},
			{.command = DF_CMD_MENU_OPEN_STATUS},
		},
	.bottom_leading_count = 6,
};

static const df_view_bars* items_bars(df_view_state* s)
{
	(void)s;
	return &items_bars_def;
}

static const df_view_menu* items_context_menu(df_view_state* s, ld_pointf at)
{
	if (s == NULL)
	{
		return NULL;
	}
	/* A closed view keeps the bounds it was last laid out with, but no pane of it is under any point. */
	const ld_rectf media_b = state.block.media_scroll.control.bounds;
	if (state.shown && at.x >= media_b.x && at.x < media_b.x + media_b.width && at.y >= media_b.y &&
	    at.y < media_b.y + media_b.height)
	{
		const ld_rectf pic_b = state.block.media_switch.control.bounds;
		if (at.x >= pic_b.x && at.x < pic_b.x + pic_b.width && at.y >= pic_b.y && at.y < pic_b.y + pic_b.height)
		{
			return df_media_view_menu();
		}
		return df_media_details_menu();
	}

	if (s->selected.items.count > 0)
	{
		return &s_listing_menu;
	}
	return &s_listing_space_menu;
}

void df_view_items_video_frame_changed(const df_display_state* d)
{
	if (state.active_monitor_kind != DF_MEDIA_PRES_VIDEO)
	{
		return;
	}
	state.block.media_video.texture = df_display_primary_texture(d);
	state.block.media_video.overlay = true;
	state.block.media_video.size = df_display_primary_size(d);
	state.block.media_video.pending = df_display_is_pending(d) ? 1u : 0u;
	ui_update(&state.block.view, ID_MEDIA_VIDEO);
}

void df_view_items_c64_frame_changed(const df_view_state* s)
{
	if (s != NULL && state.model == s && s->view_mode == DF_VIEW_TYPE_ITEMS &&
	    state.active_monitor_kind == DF_MEDIA_PRES_C64_RUNNING && !df_display_is_zoom_mode(s->display) &&
	    df_c64_picture_sync(&state.c64_picture, &state.block.view, ID_MEDIA_C64_FRAME, s->display))
	{
		state.block.media_c64_controls.updates += 1;
		ui_update(&state.block.view, ID_MEDIA_C64_CONTROLS);
	}
}

void df_view_items_tick(df_view_state* s, double time_now)
{
	if (s == NULL || s->view_mode != DF_VIEW_TYPE_ITEMS)
	{
		return;
	}
	if (state.search_due != 0 && time_now >= state.search_due)
	{
		state.search_due = 0;
		state.search_visible = true;
		update_notices_and_footer(s);
	}
	if (time_now >= state.next_first_read_check)
	{
		state.next_first_read_check = time_now + 1.0;
		const bool first = is_first_read(s->item_index);
		if (first != state.reading_line_active ||
		    (first || is_reading_collection(s->item_index)) != state.reading_collection)
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE);
		}
		else
		{
			(void)update_reading_line(s->item_index);
		}
	}

	if (time_now >= state.next_thumbnail_retry)
	{
		state.next_thumbnail_retry = time_now + 1.5;
		retry_visible_thumbnails(s);
	}
}

const df_view_ops df_view_items_ops = {
	.type = DF_VIEW_TYPE_ITEMS,
	.view = items_view_ptr,
	.fn = items_view_fn,
	.activate = items_activate,
	.deactivate = items_deactivate,
	.refresh = items_refresh,
	.update_media_elements = items_update_media_elements,
	.items_changed = items_items_changed,
	.display_changed = items_display_changed,
	.escape = items_escape,
	.key_down = items_key_down,
	.bars = items_bars,
	.context_menu = items_context_menu,
};

/* ---- Public queries, navigation, layout, and test hooks ------------------------------------------------------ */

void df_view_items_forget_model(const df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	/* The textures go from the table they are in while it stands; a table already gone, or another's, took its own. */
	draw_textures* const textures = s->textures;
	thumb_cache_forget_all(textures != NULL && textures == state.thumb_cache_textures ? textures : NULL);
	forget_visible_window(s);
	df_view_items_unbind_listing(s);
	if (state.model == s)
	{
		sync_tracker_bank(NULL);
		df_c64_picture_clear(&state.c64_picture, &state.block.view, ID_MEDIA_C64_FRAME);
		df_media_monitor_clear(&state.monitor);
		state.model = NULL;
	}
}

const df_keyboard_region* df_view_items_keyboard_region(df_keyboard_area area)
{
	const df_view_state* s = get_model();
	if (s != NULL && df_display_is_zoom_mode(s->display))
	{
		return NULL;
	}

	static df_keyboard_region s_panel_region;
	static df_keyboard_region s_listing_region;

	switch (area)
	{
	case DF_KEYBOARD_AREA_NONE: return NULL;
	case DF_KEYBOARD_AREA_PANEL:
		s_panel_region.part_count = (s != NULL && !df_item_set_is_empty(&s->selected)) ? 1 : 0;
		return &s_panel_region;
	case DF_KEYBOARD_AREA_LISTING:
	{
		size_t count = state.sections.count;
		if (count == 0 && s != NULL && s->listing.groups.count > 0)
		{
			count = s->listing.groups.count;
		}
		if (count == 0)
		{
			count = 1;
		}
		s_listing_region.part_count = count;
		return &s_listing_region;
	}
	}
	return NULL;
}

int32_t df_layout_media_column(df_media_column_item* const* priority, size_t priority_count,
                               df_media_column_item* const* detail, size_t detail_count,
                               df_media_column_item* const* all, size_t all_count, ld_rect pane,
                               df_media_column_item* media)
{
	const int32_t pane_w = pane.right - pane.left;
	const int32_t pane_h = pane.bottom - pane.top;
	const int32_t gap = DF_PANEL_SPACING;

	if (priority_count == 0)
	{
		int32_t total_h = 0;
		for (size_t i = 0; i < all_count; ++i)
		{
			if (i > 0)
			{
				total_h += gap;
			}
			total_h += all[i]->desired.height;
		}
		if (total_h <= 0)
		{
			return 0;
		}
		const int32_t free_h = pane_h - total_h;
		const int32_t top = (free_h > 0 ? free_h : 0) / 2;
		int32_t y = pane.top + top;
		for (size_t i = 0; i < all_count; ++i)
		{
			const int32_t w = all[i]->desired.width < pane_w ? all[i]->desired.width : pane_w;
			const int32_t h = all[i]->desired.height;
			all[i]->bounds = (ld_rect){pane.left, y, pane.left + w, y + h};
			y += h + gap;
		}
		return top + total_h;
	}

	int32_t non_media_h = 0;
	for (size_t i = 0; i < priority_count; ++i)
	{
		if (i > 0)
		{
			non_media_h += gap;
		}
		if (priority[i] != media)
		{
			non_media_h += priority[i]->desired.height;
		}
	}

	int32_t media_h = media != NULL ? media->desired.height : 0;
	if (media != NULL && media_h + non_media_h > pane_h)
	{
		const int32_t half_pane = pane_h / 2;
		const int32_t floor_px = media->desired.height < half_pane ? media->desired.height : half_pane;
		const int32_t budget = pane_h - non_media_h;
		media_h = budget > floor_px ? budget : floor_px;
	}

	const int32_t block_h = media_h + non_media_h;

	int32_t detail_h = 0;
	for (size_t i = 0; i < detail_count; ++i)
	{
		if (i > 0)
		{
			detail_h += gap;
		}
		detail_h += detail[i]->desired.height;
	}

	const int32_t detail_gap = (block_h > 0 && detail_h > 0) ? gap : 0;
	const int32_t total_h = block_h + detail_gap + detail_h;
	const int32_t free_h = pane_h - total_h;
	const int32_t block_top = (free_h > 0 ? free_h : 0) / 2;

	int32_t y = pane.top + block_top;
	for (size_t i = 0; i < priority_count; ++i)
	{
		const int32_t w = priority[i]->desired.width < pane_w ? priority[i]->desired.width : pane_w;
		const int32_t h = (priority[i] == media) ? media_h : priority[i]->desired.height;
		priority[i]->bounds = (ld_rect){pane.left, y, pane.left + w, y + h};
		y += h + gap;
	}

	y = pane.top + block_top + block_h + detail_gap;
	for (size_t i = 0; i < detail_count; ++i)
	{
		const int32_t w = detail[i]->desired.width < pane_w ? detail[i]->desired.width : pane_w;
		const int32_t h = detail[i]->desired.height;
		detail[i]->bounds = (ld_rect){pane.left, y, pane.left + w, y + h};
		y += h + gap;
	}

	return block_top + total_h;
}

typedef struct df_items_pointer_gesture
{
	bool pressed;
	bool dragged;
	uint64_t key;
	int32_t drag_count;
} df_items_pointer_gesture;

static void items_gesture_press(df_items_pointer_gesture* g, uint64_t key)
{
	g->pressed = true;
	g->dragged = false;
	g->key = key;
}

static void items_gesture_move_outside(df_items_pointer_gesture* g, const df_view_state* vs)
{
	if (g->pressed && !g->dragged && vs != NULL && !df_item_set_is_empty(&vs->selected))
	{
		g->dragged = true;
		g->pressed = false;
		g->drag_count++;
	}
}

static void items_gesture_release(df_items_pointer_gesture* g, df_view_state* vs, uint64_t key)
{
	const bool had_press = g->pressed && !g->dragged && g->key == key;
	g->pressed = false;
	g->dragged = false;
	g->key = 0;
	if (had_press && vs != NULL && key != 0)
	{
		df_view_state_select_item(vs, key, false, false, false);
		(void)df_view_state_update_selection(vs);
	}
}

static void items_gesture_escape(df_items_pointer_gesture* g)
{
	g->pressed = false;
	g->dragged = false;
	g->key = 0;
}

dd_string df_view_items_reading_line_for_test(void)
{
	return state.reading_line_active ? df_cs(state.block.reading_line_buf) : df_string_empty();
}

const df_view_state* df_view_items_model_for_tests(void)
{
	return state.model;
}

void df_view_items_viewer_bounds_for_tests(ld_rectf* out_media, ld_rectf* out_zoom)
{
	if (out_media != NULL)
	{
		*out_media = state.block.media_viewer.control.bounds;
	}
	if (out_zoom != NULL)
	{
		*out_zoom = state.block.zoom_viewer.control.bounds;
	}
}

const ui_viewer_state* df_view_items_viewer_for_tests(bool zoom)
{
	return zoom ? &state.block.zoom_viewer : &state.block.media_viewer;
}

const df_zoom_nav* df_view_items_zoom_nav_for_tests(void)
{
	return &state.zoom_nav;
}

int32_t df_view_items_test_drag_for(df_view_state* vs, int32_t scenario)
{
	df_items_pointer_gesture g = {0};
	const uint64_t key = vs != NULL ? vs->focus_key : 1;

	switch (scenario)
	{
	case 0:
		items_gesture_press(&g, key);
		items_gesture_move_outside(&g, vs);
		return g.drag_count;
	case 1:
		items_gesture_press(&g, key);
		items_gesture_move_outside(&g, vs);
		items_gesture_move_outside(&g, vs);
		return g.drag_count;
	case 2:
		items_gesture_press(&g, key);
		items_gesture_release(&g, NULL, key);
		items_gesture_move_outside(&g, vs);
		return g.drag_count;
	case 3:
		items_gesture_press(&g, key);
		items_gesture_escape(&g);
		items_gesture_move_outside(&g, vs);
		return g.drag_count;
	default: return 0;
	}
}

void df_view_items_test_pointer_release(df_view_state* vs, uint64_t key, bool with_press)
{
	df_items_pointer_gesture g = {0};
	if (with_press)
	{
		items_gesture_press(&g, key);
	}
	items_gesture_release(&g, vs, key);
}

bool df_view_items_is_visible(uint64_t item_key)
{
	const df_view_state* s = get_model();
	if (s == NULL || item_key == 0 || state.window_model != s)
	{
		return false;
	}
	const df_listing* l = &s->listing;
	const size_t total = l->order.count;
	const size_t end = (size_t)state.range_first + state.range_count < total
	                       ? (size_t)state.range_first + state.range_count
	                       : total;
	for (size_t pos = shown_position(l, state.range_first, false); pos < end; pos = shown_position(l, pos + 1, false))
	{
		const df_item* item = df_listing_at_order(l, pos);
		if (item != NULL && item->key == item_key)
		{
			return true;
		}
	}
	return false;
}

void df_view_items_make_visible(uint64_t item_key)
{
	if (item_key != 0 && ui_view_shown(&state.block.view))
	{
		ui_reveal(&state.block.view, ID_ITEMS_TILES, item_key);
	}
}

void df_view_items_sync_selection(const df_view_state* s)
{
	state.block.tiles.items.focus = s->focus_key;
	state.block.tiles.items.anchor = s->selection_anchor_key;
	sync_gallery_rename(s);
	state.block.tiles.selection_pin = s->pin_item_key;
	state.block.tiles.stop_at_ends = df_setting()->stop_at_ends;
	if (ui_view_shown(&state.block.view))
	{
		ui_changed_selection(&state.block.view, ID_ITEMS_TILES);
	}
}

void df_view_items_stage_visible_thumbnails(void)
{
	df_view_state* s = get_model();
	if (s == NULL)
	{
		return;
	}
	/* Each surface the window and the display draw from is staged again where it went, its landing repainting. */
	if (state.window_model == s)
	{
		for (size_t i = 0; i < state.visible_keys.count; ++i)
		{
			df_item* item = df_listing_find(&s->listing, *(const uint64_t*)df_array_at(&state.visible_keys, i));
			if (item != NULL)
			{
				(void)df_item_request_tile_surface(item);
			}
		}
	}
	if (s->display != NULL)
	{
		const uint64_t keys[2] = {s->display->item1_key, s->display->item2_key};
		for (size_t k = 0; k < 2; ++k)
		{
			df_item* item = keys[k] != 0 ? df_listing_find(&s->listing, keys[k]) : NULL;
			if (item != NULL)
			{
				(void)df_item_request_tile_surface(item);
			}
		}
	}
}

bool df_view_items_note_thumbnail_stage(uint64_t key, bool has_surface)
{
	LD_CHECK(df_is_ui_thread());
	const df_view_state* s = state.bound_model;
	if (!state.shown || s == NULL || s != get_model() || s->view_mode != DF_VIEW_TYPE_ITEMS)
	{
		return false;
	}
	state.staged_item = key;
	if (has_surface && state.minimap_pending_item == key)
	{
		state.minimap_pending_item = 0;
		state.minimap_picture_ready = true;
	}
	return true;
}

bool df_view_items_paint_staged_thumbnails(bool paint_only)
{
	LD_CHECK(df_is_ui_thread());
	const uint64_t key = state.staged_item;
	const bool refresh_tooltip = state.minimap_picture_ready;
	state.staged_item = 0;
	state.minimap_picture_ready = false;
	if (!paint_only || key == 0)
	{
		return false;
	}
	/* A staged surface changes pixels, not geometry. A full relayout would dismiss the rail's tooltip. */
	ui_changed(&state.block.view, ID_ITEMS_TILES, key);
	if (refresh_tooltip)
	{
		ui_tooltip_refresh(&state.block.view, ID_ITEMS_TILES);
	}
	return true;
}

static void items_line_step(bool forward, bool primary, bool shift)
{
	df_view_state* s = get_model();
	if (s == NULL)
	{
		return;
	}
	const uint32_t cols = state.block.tiles.columns;
	if (cols > 1 && s->focus_key != 0 && s->listing.order.count > 0)
	{
		for (size_t pos = 0; pos < s->listing.order.count; ++pos)
		{
			const df_item* cur = df_listing_at_order(&s->listing, pos);
			if (cur != NULL && cur->key == s->focus_key)
			{
				const df_item* target = NULL;
				if (forward && pos + cols < s->listing.order.count)
				{
					target = df_listing_at_order(&s->listing, pos + cols);
				}
				else if (!forward && pos >= cols)
				{
					target = df_listing_at_order(&s->listing, pos - cols);
				}
				if (target != NULL)
				{
					df_view_state_stop_slideshow(s);
					if (primary && !shift)
					{
						df_view_state_move_focus(s, target->key);
					}
					else
					{
						df_view_state_select_item(s, target->key, primary, shift, false);
					}
					return;
				}
				break;
			}
		}
	}

	if (primary && !shift)
	{
		df_view_state_focus_next(s, forward);
	}
	else
	{
		df_view_state_select_next(s, forward, primary, shift);
	}
}

void df_view_items_line_up(bool primary, bool shift)
{
	items_line_step(false, primary, shift);
}

void df_view_items_line_down(bool primary, bool shift)
{
	items_line_step(true, primary, shift);
}
