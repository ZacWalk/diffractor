// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's view contract on libdesktop's views UI: the df_view_ops table each view module
// defines, the application's invalidation flags (df_view_invalid), what a view declares for the frame's
// title bar, status bar and context menu (df_view_bars, df_view_menu), and helpers for canvas keyboard parts
// and scrolling.

#ifndef DF_UI_VIEW_H
#define DF_UI_VIEW_H

#include "df_base.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/types.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct df_view_state df_view_state;

typedef enum df_stack_gap
{
	DF_GAP_NOTE = 4,
	DF_GAP_COMPACT = 6,
	DF_GAP_CONTROL = 8,
	DF_GAP_GROUP = 12,
	DF_GAP_SECTION = 16
} df_stack_gap;

/* ---- Radio groups and bubble delays -------------------------------------------------------------------------- */

enum
{
	/* The sets of radio buttons a panel shows side by side, each checking one of its own: where to scan,
	   what to write and what to do with a name that is taken. */
	DF_RADIO_GROUP_SCOPE = 1,
	DF_RADIO_GROUP_FORMAT = 2,
	DF_RADIO_GROUP_COLLISION = 3,

	/* Hover / bubble delays in milliseconds. */
	DF_BUBBLE_DELAY_IMMEDIATE_MS = 0,
	DF_BUBBLE_DELAY_SCROLLBAR_ENTRY_MS = 50,
	DF_BUBBLE_DELAY_SIDEBAR_ENTRY_MS = 150,
	DF_BUBBLE_DELAY_FACE_PREVIEW_MS = 200,
	DF_BUBBLE_DELAY_HELP_MS = 500
};

static inline bool df_bubble_delay_follows_pointer(uint32_t delay_ms)
{
	return delay_ms == DF_BUBBLE_DELAY_SCROLLBAR_ENTRY_MS || delay_ms == DF_BUBBLE_DELAY_SIDEBAR_ENTRY_MS;
}

/* ---- Bound arrays -------------------------------------------------------------------------------------------- */

/* The tag of a binding over a's records (ui_binding.tags): libdesktop refuses the binding, or stops the program
   before reading it, once a's records move or are freed. None for an array with no records yet, as the binding names
   no memory. The df_array itself must outlive the binding: unbind before freeing the struct that holds it. */
static inline ui_binding_tag df_array_tag(const df_array* a)
{
	ui_binding_tag tag = {NULL, 0};
	if (a->p != NULL)
	{
		tag.at = &a->generation;
		tag.value = a->generation;
	}
	return tag;
}

/* ---- View invalidation flags --------------------------------------------------------------------------------- */

typedef enum df_view_invalid
{
	DF_VIEW_INVALID_NONE = 0,

	/* Face search's store, progress or overview changed: the Faces view, the faces drawn on a picture and the
	   sidebar's Faces row (docs/faces.md). */
	DF_VIEW_INVALID_FACES = 1 << 0,
	DF_VIEW_INVALID_VIEW_LAYOUT = 1 << 1,
	/* The selector strip's membership rule changed, so rebuild the strip without re-grouping. */
	DF_VIEW_INVALID_SELECTOR_FILTER = 1 << 2,
	DF_VIEW_INVALID_GROUP_LAYOUT = 1 << 3,
	DF_VIEW_INVALID_APP_LAYOUT = 1 << 4,
	DF_VIEW_INVALID_VIEW_REDRAW = 1 << 5,
	DF_VIEW_INVALID_ITEM_SCAN = 1 << 6,
	DF_VIEW_INVALID_MEDIA_ELEMENTS = 1 << 7,
	DF_VIEW_INVALID_TOOLTIP = 1 << 8,
	DF_VIEW_INVALID_COMMAND_STATE = 1 << 9,
	DF_VIEW_INVALID_SIDEBAR = 1 << 10,
	DF_VIEW_INVALID_SIDEBAR_FILE_TYPES_AND_DATES = 1 << 11,
	DF_VIEW_INVALID_PRESENCE = 1 << 12,
	DF_VIEW_INVALID_ADDRESS = 1 << 13,
	DF_VIEW_INVALID_CONTROLLER = 1 << 14,
	DF_VIEW_INVALID_INDEX = 1 << 15,
	DF_VIEW_INVALID_REFRESH_ITEMS = 1 << 16,
	DF_VIEW_INVALID_FOCUS_ITEM_VISIBLE = 1 << 17,
	DF_VIEW_INVALID_SCREEN_SAVER = 1 << 18,
	DF_VIEW_INVALID_OPTIONS_SAVE = 1 << 19,
	DF_VIEW_INVALID_INDEX_SUMMARY = 1 << 20,
	DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE = 1 << 21,
	DF_VIEW_INVALID_ANIMATIONS = 1 << 22,
	DF_VIEW_INVALID_SELECTION_LIST = 1 << 23,
	DF_VIEW_INVALID_FONT_SIZE = 1 << 24,
	DF_VIEW_INVALID_IMAGE_COMPARE = 1 << 25,
	DF_VIEW_INVALID_STATUS = 1 << 26,
	/* Like index, but first forgets every cached scan result so the collection is re-read from the files. */
	DF_VIEW_INVALID_INDEX_REBUILD = 1 << 27,
	/* Re-run the per-item sidebar sums without rebuilding the sidebar's elements. */
	DF_VIEW_INVALID_SIDEBAR_COUNTS = 1 << 28,
	/* Re-enumerate volumes and rebuild with the result. */
	DF_VIEW_INVALID_SIDEBAR_DRIVES = 1 << 29,
	/* A listed item's count of copies changed, which can move it into or out of a search for copies. */
	DF_VIEW_INVALID_DUPLICATE_COUNTS = 1 << 30
} df_view_invalid;

/* Bit 31 and composite masks kept as uint32_t constants to stay within C17 enum int range. */
/* Paired with view_redraw when only the media scrubber's time/position moved. */
static const uint32_t DF_VIEW_INVALID_SCRUBBER = UINT32_C(0x80000000);

/* No sidebar flag: these change how the sidebar is drawn, not what it says. */
static const uint32_t DF_VIEW_INVALID_VISUAL_OPTIONS = DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT |
                                                       DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_OPTIONS_SAVE |
                                                       DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_TOOLTIP |
                                                       DF_VIEW_INVALID_ADDRESS | DF_VIEW_INVALID_FONT_SIZE |
                                                       DF_VIEW_INVALID_MEDIA_ELEMENTS;

static const uint32_t DF_VIEW_INVALID_OPTIONS = DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT |
                                                DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_OPTIONS_SAVE |
                                                DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_COMMAND_STATE |
                                                DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_REFRESH_ITEMS |
                                                DF_VIEW_INVALID_ADDRESS | DF_VIEW_INVALID_FONT_SIZE;

/* ---- Bars and menus ------------------------------------------------------------------------------------------ */

/* The controls a bar can carry that are not toolbar buttons. The frame owns one of each. */
typedef enum df_bar_control
{
	DF_BAR_CONTROL_NONE = 0,
	DF_BAR_CONTROL_ITEM_FILTER, /* the box that filters the items by name */
	DF_BAR_CONTROL_ITEM_SIZE,   /* the thumbnail size slider */
	DF_BAR_CONTROL_ITEM_TOTALS, /* the item count and size; hovering shows the breakdown by type */
	DF_BAR_CONTROL_FACE_FILTER,
	DF_BAR_CONTROL_FACE_SIZE
} df_bar_control;

/* A command, shown as a toolbar button, or one of the frame's own bar controls (one of the two non-zero). */
typedef struct df_bar_entry
{
	uint32_t command;
	uint32_t control;
} df_bar_entry;

typedef struct df_bar_entry_view
{
	const df_bar_entry* p;
	size_t len;
} df_bar_entry_view;

static inline df_bar_entry df_bar_cmd(uint32_t command)
{
	df_bar_entry e = {command, 0};
	return e;
}

static inline df_bar_entry df_bar_ctrl(uint32_t control)
{
	df_bar_entry e = {0, control};
	return e;
}

enum
{
	DF_VIEW_BAR_CAP = 16,
	DF_VIEW_MENU_ROW_CAP = 12,
	DF_VIEW_MENU_LIST_CAP = 48
};

/* What a view shows in the frame's two bars. */
typedef struct df_view_bars
{
	bool navigation;
	df_bar_entry top[DF_VIEW_BAR_CAP];
	uint32_t top_count;
	df_bar_entry bottom[DF_VIEW_BAR_CAP];
	uint32_t bottom_count;
	df_bar_entry bottom_leading[DF_VIEW_BAR_CAP];
	uint32_t bottom_leading_count;
} df_view_bars;

/* What a right-click on a view offers: row of icon buttons, then list of DF_CMD_* ids (0 is a separator). */
typedef struct df_view_menu
{
	uint32_t row[DF_VIEW_MENU_ROW_CAP];
	uint32_t row_count;
	uint32_t list[DF_VIEW_MENU_LIST_CAP];
	uint32_t list_count;
} df_view_menu;

typedef struct df_view_progress
{
	int64_t done;
	int64_t total;
	bool shown;
} df_view_progress;

/* ---- View operations table ----------------------------------------------------------------------------------- */

/* Each view module defines one const df_view_ops table. Every member may be null except type, view and fn. */
typedef struct df_view_ops
{
	uint32_t type;          /* df_view_type */
	ui_view* (*view)(void); /* the view's block: shown in DF_SLOT_CLIENT */
	ui_view_fn* fn;         /* its callback */
	void (*activate)(df_view_state* s, ld_size extent);
	void (*deactivate)(df_view_state* s);
	void (*refresh)(df_view_state* s);               /* write the block from the state, then ui_update */
	void (*refresh_from_source)(df_view_state* s);   /* null: refresh */
	void (*reload)(df_view_state* s);                /* null: nothing */
	void (*update_media_elements)(df_view_state* s); /* null: nothing */
	void (*items_changed)(df_view_state* s, bool path_changed);
	void (*display_changed)(df_view_state* s);
	bool (*can_exit)(df_view_state* s);     /* null: true */
	bool (*confirm_exit)(df_view_state* s); /* null: can_exit */
	bool (*escape)(df_view_state* s);       /* null: false */
	void (*exit)(df_view_state* s);
	void (*cancel_operation)(df_view_state* s);
	dd_string (*operation_name)(df_view_state* s);
	dd_string (*title)(df_view_state* s);
	dd_string (*status)(df_view_state* s);
	df_view_progress (*progress)(df_view_state* s);
	struct df_view_list* (*list)(void); /* null: the view has no review list */
	bool (*reviewing)(df_view_state* s);
	bool (*drop_paths)(df_view_state* s, dd_view_string paths, ld_pointf at);
	const df_view_bars* (*bars)(df_view_state* s);
	const df_view_menu* (*context_menu)(df_view_state* s, ld_pointf at);
	bool (*key_down)(df_view_state* s, uint16_t key, uint16_t mods); /* what C++'s key_down took before the commands */
} df_view_ops;

/* The bars every task view shows: the window buttons and Close above, the task's own commands below. Reads bottom. */
df_view_bars df_task_view_bars(df_bar_entry_view bottom);

/* The menu on the item a view shows, as Items' media pane and the media view show it. Static lifetime. */
const df_view_menu* df_media_view_menu(void);

/* The menu on what Items' media pane shows about the item beside its picture. Static lifetime. */
const df_view_menu* df_media_details_menu(void);

/* Builds the default context menu from a view's declared bars: bottom_leading + bottom commands, then separator +
   DF_CMD_VIEW_CLOSE. Reads declared. */
df_view_menu df_view_default_context_menu(const df_view_bars* declared);

/* ---- Link menu helpers --------------------------------------------------------------------------------------- */

enum
{
	DF_LINK_CHOICE_OPEN = 1,
	DF_LINK_CHOICE_COPY = 2
};

/* Appends "Open link" and "Copy link address" choices to reply for a UI_Q_MENU query. */
dd_status df_link_reply_menu(ui_reply* reply);

/* Performs the chosen link action (DF_LINK_CHOICE_OPEN or DF_LINK_CHOICE_COPY) on url. UI thread. */
void df_link_handle_choice(uint64_t choice_item, dd_string url);

/* ---- Canvas keyboard parts and scroll helpers ---------------------------------------------------------------- */

typedef struct df_keyboard_part
{
	uint64_t key;
	ld_rectf bounds; /* in canvas dips */
} df_keyboard_part;

typedef struct df_keyboard_part_view
{
	const df_keyboard_part* p;
	size_t len;
} df_keyboard_part_view;

/* The part an arrow key moves the keyboard to from parts[from]: Left and Right to the part before or after it,
   Up and Down to the nearest part above or below it, Home and End to the first and the last. -1 for any other key.
   Reads parts. */
int32_t df_step_keyboard_part(df_keyboard_part_view parts, int32_t from, uint16_t key);

/* Adjusts scroller->offset.y so bounds (in scroller content dips) is visible in scroller->viewport. */
void df_scroll_into_view(ui_scroller* scroller, ld_rectf bounds);

typedef enum df_keyboard_area
{
	DF_KEYBOARD_AREA_NONE = 0,
	DF_KEYBOARD_AREA_PANEL,
	DF_KEYBOARD_AREA_LISTING
} df_keyboard_area;

typedef struct df_keyboard_part_state
{
	df_keyboard_area area;
	int32_t index;
} df_keyboard_part_state;

typedef struct df_keyboard_region
{
	size_t part_count;
} df_keyboard_region;

void df_keyboard_to(df_keyboard_part_state* state, df_keyboard_area area, const df_keyboard_part* part);
bool df_keyboard_part_key_down(df_keyboard_part_state* state, df_keyboard_part_view parts, uint16_t key, uint32_t mods,
                               int32_t* out_rating);
const df_keyboard_part* df_keyboard_focused_part(const df_keyboard_part_state* state, df_keyboard_part_view parts);
bool df_control_takes_key(ui_kind kind, uint16_t key, uint32_t mods);

/* ---- Test-only scroller, controller, hit-test, and invalidation declarations --------------------------------- */

typedef struct df_scroll_anchor
{
	int32_t device_top;
	double ratio;
	uint64_t key;
} df_scroll_anchor;

typedef struct df_view_scroller_section
{
	dd_string title;
	uint32_t icon;
	int32_t logical_pos;
} df_view_scroller_section;

typedef struct df_view_scroller_band
{
	const df_view_scroller_section* section;
	int32_t top;
	int32_t bottom;
} df_view_scroller_band;

typedef struct df_view_scroller
{
	ld_point offset;
	ld_size content;
	ld_rect client_bounds;
	ld_rect scroll_bounds;
	const df_view_scroller_section* sections;
	size_t section_count;
} df_view_scroller;

typedef struct df_scroll_drag_state
{
	int32_t grab_offset;
	int32_t start_y;
	int32_t last_y;
	bool active;
} df_scroll_drag_state;

void df_view_scroller_init(df_view_scroller* scroller);
void df_view_scroller_layout(df_view_scroller* scroller, ld_size content, ld_rect client_bounds, ld_rect scroll_bounds);
void df_view_scroller_set_offset(df_view_scroller* scroller, ld_point offset);
df_scroll_anchor df_view_scroller_capture_anchor(const df_view_scroller* scroller, uint64_t key,
                                                 ld_rect element_bounds);
int32_t df_view_scroller_anchor_offset(const df_view_scroller* scroller, const df_scroll_anchor* anchor, uint64_t key,
                                       ld_rect element_bounds);
ld_rect df_view_scroller_track_bounds(const df_view_scroller* scroller);
int32_t df_view_scroller_logical_to_scrollbar_pos(const df_view_scroller* scroller, int32_t logical);
int32_t df_view_scroller_scrollbar_pos_to_logical(const df_view_scroller* scroller, int32_t pos);
ld_rect df_view_scroller_thumb_bounds(const df_view_scroller* scroller);
int32_t df_view_scroller_thumb_origin(const df_view_scroller* scroller);
void df_scroll_drag_begin(df_scroll_drag_state* drag, df_view_scroller* scroller, ld_point pt);
void df_scroll_drag_move(df_scroll_drag_state* drag, df_view_scroller* scroller, ld_point pt);
void df_scroll_drag_end(df_scroll_drag_state* drag, df_view_scroller* scroller, ld_point pt);
void df_view_scroller_set_sections(df_view_scroller* scroller, const df_view_scroller_section* sections, size_t count);
size_t df_view_scroller_bands(const df_view_scroller* scroller, df_view_scroller_band* out, size_t cap);

typedef struct df_controller_host
{
	ld_size extent;
	int32_t built_count;
	bool cancelled;
	int32_t performed;
	bool escaped;
	bool has_controller;
	bool pressed;
} df_controller_host;

void df_controller_host_init(df_controller_host* host, ld_size extent);
void df_controller_host_pointer_move(df_controller_host* host, ld_point pt);
void df_controller_host_pointer_down(df_controller_host* host, ld_point pt, uint32_t button);
void df_controller_host_pointer_up(df_controller_host* host, ld_point pt, uint32_t button);
bool df_controller_host_escape(df_controller_host* host);

typedef struct df_hit_test_context
{
	ld_point pointer;
	ld_rect stability;
} df_hit_test_context;

void df_hit_test_context_init(df_hit_test_context* ctx, ld_point pointer, ld_rect bounds);
bool df_hit_test_context_occluded(df_hit_test_context* ctx, ld_rect bounds);
void df_hit_test_context_confine(df_hit_test_context* ctx, ld_rect bounds);
ld_rect df_hit_test_context_stability(const df_hit_test_context* ctx);
bool df_hit_test_click_in_bounds(ld_rect bounds, ld_point pt);

typedef struct df_click_controller
{
	ld_rect bounds;
	int32_t invokes;
	bool pressed;
	bool escaped;
} df_click_controller;

void df_click_controller_init(df_click_controller* click, ld_rect bounds);
void df_click_controller_down(df_click_controller* click, ld_point pt);
void df_click_controller_up(df_click_controller* click, ld_point pt);
bool df_click_controller_escape(df_click_controller* click);

void df_view_test_record_invalidated(uint32_t invalid);
bool df_view_test_was_invalidated(uint32_t flag);
void df_view_test_clear_invalidated(void);

#ifdef __cplusplus
}
#endif

#endif
