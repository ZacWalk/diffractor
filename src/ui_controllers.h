// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Canvas pointer gesture helpers (drags, rubber bands, selection move, handle move,
// hover dwell, and edge scrolling) called from a canvas view's UI_EV_POINTER / UI_EV_KEY /
// UI_EV_STEP handlers. Splitters, scroll bars, collection rubber bands, and standard button
// controllers are handled natively by libdesktop's UI kinds.

#ifndef DF_UI_CONTROLLERS_H
#define DF_UI_CONTROLLERS_H

#include "df_base.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/types.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum df_gesture_phase
{
	DF_GESTURE_NONE = 0,
	DF_GESTURE_BEGAN,
	DF_GESTURE_MOVED,
	DF_GESTURE_ENDED,
	DF_GESTURE_CANCELLED
} df_gesture_phase;

/* ---- General canvas drag gesture ----------------------------------------------------------------------------- */

typedef struct df_drag_gesture
{
	uint16_t button; /* ui_pointer_button */
	bool pressed;
	bool active;
	float threshold;
	ld_pointf start;
	ld_pointf last;
} df_drag_gesture;

/* Initializes a drag gesture for button (e.g. UI_POINTER_LEFT) and movement threshold in dips (0 for immediate).
   Writes g. UI thread. */
void df_drag_gesture_init(df_drag_gesture* g, uint16_t button, float threshold);

/* Feeds a UI_EV_POINTER input to g. Returns the resulting df_gesture_phase. Reads in, writes g. UI thread. */
df_gesture_phase df_drag_gesture_pointer(df_drag_gesture* g, const ui_input* in);

/* Feeds a UI_EV_KEY input to g; Escape cancels an active drag and returns DF_GESTURE_CANCELLED. Reads in, writes g.
   UI thread. */
df_gesture_phase df_drag_gesture_key(df_drag_gesture* g, const ui_input* in);

/* Cancels any active or pending drag. Writes g. UI thread. */
void df_drag_gesture_cancel(df_drag_gesture* g);

/* Returns the total offset (last - start) in dips. Reads g. UI thread. */
ld_pointf df_drag_gesture_delta(const df_drag_gesture* g);

/* ---- Canvas rubber-band selection ---------------------------------------------------------------------------- */

typedef struct df_rubber_band
{
	df_drag_gesture drag;
	float min_extent; /* minimum width/height in dips for a completed band (default 8.0f) */
} df_rubber_band;

/* Initializes a rubber-band gesture with min_extent in dips (0 uses 8.0f). Writes rb. UI thread. */
void df_rubber_band_init(df_rubber_band* rb, float min_extent);

/* Feeds a UI_EV_POINTER input to rb. On DF_GESTURE_ENDED, *out_valid is true if the rectangle meets min_extent.
   Writes rb, out_rect (may be NULL), out_valid (may be NULL). UI thread. */
df_gesture_phase df_rubber_band_pointer(df_rubber_band* rb, const ui_input* in, ld_rectf* out_rect, bool* out_valid);

/* Feeds a UI_EV_KEY input to rb (Escape cancels). Writes rb. UI thread. */
df_gesture_phase df_rubber_band_key(df_rubber_band* rb, const ui_input* in);

/* ---- Selection move and handle move controllers (for Edit canvas) -------------------------------------------- */

typedef struct df_rect_d
{
	double left;
	double top;
	double right;
	double bottom;
} df_rect_d;

typedef struct df_quad_d
{
	double x[4];
	double y[4];
} df_quad_d;

typedef struct df_selection_move_controller
{
	df_drag_gesture drag;
	df_rect_d device_start;
	df_quad_d existing_selection;
	bool tracking;
} df_selection_move_controller;

/* Initializes a selection-move controller. Writes c. UI thread. */
void df_selection_move_init(df_selection_move_controller* c);

/* Returns the cursor for the selection-move controller (UI_CURSOR_GRABBING while tracking, UI_CURSOR_GRAB otherwise).
   Reads c. UI thread. */
ui_cursor df_selection_move_cursor(const df_selection_move_controller* c);

/* Handles pointer input for moving a selection. On DF_GESTURE_BEGAN, caller should populate c->device_start and
   c->existing_selection. On DF_GESTURE_MOVED or DF_GESTURE_ENDED, *out_rect receives the updated device selection.
   On DF_GESTURE_CANCELLED, caller restores c->existing_selection. Writes c, out_rect. UI thread. */
df_gesture_phase df_selection_move_pointer(df_selection_move_controller* c, const ui_input* in, df_rect_d* out_rect);

/* Handles key input (Escape cancels and returns DF_GESTURE_CANCELLED). Writes c. UI thread. */
df_gesture_phase df_selection_move_key(df_selection_move_controller* c, const ui_input* in);

typedef struct df_handle_move_controller
{
	df_drag_gesture drag;
	df_rect_d device_start;
	df_quad_d existing_selection;
	bool tracking;
	bool left;
	bool top;
	bool right;
	bool bottom;
} df_handle_move_controller;

/* Initializes a handle-move controller for the specified edges/corners. Writes c. UI thread. */
void df_handle_move_init(df_handle_move_controller* c, bool left, bool top, bool right, bool bottom);

/* Returns UI_CURSOR_MOVE. */
ui_cursor df_handle_move_cursor(void);

/* Handles pointer input for dragging a selection handle. On DF_GESTURE_BEGAN, caller populates c->device_start and
   c->existing_selection. On DF_GESTURE_MOVED or DF_GESTURE_ENDED, *out_rect receives the clamped integer-rounded
   device rect and *out_active_point (may be NULL) receives 0..3 (TL, TR, BR, BL). Writes c, out_rect,
   out_active_point. UI thread. */
df_gesture_phase df_handle_move_pointer(df_handle_move_controller* c, const ui_input* in, df_rect_d* out_rect,
                                        int32_t* out_active_point);

/* Handles key input (Escape cancels and returns DF_GESTURE_CANCELLED). Writes c. UI thread. */
df_gesture_phase df_handle_move_key(df_handle_move_controller* c, const ui_input* in);

/* ---- Hover dwell and edge scrolling (for canvases) ----------------------------------------------------------- */

typedef struct df_hover_dwell
{
	ld_pointf anchor;
	double entered_at;
	double delay_seconds;
	float tolerance;
	bool inside;
	bool fired;
} df_hover_dwell;

/* Initializes a hover dwell tracker with delay_seconds (e.g. 0.4) and move tolerance in dips (e.g. 4.0f). Writes d.
   UI thread. */
void df_hover_dwell_init(df_hover_dwell* d, double delay_seconds, float tolerance);

/* Updates hover dwell from a pointer input (move/leave). Resets timer if pointer moved beyond tolerance. Writes d.
   UI thread. */
void df_hover_dwell_pointer(df_hover_dwell* d, const ui_input* in, double now);

/* Returns true once when the pointer has remained inside within tolerance for delay_seconds. Writes d. UI thread. */
bool df_hover_dwell_ready(df_hover_dwell* d, double now);

/* Resets hover dwell state. Writes d. UI thread. */
void df_hover_dwell_reset(df_hover_dwell* d);

/* Computes scroll delta in dips for edge scrolling during a canvas drag when pointer is within margin of viewport
   edges. Returns {0, 0} when pointer is inside the inner region or dt <= 0. UI thread. */
ld_pointf df_edge_scroll_step(ld_rectf viewport, ld_pointf pointer, float margin, float max_speed, double dt);

#ifdef __cplusplus
}
#endif

#endif
