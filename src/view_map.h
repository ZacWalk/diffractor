// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Map view base state and canvas controller. Delegates tile rendering, pan, zoom, marker
// hit-testing, and crosshair logic to df_map_engine. Views that embed a map (such as Locate)
// forward canvas events here and supply domain callbacks.

#ifndef DF_VIEW_MAP_H
#define DF_VIEW_MAP_H

#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "model.h"
#include "ui_map_common.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Domain callbacks invoked by df_map_view on the UI thread. Any member may be NULL. */
typedef struct df_map_view_callbacks
{
	void* ctx;
	void (*on_map_panned)(void* ctx, df_gps new_center);
	void (*on_map_zoomed)(void* ctx, int32_t zoom);
	/* Populates a UI_Q_TOOLTIP reply when hovering an aggregated marker cluster.
	   Return UI_ANSWERED if reply was populated, UI_DEFAULT otherwise. */
	uint32_t (*on_marker_tooltip)(void* ctx, int32_t marker_index, int32_t count, ld_point anchor, ui_reply* reply);
	void (*on_marker_clicked)(void* ctx, df_gps coordinate, int32_t count);
} df_map_view_callbacks;

typedef struct df_map_view
{
	df_view_state* state;
	ui_view* host_view;
	uint32_t canvas_id;
	ld_size extent; /* in dips */
	df_map_engine engine;
	df_map_view_callbacks callbacks;

	bool tracking;
	bool panned;
	ld_point start_loc;
	ld_point last_loc;
	int32_t hover_marker;
} df_map_view;

/* Initializes self over state, host_view, canvas_id, and optional callbacks (copied). UI thread. */
void df_map_view_init(df_map_view* self, df_view_state* state, ui_view* host_view, uint32_t canvas_id,
                      const df_map_view_callbacks* callbacks);

/* Frees self->engine and its GPU textures. UI thread. */
void df_map_view_free(df_map_view* self);

/* Recentres the map on loc and requests visible tiles. UI thread. */
void df_map_view_set_location(df_map_view* self, df_gps loc);

/* Activates the map at extent (dips), stops media playback, and fetches visible tiles. UI thread. */
void df_map_view_activate(df_map_view* self, ld_size extent);

/* Deactivates the map, clears tile/texture caches, and resets pointer tracking. UI thread. */
void df_map_view_deactivate(df_map_view* self);

/* Updates the map extent (dips), fetching the tiles a changed one shows. UI thread. */
void df_map_view_resize(df_map_view* self, ld_size extent);

/* Paints the map into p->rec. UI thread (UI_EV_PAINT). */
void df_map_view_paint(df_map_view* self, const ui_paint_event* p);

/* Handles UI_EV_POINTER for the map canvas: panning, zooming, marker clicks, hover tracking, and cursor.
   Returns UI_DONE or UI_DEFAULT. UI thread. */
uint32_t df_map_view_pointer(df_map_view* self, ui_canvas_state* canvas, const ui_input* in);

/* Handles UI_Q_TOOLTIP for the map canvas when hovering a marker cluster.
   Returns UI_ANSWERED or UI_DEFAULT. UI thread. */
uint32_t df_map_view_tooltip(const df_map_view* self, ui_reply* reply);

/* Releases GPU textures held by the map engine (keeping decoded tiles in memory). UI thread. */
void df_map_view_free_graphics_resources(df_map_view* self);

#ifdef __cplusplus
}
#endif

#endif
