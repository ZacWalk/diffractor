// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What every screen recorder shares. The pointer a script shows, gliding and clicking, and the ring a click
// spreads, drawn into a frame; the moments a script names and the markers file they are written to; and the recorder
// of a platform that can only read a window's own pixels, which asks the UI thread for each frame at a steady rate
// and encodes on a worker of its own, writing every frame the wall clock has reached so a script's timings stay true
// in the movie.

#include "app_record.h"

#include "av_movie_writer.h"
#include "df_async.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Dispatchers --------------------------------------------------------------------------------------------- */

bool df_screen_recording_is_finished(const df_screen_recording* rec)
{
	return rec == NULL || rec->ops->is_finished(rec);
}

void df_screen_recording_stop(df_screen_recording* rec)
{
	if (rec != NULL)
	{
		rec->ops->stop(rec);
	}
}

void df_screen_recording_destroy(df_screen_recording* rec)
{
	if (rec != NULL)
	{
		rec->ops->destroy(rec);
	}
}

dd_string df_screen_recording_summary(const df_screen_recording* rec, dd_slice_u8 out)
{
	if (rec == NULL)
	{
		return df_text_copy(out, df_string_empty());
	}
	return rec->ops->summary(rec, out);
}

double df_screen_recording_elapsed(const df_screen_recording* rec)
{
	if (rec == NULL)
	{
		return -1.0;
	}
	return rec->ops->elapsed(rec);
}

void df_screen_recording_pointer(df_screen_recording* rec, bool shown, ld_point screen, double glide_seconds)
{
	if (rec != NULL)
	{
		rec->ops->pointer(rec, shown, screen, glide_seconds);
	}
}

void df_screen_recording_click(df_screen_recording* rec)
{
	if (rec != NULL)
	{
		rec->ops->click(rec);
	}
}

void df_screen_recording_mark(df_screen_recording* rec, dd_string name)
{
	if (rec != NULL)
	{
		rec->ops->mark(rec, name);
	}
}

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

dd_string df_screen_recording_markers_path(dd_string movie_path, dd_slice_u8 out)
{
	const dd_string folder = sys_path_folder(movie_path);
	const dd_string stem = df_path_stem(movie_path);
	char combined[DF_PATH_CAP];
	char name_buf[DF_NAME_CAP];
	snprintf(name_buf, sizeof name_buf, "%.*s.markers.txt", (int)stem.len, stem.p != NULL ? (const char*)stem.p : "");
	const dd_string joined = df_path_combine(folder, df_cs(name_buf), dd_slice_of((uint8_t*)combined, sizeof combined));
	return df_text_copy(out, joined);
}

int32_t df_screen_recording_bitrate(ld_size extent, int32_t frame_rate)
{
	static const double bits_per_pixel = 0.25;
	static const double most = 60000000.0;
	const double raw = (double)extent.width * (double)extent.height * (double)frame_rate * bits_per_pixel;
	const double clamped = raw < most ? raw : most;
	return (int32_t)clamped;
}

/* ---- Scripted pointer, click ring, and markers --------------------------------------------------------------- */

ld_point df_scripted_pointer_at(const df_scripted_pointer* p, double t)
{
	if (p->move_seconds <= 0.0 || t >= p->move_start + p->move_seconds)
	{
		return p->to;
	}
	if (t <= p->move_start)
	{
		return p->from;
	}

	const double u = (t - p->move_start) / p->move_seconds;
	const double eased = u * u * (3.0 - 2.0 * u);
	ld_point pt;
	pt.x = p->from.x + (int32_t)llround((double)(p->to.x - p->from.x) * eased);
	pt.y = p->from.y + (int32_t)llround((double)(p->to.y - p->from.y) * eased);
	return pt;
}

ld_rect df_click_ring_bounds(const df_click_ring* r)
{
	const int32_t reach = (int32_t)ceil(r->radius + r->thickness) + 1;
	ld_rect rc;
	rc.left = r->center.x - reach;
	rc.top = r->center.y - reach;
	rc.right = r->center.x + reach + 1;
	rc.bottom = r->center.y + reach + 1;
	return rc;
}

void df_recording_script_init(df_recording_script* s)
{
	memset(s, 0, sizeof *s);
	s->pointer.click_at = -1.0;
	df_array_init(&s->markers, sizeof(df_recording_marker));
}

void df_recording_script_free(df_recording_script* s)
{
	df_array_free(&s->markers);
}

void df_recording_script_pointer(df_recording_script* s, bool shown, ld_point screen, double glide_seconds, double now)
{
	sys_mutex_lock_exclusive(&s->mutex);
	if (!shown)
	{
		s->pointer.shown = false;
		sys_mutex_unlock_exclusive(&s->mutex);
		return;
	}

	s->pointer.from = s->pointer.shown ? df_scripted_pointer_at(&s->pointer, now) : screen;
	s->pointer.to = screen;
	s->pointer.move_start = now;
	s->pointer.move_seconds = s->pointer.shown ? (glide_seconds > 0.0 ? glide_seconds : 0.0) : 0.0;
	s->pointer.shown = true;
	sys_mutex_unlock_exclusive(&s->mutex);
}

void df_recording_script_click(df_recording_script* s, double now)
{
	sys_mutex_lock_exclusive(&s->mutex);
	s->pointer.click_at = now;
	s->click_point = df_scripted_pointer_at(&s->pointer, now);
	sys_mutex_unlock_exclusive(&s->mutex);
}

void df_recording_script_mark(df_recording_script* s, dd_string name, double now)
{
	sys_mutex_lock_exclusive(&s->mutex);
	df_recording_marker* m = (df_recording_marker*)df_array_push(&s->markers);
	if (m != NULL)
	{
		m->seconds = now;
		df_text_copy(dd_slice_of((uint8_t*)m->name, sizeof m->name), name);
	}
	sys_mutex_unlock_exclusive(&s->mutex);
}

df_recording_script_view df_recording_script_current(df_recording_script* s)
{
	df_recording_script_view v;
	sys_mutex_lock_shared(&s->mutex);
	v.pointer = s->pointer;
	v.click_point = s->click_point;
	sys_mutex_unlock_shared(&s->mutex);
	return v;
}

bool df_recording_script_ring(const df_recording_script_view* v, double t, int32_t cell, df_click_ring* out)
{
	const double age = t - v->pointer.click_at;
	if (!v->pointer.shown || v->pointer.click_at < 0.0 || age < 0.0 || age >= DF_CLICK_RING_SECONDS)
	{
		return false;
	}

	const double progress = age / DF_CLICK_RING_SECONDS;
	const double spread = 1.0 - (1.0 - progress) * (1.0 - progress);
	out->center = v->click_point;
	out->radius = (double)cell * (0.12 + 0.5 * spread);
	const double thick = (double)cell * 0.07;
	out->thickness = thick > 2.0 ? thick : 2.0;
	out->opacity = 0.9 * (1.0 - progress);
	return true;
}

bool df_recording_script_write_markers(df_recording_script* s, dd_string movie_path, double length)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_screen_recording_markers_path(movie_path,
	                                                        dd_slice_of((uint8_t*)path_buf, sizeof path_buf));

	df_array buf;
	df_array_init(&buf, 1);

	sys_mutex_lock_shared(&s->mutex);
	for (size_t i = 0; i < s->markers.count; ++i)
	{
		const df_recording_marker* m = (const df_recording_marker*)df_array_at(&s->markers, i);
		char line[DF_LINE_CAP + 32];
		const int n = snprintf(line, sizeof line, "%.3f\t%s\n", m->seconds, m->name);
		if (n > 0)
		{
			(void)df_array_append(&buf, dd_view_of((const uint8_t*)line, (size_t)n));
		}
	}
	sys_mutex_unlock_shared(&s->mutex);

	char end_line[64];
	const int end_n = snprintf(end_line, sizeof end_line, "%.3f\tend\n", length);
	if (end_n > 0)
	{
		(void)df_array_append(&buf, dd_view_of((const uint8_t*)end_line, (size_t)end_n));
	}

	sys_file f;
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_READ, 0, true};
	dd_status st = sys_file_open(path, mode, &f, NULL);
	if (st == DD_OK)
	{
		size_t done = 0;
		const dd_view_u8 data = df_array_bytes(&buf);
		st = sys_file_write_at(&f, 0, data, &done, NULL);
		if (st == DD_OK && done != data.len)
		{
			st = DD_IO;
		}
		if (st == DD_OK)
		{
			st = sys_file_flush(&f, NULL);
		}
		sys_file_close(&f);
	}
	df_array_free(&buf);

	if (st != DD_OK)
	{
		char msg[DF_PATH_CAP + 64];
		snprintf(msg, sizeof msg, "Recording's markers could not be written to %.*s", (int)path.len,
		         path.p != NULL ? (const char*)path.p : "");
		df_log(df_cs("df_recording_script_write_markers"), df_cs(msg));
		return false;
	}

	return true;
}

/* ---- Drawing helpers ----------------------------------------------------------------------------------------- */

static inline uint8_t blend_u8(uint8_t under, uint8_t over, double amount)
{
	return (uint8_t)llround((double)under + ((double)over - (double)under) * amount);
}

void df_draw_click_ring(df_image* frame, const df_click_ring* ring)
{
	static const uint8_t ring_blue = 0xff;
	static const uint8_t ring_green = 0x9e;
	static const uint8_t ring_red = 0x4a;

	const int32_t w = frame->pixels.width;
	const int32_t h = frame->pixels.height;
	const ld_rect bounds = df_click_ring_bounds(ring);
	const int32_t y0 = df_max_i32(0, bounds.top);
	const int32_t y1 = df_min_i32(h, bounds.bottom);
	const int32_t x0 = df_max_i32(0, bounds.left);
	const int32_t x1 = df_min_i32(w, bounds.right);

	for (int32_t y = y0; y < y1; ++y)
	{
		uint8_t* const line = frame->pixels.pixels + (size_t)y * (size_t)frame->pixels.stride;
		for (int32_t x = x0; x < x1; ++x)
		{
			const double distance = hypot((double)(x - ring->center.x), (double)(y - ring->center.y));
			const double raw_cov = ring->thickness / 2.0 + 0.5 - fabs(distance - ring->radius);
			const double coverage = df_clamp_f64(raw_cov, 0.0, 1.0) * ring->opacity;
			if (coverage <= 0.0)
			{
				continue;
			}

			uint8_t* const pixel = line + (size_t)x * 4u;
			pixel[0] = blend_u8(pixel[0], ring_blue, coverage);
			pixel[1] = blend_u8(pixel[1], ring_green, coverage);
			pixel[2] = blend_u8(pixel[2], ring_red, coverage);
		}
	}
}

typedef struct arrow_pt
{
	double x;
	double y;
} arrow_pt;

static const arrow_pt arrow_outline[7] = {{0.0, 0.0},  {0.0, 16.0}, {4.0, 12.0}, {7.0, 19.0},
                                          {9.0, 18.0}, {6.0, 11.0}, {11.0, 11.0}};
static const double arrow_grid_height = 19.0;

static double distance_to_segment(double px, double py, arrow_pt a, arrow_pt b)
{
	const double dx = b.x - a.x;
	const double dy = b.y - a.y;
	const double length_sq = dx * dx + dy * dy;
	const double along = length_sq > 0.0 ? df_clamp_f64(((px - a.x) * dx + (py - a.y) * dy) / length_sq, 0.0, 1.0)
	                                     : 0.0;
	return hypot(px - (a.x + along * dx), py - (a.y + along * dy));
}

void df_draw_pointer_arrow(df_image* frame, ld_point tip, int32_t cell)
{
	const int32_t w = frame->pixels.width;
	const int32_t h = frame->pixels.height;
	const double scale = 0.6 * (double)cell / arrow_grid_height;
	const double edge = scale * 1.1 > 1.25 ? scale * 1.1 : 1.25;

	arrow_pt points[7];
	double left = DBL_MAX;
	double top = DBL_MAX;
	double right = -DBL_MAX;
	double bottom = -DBL_MAX;

	for (size_t i = 0; i < 7; ++i)
	{
		points[i].x = (double)tip.x + arrow_outline[i].x * scale;
		points[i].y = (double)tip.y + arrow_outline[i].y * scale;
		if (points[i].x < left)
		{
			left = points[i].x;
		}
		if (points[i].x > right)
		{
			right = points[i].x;
		}
		if (points[i].y < top)
		{
			top = points[i].y;
		}
		if (points[i].y > bottom)
		{
			bottom = points[i].y;
		}
	}

	const double reach = edge + 1.0;
	const int32_t y0 = df_max_i32(0, (int32_t)floor(top - reach));
	const int32_t y1 = df_min_i32(h, (int32_t)ceil(bottom + reach));
	const int32_t x0 = df_max_i32(0, (int32_t)floor(left - reach));
	const int32_t x1 = df_min_i32(w, (int32_t)ceil(right + reach));

	for (int32_t y = y0; y < y1; ++y)
	{
		uint8_t* const line = frame->pixels.pixels + (size_t)y * (size_t)frame->pixels.stride;
		for (int32_t x = x0; x < x1; ++x)
		{
			const double px = (double)x + 0.5;
			const double py = (double)y + 0.5;
			double nearest = DBL_MAX;
			bool inside = false;

			for (size_t i = 0; i < 7; ++i)
			{
				const arrow_pt a = points[i];
				const arrow_pt b = points[(i + 1) % 7];
				const double d = distance_to_segment(px, py, a, b);
				if (d < nearest)
				{
					nearest = d;
				}
				if ((a.y > py) != (b.y > py) && px < (b.x - a.x) * (py - a.y) / (b.y - a.y) + a.x)
				{
					inside = !inside;
				}
			}

			const double distance = inside ? -nearest : nearest;
			const double dark = df_clamp_f64(edge + 0.5 - distance, 0.0, 1.0);
			const double light = df_clamp_f64(0.5 - distance, 0.0, 1.0);
			if (dark <= 0.0)
			{
				continue;
			}

			uint8_t* const pixel = line + (size_t)x * 4u;
			for (int c = 0; c < 3; ++c)
			{
				pixel[c] = blend_u8(pixel[c], 0x18, dark);
				pixel[c] = blend_u8(pixel[c], 0xff, light);
			}
		}
	}
}

/* ---- Window pixel-polling recorder --------------------------------------------------------------------------- */

typedef struct window_frame
{
	const df_image* pixels; /* retained */
	ld_point origin;
	bool has_pointer;
	ld_point pointer;
} window_frame;

typedef struct frame_request
{
	df_shared shared; /* refs: the recorder's thread, and the UI post's */
	sys_mutex mutex;
	sys_event done_event;
	window_frame frame;
	bool done;
	/* The recorder's thread waits for the frame: it clears this when it stops waiting, so a post that runs later -
	   the recording stopped, or destroyed - captures nothing and reads nothing of the recording. */
	bool wanted;
	df_capture_frame_fn capture;
	void* capture_ctx;
	df_record_origin_fn origin_fn;
	void* origin_ctx;
	df_record_pointer_fn pointer_fn;
	void* pointer_ctx;
} frame_request;

static void frame_request_release_fn(df_shared* s)
{
	frame_request* r = (frame_request*)s;
	df_image_release(r->frame.pixels);
	sys_event_destroy(&r->done_event);
}

static void frame_request_drop(void* block)
{
	frame_request* req = (frame_request*)block;
	df_shared_release(&req->shared);
}

typedef struct df_window_recording
{
	df_screen_recording base;
	const dd_allocator* alloc;
	df_screen_recording_request request;
	char path_buf[DF_PATH_CAP];
	df_capture_frame_fn capture;
	void* capture_ctx;
	uint32_t stopping; /* atomic */
	uint32_t finished; /* atomic */
	sys_mutex time_mutex;
	bool has_started;
	uint64_t started_ns;
	sys_mutex summary_mutex;
	char summary[DF_LINE_CAP];
	df_recording_script script;
	sys_thread thread;
} df_window_recording;

static double win_rec_elapsed(const df_screen_recording* rec)
{
	df_window_recording* r = (df_window_recording*)(uintptr_t)rec;
	sys_mutex_lock_shared(&r->time_mutex);
	const bool started = r->has_started;
	const uint64_t s_ns = r->started_ns;
	sys_mutex_unlock_shared(&r->time_mutex);
	if (!started)
	{
		return -1.0;
	}
	const uint64_t now_ns = sys_monotonic_ns();
	return (double)(now_ns - s_ns) / 1e9;
}

static bool win_rec_is_finished(const df_screen_recording* rec)
{
	const df_window_recording* r = (const df_window_recording*)rec;
	return sys_atomic_load_u32(&r->finished) != 0;
}

static void win_rec_stop(df_screen_recording* rec)
{
	df_window_recording* r = (df_window_recording*)rec;
	sys_atomic_store_u32(&r->stopping, 1u);
	sys_thread_join(&r->thread);
}

static void win_rec_destroy(df_screen_recording* rec)
{
	df_window_recording* r = (df_window_recording*)rec;
	win_rec_stop(rec);
	df_recording_script_free(&r->script);
	dd_free(r->alloc, r, sizeof *r);
}

static dd_string win_rec_summary(const df_screen_recording* rec, dd_slice_u8 out)
{
	df_window_recording* r = (df_window_recording*)(uintptr_t)rec;
	sys_mutex_lock_shared(&r->summary_mutex);
	const dd_string res = df_text_copy(out, df_cs(r->summary));
	sys_mutex_unlock_shared(&r->summary_mutex);
	return res;
}

static void win_rec_pointer(df_screen_recording* rec, bool shown, ld_point screen, double glide_seconds)
{
	df_window_recording* r = (df_window_recording*)rec;
	const double t = win_rec_elapsed(rec);
	df_recording_script_pointer(&r->script, shown, screen, glide_seconds, t > 0.0 ? t : 0.0);
}

static void win_rec_click(df_screen_recording* rec)
{
	df_window_recording* r = (df_window_recording*)rec;
	const double t = win_rec_elapsed(rec);
	df_recording_script_click(&r->script, t > 0.0 ? t : 0.0);
}

static void win_rec_mark(df_screen_recording* rec, dd_string name)
{
	df_window_recording* r = (df_window_recording*)rec;
	const double t = win_rec_elapsed(rec);
	df_recording_script_mark(&r->script, name, t > 0.0 ? t : 0.0);
}

static const df_screen_recording_ops window_recording_ops = {
	.is_finished = win_rec_is_finished,
	.stop = win_rec_stop,
	.destroy = win_rec_destroy,
	.summary = win_rec_summary,
	.elapsed = win_rec_elapsed,
	.pointer = win_rec_pointer,
	.click = win_rec_click,
	.mark = win_rec_mark,
};

static void capture_on_ui(void* block)
{
	frame_request* req = (frame_request*)block;

	sys_mutex_lock_shared(&req->mutex);
	const bool wanted = req->wanted;
	sys_mutex_unlock_shared(&req->mutex);

	window_frame wf;
	memset(&wf, 0, sizeof wf);

	if (wanted)
	{
		wf.pixels = req->capture(req->capture_ctx);
		if (req->origin_fn != NULL)
		{
			wf.origin = req->origin_fn(req->origin_ctx);
		}
		if (req->pointer_fn != NULL)
		{
			wf.has_pointer = req->pointer_fn(req->pointer_ctx, &wf.pointer);
		}
	}

	sys_mutex_lock_exclusive(&req->mutex);
	req->frame = wf;
	req->done = true;
	sys_event_set(&req->done_event);
	sys_mutex_unlock_exclusive(&req->mutex);

	df_shared_release(&req->shared);
}

static window_frame capture_frame(df_window_recording* r)
{
	window_frame out;
	memset(&out, 0, sizeof out);

	frame_request* req = (frame_request*)df_shared_alloc(sizeof *req, DF_SHARED_FRAME_REQUEST,
	                                                     frame_request_release_fn);
	if (req == NULL)
	{
		return out;
	}

	if (sys_event_init(&req->done_event, true, false, NULL) != DD_OK)
	{
		df_shared_release(&req->shared);
		return out;
	}

	req->capture = r->capture;
	req->capture_ctx = r->capture_ctx;
	req->origin_fn = r->request.client_origin;
	req->origin_ctx = r->request.client_origin_ctx;
	req->pointer_fn = r->request.window_pointer;
	req->pointer_ctx = r->request.window_pointer_ctx;
	req->wanted = true;

	(void)df_shared_retain(&req->shared);
	if (df_ui_post_owned(capture_on_ui, req, frame_request_drop) != DD_OK)
	{
		df_shared_release(&req->shared);
		return out;
	}

	const uint64_t deadline_ns = sys_monotonic_ns() + UINT64_C(3000000000);
	while (sys_atomic_load_u32(&r->stopping) == 0 && sys_monotonic_ns() < deadline_ns)
	{
		sys_mutex_lock_shared(&req->mutex);
		const bool is_done = req->done;
		sys_mutex_unlock_shared(&req->mutex);
		if (is_done)
		{
			break;
		}
		(void)sys_event_wait(&req->done_event, 10u);
	}

	sys_mutex_lock_exclusive(&req->mutex);
	req->wanted = false;
	if (req->done)
	{
		out = req->frame;
		req->frame.pixels = NULL;
	}
	sys_mutex_unlock_exclusive(&req->mutex);

	df_shared_release(&req->shared);
	return out;
}

static void pause_until_ns(df_window_recording* r, uint64_t target_ns)
{
	while (sys_atomic_load_u32(&r->stopping) == 0)
	{
		const uint64_t now_ns = sys_monotonic_ns();
		if (now_ns >= target_ns)
		{
			return;
		}
		const uint64_t rem_ms = (target_ns - now_ns) / UINT64_C(1000000);
		sys_sleep_ms(rem_ms > 10u ? 10u : (rem_ms > 0u ? (uint32_t)rem_ms : 1u));
	}
}

static void compose_frame(df_window_recording* r, const window_frame* frame, ld_size extent, double t,
                          df_image* picture)
{
	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint32_t* const dst = (uint32_t*)(void*)(picture->pixels.pixels + (size_t)y * (size_t)picture->pixels.stride);
		for (int32_t x = 0; x < extent.width; ++x)
		{
			dst[x] = UINT32_C(0xFF000000);
		}
	}

	const int32_t rows = df_min_i32(frame->pixels->pixels.height, extent.height);
	const size_t row_bytes = (size_t)df_min_i32(frame->pixels->pixels.width, extent.width) * 4u;
	for (int32_t y = 0; y < rows; ++y)
	{
		memcpy(picture->pixels.pixels + (size_t)y * (size_t)picture->pixels.stride,
		       frame->pixels->pixels.pixels + (size_t)y * (size_t)frame->pixels->pixels.stride, row_bytes);
	}

	const int32_t raw_cell = (int32_t)llround(48.0 * (double)extent.height / 1080.0);
	const int32_t cell = raw_cell > 24 ? raw_cell : 24;

	if (r->request.draw_pointer && frame->has_pointer && frame->pointer.x >= 0 && frame->pointer.y >= 0 &&
	    frame->pointer.x < extent.width && frame->pointer.y < extent.height)
	{
		df_draw_pointer_arrow(picture, frame->pointer, cell * 2 / 3);
	}

	const df_recording_script_view script = df_recording_script_current(&r->script);
	df_click_ring ring;
	if (df_recording_script_ring(&script, t, cell, &ring))
	{
		ring.center.x -= frame->origin.x;
		ring.center.y -= frame->origin.y;
		df_draw_click_ring(picture, &ring);
	}

	if (script.pointer.shown)
	{
		ld_point tip = df_scripted_pointer_at(&script.pointer, t);
		tip.x -= frame->origin.x;
		tip.y -= frame->origin.y;
		df_draw_pointer_arrow(picture, tip, cell);
	}
}

static void finish_recording(df_window_recording* r, dd_string msg)
{
	df_log(df_cs("df_window_recording"), msg);
	sys_mutex_lock_exclusive(&r->summary_mutex);
	df_text_copy(dd_slice_of((uint8_t*)r->summary, sizeof r->summary), msg);
	sys_mutex_unlock_exclusive(&r->summary_mutex);
	sys_atomic_store_u32(&r->finished, 1u);
}

static void win_record_thread(void* ctx)
{
	df_window_recording* r = (df_window_recording*)ctx;
	static const double give_up_seconds = 2.0;

	const int32_t fps = r->request.frame_rate > 0 ? r->request.frame_rate : DF_SCREEN_RECORDING_FRAME_RATE;
	const uint64_t started_ns = sys_monotonic_ns();
	sys_mutex_lock_exclusive(&r->time_mutex);
	r->started_ns = started_ns;
	r->has_started = true;
	sys_mutex_unlock_exclusive(&r->time_mutex);

	window_frame current;
	memset(&current, 0, sizeof current);

	for (int tries = 0; tries < 10 && current.pixels == NULL && sys_atomic_load_u32(&r->stopping) == 0; ++tries)
	{
		current = capture_frame(r);
		if (current.pixels == NULL)
		{
			pause_until_ns(r, sys_monotonic_ns() + UINT64_C(100000000));
		}
	}

	if (current.pixels == NULL)
	{
		finish_recording(r, sys_atomic_load_u32(&r->stopping) != 0
		                        ? df_cs("Recording failed: it was stopped before the window gave a frame")
		                        : df_cs("Recording failed: there is no window to record"));
		return;
	}

	const ld_size extent = {(int32_t)((uint32_t)current.pixels->pixels.width & ~1u),
	                        (int32_t)((uint32_t)current.pixels->pixels.height & ~1u)};
	if (extent.width < 16 || extent.height < 16)
	{
		df_image_release(current.pixels);
		finish_recording(r, df_cs("Recording failed: the window has no client area to record"));
		return;
	}

	df_movie_writer_request mreq;
	memset(&mreq, 0, sizeof mreq);
	mreq.path = r->request.path;
	mreq.extent = extent;
	mreq.frame_rate = fps;
	mreq.video_bitrate = df_screen_recording_bitrate(extent, fps);

	df_movie_writer* writer = df_create_movie_writer(&mreq);
	if (writer == NULL)
	{
		char msg[DF_LINE_CAP];
		const dd_slice_u8 buffer = dd_slice_of(msg, sizeof msg);
		(void)df_text_copy(buffer, df_cs("Recording failed: no movie can be written to "));
		const dd_string reason = df_text_append(buffer, df_cs(r->path_buf));
		df_image_release(current.pixels);
		finish_recording(r, reason);
		return;
	}

	df_image* picture = df_image_create(DD_PIXEL_BGRX8, extent.width, extent.height);
	if (picture == NULL)
	{
		df_movie_writer_abandon(writer);
		df_movie_writer_destroy(writer);
		df_image_release(current.pixels);
		finish_recording(r, df_cs("Recording failed: no memory for a frame"));
		return;
	}

	const int64_t max_frames = r->request.seconds > 0.0 ? ((int64_t)llround(r->request.seconds * (double)fps) > 1
	                                                           ? (int64_t)llround(r->request.seconds * (double)fps)
	                                                           : 1)
	                                                    : INT64_MAX;

	int64_t written = 0;
	int64_t captures = 0;
	int64_t late = 0;
	int64_t lost = 0;
	double capture_seconds = 0.0;
	char failure[DF_LINE_CAP];
	failure[0] = '\0';

	while (sys_atomic_load_u32(&r->stopping) == 0 && written < max_frames)
	{
		const double capture_started = win_rec_elapsed(&r->base);
		if (captures > 0)
		{
			window_frame next = capture_frame(r);
			if (next.pixels != NULL)
			{
				df_image_release(current.pixels);
				current = next;
				lost = 0;
			}
			else if (++lost > (int64_t)(give_up_seconds * (double)fps))
			{
				break;
			}
		}

		capture_seconds += win_rec_elapsed(&r->base) - capture_started;
		++captures;
		compose_frame(r, &current, extent, capture_started, picture);

		const int64_t elapsed_frames = (int64_t)(win_rec_elapsed(&r->base) * (double)fps);
		const int64_t due = elapsed_frames < max_frames - 1 ? elapsed_frames : max_frames - 1;
		if (due > written)
		{
			late += due - written;
		}

		for (; written <= due; ++written)
		{
			if (!df_movie_writer_write_frame(writer, picture, (double)written / (double)fps))
			{
				(void)df_movie_writer_last_error(writer, dd_slice_of((uint8_t*)failure, sizeof failure));
				break;
			}
		}

		if (failure[0] != '\0')
		{
			break;
		}

		const uint64_t target_ns = started_ns + (uint64_t)((double)written / (double)fps * 1e9);
		pause_until_ns(r, target_ns);
	}

	df_image_release(picture);
	df_image_release(current.pixels);

	if (failure[0] != '\0')
	{
		char msg[DF_LINE_CAP];
		const dd_slice_u8 msg_out = dd_slice_of(msg, sizeof msg);
		(void)df_text_copy(msg_out, df_cs("Recording failed: "));
		const dd_string detail = df_text_append(msg_out, df_cs(failure));
		df_movie_writer_abandon(writer);
		df_movie_writer_destroy(writer);
		finish_recording(r, detail);
		return;
	}

	if (written == 0)
	{
		df_movie_writer_abandon(writer);
		df_movie_writer_destroy(writer);
		finish_recording(r, df_cs("Recording failed: no frame was written"));
		return;
	}

	if (!df_movie_writer_close(writer))
	{
		char err[DF_LINE_CAP];
		char msg[DF_LINE_CAP];
		(void)df_movie_writer_last_error(writer, dd_slice_of((uint8_t*)err, sizeof err));
		df_movie_writer_destroy(writer);
		const dd_slice_u8 buffer = dd_slice_of(msg, sizeof msg);
		(void)df_text_copy(buffer, df_cs("Recording failed to finish "));
		(void)df_text_append(buffer, df_cs(r->path_buf));
		(void)df_text_append(buffer, df_cs(": "));
		finish_recording(r, df_text_append(buffer, df_cs(err)));
		return;
	}

	df_movie_writer_destroy(writer);

	const double length = (double)written / (double)fps;
	(void)df_recording_script_write_markers(&r->script, r->request.path, length);

	char summary[DF_LINE_CAP];
	const dd_slice_u8 buffer = dd_slice_of(summary, sizeof summary);
	(void)df_text_copy(buffer, df_cs("Recorded "));
	const dd_string prefix = df_text_append(buffer, df_cs(r->path_buf));
	snprintf(summary + prefix.len, sizeof summary - prefix.len,
	         ": %dx%d at %d fps, %.2f s in %" PRId64 " frames (%" PRId64
	         " late) from the window's own pixels, %.1f ms a capture",
	         extent.width, extent.height, fps, length, written, late,
	         captures > 0 ? capture_seconds * 1000.0 / (double)captures : 0.0);
	finish_recording(r, df_cs(summary));
}

df_screen_recording* df_start_window_recording(const df_screen_recording_request* request, df_capture_frame_fn capture,
                                               void* capture_ctx)
{
	if (request == NULL || capture == NULL)
	{
		return NULL;
	}

	const dd_allocator* alloc = df_alloc();
	df_window_recording* r = (df_window_recording*)dd_alloc(alloc, sizeof *r);
	if (r == NULL)
	{
		return NULL;
	}

	memset(r, 0, sizeof *r);
	r->base.ops = &window_recording_ops;
	r->alloc = alloc;
	r->request = *request;
	r->request.path = df_path_copy(dd_slice_of((uint8_t*)r->path_buf, sizeof r->path_buf), request->path);
	r->capture = capture;
	r->capture_ctx = capture_ctx;
	df_recording_script_init(&r->script);

	if (sys_thread_start(&r->thread, win_record_thread, r, NULL) != DD_OK)
	{
		finish_recording(r, df_cs("Recording failed: no thread to record on"));
	}

	return &r->base;
}
