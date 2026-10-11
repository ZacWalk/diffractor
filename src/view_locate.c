// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Location assignment view. Provides a map-based interface for setting
// GPS coordinates on selected items, with search and reverse geocoding.
// The map is rendered in the left canvas and search/properties in the right panel.
// Places from nearby photos reviews the selection's items without a place in groups,
// each beside the photo with one taken nearest in time, and writes the ticked groups
// as one bulk change that Undo puts back: docs/locations.md#places-from-nearby-photos.

#include "view_locate.h"

#include "app.h"
#include "app_command_ids.h"
#include "app_command_status.h"
#include "app_icons.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_version.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "model.h"
#include "model_bulk_change.h"
#include "model_index.h"
#include "model_items.h"
#include "ui_controls.h"
#include "ui_dialog.h"
#include "ui_map_common.h"
#include "ui_view.h"
#include "view_map.h"

#include <stdio.h>

enum
{
	DF_LOCATE_MAX_NEARBY_GROUPS = 250,
	DF_LOCATE_MAX_COMPLETIONS = 15,
	DF_LOCATE_PHOTOS_HEIGHT_DIPS = 56
};

typedef enum df_locate_control_id
{
	DF_LOCATE_ID_SPLIT = 1,
	DF_LOCATE_ID_MAP,
	DF_LOCATE_ID_PANEL_SWITCH,
	DF_LOCATE_ID_PLACEMENT_PANEL,
	DF_LOCATE_ID_PLACE_ICON,
	DF_LOCATE_ID_PLACE_TITLE,
	DF_LOCATE_ID_PLACE_INFO,
	DF_LOCATE_ID_TARGET_SUMMARY,
	DF_LOCATE_ID_OVERWRITE_SUMMARY,
	DF_LOCATE_ID_ONLY_WITHOUT,
	DF_LOCATE_ID_NEARBY_LINK,
	DF_LOCATE_ID_SEARCH_PROMPT,
	DF_LOCATE_ID_SEARCH_EDIT,
	DF_LOCATE_ID_PLACE_STATUS,
	DF_LOCATE_ID_NEARBY_SCROLL,
	DF_LOCATE_ID_NEARBY_PANEL,
	DF_LOCATE_ID_NEARBY_ICON,
	DF_LOCATE_ID_NEARBY_TITLE,
	DF_LOCATE_ID_NEARBY_INFO,
	DF_LOCATE_ID_NEARBY_BACK,
	DF_LOCATE_ID_NEARBY_NOTE,
	DF_LOCATE_ID_NEARBY_UNDO_NOTE,
	DF_LOCATE_ID_NEARBY_ALL,
	DF_LOCATE_ID_NEARBY_REPEAT,
	DF_LOCATE_ID_NEARBY_ROW_CHECK,
	DF_LOCATE_ID_NEARBY_ROW_PHOTOS,
	DF_LOCATE_ID_NEARBY_ROW_CAPTION
} df_locate_control_id;

typedef enum df_locate_nearby_review
{
	DF_LOCATE_NEARBY_CLOSED = 0,
	DF_LOCATE_NEARBY_FINDING,
	DF_LOCATE_NEARBY_SHOWN
} df_locate_nearby_review;

typedef struct df_locate_nearby_row
{
	ui_check_state check;
	char label[DF_LINE_CAP];
	ui_canvas_state photos_canvas;
	ui_label_state caption_state;
	char caption[DF_LINE_CAP];
} df_locate_nearby_row;

typedef struct df_locate_marker_item
{
	dd_string path; /* interned */
	df_item item;
	bool has_item;
} df_locate_marker_item;

typedef struct df_locate_nearby_scope_entry
{
	dd_string path; /* interned */
	bool can_place;
} df_locate_nearby_scope_entry;

typedef struct df_locate_nearby_group
{
	df_location_suggestion suggestion;
	char place[DF_NAME_CAP];
	df_item located;
	bool has_located;
	df_array items; /* df_item */
	bool ticked;
} df_locate_nearby_group;

typedef struct df_locate_view_block_v2
{
	ui_view view;
	ui_split_state split;
	ui_canvas_state map_canvas;
	ui_switch_state panel_switch;
	ui_box_state placement_panel;

	ui_scroll_state placement_scroll;
	ui_box_state place_header;
	ui_canvas_state place_icon;
	ui_label_state place_title;
	ui_label_state place_info;
	ui_label_state target_summary;
	char target_summary_buf[DF_LINE_CAP];
	ui_label_state overwrite_summary;
	char overwrite_summary_buf[DF_LINE_CAP];
	ui_check_state only_without;
	ui_button_state nearby_link;
	ui_control sep1;
	ui_label_state search_prompt;
	ui_edit_state search_edit;
	char search_text_buf[DF_LINE_CAP];
	char search_undo_buf[DF_LINE_CAP * 2];
	ui_label_state place_status;
	char place_status_buf[DF_LINE_CAP];

	ui_scroll_state nearby_scroll;
	ui_box_state nearby_panel;
	ui_box_state nearby_header;
	ui_canvas_state nearby_icon;
	ui_label_state nearby_title;
	ui_label_state nearby_info;
	ui_button_state nearby_back;
	ui_label_state nearby_note;
	char nearby_note_buf[DF_LINE_CAP];
	ui_label_state nearby_undo_note;
	ui_check_state nearby_all;
	ui_control sep2;
	ui_repeat_state nearby_repeat;
	df_locate_nearby_row nearby_rows[DF_LOCATE_MAX_NEARBY_GROUPS];
} df_locate_view_block_v2;

static const ui_def locate_view_def_v2[] =
	{{.kind = UI_SPLIT,
      .children = 2,
      .id = DF_LOCATE_ID_SPLIT,
      .grow = 1,
      .state = offsetof(df_locate_view_block_v2, split),
      .style = UI_SPLIT_ROW,
      .flags = UI_SPLIT_RATIO,
      .min = 260.0},
     {.kind = UI_CANVAS,
      .id = DF_LOCATE_ID_MAP,
      .min_width = 200,
      .grow = 1,
      .state = offsetof(df_locate_view_block_v2, map_canvas),
      .flags = UI_FOCUSABLE},
     {.kind = UI_SWITCH,
      .children = 2,
      .id = DF_LOCATE_ID_PANEL_SWITCH,
      .state = offsetof(df_locate_view_block_v2, panel_switch)},

     /* Child 0: Placement panel */
     {.kind = UI_SCROLL,
      .children = 1,
      .style = UI_SCROLL_VERTICAL,
      .state = offsetof(df_locate_view_block_v2, placement_scroll)},
     {.kind = UI_COLUMN,
      .children = 9,
      .id = DF_LOCATE_ID_PLACEMENT_PANEL,
      .state = offsetof(df_locate_view_block_v2, placement_panel),
      .pad = 8,
      .gap = DF_GAP_CONTROL},
     {.kind = UI_COLUMN,
      .children = 2,
      .pad = 8,
      .gap = DF_GAP_CONTROL,
      .flags = UI_PANEL,
      .state = offsetof(df_locate_view_block_v2, place_header)},
     {.kind = UI_ROW, .children = 2, .gap = 8},
     {.kind = UI_CANVAS,
      .width = 36,
      .height = 36,
      .id = DF_LOCATE_ID_PLACE_ICON,
      .state = offsetof(df_locate_view_block_v2, place_icon),
      .icon = DF_ICON_LOCATION},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_PLACE_TITLE,
      .grow = 1,
      .style = UI_TEXT_HEADING,
      .flags = UI_WRAP,
      .state = offsetof(df_locate_view_block_v2, place_title),
      .label = DF_T_COMMAND_LOCATE},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_PLACE_INFO,
      .state = offsetof(df_locate_view_block_v2, place_info),
      .label = DF_T_MAP_INSTRUCTIONS,
      .flags = UI_WRAP},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_TARGET_SUMMARY,
      .state = offsetof(df_locate_view_block_v2, target_summary),
      .buffer = offsetof(df_locate_view_block_v2, target_summary_buf),
      .capacity = sizeof(((df_locate_view_block_v2*)0)->target_summary_buf),
      .flags = UI_WRAP},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_OVERWRITE_SUMMARY,
      .state = offsetof(df_locate_view_block_v2, overwrite_summary),
      .buffer = offsetof(df_locate_view_block_v2, overwrite_summary_buf),
      .capacity = sizeof(((df_locate_view_block_v2*)0)->overwrite_summary_buf),
      .flags = UI_WRAP | UI_HIDDEN},
     {.kind = UI_CHECK,
      .id = DF_LOCATE_ID_ONLY_WITHOUT,
      .state = offsetof(df_locate_view_block_v2, only_without),
      .label = DF_T_SHOW_WITHOUT_LOCATION},
     {.kind = UI_BUTTON,
      .id = DF_LOCATE_ID_NEARBY_LINK,
      .state = offsetof(df_locate_view_block_v2, nearby_link),
      .label = DF_T_LOCATE_NEARBY,
      .style = UI_BUTTON_LINK},
     {.kind = UI_SEPARATOR, .state = offsetof(df_locate_view_block_v2, sep1)},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_SEARCH_PROMPT,
      .state = offsetof(df_locate_view_block_v2, search_prompt),
      .label = DF_T_TYPE_TO_SEARCH},
     {.kind = UI_EDIT,
      .id = DF_LOCATE_ID_SEARCH_EDIT,
      .label = DF_T_TYPE_TO_SEARCH,
      .state = offsetof(df_locate_view_block_v2, search_edit),
      .buffer = offsetof(df_locate_view_block_v2, search_text_buf),
      .capacity = sizeof(((df_locate_view_block_v2*)0)->search_text_buf),
      .extra = offsetof(df_locate_view_block_v2, search_undo_buf),
      .extra_capacity = sizeof(((df_locate_view_block_v2*)0)->search_undo_buf),
      .style = UI_EDIT_SEARCH},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_PLACE_STATUS,
      .state = offsetof(df_locate_view_block_v2, place_status),
      .buffer = offsetof(df_locate_view_block_v2, place_status_buf),
      .capacity = sizeof(((df_locate_view_block_v2*)0)->place_status_buf),
      .flags = UI_WRAP},

     /* Child 1: Nearby review panel */
     {.kind = UI_SCROLL,
      .children = 1,
      .id = DF_LOCATE_ID_NEARBY_SCROLL,
      .state = offsetof(df_locate_view_block_v2, nearby_scroll),
      .style = UI_SCROLL_VERTICAL},
     {.kind = UI_COLUMN,
      .children = 7,
      .id = DF_LOCATE_ID_NEARBY_PANEL,
      .state = offsetof(df_locate_view_block_v2, nearby_panel),
      .pad = 8,
      .gap = DF_GAP_CONTROL},
     {.kind = UI_COLUMN,
      .children = 2,
      .pad = 8,
      .gap = DF_GAP_CONTROL,
      .flags = UI_PANEL,
      .state = offsetof(df_locate_view_block_v2, nearby_header)},
     {.kind = UI_ROW, .children = 2, .gap = 8},
     {.kind = UI_CANVAS,
      .width = 36,
      .height = 36,
      .id = DF_LOCATE_ID_NEARBY_ICON,
      .state = offsetof(df_locate_view_block_v2, nearby_icon),
      .icon = DF_ICON_LOCATION},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_NEARBY_TITLE,
      .grow = 1,
      .style = UI_TEXT_HEADING,
      .flags = UI_WRAP,
      .state = offsetof(df_locate_view_block_v2, nearby_title),
      .label = DF_T_LOCATE_NEARBY},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_NEARBY_INFO,
      .state = offsetof(df_locate_view_block_v2, nearby_info),
      .label = DF_T_LOCATE_NEARBY_INFO,
      .flags = UI_WRAP},
     {.kind = UI_BUTTON,
      .id = DF_LOCATE_ID_NEARBY_BACK,
      .state = offsetof(df_locate_view_block_v2, nearby_back),
      .label = DF_T_COMMAND_BROWSE_BACK,
      .style = UI_BUTTON_LINK},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_NEARBY_NOTE,
      .state = offsetof(df_locate_view_block_v2, nearby_note),
      .buffer = offsetof(df_locate_view_block_v2, nearby_note_buf),
      .capacity = sizeof(((df_locate_view_block_v2*)0)->nearby_note_buf),
      .flags = UI_WRAP | UI_HIDDEN},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_NEARBY_UNDO_NOTE,
      .state = offsetof(df_locate_view_block_v2, nearby_undo_note),
      .label = DF_T_BULK_UNDO_INFO,
      .flags = UI_WRAP | UI_HIDDEN},
     {.kind = UI_CHECK,
      .id = DF_LOCATE_ID_NEARBY_ALL,
      .state = offsetof(df_locate_view_block_v2, nearby_all),
      .label = DF_T_COMMAND_SELECT_ALL},
     {.kind = UI_SEPARATOR, .state = offsetof(df_locate_view_block_v2, sep2)},
     {.kind = UI_REPEAT,
      .children = 1,
      .id = DF_LOCATE_ID_NEARBY_REPEAT,
      .gap = DF_GAP_CONTROL,
      .state = offsetof(df_locate_view_block_v2, nearby_repeat),
      .extra = offsetof(df_locate_view_block_v2, nearby_rows),
      .extra_capacity = sizeof(((df_locate_view_block_v2*)0)->nearby_rows),
      .stride = sizeof(df_locate_nearby_row),
      .style = UI_REPEAT_COLUMN},
     {.kind = UI_COLUMN, .children = 3, .gap = DF_GAP_COMPACT},
     {.kind = UI_CHECK,
      .id = DF_LOCATE_ID_NEARBY_ROW_CHECK,
      .state = offsetof(df_locate_view_block_v2, nearby_rows) + offsetof(df_locate_nearby_row, check),
      .buffer = offsetof(df_locate_view_block_v2, nearby_rows) + offsetof(df_locate_nearby_row, label),
      .capacity = sizeof(((df_locate_nearby_row*)0)->label)},
     {.kind = UI_CANVAS,
      .id = DF_LOCATE_ID_NEARBY_ROW_PHOTOS,
      .height = DF_LOCATE_PHOTOS_HEIGHT_DIPS,
      .state = offsetof(df_locate_view_block_v2, nearby_rows) + offsetof(df_locate_nearby_row, photos_canvas),
      .flags = UI_TOOLTIP},
     {.kind = UI_LABEL,
      .id = DF_LOCATE_ID_NEARBY_ROW_CAPTION,
      .state = offsetof(df_locate_view_block_v2, nearby_rows) + offsetof(df_locate_nearby_row, caption_state),
      .buffer = offsetof(df_locate_view_block_v2, nearby_rows) + offsetof(df_locate_nearby_row, caption),
      .capacity = sizeof(((df_locate_nearby_row*)0)->caption)}};

typedef struct df_placement
{
	df_detach_file_handles detach;
	df_gps coordinate;
	uint64_t focus_key;
	uint32_t selection_generation;
	size_t count;
	bool step;
	bool forward;
} df_placement;

typedef struct df_locate_state_impl
{
	df_locate_view_block_v2 block;
	df_map_view map;
	bool map_initialized;

	char title[DF_LINE_CAP];
	char status[DF_LINE_CAP];
	df_selected_location location;
	df_placement* pending;

	uint64_t geocode_request_id;
	uint64_t search_generation;
	df_array completions; /* df_location_match */
	bool searching_places;
	bool choose_when_found; /* Enter came before the places: the best of them is taken as they arrive */

	char place_label[DF_LINE_CAP];
	char bearing[DF_LINE_CAP];

	df_array marker_items;         /* df_locate_marker_item */
	df_array pending_marker_items; /* df_locate_marker_item */
	uint32_t pending_marker_generation;
	uint32_t marker_generation;
	df_hash thumbnail_requests; /* df_hash_string_nocase(path) -> 1 */

	df_locate_nearby_review nearby;
	df_array nearby_scope;  /* df_locate_nearby_scope_entry */
	df_array nearby_groups; /* df_locate_nearby_group */
	df_hash nearby_placed;  /* df_hash_string_nocase(path) -> 1 */
	bool nearby_reading;
	size_t nearby_more;
	bool nearby_all;
	size_t nearby_shown;
	uint64_t nearby_generation;
	uint64_t nearby_made;
	uint64_t nearby_pending;

	df_view_bars bars_cache;
	df_view_menu menu_cache;
	bool active;
	bool initialized;
} df_locate_state_impl;

/* The view's rows are its own from the start: its controls take updates before any window shows it. */
static df_locate_state_impl locate_state = {
	.block = {.view = {.def = locate_view_def_v2,
                       .count = (uint32_t)(sizeof locate_view_def_v2 / sizeof locate_view_def_v2[0]),
                       .size = (uint32_t)sizeof(df_locate_view_block_v2),
                       .name = DD_STR("locate")}},
};

/* Clears the module's state but for its view's definition. */
static void clear_locate_state(void)
{
	const ui_view view = locate_state.block.view;
	const uint64_t nearby_generation = locate_state.nearby_generation;
	memset(&locate_state, 0, sizeof locate_state);
	locate_state.nearby_generation = nearby_generation;
	locate_state.block.view = (ui_view){.def = view.def, .count = view.count, .size = view.size, .name = view.name};
}

/* Forward declarations */
static void locate_refresh(df_view_state* s);
static void locate_rebuild_markers(void);
static void locate_select_default_location(void);
static void locate_request_reverse_geocode(df_gps gps);
static void locate_find_nearby(void);
static void locate_show_nearby_group(size_t index, bool scroll);
static uint32_t locate_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

static void marker_items_clear(df_array* arr)
{
	for (size_t i = 0; i < arr->count; ++i)
	{
		const df_locate_marker_item* m = (const df_locate_marker_item*)df_array_at(arr, i);
		if (m->has_item && m->item.folder != NULL)
		{
			df_index_folder_release(m->item.folder);
		}
	}
	df_array_clear(arr);
}

static void nearby_groups_clear(df_array* arr)
{
	for (size_t i = 0; i < arr->count; ++i)
	{
		df_locate_nearby_group* g = (df_locate_nearby_group*)df_array_at(arr, i);
		df_location_suggestion_free(&g->suggestion);
		if (g->has_located && g->located.folder != NULL)
		{
			df_index_folder_release(g->located.folder);
		}
		for (size_t j = 0; j < g->items.count; ++j)
		{
			const df_item* it = (const df_item*)df_array_at(&g->items, j);
			if (it->folder != NULL)
			{
				df_index_folder_release(it->folder);
			}
		}
		df_array_free(&g->items);
	}
	df_array_clear(arr);
}

static void locate_clear_resolved_place(void)
{
	locate_state.location.id = 0;
	locate_state.place_label[0] = 0;
	locate_state.bearing[0] = 0;
}

static void locate_supersede_place_search(void)
{
	++locate_state.search_generation;
	locate_state.searching_places = false;
	locate_state.choose_when_found = false;
}

static void locate_on_map_panned(void* ctx, df_gps new_center)
{
	(void)ctx;
	if (df_locate_view_reviews_nearby())
	{
		return;
	}
	if (df_gps_equiv(locate_state.location.latitude, new_center.latitude) &&
	    df_gps_equiv(locate_state.location.longitude, new_center.longitude))
	{
		return;
	}

	locate_supersede_place_search();
	locate_clear_resolved_place();
	locate_state.location.latitude = new_center.latitude;
	locate_state.location.longitude = new_center.longitude;
	locate_refresh(df_view_state_instance());
	if (df_gps_is_valid(new_center))
	{
		locate_request_reverse_geocode(new_center);
	}
	else
	{
		++locate_state.geocode_request_id;
	}
}

static void locate_on_map_zoomed(void* ctx, int32_t zoom)
{
	(void)ctx;
	(void)zoom;
	locate_rebuild_markers();
}

static uint32_t locate_on_marker_tooltip(void* ctx, int32_t marker_index, int32_t count, ld_point anchor,
                                         ui_reply* reply)
{
	(void)ctx;
	(void)anchor;
	if (marker_index < 0 || (size_t)marker_index >= locate_state.marker_items.count)
	{
		return UI_DEFAULT;
	}

	df_locate_marker_item* m = (df_locate_marker_item*)df_array_at(&locate_state.marker_items, (size_t)marker_index);
	dd_string name = m->has_item ? m->item.name : sys_path_file_name(m->path);
	uint8_t buf[DF_LINE_CAP];

	if (count > 1 || name.len == 0)
	{
		const dd_string caption = df_format_plural(DF_P_MAP_ITEMS_HERE_FMT, count, 0, dd_slice_of(buf, sizeof buf));
		(void)ui_reply_text(reply, caption);
	}
	else
	{
		(void)ui_reply_text(reply, name);
	}
	return UI_ANSWERED;
}

static void locate_on_marker_clicked(void* ctx, df_gps coordinate, int32_t count)
{
	(void)ctx;
	(void)count;
	if (!df_gps_is_valid(coordinate))
	{
		return;
	}

	if (df_locate_view_reviews_nearby())
	{
		size_t nearest = locate_state.nearby_groups.count;
		double nearest_km = 0.0;
		for (size_t i = 0; i < locate_state.nearby_groups.count; ++i)
		{
			const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups,
			                                                                             i);
			const double km = df_gps_distance_km(g->suggestion.located.coordinate, coordinate);
			if (nearest == locate_state.nearby_groups.count || km < nearest_km)
			{
				nearest = i;
				nearest_km = km;
			}
		}
		locate_show_nearby_group(nearest, true);
		df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_VIEW_REDRAW);
		return;
	}

	locate_supersede_place_search();
	locate_clear_resolved_place();
	locate_state.location.latitude = coordinate.latitude;
	locate_state.location.longitude = coordinate.longitude;
	df_map_view_set_location(&locate_state.map, coordinate);
	locate_request_reverse_geocode(coordinate);
	locate_refresh(df_view_state_instance());
	df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_VIEW_REDRAW);
}

static void locate_ensure_init(void)
{
	if (locate_state.initialized)
	{
		return;
	}
	clear_locate_state();

	locate_state.block.map_canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_WHEEL | UI_CANVAS_SNAPSHOT;
	locate_state.block.map_canvas.cursor = UI_CURSOR_GRAB;

	df_array_init(&locate_state.completions, sizeof(df_location_match));
	df_array_init(&locate_state.marker_items, sizeof(df_locate_marker_item));
	df_array_init(&locate_state.pending_marker_items, sizeof(df_locate_marker_item));
	df_hash_init(&locate_state.thumbnail_requests);
	df_array_init(&locate_state.nearby_scope, sizeof(df_locate_nearby_scope_entry));
	df_array_init(&locate_state.nearby_groups, sizeof(df_locate_nearby_group));
	df_hash_init(&locate_state.nearby_placed);

	locate_state.location.latitude = (double)DF_GPS_INVALID_COORDINATE;
	locate_state.location.longitude = (double)DF_GPS_INVALID_COORDINATE;

	df_map_view_callbacks cbs;
	memset(&cbs, 0, sizeof cbs);
	cbs.on_map_panned = locate_on_map_panned;
	cbs.on_map_zoomed = locate_on_map_zoomed;
	cbs.on_marker_tooltip = locate_on_marker_tooltip;
	cbs.on_marker_clicked = locate_on_marker_clicked;
	df_map_view_init(&locate_state.map, df_view_state_instance(), &locate_state.block.view, DF_LOCATE_ID_MAP, &cbs);
	locate_state.map_initialized = true;
	locate_state.initialized = true;
}

void df_locate_view_reset(void)
{
	if (!locate_state.initialized)
	{
		return;
	}
	if (locate_state.map_initialized)
	{
		df_map_view_free(&locate_state.map);
		locate_state.map_initialized = false;
	}
	marker_items_clear(&locate_state.marker_items);
	marker_items_clear(&locate_state.pending_marker_items);
	df_array_free(&locate_state.marker_items);
	df_array_free(&locate_state.pending_marker_items);
	df_array_free(&locate_state.completions);
	df_hash_free(&locate_state.thumbnail_requests);
	df_array_free(&locate_state.nearby_scope);
	nearby_groups_clear(&locate_state.nearby_groups);
	df_array_free(&locate_state.nearby_groups);
	df_hash_free(&locate_state.nearby_placed);
	clear_locate_state();
}

/* ---- Reverse geocoding --------------------------------------------------------------------------------------- */

typedef struct df_geocode_req_payload
{
	df_gps gps;
	uint64_t request_id;
} df_geocode_req_payload;

typedef struct df_geocode_res_payload
{
	df_gps gps;
	uint64_t request_id;
	df_located_place attributed;
	char label[DF_LINE_CAP];
	char bearing[DF_LINE_CAP];
} df_geocode_res_payload;

static void geocode_res_release(void* block)
{
	df_geocode_res_payload* res = (df_geocode_res_payload*)block;
	dd_free(df_alloc(), res, sizeof *res);
}

static void geocode_ui_task(void* block)
{
	df_geocode_res_payload* res = (df_geocode_res_payload*)block;

	if (locate_state.initialized && res->request_id == locate_state.geocode_request_id)
	{
		df_text_copy(dd_slice_of((uint8_t*)locate_state.place_label, sizeof locate_state.place_label),
		             df_cs(res->label));
		df_text_copy(dd_slice_of((uint8_t*)locate_state.bearing, sizeof locate_state.bearing), df_cs(res->bearing));
		locate_state.location.id = res->attributed.attribution == DF_LOCATION_ATTR_AT ? res->attributed.place.id : 0;
		locate_state.location.latitude = res->gps.latitude;
		locate_state.location.longitude = res->gps.longitude;
		locate_refresh(df_view_state_instance());
	}

	geocode_res_release(res);
}

static void geocode_worker_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_geocode_req_payload))
	{
		return;
	}
	df_geocode_req_payload req;
	memcpy(&req, payload.p, sizeof req);

	df_geocode_res_payload* res = (df_geocode_res_payload*)dd_alloc(df_alloc(), sizeof(df_geocode_res_payload));
	if (res == NULL)
	{
		return;
	}
	memset(res, 0, sizeof *res);
	res->gps = req.gps;
	res->request_id = req.request_id;

	const df_view_state* vs = df_view_state_instance();
	df_location_cache* locations = (vs != NULL && vs->item_index != NULL) ? vs->item_index->locations : NULL;
	if (locations != NULL)
	{
		res->attributed = df_location_cache_find_attributed(locations, req.gps.latitude, req.gps.longitude, NULL);
		uint8_t name_buf[DF_LINE_CAP];
		const dd_string qname = df_qualified_name(&res->attributed.place, dd_slice_of(name_buf, sizeof name_buf));
		if (res->attributed.attribution == DF_LOCATION_ATTR_NEAR)
		{
			(void)df_format1(df_tt(DF_T_LOCATION_NEAR_FMT), qname,
			                 dd_slice_of((uint8_t*)res->label, sizeof res->label));
		}
		else if (res->attributed.attribution == DF_LOCATION_ATTR_REMOTE && qname.len == 0)
		{
			(void)df_text_copy(dd_slice_of((uint8_t*)res->label, sizeof res->label), df_tt(DF_T_LOCATION_REMOTE));
		}
		else
		{
			(void)df_text_copy(dd_slice_of((uint8_t*)res->label, sizeof res->label), qname);
		}
		(void)df_bearing_descriptor(&res->attributed, dd_slice_of((uint8_t*)res->bearing, sizeof res->bearing));
	}

	/* Refused, the result is released: the label waits for the next move. */
	(void)df_ui_post_owned(geocode_ui_task, res, geocode_res_release);
}

static void locate_request_reverse_geocode(df_gps gps)
{
	df_geocode_req_payload req;
	req.gps = gps;
	req.request_id = ++locate_state.geocode_request_id;
	/* plain data: refused only while closing or with the queue full, when the label waits for the next move */
	(void)df_async_post(DF_QUEUE_LOCATION, geocode_worker_task, DF_PAYLOAD(req));
}

/* ---- Autocomplete search ------------------------------------------------------------------------------------- */

typedef struct df_locate_search_req
{
	uint64_t generation;
	char query[DF_LINE_CAP];
	df_gps default_location;
} df_locate_search_req;

typedef struct df_locate_search_res
{
	uint64_t generation;
	df_array matches; /* df_location_match */
} df_locate_search_res;

static void locate_search_res_release(void* block)
{
	df_locate_search_res* res = (df_locate_search_res*)block;
	df_array_free(&res->matches);
	dd_free(df_alloc(), res, sizeof *res);
}

/* Moves the map to a place the search found. */
static void locate_choose_place(size_t index)
{
	if (index < locate_state.completions.count)
	{
		const df_location_match found = *(const df_location_match*)df_array_at(&locate_state.completions, index);
		df_array_clear(&locate_state.completions);
		df_locate_view_update_location(&found.location);
	}
}

/* Enter in the place search takes the best place found, or the first to arrive; false where there is nothing to look
   for, when it runs the task as Enter in any field does. */
static bool locate_enter_place(const ui_view* view, const ui_event* e)
{
	const ui_edit_state* const edit = &locate_state.block.search_edit;
	if (view != &locate_state.block.view || e->type != UI_EV_COMMIT || e->id != DF_LOCATE_ID_SEARCH_EDIT ||
	    e->item != 0 || e->via != UI_VIA_KEY || (edit->control.live & UI_FOCUSED) == 0)
	{
		return false;
	}
	if (locate_state.completions.count > 0)
	{
		locate_choose_place(0);
		return true;
	}
	locate_state.choose_when_found = locate_state.searching_places;
	return locate_state.searching_places;
}

static void locate_search_ui_task(void* block)
{
	df_locate_search_res* res = (df_locate_search_res*)block;

	if (locate_state.initialized && res->generation == locate_state.search_generation)
	{
		locate_state.searching_places = false;
		(void)df_array_copy(&locate_state.completions, &res->matches);
		if (locate_state.choose_when_found)
		{
			locate_choose_place(0);
		}
		else
		{
			(void)df_edit_list_completions(&locate_state.block.view, DF_LOCATE_ID_SEARCH_EDIT);
		}
	}

	locate_search_res_release(res);
}

static void locate_search_req_release(void* block)
{
	df_locate_search_req* req = (df_locate_search_req*)block;
	dd_free(df_alloc(), req, sizeof *req);
}

static void locate_search_worker_task(void* block)
{
	df_locate_search_req* req = (df_locate_search_req*)block;

	df_locate_search_res* res = (df_locate_search_res*)dd_alloc(df_alloc(), sizeof(df_locate_search_res));
	if (res != NULL)
	{
		res->generation = req->generation;
		df_array_init(&res->matches, sizeof(df_location_match));
		const df_view_state* vs = df_view_state_instance();
		df_location_cache* locations = (vs != NULL && vs->item_index != NULL) ? vs->item_index->locations : NULL;
		if (locations != NULL)
		{
			(void)df_location_cache_auto_complete(locations, df_cs(req->query), DF_LOCATE_MAX_COMPLETIONS,
			                                      req->default_location, &res->matches);
		}
		/* Refused, the result is released: the completions are not updated. */
		(void)df_ui_post_owned(locate_search_ui_task, res, locate_search_res_release);
	}

	locate_search_req_release(req);
}

static void locate_start_place_search(dd_string query)
{
	const uint64_t generation = ++locate_state.search_generation;
	/* The places found for the text before are not offered for this one: Enter takes the first listed. */
	df_array_clear(&locate_state.completions);
	locate_state.searching_places = false;
	locate_state.choose_when_found = false;
	if (query.len == 0)
	{
		return;
	}

	df_locate_search_req* req = (df_locate_search_req*)dd_alloc(df_alloc(), sizeof(df_locate_search_req));
	if (req == NULL)
	{
		return;
	}
	memset(req, 0, sizeof *req);
	req->generation = generation;
	(void)df_text_copy(dd_slice_of((uint8_t*)req->query, sizeof req->query), query);
	req->default_location = df_setting()->default_location;

	/* Refused, the request is released: the completions are not updated. */
	locate_state.searching_places = df_async_post_owned(DF_QUEUE_LOCATION, locate_search_worker_task, req,
	                                                    locate_search_req_release) == DD_OK;
}

/* ---- Marker building ----------------------------------------------------------------------------------------- */

typedef struct df_locate_markers_req
{
	uint32_t generation;
	int32_t zoom;
	df_hash excluded; /* df_hash_string_nocase(path) -> 1 */
	df_array markers; /* df_map_marker */
} df_locate_markers_req;

typedef struct df_locate_markers_res
{
	uint32_t generation;
	const df_map_marker_snapshot* snapshot;
	df_array paths; /* dd_string (interned) */
} df_locate_markers_res;

static void markers_res_release(void* block)
{
	df_locate_markers_res* res = (df_locate_markers_res*)block;
	df_map_marker_snapshot_release(res->snapshot);
	df_array_free(&res->paths);
	dd_free(df_alloc(), res, sizeof *res);
}

static void markers_ui_task(void* block)
{
	df_locate_markers_res* res = (df_locate_markers_res*)block;

	if (locate_state.initialized && res->generation == locate_state.marker_generation &&
	    res->generation == locate_state.pending_marker_generation)
	{
		for (size_t i = 0; i < res->paths.count; ++i)
		{
			const dd_string* path = (const dd_string*)df_array_at(&res->paths, i);
			df_locate_marker_item* mi = (df_locate_marker_item*)df_array_push(&locate_state.pending_marker_items);
			if (mi != NULL)
			{
				memset(mi, 0, sizeof *mi);
				mi->path = *path;
				mi->has_item = false;
			}
		}

		marker_items_clear(&locate_state.marker_items);
		locate_state.marker_items = locate_state.pending_marker_items;
		df_array_init(&locate_state.pending_marker_items, sizeof(df_locate_marker_item));
		locate_state.pending_marker_generation = 0;
		df_map_engine_set_marker_snapshot(&locate_state.map.engine, res->snapshot);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
	}

	markers_res_release(res);
}

static void markers_req_release(void* block)
{
	df_locate_markers_req* req = (df_locate_markers_req*)block;
	df_hash_free(&req->excluded);
	df_array_free(&req->markers);
	dd_free(df_alloc(), req, sizeof *req);
}

static void markers_worker_task(void* block)
{
	df_locate_markers_req* req = (df_locate_markers_req*)block;

	df_view_state* vs = df_view_state_instance();
	df_location_matrix_params params = df_location_matrix_params_default();
	params.zoom = req->zoom;

	df_location_matrix matrix;
	df_location_matrix_init(&matrix, &params);
	if (vs->item_index != NULL)
	{
		(void)df_index_state_build_location_matrix(vs->item_index, &params, &req->excluded, &matrix);
	}

	df_locate_markers_res* res = (df_locate_markers_res*)dd_alloc(df_alloc(), sizeof(df_locate_markers_res));
	if (res != NULL)
	{
		res->generation = req->generation;
		df_array_init(&res->paths, sizeof(dd_string));
		(void)df_array_reserve(&res->paths, matrix.cells.count);

		for (size_t i = 0; i < matrix.cells.count; ++i)
		{
			const df_location_matrix_cell* cell = (const df_location_matrix_cell*)df_array_at(&matrix.cells, i);
			dd_string* p = (dd_string*)df_array_push(&res->paths);
			if (p != NULL)
			{
				*p = cell->representative_path;
			}
			df_map_marker* m = (df_map_marker*)df_array_push(&req->markers);
			if (m != NULL)
			{
				m->coordinate = cell->centroid;
				m->count = cell->count;
			}
		}

		res->snapshot = df_map_engine_prepare_marker_snapshot((df_map_marker_view){(const df_map_marker*)req->markers.p,
		                                                                           req->markers.count},
		                                                      req->zoom);

		/* Refused, the result is released: the map keeps its markers, as no result comes. */
		(void)df_ui_post_owned(markers_ui_task, res, markers_res_release);
	}

	df_location_matrix_free(&matrix);
	markers_req_release(req);
}

static void locate_rebuild_markers(void)
{
	LD_CHECK(df_is_ui_thread());
	df_view_state* vs = df_view_state_instance();

	if (df_locate_view_reviews_nearby())
	{
		df_array markers;
		df_array_init(&markers, sizeof(df_map_marker));
		marker_items_clear(&locate_state.marker_items);
		marker_items_clear(&locate_state.pending_marker_items);
		df_hash_clear(&locate_state.thumbnail_requests);

		for (size_t i = 0; i < locate_state.nearby_groups.count; ++i)
		{
			const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups,
			                                                                             i);
			df_map_marker* m = (df_map_marker*)df_array_push(&markers);
			if (m != NULL)
			{
				m->coordinate = g->suggestion.located.coordinate;
				m->count = 1;
			}
			df_locate_marker_item* mi = (df_locate_marker_item*)df_array_push(&locate_state.marker_items);
			if (mi != NULL)
			{
				memset(mi, 0, sizeof *mi);
				mi->path = g->suggestion.located.path;
				mi->has_item = g->has_located;
				if (g->has_located)
				{
					mi->item = g->located;
					if (mi->item.folder != NULL)
					{
						(void)df_index_folder_retain(mi->item.folder);
					}
				}
			}
		}

		++locate_state.marker_generation;
		locate_state.pending_marker_generation = 0;
		df_map_engine_set_markers(&locate_state.map.engine,
		                          (df_map_marker_view){(const df_map_marker*)markers.p, markers.count});
		df_array_free(&markers);
		return;
	}

	df_hash_clear(&locate_state.thumbnail_requests);
	marker_items_clear(&locate_state.pending_marker_items);

	df_locate_markers_req* req = (df_locate_markers_req*)dd_alloc(df_alloc(), sizeof(df_locate_markers_req));
	if (req == NULL)
	{
		return;
	}
	req->generation = ++locate_state.marker_generation;
	req->zoom = df_map_engine_zoom_level(&locate_state.map.engine);
	df_hash_init(&req->excluded);
	df_array_init(&req->markers, sizeof(df_map_marker));

	uint8_t path_buf[DF_PATH_CAP];
	for (size_t i = 0; i < vs->selected.items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&vs->selected.items, i);
		const dd_string p = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
		if (p.len > 0)
		{
			(void)df_hash_put(&req->excluded, df_hash_string_nocase(p), 1);
		}
	}

	for (size_t i = 0; i < vs->search_items.items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&vs->search_items.items, i);
		if (!df_item_has_gps(item))
		{
			continue;
		}
		const df_item_metadata* md = df_item_metadata_of(item);
		if (md == NULL || !df_gps_is_valid(md->coordinate))
		{
			continue;
		}
		const dd_string p = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
		const uint64_t h = df_hash_string_nocase(p);
		if (p.len > 0 && !df_hash_get(&req->excluded, h, NULL))
		{
			(void)df_hash_put(&req->excluded, h, 1);
			df_locate_marker_item* mi = (df_locate_marker_item*)df_array_push(&locate_state.pending_marker_items);
			if (mi != NULL)
			{
				mi->path = df_intern(p);
				mi->item = *item;
				mi->has_item = true;
				if (mi->item.folder != NULL)
				{
					(void)df_index_folder_retain(mi->item.folder);
				}
			}
			df_map_marker* m = (df_map_marker*)df_array_push(&req->markers);
			if (m != NULL)
			{
				m->coordinate = md->coordinate;
				m->count = 1;
			}
		}
	}

	locate_state.pending_marker_generation = req->generation;
	/* Refused, the request is released: the map keeps its markers, as no result comes. */
	(void)df_async_post_owned(DF_QUEUE_QUERY, markers_worker_task, req, markers_req_release);
}

/* ---- Default location & refresh ------------------------------------------------------------------------------ */

static void locate_select_default_location(void)
{
	df_view_state* vs = df_view_state_instance();
	df_item* target = df_listing_find(&vs->listing, vs->focus_key);
	if (target == NULL || (target->ui_state & UI_ITEM_SELECTED) == 0)
	{
		target = df_view_state_first_selected(vs).item;
	}

	df_gps initial_loc = df_gps_empty();
	if (target != NULL && df_item_has_gps(target))
	{
		const df_item_metadata* md = df_item_metadata_of(target);
		if (md != NULL && df_gps_is_valid(md->coordinate))
		{
			initial_loc = md->coordinate;
		}
	}

	if (!df_gps_is_valid(initial_loc) && target != NULL && target->media_created != 0)
	{
		const int64_t target_date = target->media_created;
		int64_t closest_delta = INT64_MAX;
		for (size_t i = 0; i < vs->search_items.items.count; ++i)
		{
			const df_item* item = (const df_item*)df_array_at(&vs->search_items.items, i);
			if (item->key != target->key && df_item_has_gps(item) && item->media_created != 0)
			{
				const df_item_metadata* md = df_item_metadata_of(item);
				if (md != NULL && df_gps_is_valid(md->coordinate))
				{
					const int64_t diff = item->media_created - target_date;
					const int64_t delta = diff < 0 ? -diff : diff;
					if (delta < closest_delta)
					{
						closest_delta = delta;
						initial_loc = md->coordinate;
					}
				}
			}
		}
	}

	if (!df_gps_is_valid(initial_loc))
	{
		initial_loc = df_setting()->default_location;
	}
	if (!df_gps_is_valid(initial_loc))
	{
		initial_loc = df_gps_make(48.8566, 2.3522);
	}

	locate_supersede_place_search();
	locate_clear_resolved_place();
	locate_state.location.latitude = initial_loc.latitude;
	locate_state.location.longitude = initial_loc.longitude;
	df_map_view_set_location(&locate_state.map, initial_loc);
	locate_request_reverse_geocode(initial_loc);
	locate_refresh(vs);
}

/* ---- Nearby review logic ------------------------------------------------------------------------------------- */

static dd_string nearby_place_name(df_location_cache* locations, df_gps coordinate, dd_slice_u8 out)
{
	if (locations != NULL)
	{
		const df_located_place attributed = df_location_cache_find_attributed(locations, coordinate.latitude,
		                                                                      coordinate.longitude, NULL);
		uint8_t name_buf[DF_NAME_CAP];
		const dd_string name = df_qualified_name(&attributed.place, dd_slice_of(name_buf, sizeof name_buf));
		if (name.len > 0)
		{
			if (attributed.attribution == DF_LOCATION_ATTR_AT)
			{
				return df_text_copy(out, name);
			}
			if (attributed.attribution == DF_LOCATION_ATTR_NEAR)
			{
				return df_format1(df_tt(DF_T_LOCATION_NEAR_FMT), name, out);
			}
		}
		if (attributed.attribution == DF_LOCATION_ATTR_REMOTE)
		{
			const dd_string b = df_bearing_descriptor(&attributed, out);
			if (b.len > 0)
			{
				return b;
			}
		}
	}

	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	const int n = snprintf((char*)out.p, out.len, "%.5f %.5f", coordinate.latitude, coordinate.longitude);
	const size_t len = n > 0 ? ((size_t)n < out.len ? (size_t)n : out.len - 1) : 0;
	out.p[len] = 0;
	return dd_string_make(out.p, len);
}

static dd_string nearby_caption(const df_locate_nearby_group* group, dd_slice_u8 out)
{
	int64_t widest = 0;
	for (size_t i = 0; i < group->suggestion.items.count; ++i)
	{
		const df_unplaced_item* item = (const df_unplaced_item*)df_array_at(&group->suggestion.items, i);
		const int64_t abs_gap = item->gap_s < 0 ? -item->gap_s : item->gap_s;
		if (abs_gap > widest)
		{
			widest = abs_gap;
		}
	}
	const int64_t minutes = (widest + 59) / 60 > 1 ? (widest + 59) / 60 : 1;

	uint8_t count_buf[128];
	uint8_t mins_buf[128];
	const dd_string count_str = df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)group->items.count, 0,
	                                             dd_slice_of(count_buf, sizeof count_buf));
	const dd_string mins_str = df_format_plural(DF_P_FACES_MINUTES_FMT, minutes, 0,
	                                            dd_slice_of(mins_buf, sizeof mins_buf));
	return df_format2(df_tt(DF_T_LOCATE_NEARBY_GROUP_FMT), count_str, mins_str, out);
}

static dd_string nearby_status_text(dd_slice_u8 out)
{
	if (locate_state.nearby == DF_LOCATE_NEARBY_FINDING)
	{
		return df_text_copy(out, df_tt(DF_T_SEARCHING_TEXT));
	}

	int64_t ticked = 0;
	dd_string first = df_string_empty();
	for (size_t i = 0; i < locate_state.nearby_groups.count; ++i)
	{
		const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups, i);
		if (!g->ticked)
		{
			continue;
		}
		for (size_t j = 0; j < g->items.count; ++j)
		{
			const df_item* item = (const df_item*)df_array_at(&g->items, j);
			if (ticked == 0)
			{
				first = item->name;
			}
			++ticked;
		}
	}

	if (ticked > 0)
	{
		return df_format_plural_named(DF_P_BE_UPDATED_FMT, first, ticked, 0, 0, out);
	}
	if (locate_state.nearby_groups.count == 0 && locate_state.nearby_reading)
	{
		return df_text_copy(out, df_tt(DF_T_EXPLORE_READING));
	}
	return df_format_plural(DF_P_LOCATE_NEARBY_GROUPS_FMT, (int64_t)locate_state.nearby_groups.count, 0, out);
}

static void locate_sync_nearby_rows_ui(void)
{
	const size_t count = df_min_size(locate_state.nearby_groups.count, DF_LOCATE_MAX_NEARBY_GROUPS);
	locate_state.block.nearby_repeat.count = (uint32_t)count;
	locate_state.block.nearby_all.value = locate_state.nearby_all ? UI_CHECK_ON : UI_CHECK_OFF;

	for (size_t i = 0; i < count; ++i)
	{
		const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups, i);
		df_locate_nearby_row* row = &locate_state.block.nearby_rows[i];
		row->check.value = g->ticked ? UI_CHECK_ON : UI_CHECK_OFF;
		row->photos_canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_SNAPSHOT;

		char date_buf[64];
		const txt_day d = txt_date_to_day((txt_date){(uint64_t)g->suggestion.located.created});
		(void)snprintf(date_buf, sizeof date_buf, "%04d-%02d-%02d %02d:%02d", d.year, d.month, d.day, d.hour, d.minute);
		const dd_slice_u8 label = dd_slice_of((uint8_t*)row->label, sizeof row->label);
		const dd_string place = df_cs(g->place);
		const dd_string separator = DD_STR(" \xC2\xB7 ");
		if (df_text_copy(label, place).len == place.len &&
		    df_text_append(label, separator).len == place.len + separator.len)
		{
			(void)df_text_append(label, df_cs(date_buf));
		}
		(void)nearby_caption(g, dd_slice_of((uint8_t*)row->caption, sizeof row->caption));
	}

	/* Note & undo note */
	char said[DF_LINE_CAP];
	said[0] = 0;
	if (locate_state.nearby == DF_LOCATE_NEARBY_FINDING)
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)said, sizeof said), df_tt(DF_T_SEARCHING_TEXT));
	}
	else
	{
		if (locate_state.nearby_more > 0)
		{
			(void)df_format_plural(DF_P_LOCATE_NEARBY_MORE_FMT, (int64_t)locate_state.nearby_more, 0,
			                       dd_slice_of((uint8_t*)said, sizeof said));
		}
		if (locate_state.nearby_reading)
		{
			if (said[0] != 0)
			{
				(void)df_text_append(dd_slice_of((uint8_t*)said, sizeof said), df_cs("\n"));
			}
			(void)df_text_append(dd_slice_of((uint8_t*)said, sizeof said), df_tt(DF_T_EXPLORE_READING));
		}
		else if (locate_state.nearby_groups.count == 0 && !df_locate_view_can_undo_nearby())
		{
			(void)df_text_copy(dd_slice_of((uint8_t*)said, sizeof said), df_tt(DF_T_LOCATE_NEARBY_NONE));
		}
	}

	(void)df_text_copy(dd_slice_of((uint8_t*)locate_state.block.nearby_note_buf,
	                               sizeof locate_state.block.nearby_note_buf),
	                   df_cs(said));

	if (ui_view_shown(&locate_state.block.view))
	{
		ui_show(&locate_state.block.view, DF_LOCATE_ID_NEARBY_NOTE, said[0] != 0);
		ui_show(&locate_state.block.view, DF_LOCATE_ID_NEARBY_UNDO_NOTE, df_locate_view_can_undo_nearby());
		ui_show(&locate_state.block.view, DF_LOCATE_ID_NEARBY_ALL, count > 0);
		ui_update(&locate_state.block.view, DF_LOCATE_ID_NEARBY_ALL);
		ui_update(&locate_state.block.view, DF_LOCATE_ID_NEARBY_REPEAT);
	}
}

typedef struct df_find_nearby_req
{
	uint64_t generation;
	df_array scope; /* df_locate_nearby_scope_entry */
	df_hash placed; /* df_hash_string_nocase(path) -> 1 */
} df_find_nearby_req;

typedef struct df_find_nearby_res
{
	uint64_t generation;
	df_array groups; /* df_location_suggestion */
	df_array places; /* df_locate_place_name */
	bool reading;
} df_find_nearby_res;

typedef struct df_locate_place_name
{
	char text[DF_NAME_CAP];
} df_locate_place_name;

/* A search that lost its request or result on the way - a queue refused it, or it could not be made - ends having found
   nothing. Left Searching, the review could neither run nor search again until it was closed. */
static void find_nearby_lost_ui(dd_view_u8 payload)
{
	uint64_t generation = 0;
	if (payload.len != sizeof generation)
	{
		return;
	}
	memcpy(&generation, payload.p, sizeof generation);
	if (!locate_state.initialized || generation != locate_state.nearby_generation ||
	    locate_state.nearby != DF_LOCATE_NEARBY_FINDING)
	{
		return;
	}
	nearby_groups_clear(&locate_state.nearby_groups);
	locate_state.nearby = DF_LOCATE_NEARBY_SHOWN;
	locate_state.nearby_reading = false;
	locate_state.nearby_more = 0;
	locate_state.nearby_all = false;
	locate_state.nearby_shown = 0;
	locate_rebuild_markers();
	locate_sync_nearby_rows_ui();
	locate_refresh(df_view_state_instance());
}

/* From any thread. */
static void find_nearby_post_lost(uint64_t generation)
{
	/* plain data: undelivered only with the window gone */
	(void)df_ui_post(find_nearby_lost_ui, DF_PAYLOAD(generation));
}

static void find_nearby_res_free(df_find_nearby_res* res)
{
	for (size_t i = 0; i < res->groups.count; ++i)
	{
		df_location_suggestion_free((df_location_suggestion*)df_array_at(&res->groups, i));
	}
	df_array_free(&res->groups);
	df_array_free(&res->places);
	dd_free(df_alloc(), res, sizeof *res);
}

/* For a result no task will take. */
static void find_nearby_res_release(void* block)
{
	df_find_nearby_res* res = (df_find_nearby_res*)block;
	find_nearby_post_lost(res->generation);
	find_nearby_res_free(res);
}

static void find_nearby_ui_task(void* block)
{
	df_find_nearby_res* res = (df_find_nearby_res*)block;

	if (locate_state.initialized && res->generation == locate_state.nearby_generation &&
	    df_locate_view_reviews_nearby())
	{
		size_t count = res->groups.count;
		locate_state.nearby_more = count > DF_LOCATE_MAX_NEARBY_GROUPS ? count - DF_LOCATE_MAX_NEARBY_GROUPS : 0;
		if (count > DF_LOCATE_MAX_NEARBY_GROUPS)
		{
			count = DF_LOCATE_MAX_NEARBY_GROUPS;
		}

		df_view_state* vs = df_view_state_instance();
		df_array listed;
		df_array_init(&listed, sizeof(df_item));
		const dd_status listed_status = df_view_state_existing_items(vs, &listed);
		if (listed_status != DD_OK)
		{
			df_log(df_cs("locate existing items"), dd_status_name(listed_status));
		}

		nearby_groups_clear(&locate_state.nearby_groups);

		for (size_t i = 0; i < count; ++i)
		{
			df_location_suggestion* sug = (df_location_suggestion*)df_array_at(&res->groups, i);
			df_locate_nearby_group* g = (df_locate_nearby_group*)df_array_push(&locate_state.nearby_groups);
			if (g == NULL)
			{
				continue;
			}
			memset(g, 0, sizeof *g);
			g->suggestion = *sug;
			/* Transfer ownership of sug->items */
			df_location_suggestion_init(sug);

			if (i < res->places.count)
			{
				const df_locate_place_name* pn = (const df_locate_place_name*)df_array_at(&res->places, i);
				(void)df_text_copy(dd_slice_of((uint8_t*)g->place, sizeof g->place), df_cs(pn->text));
			}

			df_array_init(&g->items, sizeof(df_item));

			/* Resolve located item from listing or index */
			uint8_t pbuf[DF_PATH_CAP];
			for (size_t k = 0; k < listed.count; ++k)
			{
				const df_item* li = (const df_item*)df_array_at(&listed, k);
				const dd_string lp = df_item_path(li, dd_slice_of(pbuf, sizeof pbuf));
				if (df_text_ieq(lp, g->suggestion.located.path))
				{
					g->located = *li;
					g->has_located = true;
					if (g->located.folder != NULL)
					{
						(void)df_index_folder_retain(g->located.folder);
					}
					break;
				}
			}

			for (size_t j = 0; j < g->suggestion.items.count; ++j)
			{
				const df_unplaced_item* ui = (const df_unplaced_item*)df_array_at(&g->suggestion.items, j);
				df_item* dst = (df_item*)df_array_push(&g->items);
				if (dst == NULL)
				{
					continue;
				}
				memset(dst, 0, sizeof *dst);
				dst->key = df_item_key(ui->path);
				dst->name = sys_path_file_name(ui->path);
				dst->ft = df_files_file_type_from_name(ui->path);
				for (size_t k = 0; k < listed.count; ++k)
				{
					const df_item* li = (const df_item*)df_array_at(&listed, k);
					const dd_string lp = df_item_path(li, dd_slice_of(pbuf, sizeof pbuf));
					if (df_text_ieq(lp, ui->path))
					{
						*dst = *li;
						if (dst->folder != NULL)
						{
							(void)df_index_folder_retain(dst->folder);
						}
						break;
					}
				}
			}
		}

		df_array_free(&listed);

		locate_state.nearby = DF_LOCATE_NEARBY_SHOWN;
		locate_state.nearby_reading = res->reading;
		locate_state.nearby_all = false;
		locate_state.nearby_shown = 0;
		locate_rebuild_markers();
		if (locate_state.nearby_groups.count > 0)
		{
			const df_locate_nearby_group* first = (const df_locate_nearby_group*)
				df_array_at(&locate_state.nearby_groups, 0);
			df_map_view_set_location(&locate_state.map, first->suggestion.located.coordinate);
		}
		locate_sync_nearby_rows_ui();
		locate_refresh(vs);
	}

	find_nearby_res_free(res);
}

static void find_nearby_location_task(void* block)
{
	df_find_nearby_res* res = (df_find_nearby_res*)block;

	const df_view_state* vs = df_view_state_instance();
	df_location_cache* locations = (vs != NULL && vs->item_index != NULL) ? vs->item_index->locations : NULL;
	(void)df_array_reserve(&res->places, res->groups.count);
	for (size_t i = 0; i < res->groups.count; ++i)
	{
		const df_location_suggestion* g = (const df_location_suggestion*)df_array_at(&res->groups, i);
		df_locate_place_name* pn = (df_locate_place_name*)df_array_push(&res->places);
		if (pn != NULL)
		{
			memset(pn, 0, sizeof *pn);
			(void)nearby_place_name(locations, g->located.coordinate, dd_slice_of((uint8_t*)pn->text, sizeof pn->text));
		}
	}

	/* Refused, the release ends the search having found nothing. */
	(void)df_ui_post_owned(find_nearby_ui_task, res, find_nearby_res_release);
}

static void find_nearby_req_free(df_find_nearby_req* req)
{
	df_array_free(&req->scope);
	df_hash_free(&req->placed);
	dd_free(df_alloc(), req, sizeof *req);
}

/* For a request no task will take. */
static void find_nearby_req_release(void* block)
{
	df_find_nearby_req* req = (df_find_nearby_req*)block;
	find_nearby_post_lost(req->generation);
	find_nearby_req_free(req);
}

static void find_nearby_query_task(void* block)
{
	df_find_nearby_req* req = (df_find_nearby_req*)block;

	df_view_state* vs = df_view_state_instance();
	df_index_state* index = vs->item_index;

	df_array given;
	df_array_init(&given, sizeof(df_nearby_item));
	(void)df_array_reserve(&given, req->scope.count);

	for (size_t i = 0; i < req->scope.count; ++i)
	{
		const df_locate_nearby_scope_entry* sc = (const df_locate_nearby_scope_entry*)df_array_at(&req->scope, i);
		/* The index may still show the old coordinates until the rescan finishes. */
		if (df_hash_get(&req->placed, df_hash_string_nocase(sc->path), NULL))
		{
			continue;
		}
		df_index_file file;
		memset(&file, 0, sizeof file);
		if (index != NULL && df_index_state_find_item(index, sc->path, &file) && file.has_metadata)
		{
			df_nearby_item* ni = (df_nearby_item*)df_array_push(&given);
			if (ni != NULL)
			{
				ni->path = sc->path;
				ni->created = df_item_metadata_created(&file.metadata);
				ni->coordinate = file.metadata.coordinate;
				ni->can_place = sc->can_place;
			}
		}
	}

	bool reading = false;
	df_array dated;
	df_array_init(&dated, sizeof(df_dated_location));
	if (index != NULL)
	{
		reading = !df_index_state_is_init_complete(index) || sys_atomic_load_u32(&index->scanning_items) != 0 ||
		          sys_atomic_load_u32(&index->indexing) != 0;
		(void)df_index_state_dated_locations(index, &dated);
	}

	df_find_nearby_res* res = (df_find_nearby_res*)dd_alloc(df_alloc(), sizeof(df_find_nearby_res));
	if (res != NULL)
	{
		res->generation = req->generation;
		res->reading = reading;
		df_array_init(&res->groups, sizeof(df_location_suggestion));
		df_array_init(&res->places, sizeof(df_locate_place_name));
		(void)df_suggest_nearby_places(&given, &dated, &req->placed, DF_NEARBY_PLACE_GAP_S, &res->groups);

		/* Refused, the release ends the search having found nothing. */
		(void)df_async_post_owned(DF_QUEUE_LOCATION, find_nearby_location_task, res, find_nearby_res_release);
	}
	else
	{
		find_nearby_post_lost(req->generation);
	}

	df_array_free(&dated);
	df_array_free(&given);
	find_nearby_req_free(req);
}

static void locate_find_nearby(void)
{
	locate_state.nearby = DF_LOCATE_NEARBY_FINDING;
	const uint64_t generation = ++locate_state.nearby_generation;

	df_find_nearby_req* req = (df_find_nearby_req*)dd_alloc(df_alloc(), sizeof(df_find_nearby_req));
	if (req == NULL)
	{
		find_nearby_post_lost(generation);
		return;
	}
	req->generation = generation;
	df_array_init(&req->scope, sizeof(df_locate_nearby_scope_entry));
	(void)df_array_copy(&req->scope, &locate_state.nearby_scope);
	df_hash_init(&req->placed);
	size_t cursor = 0;
	uint64_t k = 0;
	uint64_t v = 0;
	while (df_hash_next(&locate_state.nearby_placed, &cursor, &k, &v))
	{
		(void)df_hash_put(&req->placed, k, v);
	}

	/* Refused, the release ends the search having found nothing. */
	(void)df_async_post_owned(DF_QUEUE_QUERY, find_nearby_query_task, req, find_nearby_req_release);
}

static void locate_open_nearby_review(void)
{
	locate_state.nearby_pending = 0;
	locate_supersede_place_search();
	++locate_state.geocode_request_id;
	locate_state.nearby = DF_LOCATE_NEARBY_FINDING;
	nearby_groups_clear(&locate_state.nearby_groups);
	locate_state.nearby_reading = false;
	locate_state.nearby_more = 0;
	locate_state.nearby_all = false;
	locate_state.nearby_shown = 0;
	locate_state.block.panel_switch.shown = 1;
	if (ui_view_shown(&locate_state.block.view))
	{
		ui_update(&locate_state.block.view, DF_LOCATE_ID_PANEL_SWITCH);
	}
	df_map_engine_show_crosshair(&locate_state.map.engine, false);
	locate_rebuild_markers();
	locate_find_nearby();
	locate_sync_nearby_rows_ui();
	locate_refresh(df_view_state_instance());
}

static void locate_show_nearby_group(size_t index, bool scroll)
{
	if (index >= locate_state.nearby_groups.count)
	{
		return;
	}
	locate_state.nearby_shown = index;
	const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups, index);
	df_map_view_set_location(&locate_state.map, g->suggestion.located.coordinate);

	if (scroll && ui_view_shown(&locate_state.block.view) && index < DF_LOCATE_MAX_NEARBY_GROUPS)
	{
		ui_reveal(&locate_state.block.view, DF_LOCATE_ID_NEARBY_REPEAT, (uint64_t)index);
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

bool df_locate_offers(const df_item* item)
{
	if (item == NULL)
	{
		return false;
	}
	return df_can_edit_metadata_of(item) && !(df_setting()->locate_only_without_location && df_item_has_gps(item));
}

const struct df_bulk_change* df_nearby_places_change(df_location_suggestion_view groups)
{
	df_bulk_change* change = df_bulk_change_make(DF_ICON_LOCATION, df_tt(DF_T_LOCATE_NEARBY), DF_VIEW_TYPE_LOCATE);
	if (change == NULL)
	{
		return NULL;
	}

	const dd_allocator* alloc = df_alloc();
	df_metadata_edits* edits = dd_alloc(alloc, sizeof *edits);
	if (edits == NULL)
	{
		df_log(df_cs("df_nearby_places_change"), dd_status_name(DD_NO_MEMORY));
		df_bulk_change_release(change);
		return NULL;
	}

	df_metadata_edits_init(edits);
	edits->remove_location_coordinate = true;
	const df_shared_metadata_edits* shared_undo = df_shared_metadata_edits_make(edits);
	dd_status status = shared_undo != NULL ? DD_OK : DD_NO_MEMORY;

	for (size_t i = 0; i < groups.len && status == DD_OK; ++i)
	{
		const df_location_suggestion* g = &groups.p[i];
		edits->remove_location_coordinate = false;
		edits->has_location_coordinate = true;
		edits->location_coordinate = g->located.coordinate;
		const df_shared_metadata_edits* shared_placed = df_shared_metadata_edits_make(edits);
		if (shared_placed == NULL)
		{
			status = DD_NO_MEMORY;
			break;
		}

		for (size_t j = 0; j < g->items.count && status == DD_OK; ++j)
		{
			const df_unplaced_item* item = (const df_unplaced_item*)df_array_at(&g->items, j);
			status = df_bulk_change_add_item(change, item->path, shared_placed, shared_undo);
		}
		df_shared_metadata_edits_release(shared_placed);
	}
	df_shared_metadata_edits_release(shared_undo);
	df_metadata_edits_free(edits);
	dd_free(alloc, edits, sizeof *edits);

	if (status != DD_OK)
	{
		df_log(df_cs("df_nearby_places_change"), dd_status_name(status));
		df_bulk_change_release(change);
		return NULL;
	}
	return change;
}

static const df_item* placement_target(const df_view_state* vs, size_t index)
{
	const df_item* item = df_listing_find(&vs->listing, df_item_set_at(&vs->selected, index)->key);
	return df_locate_offers(item) ? item : NULL;
}

bool df_locate_view_can_run(void)
{
	locate_ensure_init();
	if (locate_state.pending != NULL || locate_state.nearby_pending != 0)
	{
		return false;
	}
	if (df_locate_view_reviews_nearby())
	{
		if (locate_state.nearby != DF_LOCATE_NEARBY_SHOWN)
		{
			return false;
		}
		for (size_t i = 0; i < locate_state.nearby_groups.count; ++i)
		{
			const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups,
			                                                                             i);
			if (g->ticked && g->items.count > 0)
			{
				return true;
			}
		}
		return false;
	}

	const df_view_state* vs = df_view_state_instance();
	const df_gps gps = df_gps_make(locate_state.location.latitude, locate_state.location.longitude);
	if (df_gps_is_valid(gps))
	{
		for (size_t i = 0; i < vs->selected.items.count; ++i)
		{
			if (placement_target(vs, i) != NULL)
			{
				return true;
			}
		}
	}
	return false;
}

bool df_locate_view_can_run_and_step(void)
{
	return !df_locate_view_reviews_nearby() && df_locate_view_can_run();
}

bool df_locate_view_reviews_nearby(void)
{
	return locate_state.initialized && locate_state.nearby != DF_LOCATE_NEARBY_CLOSED;
}

bool df_locate_view_can_undo_nearby(void)
{
	const df_view_state* vs = df_view_state_instance();
	return df_locate_view_reviews_nearby() && locate_state.nearby_pending == 0 && locate_state.nearby_made != 0 &&
	       vs->bulk_change != NULL && vs->bulk_change->view == DF_VIEW_TYPE_LOCATE &&
	       vs->bulk_change->id == locate_state.nearby_made;
}

static void nearby_finished(uint64_t generation, uint64_t id, bool undo, dd_view_string written, dd_view_string skipped)
{
	if (!df_locate_view_reviews_nearby() || generation != locate_state.nearby_pending)
	{
		return;
	}
	locate_state.nearby_pending = 0;
	df_view_state* vs = df_view_state_instance();
	if (vs->bulk_change != NULL && vs->bulk_change->id == id)
	{
		locate_state.nearby_made = id;
	}
	else if (undo && locate_state.nearby_made == id)
	{
		locate_state.nearby_made = 0;
	}
	for (size_t i = 0; i < written.len; ++i)
	{
		const uint64_t key = df_hash_string_nocase(written.p[i]);
		if (undo)
		{
			(void)df_hash_remove(&locate_state.nearby_placed, key);
		}
		else
		{
			(void)df_hash_put(&locate_state.nearby_placed, key, 1);
		}
	}
	if (written.len != 0 || skipped.len != 0)
	{
		locate_find_nearby();
	}
	locate_refresh(vs);
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
}

static bool nearby_submit(const df_bulk_change* change, const df_item_set* items, dd_status status)
{
	df_view_state* vs = df_view_state_instance();
	const dd_string title = df_tt(DF_T_LOCATE_NEARBY);
	const size_t count = items != NULL ? df_item_set_count(items) : vs->bulk_change->items.count;
	df_command_status* progress = status == DD_OK ? df_command_status_create(DF_ICON_LOCATION, title, count,
	                                                                         df_string_empty(), NULL, NULL)
	                                              : NULL;
	if (progress == NULL)
	{
		const dd_string error = dd_status_name(status == DD_OK ? DD_NO_MEMORY : status);
		if (df_dialog_message(DF_ICON_LOCATION, title, error, NULL, NULL) != DD_OK)
		{
			df_log(title, error);
		}
		return false;
	}
	/* A reset can recreate the view before an earlier write returns. */
	static uint64_t generation;
	locate_state.nearby_pending = ++generation;
	const df_bulk_completion completion = {generation, nearby_finished};
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	df_results results = df_command_status_results(progress);
	results.sink.show_errors = NULL;
	bool started = true;
	if (items != NULL)
	{
		started = df_view_state_run_bulk_change(vs, &results, change, items, completion) != 0;
	}
	else
	{
		df_view_state_undo_bulk_change(vs, &results, completion);
	}
	df_command_status_release(progress);
	return started;
}

static bool locate_run_nearby(void)
{
	if (!df_locate_view_can_run())
	{
		return false;
	}

	df_array ticked;
	df_array_init(&ticked, sizeof(df_location_suggestion));
	dd_status status = df_array_reserve(&ticked, locate_state.nearby_groups.count);
	for (size_t i = 0; status == DD_OK && i < locate_state.nearby_groups.count; ++i)
	{
		const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups, i);
		if (g->ticked)
		{
			df_location_suggestion* s = (df_location_suggestion*)df_array_push(&ticked);
			if (s != NULL)
			{
				*s = g->suggestion;
			}
		}
	}

	const df_bulk_change* change = status == DD_OK
	                                   ? df_nearby_places_change(
											 (df_location_suggestion_view){(const df_location_suggestion*)ticked.p,
	                                                                       ticked.count})
	                                   : NULL;
	df_array_free(&ticked);
	df_item_set items;
	df_item_set_init(&items);
	if (status == DD_OK)
	{
		status = change != NULL ? df_view_state_bulk_change_items(df_view_state_instance(), change, &items)
		                        : DD_NO_MEMORY;
	}
	const bool started = nearby_submit(change, &items, status);
	df_item_set_free(&items);
	df_bulk_change_release(change);
	return started;
}

static bool locate_offers_cb(void* ctx, const df_item* item)
{
	(void)ctx;
	return df_locate_offers(item) &&
	       !(df_setting()->locate_only_without_location && (item->ui_state & UI_ITEM_SELECTED) != 0);
}

static bool placement_edits(void* ctx, dd_string path, df_item_edits* out)
{
	(void)path;
	const df_placement* run = ctx;
	out->metadata.has_location_coordinate = true;
	out->metadata.location_coordinate = run->coordinate;
	return true;
}

static void placement_finished(void* ctx, dd_view_string written, dd_view_string skipped)
{
	df_placement* run = ctx;
	df_view_state* vs = run->detach.state;
	if (locate_state.pending == run)
	{
		locate_state.pending = NULL;
		if (run->step && written.len == run->count && skipped.len == 0 && locate_state.active &&
		    vs->view_mode == DF_VIEW_TYPE_LOCATE && !df_locate_view_reviews_nearby() &&
		    vs->selection_generation == run->selection_generation && vs->focus_key == run->focus_key)
		{
			const df_item* item = df_view_state_next_item_where(vs, run->forward, true, locate_offers_cb, NULL);
			if (item != NULL && item->key != vs->focus_key)
			{
				df_detach_file_handles_keep_display_closed(&run->detach);
				df_view_state_select_item(vs, item->key, false, false, false);
			}
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	}
	/* A still has no player to reopen. The reopen path would clear the selection on a missing file. */
	if (!vs->detached_display_is_playable)
	{
		df_detach_file_handles_keep_display_closed(&run->detach);
	}
	df_detach_file_handles_end(&run->detach);
	dd_free(df_alloc(), run, sizeof *run);
}

static bool locate_run_placement(bool step, bool forward)
{
	if (!df_locate_view_can_run_and_step())
	{
		return false;
	}

	df_view_state* vs = df_view_state_instance();
	const dd_string title = df_tt(DF_T_COMMAND_LOCATE);
	df_item_set targets;
	df_item_set_init(&targets);
	dd_status status = DD_OK;
	for (size_t i = 0; i < vs->selected.items.count && status == DD_OK; ++i)
	{
		const df_item* item = placement_target(vs, i);
		if (item != NULL)
		{
			status = df_item_set_add(&targets, item);
		}
	}
	df_placement* run = status == DD_OK ? dd_alloc(df_alloc(), sizeof *run) : NULL;
	df_command_status* progress = run != NULL ? df_command_status_create(DF_ICON_LOCATION, title, targets.items.count,
	                                                                     df_string_empty(), NULL, NULL)
	                                          : NULL;
	if (progress == NULL)
	{
		df_item_set_free(&targets);
		dd_free(df_alloc(), run, sizeof *run);
		const dd_string error = dd_status_name(status == DD_OK ? DD_NO_MEMORY : status);
		if (df_dialog_message(DF_ICON_LOCATION, title, error, NULL, NULL) != DD_OK)
		{
			df_log(title, error);
		}
		return false;
	}
	*run = (df_placement){.coordinate = df_gps_make(locate_state.location.latitude, locate_state.location.longitude),
	                      .focus_key = vs->focus_key,
	                      .selection_generation = vs->selection_generation,
	                      .count = targets.items.count,
	                      .step = step,
	                      .forward = forward};
	locate_state.pending = run;
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	df_detach_file_handles_begin(&run->detach, vs);

	if (locate_state.location.id != 0)
	{
		char id_buf[32];
		const int n = snprintf(id_buf, sizeof id_buf, "%u", locate_state.location.id);
		if (n > 0)
		{
			df_recent_state_add(&vs->recent_locations, df_intern(dd_string_make((const uint8_t*)id_buf, (size_t)n)));
		}
	}

	df_batch_edit_spec spec = {.ctx = run,
	                           .make_edits = placement_edits,
	                           .finished = placement_finished,
	                           .process_type = DF_PROCESS_CAN_SAVE_METADATA,
	                           .change_icon = DF_ICON_LOCATION};
	spec.encode_params.jpeg_save_quality = df_setting()->jpeg_save_quality;
	(void)df_text_copy(dd_slice_of(spec.change_title, sizeof spec.change_title), title);
	df_results results = df_command_status_results(progress);
	/* Abort already displays the failure. A second completion would replace its diagnostic. */
	results.sink.show_errors = NULL;
	df_view_state_modify_items_batch(vs, &results, &targets, &spec);
	df_command_status_release(progress);
	df_item_set_free(&targets);
	return true;
}

bool df_locate_view_run(void)
{
	locate_ensure_init();
	if (df_locate_view_reviews_nearby())
	{
		return locate_run_nearby();
	}
	return locate_run_placement(false, false);
}

void df_locate_view_run_and_next(bool forward)
{
	(void)locate_run_placement(true, forward);
}

void df_locate_view_review_nearby(void)
{
	locate_ensure_init();
	df_view_state* vs = df_view_state_instance();
	df_array_clear(&locate_state.nearby_scope);

	uint8_t path_buf[DF_PATH_CAP];
	for (size_t i = 0; i < vs->selected.items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&vs->selected.items, i);
		if (df_item_is_folder(item))
		{
			continue;
		}
		const bool can_place = df_can_edit_metadata_of(item);
		if (can_place || df_item_has_gps(item))
		{
			const dd_string p = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
			if (p.len > 0)
			{
				df_locate_nearby_scope_entry* sc = (df_locate_nearby_scope_entry*)df_array_push(
					&locate_state.nearby_scope);
				if (sc != NULL)
				{
					sc->path = df_intern(p);
					sc->can_place = can_place;
				}
			}
		}
	}

	df_hash_clear(&locate_state.nearby_placed);
	locate_state.nearby_made = 0;
	locate_open_nearby_review();
}

void df_locate_view_review_nearby_undo(void)
{
	locate_ensure_init();
	const df_view_state* vs = df_view_state_instance();
	if (vs->bulk_change == NULL || vs->bulk_change->view != DF_VIEW_TYPE_LOCATE)
	{
		return;
	}

	df_array_clear(&locate_state.nearby_scope);
	df_hash_clear(&locate_state.nearby_placed);

	for (size_t i = 0; i < vs->bulk_change->items.count; ++i)
	{
		const df_bulk_change_item* bi = (const df_bulk_change_item*)df_array_at(&vs->bulk_change->items, i);
		df_locate_nearby_scope_entry* sc = (df_locate_nearby_scope_entry*)df_array_push(&locate_state.nearby_scope);
		if (sc != NULL)
		{
			sc->path = bi->path;
			sc->can_place = true;
		}
		(void)df_hash_put(&locate_state.nearby_placed, df_hash_string_nocase(bi->path), 1);
	}

	locate_state.nearby_made = vs->bulk_change->id;
	locate_open_nearby_review();
}

void df_locate_view_close_nearby_review(void)
{
	if (!df_locate_view_reviews_nearby())
	{
		return;
	}
	locate_state.nearby = DF_LOCATE_NEARBY_CLOSED;
	locate_state.nearby_pending = 0;
	df_array_clear(&locate_state.nearby_scope);
	nearby_groups_clear(&locate_state.nearby_groups);
	df_hash_clear(&locate_state.nearby_placed);
	locate_state.nearby_more = 0;
	locate_state.nearby_made = 0;
	++locate_state.nearby_generation;

	locate_state.block.panel_switch.shown = 0;
	if (ui_view_shown(&locate_state.block.view))
	{
		ui_update(&locate_state.block.view, DF_LOCATE_ID_PANEL_SWITCH);
	}
	df_map_engine_show_crosshair(&locate_state.map.engine, true);
	locate_rebuild_markers();
	locate_select_default_location();
}

void df_locate_view_undo_nearby(void)
{
	if (!df_locate_view_can_undo_nearby())
	{
		return;
	}
	(void)nearby_submit(NULL, NULL, DD_OK);
}

void df_locate_view_update_location(const df_location* loc)
{
	locate_ensure_init();
	if (loc == NULL || !df_gps_is_valid(loc->position))
	{
		return;
	}
	locate_supersede_place_search();
	locate_state.location.id = loc->id;
	locate_state.location.latitude = loc->position.latitude;
	locate_state.location.longitude = loc->position.longitude;
	(void)df_qualified_name(loc, dd_slice_of((uint8_t*)locate_state.place_label, sizeof locate_state.place_label));
	locate_state.bearing[0] = 0;
	++locate_state.geocode_request_id;
	df_map_view_set_location(&locate_state.map, loc->position);
	locate_refresh(df_view_state_instance());
}

const df_selected_location* df_locate_view_location(void)
{
	locate_ensure_init();
	return &locate_state.location;
}

/* ---- df_view_ops callbacks ----------------------------------------------------------------------------------- */

static ui_view* locate_view_ptr(void)
{
	locate_ensure_init();
	return &locate_state.block.view;
}

static void locate_activate(df_view_state* s, ld_size extent)
{
	(void)s;
	locate_ensure_init();
	locate_state.active = true;
	locate_state.block.panel_switch.shown = df_locate_view_reviews_nearby() ? 1u : 0u;
	locate_state.block.only_without.value = df_setting()->locate_only_without_location ? UI_CHECK_ON : UI_CHECK_OFF;

	df_map_view_activate(&locate_state.map, extent);
	df_map_engine_show_crosshair(&locate_state.map.engine, !df_locate_view_reviews_nearby());
	locate_rebuild_markers();

	if (!df_locate_view_reviews_nearby())
	{
		locate_select_default_location();
	}
	else if (locate_state.nearby_shown < locate_state.nearby_groups.count)
	{
		locate_show_nearby_group(locate_state.nearby_shown, false);
	}
}

static void locate_deactivate(df_view_state* s)
{
	(void)s;
	if (!locate_state.initialized)
	{
		return;
	}
	locate_state.active = false;
	locate_state.pending = NULL;
	locate_state.status[0] = 0;
	locate_supersede_place_search();
	memset(&locate_state.location, 0, sizeof locate_state.location);
	locate_state.location.latitude = (double)DF_GPS_INVALID_COORDINATE;
	locate_state.location.longitude = (double)DF_GPS_INVALID_COORDINATE;
	locate_clear_resolved_place();
	++locate_state.geocode_request_id;
	df_map_engine_set_markers(&locate_state.map.engine, (df_map_marker_view){NULL, 0});
	marker_items_clear(&locate_state.marker_items);
	marker_items_clear(&locate_state.pending_marker_items);
	locate_state.pending_marker_generation = 0;
	++locate_state.marker_generation;
	df_hash_clear(&locate_state.thumbnail_requests);

	locate_state.nearby = DF_LOCATE_NEARBY_CLOSED;
	locate_state.nearby_pending = 0;
	df_array_clear(&locate_state.nearby_scope);
	nearby_groups_clear(&locate_state.nearby_groups);
	df_hash_clear(&locate_state.nearby_placed);
	locate_state.nearby_more = 0;
	locate_state.nearby_made = 0;
	++locate_state.nearby_generation;
	df_map_engine_show_crosshair(&locate_state.map.engine, true);
	df_map_view_deactivate(&locate_state.map);
}

static void locate_refresh(df_view_state* s)
{
	locate_ensure_init();
	const df_gps gps = df_gps_make(locate_state.location.latitude, locate_state.location.longitude);
	const bool has_location = df_gps_is_valid(gps);

	if (df_locate_view_reviews_nearby())
	{
		(void)nearby_status_text(dd_slice_of((uint8_t*)locate_state.status, sizeof locate_state.status));
		locate_sync_nearby_rows_ui();
	}
	else if (has_location)
	{
		(void)snprintf(locate_state.status, sizeof locate_state.status, "%.5f %.5f", locate_state.location.latitude,
		               locate_state.location.longitude);
		if (locate_state.place_label[0] != 0)
		{
			(void)df_text_append(dd_slice_of((uint8_t*)locate_state.status, sizeof locate_state.status), df_cs(" | "));
			(void)df_text_append(dd_slice_of((uint8_t*)locate_state.status, sizeof locate_state.status),
			                     df_cs(locate_state.place_label));
		}
		if (locate_state.bearing[0] != 0)
		{
			(void)df_text_append(dd_slice_of((uint8_t*)locate_state.status, sizeof locate_state.status), df_cs(" | "));
			(void)df_text_append(dd_slice_of((uint8_t*)locate_state.status, sizeof locate_state.status),
			                     df_cs(locate_state.bearing));
		}
	}
	else
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)locate_state.status, sizeof locate_state.status),
		                   df_tt(DF_T_LOCATION_NOT_SELECTED));
	}

	/* Update placement panel summary labels */
	if (s != NULL)
	{
		size_t targets = 0;
		size_t gps_count = 0;
		dd_string first_target = df_string_empty();
		dd_string first_gps = df_string_empty();
		for (size_t i = 0; i < s->selected.items.count; ++i)
		{
			const df_item* it = placement_target(s, i);
			if (it == NULL)
			{
				continue;
			}
			if (targets == 0)
			{
				first_target = it->name;
			}
			++targets;
			if (df_item_has_gps(it))
			{
				if (gps_count == 0)
				{
					first_gps = it->name;
				}
				++gps_count;
			}
		}
		(void)df_format_plural_named(DF_P_BE_UPDATED_FMT, first_target, (int64_t)targets, 0, 0,
		                             dd_slice_of((uint8_t*)locate_state.block.target_summary_buf,
		                                         sizeof locate_state.block.target_summary_buf));
		if (gps_count > 0)
		{
			(void)df_format_plural_named(DF_P_GPS_OVERWRITE_COUNT_FMT, first_gps, (int64_t)gps_count, 0, 0,
			                             dd_slice_of((uint8_t*)locate_state.block.overwrite_summary_buf,
			                                         sizeof locate_state.block.overwrite_summary_buf));
		}
		else
		{
			locate_state.block.overwrite_summary_buf[0] = 0;
		}
		(void)df_text_copy(dd_slice_of((uint8_t*)locate_state.block.place_status_buf,
		                               sizeof locate_state.block.place_status_buf),
		                   df_cs(locate_state.status));

		if (ui_view_shown(&locate_state.block.view))
		{
			ui_update(&locate_state.block.view, DF_LOCATE_ID_TARGET_SUMMARY);
			ui_show(&locate_state.block.view, DF_LOCATE_ID_OVERWRITE_SUMMARY, gps_count > 0);
			ui_update(&locate_state.block.view, DF_LOCATE_ID_OVERWRITE_SUMMARY);
			ui_update(&locate_state.block.view, DF_LOCATE_ID_PLACE_STATUS);
		}
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
}

static void locate_display_changed(df_view_state* s)
{
	(void)s;
	if (df_locate_view_reviews_nearby())
	{
		return;
	}
	locate_select_default_location();
}

static void locate_exit(df_view_state* s)
{
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

static dd_string locate_title(df_view_state* s)
{
	(void)s;
	locate_ensure_init();
	const dd_string loc_t = df_tt(DF_T_LOCATION_TITLE);
	(void)snprintf(locate_state.title, sizeof locate_state.title, "Diffractor: %.*s", (int)loc_t.len,
	               loc_t.p != NULL ? (const char*)loc_t.p : "");
	return df_cs(locate_state.title);
}

static dd_string locate_status(df_view_state* s)
{
	(void)s;
	locate_ensure_init();
	return df_cs(locate_state.status);
}

static bool locate_reviewing(df_view_state* s)
{
	(void)s;
	return df_locate_view_reviews_nearby();
}

static const df_view_bars* locate_bars(df_view_state* s)
{
	(void)s;
	locate_ensure_init();
	if (df_locate_view_reviews_nearby())
	{
		if (df_locate_view_can_undo_nearby())
		{
			const df_bar_entry entries[2] = {df_bar_cmd(DF_CMD_LOCATE_UNDO), df_bar_cmd(DF_CMD_LOCATE_RUN)};
			locate_state.bars_cache = df_task_view_bars((df_bar_entry_view){entries, 2});
		}
		else
		{
			const df_bar_entry entries[1] = {df_bar_cmd(DF_CMD_LOCATE_RUN)};
			locate_state.bars_cache = df_task_view_bars((df_bar_entry_view){entries, 1});
		}
	}
	else
	{
		const df_bar_entry entries[3] = {df_bar_cmd(DF_CMD_EDIT_ITEM_SAVE_AND_PREV),
		                                 df_bar_cmd(DF_CMD_EDIT_ITEM_SAVE_AND_NEXT), df_bar_cmd(DF_CMD_LOCATE_RUN)};
		locate_state.bars_cache = df_task_view_bars((df_bar_entry_view){entries, 3});
	}
	return &locate_state.bars_cache;
}

static const df_view_menu* locate_context_menu(df_view_state* s, ld_pointf at)
{
	(void)at;
	locate_state.menu_cache = df_view_default_context_menu(locate_bars(s));
	return &locate_state.menu_cache;
}

/* ---- Nearby photos canvas paint ------------------------------------------------------------------------------ */

static void paint_nearby_photos(const ui_paint_event* p, size_t group_index)
{
	if (p == NULL || p->rec == NULL || group_index >= locate_state.nearby_groups.count)
	{
		return;
	}

	const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups,
	                                                                             group_index);
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	const int32_t w = p->pixels.right - p->pixels.left;
	const int32_t h = p->pixels.bottom - p->pixels.top;
	if (w <= 0 || h <= 0)
	{
		return;
	}

	if (locate_state.nearby_shown == group_index)
	{
		const draw_color sel_bg = draw_color_with_alpha(draw_color_from_color32(UINT32_C(0xFFCC6600)), 0.25f);
		draw_list_fill_rounded_rect(p->rec, p->pixels, (int32_t)lround((double)(4.0f * s)), sel_bg);
	}

	const int32_t side = h;
	const int32_t gap = (int32_t)lround((double)(4.0f * s));
	const int32_t rad = (int32_t)lround((double)(4.0f * s));
	const draw_color placeholder = {0.5f, 0.5f, 0.5f, 0.16f};

	int32_t x = p->pixels.left;
	const ld_rect located_rect = {x, p->pixels.top, x + side, p->pixels.bottom};
	draw_list_fill_rounded_rect(p->rec, located_rect, rad, placeholder);
	x += side + gap;

	const int32_t arrow_w = side / 2;
	const ld_rect arrow_rect = {x, p->pixels.top, x + arrow_w, p->pixels.bottom};
	x += arrow_w + gap;

	const size_t photos = g->items.count;
	const int32_t avail = p->pixels.right - x + gap;
	const size_t room = avail > 0 && (side + gap) > 0 ? (size_t)(avail / (side + gap)) : 0;
	const size_t shown = photos <= room ? photos : (room > 0 ? room - 1 : 0);

	for (size_t i = 0; i < shown; ++i)
	{
		const ld_rect r = {x, p->pixels.top, x + side, p->pixels.bottom};
		draw_list_fill_rounded_rect(p->rec, r, rad, placeholder);
		x += side + gap;
	}

	if (photos > shown && room > 0)
	{
		const ld_rect more_r = {x, p->pixels.top, x + side, p->pixels.bottom};
		const draw_color more_bg = {0.3f, 0.3f, 0.3f, 0.45f};
		draw_list_fill_rounded_rect(p->rec, more_r, rad, more_bg);
	}

	/* Pin badge on located photo and arrow icon */
	const draw_color badge_bg = {0.1f, 0.1f, 0.1f, 0.8f};
	const int32_t badge_s = (int32_t)lround((double)(18.0f * s));
	const ld_rect badge = {located_rect.left, located_rect.bottom - badge_s, located_rect.left + badge_s,
	                       located_rect.bottom};
	draw_list_fill_rounded_rect(p->rec, badge, rad, badge_bg);
	(void)arrow_rect;
}

/* ---- View callback ------------------------------------------------------------------------------------------- */

/* The map is sized from its canvas: a resize names only the view, and the panel can change the map's share without one. */
static void locate_size_map(void)
{
	const ld_rectf b = locate_state.block.map_canvas.control.bounds;
	df_map_view_resize(&locate_state.map,
	                   (ld_size){(int32_t)lround((double)b.width), (int32_t)lround((double)b.height)});
}

static uint32_t locate_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	if (locate_enter_place(view, e) || df_frame_task_event(view, e, DF_VIEW_TYPE_LOCATE))
	{
		return UI_DONE;
	}

	switch ((ui_event_type)e->type)
	{
	case UI_EV_PAINT:
		if (e->id == DF_LOCATE_ID_MAP)
		{
			locate_size_map();
			df_map_view_paint(&locate_state.map, &e->in.paint);
			return UI_DONE;
		}
		if (e->id == DF_LOCATE_ID_NEARBY_ROW_PHOTOS)
		{
			paint_nearby_photos(&e->in.paint, (size_t)e->item);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_POINTER:
		if (e->id == DF_LOCATE_ID_MAP)
		{
			return df_map_view_pointer(&locate_state.map, &locate_state.block.map_canvas, &e->in.input);
		}
		if (e->id == DF_LOCATE_ID_NEARBY_ROW_PHOTOS && e->in.input.kind == UI_IN_POINTER_DOWN &&
		    e->in.input.button == UI_POINTER_LEFT)
		{
			locate_show_nearby_group((size_t)e->item, false);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_RESIZED: locate_size_map(); return UI_DEFAULT;

	case UI_EV_PRESS:
		if (e->id == DF_LOCATE_ID_NEARBY_LINK)
		{
			df_locate_view_review_nearby();
			return UI_DONE;
		}
		if (e->id == DF_LOCATE_ID_NEARBY_BACK)
		{
			df_locate_view_close_nearby_review();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_TOGGLE:
		if (e->id == DF_LOCATE_ID_ONLY_WITHOUT)
		{
			df_setting()->locate_only_without_location = e->in.value != 0;
			locate_refresh(df_view_state_instance());
			df_frame_invalidate_view(DF_VIEW_INVALID_SELECTOR_FILTER | DF_VIEW_INVALID_OPTIONS_SAVE);
			return UI_DONE;
		}
		if (e->id == DF_LOCATE_ID_NEARBY_ALL)
		{
			const bool ticked = e->in.value != 0;
			locate_state.nearby_all = ticked;
			for (size_t i = 0; i < locate_state.nearby_groups.count; ++i)
			{
				df_locate_nearby_group* g = (df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups, i);
				g->ticked = ticked;
			}
			locate_refresh(df_view_state_instance());
			return UI_DONE;
		}
		if (e->id == DF_LOCATE_ID_NEARBY_ROW_CHECK)
		{
			const size_t idx = (size_t)e->item;
			if (idx < locate_state.nearby_groups.count)
			{
				df_locate_nearby_group* g = (df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups, idx);
				g->ticked = e->in.value != 0;
				locate_show_nearby_group(idx, false);
				bool all = locate_state.nearby_groups.count > 0;
				for (size_t i = 0; i < locate_state.nearby_groups.count; ++i)
				{
					const df_locate_nearby_group* gi = (const df_locate_nearby_group*)
						df_array_at(&locate_state.nearby_groups, i);
					if (!gi->ticked)
					{
						all = false;
						break;
					}
				}
				locate_state.nearby_all = all;
				locate_refresh(df_view_state_instance());
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_CHANGE:
		if (e->id == DF_LOCATE_ID_SEARCH_EDIT)
		{
			(void)df_text_copy(dd_slice_of((uint8_t*)locate_state.location.search_text,
			                               sizeof locate_state.location.search_text),
			                   e->in.text);
			if (e->item == 0)
			{
				locate_start_place_search(e->in.text);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_COMMIT:
		if (e->id == DF_LOCATE_ID_SEARCH_EDIT)
		{
			if (e->item > 0)
			{
				locate_choose_place((size_t)(e->item - 1));
			}
			return UI_DONE;
		}
		return df_frame_common_event(view, e, reply);

	case UI_Q_COMPLETIONS:
		if (e->id == DF_LOCATE_ID_SEARCH_EDIT)
		{
			for (size_t i = 0; i < locate_state.completions.count; ++i)
			{
				const df_location_match* m = (const df_location_match*)df_array_at(&locate_state.completions, i);
				char text_buf[DF_LINE_CAP];
				uint8_t detail_buf[DF_LINE_CAP];
				(void)df_text_copy(dd_slice_of((uint8_t*)text_buf, sizeof text_buf), m->city.text);
				if (text_buf[0] == 0)
				{
					(void)df_location_str(&m->location, dd_slice_of((uint8_t*)text_buf, sizeof text_buf));
				}
				detail_buf[0] = 0;
				if (m->state.text.len > 0)
				{
					(void)df_text_append(dd_slice_of(detail_buf, sizeof detail_buf), m->state.text);
				}
				if (m->country.text.len > 0)
				{
					if (detail_buf[0] != 0)
					{
						(void)df_text_append(dd_slice_of(detail_buf, sizeof detail_buf), df_cs(", "));
					}
					(void)df_text_append(dd_slice_of(detail_buf, sizeof detail_buf), m->country.text);
				}
				ui_choice ch;
				memset(&ch, 0, sizeof ch);
				ch.text = df_cs(text_buf);
				ch.detail = df_text_of((dd_view_u8){detail_buf, sizeof detail_buf});
				ch.item = (uint64_t)(i + 1);
				ch.flags = UI_CHOICE_WHOLE | (i == 0 ? UI_CHOICE_DEFAULT : 0u);
				(void)ui_reply_choice(reply, &ch);
			}
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_Q_TOOLTIP:
		if (e->id == DF_LOCATE_ID_MAP)
		{
			return df_map_view_tooltip(&locate_state.map, reply);
		}
		if (e->id == DF_LOCATE_ID_NEARBY_ROW_PHOTOS && (size_t)e->item < locate_state.nearby_groups.count)
		{
			const df_locate_nearby_group* g = (const df_locate_nearby_group*)df_array_at(&locate_state.nearby_groups,
			                                                                             (size_t)e->item);
			(void)ui_reply_text(reply, df_cs(g->place));
			(void)ui_reply_detail(reply, df_cs(locate_state.block.nearby_rows[e->item].caption));
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_Q_SNAPSHOT:
		if (e->id == DF_LOCATE_ID_MAP)
		{
			ui_access_node node;
			memset(&node, 0, sizeof node);
			node.key = 1;
			node.role = UI_ROLE_CANVAS;
			node.name = df_tt(DF_T_LOCATION_TITLE);
			node.value = df_cs(locate_state.status);
			node.bounds = (ld_rectf){0.0f, 0.0f, (float)locate_state.map.extent.width,
			                         (float)locate_state.map.extent.height};
			node.parent = UINT32_MAX;
			(void)ui_reply_node(reply, &node);
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_EV_COMMAND:
		if (e->id == DF_CMD_LOCATE_RUN)
		{
			(void)df_locate_view_run();
			return UI_DONE;
		}
		if (e->id == DF_CMD_LOCATE_UNDO)
		{
			df_locate_view_undo_nearby();
			return UI_DONE;
		}
		if (e->id == DF_CMD_EDIT_ITEM_SAVE_AND_NEXT)
		{
			df_locate_view_run_and_next(true);
			return UI_DONE;
		}
		if (e->id == DF_CMD_EDIT_ITEM_SAVE_AND_PREV)
		{
			df_locate_view_run_and_next(false);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_SELECT:
	case UI_EV_CANCEL:
	case UI_EV_OPEN:
	case UI_EV_EXPAND:
	case UI_EV_COLLAPSE:
	case UI_EV_RENAME:
	case UI_EV_DROP:
	case UI_EV_CONTEXT:
	case UI_EV_RANGE:
	case UI_EV_CLOSE:
	case UI_EV_MOVE:
	case UI_EV_SORT:
	case UI_EV_COLUMN_RESIZE:
	case UI_EV_LINK:
	case UI_EV_VIEW:
	case UI_Q_PICTURE:
	case UI_Q_MENU:
	case UI_Q_WHY:
	case UI_Q_DRAG:
	case UI_Q_DROP:
	case UI_Q_CLOSE:
	case UI_Q_LINE:
	case UI_Q_VALIDATE:
	case UI_Q_CELL:
	case UI_Q_CODE_LINK:
	case UI_EV_CODE_LINK_HOVER:
	case UI_EV_KEY:
	case UI_EV_TEXT:
	case UI_EV_STEP:
	case UI_EV_OPENED:
	case UI_EV_CLOSED:
	case UI_EV_FOCUS:
	case UI_EV_THEME:
	case UI_EV_SCALE:
	case UI_EV_POSTED:
	case UI_EV_TIMER: return df_frame_common_event(view, e, reply);
	}

	return df_frame_common_event(view, e, reply);
}

const df_view_ops df_view_locate_ops = {
	.type = DF_VIEW_TYPE_LOCATE,
	.view = locate_view_ptr,
	.fn = locate_view_fn,
	.activate = locate_activate,
	.deactivate = locate_deactivate,
	.refresh = locate_refresh,
	.display_changed = locate_display_changed,
	.exit = locate_exit,
	.title = locate_title,
	.status = locate_status,
	.reviewing = locate_reviewing,
	.bars = locate_bars,
	.context_menu = locate_context_menu,
};

void df_locate_view_start_place_search_for_tests(dd_string query)
{
	locate_start_place_search(query);
}

size_t df_locate_view_completion_count_for_tests(void)
{
	return locate_state.completions.count;
}

bool df_locate_view_finds_nearby_for_tests(void)
{
	return locate_state.initialized && locate_state.nearby == DF_LOCATE_NEARBY_FINDING;
}

size_t df_locate_view_tick_all_for_tests(void)
{
	const ui_event event = {.type = UI_EV_TOGGLE, .id = DF_LOCATE_ID_NEARBY_ALL, .in.value = UI_CHECK_ON};
	(void)locate_view_fn(NULL, &locate_state.block.view, &event, NULL);
	size_t count = 0;
	for (size_t i = 0; i < locate_state.nearby_groups.count; ++i)
	{
		const df_locate_nearby_group* g = df_array_at(&locate_state.nearby_groups, i);
		count += g->items.count;
	}
	return count;
}

ld_size df_locate_view_map_size_for_tests(ld_size canvas)
{
	locate_ensure_init();
	locate_state.block.map_canvas.control.bounds = (ld_rectf){0.0f, 0.0f, (float)canvas.width, (float)canvas.height};
	const ui_event event = {.type = UI_EV_RESIZED};
	(void)locate_view_fn(NULL, &locate_state.block.view, &event, NULL);
	return locate_state.map.extent;
}
