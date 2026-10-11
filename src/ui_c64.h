// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Commodore 64 in the media pane: the listing of a disk, a tape or a program file, whose rows run
// what they name; a cartridge, drawn as one with its title on its label; and the machine running either, with
// the way back. The machine itself is lib64's c64_session (lib64/host/session.h).

#ifndef DF_UI_C64_H
#define DF_UI_C64_H

#include "df_base.h"
#include "files.h"
#include "lib64/host/session.h"
#include "lib64/listing.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/event.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_display_state;

enum
{
	DF_C64_DISK_NO_PART = -1,
	DF_C64_DISK_START_PART = -2,
	DF_C64_DISK_BACK_PART = -3, /* to the archive's listing */
	DF_C64_CARTRIDGE_TITLE_CAP = 128
};

/* The largest picture that fits without stretching. out_whole, if supplied, reports an integer scale. */
ld_size df_fit_c64_picture(ld_size avail, bool* out_whole);

/* Returns true if type is a Commodore 64 cartridge (.crt). */
bool df_is_c64_cartridge(const df_file_type* type);

/* Extracts the cartridge label title into out (uppercase ASCII, falling back to file_name). Returns view of out. */
dd_string df_c64_cartridge_title(const c64_listing* listing, dd_string file_name, dd_slice_u8 out);

/* Draws Commodore's own cartridge for the C64 and VIC-20 into r. UI thread (paint). */
void df_draw_c64_cartridge(const ui_paint_event* p, ld_rect r, dd_string title, bool hot);

/* ---- Disk / Tape / PRG listing canvas ------------------------------------------------------------------------ */

typedef struct df_c64_disk_state
{
	ui_canvas_state canvas;
	struct df_display_state* display; /* borrowed from media view */

	const c64_listing* listing;
	bool listing_allocated;
	int32_t cols;
	int32_t rows;
	uint8_t runs[C64_LISTING_MAX_ROWS];
	int32_t start_row;
	int32_t first_row;
	int32_t visible_rows;

	ld_rect bounds;
	ld_rect listing_bounds;
	ld_rect start_bounds;
	ld_rect back_bounds;
	double scale;
	float layout_scale;

	int32_t hot;
	int32_t tracked;
	bool pressed;

	draw_textures* textures; /* optional external table; if NULL, created on demand */
	bool owns_textures;
	draw_texture_ref texture;
	draw_texture_ref reversed;
	ld_size tex_extent;
} df_c64_disk_state;

/* Initializes *s for display and optional shared texture table (may be NULL). UI thread. */
void df_c64_disk_init(df_c64_disk_state* s, struct df_display_state* display, draw_textures* textures);

/* Frees listing block, textures (if owned), and resets *s. UI thread. */
void df_c64_disk_free(df_c64_disk_state* s);

/* Releases cached GPU/draw textures while keeping listing data. UI thread. */
void df_c64_disk_free_resources(df_c64_disk_state* s);

/* Reloads the listing from display->selected_item_data. UI thread. */
void df_c64_disk_reload(df_c64_disk_state* s, ui_view* view);

/* Measures the listing height in pixels for width_limit and scale. UI thread. */
int32_t df_c64_disk_measure_height(const df_c64_disk_state* s, draw_text_cache* text, float scale, int32_t width_limit);

/* Paints the C64 listing and optional Start button into p. UI thread (paint). */
void df_c64_disk_paint(df_c64_disk_state* s, const ui_paint_event* p);

/* Handles UI_EV_POINTER (hover, click on runnable row or Start). UI thread. */
uint32_t df_c64_disk_pointer(df_c64_disk_state* s, ui_view* view, const ui_input* in);

/* Answers UI_Q_TOOLTIP for runnable rows and Start. UI thread. */
uint32_t df_c64_disk_tooltip(const df_c64_disk_state* s, float scale, ld_pointf at, ui_reply* reply);

/* Answers UI_Q_SNAPSHOT for runnable rows and Start. UI thread. */
uint32_t df_c64_disk_snapshot(const df_c64_disk_state* s, ui_reply* reply);

/* ---- Cartridge canvas ---------------------------------------------------------------------------------------- */

typedef enum df_c64_cartridge_part
{
	DF_C64_CART_PART_NONE = 0,
	DF_C64_CART_PART_CARTRIDGE,
	DF_C64_CART_PART_START,
	DF_C64_CART_PART_BACK /* to the archive's listing */
} df_c64_cartridge_part;

typedef struct df_c64_cartridge_state
{
	ui_canvas_state canvas;
	struct df_display_state* display; /* borrowed from media view */

	char title[DF_C64_CARTRIDGE_TITLE_CAP];
	int32_t row;

	ld_rect bounds;
	ld_rect cartridge;
	ld_rect start;
	ld_rect back;
	float layout_scale;

	df_c64_cartridge_part hot;
	df_c64_cartridge_part tracked;
	bool pressed;
} df_c64_cartridge_state;

/* Initializes *s for display. UI thread. */
void df_c64_cartridge_init(df_c64_cartridge_state* s, struct df_display_state* display);

/* Reloads cartridge title and runnable state from display->selected_item_data. UI thread. */
void df_c64_cartridge_reload(df_c64_cartridge_state* s, ui_view* view);

/* Measures the cartridge panel height in pixels for width_limit and scale. UI thread. */
int32_t df_c64_cartridge_measure_height(const df_c64_cartridge_state* s, draw_text_cache* text, float scale,
                                        int32_t width_limit);

/* Paints the cartridge and Start button into p. UI thread (paint). */
void df_c64_cartridge_paint(df_c64_cartridge_state* s, const ui_paint_event* p);

/* Handles UI_EV_POINTER (hover and click to start cartridge). UI thread. */
uint32_t df_c64_cartridge_pointer(df_c64_cartridge_state* s, ui_view* view, const ui_input* in);

/* Answers UI_Q_TOOLTIP for cartridge and Start. UI thread. */
uint32_t df_c64_cartridge_tooltip(const df_c64_cartridge_state* s, float scale, ld_pointf at, ui_reply* reply);

/* Answers UI_Q_SNAPSHOT for cartridge and Start. UI thread. */
uint32_t df_c64_cartridge_snapshot(const df_c64_cartridge_state* s, ui_reply* reply);

/* ---- Running C64 screen (framebuffer + controls canvas) ------------------------------------------------------ */

typedef enum df_c64_screen_part
{
	DF_C64_SCREEN_PART_NONE = 0,
	DF_C64_SCREEN_PART_BACK,
	DF_C64_SCREEN_PART_PORT
} df_c64_screen_part;

typedef struct df_c64_screen_state
{
	ui_canvas_state controls;
	struct df_display_state* display; /* borrowed from media view */
	bool other_screen;

	ld_rect controls_bounds;
	ld_rect back;
	ld_rect port;
	ld_rect hint;
	float layout_scale;

	df_c64_screen_part hot;
	df_c64_screen_part tracked;
	bool pressed;
} df_c64_screen_state;

/* One per main view, with a stable address while its framebuffer borrows the pixels. */
typedef struct df_c64_picture_state
{
	uint32_t pixels[C64_FRAME_WIDTH * C64_FRAME_HEIGHT];
	uint64_t session_generation;
	uint64_t frame_number;
	c64_session_status status;
} df_c64_picture_state;

/* Initializes *s for display. Does not allocate. UI thread. */
void df_c64_screen_init(df_c64_screen_state* s, struct df_display_state* display, bool other_screen);

void df_c64_picture_clear(df_c64_picture_state* s, ui_view* view, uint32_t fb_id);
/* Copies the latest published frame. Returns true if the controls' status changed. UI thread. */
bool df_c64_picture_sync(df_c64_picture_state* s, ui_view* view, uint32_t fb_id, struct df_display_state* display);

/* Paints the Back, Joystick Port, and Keys Help bar (or failure message) into p. UI thread (paint). */
void df_c64_screen_paint_controls(df_c64_screen_state* s, const ui_paint_event* p);

/* Handles UI_EV_POINTER on the controls bar. UI thread. */
uint32_t df_c64_screen_pointer(df_c64_screen_state* s, ui_view* view, const ui_input* in);

/* Answers UI_Q_SNAPSHOT for the C64 screen and controls. UI thread. */
uint32_t df_c64_screen_snapshot(const df_c64_screen_state* s, ui_reply* reply);

#ifdef __cplusplus
}
#endif

#endif
