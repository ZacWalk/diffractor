// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Map view base implementation handling canvas paint, pointer panning, wheel zooming,
// marker hover tooltips, and marker clicks over df_map_engine.

#include "view_map.h"

#include "app.h"
#include "ui_view.h"

#include <stdlib.h>

static void map_view_invalidate(void* ctx)
{
	df_map_view* self = (df_map_view*)ctx;
	if (self->host_view != NULL && ui_view_shown(self->host_view) && self->canvas_id != 0)
	{
		ui_update(self->host_view, self->canvas_id);
	}
}

void df_map_view_init(df_map_view* self, df_view_state* state, ui_view* host_view, uint32_t canvas_id,
                      const df_map_view_callbacks* callbacks)
{
	memset(self, 0, sizeof *self);
	self->state = state;
	self->host_view = host_view;
	self->canvas_id = canvas_id;
	self->hover_marker = -1;
	if (callbacks != NULL)
	{
		self->callbacks = *callbacks;
	}
	df_map_engine_init(&self->engine, map_view_invalidate, self);
}

void df_map_view_free(df_map_view* self)
{
	draw_textures* textures = self->state != NULL ? self->state->textures : NULL;
	df_map_engine_free(&self->engine, textures);
}

void df_map_view_set_location(df_map_view* self, df_gps loc)
{
	draw_textures* textures = self->state != NULL ? self->state->textures : NULL;
	const ld_rect bounds = {0, 0, self->extent.width, self->extent.height};
	df_map_engine_set_location(&self->engine, loc, bounds, textures);
}

void df_map_view_activate(df_map_view* self, ld_size extent)
{
	self->extent = extent;
	self->tracking = false;
	self->panned = false;
	self->hover_marker = -1;
	if (self->state != NULL)
	{
		df_view_state_stop(self->state);
	}
	draw_textures* textures = self->state != NULL ? self->state->textures : NULL;
	const ld_rect bounds = {0, 0, extent.width, extent.height};
	df_map_engine_fetch_tiles_for_bounds(&self->engine, bounds, textures);
}

void df_map_view_deactivate(df_map_view* self)
{
	self->tracking = false;
	self->panned = false;
	self->hover_marker = -1;
	draw_textures* textures = self->state != NULL ? self->state->textures : NULL;
	df_map_engine_clear_caches(&self->engine, textures);
}

void df_map_view_resize(df_map_view* self, ld_size extent)
{
	if (self->extent.width == extent.width && self->extent.height == extent.height)
	{
		return;
	}
	self->extent = extent;
	draw_textures* textures = self->state != NULL ? self->state->textures : NULL;
	df_map_engine_fetch_tiles_for_bounds(&self->engine, (ld_rect){0, 0, extent.width, extent.height}, textures);
}

void df_map_view_paint(df_map_view* self, const ui_paint_event* p)
{
	draw_textures* textures = self->state != NULL ? self->state->textures : NULL;
	df_map_engine_render(&self->engine, p, textures, self->extent);
}

uint32_t df_map_view_pointer(df_map_view* self, ui_canvas_state* canvas, const ui_input* in)
{
	if (in == NULL)
	{
		return UI_DEFAULT;
	}

	draw_textures* textures = self->state != NULL ? self->state->textures : NULL;
	const ld_rect bounds = {0, 0, self->extent.width, self->extent.height};
	const ld_point pt = {(int32_t)lround((double)in->at.x), (int32_t)lround((double)in->at.y)};

	switch ((ui_input_kind)in->kind)
	{
	case UI_IN_POINTER_DOWN:
		if (in->button != UI_POINTER_LEFT)
		{
			return UI_DEFAULT;
		}
		self->tracking = true;
		self->panned = false;
		self->start_loc = pt;
		self->last_loc = pt;
		if (canvas != NULL)
		{
			canvas->cursor = UI_CURSOR_GRABBING;
		}
		df_map_engine_pan_start(&self->engine);
		df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP);
		return UI_DONE;

	case UI_IN_POINTER_MOVE:
		self->last_loc = pt;
		if (self->tracking)
		{
			const int32_t dx = pt.x - self->start_loc.x;
			const int32_t dy = pt.y - self->start_loc.y;
			if (dx > 2 || dx < -2 || dy > 2 || dy < -2)
			{
				self->panned = true;
			}
			(void)df_map_engine_pan(&self->engine, self->start_loc, pt, bounds, textures);
			return UI_DONE;
		}

		if (canvas != NULL)
		{
			canvas->cursor = UI_CURSOR_GRAB;
		}

		{
			ld_point anchor = {0, 0};
			int32_t count = 0;
			const int32_t marker = df_map_engine_hit_test_marker(&self->engine, pt, self->extent, &anchor, &count);
			if (marker != self->hover_marker)
			{
				self->hover_marker = marker;
				df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_VIEW_REDRAW);
			}
		}
		return UI_DONE;

	case UI_IN_POINTER_UP:
		if (in->button != UI_POINTER_LEFT || !self->tracking)
		{
			return UI_DEFAULT;
		}
		self->tracking = false;
		if (canvas != NULL)
		{
			canvas->cursor = UI_CURSOR_GRAB;
		}

		{
			ld_point anchor = {0, 0};
			int32_t count = 0;
			const bool on_marker = !self->panned &&
			                       df_map_engine_hit_test_marker(&self->engine, pt, self->extent, &anchor, &count) >= 0;
			const df_gps marker_gps = on_marker ? df_map_engine_gps_at_screen(&self->engine, anchor, self->extent)
			                                    : df_gps_empty();

			const df_gps new_center = df_map_engine_pan_end(&self->engine, self->start_loc, pt, bounds, textures);
			self->last_loc = pt;
			df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP);

			if (self->callbacks.on_map_panned != NULL)
			{
				self->callbacks.on_map_panned(self->callbacks.ctx, new_center);
			}

			if (on_marker && df_gps_is_valid(marker_gps))
			{
				self->hover_marker = -1;
				if (self->callbacks.on_marker_clicked != NULL)
				{
					self->callbacks.on_marker_clicked(self->callbacks.ctx, marker_gps, count);
				}
			}

			self->panned = false;
		}
		return UI_DONE;

	case UI_IN_POINTER_LEAVE:
		if (self->hover_marker != -1)
		{
			self->hover_marker = -1;
			df_frame_invalidate_view(DF_VIEW_INVALID_TOOLTIP | DF_VIEW_INVALID_VIEW_REDRAW);
		}
		return UI_DEFAULT;

	case UI_IN_CAPTURE_LOST:
		if (self->tracking)
		{
			self->tracking = false;
			self->panned = false;
			if (canvas != NULL)
			{
				canvas->cursor = UI_CURSOR_GRAB;
			}
			const df_gps center = df_map_engine_pan_end(&self->engine, self->start_loc, self->last_loc, bounds,
			                                            textures);
			if (self->callbacks.on_map_panned != NULL)
			{
				self->callbacks.on_map_panned(self->callbacks.ctx, center);
			}
		}
		return UI_DONE;

	case UI_IN_WHEEL:
		if (fabs((double)in->delta.y) <= 0.0001)
		{
			return UI_DEFAULT;
		}
		/* Positive wheel delta.y scrolls down (zooms out); negative scrolls up (zooms in). */
		{
			const int32_t notch = in->delta.y < 0.0f ? 1 : -1;
			if (df_map_engine_zoom(&self->engine, notch, bounds, textures))
			{
				if (self->callbacks.on_map_zoomed != NULL)
				{
					self->callbacks.on_map_zoomed(self->callbacks.ctx, df_map_engine_zoom_level(&self->engine));
				}
			}
		}
		return UI_DONE;

	case UI_IN_ZOOM:
		if (in->delta.x > 1.0f || (in->delta.x > 0.0f && in->delta.x < 1.0f))
		{
			const int32_t notch = in->delta.x > 1.0f ? 1 : -1;
			if (df_map_engine_zoom(&self->engine, notch, bounds, textures))
			{
				if (self->callbacks.on_map_zoomed != NULL)
				{
					self->callbacks.on_map_zoomed(self->callbacks.ctx, df_map_engine_zoom_level(&self->engine));
				}
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_IN_KEY_DOWN:
	case UI_IN_KEY_UP:
	case UI_IN_TEXT:
	case UI_IN_COMPOSE:
	case UI_IN_FOCUS:
	case UI_IN_DRAG_ENTER:
	case UI_IN_DRAG_OVER:
	case UI_IN_DRAG_LEAVE:
	case UI_IN_DROP:
	case UI_IN_DRAG_DONE:
	case UI_IN_CLOSED:
	case UI_IN_MOVED: return UI_DEFAULT;
	}

	return UI_DEFAULT;
}

uint32_t df_map_view_tooltip(const df_map_view* self, ui_reply* reply)
{
	if (self->tracking || self->callbacks.on_marker_tooltip == NULL)
	{
		return UI_DEFAULT;
	}

	ld_point anchor = {0, 0};
	int32_t count = 0;
	const int32_t marker = df_map_engine_hit_test_marker(&self->engine, self->last_loc, self->extent, &anchor, &count);
	if (marker >= 0)
	{
		return self->callbacks.on_marker_tooltip(self->callbacks.ctx, marker, count, anchor, reply);
	}
	return UI_DEFAULT;
}

void df_map_view_free_graphics_resources(df_map_view* self)
{
	draw_textures* textures = self->state != NULL ? self->state->textures : NULL;
	df_map_engine_free_graphics_resources(&self->engine, textures);
}
