// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Display state lifecycle, media loading, preview decoding, scrubber updates, and per-frame
// presentation state for the opened display.

#include "model_display.h"
#include "libdesktop/text/buffer.h"
#include "app_text.h"

#include "app.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/strings.h"
#include "metadata.h"
#include "model_index.h"
#include "model_internal.h"
#include "model_property.h"
#include "ui_panorama.h"
#include "util_interfaces.h"

#include <math.h>
#include <string.h>

static df_media_preview_state g_media_preview;
static bool g_media_preview_inited = false;
static uint32_t g_media_preview_epoch; /* atomic: bumped when the view closes */

df_media_preview_state* df_media_preview_instance(void)
{
	if (!g_media_preview_inited)
	{
		df_media_preview_state_init(&g_media_preview);
		g_media_preview_inited = true;
	}
	return &g_media_preview;
}

uint32_t df_media_preview_epoch(void)
{
	return sys_atomic_load_u32(&g_media_preview_epoch);
}

void df_media_preview_supersede(void)
{
	LD_CHECK(df_is_ui_thread());
	(void)sys_atomic_add_u32(&g_media_preview_epoch, 1);
}

bool df_media_preview_superseded(uint32_t epoch)
{
	return epoch != sys_atomic_load_u32(&g_media_preview_epoch) || df_file_handles_detached_read() != 0;
}

static void display_state_release_cb(df_shared* s)
{
	df_display_state* d = (df_display_state*)s;
	/* The last release runs on the UI thread while the window runs (df_shared_release hands a worker's to it), so the
	   textures the state put leave the window's table with it. */
	draw_textures* textures = df_ui_textures();

	if (d->c64 != NULL)
	{
		c64_session_stop(d->c64);
		c64_session_destroy(d->c64, df_alloc());
		d->c64 = NULL;
	}
	if (d->session != NULL)
	{
		df_av_session_release(d->session);
		d->session = NULL;
	}
	if (d->selected_texture1 != NULL)
	{
		df_texture_state_release(d->selected_texture1);
		d->selected_texture1 = NULL;
	}
	if (d->selected_texture2 != NULL)
	{
		df_texture_state_release(d->selected_texture2);
		d->selected_texture2 = NULL;
	}
	if (d->hover_surface != NULL)
	{
		df_image_release(d->hover_surface);
		d->hover_surface = NULL;
	}
	if (d->sid != NULL)
	{
		df_av_sid_render_release(d->sid);
		d->sid = NULL;
	}
	if (d->tracker != NULL)
	{
		df_tracker_tune_render_release(d->tracker);
		d->tracker = NULL;
	}
	df_tracker_channel_mix_free(&d->tracker_mix);
	df_av_media_info_free(&d->player_media_info);
	if (d->preview_buffer != NULL) txt_buffer_destroy(d->preview_buffer, df_alloc());
	df_array_free(&d->selected_item_data);
	if (d->has_document)
	{
		df_document_state_free(&d->document);
		d->has_document = false;
	}
	df_array_free(&d->archive_items);
	for (size_t i = 0; i < d->table_choice_count; ++i)
	{
		df_array_free(&d->table_choices[i].sizes);
	}
	for (size_t i = 0; i < d->subtitle_textures.count; ++i)
	{
		const df_subtitle_texture_entry* e = (const df_subtitle_texture_entry*)df_array_at(&d->subtitle_textures, i);
		if (e->surface != NULL)
		{
			df_image_release(e->surface);
		}
		if (textures != NULL && e->tex.generation != 0)
		{
			draw_textures_remove(textures, e->tex);
		}
	}
	df_array_free(&d->subtitle_textures);

	for (size_t i = 0; i < d->surfaces.count; ++i)
	{
		const df_image* const* surf = (const df_image* const*)df_array_at(&d->surfaces, i);
		if (*surf != NULL)
		{
			df_image_release(*surf);
		}
	}
	df_array_free(&d->surfaces);
	df_array_free(&d->collage_source_keys);
	df_display_free_collage_textures(d);
	df_array_free(&d->textures);
}

void df_display_free_collage_textures(df_display_state* self)
{
	draw_textures* textures = df_ui_textures();
	for (size_t i = 0; i < self->textures.count; ++i)
	{
		const draw_texture_ref ref = *(const draw_texture_ref*)df_array_at(&self->textures, i);
		if (textures != NULL && ref.generation != 0)
		{
			draw_textures_remove(textures, ref);
		}
	}
	df_array_clear(&self->textures);
}

df_display_state* df_display_state_create_in(const dd_allocator* alloc, df_common_display_state* common)
{
	df_display_state* d = (df_display_state*)df_shared_alloc_in(alloc, sizeof(df_display_state),
	                                                            DF_SHARED_DISPLAY_STATE, display_state_release_cb);
	if (d == NULL)
	{
		return NULL;
	}
	d->common = common;
	df_comparison_zoom_state_init(&d->comparison_zoom);
	df_array_init(&d->selected_item_data, sizeof(uint8_t));
	df_array_init(&d->archive_items, sizeof(df_archive_item));
	df_av_media_info_init(&d->player_media_info);
	d->hover_scrubber_pos = -1;
	d->last_scrubber_pos = -1;
	d->last_duration = -1;
	d->last_seconds = -1;
	d->audio_element_alpha = 1.0f;
	d->other_audio_element_alpha = 1.0f;
	d->sid_mix.solo = -1;
	df_tracker_channel_mix_init(&d->tracker_mix);
	d->tracker_drawn_time = -1.0;
	d->tracker_drawn_position = -1.0;
	d->tracker_follow = true;
	df_array_init(&d->subtitle_textures, sizeof(df_subtitle_texture_entry));
	df_array_init(&d->surfaces, sizeof(const df_image*));
	df_array_init(&d->collage_source_keys, sizeof(uint64_t));
	df_array_init(&d->textures, sizeof(draw_texture_ref));
	d->loading_alpha = 1.0f;
	d->loading_alpha_target = 1.0f;
	return d;
}

df_display_state* df_display_state_create(df_common_display_state* common)
{
	return df_display_state_create_in(df_alloc(), common);
}

const df_display_state* df_display_state_retain(const df_display_state* self)
{
	if (self == NULL)
	{
		return NULL;
	}
	LD_CHECK(self->shared.kind == DF_SHARED_DISPLAY_STATE);
	return (const df_display_state*)df_shared_retain(&self->shared);
}

void df_display_state_release(const df_display_state* self)
{
	if (self != NULL)
	{
		LD_CHECK(self->shared.kind == DF_SHARED_DISPLAY_STATE);
		df_shared_release(&self->shared);
	}
}

double df_display_state_media_end(const df_display_state* self)
{
	if (self == NULL)
	{
		return 0.0;
	}
	if (self->sid != NULL && self->player_media_info.has_audio)
	{
		const double sid_end = c64_sid_render_end_seconds(df_av_sid_render_handle(self->sid));
		return self->player_media_info.end < sid_end ? self->player_media_info.end : sid_end;
	}
	return self->player_media_info.end;
}

bool df_display_state_sid_has_ended(const df_display_state* self, double time_now)
{
	return self != NULL && self->sid != NULL && self->session != NULL &&
	       df_av_session_pos(self->session, time_now) >= c64_sid_render_end_seconds(df_av_sid_render_handle(self->sid));
}

bool df_display_state_can_seek_steps(const df_display_state* self)
{
	return self != NULL && self->is_one && df_display_state_can_play_media(self) &&
	       df_display_state_media_end(self) > df_display_state_media_start(self);
}

double df_display_state_seek_steps_target(const df_display_state* self, int32_t steps, double time_now)
{
	const double start = df_display_state_media_start(self);
	const double end = df_display_state_media_end(self);
	const double target = df_display_state_playback_position(self, time_now) +
	                      (double)steps * (double)df_setting()->seek_step;
	const double hi = end > start ? end : start;
	if (target < start)
	{
		return start;
	}
	return target > hi ? hi : target;
}

bool df_display_state_is_running_c64(const df_display_state* self)
{
	if (self == NULL || self->c64 == NULL)
	{
		return false;
	}
	const c64_session_status status = c64_session_state(self->c64);
	return status == C64_SESSION_STARTING || status == C64_SESSION_RUNNING;
}

void df_display_state_stop_slideshow(df_display_state* self)
{
	if (self != NULL && self->common != NULL && self->common->is_slideshow)
	{
		self->common->is_slideshow = false;
		self->photo_shown_seconds = 0.0;
		self->photo_shown_at = 0.0;
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE |
		                         DF_VIEW_INVALID_SCREEN_SAVER);
	}
}

bool df_display_state_display_item_has_trait(const df_display_state* self, const df_view_state* state, df_file_traits t)
{
	if (self == NULL || state == NULL || !self->is_one || self->item1_key == 0)
	{
		return false;
	}
	const df_item* item = df_listing_find(&state->listing, self->item1_key);
	return item != NULL && df_file_type_has_trait(item->ft, t);
}

int32_t df_display_state_slideshow_pos(const df_display_state* self)
{
	if (self == NULL)
	{
		return 0;
	}
	const int32_t delay = df_max_i32(1, df_setting()->slideshow_delay);
	return (int32_t)(self->photo_shown_seconds * 1000.0 / (double)delay);
}

void df_display_state_update_scrubber(df_display_state* self, bool controls_shown)
{
	if (self == NULL)
	{
		return;
	}
	const df_av_media_info* info = &self->player_media_info;
	if (info->has_video || info->has_audio)
	{
		bool invalid = false;
		const double start = info->start;
		const double end = df_display_state_media_end(self);
		const double len = end - start;
		const double media_pos = self->session != NULL ? df_av_session_last_frame_time(self->session) : 0.0;
		const int32_t pos = (int32_t)((media_pos - start) * (double)self->scrubber_width / (len > 1.0 ? len : 1.0));
		const int32_t endi = (int32_t)llround(end);

		if (endi != self->last_duration)
		{
			self->last_duration = endi;
			size_t len_out = 0;
			(void)txt_str_format_seconds(endi, dd_slice_of(self->duration, sizeof self->duration), &len_out);
			invalid = true;
		}

		if (pos != self->last_scrubber_pos)
		{
			self->last_scrubber_pos = pos;
			invalid = true;
		}

		const int32_t position = (int32_t)llround(media_pos);
		if (self->last_seconds != position)
		{
			self->last_seconds = position;
			size_t len_out = 0;
			(void)txt_str_format_seconds(position, dd_slice_of(self->time, sizeof self->time), &len_out);
			invalid = true;
		}

		if (invalid && controls_shown)
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_SCRUBBER);
		}
	}
}

bool df_display_state_step(df_display_state* self, float part)
{
	if (self == NULL)
	{
		return false;
	}
	bool invalid = false;
	if (fabsf(self->loading_alpha - self->loading_alpha_target) > 0.001f)
	{
		self->loading_alpha += (self->loading_alpha_target - self->loading_alpha) * part;
		invalid = true;
	}
	if (self->selected_texture1 != NULL && df_texture_state_step(self->selected_texture1, part))
	{
		invalid = true;
	}
	if (self->selected_texture2 != NULL && df_texture_state_step(self->selected_texture2, part))
	{
		invalid = true;
	}
	return invalid;
}

ld_size df_display_state_compare_preview_max_dim(ld_size pane_extent, dd_orientation orientation, bool show_rotated)
{
	ld_size max_dim = (pane_extent.width <= 0 || pane_extent.height <= 0) ? DF_VIDEO_PREVIEW_SIZE : pane_extent;
	if (show_rotated && dd_orientation_swaps_axes(orientation))
	{
		const int32_t tmp = max_dim.width;
		max_dim.width = max_dim.height;
		max_dim.height = tmp;
	}
	return max_dim;
}

typedef struct df_compare_preview_msg
{
	df_display_state* display; /* retained */
	df_texture_state* st1;     /* retained */
	df_texture_state* st2;     /* retained */
	const df_image* surface1;  /* retained */
	const df_image* surface2;  /* retained */
	dd_string path1;           /* interned */
	dd_string path2;           /* interned */
	double durations[2];
	ld_size pane1;
	ld_size pane2;
	bool show_rotated;
	bool skipped; /* superseded before it decoded */
	int32_t position;
	uint32_t epoch;
	df_ui_parcel parcel; /* the delivery that settles compare_video_pending */
} df_compare_preview_msg;

static void compare_preview_release(void* block)
{
	df_compare_preview_msg* msg = (df_compare_preview_msg*)block;
	if (msg->surface1 != NULL)
	{
		df_image_release(msg->surface1);
	}
	if (msg->surface2 != NULL)
	{
		df_image_release(msg->surface2);
	}
	df_texture_state_release(msg->st1);
	df_texture_state_release(msg->st2);
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_compare_preview_msg));
}

static void compare_preview_ui(void* block)
{
	df_compare_preview_msg* msg = (df_compare_preview_msg*)block;
	df_display_state* d = msg->display;
	d->compare_video_pending = false;
	if (msg->skipped)
	{
		d->compare_video_synced = false; /* the next layout asks again */
	}
	const bool newer = msg->position != d->compare_video_pos;
	if (!newer && msg->surface1 != NULL && msg->surface2 != NULL && d->selected_texture1 == msg->st1 &&
	    d->selected_texture2 == msg->st2)
	{
		d->compare_video_duration[0] = msg->durations[0];
		d->compare_video_duration[1] = msg->durations[1];
		df_texture_state_update_surface(msg->st1, msg->surface1);
		df_texture_state_update_surface(msg->st2, msg->surface2);
		df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_REDRAW);
	}
	const df_view_state* state = df_view_state_instance();
	if (newer && state->display == d)
	{
		df_display_state_load_compare_preview(d, state, d->compare_video_pos, 1000);
	}
	compare_preview_release(msg);
}

static void compare_preview_parcel_ui(df_ui_parcel* parcel)
{
	compare_preview_ui((uint8_t*)parcel - offsetof(df_compare_preview_msg, parcel));
}

static void compare_preview_worker(void* block)
{
	df_compare_preview_msg* msg = (df_compare_preview_msg*)block;
	df_media_preview_state* decoder = df_media_preview_instance();
	msg->skipped = df_media_preview_superseded(msg->epoch);
	if (!msg->skipped && decoder != NULL && df_media_preview_state_open1(decoder, msg->path1) &&
	    df_media_preview_state_open2(decoder, msg->path2))
	{
		const ld_size max_dim1 = df_display_state_compare_preview_max_dim(msg->pane1,
		                                                                  df_av_format_decoder_orientation(
																			  decoder->decoder1),
		                                                                  msg->show_rotated);
		const ld_size max_dim2 = df_display_state_compare_preview_max_dim(msg->pane2,
		                                                                  df_av_format_decoder_orientation(
																			  decoder->decoder2),
		                                                                  msg->show_rotated);
		df_image* s1 = NULL;
		df_image* s2 = NULL;
		const double start1 = df_av_format_decoder_start_time(decoder->decoder1);
		const double start2 = df_av_format_decoder_start_time(decoder->decoder2);
		msg->durations[0] = fmax(0, df_av_format_decoder_end_time(decoder->decoder1) - start1);
		msg->durations[1] = fmax(0, df_av_format_decoder_end_time(decoder->decoder2) - start2);
		const double elapsed = fmax(msg->durations[0], msg->durations[1]) * msg->position / 1000.0;
		if (df_av_format_decoder_extract_frame_at(decoder->decoder1, &s1, max_dim1,
		                                          start1 + fmin(elapsed, msg->durations[0]), 0, NULL, 0) &&
		    df_av_format_decoder_extract_frame_at(decoder->decoder2, &s2, max_dim2,
		                                          start2 + fmin(elapsed, msg->durations[1]), 0, NULL, 0))
		{
			msg->surface1 = s1;
			msg->surface2 = s2;
		}
		else
		{
			if (s1 != NULL)
			{
				df_image_release(s1);
			}
			if (s2 != NULL)
			{
				df_image_release(s2);
			}
		}
	}

	/* A parcel, never refused: only its delivery clears compare_video_pending, which would otherwise stop every later
	   preview. */
	df_ui_post_parcel(&msg->parcel, compare_preview_parcel_ui);
}

void df_display_state_load_compare_preview(df_display_state* self, const df_view_state* state,
                                           int32_t elapsed_numerator, int32_t elapsed_denominator)
{
	if (self == NULL || state == NULL || !self->is_compare_video || df_file_handles_detached_read() != 0)
	{
		return;
	}
	const int32_t denom = df_max_i32(1, elapsed_denominator);
	self->compare_video_pos = (int32_t)((int64_t)df_clamp_i32(elapsed_numerator, 0, denom) * 1000 / denom);
	if (self->compare_video_pending)
	{
		return;
	}
	const df_item* i1 = self->item1_key != 0 ? df_listing_find(&state->listing, self->item1_key) : NULL;
	const df_item* i2 = self->item2_key != 0 ? df_listing_find(&state->listing, self->item2_key) : NULL;
	if (i1 == NULL || i2 == NULL || self->selected_texture1 == NULL || self->selected_texture2 == NULL)
	{
		return;
	}

	char p1_buf[DF_PATH_CAP];
	char p2_buf[DF_PATH_CAP];
	const dd_string p1 = df_item_path(i1, dd_slice_of(p1_buf, sizeof p1_buf));
	const dd_string p2 = df_item_path(i2, dd_slice_of(p2_buf, sizeof p2_buf));

	df_compare_preview_msg* msg = (df_compare_preview_msg*)df_alloc()->alloc(df_alloc()->ctx,
	                                                                         sizeof(df_compare_preview_msg));
	if (msg == NULL)
	{
		return;
	}
	memset(msg, 0, sizeof *msg);
	(void)df_display_state_retain(self);
	msg->display = self;
	df_texture_state* st1 = self->selected_texture1;
	(void)df_texture_state_retain(st1);
	msg->st1 = st1;
	df_texture_state* st2 = self->selected_texture2;
	(void)df_texture_state_retain(st2);
	msg->st2 = st2;
	msg->path1 = df_intern(p1);
	msg->path2 = df_intern(p2);
	msg->pane1 = self->compare_pane_extents[0];
	msg->pane2 = self->compare_pane_extents[1];
	msg->show_rotated = df_setting()->show_rotated;
	msg->position = self->compare_video_pos;
	msg->epoch = df_media_preview_epoch();

	self->compare_video_pending = true;
	if (df_async_post_owned(DF_QUEUE_MEDIA_PREVIEW, compare_preview_worker, msg, compare_preview_release) != DD_OK)
	{
		self->compare_video_pending = false;
	}
	else
	{
		self->compare_video_synced = true;
	}
}

void df_display_state_compare_video_durations(const df_display_state* self, const df_view_state* state,
                                              double durations[2])
{
	const df_item* first = df_listing_find(&state->listing, self->item1_key);
	const df_item* second = df_listing_find(&state->listing, self->item2_key);
	const df_item_metadata* a = first != NULL ? df_item_metadata_of(first) : NULL;
	const df_item_metadata* b = second != NULL ? df_item_metadata_of(second) : NULL;
	durations[0] = self->compare_video_duration[0] > 0 ? self->compare_video_duration[0] : a != NULL ? a->duration : 0;
	durations[1] = self->compare_video_duration[1] > 0 ? self->compare_video_duration[1] : b != NULL ? b->duration : 0;
}

void df_display_state_compare_video_time(const df_display_state* self, const df_view_state* state, dd_slice_u8 out)
{
	double durations[2];
	df_display_state_compare_video_durations(self, state, durations);
	const double duration = fmax(durations[0], durations[1]);
	char pos_buf[24];
	char dur_buf[24];
	const dd_string pos = df_format_duration((int32_t)(duration * self->compare_video_pos / 1000.0),
	                                         dd_slice_of(pos_buf, sizeof pos_buf));
	const dd_string end = df_format_duration((int32_t)duration, dd_slice_of(dur_buf, sizeof dur_buf));
	(void)snprintf((char*)out.p, out.len, "%.*s / %.*s", (int)pos.len, (const char*)pos.p, (int)end.len,
	               (const char*)end.p);
}

void df_display_state_layout_compare_panes(df_display_state* self, const df_view_state* state, ld_rect bounds)
{
	if (self == NULL)
	{
		return;
	}
	const int32_t width = bounds.right - bounds.left;
	for (int32_t i = 0; i < 2; ++i)
	{
		ld_rect tex_bounds = bounds;
		if (!self->comparing)
		{
			tex_bounds.left = bounds.left + (int32_t)(((int64_t)i * width) / 2);
			tex_bounds.right = bounds.left + (int32_t)(((int64_t)(i + 1) * width) / 2);
		}
		self->compare_pane_extents[i] = (ld_size){
			tex_bounds.right > tex_bounds.left ? tex_bounds.right - tex_bounds.left : 0,
			tex_bounds.bottom > tex_bounds.top ? tex_bounds.bottom - tex_bounds.top : 0,
		};
	}
	if (self->is_compare_video && !self->compare_video_synced && self->compare_pane_extents[0].width > 0 &&
	    self->compare_pane_extents[0].height > 0 && self->compare_pane_extents[1].width > 0 &&
	    self->compare_pane_extents[1].height > 0)
	{
		df_display_state_load_compare_preview(self, state, 0, 1);
	}
}

static int32_t round_px_clamped(double v)
{
	const double limit = 1.0e9;
	return (int32_t)floor(fmin(fmax(v, -limit), limit) + 0.5);
}

static ld_rect px_rect(double x, double y, double width, double height)
{
	const double w = fmax(width, 0.0);
	const double h = fmax(height, 0.0);
	return (ld_rect){round_px_clamped(x), round_px_clamped(y), round_px_clamped(x + w), round_px_clamped(y + h)};
}

void df_display_state_layout_pictures(df_display_state* self, const df_view_state* state, const df_zoom_view_state* zs,
                                      ld_sizef port, float gap, bool full, draw_textures* textures)
{
	if (self == NULL || zs == NULL)
	{
		return;
	}
	df_texture_state* t1 = self->selected_texture1;
	df_texture_state* t2 = self->selected_texture2;
	const ld_size dims1 = df_texture_state_calc_display_dimensions(t1);
	const ld_size dims2 = df_texture_state_calc_display_dimensions(t2);
	const bool comparison = df_display_state_is_comparison(self);
	const bool pair = comparison && dims2.width > 0 && dims2.height > 0;
	const bool side = pair && !self->comparing;
	const float half = side ? fmaxf(0.0f, (port.width - gap) * 0.5f) : port.width;
	full = full || self->temporary_zoom;

	if (comparison || self->is_compare_video)
	{
		df_display_state_layout_compare_panes(self, state, px_rect(0.0, 0.0, port.width, port.height));
	}

	double scale1 = 0.0;
	if (t1 != NULL)
	{
		const ld_sizef port1 = {half, port.height};
		if (dims1.width > 0 && dims1.height > 0 && port1.width > 0.0f && port1.height > 0.0f)
		{
			const ld_sizef src = {(float)dims1.width, (float)dims1.height};
			df_display_state_zoom_layout(self, src, port1, (ld_pointf){0.0f, 0.0f}, DF_ZOOM_PANE_PRIMARY);
			if (full)
			{
				scale1 = 1.0;
				t1->display_bounds = px_rect(((double)port1.width - (double)src.width) * 0.5,
				                             ((double)port1.height - (double)src.height) * 0.5, src.width, src.height);
			}
			else
			{
				const double fit = df_display_state_zoom_fit_scale(self, DF_ZOOM_PANE_PRIMARY);
				const df_zoom_geometry g = df_zoom_view_state_geometry(zs, src, port1, fit);
				scale1 = df_zoom_view_state_effective_scale(zs, fit);
				t1->display_bounds = px_rect(g.destination.x, g.destination.y, g.destination.width,
				                             g.destination.height);
			}
		}
		else
		{
			t1->display_bounds = px_rect(0.0, 0.0, port1.width, port1.height);
		}
		(void)df_texture_state_prepare_picture(t1, NULL, textures);
	}

	if (t2 != NULL)
	{
		if (pair && half > 0.0f && port.height > 0.0f)
		{
			const ld_sizef port2 = {half, port.height};
			const ld_sizef src2 = {(float)dims2.width, (float)dims2.height};
			df_display_state_zoom_layout(self, src2, port2, (ld_pointf){port.width - half, 0.0f},
			                             DF_ZOOM_PANE_SECONDARY);
			/* The viewer shows the other picture at its own fit, or at the main one's zoom matched by width. */
			double scale2 = df_display_state_zoom_fit_scale(self, DF_ZOOM_PANE_SECONDARY);
			const bool fitted = df_zoom_view_state_is_fit(zs) || df_zoom_view_state_is_carried_fit(zs);
			if (scale1 > 0.0 && (full || !fitted))
			{
				scale2 = scale1 * (double)dims1.width / (double)dims2.width;
			}
			const double w2 = (double)src2.width * scale2;
			const double h2 = (double)src2.height * scale2;
			t2->display_bounds = px_rect((double)port.width - (double)half + ((double)half - w2) * 0.5,
			                             ((double)port.height - h2) * 0.5, w2, h2);
		}
		else
		{
			t2->display_bounds = px_rect(0.0, 0.0, port.width, port.height);
		}
		(void)df_texture_state_prepare_picture(t2, NULL, textures);
	}
}

typedef struct df_seek_preview_msg
{
	df_display_state* display; /* retained */
	uint64_t item_key;
	dd_string path; /* interned */
	int32_t percent;
	uint32_t epoch;
	bool skipped;            /* superseded before it decoded */
	const df_image* surface; /* retained */
	df_seek_preview_fn* fn;
	void* ctx;
	df_ui_parcel parcel; /* the delivery that settles seek_preview_pending */
} df_seek_preview_msg;

static void seek_preview_release(void* block)
{
	df_seek_preview_msg* msg = (df_seek_preview_msg*)block;
	if (msg->surface != NULL)
	{
		df_image_release(msg->surface);
	}
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_seek_preview_msg));
}

static void seek_preview_ui(void* block)
{
	df_seek_preview_msg* msg = (df_seek_preview_msg*)block;
	df_display_state* d = msg->display;
	d->seek_preview_pending = false;
	df_view_state* state = df_view_state_instance();
	if (msg->skipped && d->seek_preview_wanted == msg->percent + 1)
	{
		d->seek_preview_wanted = 0; /* the next hover asks again */
	}
	else if (state->display == d && d->item1_key == msg->item_key && d->seek_preview_wanted != 0)
	{
		if (d->seek_preview_wanted != msg->percent + 1)
		{
			const int32_t next = d->seek_preview_wanted - 1;
			d->seek_preview_wanted = 0;
			df_display_state_load_seek_preview(d, state, next, msg->fn, msg->ctx);
		}
		else
		{
			df_image_release(d->hover_surface);
			d->hover_surface = msg->surface;
			msg->surface = NULL; /* moved out: the release skips it */
			if (msg->fn != NULL)
			{
				msg->fn(msg->ctx);
			}
		}
	}
	seek_preview_release(msg);
}

static void seek_preview_parcel_ui(df_ui_parcel* parcel)
{
	seek_preview_ui((uint8_t*)parcel - offsetof(df_seek_preview_msg, parcel));
}

static void seek_preview_worker(void* block)
{
	df_seek_preview_msg* msg = (df_seek_preview_msg*)block;
	df_media_preview_state* decoder = df_media_preview_instance();
	msg->skipped = df_media_preview_superseded(msg->epoch);
	if (!msg->skipped && decoder != NULL && df_media_preview_state_open1(decoder, msg->path))
	{
		df_image* surf = NULL;
		const double start = df_av_format_decoder_start_time(decoder->decoder1);
		const double end = df_av_format_decoder_end_time(decoder->decoder1);
		const double time = start + (end - start) * msg->percent / 100.0;
		if (df_av_format_decoder_extract_frame_at(decoder->decoder1, &surf, DF_VIDEO_PREVIEW_SIZE, time, 0,
		                                          decoder->superseded, decoder->superseded_gen))
		{
			msg->surface = surf;
		}
		else if (surf != NULL)
		{
			df_image_release(surf);
		}
	}

	/* A parcel, never refused: only its delivery clears seek_preview_pending, which would otherwise stop every later
	   preview. */
	df_ui_post_parcel(&msg->parcel, seek_preview_parcel_ui);
}

void df_display_state_load_seek_preview(df_display_state* self, const df_view_state* state, int32_t percent,
                                        df_seek_preview_fn* fn, void* ctx)
{
	if (self == NULL || state == NULL || !df_display_state_player_has_video(self) ||
	    df_file_handles_detached_read() != 0)
	{
		return;
	}
	if (percent < 0)
	{
		self->seek_preview_wanted = 0;
		df_image_release(self->hover_surface);
		self->hover_surface = NULL;
		return;
	}
	if (self->seek_preview_wanted == percent + 1)
	{
		return;
	}
	self->seek_preview_wanted = percent + 1;
	df_image_release(self->hover_surface);
	self->hover_surface = NULL;
	if (self->seek_preview_pending)
	{
		return;
	}
	const df_item* item = self->item1_key != 0 ? df_listing_find(&state->listing, self->item1_key) : NULL;
	if (item == NULL || item->online_status != DF_ITEM_ONLINE_STATUS_DISK)
	{
		return;
	}

	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
	df_seek_preview_msg* msg = (df_seek_preview_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_seek_preview_msg));
	if (msg == NULL)
	{
		self->seek_preview_wanted = 0; /* the next hover asks again */
		return;
	}
	memset(msg, 0, sizeof *msg);
	(void)df_display_state_retain(self);
	msg->display = self;
	msg->item_key = item->key;
	msg->path = df_intern(path);
	msg->percent = percent;
	msg->epoch = df_media_preview_epoch();
	msg->fn = fn;
	msg->ctx = ctx;

	self->seek_preview_pending = true;
	const dd_status status = df_async_post_owned(DF_QUEUE_MEDIA_PREVIEW, seek_preview_worker, msg,
	                                             seek_preview_release);
	if (status != DD_OK)
	{
		self->seek_preview_pending = false;
		self->seek_preview_wanted = 0;
		df_log(df_cs("seek preview"), dd_status_name(status));
	}
}

void df_display_state_update_av_session(df_display_state* self, const df_view_state* state, df_av_session* ses)
{
	if (self == NULL)
	{
		return;
	}
	if (self->session != ses)
	{
		if (self->session != NULL)
		{
			df_av_session_release(self->session);
		}
		if (ses != NULL)
		{
			(void)df_av_session_retain(ses);
		}
		self->session = ses;
		self->media_end_handled = false;
	}

	self->av_open_failed = (ses == NULL);

	if (ses != NULL)
	{
		df_av_media_info_free(&self->player_media_info);
		df_av_media_info_init(&self->player_media_info);
		df_av_session_info(ses, &self->player_media_info);
		self->full_metadata_loaded = true;
		df_display_state_load_xmp_sidecar(self, state);
	}
	else
	{
		df_display_state_load_selected_item_data(self, state);
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_SCREEN_SAVER |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_COMMAND_STATE);
}

bool df_display_state_publish_av_session(df_display_state* self, df_av_session* ses, uint32_t generation)
{
	if (self == NULL || self->av_generation != generation)
	{
		return false;
	}
	df_display_state_update_av_session(self, df_view_state_instance(), ses);
	return true;
}

typedef struct df_load_item_data_msg
{
	df_display_state* display; /* retained */
	dd_string path;            /* interned */
	bool text_allowed;
	bool commodore;
	bool c64_unlisted;
	df_array data; /* uint8_t */
	df_document_text text;
	uint64_t size;
	dd_status status;
} df_load_item_data_msg;

/* The read's end, delivered or dropped: it lets go of the loading hold its post took, too. */
static void load_item_data_release(void* block)
{
	df_load_item_data_msg* msg = (df_load_item_data_msg*)block;
	df_document_text_free(&msg->text);
	df_array_free(&msg->data);
	df_loading_media_release();
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_load_item_data_msg));
}

static void load_item_data_ui(void* block)
{
	df_load_item_data_msg* msg = (df_load_item_data_msg*)block;
	df_display_state* d = msg->display;
	df_array_free(&d->selected_item_data);
	d->selected_item_data = msg->data;
	d->preview_size = msg->size;
	d->preview_status = msg->status;
	d->c64_unlisted = msg->c64_unlisted;
	df_array_init(&msg->data, sizeof(uint8_t)); /* moved out: the release skips it */
	if (d->has_document)
	{
		df_document_state_free(&d->document);
		d->has_document = false;
	}
	df_document_state_init(&d->document, &msg->text);
	d->has_document = true;
	df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_LAYOUT);
	load_item_data_release(msg);
}

static void load_item_data_worker(void* block)
{
	df_load_item_data_msg* msg = (df_load_item_data_msg*)block;
	const size_t one_meg = 1024u * 1024u;
	df_array_init(&msg->data, sizeof(uint8_t));
	df_document_text_init(&msg->text);

	sys_file f;
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
	msg->status = sys_file_open(msg->path, mode, &f, NULL);
	if (msg->status == DD_OK)
	{
		msg->status = sys_file_size(&f, &msg->size, NULL);
		if (msg->status == DD_OK && msg->size != 0)
		{
			const uint64_t most = msg->commodore ? C64_SESSION_FILE_LIMIT - 1 : one_meg;
			const size_t to_read = (size_t)(msg->size > most ? one_meg : msg->size);
			msg->status = df_array_reserve(&msg->data, to_read);
			if (msg->status == DD_OK)
			{
				size_t got = 0;
				const dd_slice_u8 slice = {msg->data.p, to_read};
				msg->status = sys_file_read_at(&f, 0, slice, &got, NULL);
				if (msg->status == DD_OK)
				{
					msg->data.count = got;
					if (got != to_read) msg->status = DD_CHANGED;
				}
			}
		}
		sys_file_close(&f);
	}

	if (msg->commodore)
	{
		df_array unpacked;
		df_array_init(&unpacked, sizeof(uint8_t));
		df_c64_media media = DF_C64_MEDIA_NONE;
		const dd_view_u8 file = df_array_bytes(&msg->data);
		msg->c64_unlisted = msg->status != DD_OK || msg->size != file.len ||
		                    df_c64_open_parts(sys_path_extension(msg->path), &file, 1, &unpacked, &media) != DD_OK;
		if (unpacked.count != 0)
		{
			df_array_free(&msg->data);
			msg->data = unpacked;
		}
		if (msg->c64_unlisted && msg->data.count > one_meg)
		{
			msg->data.count = one_meg; /* its bytes are shown as any other document's */
		}
	}

	const dd_view_u8 bytes = df_array_bytes(&msg->data);
	if (msg->status == DD_OK)
	{
		msg->status = df_decode_document(bytes, sys_path_extension(msg->path), msg->text_allowed, &msg->text);
	}

	/* Refused, the read is released: the UI cannot take it. */
	(void)df_ui_post_owned(load_item_data_ui, msg, load_item_data_release);
}

void df_display_state_load_selected_item_data(df_display_state* self, const df_view_state* state)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || state == NULL || self->item1_key == 0)
	{
		return;
	}
	const df_item* item = df_listing_find(&state->listing, self->item1_key);
	if (item == NULL)
	{
		return;
	}

	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));

	df_load_item_data_msg* msg = (df_load_item_data_msg*)df_alloc()->alloc(df_alloc()->ctx,
	                                                                       sizeof(df_load_item_data_msg));
	if (msg == NULL)
	{
		return;
	}
	memset(msg, 0, sizeof *msg);
	(void)df_display_state_retain(self);
	msg->display = self;
	msg->path = df_intern(path);
	msg->commodore = df_file_type_has_trait(item->ft, DF_FILE_TRAIT_COMMODORE);
	msg->text_allowed = !msg->commodore;
	df_loading_media_hold();

	/* Refused, the read is released with the hold. */
	(void)df_async_post_owned(DF_QUEUE_LOAD, load_item_data_worker, msg, load_item_data_release);
}

/* ---- The Commodore 64 file in an archive --------------------------------------------------------------------- */

void df_display_state_set_archive_c64(df_display_state* self, df_array* data, df_c64_media media, uint64_t member,
                                      dd_string name)
{
	LD_CHECK(df_is_ui_thread());
	df_array_free(&self->selected_item_data);
	self->selected_item_data = *data;
	df_array_init(data, sizeof(uint8_t));
	self->c64_media = media;
	self->c64_member = member;
	self->c64_failed_member = 0;
	++self->c64_request;
	(void)df_text_copy(dd_slice_of(self->c64_name, sizeof self->c64_name), sys_path_file_name(name));
	self->disk_first_row = 0;
	self->disk_selection = 0;
	df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_LAYOUT |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

typedef struct df_open_member_msg
{
	df_display_state* display; /* retained */
	dd_string path;            /* interned */
	dd_string name;            /* interned */
	df_c64_members members;
	uint64_t key;
	uint32_t request;
	df_array data; /* uint8_t */
	df_c64_media media;
	dd_status status;
} df_open_member_msg;

static void open_member_release(void* block)
{
	df_open_member_msg* msg = (df_open_member_msg*)block;
	df_array_free(&msg->data);
	df_loading_media_release();
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof *msg);
}

static void open_member_ui(void* block)
{
	df_open_member_msg* msg = (df_open_member_msg*)block;
	df_display_state* d = msg->display;
	if (d->c64_request == msg->request)
	{
		if (msg->status == DD_OK)
		{
			df_display_state_set_archive_c64(d, &msg->data, msg->media, msg->key, msg->name);
		}
		else
		{
			df_log(df_cs("C64 file in an archive"), dd_status_name(msg->status));
			d->c64_failed_member = msg->key;
			(void)df_text_copy(dd_slice_of(d->c64_name, sizeof d->c64_name), sys_path_file_name(msg->name));
			df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_LAYOUT);
		}
	}
	open_member_release(msg);
}

static void open_member_worker(void* block)
{
	df_open_member_msg* msg = (df_open_member_msg*)block;
	msg->members.name = msg->name;
	msg->status = df_c64_read_archive(msg->path, &msg->members, &msg->data, &msg->media);
	(void)df_ui_post_owned(open_member_ui, msg, open_member_release);
}

bool df_display_state_open_archive_member(df_display_state* self, const df_view_state* state, uint64_t key)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || state == NULL || self->c64_media != DF_C64_MEDIA_NONE)
	{
		return false;
	}
	const df_item* item = df_listing_find(&state->listing, self->item1_key);
	const df_c64_members members = df_c64_archive_member(&self->archive_items, key);
	if (item == NULL || members.count == 0)
	{
		return false;
	}
	df_open_member_msg* msg = (df_open_member_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof *msg);
	if (msg == NULL)
	{
		return false;
	}
	memset(msg, 0, sizeof *msg);
	df_array_init(&msg->data, sizeof(uint8_t));
	char path[DF_PATH_CAP];
	msg->path = df_intern(df_item_path(item, dd_slice_of(path, sizeof path)));
	msg->name = df_intern(members.name);
	msg->members = members;
	msg->key = key;
	msg->request = ++self->c64_request;
	(void)df_display_state_retain(self);
	msg->display = self;
	df_loading_media_hold();
	(void)df_async_post_owned(DF_QUEUE_LOAD, open_member_worker, msg, open_member_release);
	return true;
}

void df_display_state_close_archive_member(df_display_state* self)
{
	df_array none;
	df_array_init(&none, sizeof(uint8_t));
	df_display_state_set_archive_c64(self, &none, DF_C64_MEDIA_NONE, 0, df_string_empty());
}

typedef struct df_load_xmp_msg
{
	df_display_state* display; /* retained */
	dd_string sidecar;         /* interned */
	uint32_t generation;
	df_metadata_block block;
	bool ok;
} df_load_xmp_msg;

static void load_xmp_release(void* block)
{
	df_load_xmp_msg* msg = (df_load_xmp_msg*)block;
	if (msg->ok)
	{
		df_metadata_block_free(&msg->block);
	}
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_load_xmp_msg));
}

static void load_xmp_ui(void* block)
{
	df_load_xmp_msg* msg = (df_load_xmp_msg*)block;
	df_display_state* d = msg->display;
	if (msg->ok && d->av_generation == msg->generation)
	{
		bool has_xmp = false;
		for (size_t i = 0; i < d->player_media_info.metadata.count; ++i)
		{
			const df_metadata_block* b = (const df_metadata_block*)df_array_at(&d->player_media_info.metadata, i);
			if (b->standard == DF_METADATA_XMP)
			{
				has_xmp = true;
				break;
			}
		}
		if (!has_xmp)
		{
			df_metadata_block* slot = (df_metadata_block*)df_array_push(&d->player_media_info.metadata);
			if (slot != NULL)
			{
				*slot = msg->block;
				msg->ok = false; /* ownership moved */
				df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_MEDIA_ELEMENTS);
			}
		}
	}
	load_xmp_release(msg);
}

static void load_xmp_worker(void* block)
{
	df_load_xmp_msg* msg = (df_load_xmp_msg*)block;
	df_array packet;
	df_array_init(&packet, sizeof(uint8_t));
	size_t needed = 0;
	if (sys_file_read_all(msg->sidecar, dd_slice_u8_make(NULL, 0), &needed, NULL) == DD_TOO_SMALL && needed > 0 &&
	    df_array_reserve(&packet, needed) == DD_OK)
	{
		size_t got = 0;
		if (sys_file_read_all(msg->sidecar, dd_slice_u8_make(packet.p, needed), &got, NULL) == DD_OK && got > 0)
		{
			packet.count = got;
			df_metadata_block_init(&msg->block, DF_METADATA_XMP);
			msg->block.bytes = packet.count;
			(void)df_metadata_xmp_to_info(df_array_bytes(&packet), &msg->block.values, &msg->block.parsed, NULL);
			const size_t max_raw_bytes = 256u * 1024u;
			const size_t raw_len = packet.count < max_raw_bytes ? packet.count : max_raw_bytes;
			msg->block.raw = df_bytes_make(dd_view_u8_make(packet.p, raw_len));
			msg->ok = true;
		}
	}
	df_array_free(&packet);

	/* Refused, the sidecar is released: the window cannot take it. */
	(void)df_ui_post_owned(load_xmp_ui, msg, load_xmp_release);
}

void df_display_state_load_xmp_sidecar(df_display_state* self, const df_view_state* state)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || state == NULL || self->item1_key == 0)
	{
		return;
	}
	const df_item* item = df_listing_find(&state->listing, self->item1_key);
	if (item == NULL)
	{
		return;
	}
	const df_item_metadata* md = df_item_metadata_of(item);
	const dd_string xmp_name = md != NULL ? df_interned_text(md->xmp) : df_cs("");
	if (xmp_name.len == 0)
	{
		return;
	}

	for (size_t i = 0; i < self->player_media_info.metadata.count; ++i)
	{
		const df_metadata_block* b = (const df_metadata_block*)df_array_at(&self->player_media_info.metadata, i);
		if (b->standard == DF_METADATA_XMP)
		{
			return;
		}
	}

	char sidecar_buf[DF_PATH_CAP];
	const dd_string sidecar = df_path_combine(item->folder->path, xmp_name,
	                                          dd_slice_of(sidecar_buf, sizeof sidecar_buf));
	if (sidecar.len == 0)
	{
		return;
	}

	df_load_xmp_msg* msg = (df_load_xmp_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_load_xmp_msg));
	if (msg == NULL)
	{
		return;
	}
	memset(msg, 0, sizeof *msg);
	(void)df_display_state_retain(self);
	msg->display = self;
	msg->sidecar = df_intern(sidecar);
	msg->generation = self->av_generation;

	/* Refused, the read is released: the sidecar stays unloaded. */
	(void)df_async_post_owned(DF_QUEUE_LOAD, load_xmp_worker, msg, load_xmp_release);
}

typedef struct df_scan_media_info_msg
{
	df_display_state* display; /* retained */
	dd_string path;            /* interned */
	dd_string xmp;             /* interned */
	df_file_type_ref ft;
	uint32_t generation;
	df_av_media_info mi;
} df_scan_media_info_msg;

/* No file is modified at this time: a scan that never started sets it, and the next tick's refresh asks again. */
static const int64_t DF_MEDIA_INFO_ASK_AGAIN = INT64_MIN;

/* The scan's end, delivered or dropped: it lets go of the loading hold its post took, too. */
static void scan_media_info_release(void* block)
{
	df_scan_media_info_msg* msg = (df_scan_media_info_msg*)block;
	df_av_media_info_free(&msg->mi);
	df_loading_media_release();
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_scan_media_info_msg));
}

static void scan_media_info_ui(void* block)
{
	df_scan_media_info_msg* msg = (df_scan_media_info_msg*)block;
	df_display_state* d = msg->display;
	if (d->media_info_generation == msg->generation && d->session == NULL)
	{
		df_av_media_info_free(&d->player_media_info);
		d->player_media_info = msg->mi;
		df_av_media_info_init(&msg->mi); /* moved out: the release skips it */
		d->full_metadata_loaded = true;
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_APP_LAYOUT |
		                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_COMMAND_STATE);
	}
	scan_media_info_release(msg);
}

static void scan_media_info_worker(void* block)
{
	df_scan_media_info_msg* msg = (df_scan_media_info_msg*)block;
	df_files ff;
	df_files_init(&ff);
	const ld_size zero_thumb = {0, 0};
	df_file_scan_result sr = df_files_scan_file(&ff, msg->path, false, msg->ft, msg->xmp, zero_thumb,
	                                            LF_SCAN_INTENT_INSPECT, false);
	df_file_scan_result_to_info(&sr, &msg->mi);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);

	/* Refused, the scan is released: the UI cannot take it. */
	(void)df_ui_post_owned(scan_media_info_ui, msg, scan_media_info_release);
}

void df_display_state_scan_media_info(df_display_state* self, const df_view_state* state)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || state == NULL || self->item1_key == 0)
	{
		return;
	}
	const df_item* item = df_listing_find(&state->listing, self->item1_key);
	if (item == NULL)
	{
		return;
	}

	self->media_info_scanned = true;
	self->media_info_version = item->modified;
	const uint32_t generation = ++self->media_info_generation;

	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
	const df_item_metadata* md = df_item_metadata_of(item);

	df_scan_media_info_msg* msg = (df_scan_media_info_msg*)df_alloc()->alloc(df_alloc()->ctx,
	                                                                         sizeof(df_scan_media_info_msg));
	if (msg == NULL)
	{
		self->media_info_version = DF_MEDIA_INFO_ASK_AGAIN;
		return;
	}
	memset(msg, 0, sizeof *msg);
	df_av_media_info_init(&msg->mi);
	(void)df_display_state_retain(self);
	msg->display = self;
	msg->path = df_intern(path);
	msg->xmp = md != NULL ? df_interned_text(md->xmp) : df_cs("");
	msg->ft = item->ft;
	msg->generation = generation;
	df_loading_media_hold();

	/* Refused, the scan is released with the hold, and the next tick's refresh asks again. */
	if (df_async_post_owned(DF_QUEUE_LOAD, scan_media_info_worker, msg, scan_media_info_release) != DD_OK)
	{
		self->media_info_version = DF_MEDIA_INFO_ASK_AGAIN;
	}
}

void df_display_state_refresh_media_info(df_display_state* self, const df_view_state* state)
{
	if (self == NULL || state == NULL || self->session != NULL || !self->media_info_scanned || self->item1_key == 0 ||
	    df_file_handles_detached_read() != 0)
	{
		return;
	}
	const df_item* item = df_listing_find(&state->listing, self->item1_key);
	if (item == NULL || item->modified == self->media_info_version)
	{
		return;
	}
	df_display_state_scan_media_info(self, state);
}

typedef struct df_pixel_diff_msg
{
	df_display_state* display; /* retained */
	df_texture_state* st1;     /* retained */
	df_texture_state* st2;     /* retained */
	df_file_load_result loaded1;
	df_file_load_result loaded2;
	draw_pixel_difference result;
} df_pixel_diff_msg;

static void pixel_diff_release(void* block)
{
	df_pixel_diff_msg* msg = (df_pixel_diff_msg*)block;
	df_file_load_result_free(&msg->loaded1);
	df_file_load_result_free(&msg->loaded2);
	df_texture_state_release(msg->st1);
	df_texture_state_release(msg->st2);
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_pixel_diff_msg));
}

static void pixel_diff_ui(void* block)
{
	df_pixel_diff_msg* msg = (df_pixel_diff_msg*)block;
	df_display_state* d = msg->display;
	if (d->selected_texture1 == msg->st1 && d->selected_texture2 == msg->st2)
	{
		d->pixel_difference = msg->result;
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_MEDIA_ELEMENTS);
	}
	pixel_diff_release(msg);
}

static void pixel_diff_worker(void* block)
{
	df_pixel_diff_msg* msg = (df_pixel_diff_msg*)block;
	msg->result = df_file_load_result_calc_pixel_difference(&msg->loaded1, &msg->loaded2);
	/* Refused, the difference is released: the window cannot take it. */
	(void)df_ui_post_owned(pixel_diff_ui, msg, pixel_diff_release);
}

void df_display_state_calc_pixel_difference(df_display_state* self)
{
	if (self == NULL || self->selected_texture1 == NULL || self->selected_texture2 == NULL)
	{
		return;
	}
	df_pixel_diff_msg* msg = (df_pixel_diff_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(df_pixel_diff_msg));
	if (msg == NULL)
	{
		return;
	}
	memset(msg, 0, sizeof *msg);
	df_file_load_result_init(&msg->loaded1);
	df_file_load_result_init(&msg->loaded2);
	if (df_file_load_result_copy(&msg->loaded1, &self->selected_texture1->loaded) != DD_OK ||
	    df_file_load_result_copy(&msg->loaded2, &self->selected_texture2->loaded) != DD_OK)
	{
		df_file_load_result_free(&msg->loaded1);
		df_file_load_result_free(&msg->loaded2);
		df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_pixel_diff_msg));
		return;
	}
	(void)df_display_state_retain(self);
	msg->display = self;
	df_texture_state* st1 = self->selected_texture1;
	(void)df_texture_state_retain(st1);
	msg->st1 = st1;
	df_texture_state* st2 = self->selected_texture2;
	(void)df_texture_state_retain(st2);
	msg->st2 = st2;

	/* Refused, the copies are released: no difference is calculated. */
	(void)df_async_post_owned(DF_QUEUE_MEDIA_PREVIEW, pixel_diff_worker, msg, pixel_diff_release);
}

static df_texture_state* get_or_create_tex(const df_common_display_state* common, const df_item* item)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));
	df_texture_state* result = NULL;

	for (size_t i = 0; i < common->recent_texture_count; ++i)
	{
		if (df_text_ieq(common->recent_textures[i].path, path))
		{
			result = common->recent_textures[i].texture;
			(void)df_texture_state_retain(result);
			break;
		}
	}

	if (result == NULL)
	{
		result = df_texture_state_create(item);
	}
	if (result != NULL)
	{
		df_texture_state_seed_placeholder(result, item);
	}
	return result;
}

typedef struct df_collage_source
{
	uint64_t key;
	dd_string path;
	const df_encoded_image* thumb;
	const df_image* surface;
} df_collage_source;

typedef struct df_collage_render_msg
{
	df_display_state* display;
	size_t count;
	bool needs_disk;
	df_collage_source sources[DF_DISPLAY_MAX_SURFACES];
} df_collage_render_msg;

static void collage_render_release(void* block)
{
	df_collage_render_msg* msg = (df_collage_render_msg*)block;
	for (size_t i = 0; i < msg->count; ++i)
	{
		df_encoded_image_release(msg->sources[i].thumb);
		if (msg->sources[i].surface != NULL)
		{
			df_image_release(msg->sources[i].surface);
		}
	}
	df_loading_media_release();
	df_display_state_release(msg->display);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void collage_render_ui(void* block)
{
	df_collage_render_msg* msg = (df_collage_render_msg*)block;
	df_display_state* d = msg->display;
	/* The result belongs only to the display instance created for this selection. */
	for (size_t i = 0; i < msg->count; ++i)
	{
		df_collage_source* source = &msg->sources[i];
		if (source->surface != NULL && source->surface->pixels.pixels != NULL && source->surface->pixels.width > 0 &&
		    source->surface->pixels.height > 0)
		{
			*(const df_image**)df_array_push(&d->surfaces) = source->surface;
			*(uint64_t*)df_array_push(&d->collage_source_keys) = source->key;
			source->surface = NULL; /* moved out: the release skips it */
		}
	}
	if (d->surfaces.count != 0)
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW);
	}
	collage_render_release(msg);
}

static void collage_render_worker(void* block)
{
	df_collage_render_msg* msg = (df_collage_render_msg*)block;
	df_files ff;
	if (df_files_init(&ff) == DD_OK)
	{
		const ld_size max_dims = {256, 256};
		for (size_t i = 0; i < msg->count; ++i)
		{
			df_collage_source* source = &msg->sources[i];
			if (source->thumb != NULL)
			{
				const ld_size target = draw_scale_dimensions_to_size(source->thumb->dimensions, max_dims, true);
				source->surface = df_files_image_to_surface(&ff, source->thumb, target, false, NULL, 0,
				                                            DF_DECODE_INTENT_THUMBNAIL);
			}
			else
			{
				df_file_load_result loaded = df_files_load(&ff, source->path, true, DF_DECODE_INTENT_THUMBNAIL);
				source->surface = df_file_load_result_to_surface(&loaded, max_dims, false, NULL, 0,
				                                                 DF_DECODE_INTENT_THUMBNAIL);
				df_file_load_result_free(&loaded);
			}
		}
		df_files_free(&ff);
	}
	/* Refused, the render is released: the window cannot take it. */
	(void)df_ui_post_owned(collage_render_ui, msg, collage_render_release);
}

static void collage_add_source(df_collage_render_msg* msg, const df_item* item)
{
	const df_encoded_image* thumb = (item->flags & DF_ITEM_HAS_THUMBNAIL) != 0 ? df_item_thumbnail(item) : NULL;
	dd_string path = {0};
	if (thumb == NULL)
	{
		if (item->online_status != DF_ITEM_ONLINE_STATUS_DISK ||
		    !df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP))
		{
			return;
		}
		char path_buf[DF_PATH_CAP];
		path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
		if (path.len == 0)
		{
			return;
		}
		msg->needs_disk = true;
	}
	msg->sources[msg->count++] = (df_collage_source){item->key, path, df_encoded_image_retain(thumb), NULL};
}

typedef struct df_panorama_geom_msg
{
	df_display_state* display; /* retained */
	dd_string path;            /* interned */
	ld_size source;
	int64_t modified;
	df_panorama_geometry declared;
} df_panorama_geom_msg;

static void panorama_geom_release(void* block)
{
	df_panorama_geom_msg* msg = (df_panorama_geom_msg*)block;
	df_display_state_release(msg->display);
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(df_panorama_geom_msg));
}

static void panorama_geom_ui(void* block)
{
	df_panorama_geom_msg* msg = (df_panorama_geom_msg*)block;
	df_display_state_panorama_geometry(msg->display, msg->path, &msg->declared, msg->source, msg->modified);
	panorama_geom_release(msg);
}

static void panorama_geom_worker(void* block)
{
	df_panorama_geom_msg* msg = (df_panorama_geom_msg*)block;
	msg->declared = df_metadata_xmp_panorama(msg->path);
	/* Refused, the geometry is released: the window cannot take it. */
	(void)df_ui_post_owned(panorama_geom_ui, msg, panorama_geom_release);
}

void df_display_state_populate(df_display_state* self, df_view_state* state)
{
	if (self == NULL || state == NULL)
	{
		return;
	}

	const df_display_state* prev = state->display;
	if (prev != NULL)
	{
		if (prev->item1_key != 0 && prev->selected_texture1 != NULL)
		{
			const df_item* prev1 = df_listing_find(&state->listing, prev->item1_key);
			if (prev1 != NULL)
			{
				char pbuf[DF_PATH_CAP];
				df_common_display_state_retain_texture(self->common,
				                                       df_item_path(prev1, dd_slice_of(pbuf, sizeof pbuf)),
				                                       prev->selected_texture1);
			}
		}
		if (prev->item2_key != 0 && prev->selected_texture2 != NULL)
		{
			const df_item* prev2 = df_listing_find(&state->listing, prev->item2_key);
			if (prev2 != NULL)
			{
				char pbuf[DF_PATH_CAP];
				df_common_display_state_retain_texture(self->common,
				                                       df_item_path(prev2, dd_slice_of(pbuf, sizeof pbuf)),
				                                       prev->selected_texture2);
			}
		}
	}

	df_item_set* selected = &state->selected;
	const size_t item_count = df_item_set_count(selected);
	const bool no_folders = !df_item_set_has_folders(selected);

	self->is_one = item_count == 1 && no_folders;
	self->is_two = item_count == 2 && no_folders;
	self->is_multi = item_count >= 3 && no_folders;
	self->can_zoom = false;

	if (self->is_one)
	{
		df_item* item1 = df_array_at(&selected->items, 0);
		self->item1_key = item1->key;
		self->selected_texture1 = get_or_create_tex(self->common, item1);
		self->can_zoom = df_file_type_has_trait(item1->ft, DF_FILE_TRAIT_ZOOM);
		if (df_file_type_has_trait(item1->ft, DF_FILE_TRAIT_BITMAP) && self->selected_texture1 != NULL &&
		    !self->selected_texture1->photo_loaded)
		{
			df_texture_state_load_image(self->selected_texture1, item1);
		}

		df_item* neighbors[3] = {
			item1,
			df_view_state_next_item(state, false),
			df_view_state_next_item(state, true),
		};
		for (size_t idx = 0; idx < 3; ++idx)
		{
			df_item* ni = neighbors[idx];
			if (ni == NULL)
			{
				continue;
			}
			if ((ni->flags & DF_ITEM_HAS_THUMBNAIL) != 0)
			{
				uint64_t key = ni->key;
				const df_array one = {.p = (uint8_t*)&key, .count = 1, .capacity = 1, .stride = sizeof(uint64_t)};
				df_index_state_queue_stage_thumbnails(state->item_index, &one);
			}
			else
			{
				df_index_state_queue_load_thumbnail(state->item_index, ni, 0);
			}
		}

		const df_item_metadata* md = df_item_metadata_of(item1);
		if (md != NULL && df_display_state_declares_equirectangular(self, state))
		{
			char pbuf[DF_PATH_CAP];
			const dd_string path = df_intern(df_item_path(item1, dd_slice_of(pbuf, sizeof pbuf)));
			const ld_size source = {md->width, md->height};
			const int64_t modified = item1->modified;

			df_display_state_panorama_item(self, path, source, modified);

			if (!self->common->panorama.resolved &&
			    (!dd_string_eq(self->panorama_read_path, path) || self->panorama_read_source.width != source.width ||
			     self->panorama_read_source.height != source.height || self->panorama_read_modified != modified))
			{
				self->panorama_read_path = path;
				self->panorama_read_source = source;
				self->panorama_read_modified = modified;

				df_panorama_geom_msg* msg = (df_panorama_geom_msg*)df_alloc()->alloc(df_alloc()->ctx,
				                                                                     sizeof(df_panorama_geom_msg));
				if (msg != NULL)
				{
					memset(msg, 0, sizeof *msg);
					(void)df_display_state_retain(self);
					msg->display = self;
					msg->path = path;
					msg->source = source;
					msg->modified = modified;
					/* Refused, the geometry is released, and the assumed geometry stands until the next populate
					   reads the declared one again. */
					(void)df_async_post_owned(DF_QUEUE_LOAD, panorama_geom_worker, msg, panorama_geom_release);
				}
			}
		}
	}
	else if (self->is_two)
	{
		const df_item* item1 = df_item_set_at(selected, 0);
		const df_item* item2 = df_item_set_at(selected, 1);
		self->item1_key = item1->key;
		self->item2_key = item2->key;
		self->selected_texture1 = get_or_create_tex(self->common, item1);
		self->selected_texture2 = get_or_create_tex(self->common, item2);

		self->comparison_eligible = df_can_compare_file_types(item1->ft, item2->ft);
		self->can_zoom = self->comparison_eligible && df_file_type_has_trait(item1->ft, DF_FILE_TRAIT_ZOOM) &&
		                 df_file_type_has_trait(item2->ft, DF_FILE_TRAIT_ZOOM);
		self->can_compare = df_file_type_has_trait(item1->ft, DF_FILE_TRAIT_BITMAP) &&
		                    df_file_type_has_trait(item2->ft, DF_FILE_TRAIT_BITMAP);
		self->is_compare_video = df_file_type_has_trait(item1->ft, DF_FILE_TRAIT_PREVIEW_VIDEO) &&
		                         df_file_type_has_trait(item2->ft, DF_FILE_TRAIT_PREVIEW_VIDEO) &&
		                         item1->online_status == DF_ITEM_ONLINE_STATUS_DISK &&
		                         item2->online_status == DF_ITEM_ONLINE_STATUS_DISK;
	}
	else if (self->is_multi)
	{
		self->selection_item_count = item_count;
		const size_t thumbnail_limit = item_count > DF_DISPLAY_MAX_SURFACES ? DF_DISPLAY_MAX_SURFACES - 1
		                                                                    : DF_DISPLAY_MAX_SURFACES;

		df_collage_render_msg* msg = (df_collage_render_msg*)df_alloc()->alloc(df_alloc()->ctx,
		                                                                       sizeof(df_collage_render_msg));
		if (msg != NULL)
		{
			memset(msg, 0, sizeof *msg);
			(void)df_display_state_retain(self);
			msg->display = self;
			/* The decode is work in progress until its release, so the agent's wait and the tutorial see it. */
			df_loading_media_hold();
			if (state->pin_item_key != 0 && df_item_set_contains_key(selected, state->pin_item_key))
			{
				const df_item* pin = df_listing_find(&state->listing, state->pin_item_key);
				if (pin != NULL)
				{
					collage_add_source(msg, pin);
				}
			}

			for (size_t i = 0; i < item_count && msg->count < thumbnail_limit; ++i)
			{
				const df_item* it = df_item_set_at(selected, i);
				if (it->key != state->pin_item_key)
				{
					collage_add_source(msg, it);
				}
			}

			const df_queue queue = msg->needs_disk ? DF_QUEUE_LOAD : DF_QUEUE_RENDER;
			if (msg->count == 0 || df_array_reserve(&self->surfaces, msg->count) != DD_OK ||
			    df_array_reserve(&self->collage_source_keys, msg->count) != DD_OK)
			{
				if (msg->count != 0)
				{
					df_log(df_cs("collage"), df_cs("Could not queue the selection previews"));
				}
				collage_render_release(msg);
			}
			else if (df_async_post_owned(queue, collage_render_worker, msg, collage_render_release) != DD_OK)
			{
				df_log(df_cs("collage"), df_cs("Could not queue the selection previews"));
			}
		}
	}

	if (!self->can_zoom && self->common != NULL)
	{
		df_zoom_view_state_fit(&self->common->zoom);
	}
}

static void record_rect_union(ld_rect* dst, bool* whole, ld_rect r)
{
	if (ld_rect_is_empty(r))
	{
		*whole = true;
	}
	else if (ld_rect_is_empty(*dst))
	{
		*dst = r;
	}
	else
	{
		*dst = ld_rect_union(*dst, r);
	}
}

df_render_valid df_display_state_update_for_present(df_display_state* self, df_view_state* state, double time_now)
{
	if (self == NULL || state == NULL)
	{
		return DF_RENDER_VALID;
	}

	df_render_valid result = DF_RENDER_VALID;
	self->present_bounds = (ld_rect){0, 0, 0, 0};
	self->present_whole = false;
	self->invalid_bounds = (ld_rect){0, 0, 0, 0};
	self->invalid_whole = false;

	if (self->session != NULL)
	{
		const bool present_updated = df_av_session_update_for_present(self->session, time_now, &self->audio_vis_frame);
		self->other_audio_vis_frame = self->audio_vis_frame;
		if (self->item1_key != 0)
		{
			df_item* item1 = df_listing_find(&state->listing, self->item1_key);
			if (item1 != NULL)
			{
				item1->media_position = df_av_session_pos(self->session, time_now);
			}
		}

		if (self->player_media_info.has_video && self->selected_texture1 != NULL && state->textures != NULL &&
		    (present_updated || self->selected_texture1->vid_tex.generation == 0))
		{
			df_texture_state* texture = self->selected_texture1;
			const df_render_valid tex_res = df_av_session_update_texture(self->session, state->textures,
			                                                             &texture->vid_tex);
			if (tex_res != DF_RENDER_VALID)
			{
				if (!texture->is_video_tex)
				{
					texture->is_video_tex = true;
					df_texture_state_fade_out(texture);
				}
				if (texture->display_dimensions.width != self->player_media_info.display_dimensions.width ||
				    texture->display_dimensions.height != self->player_media_info.display_dimensions.height ||
				    texture->display_orientation != self->player_media_info.display_orientation)
				{
					texture->display_dimensions = self->player_media_info.display_dimensions;
					texture->display_orientation = self->player_media_info.display_orientation;
					df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
				}

				if (tex_res == DF_RENDER_INVALID || result == DF_RENDER_INVALID)
				{
					result = DF_RENDER_INVALID;
					self->invalid_whole = true;
				}
				else
				{
					result = DF_RENDER_PRESENT;
					record_rect_union(&self->present_bounds, &self->present_whole, texture->last_picture_drawn);
				}
			}
		}

		if (self->sid != NULL)
		{
			df_av_session_mark_presented(self->session, time_now);
		}

		if (self->tracker != NULL)
		{
			df_av_session_mark_presented(self->session, time_now);
			const double position = df_av_session_pos(self->session, time_now);
			const double interval = self->tracker_follow ? 0.014 : 0.05;
			if (time_now - self->tracker_drawn_time <= 2.0 && time_now - self->tracker_drawn_time >= interval &&
			    (fabs(position - self->tracker_drawn_position) > 0.001 ||
			     df_tracker_tune_render_revision(self->tracker) != self->tracker_drawn_revision))
			{
				result = DF_RENDER_INVALID;
				record_rect_union(&self->invalid_bounds, &self->invalid_whole, self->tracker_panel_bounds);
			}
		}

		if (result != DF_RENDER_INVALID && self->player_media_info.has_video)
		{
			const uint64_t shown_key = df_av_session_subtitles_key(self->session, time_now);
			if (shown_key != self->subtitles_drawn_key && shown_key != self->subtitles_requested_key)
			{
				self->subtitles_requested_key = shown_key;
				result = DF_RENDER_INVALID;
				self->invalid_whole = true;
			}
		}
	}

	if (result == DF_RENDER_INVALID && !self->invalid_whole)
	{
		if (self->present_whole)
		{
			self->invalid_whole = true;
		}
		else if (!ld_rect_is_empty(self->present_bounds))
		{
			record_rect_union(&self->invalid_bounds, &self->invalid_whole, self->present_bounds);
		}
	}

	return result;
}

void df_display_state_draw_subtitles(df_display_state* self, draw_recorder* dc, draw_textures* textures,
                                     ld_rect picture, double time_now, float scale_factor)
{
	if (self == NULL)
	{
		return;
	}

	const df_texture_state* st = self->selected_texture1;
	const ld_size video = st != NULL ? df_texture_state_calc_display_dimensions(st) : (ld_size){0, 0};

	if (self->session == NULL || ld_rect_is_empty(picture) || video.width <= 0 || video.height <= 0)
	{
		self->subtitles_drawn_key = self->session != NULL ? df_av_session_subtitles_key(self->session, time_now) : 0;
		self->subtitles_requested_key = self->subtitles_drawn_key;
		for (size_t i = 0; i < self->subtitle_textures.count; ++i)
		{
			const df_subtitle_texture_entry* e = (const df_subtitle_texture_entry*)df_array_at(&self->subtitle_textures,
			                                                                                   i);
			if (e->surface != NULL)
			{
				df_image_release(e->surface);
			}
			if (textures != NULL && e->tex.generation != 0)
			{
				draw_textures_remove(textures, e->tex);
			}
		}
		df_array_clear(&self->subtitle_textures);
		return;
	}

	df_av_session_subtitles_layout(self->session, video);
	df_array shown;
	df_array_init(&shown, sizeof(df_subtitle_event));
	df_av_session_subtitles(self->session, time_now, &shown);
	self->subtitles_drawn_key = df_subtitle_shown_key(&shown);
	self->subtitles_requested_key = self->subtitles_drawn_key;

	if (shown.count == 0)
	{
		df_array_free(&shown);
		for (size_t i = 0; i < self->subtitle_textures.count; ++i)
		{
			const df_subtitle_texture_entry* e = (const df_subtitle_texture_entry*)df_array_at(&self->subtitle_textures,
			                                                                                   i);
			if (e->surface != NULL)
			{
				df_image_release(e->surface);
			}
			if (textures != NULL && e->tex.generation != 0)
			{
				draw_textures_remove(textures, e->tex);
			}
		}
		df_array_clear(&self->subtitle_textures);
		return;
	}

	const int32_t margin = (int32_t)llround(8.0 * (double)scale_factor);

	df_array placements;
	df_array_init(&placements, sizeof(df_subtitle_placement));
	(void)df_place_subtitles_on_picture(&shown, video, picture, 0, 0.0, margin, &placements);

	df_array next_textures;
	df_array_init(&next_textures, sizeof(df_subtitle_texture_entry));

	for (size_t i = 0; i < placements.count; ++i)
	{
		const df_subtitle_placement* p = (const df_subtitle_placement*)df_array_at(&placements, i);
		const df_image* surface = p->bitmap != NULL ? p->bitmap->surface : NULL;
		if (surface == NULL)
		{
			continue;
		}
		draw_texture_ref tex = {0, 0};
		for (size_t j = 0; j < self->subtitle_textures.count; ++j)
		{
			const df_subtitle_texture_entry* cached = (const df_subtitle_texture_entry*)
				df_array_at(&self->subtitle_textures, j);
			if (cached->surface == surface)
			{
				tex = cached->tex;
				break;
			}
		}
		if (tex.generation == 0 && textures != NULL)
		{
			if (draw_textures_put(textures, dd_image_slice_view(surface->pixels), &tex) != DD_OK)
			{
				continue;
			}
		}
		if (tex.generation != 0)
		{
			const ld_rect src = {0, 0, surface->pixels.width, surface->pixels.height};
			draw_list_image(dc, tex, p->bounds, src, 0, 1.0f, DRAW_SAMPLER_BILINEAR);

			df_subtitle_texture_entry* slot = (df_subtitle_texture_entry*)df_array_push(&next_textures);
			if (slot != NULL)
			{
				slot->surface = df_image_retain(surface);
				slot->tex = tex;
			}
		}
	}

	for (size_t i = 0; i < self->subtitle_textures.count; ++i)
	{
		const df_subtitle_texture_entry* e = (const df_subtitle_texture_entry*)df_array_at(&self->subtitle_textures, i);
		bool retained = false;
		for (size_t j = 0; j < next_textures.count; ++j)
		{
			const df_subtitle_texture_entry* kept = df_array_at(&next_textures, j);
			retained |= kept->surface == e->surface;
		}
		if (!retained && textures != NULL && e->tex.generation != 0)
		{
			draw_textures_remove(textures, e->tex);
		}
		if (e->surface != NULL)
		{
			df_image_release(e->surface);
		}
	}
	df_array_free(&self->subtitle_textures);
	self->subtitle_textures = next_textures;

	df_array_free(&placements);
	for (size_t i = 0; i < shown.count; ++i)
	{
		df_subtitle_event* ev = (df_subtitle_event*)df_array_at(&shown, i);
		df_subtitle_event_free(ev);
	}
	df_array_free(&shown);
}

bool df_display_state_is_zoom_mode(const df_display_state* self)
{
	if (self == NULL || !self->can_zoom)
	{
		return false;
	}
	return self->temporary_zoom || !df_zoom_view_state_is_fit(df_display_state_current_zoom_state(self));
}

bool df_display_state_zoom(const df_display_state* self)
{
	if (self == NULL || !self->can_zoom)
	{
		return false;
	}
	const double fit = df_display_state_zoom_fit_scale(self, df_display_state_active_zoom_pane(self));
	return df_zoom_view_state_is_magnified(df_display_state_current_zoom_state(self), fit);
}

void df_display_state_set_zoom(df_display_state* self, bool zoom)
{
	if (self == NULL)
	{
		return;
	}
	const df_zoom_view_state* cur = df_display_state_current_zoom_state(self);
	const bool changes = zoom ? !df_display_state_zoom(self) : !df_zoom_view_state_is_fit(cur);
	if (!changes)
	{
		return;
	}
	df_display_state_stop_slideshow(self);
	if (self->is_two)
	{
		df_zoom_view_state* s1 = &self->comparison_zoom.primary;
		df_zoom_view_state* s2 = &self->comparison_zoom.secondary;
		if (zoom)
		{
			df_zoom_view_state_set_explicit(s1, 1.0, s1->center);
			df_zoom_view_state_set_explicit(s2, 1.0, s2->center);
		}
		else
		{
			df_zoom_view_state_fit(s1);
			df_zoom_view_state_fit(s2);
		}
	}
	else if (self->common != NULL)
	{
		if (zoom)
		{
			df_zoom_view_state_set_explicit(&self->common->zoom, 1.0, self->common->zoom.center);
		}
		else
		{
			df_zoom_view_state_fit(&self->common->zoom);
		}
	}
	++self->zoom_activity_generation;
	self->zoom_activity_time = df_av_now();
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_TOOLTIP |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_CONTROLLER);
}

void df_display_state_toggle_zoom(df_display_state* self)
{
	if (self == NULL)
	{
		return;
	}
	df_display_state_set_zoom(self, df_zoom_view_state_is_fit(df_display_state_current_zoom_state(self)));
}

void df_display_state_toggle_zoom_fit(df_display_state* self)
{
	if (self == NULL)
	{
		return;
	}
	if (self->is_two)
	{
		df_zoom_view_state_toggle_fit(&self->comparison_zoom.primary);
		df_zoom_view_state_toggle_fit(&self->comparison_zoom.secondary);
	}
	else if (self->common != NULL)
	{
		df_zoom_view_state_toggle_fit(&self->common->zoom);
	}
	++self->zoom_activity_generation;
	self->zoom_activity_time = df_av_now();
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_CONTROLLER);
}

double df_display_state_zoom_fit_scale(const df_display_state* self, df_zoom_pane pane)
{
	if (self == NULL)
	{
		return 1.0;
	}
	const size_t idx = pane == DF_ZOOM_PANE_PRIMARY ? 0 : 1;
	const df_zoom_layout_state* layout = &self->zoom_layouts[idx];
	return df_zoom_fit_scale(layout->source_extent, layout->viewport_extent, df_setting()->scale_up);
}

int32_t df_display_state_zoom_scale_percent(const df_display_state* self)
{
	const double fit = df_display_state_zoom_fit_scale(self, df_display_state_active_zoom_pane(self));
	return (int32_t)llround(df_zoom_view_state_effective_scale(df_display_state_current_zoom_state(self), fit) * 100.0);
}

void df_display_state_zoom_layout(df_display_state* self, ld_sizef source, ld_sizef viewport, ld_pointf origin,
                                  df_zoom_pane pane)
{
	if (self == NULL || (!self->is_two && self->common == NULL))
	{
		return;
	}
	const size_t idx = pane == DF_ZOOM_PANE_PRIMARY ? 0 : 1;
	df_zoom_layout_state* layout = &self->zoom_layouts[idx];
	layout->source_extent = source;
	layout->viewport_extent = viewport;
	layout->viewport_origin = origin;
	df_zoom_view_state* state = self->is_two ? df_comparison_zoom_state_of(&self->comparison_zoom, pane)
	                                         : &self->common->zoom;
	const double fit = df_display_state_zoom_fit_scale(self, pane);
	df_zoom_view_state_update_source(state, source, fit);
	df_zoom_view_state_update_fit_variant(state, source, viewport, df_setting()->scale_up);
	if (layout->pending_reanchor)
	{
		const ld_pointf anchor = {layout->pending_client_anchor.x - origin.x,
		                          layout->pending_client_anchor.y - origin.y};
		df_zoom_view_state_center_source_point_at(state, layout->pending_source_anchor, source, viewport, fit, anchor);
		layout->pending_reanchor = false;
	}
}

bool df_display_state_declares_equirectangular(const df_display_state* self, const df_view_state* state)
{
	if (self == NULL || state == NULL || !self->is_one || self->item1_key == 0)
	{
		return false;
	}
	const df_item* item1 = df_listing_find(&state->listing, self->item1_key);
	if (item1 == NULL)
	{
		return false;
	}
	const df_item_metadata* md = df_item_metadata_of(item1);
	return md != NULL && md->panorama == DF_PANORAMA_EQUIRECTANGULAR && md->width > 0 && md->height > 0;
}

bool df_display_state_panorama_projects(const df_display_state* self, const df_view_state* state)
{
	if (!df_display_state_declares_equirectangular(self, state) || self->common->panorama.flat)
	{
		return false;
	}
	return !df_setting()->show_rotated || self->selected_texture1 == NULL ||
	       self->selected_texture1->display_orientation == DD_ORIENTATION_TOP_LEFT;
}

bool df_display_state_is_panorama_projected(const df_display_state* self, const df_view_state* state)
{
	return df_display_state_is_zoom_mode(self) && !self->temporary_zoom &&
	       df_display_state_panorama_projects(self, state);
}

df_panorama_request df_display_state_panorama_draw_request(const df_display_state* self, const df_view_state* state)
{
	df_panorama_request req;
	memset(&req, 0, sizeof req);
	if (!df_display_state_is_panorama_projected(self, state))
	{
		return req;
	}
	req.active = true;
	req.geometry = self->common->panorama.geometry;
	req.view = self->common->panorama.view;
	return req;
}

void df_display_state_panorama_item(df_display_state* self, dd_string path, ld_size source, int64_t modified)
{
	df_panorama_session* session = &self->common->panorama;
	if (dd_string_eq(session->path, path) && session->source.width == source.width &&
	    session->source.height == source.height && session->modified == modified)
	{
		return;
	}
	const bool same_path = dd_string_eq(session->path, path);
	session->path = df_intern(path);
	session->source = source;
	session->modified = modified;
	session->geometry = df_panorama_geometry_assumed(source);
	session->resolved = false;
	session->reset_view_on_resolve = !same_path;
	if (!same_path)
	{
		session->flat = false;
		df_panorama_view_reset(&session->view, &session->geometry);
	}
}

void df_display_state_panorama_geometry(df_display_state* self, dd_string path, const df_panorama_geometry* declared,
                                        ld_size source, int64_t modified)
{
	df_panorama_session* session = &self->common->panorama;
	if (!dd_string_eq(session->path, path) || session->source.width != source.width ||
	    session->source.height != source.height || session->modified != modified || session->resolved)
	{
		return;
	}
	const df_panorama_geometry resolved = df_panorama_geometry_resolve(declared, source);
	if (!df_panorama_geometry_is_valid(&resolved))
	{
		return;
	}
	session->geometry = resolved;
	session->resolved = true;
	if (session->reset_view_on_resolve)
	{
		df_panorama_view_reset(&session->view, &session->geometry);
		session->reset_view_on_resolve = false;
	}
	/* The viewers project through the geometry and the camera: they take them again. */
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_MEDIA_ELEMENTS);
}

static size_t zoom_pane_index(df_zoom_pane pane)
{
	return pane == DF_ZOOM_PANE_PRIMARY ? 0 : 1;
}

static df_zoom_layout_state* current_zoom_layout(df_display_state* self)
{
	return &self->zoom_layouts[zoom_pane_index(df_display_state_active_zoom_pane(self))];
}

static const df_zoom_layout_state* current_zoom_layout_const(const df_display_state* self)
{
	return &self->zoom_layouts[zoom_pane_index(df_display_state_active_zoom_pane(self))];
}

static double current_zoom_fit_scale(const df_display_state* self)
{
	return df_display_state_zoom_fit_scale(self, df_display_state_active_zoom_pane(self));
}

static df_zoom_view_state* active_zoom_state_mut(df_display_state* self)
{
	if (self->is_two)
	{
		return df_comparison_zoom_active_state(&self->comparison_zoom);
	}
	return self->common != NULL ? &self->common->zoom : NULL;
}

static void sync_zoom_if_two(df_display_state* self)
{
	if (self->is_two)
	{
		df_comparison_zoom_sync_inactive(&self->comparison_zoom);
	}
}

static bool displays_as_panorama(const df_display_state* self, const df_view_state* state)
{
	if (self == NULL || state == NULL || !self->is_one || self->item1_key == 0)
	{
		return false;
	}
	const df_item* item1 = df_listing_find(&state->listing, self->item1_key);
	if (item1 == NULL)
	{
		return false;
	}
	const df_item_metadata* md = df_item_metadata_of(item1);
	return md != NULL && df_item_metadata_displays_as_panorama(md);
}

static bool panorama_enters_at_100(const df_display_state* self, const df_view_state* state)
{
	return df_zoom_view_state_is_fit(df_display_state_current_zoom_state(self)) && displays_as_panorama(self, state) &&
	       current_zoom_fit_scale(self) < 1.0;
}

static void enter_panorama_projection(df_display_state* self, bool temporary)
{
	const double fit = current_zoom_fit_scale(self);
	const double scale = fit < 1.0 ? 1.0 : fit * 1.5;
	df_zoom_view_state* zs = active_zoom_state_mut(self);
	if (zs != NULL)
	{
		df_zoom_view_state_set_explicit(zs, scale, zs->center);
		sync_zoom_if_two(self);
	}
	if (self->common != NULL)
	{
		df_panorama_view_reset(&self->common->panorama.view, &self->common->panorama.geometry);
	}
	self->temporary_zoom = temporary;
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_CONTROLLER);
}

static void panorama_step_fov(df_display_state* self, int32_t direction)
{
	if (direction == 0 || self->common == NULL)
	{
		return;
	}
	if (!df_panorama_view_step_fov(&self->common->panorama.view, direction))
	{
		df_display_state_set_zoom(self, false);
		return;
	}
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_CONTROLLER);
}

static void zoom_100_at(df_display_state* self, ld_pointf anchor)
{
	if (self == NULL)
	{
		return;
	}
	const df_view_state* vs = df_view_state_instance();
	if (self->common != NULL && df_display_state_declares_equirectangular(self, vs))
	{
		self->common->panorama.flat = true;
	}

	df_zoom_layout_state* layout = current_zoom_layout(self);
	const double fit = current_zoom_fit_scale(self);
	const df_zoom_view_state* cur = df_display_state_current_zoom_state(self);
	const ld_pointf source_anchor = df_zoom_view_state_source_point_at(cur, layout->source_extent,
	                                                                   layout->viewport_extent, fit, anchor);
	const double old_scale = df_zoom_view_state_effective_scale(cur, fit);
	df_zoom_view_state* zs = active_zoom_state_mut(self);
	if (zs != NULL)
	{
		df_zoom_view_state_set_anchored(zs, 1.0, old_scale, layout->source_extent, layout->viewport_extent, anchor);
		sync_zoom_if_two(self);
	}
	df_display_state_mark_zoom_activity(self);
	layout->pending_source_anchor = source_anchor;
	layout->pending_client_anchor = (ld_pointf){layout->viewport_origin.x + anchor.x,
	                                            layout->viewport_origin.y + anchor.y};
	layout->pending_reanchor = true;
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_CONTROLLER);
}

const struct df_item* df_display_state_item1(const df_display_state* self)
{
	if (self == NULL || self->item1_key == 0)
	{
		return NULL;
	}
	const df_view_state* vs = df_view_state_instance();
	return vs != NULL ? df_listing_find(&vs->listing, self->item1_key) : NULL;
}

bool df_display_state_can_place_faces(const df_display_state* self)
{
	if (self == NULL || self->selected_texture1 == NULL || !self->is_one || self->item1_key == 0)
	{
		return false;
	}
	const df_view_state* vs = df_view_state_instance();
	if (vs == NULL || df_listing_find(&vs->listing, self->item1_key) == NULL)
	{
		return false;
	}
	if (df_display_state_is_panorama_projected(self, vs))
	{
		return false;
	}
	if (self->selected_texture1->preview_quarter_turns != 0)
	{
		return false;
	}
	return df_setting()->show_rotated ||
	       df_file_load_result_orientation(&self->selected_texture1->loaded) == DD_ORIENTATION_TOP_LEFT;
}

double df_display_state_media_pos(const df_display_state* self)
{
	return self != NULL && self->session != NULL ? df_av_session_last_frame_time(self->session) : 0.0;
}

bool df_display_state_can_zoom(const df_display_state* self)
{
	return self != NULL && self->can_zoom;
}

void df_display_state_mark_zoom_activity(df_display_state* self)
{
	if (self == NULL)
	{
		return;
	}
	++self->zoom_activity_generation;
	self->zoom_activity_time = df_av_now();
}

void df_display_state_flip_zoom_pane(df_display_state* self)
{
	if (self == NULL || !self->is_two)
	{
		return;
	}
	const df_zoom_pane other = df_comparison_zoom_other(self->comparison_zoom.active);
	if (self->comparison_zoom.active != other)
	{
		df_comparison_zoom_set_active(&self->comparison_zoom, other);
		df_display_state_mark_zoom_activity(self);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
		                         DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_MEDIA_ELEMENTS |
		                         DF_VIEW_INVALID_CONTROLLER);
	}
}

void df_display_state_zoom_100(df_display_state* self)
{
	if (self == NULL)
	{
		return;
	}
	const df_zoom_layout_state* layout = current_zoom_layout_const(self);
	zoom_100_at(self, (ld_pointf){layout->viewport_extent.width * 0.5f, layout->viewport_extent.height * 0.5f});
}

void df_display_state_zoom_fit_variant(df_display_state* self, df_zoom_scale_mode mode)
{
	if (self == NULL)
	{
		return;
	}
	const df_zoom_layout_state* layout = current_zoom_layout_const(self);
	df_zoom_view_state* zs = active_zoom_state_mut(self);
	if (zs != NULL)
	{
		if (mode == DF_ZOOM_SCALE_FIT_WIDTH)
		{
			df_zoom_view_state_fit_width(zs, layout->source_extent, layout->viewport_extent);
		}
		else if (mode == DF_ZOOM_SCALE_FILL)
		{
			df_zoom_view_state_fill(zs, layout->source_extent, layout->viewport_extent);
		}
		else
		{
			df_zoom_view_state_fit(zs);
		}
		sync_zoom_if_two(self);
	}
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_CONTROLLER);
}

void df_display_state_zoom_scale(df_display_state* self, double scale)
{
	if (self == NULL)
	{
		return;
	}
	const df_zoom_layout_state* layout = current_zoom_layout_const(self);
	const ld_pointf anchor = {layout->viewport_extent.width * 0.5f, layout->viewport_extent.height * 0.5f};
	const double fit = current_zoom_fit_scale(self);
	const double old_scale = df_zoom_view_state_effective_scale(df_display_state_current_zoom_state(self), fit);
	df_zoom_view_state* zs = active_zoom_state_mut(self);
	if (zs != NULL)
	{
		df_zoom_view_state_set_anchored(zs, scale, old_scale, layout->source_extent, layout->viewport_extent, anchor);
		sync_zoom_if_two(self);
	}
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_CONTROLLER);
}

void df_display_state_adjust_zoom_scale(df_display_state* self, int32_t direction)
{
	if (self == NULL || direction == 0)
	{
		return;
	}
	const df_zoom_layout_state* layout = current_zoom_layout_const(self);
	const ld_pointf anchor = {layout->viewport_extent.width * 0.5f, layout->viewport_extent.height * 0.5f};
	const df_view_state* vs = df_view_state_instance();

	if (df_display_state_is_panorama_projected(self, vs))
	{
		panorama_step_fov(self, direction);
		return;
	}
	if (direction > 0 && df_display_state_panorama_projects(self, vs) &&
	    df_zoom_view_state_is_fit(df_display_state_current_zoom_state(self)))
	{
		enter_panorama_projection(self, false);
		return;
	}
	if (direction > 0 && panorama_enters_at_100(self, vs))
	{
		zoom_100_at(self, anchor);
		return;
	}

	const double fit = current_zoom_fit_scale(self);
	df_zoom_view_state* zs = active_zoom_state_mut(self);
	if (zs != NULL)
	{
		df_zoom_view_state_step(zs, direction, fit, layout->source_extent, layout->viewport_extent, anchor);
		sync_zoom_if_two(self);
	}
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_CONTROLLER);
}

void df_display_state_pan_zoom(df_display_state* self, ld_pointf client_delta, const df_zoom_view_state* start)
{
	if (self == NULL || start == NULL)
	{
		return;
	}
	const df_zoom_layout_state* layout = current_zoom_layout_const(self);
	const double fit = current_zoom_fit_scale(self);
	df_zoom_view_state* zs = active_zoom_state_mut(self);
	if (zs != NULL)
	{
		*zs = *start;
		const double scale = df_zoom_view_state_effective_scale(zs, fit);
		const ld_pointf src_delta = {scale != 0.0 ? (float)(-(double)client_delta.x / scale) : 0.0f,
		                             scale != 0.0 ? (float)(-(double)client_delta.y / scale) : 0.0f};
		df_zoom_view_state_pan_source(zs, src_delta, layout->source_extent, layout->viewport_extent, fit);
		sync_zoom_if_two(self);
	}
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS);
}

void df_display_state_pan_zoom_by(df_display_state* self, df_pointd delta)
{
	if (self == NULL)
	{
		return;
	}
	const df_zoom_layout_state* layout = current_zoom_layout_const(self);
	const double fit = current_zoom_fit_scale(self);
	df_zoom_view_state* zs = active_zoom_state_mut(self);
	if (zs != NULL)
	{
		const double scale = df_zoom_view_state_effective_scale(zs, fit);
		const ld_pointf src_delta = {scale != 0.0 ? (float)(delta.x / scale) : 0.0f,
		                             scale != 0.0 ? (float)(delta.y / scale) : 0.0f};
		df_zoom_view_state_pan_source(zs, src_delta, layout->source_extent, layout->viewport_extent, fit);
		sync_zoom_if_two(self);
	}
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS);
}

void df_display_state_pan_zoom_to_horizontal_edge(df_display_state* self, bool right)
{
	if (self == NULL)
	{
		return;
	}
	const df_zoom_layout_state* layout = current_zoom_layout_const(self);
	const double fit = current_zoom_fit_scale(self);
	df_zoom_view_state* zs = active_zoom_state_mut(self);
	if (zs != NULL)
	{
		const ld_pointf src_delta = {right ? layout->source_extent.width : -layout->source_extent.width, 0.0f};
		df_zoom_view_state_pan_source(zs, src_delta, layout->source_extent, layout->viewport_extent, fit);
		sync_zoom_if_two(self);
	}
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS);
}

void df_display_state_zoom_center(df_display_state* self, df_pointd center)
{
	df_zoom_view_state* zs = self != NULL ? active_zoom_state_mut(self) : NULL;
	if (zs == NULL)
	{
		return;
	}
	const df_zoom_layout_state* layout = current_zoom_layout_const(self);
	const double fit = current_zoom_fit_scale(self);
	df_zoom_view_state_set_center(zs, center);
	/* No further than the picture's edge lets it: a pan from here moves at once. */
	df_zoom_view_state_pan_source(zs, (ld_pointf){0.0f, 0.0f}, layout->source_extent, layout->viewport_extent, fit);
	sync_zoom_if_two(self);
	df_display_state_mark_zoom_activity(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS);
}

void df_display_state_toggle_panorama_projection(df_display_state* self)
{
	const df_view_state* vs = df_view_state_instance();
	if (self == NULL || self->common == NULL || !df_display_state_declares_equirectangular(self, vs))
	{
		return;
	}
	if (self->common->panorama.flat)
	{
		self->common->panorama.flat = false;
		if (!df_display_state_panorama_projects(self, vs))
		{
			self->common->panorama.flat = true;
			return;
		}
		enter_panorama_projection(self, false);
	}
	else
	{
		df_display_state_zoom_100(self);
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
}

static double other_zoom_fit_scale(const df_display_state* self)
{
	return df_zoom_fit_scale(self->other_zoom_layout.source_extent, self->other_zoom_layout.viewport_extent,
	                         df_setting()->scale_up);
}

double df_display_state_other_zoom_fit_scale(const df_display_state* self)
{
	return self != NULL ? other_zoom_fit_scale(self) : 1.0;
}

/* The extent a picture shown at scale in a pane is decoded for: the pane, or the picture as large as it is shown. */
static ld_size shown_extent(ld_size dims, double scale, ld_sizef pane)
{
	return (ld_size){round_px_clamped(fmax((double)pane.width, (double)dims.width * scale)),
	                 round_px_clamped(fmax((double)pane.height, (double)dims.height * scale))};
}

void df_display_state_layout_other_screen(df_display_state* self, df_zoom_view_state* oz, ld_sizef port, float gap,
                                          bool full, draw_textures* textures)
{
	if (self == NULL || oz == NULL || port.width <= 0.0f || port.height <= 0.0f)
	{
		return;
	}
	df_texture_state* t1 = self->selected_texture1;
	df_texture_state* t2 = self->selected_texture2;
	const ld_size dims1 = df_texture_state_calc_display_dimensions(t1);
	const ld_size dims2 = df_texture_state_calc_display_dimensions(t2);
	const bool side = df_display_state_is_comparison(self) && dims2.width > 0 && dims2.height > 0;
	const ld_sizef pane = {side ? fmaxf(0.0f, (port.width - gap) * 0.5f) : port.width, port.height};

	double scale1 = 0.0;
	if (t1 != NULL)
	{
		if (dims1.width > 0 && dims1.height > 0 && pane.width > 0.0f)
		{
			const ld_sizef src = {(float)dims1.width, (float)dims1.height};
			df_zoom_layout_state* layout = &self->other_zoom_layout;
			layout->source_extent = src;
			layout->viewport_extent = pane;
			layout->viewport_origin = (ld_pointf){0.0f, 0.0f};
			const double fit = other_zoom_fit_scale(self);
			df_zoom_view_state_update_source(oz, src, fit);
			df_zoom_view_state_update_fit_variant(oz, src, pane, df_setting()->scale_up);
			scale1 = full ? 1.0 : df_zoom_view_state_effective_scale(oz, fit);
		}
		t1->presentation_extent = shown_extent(dims1, scale1, pane);
		(void)df_texture_state_prepare_picture(t1, NULL, textures);
	}

	if (t2 != NULL)
	{
		double scale2 = 0.0;
		if (side && pane.width > 0.0f)
		{
			/* As the viewer shows it: at its own fit, or at the main one's zoom matched by width. */
			const ld_sizef src2 = {(float)dims2.width, (float)dims2.height};
			scale2 = df_zoom_fit_scale(src2, pane, df_setting()->scale_up);
			const bool fitted = df_zoom_view_state_is_fit(oz) || df_zoom_view_state_is_carried_fit(oz);
			if (scale1 > 0.0 && (full || !fitted))
			{
				scale2 = scale1 * (double)dims1.width / (double)dims2.width;
			}
		}
		t2->presentation_extent = shown_extent(dims2, scale2, side ? pane : port);
		(void)df_texture_state_prepare_picture(t2, NULL, textures);
	}
}

bool df_display_state_other_screen_zooms(const df_display_state* self)
{
	if (self == NULL)
	{
		return false;
	}
	const df_zoom_layout_state* layout = &self->other_zoom_layout;
	return self->can_zoom && self->is_one && layout->viewport_extent.width > 0.0f &&
	       layout->viewport_extent.height > 0.0f && layout->source_extent.width > 0.0f &&
	       layout->source_extent.height > 0.0f;
}

int32_t df_display_state_other_zoom_percent(const df_display_state* self)
{
	if (self == NULL || self->common == NULL)
	{
		return 0;
	}
	const double fit = other_zoom_fit_scale(self);
	return (int32_t)llround(df_zoom_view_state_effective_scale(&self->common->other_zoom, fit) * 100.0);
}

bool df_display_state_other_zoom_magnified(const df_display_state* self)
{
	if (!df_display_state_other_screen_zooms(self) || self->common == NULL)
	{
		return false;
	}
	return df_zoom_view_state_is_magnified(&self->common->other_zoom, other_zoom_fit_scale(self));
}

void df_display_state_other_zoom_center(df_display_state* self, df_pointd center)
{
	if (!df_display_state_other_screen_zooms(self) || self->common == NULL)
	{
		return;
	}
	df_zoom_view_state* oz = &self->common->other_zoom;
	const df_zoom_layout_state* layout = &self->other_zoom_layout;
	const double fit = other_zoom_fit_scale(self);
	df_zoom_view_state_set_center(oz, center);
	df_zoom_view_state_pan_source(oz, (ld_pointf){0.0f, 0.0f}, layout->source_extent, layout->viewport_extent, fit);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_MEDIA_ELEMENTS);
}

static ld_rectf shown_source(const df_zoom_view_state* zoom, const df_zoom_layout_state* layout, double fit)
{
	const ld_sizef source = layout->source_extent;
	const ld_sizef viewport = layout->viewport_extent;
	if (source.width <= 0.0f || source.height <= 0.0f || viewport.width <= 0.0f || viewport.height <= 0.0f)
	{
		return (ld_rectf){0.0f, 0.0f, 0.0f, 0.0f};
	}
	const df_rectd dest_d = df_zoom_view_state_geometry(zoom, source, viewport, fit).destination;
	const ld_rectf destination = {(float)dest_d.x, (float)dest_d.y, (float)dest_d.width, (float)dest_d.height};
	const ld_rectf shown = df_client_rect_to_source((ld_rectf){0.0f, 0.0f, viewport.width, viewport.height},
	                                                destination, source);
	if (shown.width >= source.width - 1.0f && shown.height >= source.height - 1.0f)
	{
		return (ld_rectf){0.0f, 0.0f, 0.0f, 0.0f};
	}
	return shown;
}

ld_rectf df_display_state_other_shown_source(const df_display_state* self)
{
	if (!df_display_state_other_screen_zooms(self) || self->common == NULL)
	{
		return (ld_rectf){0.0f, 0.0f, 0.0f, 0.0f};
	}
	return shown_source(&self->common->other_zoom, &self->other_zoom_layout, other_zoom_fit_scale(self));
}

ld_rectf df_display_state_window_shown_source(const df_display_state* self)
{
	if (self == NULL || !self->can_zoom || !self->is_one)
	{
		return (ld_rectf){0.0f, 0.0f, 0.0f, 0.0f};
	}
	const df_view_state* vs = df_view_state_instance();
	if (vs != NULL && df_display_state_is_panorama_projected(self, vs))
	{
		return (ld_rectf){0.0f, 0.0f, 0.0f, 0.0f};
	}
	return shown_source(df_display_state_current_zoom_state(self), current_zoom_layout_const(self),
	                    current_zoom_fit_scale(self));
}

ld_rect df_comparison_divider_device_bounds(ld_rect logical_bounds, ld_point media_offset)
{
	return ld_rect_offset(logical_bounds, media_offset);
}
