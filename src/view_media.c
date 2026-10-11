// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Fullscreen media viewing and playback, and the secondary-screen presentation view.

#include "view_media.h"

#include "app.h"
#include "app_command_ids.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_sidebar.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "av_player.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "model_display.h"
#include "model_index.h"
#include "model_property.h"
#include "ui_media_monitor.h"
#include "ui_document.h"

#include <math.h>

#include <stdio.h>
#include <string.h>

/* ---- Control IDs --------------------------------------------------------------------------------------------- */

enum
{
	ID_MEDIA_ROOT_SWITCH = 1,
	/* Mode 0: Full-client media with floating overlay */
	ID_PIC_DOCK,
	ID_PIC_SWITCH,
	ID_PIC_VIEWER,
	ID_PIC_VIDEO,
	ID_PIC_C64,
	ID_PIC_OVERLAY_ROW,
	ID_PIC_LEFT_ARROW,
	ID_PIC_OVERLAY_PROPS,
	ID_PIC_OVERLAY_DESC,
	ID_PIC_RIGHT_ARROW,
	ID_PIC_TRANSPORT,
	ID_PIC_PLAY_PAUSE,
	ID_PIC_OPTIONS,
	ID_PIC_TIME,
	ID_PIC_SCRUBBER,
	ID_PIC_SLIDESHOW_PROGRESS,
	ID_OVERLAY_LEFT_BG,
	ID_OVERLAY_DESC,
	ID_OVERLAY_CENTRE_BG,
	ID_OVERLAY_TITLE,
	ID_OVERLAY_ZOOM,
	ID_OVERLAY_SLIDESHOW,
	ID_OVERLAY_EXIT,
	ID_OVERLAY_PROPS,
	ID_OVERLAY_TIME,
	ID_OVERLAY_SCRUBBER,
	ID_OVERLAY_PLAY_PAUSE,
	ID_OVERLAY_OPTIONS,
	ID_OVERLAY_SPLIT,
	ID_OVERLAY_STRIP,

	/* Mode 1: Centred stack of panels */
	ID_STACK_ROW,
	ID_STACK_LEFT_ARROW,
	ID_STACK_COL,
	ID_STACK_MONITOR,
	ID_STACK_PROPS,
	ID_STACK_DESC,
	ID_STACK_RIGHT_ARROW,
	ID_PIC_C64_FRAME,
	ID_AUDIO_MONITOR,
	ID_AUDIO_DETAILS,
	ID_AUDIO_PREVIOUS,
	ID_AUDIO_NEXT,
	ID_PIC_DURATION,
	ID_OVERLAY_DURATION,
	ID_AUDIO_LEFT,
	ID_AUDIO_RIGHT,
	ID_AUDIO_COMPACT_DETAILS,
	ID_OVERLAY_DETAILS,
	ID_OVERLAY_TAG,
	ID_OVERLAY_RATE_1,
	ID_OVERLAY_RATE_2,
	ID_OVERLAY_RATE_3,
	ID_OVERLAY_RATE_4,
	ID_OVERLAY_RATE_5,
	ID_OVERLAY_ROTATE_LEFT,
	ID_OVERLAY_ROTATE_RIGHT,
	ID_OVERLAY_EDIT,

	/* Secondary-screen presentation view */
	ID_PRES_SWITCH = 100,
	ID_PRES_VIEWER,
	ID_PRES_VIDEO,
	ID_PRES_MONITOR,
	ID_PRES_CAPTION,
	ID_PRES_CLOSE
};

enum
{
	DF_MEDIA_TIMER_TICK = 1,
	DF_PRES_TIMER_TICK = 2,
	DF_MEDIA_TIMER_REST = 3,
	DF_MEDIA_TIMER_RAIL = 4,
	DF_MEDIA_OVERLAY_FADE_MS = 160,
	DF_MEDIA_OVERLAY_REST_MS = 5000
};

enum
{
	DF_STACK_CONTENT_HEIGHT = 320,
	DF_STACK_MONITOR_MIN_HEIGHT = 160
};

static const double DF_CLOSE_REST_SECONDS = 3.0;

static const ui_field fullscreen_strip_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_item, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_item, name)},
	{.use = UI_USE_ASPECT, .type = UI_TYPE_WH32, .at = offsetof(df_item, layout_width)},
};

static const ui_def fullscreen_tile_rows[] = {
	{.kind = UI_COLUMN, .children = 1, .pad = 1, .align = UI_ALIGN_STRETCH},
	{.kind = UI_PICTURE, .grow = 1, .field = 3, .style = UI_PICTURE_ICON_FALLBACK},
};

static const ui_template fullscreen_tile = {fullscreen_tile_rows, 2, 70, 64};

/* ---- Property record for UI_PROPERTIES ----------------------------------------------------------------------- */

typedef struct df_media_prop_record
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
	uint8_t reserved;
	df_search link;
} df_media_prop_record;

static const ui_field media_prop_fields[] =
	{{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_media_prop_record, key)},
     {.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_media_prop_record, label)},
     {.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = offsetof(df_media_prop_record, value)},
     {.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(df_media_prop_record, icon)},
     {.use = UI_USE_GROUP, .type = UI_TYPE_U32, .at = offsetof(df_media_prop_record, group), .flags = UI_FIELD_HIDDEN},
     {.use = UI_USE_LINK, .type = UI_TYPE_BOOL, .at = offsetof(df_media_prop_record, has_link)},
     {.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_media_prop_record, ui_state)}};

/* ---- Media view block & state -------------------------------------------------------------------------------- */

typedef struct df_media_view_block
{
	ui_view view;
	ui_box_state root_dock;
	ui_switch_state root_switch;
	df_preview preview;

	/* Picture mode */
	ui_box_state pic_dock;
	ui_switch_state pic_switch;
	ui_viewer_state pic_viewer;
	ui_picture_state pic_video;
	ui_picture_state pic_c64_frame;
	ui_canvas_state pic_c64;

	ui_box_state pic_overlay_row;
	ui_button_state pic_left_arrow;
	ui_properties_state pic_overlay_props;
	ui_label_state pic_overlay_desc;
	char pic_overlay_desc_buf[DF_MESSAGE_CAP];
	ui_button_state pic_right_arrow;

	ui_box_state pic_transport;
	ui_box_state audio_left;
	ui_box_state audio_right;
	ui_canvas_state audio_monitor;
	ui_button_state audio_details;
	ui_button_state audio_compact_details;
	ui_button_state audio_previous;
	ui_button_state audio_next;
	ui_button_state pic_play_pause;
	ui_button_state pic_options;
	ui_label_state pic_time;
	ui_label_state pic_duration;
	df_media_clocks clocks;
	ui_slider_state pic_scrubber;
	ui_progress_state pic_slideshow_progress;

	ui_canvas_state overlay_left_bg;
	ui_button_state overlay_details;
	ui_label_state overlay_desc;
	ui_canvas_state overlay_centre_bg;
	ui_label_state overlay_title;
	char overlay_title_buf[DF_LINE_CAP];
	ui_button_state overlay_zoom;
	ui_button_state overlay_slideshow;
	ui_button_state overlay_exit;
	ui_button_state overlay_tag;
	ui_button_state overlay_rating[5];
	ui_button_state overlay_rotate_left;
	ui_button_state overlay_rotate_right;
	ui_button_state overlay_edit;
	ui_properties_state overlay_props;
	ui_label_state overlay_time;
	ui_label_state overlay_duration;
	ui_slider_state overlay_scrubber;
	ui_button_state overlay_play_pause;
	ui_button_state overlay_options;
	ui_split_state overlay_split;
	ui_tiles_state overlay_strip;

	/* Stack mode */
	ui_box_state stack_row;
	ui_button_state stack_left_arrow;
	ui_box_state stack_col;
	ui_canvas_state stack_monitor;
	ui_properties_state stack_props;
	ui_label_state stack_desc;
	char stack_desc_buf[DF_MESSAGE_CAP];
	ui_button_state stack_right_arrow;
} df_media_view_block;

typedef struct df_media_view_state
{
	df_media_view_block block;
	df_view_state* model;
	df_array props; /* df_media_prop_record */
	uint32_t props_generation;
	uint32_t active_kind; /* df_media_presentation_kind */
	uint32_t props_target;
	uint32_t scrub_display_generation;
	uint32_t scrub_av_generation;
	uint32_t scrubber_id;
	bool scrub_target_set;
	bool overlay_active;
	bool audio_details;
	uint64_t audio_key;
	bool overlay_visible;
	bool overlay_has_description;
	bool overlay_can_play;
	bool overlay_strip_bound;
	ui_color overlay_panel;
	uint64_t overlay_listing_generation;
	uint64_t overlay_focus;
	uint64_t overlay_display_generation;
	const df_view_state* overlay_model;
	df_array overlay_keys;
	ld_sizef port;        /* the photo viewer's pixels the picture was last laid out in */
	float wheel;          /* notches turned towards the next item, less those taken */
	df_zoom_nav zoom_nav; /* over the photo viewer */
	df_media_monitor_state monitor;
	df_c64_picture_state c64_picture;
} df_media_view_state;

/* ---- Secondary-screen presentation view block & state -------------------------------------------------------- */

typedef struct df_presentation_view_block
{
	ui_view view;
	ui_switch_state pres_switch;
	ui_viewer_state pres_viewer;
	ui_picture_state pres_video;
	ui_canvas_state pres_monitor;
	ui_label_state pres_caption;
	char pres_caption_buf[DF_LINE_CAP];
	ui_button_state pres_close;
} df_presentation_view_block;

typedef struct df_presentation_view_state
{
	df_presentation_view_block block;
	df_view_state* model;
	uint32_t active_kind;
	double pointer_moved_at;
	bool close_shown;
	ld_size extent;       /* the other screen's client area, in dips */
	ld_sizef port;        /* the viewer's pixels the picture was last laid out in */
	df_zoom_nav zoom_nav; /* over the viewer: the other screen's scale */
	df_media_monitor_state monitor;
} df_presentation_view_state;

/* ---- View definitions ---------------------------------------------------------------------------------------- */

#define OVERLAY_ACTION(control_id, member, cmd, title, glyph, size)                                                    \
	{.kind = UI_BUTTON,                                                                                                \
	 .id = control_id,                                                                                                 \
	 .width = size,                                                                                                    \
	 .style = UI_BUTTON_ICON,                                                                                          \
	 .command = cmd,                                                                                                   \
	 .label = title,                                                                                                   \
	 .icon = glyph,                                                                                                    \
	 .flags = UI_HIDDEN | UI_TOOLTIP,                                                                                  \
	 .motion = UI_MOTION_FADE,                                                                                         \
	 .duration = DF_MEDIA_OVERLAY_FADE_MS,                                                                             \
	 .state = (uint32_t)offsetof(df_media_view_block, member)}

static const ui_def media_def[] =
	{{.kind = UI_DOCK, .children = 2, .flags = UI_POINTER, .state = offsetof(df_media_view_block, root_dock)},
     {.kind = UI_ROW,
      .children = 4,
      .id = ID_PIC_TRANSPORT,
      .height = 48,
      .dock = UI_BOTTOM,
      .pad = 8,
      .gap = 8,
      .align = UI_ALIGN_CENTRE,
      .flags = UI_PANEL | UI_HIDDEN,
      .state = offsetof(df_media_view_block, pic_transport)},
     {.kind = UI_ROW,
      .children = 1,
      .id = ID_AUDIO_LEFT,
      .grow = 3,
      .flags = UI_HIDDEN,
      .state = offsetof(df_media_view_block, audio_left)},
     {.kind = UI_BUTTON,
      .id = ID_AUDIO_PREVIOUS,
      .width = 32,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_LEFT,
      .command = DF_CMD_BROWSE_PREVIOUS_ITEM,
      .flags = UI_HIDDEN,
      .motion = UI_MOTION_FADE,
      .state = offsetof(df_media_view_block, audio_previous)},
     {.kind = UI_ROW, .children = 6, .grow = 4, .gap = 4, .align = UI_ALIGN_CENTRE},
     {.kind = UI_BUTTON,
      .id = ID_PIC_PLAY_PAUSE,
      .label = DF_T_COMMAND_PLAY,
      .motion = UI_MOTION_FADE,
      .width = 32,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_PLAY,
      .state = offsetof(df_media_view_block, pic_play_pause)},
     {.kind = UI_LABEL,
      .id = ID_PIC_TIME,
      .motion = UI_MOTION_FADE,
      .style = UI_TEXT_SMALL,
      .state = offsetof(df_media_view_block, pic_time),
      .buffer = offsetof(df_media_view_block, clocks.elapsed),
      .capacity = sizeof(((df_media_view_block*)0)->clocks.elapsed)},
     {.kind = UI_SLIDER,
      .id = ID_PIC_SCRUBBER,
      .label = DF_T_TIMELINE_TITLE,
      .motion = UI_MOTION_FADE,
      .style = UI_SLIDER_TIMELINE,
      .flags = UI_TOOLTIP,
      .grow = 1,
      .min = 0.0,
      .max = 1000.0,
      .step = 1.0,
      .state = offsetof(df_media_view_block, pic_scrubber)},
     {.kind = UI_LABEL,
      .id = ID_PIC_DURATION,
      .motion = UI_MOTION_FADE,
      .style = UI_TEXT_SMALL,
      .state = offsetof(df_media_view_block, pic_duration),
      .buffer = offsetof(df_media_view_block, clocks.duration),
      .capacity = sizeof(((df_media_view_block*)0)->clocks.duration)},
     {.kind = UI_BUTTON,
      .id = ID_PIC_OPTIONS,
      .motion = UI_MOTION_FADE,
      .label = DF_T_COMMAND_PLAYBACK_MENU,
      .style = UI_BUTTON_MENU,
      .flags = UI_BUTTON_ICON_ONLY | UI_TOOLTIP,
      .icon = DF_ICON_MEDIA_OPTIONS,
      .group = DF_MENU_PLAYBACK,
      .state = offsetof(df_media_view_block, pic_options)},
     {.kind = UI_PROGRESS,
      .id = ID_PIC_SLIDESHOW_PROGRESS,
      .width = 64,
      .max = 1000.0,
      .flags = UI_HIDDEN,
      .state = offsetof(df_media_view_block, pic_slideshow_progress)},
     {.kind = UI_ROW,
      .children = 2,
      .id = ID_AUDIO_RIGHT,
      .grow = 3,
      .align = UI_JUSTIFY_END,
      .flags = UI_HIDDEN,
      .state = offsetof(df_media_view_block, audio_right)},
     {.kind = UI_BUTTON,
      .id = ID_AUDIO_DETAILS,
      .width = 32,
      .style = UI_BUTTON_ICON,
      .label = DF_T_COMMAND_TOGGLE_DETAILS,
      .icon = DF_ICON_DETAILS,
      .flags = UI_HIDDEN | UI_TOOLTIP,
      .motion = UI_MOTION_FADE,
      .state = offsetof(df_media_view_block, audio_details)},
     {.kind = UI_BUTTON,
      .id = ID_AUDIO_NEXT,
      .width = 32,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_RIGHT,
      .command = DF_CMD_BROWSE_NEXT_ITEM,
      .flags = UI_HIDDEN,
      .motion = UI_MOTION_FADE,
      .state = offsetof(df_media_view_block, audio_next)},
     OVERLAY_ACTION(ID_AUDIO_COMPACT_DETAILS, audio_compact_details, DF_CMD_NONE, DF_T_COMMAND_TOGGLE_DETAILS,
                    DF_ICON_DETAILS, 32),

     {.kind = UI_SWITCH,
      .children = 3,
      .id = ID_MEDIA_ROOT_SWITCH,
      .dock = UI_FILL,
      .flags = UI_FOCUSABLE,
      .state = offsetof(df_media_view_block, root_switch)},

     /* Child 0: Full-client media */
     {.kind = UI_DOCK, .children = 3, .id = ID_PIC_DOCK, .state = offsetof(df_media_view_block, pic_dock)},
     {.kind = UI_ROW,
      .children = 4,
      .id = ID_PIC_OVERLAY_ROW,
      .dock = UI_BOTTOM,
      .pad = 12,
      .gap = 12,
      .align = UI_ALIGN_END | UI_JUSTIFY_BETWEEN,
      .state = offsetof(df_media_view_block, pic_overlay_row)},
     {.kind = UI_BUTTON,
      .id = ID_PIC_LEFT_ARROW,
      .width = 44,
      .height = 64,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_LEFT,
      .command = DF_CMD_BROWSE_PREVIOUS_ITEM,
      .state = offsetof(df_media_view_block, pic_left_arrow)},
     {.kind = UI_PROPERTIES,
      .id = ID_PIC_OVERLAY_PROPS,
      .min_width = 360,
      .max_width = 560,
      .max_height = 240,
      .flags = UI_PANEL,
      .state = offsetof(df_media_view_block, pic_overlay_props)},
     {.kind = UI_LABEL,
      .id = ID_PIC_OVERLAY_DESC,
      .min_width = 220,
      .max_width = 420,
      .max_height = 220,
      .pad = 8,
      .flags = UI_PANEL | UI_WRAP | UI_SELECTABLE | UI_HIDDEN,
      .state = offsetof(df_media_view_block, pic_overlay_desc),
      .buffer = offsetof(df_media_view_block, pic_overlay_desc_buf),
      .capacity = sizeof(((df_media_view_block*)0)->pic_overlay_desc_buf)},
     {.kind = UI_BUTTON,
      .id = ID_PIC_RIGHT_ARROW,
      .width = 44,
      .height = 64,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_RIGHT,
      .command = DF_CMD_BROWSE_NEXT_ITEM,
      .state = offsetof(df_media_view_block, pic_right_arrow)},

     {.kind = UI_SWITCH,
      .children = 4,
      .id = ID_PIC_SWITCH,
      .dock = UI_FILL,
      .state = offsetof(df_media_view_block, pic_switch)},
     {.kind = UI_VIEWER,
      .id = ID_PIC_VIEWER,
      .style = UI_VIEWER_CLICK_ZOOM | UI_VIEWER_WHEEL_PASS,
      .flags = UI_FOCUSABLE,
      .state = offsetof(df_media_view_block, pic_viewer)},
     {.kind = UI_PICTURE,
      .id = ID_PIC_VIDEO,
      .style = UI_PICTURE_VIDEO,
      .state = offsetof(df_media_view_block, pic_video)},
     {.kind = UI_DOCK, .children = 2, .gap = 4},
     {.kind = UI_CANVAS,
      .id = ID_PIC_C64,
      .dock = UI_BOTTOM,
      .height = 36,
      .flags = UI_FOCUSABLE,
      .state = offsetof(df_media_view_block, pic_c64)},
     {.kind = UI_PICTURE,
      .id = ID_PIC_C64_FRAME,
      .dock = UI_FILL,
      .state = offsetof(df_media_view_block, pic_c64_frame)},
     {.kind = UI_CANVAS,
      .id = ID_AUDIO_MONITOR,
      .flags = UI_PANEL | UI_FOCUSABLE | UI_TOOLTIP,
      .state = offsetof(df_media_view_block, audio_monitor)},

     /* These three stateless lanes take no space from the picture. */
     {.kind = UI_ROW, .children = 3, .dock = UI_OVER, .pad = 12, .gap = 12},
     {.kind = UI_DOCK, .children = 1, .grow = 3, .align = UI_ALIGN_STRETCH},
     {.kind = UI_DOCK, .children = 2, .dock = UI_BOTTOM},
     {.kind = UI_CANVAS,
      .id = ID_OVERLAY_LEFT_BG,
      .dock = UI_OVER,
      .flags = UI_HIDDEN | UI_DECORATIVE,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_left_bg)},
     {.kind = UI_COLUMN, .children = 1, .dock = UI_FILL, .pad = 16},
     {.kind = UI_LABEL,
      .id = ID_OVERLAY_DESC,
      .dock = UI_FILL,
      .style = UI_TEXT_BODY,
      .max_height = 180,
      .flags = UI_HIDDEN | UI_WRAP | UI_SELECTABLE,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_desc),
      .buffer = offsetof(df_media_view_block, pic_overlay_desc_buf),
      .capacity = sizeof(((df_media_view_block*)0)->pic_overlay_desc_buf)},

     {.kind = UI_DOCK, .children = 1, .grow = 4, .align = UI_ALIGN_STRETCH},
     {.kind = UI_DOCK, .children = 2, .dock = UI_BOTTOM},
     {.kind = UI_CANVAS,
      .id = ID_OVERLAY_CENTRE_BG,
      .dock = UI_OVER,
      .flags = UI_HIDDEN | UI_DECORATIVE,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_centre_bg)},
     {.kind = UI_COLUMN, .children = 3, .dock = UI_FILL, .pad = 12, .gap = DF_GAP_COMPACT},
     {.kind = UI_ROW, .children = 5, .gap = 4},
     {.kind = UI_BUTTON,
      .id = ID_OVERLAY_PLAY_PAUSE,
      .label = DF_T_COMMAND_PLAY,
      .width = 28,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_PLAY,
      .flags = UI_HIDDEN,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_play_pause)},
     {.kind = UI_LABEL,
      .id = ID_OVERLAY_TIME,
      .style = UI_TEXT_SMALL,
      .flags = UI_HIDDEN,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_time),
      .buffer = offsetof(df_media_view_block, clocks.elapsed),
      .capacity = sizeof(((df_media_view_block*)0)->clocks.elapsed)},
     {.kind = UI_SLIDER,
      .id = ID_OVERLAY_SCRUBBER,
      .label = DF_T_TIMELINE_TITLE,
      .style = UI_SLIDER_TIMELINE,
      .flags = UI_HIDDEN | UI_TOOLTIP,
      .grow = 1,
      .max = 1000.0,
      .step = 1.0,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_scrubber)},
     {.kind = UI_LABEL,
      .id = ID_OVERLAY_DURATION,
      .style = UI_TEXT_SMALL,
      .flags = UI_HIDDEN,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_duration),
      .buffer = offsetof(df_media_view_block, clocks.duration),
      .capacity = sizeof(((df_media_view_block*)0)->clocks.duration)},
     {.kind = UI_BUTTON,
      .id = ID_OVERLAY_OPTIONS,
      .width = 28,
      .label = DF_T_COMMAND_PLAYBACK_MENU,
      .style = UI_BUTTON_MENU,
      .icon = DF_ICON_MEDIA_OPTIONS,
      .group = DF_MENU_PLAYBACK,
      .flags = UI_HIDDEN | UI_TOOLTIP | UI_BUTTON_ICON_ONLY,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_options)},

     {.kind = UI_ROW, .children = 4, .gap = 4, .flags = UI_WRAP},
     {.kind = UI_LABEL,
      .id = ID_OVERLAY_TITLE,
      .min_width = 64,
      .style = UI_TEXT_HEADING,
      .flags = UI_HIDDEN,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_title),
      .buffer = offsetof(df_media_view_block, overlay_title_buf),
      .capacity = sizeof(((df_media_view_block*)0)->overlay_title_buf)},
     {.kind = UI_ROW, .children = 4, .gap = 2, .align = UI_ALIGN_CENTRE},
     OVERLAY_ACTION(ID_OVERLAY_DETAILS, overlay_details, DF_CMD_NONE, DF_T_COMMAND_TOGGLE_DETAILS, DF_ICON_DETAILS, 28),
     {.kind = UI_BUTTON,
      .id = ID_OVERLAY_ZOOM,
      .width = 28,
      .label = DF_T_COMMAND_ZOOM_PRESETS,
      .style = UI_BUTTON_MENU,
      .icon = DF_ICON_ZOOM_IN,
      .group = DF_MENU_ZOOM,
      .flags = UI_HIDDEN | UI_TOOLTIP | UI_BUTTON_ICON_ONLY,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_zoom)},
     {.kind = UI_BUTTON,
      .id = ID_OVERLAY_SLIDESHOW,
      .width = 28,
      .label = DF_T_COMMAND_SLIDESHOW,
      .style = UI_BUTTON_ICON,
      .command = DF_CMD_SLIDESHOW,
      .flags = UI_HIDDEN | UI_TOOLTIP,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_slideshow)},
     {.kind = UI_BUTTON,
      .id = ID_OVERLAY_EXIT,
      .width = 28,
      .label = DF_T_COMMAND_FULLSCREEN,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_FULLSCREEN_EXIT,
      .command = DF_CMD_VIEW_FULLSCREEN,
      .flags = UI_HIDDEN | UI_TOOLTIP,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_exit)},
     {.kind = UI_ROW, .children = 6, .gap = 1, .align = UI_ALIGN_CENTRE},
     OVERLAY_ACTION(ID_OVERLAY_TAG, overlay_tag, DF_CMD_TOOL_TAG, DF_T_PROP_NAME_TAG, DF_ICON_TAG, 24),
     OVERLAY_ACTION(ID_OVERLAY_RATE_1, overlay_rating[0], DF_CMD_RATE_1, DF_T_COMMAND_RATE_1, DF_ICON_STAR, 18),
     OVERLAY_ACTION(ID_OVERLAY_RATE_2, overlay_rating[1], DF_CMD_RATE_2, DF_T_COMMAND_RATE_2, DF_ICON_STAR, 18),
     OVERLAY_ACTION(ID_OVERLAY_RATE_3, overlay_rating[2], DF_CMD_RATE_3, DF_T_COMMAND_RATE_3, DF_ICON_STAR, 18),
     OVERLAY_ACTION(ID_OVERLAY_RATE_4, overlay_rating[3], DF_CMD_RATE_4, DF_T_COMMAND_RATE_4, DF_ICON_STAR, 18),
     OVERLAY_ACTION(ID_OVERLAY_RATE_5, overlay_rating[4], DF_CMD_RATE_5, DF_T_COMMAND_RATE_5, DF_ICON_STAR, 18),
     {.kind = UI_ROW, .children = 3, .gap = 2, .align = UI_ALIGN_CENTRE},
     OVERLAY_ACTION(ID_OVERLAY_ROTATE_LEFT, overlay_rotate_left, DF_CMD_TOOL_ROTATE_ANTICLOCKWISE,
                    DF_T_COMMAND_ROTATE_ANTICLOCKWISE, DF_ICON_ROTATE_ANTICLOCKWISE, 28),
     OVERLAY_ACTION(ID_OVERLAY_ROTATE_RIGHT, overlay_rotate_right, DF_CMD_TOOL_ROTATE_CLOCKWISE,
                    DF_T_COMMAND_ROTATE_CLOCKWISE, DF_ICON_ROTATE_CLOCKWISE, 28),
     OVERLAY_ACTION(ID_OVERLAY_EDIT, overlay_edit, DF_CMD_TOOL_EDIT, DF_T_COMMAND_EDIT, DF_ICON_EDIT, 28),
     {.kind = UI_PROPERTIES,
      .id = ID_OVERLAY_PROPS,
      .style = UI_PROPERTIES_INLINE,
      .max_height = 154,
      .flags = UI_HIDDEN,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_props)},
     {.kind = UI_DOCK, .children = 1, .grow = 3, .align = UI_ALIGN_STRETCH},
     {.kind = UI_SPLIT,
      .id = ID_OVERLAY_SPLIT,
      .children = 2,
      .dock = UI_BOTTOM,
      .height = 270,
      .style = UI_SPLIT_COLUMN,
      .min = 64,
      .flags = UI_HIDDEN,
      .state = offsetof(df_media_view_block, overlay_split)},
     {.kind = UI_SPACER, .height = 204},
     {.kind = UI_DOCK, .children = 1},
     {.kind = UI_TILES,
      .id = ID_OVERLAY_STRIP,
      .dock = UI_FILL,
      .style = UI_TILES_STRIP,
      .gap = 3,
      .flags = UI_HIDDEN,
      .motion = UI_MOTION_FADE,
      .duration = DF_MEDIA_OVERLAY_FADE_MS,
      .state = offsetof(df_media_view_block, overlay_strip)},

     /* Child 1: Centred stack of panels */
     {.kind = UI_ROW,
      .children = 3,
      .id = ID_STACK_ROW,
      .pad = 12,
      .gap = 12,
      .align = UI_ALIGN_CENTRE | UI_JUSTIFY_CENTRE,
      .state = offsetof(df_media_view_block, stack_row)},
     {.kind = UI_BUTTON,
      .id = ID_STACK_LEFT_ARROW,
      .width = 44,
      .height = 64,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_LEFT,
      .command = DF_CMD_BROWSE_PREVIOUS_ITEM,
      .state = offsetof(df_media_view_block, stack_left_arrow)},
     {.kind = UI_COLUMN,
      .children = 3,
      .id = ID_STACK_COL,
      .width = DF_MEDIA_STACK_MAX_WIDTH,
      .max_width = DF_MEDIA_STACK_MAX_WIDTH,
      .gap = DF_GAP_CONTROL,
      .state = offsetof(df_media_view_block, stack_col)},
     {.kind = UI_CANVAS,
      .id = ID_STACK_MONITOR,
      .min_height = DF_STACK_MONITOR_MIN_HEIGHT,
      .flags = UI_PANEL,
      .state = offsetof(df_media_view_block, stack_monitor)},
     {.kind = UI_PROPERTIES,
      .id = ID_STACK_PROPS,
      .max_height = 400,
      .flags = UI_PANEL,
      .state = offsetof(df_media_view_block, stack_props)},
     {.kind = UI_LABEL,
      .id = ID_STACK_DESC,
      .max_height = DF_STACK_DESCRIPTION_MAX_HEIGHT,
      .pad = 8,
      .flags = UI_PANEL | UI_WRAP | UI_SELECTABLE | UI_HIDDEN,
      .state = offsetof(df_media_view_block, stack_desc),
      .buffer = offsetof(df_media_view_block, stack_desc_buf),
      .capacity = sizeof(((df_media_view_block*)0)->stack_desc_buf)},
     {.kind = UI_BUTTON,
      .id = ID_STACK_RIGHT_ARROW,
      .width = 44,
      .height = 64,
      .style = UI_BUTTON_ICON,
      .icon = DF_ICON_RIGHT,
      .command = DF_CMD_BROWSE_NEXT_ITEM,
      .state = offsetof(df_media_view_block, stack_right_arrow)},
     DF_PREVIEW_ROWS(df_media_view_block, 0)};
#undef OVERLAY_ACTION

/* Close floats over the picture's top right, so showing it as the pointer moves never moves the picture; the zoom
   navigator lies below it. */
enum
{
	PRES_CLOSE_DIP = 36
};

static const ui_def presentation_def[] = {{.kind = UI_DOCK, .children = 3, .flags = UI_POINTER},
                                          {.kind = UI_LABEL,
                                           .id = ID_PRES_CAPTION,
                                           .dock = UI_BOTTOM,
                                           .pad = 8,
                                           .style = UI_TEXT_HEADING,
                                           .motion = UI_MOTION_FADE,
                                           .flags = UI_HIDDEN,
                                           .state = offsetof(df_presentation_view_block, pres_caption),
                                           .buffer = offsetof(df_presentation_view_block, pres_caption_buf),
                                           .capacity = sizeof(((df_presentation_view_block*)0)->pres_caption_buf)},
                                          {.kind = UI_SWITCH,
                                           .children = 3,
                                           .id = ID_PRES_SWITCH,
                                           .dock = UI_FILL,
                                           .state = offsetof(df_presentation_view_block, pres_switch)},
                                          {.kind = UI_VIEWER,
                                           .id = ID_PRES_VIEWER,
                                           .style = UI_VIEWER_CLICK_ZOOM | UI_VIEWER_WHEEL_ZOOM,
                                           .state = offsetof(df_presentation_view_block, pres_viewer)},
                                          {.kind = UI_PICTURE,
                                           .id = ID_PRES_VIDEO,
                                           .style = UI_PICTURE_VIDEO,
                                           .state = offsetof(df_presentation_view_block, pres_video)},
                                          {.kind = UI_CANVAS,
                                           .id = ID_PRES_MONITOR,
                                           .state = offsetof(df_presentation_view_block, pres_monitor)},
                                          {.kind = UI_ROW, .children = 1, .dock = UI_OVER, .align = UI_JUSTIFY_END},
                                          {.kind = UI_BUTTON,
                                           .id = ID_PRES_CLOSE,
                                           .width = PRES_CLOSE_DIP,
                                           .height = PRES_CLOSE_DIP,
                                           .align = UI_ALIGN_START,
                                           .style = UI_BUTTON_ICON,
                                           .icon = DF_ICON_CLOSE,
                                           .motion = UI_MOTION_FADE,
                                           .flags = UI_HIDDEN,
                                           .state = offsetof(df_presentation_view_block, pres_close)}};

/* The views' rows are their own from the start: their controls take updates before any window shows them. */
static df_media_view_state media_state = {
	.block = {.view = {.def = media_def,
                       .count = (uint32_t)(sizeof media_def / sizeof media_def[0]),
                       .size = (uint32_t)sizeof(df_media_view_block),
                       .name = DD_STR("media")}},
};

static df_presentation_view_state pres_state = {
	.block = {.view = {.def = presentation_def,
                       .count = (uint32_t)(sizeof presentation_def / sizeof presentation_def[0]),
                       .size = (uint32_t)sizeof(df_presentation_view_block),
                       .name = DD_STR("presentation")}},
};

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

static inline bool df_display_is_comparison(const df_display_state* d)
{
	return df_display_state_is_comparison(d);
}

static inline bool df_display_is_zoom_mode(const df_display_state* d)
{
	return df_display_state_is_zoom_mode(d);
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

static inline bool df_display_is_pending(const df_display_state* d)
{
	return d != NULL && d->selected_texture1 != NULL && d->selected_texture1->loading_packed;
}

static void sync_video_frame(ui_view* view, uint32_t id, ui_picture_state* video, const df_display_state* d)
{
	video->texture = df_display_primary_texture(d);
	video->overlay = true;
	video->size = df_display_primary_size(d);
	video->pending = df_display_is_pending(d) ? 1u : 0u;
	ui_update(view, id);
}

void df_view_media_video_frame_changed(const df_display_state* d, bool fullscreen, bool presentation)
{
	if (fullscreen && media_state.active_kind == DF_MEDIA_PRES_VIDEO)
	{
		sync_video_frame(&media_state.block.view, ID_PIC_VIDEO, &media_state.block.pic_video, d);
	}
	if (presentation && pres_state.active_kind == DF_MEDIA_PRES_VIDEO)
	{
		sync_video_frame(&pres_state.block.view, ID_PRES_VIDEO, &pres_state.block.pres_video, d);
	}
}

static inline double df_display_playback_duration(const df_display_state* d)
{
	return df_display_state_media_end(d) - df_display_state_media_start(d);
}

static inline int32_t df_display_slideshow_pos(const df_display_state* d)
{
	return df_display_state_slideshow_pos(d);
}

static df_view_state* get_media_model(void)
{
	return media_state.model != NULL ? media_state.model : df_view_state_instance();
}

/* The photo laid out in its viewer's pixels as they are now, and the viewer from that layout: an inspect decodes the
   photo whole, as zoom mode does. */
static void sync_picture(df_view_state* s, df_display_state* d)
{
	const df_zoom_view_state* zs = df_display_is_comparison(d) ? &d->comparison_zoom.primary
	                                                           : &s->common_display_state.zoom;
	const float scale = media_state.block.view.scale > 0.0f ? media_state.block.view.scale : 1.0f;
	media_state.port = df_view_viewer_port(&media_state.block.view, &media_state.block.pic_viewer.control);
	df_display_state_layout_pictures(d, s, zs, media_state.port, 2.0f * scale,
	                                 ui_viewer_inspecting(&media_state.block.view, ID_PIC_VIEWER), pf_textures());
	df_view_sync_viewer(&media_state.block.pic_viewer, d, zs, df_display_state_zoom_fit_scale(d, DF_ZOOM_PANE_PRIMARY),
	                    df_view_projected_panorama(s, d));
	df_zoom_nav_sync(&media_state.zoom_nav, &media_state.block.view, ID_PIC_VIEWER, &media_state.block.pic_viewer, s,
	                 false, 0.0f);
	ui_update(&media_state.block.view, ID_PIC_VIEWER);
}

/* The other screen's viewer in pixels: its bounds once laid out, else the screen's client area. */
static ld_sizef presentation_port(void)
{
	const ui_control* ctl = &pres_state.block.pres_viewer.control;
	if ((ctl->bounds.width > 0.0f && ctl->bounds.height > 0.0f) || pres_state.extent.width <= 0 ||
	    pres_state.extent.height <= 0)
	{
		return df_view_viewer_port(&pres_state.block.view, ctl);
	}
	const float scale = pres_state.block.view.scale > 0.0f ? pres_state.block.view.scale : 1.0f;
	return (ld_sizef){floorf((float)pres_state.extent.width * scale + 0.5f),
	                  floorf((float)pres_state.extent.height * scale + 0.5f)};
}

/* The other screen's picture at that screen's own zoom, laid out and decoded for its pixels; a panorama shows flat. */
static void sync_presentation_picture(df_view_state* s, df_display_state* d)
{
	df_zoom_view_state* oz = &s->common_display_state.other_zoom;
	const float scale = pres_state.block.view.scale > 0.0f ? pres_state.block.view.scale : 1.0f;
	pres_state.port = presentation_port();
	df_display_state_layout_other_screen(d, oz, pres_state.port, 2.0f * scale,
	                                     ui_viewer_inspecting(&pres_state.block.view, ID_PRES_VIEWER), pf_textures());
	df_view_sync_viewer(&pres_state.block.pres_viewer, d, oz, df_display_state_other_zoom_fit_scale(d), NULL);
	df_zoom_nav_sync(&pres_state.zoom_nav, &pres_state.block.view, ID_PRES_VIEWER, &pres_state.block.pres_viewer, s,
	                 true, (float)PRES_CLOSE_DIP);
	ui_update(&pres_state.block.view, ID_PRES_VIEWER);
}

static bool port_moved(ld_sizef was, ld_sizef now)
{
	return now.width > 0.0f && now.height > 0.0f &&
	       (fabsf(now.width - was.width) > 0.5f || fabsf(now.height - was.height) > 0.5f);
}

/* The photo's viewer grows and shrinks as the overlay row and the transport hide and show, which RESIZED does not
   tell: the picture is laid out again for its new pixels. */
static void follow_picture_port(df_view_state* s)
{
	df_display_state* d = s->display;
	if (d == NULL || media_state.block.root_switch.shown != 0u || media_state.block.pic_switch.shown != 0u ||
	    media_state.block.pic_viewer.control.bounds.width <= 0.0f)
	{
		return;
	}
	if (port_moved(media_state.port,
	               df_view_viewer_port(&media_state.block.view, &media_state.block.pic_viewer.control)))
	{
		sync_picture(s, d);
	}
}

/* As the photo's viewer: the other screen's moves as its caption shows and hides. */
static void follow_presentation_port(df_view_state* s)
{
	if (s == NULL || s->display == NULL || pres_state.block.pres_switch.shown != 0u ||
	    pres_state.block.pres_viewer.control.bounds.width <= 0.0f)
	{
		return;
	}
	if (port_moved(pres_state.port, presentation_port()))
	{
		sync_presentation_picture(s, s->display);
	}
}

/* The size the platform reports for the other screen, in dips, while its view has not been laid out. */
static ld_size presentation_screen_extent(void)
{
	pf_window_info wi = {0};
	if (pf_window_get(DF_WINDOW_OTHER_SCREEN, &wi) != DD_OK || wi.size.width <= 0 || wi.size.height <= 0)
	{
		return (ld_size){0, 0};
	}
	const double scale = wi.scale > 0.0 ? wi.scale : 1.0;
	return (ld_size){df_round_i32((double)wi.size.width / scale), df_round_i32((double)wi.size.height / scale)};
}

static bool fullscreen_scrub_target_is_current(const df_view_state* s)
{
	return media_state.scrub_target_set && s != NULL && s->display != NULL &&
	       media_state.scrub_display_generation == s->display_generation &&
	       media_state.scrub_av_generation == s->display->av_generation;
}

static void cancel_fullscreen_scrub(void)
{
	ui_view* view = &media_state.block.view;
	media_state.scrub_target_set = false;
	/* Capture loss commits a live drag, possibly after this callback has returned. Cancel the drag first. */
	media_state.block.pic_scrubber.dragging = 0;
	media_state.block.overlay_scrubber.dragging = 0;
	if (view->window != NULL && (view->capture == ID_PIC_SCRUBBER || view->capture == ID_OVERLAY_SCRUBBER))
	{
		const ui_input lost = {.kind = UI_IN_CAPTURE_LOST};
		(void)ui_window_input(view->window, &lost);
	}
}

static void fullscreen_overlay_timer(uint32_t timer, uint32_t ms)
{
	ui_view* view = &media_state.block.view;
	if (ui_view_shown(view))
	{
		const dd_status status = ui_view_timer(view, timer, ms);
		if (status != DD_OK)
		{
			df_log(df_cs("fullscreen overlay timer"), dd_status_name(status));
		}
	}
}

static void set_overlay_leaf(uint32_t id, bool show)
{
	ui_view* view = &media_state.block.view;
	ui_show(view, id, show);
	if (!df_render_animations_enabled())
	{
		ui_control* control = ui_state(view, id);
		control->motion = 0;
	}
}

static bool audio_monitor_active(void)
{
	const uint32_t kind = media_state.active_kind;
	return kind == DF_MEDIA_PRES_SID || kind == DF_MEDIA_PRES_TRACKER || kind == DF_MEDIA_PRES_AUDIO;
}

static bool overlay_transport(void)
{
	return media_state.overlay_active && (!audio_monitor_active() || media_state.block.view.bounds.width >= 720.0f);
}

static void sync_overlay_visibility(void)
{
	const bool show = media_state.overlay_active && media_state.overlay_visible;
	const bool description = show && media_state.overlay_has_description;
	const bool transport = show && media_state.overlay_can_play && overlay_transport();
	const bool audio = audio_monitor_active();
	const float width = media_state.block.view.bounds.width;
	const bool strip = show && media_state.overlay_strip_bound;
	set_overlay_leaf(ID_OVERLAY_DETAILS, show && audio && overlay_transport());
	set_overlay_leaf(ID_OVERLAY_LEFT_BG, description);
	set_overlay_leaf(ID_OVERLAY_DESC, description);
	set_overlay_leaf(ID_OVERLAY_CENTRE_BG, show);
	set_overlay_leaf(ID_OVERLAY_TITLE, show && media_state.block.overlay_title_buf[0] != '\0');
	set_overlay_leaf(ID_OVERLAY_ZOOM, show && media_state.active_kind == DF_MEDIA_PRES_PHOTO);
	set_overlay_leaf(ID_OVERLAY_SLIDESHOW, show);
	set_overlay_leaf(ID_OVERLAY_EXIT, show);
	const df_view_state* s = get_media_model();
	const df_item* item = show && s != NULL && s->display != NULL ? df_listing_find(&s->listing, s->display->item1_key)
	                                                              : NULL;
	const bool editable = item != NULL && df_file_type_has_trait(item->ft, DF_FILE_TRAIT_EDIT);
	const bool photo = show && media_state.active_kind == DF_MEDIA_PRES_PHOTO;
	set_overlay_leaf(ID_OVERLAY_TAG, show && df_command_visible(DF_CMD_TOOL_TAG));
	for (int i = 0; i < 5; ++i)
	{
		const uint32_t id = ID_OVERLAY_RATE_1 + (uint32_t)i;
		const uint32_t icon = editable && item->rating > i ? DF_ICON_STAR_SOLID : DF_ICON_STAR;
		if (media_state.block.overlay_rating[i].icon != icon)
		{
			media_state.block.overlay_rating[i].icon = icon;
			ui_update(&media_state.block.view, id);
		}
		set_overlay_leaf(id, editable);
	}
	set_overlay_leaf(ID_OVERLAY_ROTATE_LEFT, photo && df_command_visible(DF_CMD_TOOL_ROTATE_ANTICLOCKWISE));
	set_overlay_leaf(ID_OVERLAY_ROTATE_RIGHT, photo && df_command_visible(DF_CMD_TOOL_ROTATE_CLOCKWISE));
	set_overlay_leaf(ID_OVERLAY_EDIT, show && df_command_visible(DF_CMD_TOOL_EDIT));
	set_overlay_leaf(ID_OVERLAY_PROPS, show && media_state.props.count != 0);
	set_overlay_leaf(ID_OVERLAY_PLAY_PAUSE, transport);
	const bool clocks = transport && width >= 720.0f;
	set_overlay_leaf(ID_OVERLAY_TIME, clocks);
	set_overlay_leaf(ID_OVERLAY_DURATION, clocks);
	set_overlay_leaf(ID_OVERLAY_SCRUBBER, transport);
	set_overlay_leaf(ID_OVERLAY_OPTIONS, transport);
	if (strip)
	{
		set_overlay_leaf(ID_OVERLAY_SPLIT, true);
	}
	set_overlay_leaf(ID_OVERLAY_STRIP, strip);
}

static void cancel_overlay_item_capture(void)
{
	ui_view* view = &media_state.block.view;
	if (view->window != NULL && (view->capture == ID_OVERLAY_STRIP || view->capture == ID_OVERLAY_SPLIT))
	{
		const ui_input lost = {.kind = UI_IN_CAPTURE_LOST};
		(void)ui_window_input(view->window, &lost);
	}
}

static void unbind_overlay_strip(const df_view_state* s)
{
	if (media_state.overlay_model != s)
	{
		return;
	}
	cancel_overlay_item_capture();
	if (media_state.overlay_strip_bound)
	{
		media_state.overlay_strip_bound = false;
		ui_unbind(&media_state.block.view, ID_OVERLAY_STRIP);
		if (s != NULL && s->item_index != NULL)
		{
			df_index_state_clear_visible_thumbnails(s->item_index, &media_state);
		}
	}
	media_state.overlay_model = NULL;
	media_state.overlay_focus = 0;
	df_array_free(&media_state.overlay_keys);
}

void df_view_media_unbind_listing(const df_view_state* s)
{
	unbind_overlay_strip(s);
}

static void sync_overlay_strip(df_view_state* s)
{
	if (!media_state.overlay_active || s->listing.order.count == 0)
	{
		unbind_overlay_strip(media_state.overlay_model);
		set_overlay_leaf(ID_OVERLAY_SPLIT, false);
		return;
	}
	ui_view* view = &media_state.block.view;
	ui_tiles_state* tiles = &media_state.block.overlay_strip;
	const uint64_t key = s->display->item1_key;
	const bool rebind = !media_state.overlay_strip_bound || media_state.overlay_model != s ||
	                    media_state.overlay_listing_generation != s->listing.generation;
	if (rebind)
	{
		unbind_overlay_strip(media_state.overlay_model);
		uint32_t count;
		uint32_t order_count;
		if (!dd_size_to_u32(s->listing.items.count, &count) || !dd_size_to_u32(s->listing.order.count, &order_count))
		{
			df_log(df_cs("fullscreen filmstrip binding"), dd_status_name(DD_LIMIT));
			return;
		}
		const ui_binding binding = {
			.fields = fullscreen_strip_fields,
			.field_count = sizeof fullscreen_strip_fields / sizeof fullscreen_strip_fields[0],
			.records = s->listing.items.p,
			.count = count,
			.stride = sizeof(df_item),
			.order = (const uint32_t*)s->listing.order.p,
			.order_count = order_count,
			.templates = &fullscreen_tile,
			.template_count = 1,
			.generation = (uint32_t)s->listing.generation,
			.tags = {df_array_tag(&s->listing.items), df_array_tag(&s->listing.order)},
		};
		const dd_status status = ui_bind(view, ID_OVERLAY_STRIP, binding);
		if (status != DD_OK)
		{
			df_log(df_cs("fullscreen filmstrip binding"), dd_status_name(status));
			return;
		}
		media_state.overlay_listing_generation = s->listing.generation;
		media_state.overlay_model = s;
		media_state.overlay_strip_bound = true;
	}
	if (key != media_state.overlay_focus || media_state.overlay_display_generation != s->display_generation)
	{
		cancel_overlay_item_capture();
		media_state.overlay_display_generation = s->display_generation;
		media_state.overlay_focus = key;
		tiles->items.focus = key;
		tiles->items.anchor = key;
		ui_changed(view, ID_OVERLAY_STRIP, 0);
		ui_reveal(view, ID_OVERLAY_STRIP, key);
	}
}

static bool overlay_strip_is_current(const df_view_state* s)
{
	return media_state.overlay_active && media_state.overlay_visible && media_state.overlay_strip_bound &&
	       media_state.overlay_model == s && s != NULL && s->display != NULL &&
	       media_state.overlay_listing_generation == s->listing.generation &&
	       media_state.overlay_display_generation == s->display_generation;
}

static void reveal_overlay(void)
{
	media_state.overlay_visible = true;
	sync_overlay_visibility();
	fullscreen_overlay_timer(DF_MEDIA_TIMER_RAIL, 0);
	fullscreen_overlay_timer(DF_MEDIA_TIMER_REST, audio_monitor_active() ? 0 : DF_MEDIA_OVERLAY_REST_MS);
}

static void rest_overlay(void)
{
	ui_view* view = &media_state.block.view;
	fullscreen_overlay_timer(DF_MEDIA_TIMER_REST, 0);
	if (!media_state.overlay_active || audio_monitor_active())
	{
		return;
	}
	if (view->capture == ID_OVERLAY_SCRUBBER || view->capture == ID_OVERLAY_STRIP || view->capture == ID_OVERLAY_SPLIT)
	{
		fullscreen_overlay_timer(DF_MEDIA_TIMER_REST, DF_MEDIA_OVERLAY_REST_MS);
		return;
	}
	cancel_fullscreen_scrub();
	media_state.overlay_visible = false;
	sync_overlay_visibility();
	fullscreen_overlay_timer(DF_MEDIA_TIMER_RAIL, DF_MEDIA_OVERLAY_FADE_MS);
}

static void plan_overlay_thumbnails(df_view_state* s, uint32_t first, uint32_t count)
{
	if (s->item_index == NULL || first > s->listing.order.count)
	{
		return;
	}
	df_array* keys = &media_state.overlay_keys;
	if (keys->stride == 0)
	{
		df_array_init(keys, sizeof(uint64_t));
	}
	keys->alloc = df_alloc_process();
	df_array_clear(keys);
	const size_t available = s->listing.order.count - first;
	const size_t end = (size_t)first + (available < count ? available : count);
	for (size_t i = first; i < end; ++i)
	{
		df_item* item = df_listing_at_order(&s->listing, i);
		if (item != NULL)
		{
			uint64_t* key = df_array_push(keys);
			if (key == NULL)
			{
				df_log(df_cs("fullscreen filmstrip thumbnails"), dd_status_name(DD_NO_MEMORY));
				break;
			}
			*key = item->key;
			if (df_item_tile_surface(item).needs_stage)
			{
				df_item_stage_thumbnail_surface(item, false);
			}
		}
	}
	df_index_state_load_visible_thumbnails(s->item_index, &media_state, keys);
}

static void update_fullscreen_values(const df_view_state* s, bool floating)
{
	df_media_view_block* b = &media_state.block;
	ui_button_state* play = floating ? &b->overlay_play_pause : &b->pic_play_pause;
	const bool playing = df_display_state_is_playing(s->display);
	const uint32_t icon = playing ? DF_ICON_PAUSE : DF_ICON_PLAY;
	if (play->icon != icon || (play->checked != 0) != playing)
	{
		play->checked = playing ? 1u : 0u;
		play->icon = icon;
		ui_update(&b->view, floating ? ID_OVERLAY_PLAY_PAUSE : ID_PIC_PLAY_PAUSE);
	}
	df_media_update_timeline(s, &b->view, &b->clocks, floating ? ID_OVERLAY_TIME : ID_PIC_TIME,
	                         floating ? ID_OVERLAY_DURATION : ID_PIC_DURATION,
	                         floating ? ID_OVERLAY_SCRUBBER : ID_PIC_SCRUBBER);
	if (df_display_state_is_slideshow(s->display))
	{
		const double value = (double)df_display_slideshow_pos(s->display);
		if (b->pic_slideshow_progress.value != value)
		{
			b->pic_slideshow_progress.value = value;
			ui_changed(&b->view, ID_PIC_SLIDESHOW_PROGRESS, 0);
		}
	}
}

static void sync_fullscreen_transport(df_view_state* s, bool compare_video, bool allowed)
{
	df_media_view_block* b = &media_state.block;
	df_display_state* d = s->display;
	const bool show = d != NULL && (compare_video || (allowed && df_display_state_can_play_media(d)));
	const bool audio = audio_monitor_active();
	const bool seekable = show && (compare_video || df_display_state_can_seek_steps(d));
	const bool floating = overlay_transport();
	const uint32_t scrubber_id = floating ? ID_OVERLAY_SCRUBBER : ID_PIC_SCRUBBER;
	media_state.overlay_can_play = media_state.overlay_active && show;
	if (!seekable || !fullscreen_scrub_target_is_current(s) || media_state.scrubber_id != scrubber_id)
	{
		cancel_fullscreen_scrub();
	}
	if (seekable)
	{
		media_state.scrub_display_generation = s->display_generation;
		media_state.scrub_av_generation = d->av_generation;
		media_state.scrub_target_set = true;
		media_state.scrubber_id = scrubber_id;
	}
	if (show)
	{
		ui_show(&b->view, ID_PIC_SLIDESHOW_PROGRESS, df_display_state_is_slideshow(d));
		update_fullscreen_values(s, floating);
	}
	const float width = b->view.bounds.width;
	const bool lanes = audio && width >= 600.0f;
	ui_show(&b->view, ID_AUDIO_LEFT, lanes);
	ui_show(&b->view, ID_AUDIO_RIGHT, lanes);
	set_overlay_leaf(ID_AUDIO_PREVIOUS, lanes && !media_state.audio_details);
	set_overlay_leaf(ID_AUDIO_NEXT, lanes && !media_state.audio_details);
	set_overlay_leaf(ID_AUDIO_DETAILS, lanes);
	set_overlay_leaf(ID_AUDIO_COMPACT_DETAILS, audio && !lanes);
	b->audio_details.checked = media_state.audio_details ? 1u : 0u;
	b->audio_compact_details.checked = b->audio_details.checked;
	const bool clocks = show && (!audio || width >= 320.0f);
	set_overlay_leaf(ID_PIC_TIME, clocks);
	set_overlay_leaf(ID_PIC_DURATION, clocks);
	set_overlay_leaf(ID_PIC_SCRUBBER, !audio || show);
	set_overlay_leaf(ID_PIC_PLAY_PAUSE, !compare_video && (!audio || show));
	set_overlay_leaf(ID_PIC_OPTIONS, !compare_video && (!audio || show));
	ui_show(&b->view, ID_PIC_TRANSPORT, (audio || show) && !floating);
}

void df_view_media_update_playback(df_view_state* s)
{
	if (s->display == NULL)
	{
		return;
	}
	const bool floating = overlay_transport();
	const uint32_t scrubber_id = floating ? ID_OVERLAY_SCRUBBER : ID_PIC_SCRUBBER;
	if (fullscreen_scrub_target_is_current(s) && media_state.scrubber_id == scrubber_id &&
	    df_display_state_can_seek_steps(s->display))
	{
		update_fullscreen_values(s, floating);
	}
	else
	{
		const bool allowed = !df_display_is_zoom_mode(s->display) && !df_display_is_comparison(s->display);
		sync_fullscreen_transport(s, s->display->is_compare_video, allowed);
	}
}

static void fit_stack_monitor(void)
{
	/* The canvas measures at the stack's fixed width. */
	const float ratio = (float)DF_STACK_CONTENT_HEIGHT / (float)DF_MEDIA_STACK_MAX_WIDTH;
	if (media_state.block.stack_monitor.height_per_width != ratio)
	{
		media_state.block.stack_monitor.height_per_width = ratio;
		ui_update(&media_state.block.view, ID_STACK_MONITOR);
	}
}

static void sync_media_view(df_view_state* s)
{
	df_display_state* d = s->display;
	const df_media_presentation pres = df_classify_media_presentation(s, d, true);
	const bool compare_video = d != NULL && d->is_compare_video;
	const bool is_stack = !pres.picture;
	const bool hide_overlay = pres.kind == DF_MEDIA_PRES_C64_RUNNING ||
	                          (d != NULL && (df_display_is_zoom_mode(d) || df_display_is_comparison(d)));
	const bool was_audio = audio_monitor_active();
	if (media_state.active_kind != (uint32_t)pres.kind)
	{
		df_media_monitor_clear(&media_state.monitor);
	}
	media_state.active_kind = (uint32_t)pres.kind;
	const bool audio = audio_monitor_active();
	const bool new_audio = audio && (!was_audio || media_state.audio_key != d->item1_key);
	if (new_audio)
	{
		media_state.audio_key = d->item1_key;
		media_state.audio_details = false;
	}
	const bool overlay = d != NULL && df_display_state_is_one(d) && !hide_overlay &&
	                     (pres.kind == DF_MEDIA_PRES_PHOTO || pres.kind == DF_MEDIA_PRES_VIDEO ||
	                      (audio && !media_state.audio_details));
	const bool entered_overlay = overlay && !media_state.overlay_active;
	if (overlay != media_state.overlay_active)
	{
		cancel_fullscreen_scrub();
		media_state.overlay_active = overlay;
		media_state.overlay_visible = overlay;
		if (!overlay)
		{
			fullscreen_overlay_timer(DF_MEDIA_TIMER_REST, 0);
			fullscreen_overlay_timer(DF_MEDIA_TIMER_RAIL, 0);
		}
	}
	const uint32_t props_target = overlay         ? ID_OVERLAY_PROPS
	                              : is_stack      ? ID_STACK_PROPS
	                              : !hide_overlay ? ID_PIC_OVERLAY_PROPS
	                                              : 0;
	if (pres.kind != DF_MEDIA_PRES_C64_RUNNING)
	{
		df_c64_picture_clear(&media_state.c64_picture, &media_state.block.view, ID_PIC_C64_FRAME);
	}
	sync_fullscreen_transport(s, compare_video, is_stack ? audio : !hide_overlay);

	/* Compact selection panel rows */
	if (media_state.props.stride == 0)
	{
		df_array_init(&media_state.props, sizeof(df_media_prop_record));
		media_state.props.alloc = df_alloc_process();
	}
	df_array rows;
	df_array_init(&rows, sizeof(df_selection_row));
	const dd_status rows_status = df_view_state_create_selection_controls(s, true, &rows);
	/* Hidden controls keep their bindings, even when the media view is detached. */
	if (media_state.props_target != 0 &&
	    (media_state.props_target != props_target || rows.count > media_state.props.capacity))
	{
		ui_unbind(&media_state.block.view, media_state.props_target);
	}
	media_state.props_target = props_target;
	df_array_clear(&media_state.props);
	media_state.block.overlay_title_buf[0] = '\0';
	if (rows_status == DD_OK)
	{
		for (size_t i = 0; i < rows.count; ++i)
		{
			const df_selection_row* r = (const df_selection_row*)df_array_at(&rows, i);
			if (overlay && r->label.len == 0 && r->value.len == 0)
			{
				continue;
			}
			if (overlay && r->command == DF_CMD_NONE && dd_string_eq(r->label, df_tt(DF_T_SORT_BY_NAME)))
			{
				(void)df_text_copy(dd_slice_of(media_state.block.overlay_title_buf,
				                               sizeof media_state.block.overlay_title_buf),
				                   r->value);
				continue;
			}
			df_media_prop_record* rec = (df_media_prop_record*)df_array_push(&media_state.props);
			if (rec == NULL)
			{
				break;
			}
			memset(rec, 0, sizeof *rec);
			rec->key = (uint64_t)media_state.props.count;
			rec->label = r->label;
			rec->value = r->value;
			if (pres.kind == DF_MEDIA_PRES_COMPARISON)
			{
				char paired[DF_LINE_CAP];
				const dd_string a = r->value.len != 0 ? r->value : df_cs("-");
				const dd_string b = r->other_value.len != 0 ? r->other_value : df_cs("-");
				snprintf(paired, sizeof paired, "%.*s  |  %.*s", (int)a.len, a.p, (int)b.len, b.p);
				rec->value = df_intern(df_cs(paired));
			}
			rec->icon = (uint32_t)r->icon;
			rec->command = (uint32_t)r->command;
			rec->group = overlay ? r->group : 0;
			rec->important = r->important ? 1u : 0u;
			rec->has_link = r->has_link ? 1u : 0u;
			rec->link = r->link;
		}
	}
	df_array_free(&rows);
	ui_update(&media_state.block.view, ID_OVERLAY_TITLE);
	media_state.props_generation += 1;

	ui_binding b;
	memset(&b, 0, sizeof b);
	b.fields = media_prop_fields;
	b.field_count = (uint32_t)(sizeof media_prop_fields / sizeof media_prop_fields[0]);
	b.records = media_state.props.p;
	b.count = (uint32_t)media_state.props.count;
	b.stride = (uint32_t)sizeof(df_media_prop_record);
	b.generation = media_state.props_generation;
	b.tags[0] = df_array_tag(&media_state.props);
	if (props_target != 0)
	{
		const dd_status status = ui_bind(&media_state.block.view, props_target, b);
		if (status != DD_OK)
		{
			df_log(df_cs("fullscreen properties binding"), dd_status_name(status));
		}
	}
	const bool inspect = pres.kind == DF_MEDIA_PRES_ARCHIVE || pres.kind == DF_MEDIA_PRES_DOCUMENT;
	const df_item* file = inspect ? df_listing_find(&s->listing, d->item1_key) : NULL;
	df_preview_sync(&media_state.block.preview, &media_state.block.view, file != NULL ? d : NULL,
	                file != NULL ? file->name : df_cs(""), pres.kind == DF_MEDIA_PRES_ARCHIVE);
	const bool full_monitor = (audio && !media_state.audio_details) || pres.kind == DF_MEDIA_PRES_C64_DISK ||
	                          pres.kind == DF_MEDIA_PRES_C64_CARTRIDGE;
	media_state.block.root_switch.shown = inspect ? 2u : is_stack && !full_monitor ? 1u : 0u;
	ui_update(&media_state.block.view, ID_MEDIA_ROOT_SWITCH);
	if (is_stack || d == NULL || pres.kind == DF_MEDIA_PRES_VIDEO || pres.kind == DF_MEDIA_PRES_C64_RUNNING)
	{
		df_zoom_nav_clear(&media_state.zoom_nav, &media_state.block.pic_viewer);
	}

	char title_buf[128];
	char desc_buf[DF_MESSAGE_CAP];
	const dd_string desc = df_view_state_create_selection_description(s, dd_slice_of(title_buf, sizeof title_buf),
	                                                                  dd_slice_of(desc_buf, sizeof desc_buf));
	media_state.overlay_has_description = overlay && desc.len > 0;
	if (media_state.overlay_has_description)
	{
		(void)df_text_copy(dd_slice_of(media_state.block.pic_overlay_desc_buf,
		                               sizeof media_state.block.pic_overlay_desc_buf),
		                   desc);
		ui_update(&media_state.block.view, ID_OVERLAY_DESC);
	}
	sync_overlay_strip(s);
	if (entered_overlay || (overlay && was_audio != audio))
	{
		reveal_overlay();
	}
	else
	{
		sync_overlay_visibility();
	}

	if (is_stack)
	{
		fit_stack_monitor();
		ui_show(&media_state.block.view, ID_STACK_MONITOR,
		        !audio && pres.kind != DF_MEDIA_PRES_ARCHIVE && pres.kind != DF_MEDIA_PRES_COMPARISON);
		media_state.block.audio_monitor.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_KEYS |
		                                        UI_CANVAS_SNAPSHOT;
		if (full_monitor)
		{
			media_state.block.pic_switch.shown = 3u;
			ui_update(&media_state.block.view, ID_PIC_SWITCH);
			ui_show(&media_state.block.view, ID_PIC_OVERLAY_ROW, false);
			ui_update(&media_state.block.view, ID_AUDIO_MONITOR);
		}
		media_state.block.stack_monitor.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL |
		                                        UI_CANVAS_SNAPSHOT;
		media_state.block.stack_monitor.updates += 1;
		ui_update(&media_state.block.view, ID_STACK_MONITOR);

		if (desc.len > 0)
		{
			df_text_copy(dd_slice_of(media_state.block.stack_desc_buf, sizeof media_state.block.stack_desc_buf), desc);
			ui_show(&media_state.block.view, ID_STACK_DESC, true);
			ui_update(&media_state.block.view, ID_STACK_DESC);
		}
		else
		{
			ui_show(&media_state.block.view, ID_STACK_DESC, false);
		}
		return;
	}

	/* Picture mode */
	if (d != NULL)
	{
		if (pres.kind == DF_MEDIA_PRES_VIDEO)
		{
			media_state.block.pic_switch.shown = 1u;
			sync_video_frame(&media_state.block.view, ID_PIC_VIDEO, &media_state.block.pic_video, d);
		}
		else if (pres.kind == DF_MEDIA_PRES_C64_RUNNING)
		{
			media_state.block.pic_switch.shown = 2u;
			media_state.block.pic_c64.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS | UI_CANVAS_TEXT |
			                                  UI_CANVAS_STEP | UI_CANVAS_SNAPSHOT;
			(void)df_c64_picture_sync(&media_state.c64_picture, &media_state.block.view, ID_PIC_C64_FRAME, d);
			media_state.block.pic_c64.updates += 1;
			ui_update(&media_state.block.view, ID_PIC_C64);
		}
		else
		{
			media_state.block.pic_switch.shown = 0u;
			sync_picture(s, d);
		}
		ui_update(&media_state.block.view, ID_PIC_SWITCH);
	}

	ui_show(&media_state.block.view, ID_PIC_OVERLAY_ROW, !hide_overlay && !overlay);

	if (!hide_overlay && !overlay)
	{
		if (desc.len > 0)
		{
			df_text_copy(dd_slice_of(media_state.block.pic_overlay_desc_buf,
			                         sizeof media_state.block.pic_overlay_desc_buf),
			             desc);
			ui_show(&media_state.block.view, ID_PIC_OVERLAY_DESC, true);
			ui_update(&media_state.block.view, ID_PIC_OVERLAY_DESC);
		}
		else
		{
			ui_show(&media_state.block.view, ID_PIC_OVERLAY_DESC, false);
		}
	}
}

static void sync_presentation_view(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	if (pres_state.extent.width <= 0 || pres_state.extent.height <= 0)
	{
		pres_state.extent = presentation_screen_extent();
	}
	df_display_state* d = s->display;
	const df_media_presentation pres = df_classify_media_presentation(s, d, true);
	pres_state.active_kind = (uint32_t)pres.kind;

	if (d != NULL)
	{
		if (pres.kind == DF_MEDIA_PRES_VIDEO)
		{
			pres_state.block.pres_switch.shown = 1u;
			sync_video_frame(&pres_state.block.view, ID_PRES_VIDEO, &pres_state.block.pres_video, d);
		}
		else if (pres.picture && pres.kind != DF_MEDIA_PRES_C64_RUNNING)
		{
			pres_state.block.pres_switch.shown = 0u;
			sync_presentation_picture(s, d);
		}
		else
		{
			pres_state.block.pres_switch.shown = 2u;
			pres_state.block.pres_monitor.updates += 1;
			ui_update(&pres_state.block.view, ID_PRES_MONITOR);
		}
		ui_update(&pres_state.block.view, ID_PRES_SWITCH);
	}
	else
	{
		pres_state.block.pres_switch.shown = 2u;
		pres_state.block.pres_monitor.updates += 1;
		ui_update(&pres_state.block.view, ID_PRES_MONITOR);
		ui_update(&pres_state.block.view, ID_PRES_SWITCH);
	}
	if (pres_state.block.pres_switch.shown != 0u)
	{
		df_zoom_nav_clear(&pres_state.zoom_nav, &pres_state.block.pres_viewer);
	}

	const dd_string cap = df_view_state_other_screen_caption(s, dd_slice_of(pres_state.block.pres_caption_buf,
	                                                                        sizeof pres_state.block.pres_caption_buf));
	const bool show_cap = cap.len > 0 && df_view_state_other_screen_caption_shown(s);
	ui_show(&pres_state.block.view, ID_PRES_CAPTION, show_cap);
	if (show_cap)
	{
		ui_update(&pres_state.block.view, ID_PRES_CAPTION);
	}
}

/* ---- Monitor canvases ---------------------------------------------------------------------------------------- */

void df_media_monitor_clear(df_media_monitor_state* m)
{
	if (m->kind == DF_MEDIA_PRES_TRACKER)
	{
		df_tracker_monitor_destroy(&m->control.tracker);
	}
	else if (m->kind == DF_MEDIA_PRES_C64_DISK)
	{
		df_c64_disk_free(&m->control.disk);
	}
	m->kind = DF_MEDIA_PRES_NONE;
	m->display = NULL;
	m->source = NULL;
	m->key = 0;
	m->source_size = 0;
	m->c64_generation = 0;
	m->textures = NULL;
	m->laid_out = false;
	m->audio_pressed = false;
}

/* A new item or newly loaded model data must not inherit the last layout or an in-progress press. */
static void sync_monitor(df_media_monitor_state* m, df_media_presentation_kind kind, df_view_state* s, bool interactive)
{
	df_display_state* d = s->display;
	const uint64_t key = d != NULL ? d->item1_key : 0;
	const void* source = NULL;
	size_t source_size = 0;
	uint64_t c64_generation = 0;
	draw_textures* textures = NULL;
	if (d != NULL)
	{
		if (kind == DF_MEDIA_PRES_SID)
		{
			source = d->sid;
		}
		else if (kind == DF_MEDIA_PRES_TRACKER)
		{
			source = d->tracker;
		}
		else if (kind == DF_MEDIA_PRES_C64_RUNNING)
		{
			c64_generation = d->c64_generation;
		}
		else if (kind == DF_MEDIA_PRES_C64_CARTRIDGE || kind == DF_MEDIA_PRES_C64_DISK)
		{
			source = d->selected_item_data.p;
			source_size = d->selected_item_data.count;
			c64_generation = d->c64_request;
			textures = kind == DF_MEDIA_PRES_C64_DISK ? s->textures : NULL;
		}
	}
	if (m->kind == kind && m->display == d && m->key == key && m->source == source && m->source_size == source_size &&
	    m->textures == textures && m->c64_generation == c64_generation)
	{
		return;
	}
	df_media_monitor_clear(m);
	m->kind = kind;
	m->display = d;
	m->key = key;
	m->source = source;
	m->source_size = source_size;
	m->c64_generation = c64_generation;
	m->textures = textures;
	switch (kind)
	{
	case DF_MEDIA_PRES_SID: df_sid_monitor_init(&m->control.sid, d, interactive, false); break;
	case DF_MEDIA_PRES_TRACKER: df_tracker_monitor_init(&m->control.tracker, d, interactive); break;
	case DF_MEDIA_PRES_AUDIO: df_music_visualizer_init(&m->control.audio, d, m == &media_state.monitor, false); break;
	case DF_MEDIA_PRES_C64_RUNNING: df_c64_screen_init(&m->control.screen, d, false); break;
	case DF_MEDIA_PRES_C64_CARTRIDGE: df_c64_cartridge_init(&m->control.cartridge, d); break;
	case DF_MEDIA_PRES_C64_DISK: df_c64_disk_init(&m->control.disk, d, textures); break;
	case DF_MEDIA_PRES_NONE:
	case DF_MEDIA_PRES_PHOTO:
	case DF_MEDIA_PRES_VIDEO:
	case DF_MEDIA_PRES_COMPARISON:
	case DF_MEDIA_PRES_COLLAGE:
	case DF_MEDIA_PRES_ARCHIVE:
	case DF_MEDIA_PRES_DOCUMENT:
	default: break;
	}
}

bool df_media_monitor_advanced(df_media_monitor_state* m, const df_display_state* display)
{
	if (!m->laid_out || m->display != display)
	{
		return true;
	}
	if (m->kind == DF_MEDIA_PRES_AUDIO)
	{
		return df_music_visualizer_step(&m->control.audio, df_av_now());
	}
	return fabs(df_display_state_playback_position(display, df_av_now()) - m->drawn_position) > 0.001;
}

static bool monitor_needs_space(const df_media_monitor_state* m)
{
	return (m->kind == DF_MEDIA_PRES_SID && !m->control.sid.drawn.fits) ||
	       (m->kind == DF_MEDIA_PRES_TRACKER && m->control.tracker.too_small);
}

void df_media_monitor_paint(df_media_monitor_state* m, df_media_presentation_kind kind, df_view_state* s, ui_view* view,
                            const ui_paint_event* p, bool interactive)
{
	sync_monitor(m, kind, s, interactive);
	m->drawn_position = df_display_state_playback_position(m->display, p->now);
	switch (kind)
	{
	case DF_MEDIA_PRES_SID: df_sid_monitor_paint(&m->control.sid, view, p); break;
	case DF_MEDIA_PRES_TRACKER: df_tracker_monitor_paint(&m->control.tracker, view, p); break;
	case DF_MEDIA_PRES_AUDIO: df_music_visualizer_paint(&m->control.audio, p); break;
	case DF_MEDIA_PRES_C64_RUNNING: df_c64_screen_paint_controls(&m->control.screen, p); break;
	case DF_MEDIA_PRES_C64_CARTRIDGE: df_c64_cartridge_paint(&m->control.cartridge, p); break;
	case DF_MEDIA_PRES_C64_DISK: df_c64_disk_paint(&m->control.disk, p); break;
	case DF_MEDIA_PRES_NONE:
	case DF_MEDIA_PRES_PHOTO:
	case DF_MEDIA_PRES_VIDEO:
	case DF_MEDIA_PRES_COMPARISON:
	case DF_MEDIA_PRES_COLLAGE:
	case DF_MEDIA_PRES_ARCHIVE:
	case DF_MEDIA_PRES_DOCUMENT:
	default: return;
	}
	if (interactive && monitor_needs_space(m))
	{
		df_monitor_colors colors;
		df_monitor_colors_resolve(df_ui_app()->theme, &colors);
		if (view == &media_state.block.view)
		{
			df_monitor_draw_icon(p, df_monitor_font_icon(p->text, p->scale), DF_ICON_FULLSCREEN_EXIT, p->pixels,
			                     colors.accent_light);
		}
		else
		{
			df_monitor_draw_text(p, df_monitor_font_dialog(p->text, p->scale), DRAW_TEXT_SINGLE_LINE_CENTRE,
			                     df_tt(DF_T_COMMAND_FULLSCREEN), p->pixels, colors.accent_light,
			                     (draw_highlight_view){0});
		}
	}
	m->laid_out = true;
}

uint32_t df_media_monitor_pointer(df_media_monitor_state* m, df_media_presentation_kind kind, df_view_state* s,
                                  ui_view* view, ui_canvas_state* canvas, uint32_t id, const ui_input* input)
{
	sync_monitor(m, kind, s, true);
	if (!m->laid_out)
	{
		canvas->cursor = UI_CURSOR_ARROW;
		return UI_DEFAULT;
	}
	ui_input in = *input;
	if (monitor_needs_space(m))
	{
		canvas->cursor = UI_CURSOR_LINK;
		if (in.kind == UI_IN_POINTER_UP && in.button == UI_POINTER_LEFT && m->audio_pressed && in.at.x >= 0 &&
		    in.at.y >= 0 && in.at.x < canvas->control.bounds.width && in.at.y < canvas->control.bounds.height)
		{
			m->audio_pressed = false;
			df_frame_invoke(DF_CMD_VIEW_FULLSCREEN);
			return UI_DONE;
		}
		if (in.kind != UI_IN_POINTER_MOVE)
		{
			m->audio_pressed = in.kind == UI_IN_POINTER_DOWN && in.button == UI_POINTER_LEFT;
		}
		return UI_DONE;
	}
	if (in.kind == UI_IN_CAPTURE_LOST)
	{
		in.kind = UI_IN_POINTER_LEAVE;
	}
	uint32_t result;
	uint32_t cursor = UI_CURSOR_ARROW;
	switch (kind)
	{
	case DF_MEDIA_PRES_SID:
		result = df_sid_monitor_pointer(&m->control.sid, view, &in);
		cursor = m->control.sid.canvas.cursor;
		break;
	case DF_MEDIA_PRES_TRACKER:
		result = df_tracker_monitor_pointer(&m->control.tracker, view, &in);
		cursor = m->control.tracker.canvas.cursor;
		break;
	case DF_MEDIA_PRES_AUDIO:
		if (in.kind == UI_IN_POINTER_LEAVE)
		{
			m->audio_pressed = false;
			return UI_DEFAULT;
		}
		if (in.kind == UI_IN_POINTER_UP && in.button == UI_POINTER_LEFT)
		{
			const bool pressed = m->audio_pressed;
			m->audio_pressed = false;
			if (!pressed || in.at.x < 0 || in.at.y < 0 || in.at.x >= canvas->control.bounds.width ||
			    in.at.y >= canvas->control.bounds.height)
			{
				return UI_DEFAULT;
			}
		}
		else if (in.kind == UI_IN_POINTER_DOWN && in.button == UI_POINTER_LEFT)
		{
			m->audio_pressed = true;
		}
		return df_music_visualizer_pointer(&m->control.audio, view, &in);
	case DF_MEDIA_PRES_C64_RUNNING:
		result = df_c64_screen_pointer(&m->control.screen, view, &in);
		cursor = m->control.screen.controls.cursor;
		break;
	case DF_MEDIA_PRES_C64_CARTRIDGE:
		result = df_c64_cartridge_pointer(&m->control.cartridge, view, &in);
		cursor = m->control.cartridge.canvas.cursor;
		break;
	case DF_MEDIA_PRES_C64_DISK:
		result = df_c64_disk_pointer(&m->control.disk, view, &in);
		cursor = m->control.disk.canvas.cursor;
		break;
	case DF_MEDIA_PRES_NONE:
	case DF_MEDIA_PRES_PHOTO:
	case DF_MEDIA_PRES_VIDEO:
	case DF_MEDIA_PRES_COMPARISON:
	case DF_MEDIA_PRES_COLLAGE:
	case DF_MEDIA_PRES_ARCHIVE:
	case DF_MEDIA_PRES_DOCUMENT:
	default: return UI_DEFAULT;
	}
	canvas->cursor = cursor;
	if (result == UI_DONE)
	{
		ui_changed(view, id, 0);
	}
	return result;
}

/* Paints what stands above the panel in the stack, or fills the other screen when it is not a picture. */
static void paint_monitor_canvas(df_media_monitor_state* m, uint32_t kind, ui_view* view, const ui_paint_event* p,
                                 df_view_state* s, bool interactive)
{
	if (kind == DF_MEDIA_PRES_NONE)
	{
		static df_app_logo logo;
		df_app_logo_init(&logo, false, false, 4.0);
		df_app_logo_set_text(&logo, df_string_empty());
		const int32_t w = p->pixels.right - p->pixels.left;
		const int32_t h = p->pixels.bottom - p->pixels.top;
		const ld_sizef sz = df_app_logo_measure(p->text, p->scale, &logo, (float)w);
		const int32_t iw = (int32_t)sz.width;
		const int32_t ih = (int32_t)sz.height;
		const int32_t lx = p->pixels.left + (w - iw) / 2;
		const int32_t ly = p->pixels.top + (h - ih) / 2;
		ui_paint_event centered = *p;
		centered.pixels = (ld_rect){lx, ly, lx + iw, ly + ih};
		const ld_rectf bounds = {(float)lx, (float)ly, sz.width, sz.height};
		ui_theme theme;
		ui_theme_defaults(true, &theme);
		df_app_logo_paint(&logo, &centered, bounds, ui_color_draw(theme.text), 1.0f);
		df_app_logo_free_graphics_resources(&logo);
	}
	else if (kind == DF_MEDIA_PRES_COLLAGE)
	{
		df_view_items_paint_collage(p, s);
	}
	else
	{
		df_media_monitor_paint(m, (df_media_presentation_kind)kind, s, view, p, interactive);
	}
}

/* docs/zoom.md#input: fullscreen is one surface, so the wheel that nothing under the pointer took - the scrubber,
   the picture while it is inspected or turned with Control, a monitor - steps through the items over the picture and
   over the stack alike. A panel with more to read than room stops at its end rather than stepping on. */
static bool media_wheel(df_view_state* s, const ui_input* in)
{
	const df_media_view_block* b = &media_state.block;
	if (in->kind != UI_IN_WHEEL || b->preview.display != NULL || media_state.active_kind == DF_MEDIA_PRES_C64_DISK ||
	    df_view_scrolls_at(&b->overlay_props.control, &b->overlay_props.items.scroll, in->at) ||
	    df_view_scrolls_at(&b->overlay_strip.control, &b->overlay_strip.items.scroll, in->at) ||
	    df_view_scrolls_at(&b->pic_overlay_props.control, &b->pic_overlay_props.items.scroll, in->at) ||
	    df_view_scrolls_at(&b->stack_props.control, &b->stack_props.items.scroll, in->at))
	{
		return false;
	}
	return df_view_wheel_navigate(s, &media_state.wheel, in);
}

/* ---- Media view callback & ops ------------------------------------------------------------------------------- */

static uint32_t media_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)view;
	(void)reply;
	df_view_state* s = get_media_model();

	switch (e->type)
	{
	case UI_EV_OPENED:
	case UI_EV_THEME:
	{
		const ui_app_def* tables = ui_window_tables(view->window);
		ui_theme theme;
		if (tables != NULL && tables->theme != NULL)
		{
			ui_theme_resolve(tables->theme, &theme);
		}
		else
		{
			ui_theme_defaults(pf_is_running() && pf_system_appearance().dark, &theme);
		}
		media_state.overlay_panel = theme.panel;
		if (e->type == UI_EV_THEME)
		{
			return UI_DONE;
		}
		fullscreen_overlay_timer(DF_MEDIA_TIMER_TICK, 50);
		if (media_state.overlay_active)
		{
			reveal_overlay();
		}
		return UI_DONE;
	}

	case UI_EV_CLOSED:
		df_preview_clear(&media_state.block.preview, view);
		media_state.scrub_target_set = false;
		media_state.overlay_active = false;
		media_state.overlay_visible = false;
		unbind_overlay_strip(media_state.overlay_model);
		df_c64_picture_clear(&media_state.c64_picture, view, ID_PIC_C64_FRAME);
		df_media_monitor_clear(&media_state.monitor);
		return UI_DONE;

	case UI_EV_TIMER:
		if (e->id == DF_MEDIA_TIMER_REST)
		{
			rest_overlay();
			return UI_DONE;
		}
		if (e->id == DF_MEDIA_TIMER_RAIL)
		{
			fullscreen_overlay_timer(DF_MEDIA_TIMER_RAIL, 0);
			if (!media_state.overlay_visible)
			{
				cancel_overlay_item_capture();
				set_overlay_leaf(ID_OVERLAY_SPLIT, false);
			}
			return UI_DONE;
		}
		if (e->id == DF_MEDIA_TIMER_TICK && s != NULL && s->display != NULL)
		{
			if (df_display_state_is_playing(s->display))
			{
				df_view_media_update_playback(s);
				if (df_display_state_is_playing_media(s->display) && media_state.block.root_switch.shown == 0u &&
				    media_state.block.pic_switch.shown == 3u &&
				    df_media_monitor_advanced(&media_state.monitor, s->display))
				{
					ui_changed(view, ID_AUDIO_MONITOR, 0);
				}
			}
			if (media_state.block.root_switch.shown == 0u && media_state.block.pic_switch.shown == 0u)
			{
				df_zoom_nav_tick(&media_state.zoom_nav, &media_state.block.view, ID_PIC_VIEWER,
				                 &media_state.block.pic_viewer, s);
			}
			follow_picture_port(s);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_PRESS:
		if (df_preview_press(&media_state.block.preview, view, e->id)) return UI_DONE;
		if ((e->id == ID_AUDIO_DETAILS || e->id == ID_AUDIO_COMPACT_DETAILS || e->id == ID_OVERLAY_DETAILS) &&
		    audio_monitor_active())
		{
			media_state.audio_details = !media_state.audio_details;
			sync_media_view(s);
			return UI_DONE;
		}
		if ((e->id == ID_PIC_PLAY_PAUSE && !overlay_transport()) ||
		    (e->id == ID_OVERLAY_PLAY_PAUSE && overlay_transport() && media_state.overlay_visible))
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
		return UI_DEFAULT;

	case UI_EV_RANGE:
		if (e->id == ID_OVERLAY_STRIP)
		{
			if (overlay_strip_is_current(s))
			{
				plan_overlay_thumbnails(s, e->in.range.first, e->in.range.count);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_SELECT:
	case UI_EV_OPEN:
		if (e->type == UI_EV_OPEN && df_preview_open(&media_state.block.preview, s, e->id, e->item)) return UI_DONE;
		if (e->id == ID_OVERLAY_STRIP)
		{
			if (overlay_strip_is_current(s) && e->item != 0 && e->item != media_state.overlay_focus &&
			    df_listing_find(&s->listing, e->item) != NULL)
			{
				df_view_state_select_item(s, e->item, false, false, false);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_Q_PICTURE:
		if (e->id == ID_OVERLAY_STRIP && media_state.overlay_strip_bound && media_state.overlay_model == s)
		{
			return df_view_items_reply_thumbnail(s, e->item, reply, false);
		}
		return UI_DEFAULT;

	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		if (e->id == ID_PIC_SCRUBBER || e->id == ID_OVERLAY_SCRUBBER)
		{
			if (media_state.scrubber_id != e->id || !fullscreen_scrub_target_is_current(s) ||
			    (e->id == ID_OVERLAY_SCRUBBER && !media_state.overlay_visible))
			{
				return UI_DONE;
			}
			if (s->display->is_compare_video)
			{
				df_display_state_load_compare_preview(s->display, s, (int32_t)llround(e->in.number), 1000);
				sync_fullscreen_transport(s, true, true);
				return UI_DONE;
			}
			const double dur = df_display_playback_duration(s->display);
			if (dur > 0.0 && df_display_state_can_seek_steps(s->display))
			{
				df_av_player_seek(s->player, s->display->session,
				                  df_display_state_media_start(s->display) + (e->in.number / 1000.0) * dur,
				                  e->type == UI_EV_CHANGE);
				df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_POINTER:
		if (media_state.overlay_active && !audio_monitor_active() && e->in.input.kind == UI_IN_POINTER_MOVE &&
		    (e->id == 0 || view->capture == e->id))
		{
			if (!media_state.overlay_visible)
			{
				reveal_overlay();
				if (s != NULL && s->display != NULL)
				{
					sync_fullscreen_transport(s, false, true);
				}
			}
			else
			{
				fullscreen_overlay_timer(DF_MEDIA_TIMER_REST, DF_MEDIA_OVERLAY_REST_MS);
			}
		}
		if (e->id == ID_STACK_MONITOR || e->id == ID_PIC_C64 || e->id == ID_AUDIO_MONITOR)
		{
			ui_canvas_state* canvas = e->id == ID_AUDIO_MONITOR   ? &media_state.block.audio_monitor
			                          : e->id == ID_STACK_MONITOR ? &media_state.block.stack_monitor
			                                                      : &media_state.block.pic_c64;
			const uint32_t result = df_media_monitor_pointer(&media_state.monitor,
			                                                 (df_media_presentation_kind)media_state.active_kind, s,
			                                                 view, canvas, e->id, &e->in.input);
			if (e->id == ID_PIC_C64 && (s == NULL || s->display == NULL || s->display->c64 == NULL))
			{
				df_c64_picture_clear(&media_state.c64_picture, view, ID_PIC_C64_FRAME);
			}
			return result;
		}
		if (e->id == 0)
		{
			return media_wheel(s, &e->in.input) ? UI_DONE : UI_DEFAULT;
		}
		if (e->id == ID_PIC_VIEWER && df_zoom_nav_pointer(&media_state.zoom_nav, view, ID_PIC_VIEWER,
		                                                  &media_state.block.pic_viewer, s, &e->in.input))
		{
			return UI_DONE;
		}
		if (e->id == ID_PIC_SCRUBBER || e->id == ID_OVERLAY_SCRUBBER)
		{
			df_media_timeline_pointer(s, view, e);
		}
		return UI_DEFAULT;

	case UI_Q_TOOLTIP:
		if (e->id == ID_PIC_OPTIONS || e->id == ID_OVERLAY_OPTIONS) return df_media_options_tooltip(s, reply);
		if (e->id == ID_AUDIO_MONITOR && media_state.monitor.kind == DF_MEDIA_PRES_TRACKER)
		{
			return df_tracker_monitor_tooltip(&media_state.monitor.control.tracker, view->scale, e->in.point, reply);
		}
		if (e->id == ID_OVERLAY_SCRUBBER)
		{
			return df_media_timeline_tooltip(s, &media_state.block.overlay_scrubber, reply);
		}
		return e->id == ID_PIC_SCRUBBER ? df_media_timeline_tooltip(s, &media_state.block.pic_scrubber, reply)
		                                : UI_DEFAULT;

	case UI_EV_CONTEXT:
	{
		const df_view_menu* menu = df_media_view_menu();
		if (menu != NULL)
		{
			df_command_list cmds = {menu->list, menu->list_count};
			df_frame_track_menu(&media_state.block.view, e->in.point, cmds);
			return UI_DONE;
		}
		return UI_DEFAULT;
	}

	case UI_EV_PAINT:
		if (e->id == ID_OVERLAY_LEFT_BG || e->id == ID_OVERLAY_CENTRE_BG)
		{
			const ui_paint_event* p = &e->in.paint;
			draw_list_fill_rounded_rect(p->rec, p->pixels, (int32_t)lroundf(6.0f * p->scale),
			                            draw_color_with_alpha(ui_color_draw(media_state.overlay_panel), 0.80f));
			return UI_DONE;
		}
		if (e->id == ID_PIC_VIEWER)
		{
			df_zoom_nav_paint(&media_state.zoom_nav, &e->in.paint, &media_state.block.pic_viewer, s);
			return UI_DONE;
		}
		if (e->id == ID_PIC_VIDEO)
		{
			const ui_paint_event* p = &e->in.paint;
			df_display_state_draw_subtitles(s->display, p->rec, pf_textures(), p->pixels, p->now, p->scale);
			return UI_DONE;
		}
		if (e->id == ID_PIC_C64 || e->id == ID_STACK_MONITOR || e->id == ID_AUDIO_MONITOR)
		{
			ui_paint_event paint = e->in.paint;
			if (e->id == ID_AUDIO_MONITOR && media_state.overlay_active &&
			    (media_state.active_kind == DF_MEDIA_PRES_SID || media_state.active_kind == DF_MEDIA_PRES_TRACKER))
			{
				const df_media_view_block* b = &media_state.block;
				const ui_control* panels[] = {&b->overlay_left_bg.control, &b->overlay_centre_bg.control,
				                              &b->overlay_strip.control};
				for (size_t i = 0; i < sizeof panels / sizeof panels[0]; ++i)
				{
					if ((panels[i]->live & UI_SHOWN) != 0 && panels[i]->bounds.height > 0)
					{
						const float room = panels[i]->bounds.y - b->audio_monitor.control.bounds.y;
						const int32_t bottom = paint.pixels.top + df_round_i32((double)room * (double)paint.scale);
						paint.pixels.bottom = df_min_i32(paint.pixels.bottom, df_max_i32(paint.pixels.top, bottom));
					}
				}
			}
			paint_monitor_canvas(&media_state.monitor, media_state.active_kind, view, &paint, s, true);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_STEP:
		if (e->id == ID_PIC_C64)
		{
			df_view_media_c64_frame_changed(s);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_Q_SNAPSHOT:
		if (e->id == ID_AUDIO_MONITOR && media_state.monitor.kind == DF_MEDIA_PRES_TRACKER)
		{
			return df_tracker_monitor_snapshot(&media_state.monitor.control.tracker, reply);
		}
		if (e->id == ID_AUDIO_MONITOR && media_state.active_kind == DF_MEDIA_PRES_AUDIO)
		{
			df_music_visualizer_state spectrum;
			df_music_visualizer_init(&spectrum, s->display, true, false);
			spectrum.canvas.control.bounds = media_state.block.audio_monitor.control.bounds;
			return df_music_visualizer_snapshot(&spectrum, reply);
		}
		return UI_DEFAULT;

	case UI_EV_KEY:
		if (e->id == ID_AUDIO_MONITOR && media_state.monitor.kind == DF_MEDIA_PRES_TRACKER &&
		    df_tracker_monitor_key(&media_state.monitor.control.tracker, view, &e->in.input) == UI_DONE)
		{
			ui_update(view, e->id);
			return UI_DONE;
		}
		if (e->id == ID_PIC_C64 && media_state.active_kind == DF_MEDIA_PRES_C64_RUNNING)
		{
			if (df_view_state_c64_key_down(s, e->in.input.key, e->in.input.mods))
			{
				return UI_DONE;
			}
		}
		return df_frame_common_event(view, e, reply);

	case UI_EV_VIEW:
		if (e->id == ID_PIC_VIEWER && s != NULL && s->display != NULL)
		{
			df_display_state* d = s->display;
			if (ui_viewer_inspecting(view, ID_PIC_VIEWER))
			{
				/* A press over the fitted photo inspects it, decoded whole, with the overlay and the transport out of
				   its way until it ends. The model's zoom stays as it was until then. */
				if (!df_display_is_zoom_mode(d))
				{
					d->temporary_zoom = true;
					sync_media_view(s);
					df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_COMMAND_STATE);
				}
				else
				{
					sync_picture(s, d);
				}
				return UI_DONE;
			}
			df_view_take_viewer(s, &media_state.block.pic_viewer);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_RESIZED:
	case UI_EV_SCALE:
		df_preview_resize(&media_state.block.preview, view);
		if (media_state.overlay_active)
		{
			sync_overlay_visibility();
		}
		if (audio_monitor_active() && s != NULL)
		{
			sync_fullscreen_transport(s, false, true);
		}
		if (s != NULL && s->display != NULL && media_state.block.root_switch.shown == 0u &&
		    media_state.block.pic_switch.shown == 0u)
		{
			sync_picture(s, s->display);
		}
		return df_frame_common_event(view, e, reply);

	case UI_EV_LINK:
		if (e->id == media_state.props_target && s != NULL && e->item > 0 &&
		    (size_t)(e->item - 1u) < media_state.props.count)
		{
			const df_media_prop_record* rec = (const df_media_prop_record*)df_array_at(&media_state.props,
			                                                                           (size_t)(e->item - 1u));
			if (rec != NULL && rec->has_link && !df_search_is_empty(&rec->link))
			{
				df_view_state_open(s, &rec->link, (dd_view_string){NULL, 0});
				return UI_DONE;
			}
		}
		return UI_DEFAULT;

	default: return df_frame_common_event(view, e, reply);
	}
}

static ui_view* media_view_ptr(void)
{
	return &media_state.block.view;
}

static void media_activate(df_view_state* s, ld_size extent)
{
	(void)extent;
	media_state.model = s;
	media_state.wheel = 0.0f;
	media_state.audio_details = false;
	media_state.block.preview.expand.control.flags |= UI_CANCEL;
	sync_media_view(s);
	(void)ui_focus(&media_state.block.view,
	               media_state.active_kind == DF_MEDIA_PRES_C64_RUNNING ? ID_PIC_C64 : ID_MEDIA_ROOT_SWITCH);
}

static void media_refresh(df_view_state* s)
{
	df_view_state_open(s, &s->search, (dd_view_string){NULL, 0});
}

static void media_deactivate(df_view_state* s)
{
	cancel_fullscreen_scrub();
	unbind_overlay_strip(s);
	media_state.overlay_active = false;
	media_state.overlay_visible = false;
	df_c64_picture_clear(&media_state.c64_picture, &media_state.block.view, ID_PIC_C64_FRAME);
}

static void media_items_changed(df_view_state* s, bool path_changed)
{
	(void)path_changed;
	if (media_state.overlay_active && s->display != NULL)
	{
		sync_overlay_strip(s);
		sync_overlay_visibility();
	}
}

static void media_update_media_elements(df_view_state* s)
{
	media_state.model = s;
	sync_media_view(s);
}

static void media_display_changed(df_view_state* s)
{
	media_state.model = s;
	sync_media_view(s);
}

static const df_view_menu* media_context_menu(df_view_state* s, ld_pointf at)
{
	(void)s;
	(void)at;
	return df_media_view_menu();
}

const df_view_ops df_view_media_ops = {
	.type = DF_VIEW_TYPE_MEDIA,
	.view = media_view_ptr,
	.fn = media_view_fn,
	.activate = media_activate,
	.deactivate = media_deactivate,
	.refresh = media_refresh,
	.items_changed = media_items_changed,
	.update_media_elements = media_update_media_elements,
	.display_changed = media_display_changed,
	.context_menu = media_context_menu,
};

/* ---- Presentation view callback & ops ------------------------------------------------------------------------ */

static uint32_t presentation_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)view;
	(void)reply;
	df_view_state* s = pres_state.model != NULL ? pres_state.model : df_view_state_instance();

	switch (e->type)
	{
	case UI_EV_OPENED: (void)ui_view_timer(&pres_state.block.view, DF_PRES_TIMER_TICK, 100); return UI_DONE;

	case UI_EV_CLOSED: df_media_monitor_clear(&pres_state.monitor); return UI_DONE;

	case UI_EV_RESIZED:
	case UI_EV_SCALE:
		if (e->type == UI_EV_RESIZED)
		{
			pres_state.extent = (ld_size){df_round_i32((double)e->in.size.width),
			                              df_round_i32((double)e->in.size.height)};
		}
		if (s != NULL && s->display != NULL && pres_state.block.pres_switch.shown == 0u)
		{
			sync_presentation_picture(s, s->display);
		}
		return e->type == UI_EV_RESIZED ? UI_DONE : UI_DEFAULT;

	case UI_EV_TIMER:
		if (e->id == DF_PRES_TIMER_TICK)
		{
			df_view_presentation_tick(s, (double)df_now_ms() / 1000.0);
			if (s != NULL && pres_state.block.pres_switch.shown == 0u)
			{
				df_zoom_nav_tick(&pres_state.zoom_nav, &pres_state.block.view, ID_PRES_VIEWER,
				                 &pres_state.block.pres_viewer, s);
			}
			follow_presentation_port(s);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_POINTER:
	{
		/* The navigator's own pointer; its moving off it is no leaving the screen. */
		const bool held = e->id == ID_PRES_VIEWER && s != NULL &&
		                  df_zoom_nav_pointer(&pres_state.zoom_nav, view, ID_PRES_VIEWER, &pres_state.block.pres_viewer,
		                                      s, &e->in.input);
		if (e->in.input.kind == UI_IN_POINTER_MOVE)
		{
			pres_state.pointer_moved_at = e->in.input.time > 0.0 ? e->in.input.time : (double)df_now_ms() / 1000.0;
			if (!pres_state.close_shown)
			{
				pres_state.close_shown = true;
				ui_show(&pres_state.block.view, ID_PRES_CLOSE, true);
			}
		}
		else if (e->in.input.kind == UI_IN_POINTER_LEAVE && !held)
		{
			pres_state.close_shown = false;
			ui_show(&pres_state.block.view, ID_PRES_CLOSE, false);
		}
		return held ? UI_DONE : UI_DEFAULT;
	}

	case UI_EV_PRESS:
		if (e->id == ID_PRES_CLOSE)
		{
			df_frame_invoke(DF_CMD_VIEW_OTHER_SCREEN);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_VIEW:
		if (e->id == ID_PRES_VIEWER && s != NULL && s->display != NULL)
		{
			/* An inspect decodes the picture whole until it ends; what it ends at is the other screen's zoom. */
			if (!ui_viewer_inspecting(view, ID_PRES_VIEWER) &&
			    pres_state.block.pres_viewer.projection == UI_PROJECT_FLAT)
			{
				(void)df_view_zoom_from_viewer(&s->common_display_state.other_zoom, &pres_state.block.pres_viewer);
			}
			sync_presentation_picture(s, s->display);
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_PAINT:
		if (e->id == ID_PRES_VIEWER)
		{
			df_zoom_nav_paint(&pres_state.zoom_nav, &e->in.paint, &pres_state.block.pres_viewer, s);
			return UI_DONE;
		}
		if (e->id == ID_PRES_VIDEO)
		{
			const ui_paint_event* p = &e->in.paint;
			df_display_state_draw_subtitles(s->display, p->rec, pf_textures(), p->pixels, p->now, p->scale);
			return UI_DONE;
		}
		if (e->id == ID_PRES_MONITOR)
		{
			paint_monitor_canvas(&pres_state.monitor, pres_state.active_kind, view, &e->in.paint, s, false);
			return UI_DONE;
		}
		return UI_DEFAULT;

	default: return UI_DEFAULT;
	}
}

static ui_view* presentation_view_ptr(void)
{
	return &pres_state.block.view;
}

static void presentation_activate(df_view_state* s, ld_size extent)
{
	pres_state.extent = extent;
	pres_state.model = s;
	sync_presentation_view(s);
}

static void presentation_deactivate(df_view_state* s)
{
	(void)s;
	df_zoom_nav_clear(&pres_state.zoom_nav, &pres_state.block.pres_viewer);
	df_media_monitor_clear(&pres_state.monitor);
	pres_state.model = NULL;
}

static void presentation_update_media_elements(df_view_state* s)
{
	pres_state.model = s;
	sync_presentation_view(s);
}

void df_view_presentation_tick(df_view_state* s, double time_now)
{
	if (s != NULL && s->display != NULL && pres_state.block.pres_switch.shown == 2u &&
	    df_display_state_is_playing_media(s->display) && df_media_monitor_advanced(&pres_state.monitor, s->display))
	{
		ui_changed(&pres_state.block.view, ID_PRES_MONITOR, 0);
	}
	if (pres_state.close_shown && time_now - pres_state.pointer_moved_at > DF_CLOSE_REST_SECONDS)
	{
		pres_state.close_shown = false;
		ui_show(&pres_state.block.view, ID_PRES_CLOSE, false);
	}
	const bool show_cap = pres_state.block.pres_caption_buf[0] != '\0' && df_view_state_other_screen_caption_shown(s);
	ui_show(&pres_state.block.view, ID_PRES_CAPTION, show_cap);
}

void df_view_media_forget_model(const df_view_state* s)
{
	if (media_state.model == s)
	{
		cancel_fullscreen_scrub();
		unbind_overlay_strip(s);
		media_state.overlay_active = false;
		media_state.overlay_visible = false;
		df_c64_picture_clear(&media_state.c64_picture, &media_state.block.view, ID_PIC_C64_FRAME);
		df_media_monitor_clear(&media_state.monitor);
		media_state.model = NULL;
	}
	if (pres_state.model == s)
	{
		df_media_monitor_clear(&pres_state.monitor);
		pres_state.model = NULL;
	}
}

void df_view_media_c64_frame_changed(const df_view_state* s)
{
	if (s != NULL && media_state.model == s && s->view_mode == DF_VIEW_TYPE_MEDIA &&
	    media_state.active_kind == DF_MEDIA_PRES_C64_RUNNING &&
	    df_c64_picture_sync(&media_state.c64_picture, &media_state.block.view, ID_PIC_C64_FRAME, s->display))
	{
		media_state.block.pic_c64.updates += 1;
		ui_update(&media_state.block.view, ID_PIC_C64);
	}
}

const df_view_state* df_view_media_model_for_tests(void)
{
	return media_state.model;
}

ld_rect df_media_view_monitor_bounds_for_tests(void)
{
	return media_state.monitor.kind == DF_MEDIA_PRES_TRACKER ? media_state.monitor.control.tracker.bounds
	                                                         : media_state.monitor.control.sid.layout_bounds;
}

void df_media_view_stack_bounds_for_tests(ld_rectf* out_monitor, ld_rectf* out_props)
{
	if (out_monitor != NULL)
	{
		*out_monitor = audio_monitor_active() ? media_state.block.audio_monitor.control.bounds
		                                      : media_state.block.stack_monitor.control.bounds;
	}
	if (out_props != NULL)
	{
		*out_props = media_state.block.stack_props.control.bounds;
	}
	/* stack_col holds stack_monitor and stack_props */
}

void df_media_view_picture_bounds_for_tests(ld_rectf* out_viewer, ld_rectf* out_row)
{
	if (out_viewer != NULL)
	{
		*out_viewer = media_state.block.pic_viewer.control.bounds;
	}
	if (out_row != NULL)
	{
		*out_row = media_state.block.pic_overlay_row.control.bounds;
	}
}

void df_presentation_view_viewer_bounds_for_tests(ld_rectf* out_viewer)
{
	if (out_viewer != NULL)
	{
		*out_viewer = pres_state.block.pres_viewer.control.bounds;
	}
}

void df_presentation_view_content_bounds_for_tests(ld_rectf* out_content)
{
	if (out_content != NULL)
	{
		*out_content = pres_state.block.pres_switch.control.bounds;
	}
}

const ui_viewer_state* df_media_view_viewer_for_tests(void)
{
	return &media_state.block.pic_viewer;
}

const ui_viewer_state* df_presentation_view_viewer_for_tests(void)
{
	return &pres_state.block.pres_viewer;
}

const struct df_zoom_nav* df_media_view_zoom_nav_for_tests(bool presentation)
{
	return presentation ? &pres_state.zoom_nav : &media_state.zoom_nav;
}

uint32_t df_presentation_view_monitor_id_for_tests(void)
{
	return ID_PRES_MONITOR;
}

void df_presentation_view_close_for_tests(bool* out_shown, ld_rectf* out_bounds)
{
	if (out_shown != NULL)
	{
		*out_shown = pres_state.close_shown;
	}
	if (out_bounds != NULL)
	{
		*out_bounds = pres_state.block.pres_close.control.bounds;
	}
}

uint32_t df_presentation_view_caption_id_for_tests(void)
{
	return ID_PRES_CAPTION;
}

void df_presentation_view_caption_for_tests(bool* out_shown, ld_rectf* out_bounds)
{
	if (out_shown != NULL)
	{
		*out_shown = (pres_state.block.pres_caption.control.flags & UI_HIDDEN) == 0;
	}
	if (out_bounds != NULL)
	{
		*out_bounds = pres_state.block.pres_caption.control.bounds;
	}
}

bool df_view_presentation_close_at(df_pointd* out_at)
{
	if (out_at == NULL)
	{
		return false;
	}
	if (pres_state.extent.width < 1 || pres_state.extent.height < 1)
	{
		pres_state.extent = presentation_screen_extent();
	}
	if (pres_state.extent.width < 1 || pres_state.extent.height < 1)
	{
		return false;
	}
	const ld_rectf b = pres_state.block.pres_close.control.bounds;
	if (b.width <= 0.0f || b.height <= 0.0f)
	{
		out_at->x = ((double)pres_state.extent.width - 18.0) / (double)pres_state.extent.width;
		out_at->y = 18.0 / (double)pres_state.extent.height;
		return true;
	}
	out_at->x = ((double)b.x + (double)b.width * 0.5) / (double)pres_state.extent.width;
	out_at->y = ((double)b.y + (double)b.height * 0.5) / (double)pres_state.extent.height;
	return true;
}

const df_view_ops df_view_presentation_ops = {
	.type = DF_VIEW_TYPE_MEDIA,
	.view = presentation_view_ptr,
	.fn = presentation_view_fn,
	.activate = presentation_activate,
	.deactivate = presentation_deactivate,
	.update_media_elements = presentation_update_media_elements,
	.display_changed = presentation_update_media_elements,
};
