// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The screen recorder, for tutorial videos made from the running application: its window's client area -
// menus, bubbles and the pointer included where the platform can ask the desktop for them, as Windows can
// (platform_win_record.c), and as the window itself draws it where it cannot, as on Linux
// (platform_linux_app.c) - written to an MP4 at a steady rate until it is stopped, with the pointer and clicks a
// script shows drawn in, and the moments it names written beside the movie. What the application asks of it; the
// capture is the platform's and the encoder the movie writer's (av_movie_writer.h). What both platforms share is
// app_record.c's: the script's pointer, the ring a click spreads, the markers file, and the recorder that polls a
// window's own pixels.

#ifndef DF_APP_RECORD_H
#define DF_APP_RECORD_H

#include "df_base.h"
#include "libdesktop/sys/sync.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* The rate a recording is made at: one Movie mixer makes movies at, so a recording joins a movie with no frame
   repeated or dropped unevenly. */
enum
{
	DF_SCREEN_RECORDING_FRAME_RATE = 30
};

/* The ring a click spreads from its pointer: Diffractor's accent, smoothed at its edges, opacity of it over what
   is under. It takes this long to spread and fade. */
static const double DF_CLICK_RING_SECONDS = 0.45;

/* What a platform that records the window's own pixels asks on the UI thread for each frame. */
typedef ld_point (*df_record_origin_fn)(void* ctx);
typedef bool (*df_record_pointer_fn)(void* ctx, ld_point* out);
typedef const df_image* (*df_capture_frame_fn)(void* ctx);

typedef struct df_screen_recording_request
{
	/* The window whose client area is recorded (pf_window_open key, e.g. DF_WINDOW_MAIN). */
	uint64_t window;
	dd_string path;
	int32_t frame_rate; /* 0: DF_SCREEN_RECORDING_FRAME_RATE */
	/* Stops by itself once this long has been written; 0 records until stop(). */
	double seconds;
	/* Draws the system pointer into the frames, where it is over the window. */
	bool draw_pointer;
	/* Holds the window still for an audience while it records: above every other window, with square corners and no
	   border. Where a platform cannot hold a window so, it records the window as it is. */
	bool present_window;
	/* Optional callbacks for window-pixel capture (called on the UI thread). */
	df_record_origin_fn client_origin;
	void* client_origin_ctx;
	df_record_pointer_fn window_pointer;
	void* window_pointer_ctx;
} df_screen_recording_request;

typedef struct df_screen_recording df_screen_recording;

typedef struct df_screen_recording_ops
{
	bool (*is_finished)(const df_screen_recording* rec);
	void (*stop)(df_screen_recording* rec);
	void (*destroy)(df_screen_recording* rec);
	dd_string (*summary)(const df_screen_recording* rec, dd_slice_u8 out);
	double (*elapsed)(const df_screen_recording* rec);
	void (*pointer)(df_screen_recording* rec, bool shown, ld_point screen, double glide_seconds);
	void (*click)(df_screen_recording* rec);
	void (*mark)(df_screen_recording* rec, dd_string name);
} df_screen_recording_ops;

struct df_screen_recording
{
	const df_screen_recording_ops* ops;
};

/* Starts recording on a thread of its own. Returns NULL where the platform cannot record. Caller destroys with
   df_screen_recording_destroy. Any thread. */
df_screen_recording* df_start_screen_recording(const df_screen_recording_request* request);

/* Records a window by polling its pixels: capture gives the window as it draws itself now, as a retained df_image,
   and is called on the UI thread, once for each frame it is asked for. Caller destroys with
   df_screen_recording_destroy. Any thread. */
df_screen_recording* df_start_window_recording(const df_screen_recording_request* request, df_capture_frame_fn capture,
                                               void* capture_ctx);

/* True once the recording has ended by itself: its length written, or a failure. Any thread. */
bool df_screen_recording_is_finished(const df_screen_recording* rec);

/* Ends the recording and finishes its file, waiting for both. Safe to call more than once. Any thread. */
void df_screen_recording_stop(df_screen_recording* rec);

/* Stops the recording if still running and frees its block. Null is ignored. Any thread. */
void df_screen_recording_destroy(df_screen_recording* rec);

/* What was written, or why nothing was, in one line for out. Final once stopped. Any thread. */
dd_string df_screen_recording_summary(const df_screen_recording* rec, dd_slice_u8 out);

/* Seconds into the movie now: where a frame captured now lands. Negative until the first frame is captured.
   Any thread. */
double df_screen_recording_elapsed(const df_screen_recording* rec);

/* A pointer drawn at screen, gliding there from where it was over glide_seconds; shown=false hides it. Any thread. */
void df_screen_recording_pointer(df_screen_recording* rec, bool shown, ld_point screen, double glide_seconds);

/* A ring spreads from the drawn pointer, as a click shows. Any thread. */
void df_screen_recording_click(df_screen_recording* rec);

/* Names this moment of the movie. Written to <movie>.markers.txt once finished. Any thread. */
void df_screen_recording_mark(df_screen_recording* rec, dd_string name);

/* Where a recording's markers are written (<folder>/<stem>.markers.txt), into out. Any thread. */
dd_string df_screen_recording_markers_path(dd_string movie_path, dd_slice_u8 out);

/* The bitrate a recording is written at (0.25 bpp, capped at 60 Mbps). Any thread. */
int32_t df_screen_recording_bitrate(ld_size extent, int32_t frame_rate);

/* ---- Scripted pointer, click ring, and markers --------------------------------------------------------------- */

typedef struct df_scripted_pointer
{
	bool shown;
	ld_point from;
	ld_point to;
	double move_start;
	double move_seconds;
	double click_at;
} df_scripted_pointer;

ld_point df_scripted_pointer_at(const df_scripted_pointer* p, double t);

typedef struct df_click_ring
{
	ld_point center;
	double radius;
	double thickness;
	double opacity;
} df_click_ring;

ld_rect df_click_ring_bounds(const df_click_ring* r);

typedef struct df_recording_marker
{
	double seconds;
	char name[DF_LINE_CAP];
} df_recording_marker;

typedef struct df_recording_script_view
{
	df_scripted_pointer pointer;
	ld_point click_point;
} df_recording_script_view;

typedef struct df_recording_script
{
	sys_mutex mutex;
	df_scripted_pointer pointer;
	ld_point click_point;
	df_array markers; /* df_recording_marker */
} df_recording_script;

void df_recording_script_init(df_recording_script* s);
void df_recording_script_free(df_recording_script* s);
void df_recording_script_pointer(df_recording_script* s, bool shown, ld_point screen, double glide_seconds, double now);
void df_recording_script_click(df_recording_script* s, double now);
void df_recording_script_mark(df_recording_script* s, dd_string name, double now);
df_recording_script_view df_recording_script_current(df_recording_script* s);
bool df_recording_script_ring(const df_recording_script_view* v, double t, int32_t cell, df_click_ring* out);
bool df_recording_script_write_markers(df_recording_script* s, dd_string movie_path, double length);

/* Draws the ring into frame, over what is under it. */
void df_draw_click_ring(df_image* frame, const df_click_ring* ring);

/* Draws an arrow pointer with its tip at tip into frame: white with a dark edge, smoothed. */
void df_draw_pointer_arrow(df_image* frame, ld_point tip, int32_t cell);

#ifdef __cplusplus
}
#endif

#endif
