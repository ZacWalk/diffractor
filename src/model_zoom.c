// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Pure image zoom math implementation.

#include "model_zoom.h"

#include <math.h>

// clang-format off
const double df_zoom_scale_ladder[DF_ZOOM_SCALE_LADDER_COUNT] = {
	0.05, 0.07, 0.10, 0.15, 0.20, 0.25, 0.33, 0.50, 0.67, 0.75,
	1.00, 1.50, 2.00, 3.00, 4.00, 6.00, 8.00, 12.00, 16.00
};
// clang-format on

static double clamp_axis(double value, double source_extent, double viewport_extent, double scale)
{
	if (source_extent <= 0.0 || source_extent * scale <= viewport_extent)
	{
		return 0.5;
	}
	const double half_visible = viewport_extent / (2.0 * source_extent * scale);
	return df_clamp_f64(value, half_visible, 1.0 - half_visible);
}

static df_pointd clamp_center(df_pointd center, ld_sizef source, ld_sizef viewport, double scale)
{
	df_pointd r;
	r.x = clamp_axis(center.x, (double)source.width, (double)viewport.width, scale);
	r.y = clamp_axis(center.y, (double)source.height, (double)viewport.height, scale);
	return r;
}

static bool double_equiv(double a, double b)
{
	return fabs(a - b) < 0.00001;
}

void df_zoom_view_state_init(df_zoom_view_state* self)
{
	memset(self, 0, sizeof *self);
	self->mode = DF_ZOOM_SCALE_FIT;
	self->scale = 1.0;
	self->center.x = 0.5;
	self->center.y = 0.5;
	self->last_explicit_center.x = 0.5;
	self->last_explicit_center.y = 0.5;
	self->restore_mode = DF_ZOOM_SCALE_EXPLICIT;
}

double df_zoom_fit_scale(ld_sizef source, ld_sizef viewport, bool enlarge)
{
	const double sw = (double)source.width;
	const double sh = (double)source.height;
	const double vw = (double)viewport.width;
	const double vh = (double)viewport.height;
	if (sw <= 0.0 || sh <= 0.0 || vw <= 0.0 || vh <= 0.0)
	{
		return 1.0;
	}
	const double sx = vw / sw;
	const double sy = vh / sh;
	const double scale = sx < sy ? sx : sy;
	return enlarge ? scale : (scale < 1.0 ? scale : 1.0);
}

double df_zoom_fit_variant_scale(df_zoom_scale_mode mode, ld_sizef source, ld_sizef viewport, bool enlarge)
{
	const double sw = (double)source.width;
	const double sh = (double)source.height;
	const double vw = (double)viewport.width;
	const double vh = (double)viewport.height;
	if (sw <= 0.0 || sh <= 0.0 || vw <= 0.0 || vh <= 0.0)
	{
		return 1.0;
	}
	double scale = df_zoom_fit_scale(source, viewport, enlarge);
	if (mode == DF_ZOOM_SCALE_FIT_WIDTH)
	{
		scale = vw / sw;
	}
	else if (mode == DF_ZOOM_SCALE_FILL)
	{
		const double sx = vw / sw;
		const double sy = vh / sh;
		scale = sx > sy ? sx : sy;
	}
	if (enlarge || mode != DF_ZOOM_SCALE_FIT)
	{
		return scale;
	}
	return scale < 1.0 ? scale : 1.0;
}

ld_pointf df_zoom_accelerate_pan(ld_pointf delta, double ramp)
{
	const double dx = (double)delta.x;
	const double dy = (double)delta.y;
	const double distance = hypot(dx, dy);
	if (distance <= 0.0 || ramp <= 0.0)
	{
		return delta;
	}
	const double factor = 1.0 + distance / ramp;
	ld_pointf r;
	r.x = (float)(dx * factor);
	r.y = (float)(dy * factor);
	return r;
}

df_pointd df_zoom_auto_pan_velocity(df_pointd offset, double dead_zone, double max_speed)
{
	const double ox = offset.x;
	const double oy = offset.y;
	const double distance = hypot(ox, oy);
	if (distance <= dead_zone || max_speed <= 0.0)
	{
		df_pointd z = {0.0, 0.0};
		return z;
	}
	const double raw = (distance - dead_zone) * 8.0;
	const double speed = raw < max_speed ? raw : max_speed;
	const double k = speed / distance;
	df_pointd r;
	r.x = ox * k;
	r.y = oy * k;
	return r;
}

ld_pointf df_zoom_navigator_center(ld_pointf location, ld_sizef extent)
{
	const double w = (double)extent.width > 1.0 ? (double)extent.width : 1.0;
	const double h = (double)extent.height > 1.0 ? (double)extent.height : 1.0;
	ld_pointf r;
	r.x = (float)df_clamp_f64((double)location.x / w, 0.0, 1.0);
	r.y = (float)df_clamp_f64((double)location.y / h, 0.0, 1.0);
	return r;
}

ld_pointf df_zoom_look_around_center(ld_pointf local, ld_sizef source, ld_sizef viewport, double scale)
{
	const double vw = (double)viewport.width;
	const double vh = (double)viewport.height;
	if (vw <= 0.0 || vh <= 0.0)
	{
		ld_pointf r = {0.5f, 0.5f};
		return r;
	}

	const bool horizontal_has_travel = (double)source.width * scale > vw + 1.0;
	const bool vertical_has_travel = (double)source.height * scale > vh + 1.0;

	ld_pointf r;
	r.x = (float)(horizontal_has_travel ? df_clamp_f64((double)local.x / vw, 0.0, 1.0) : 0.5);
	r.y = (float)(vertical_has_travel ? df_clamp_f64((double)local.y / vh, 0.0, 1.0) : 0.5);
	return r;
}

double df_zoom_view_state_effective_scale(const df_zoom_view_state* self, double fit)
{
	return df_zoom_view_state_is_fit(self) || self->carried_fit ? fit : self->scale;
}

bool df_zoom_view_state_is_magnified(const df_zoom_view_state* self, double fit)
{
	return df_zoom_view_state_effective_scale(self, fit) > fit + 0.000001;
}

void df_zoom_view_state_update_source(df_zoom_view_state* self, ld_sizef source, double fit)
{
	const bool source_changed = self->source.width > 0.0f && self->source.height > 0.0f &&
	                            (!double_equiv((double)self->source.width, (double)source.width) ||
	                             !double_equiv((double)self->source.height, (double)source.height));
	self->source = source;

	if (self->mode == DF_ZOOM_SCALE_EXPLICIT && (source_changed || self->carried_fit))
	{
		self->carried_fit = self->scale < fit;
	}
}

void df_zoom_view_state_update_fit_variant(df_zoom_view_state* self, ld_sizef source, ld_sizef viewport, bool enlarge)
{
	if (self->mode == DF_ZOOM_SCALE_FIT_WIDTH || self->mode == DF_ZOOM_SCALE_FILL)
	{
		self->scale = df_zoom_fit_variant_scale(self->mode, source, viewport, enlarge);
		self->carried_fit = false;
	}
}

void df_zoom_view_state_fit(df_zoom_view_state* self)
{
	if (!df_zoom_view_state_is_fit(self))
	{
		self->last_explicit_center = self->center;
		self->restore_mode = self->mode;
		self->has_explicit = true;
	}
	self->mode = DF_ZOOM_SCALE_FIT;
	self->center.x = 0.5f;
	self->center.y = 0.5f;
	self->carried_fit = false;
}

void df_zoom_view_state_fit_width(df_zoom_view_state* self, ld_sizef source, ld_sizef viewport)
{
	self->mode = DF_ZOOM_SCALE_FIT_WIDTH;
	self->scale = df_zoom_fit_variant_scale(self->mode, source, viewport, true);
	self->center.x = 0.5f;
	self->center.y = 0.5f;
	self->carried_fit = false;
}

void df_zoom_view_state_fill(df_zoom_view_state* self, ld_sizef source, ld_sizef viewport)
{
	self->mode = DF_ZOOM_SCALE_FILL;
	self->scale = df_zoom_fit_variant_scale(self->mode, source, viewport, true);
	self->center.x = 0.5f;
	self->center.y = 0.5f;
	self->carried_fit = false;
}

void df_zoom_view_state_set_explicit(df_zoom_view_state* self, double scale, df_pointd center)
{
	self->mode = DF_ZOOM_SCALE_EXPLICIT;
	self->scale = scale;
	self->center.x = df_clamp_f64(center.x, 0.0, 1.0);
	self->center.y = df_clamp_f64(center.y, 0.0, 1.0);
	self->last_explicit_center = self->center;
	self->carried_fit = false;
	self->has_explicit = true;
}

void df_zoom_view_state_set_center(df_zoom_view_state* self, df_pointd center)
{
	self->center.x = df_clamp_f64(center.x, 0.0, 1.0);
	self->center.y = df_clamp_f64(center.y, 0.0, 1.0);
	if (self->mode == DF_ZOOM_SCALE_EXPLICIT)
	{
		self->last_explicit_center = self->center;
	}
}

void df_zoom_view_state_set_anchored(df_zoom_view_state* self, double scale, double old_scale, ld_sizef source,
                                     ld_sizef viewport, ld_pointf anchor)
{
	const double sw = (double)source.width;
	const double sh = (double)source.height;
	if (sw <= 0.0 || sh <= 0.0 || old_scale <= 0.0 || scale <= 0.0)
	{
		return;
	}

	const double vcx = (double)viewport.width / 2.0;
	const double vcy = (double)viewport.height / 2.0;
	const df_pointd center = clamp_center(self->center, source, viewport, old_scale);
	const double sax = center.x * sw + ((double)anchor.x - vcx) / old_scale;
	const double say = center.y * sh + ((double)anchor.y - vcy) / old_scale;
	const double ncx = (sax - ((double)anchor.x - vcx) / scale) / sw;
	const double ncy = (say - ((double)anchor.y - vcy) / scale) / sh;

	self->mode = DF_ZOOM_SCALE_EXPLICIT;
	self->scale = scale;
	self->center.x = df_clamp_f64(ncx, 0.0, 1.0);
	self->center.y = df_clamp_f64(ncy, 0.0, 1.0);
	self->last_explicit_center = self->center;
	self->carried_fit = false;
	self->has_explicit = true;
}

ld_pointf df_zoom_view_state_source_point_at(const df_zoom_view_state* self, ld_sizef source, ld_sizef viewport,
                                             double fit, ld_pointf anchor)
{
	const double scale = df_zoom_view_state_effective_scale(self, fit);
	const double sw = (double)source.width;
	const double sh = (double)source.height;
	if (sw <= 0.0 || sh <= 0.0 || scale <= 0.0)
	{
		ld_pointf z = {0.0f, 0.0f};
		return z;
	}

	const double vcx = (double)viewport.width / 2.0;
	const double vcy = (double)viewport.height / 2.0;
	const df_pointd center = clamp_center(self->center, source, viewport, scale);
	ld_pointf r;
	r.x = (float)(center.x * sw + ((double)anchor.x - vcx) / scale);
	r.y = (float)(center.y * sh + ((double)anchor.y - vcy) / scale);
	return r;
}

void df_zoom_view_state_center_source_point_at(df_zoom_view_state* self, ld_pointf source_point, ld_sizef source,
                                               ld_sizef viewport, double fit, ld_pointf anchor)
{
	const double scale = df_zoom_view_state_effective_scale(self, fit);
	const double sw = (double)source.width;
	const double sh = (double)source.height;
	if (df_zoom_view_state_is_fit(self) || sw <= 0.0 || sh <= 0.0 || scale <= 0.0)
	{
		return;
	}

	const double vcx = (double)viewport.width / 2.0;
	const double vcy = (double)viewport.height / 2.0;
	self->center.x = df_clamp_f64(((double)source_point.x - ((double)anchor.x - vcx) / scale) / sw, 0.0, 1.0);
	self->center.y = df_clamp_f64(((double)source_point.y - ((double)anchor.y - vcy) / scale) / sh, 0.0, 1.0);
	self->last_explicit_center = self->center;
}

void df_zoom_view_state_toggle_fit(df_zoom_view_state* self)
{
	if (df_zoom_view_state_is_fit(self) && self->has_explicit)
	{
		self->mode = self->restore_mode;
		self->center = self->last_explicit_center;
		self->carried_fit = false;
	}
	else
	{
		df_zoom_view_state_fit(self);
	}
}

void df_zoom_view_state_pan_source(df_zoom_view_state* self, ld_pointf delta, ld_sizef source, ld_sizef viewport,
                                   double fit)
{
	const double scale = df_zoom_view_state_effective_scale(self, fit);
	const double sw = (double)source.width;
	const double sh = (double)source.height;
	if (sw <= 0.0 || sh <= 0.0 || scale <= 0.0)
	{
		return;
	}
	const df_pointd center = clamp_center(self->center, source, viewport, scale);
	df_pointd moved;
	moved.x = center.x + (double)delta.x / sw;
	moved.y = center.y + (double)delta.y / sh;
	self->center = clamp_center(moved, source, viewport, scale);
	if (self->mode == DF_ZOOM_SCALE_EXPLICIT)
	{
		self->last_explicit_center = self->center;
	}
}

void df_zoom_view_state_zoom_region(df_zoom_view_state* self, ld_rectf region, ld_sizef source, ld_sizef viewport,
                                    double fit)
{
	if (region.width <= 0.0f || region.height <= 0.0f || source.width <= 0.0f || source.height <= 0.0f)
	{
		return;
	}

	const ld_pointf r_tl = {region.x, region.y};
	const ld_pointf r_br = {region.x + region.width, region.y + region.height};
	const ld_pointf first = df_zoom_view_state_source_point_at(self, source, viewport, fit, r_tl);
	const ld_pointf last = df_zoom_view_state_source_point_at(self, source, viewport, fit, r_br);

	const double sw = (double)source.width;
	const double sh = (double)source.height;
	const double fx = (double)first.x;
	const double fy = (double)first.y;
	const double lx = (double)last.x;
	const double ly = (double)last.y;

	const double left = df_clamp_f64(fx < lx ? fx : lx, 0.0, sw);
	const double top = df_clamp_f64(fy < ly ? fy : ly, 0.0, sh);
	const double right = df_clamp_f64(fx > lx ? fx : lx, 0.0, sw);
	const double bottom = df_clamp_f64(fy > ly ? fy : ly, 0.0, sh);
	const double width = right - left;
	const double height = bottom - top;
	if (width <= 0.0 || height <= 0.0)
	{
		return;
	}

	const double sx = (double)viewport.width / width;
	const double sy = (double)viewport.height / height;
	const double min_scale = 0.05 < fit ? 0.05 : fit;
	const double max_scale = 16.0 > fit ? 16.0 : fit;
	const double scale = df_clamp_f64(sx < sy ? sx : sy, min_scale, max_scale);

	df_pointd c;
	c.x = (left + right) / (2.0 * sw);
	c.y = (top + bottom) / (2.0 * sh);
	df_zoom_view_state_set_explicit(self, scale, c);
}

void df_zoom_view_state_step(df_zoom_view_state* self, int32_t direction, double fit, ld_sizef source,
                             ld_sizef viewport, ld_pointf anchor)
{
	if (direction == 0)
	{
		return;
	}

	const double current = df_zoom_view_state_effective_scale(self, fit);
	const double tolerance = 0.000001;

	if (direction < 0 && current <= fit + tolerance)
	{
		df_zoom_view_state_fit(self);
		return;
	}

	double next = current;
	bool found = false;

	for (size_t i = 0; i <= DF_ZOOM_SCALE_LADDER_COUNT; ++i)
	{
		const double value = i < DF_ZOOM_SCALE_LADDER_COUNT ? df_zoom_scale_ladder[i] : fit;
		if (direction > 0)
		{
			if (value > current + tolerance && (!found || value < next))
			{
				next = value;
				found = true;
			}
		}
		else if (value < current - tolerance && (!found || value > next))
		{
			next = value;
			found = true;
		}
	}

	if (!found)
	{
		next = current;
	}

	if (direction < 0 && current > fit && next <= fit + tolerance)
	{
		df_zoom_view_state_fit(self);
		return;
	}

	df_zoom_view_state_set_anchored(self, next, current, source, viewport, anchor);
}

df_zoom_geometry df_zoom_view_state_geometry(const df_zoom_view_state* self, ld_sizef source, ld_sizef viewport,
                                             double fit)
{
	const double scale = df_zoom_view_state_effective_scale(self, fit);
	const df_pointd center = clamp_center(self->center, source, viewport, scale);
	const double ew = (double)source.width * scale;
	const double eh = (double)source.height * scale;
	const double vcx = (double)viewport.width / 2.0;
	const double vcy = (double)viewport.height / 2.0;

	df_zoom_geometry g;
	g.destination.x = vcx - center.x * ew;
	g.destination.y = vcy - center.y * eh;
	g.destination.width = ew;
	g.destination.height = eh;
	g.center = center;
	return g;
}

ld_rectf df_client_rect_to_source(ld_rectf client, ld_rectf image_bounds, ld_sizef source)
{
	if (image_bounds.width <= 0.0f || image_bounds.height <= 0.0f)
	{
		ld_rectf z = {0.0f, 0.0f, 0.0f, 0.0f};
		return z;
	}

	const double scale_x = (double)source.width / (double)image_bounds.width;
	const double scale_y = (double)source.height / (double)image_bounds.height;

	const double c_left = (double)client.x;
	const double c_top = (double)client.y;
	const double c_right = (double)client.x + (double)client.width;
	const double c_bottom = (double)client.y + (double)client.height;

	const double client_left = c_left < c_right ? c_left : c_right;
	const double client_top = c_top < c_bottom ? c_top : c_bottom;
	const double client_right = c_left > c_right ? c_left : c_right;
	const double client_bottom = c_top > c_bottom ? c_top : c_bottom;

	const double sw = (double)source.width;
	const double sh = (double)source.height;
	const double left = df_clamp_f64((client_left - (double)image_bounds.x) * scale_x, 0.0, sw);
	const double top = df_clamp_f64((client_top - (double)image_bounds.y) * scale_y, 0.0, sh);
	const double right = df_clamp_f64((client_right - (double)image_bounds.x) * scale_x, 0.0, sw);
	const double bottom = df_clamp_f64((client_bottom - (double)image_bounds.y) * scale_y, 0.0, sh);

	ld_rectf r;
	r.x = (float)left;
	r.y = (float)top;
	r.width = (float)(right - left);
	r.height = (float)(bottom - top);
	return r;
}

ld_rectf df_source_rect_to_client(ld_rectf source_rect, ld_rectf image_bounds, ld_sizef source)
{
	if (source.width <= 0.0f || source.height <= 0.0f)
	{
		ld_rectf z = {0.0f, 0.0f, 0.0f, 0.0f};
		return z;
	}

	const double scale_x = (double)image_bounds.width / (double)source.width;
	const double scale_y = (double)image_bounds.height / (double)source.height;

	ld_rectf r;
	r.x = (float)((double)image_bounds.x + (double)source_rect.x * scale_x);
	r.y = (float)((double)image_bounds.y + (double)source_rect.y * scale_y);
	r.width = (float)((double)source_rect.width * scale_x);
	r.height = (float)((double)source_rect.height * scale_y);
	return r;
}

ld_rectf df_offset_source_rect(ld_rectf source_rect, ld_pointf delta, ld_sizef source)
{
	const double max_x = (double)source.width - (double)source_rect.width;
	const double max_y = (double)source.height - (double)source_rect.height;
	ld_rectf r;
	r.x = (float)df_clamp_f64((double)source_rect.x + (double)delta.x, 0.0, max_x > 0.0 ? max_x : 0.0);
	r.y = (float)df_clamp_f64((double)source_rect.y + (double)delta.y, 0.0, max_y > 0.0 ? max_y : 0.0);
	r.width = source_rect.width;
	r.height = source_rect.height;
	return r;
}

ld_rectf df_fit_preserving_aspect(ld_rectf destination, ld_sizef source)
{
	if (source.width <= 0.0f || source.height <= 0.0f || destination.width <= 0.0f || destination.height <= 0.0f)
	{
		return destination;
	}

	const double dw = (double)destination.width;
	const double dh = (double)destination.height;
	const double sw = (double)source.width;
	const double sh = (double)source.height;
	const double sx = dw / sw;
	const double sy = dh / sh;
	const double scale = sx < sy ? sx : sy;
	const double width = sw * scale;
	const double height = sh * scale;

	if (dw - width < 1.0 && dh - height < 1.0)
	{
		return destination;
	}

	ld_rectf r;
	r.x = (float)((double)destination.x + (dw - width) / 2.0);
	r.y = (float)((double)destination.y + (dh - height) / 2.0);
	r.width = (float)width;
	r.height = (float)height;
	return r;
}

void df_comparison_zoom_state_init(df_comparison_zoom_state* self)
{
	df_zoom_view_state_init(&self->primary);
	df_zoom_view_state_init(&self->secondary);
	self->active = DF_ZOOM_PANE_PRIMARY;
}

void df_comparison_zoom_set_active(df_comparison_zoom_state* self, df_zoom_pane pane)
{
	if (pane == self->active)
	{
		return;
	}
	df_comparison_zoom_sync_inactive(self);
	self->active = pane;
}
