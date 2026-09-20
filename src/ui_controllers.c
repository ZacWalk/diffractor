// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Canvas pointer gesture helpers (drags, rubber bands, selection move, handle move,
// hover dwell, and edge scrolling) called from a canvas view's UI_EV_POINTER / UI_EV_KEY /
// UI_EV_STEP handlers.

#include "ui_controllers.h"

#include <math.h>

void df_drag_gesture_init(df_drag_gesture* g, uint16_t button, float threshold)
{
	if (g == NULL)
	{
		return;
	}
	memset(g, 0, sizeof *g);
	g->button = button;
	g->threshold = threshold;
}

df_gesture_phase df_drag_gesture_pointer(df_drag_gesture* g, const ui_input* in)
{
	if (g == NULL || in == NULL)
	{
		return DF_GESTURE_NONE;
	}

	if (in->kind == UI_IN_POINTER_DOWN)
	{
		if (in->button != g->button)
		{
			return DF_GESTURE_NONE;
		}
		g->pressed = true;
		g->start = in->at;
		g->last = in->at;
		if (g->threshold <= 0.0f)
		{
			g->active = true;
			return DF_GESTURE_BEGAN;
		}
		return DF_GESTURE_NONE;
	}

	if (in->kind == UI_IN_POINTER_MOVE)
	{
		if (!g->pressed)
		{
			return DF_GESTURE_NONE;
		}
		g->last = in->at;
		if (!g->active)
		{
			float dx = in->at.x - g->start.x;
			float dy = in->at.y - g->start.y;
			if (dx * dx + dy * dy >= g->threshold * g->threshold)
			{
				g->active = true;
				return DF_GESTURE_BEGAN;
			}
			return DF_GESTURE_NONE;
		}
		return DF_GESTURE_MOVED;
	}

	if (in->kind == UI_IN_POINTER_UP)
	{
		if (in->button != g->button || !g->pressed)
		{
			return DF_GESTURE_NONE;
		}
		g->last = in->at;
		bool was_active = g->active;
		g->pressed = false;
		g->active = false;
		return was_active ? DF_GESTURE_ENDED : DF_GESTURE_NONE;
	}

	if (in->kind == UI_IN_CAPTURE_LOST)
	{
		if (g->active)
		{
			g->pressed = false;
			g->active = false;
			return DF_GESTURE_CANCELLED;
		}
		g->pressed = false;
		return DF_GESTURE_NONE;
	}

	return DF_GESTURE_NONE;
}

df_gesture_phase df_drag_gesture_key(df_drag_gesture* g, const ui_input* in)
{
	if (g == NULL || in == NULL)
	{
		return DF_GESTURE_NONE;
	}

	if (in->kind == UI_IN_KEY_DOWN && in->key == UI_KEY_ESCAPE && (g->active || g->pressed))
	{
		bool was_active = g->active;
		g->pressed = false;
		g->active = false;
		return was_active ? DF_GESTURE_CANCELLED : DF_GESTURE_NONE;
	}
	return DF_GESTURE_NONE;
}

void df_drag_gesture_cancel(df_drag_gesture* g)
{
	if (g == NULL)
	{
		return;
	}
	g->pressed = false;
	g->active = false;
}

ld_pointf df_drag_gesture_delta(const df_drag_gesture* g)
{
	if (g == NULL)
	{
		return (ld_pointf){0.0f, 0.0f};
	}
	return (ld_pointf){g->last.x - g->start.x, g->last.y - g->start.y};
}

/* ---- Canvas rubber-band selection ---------------------------------------------------------------------------- */

void df_rubber_band_init(df_rubber_band* rb, float min_extent)
{
	if (rb == NULL)
	{
		return;
	}
	memset(rb, 0, sizeof *rb);
	rb->min_extent = min_extent > 0.0f ? min_extent : 8.0f;
	df_drag_gesture_init(&rb->drag, UI_POINTER_LEFT, rb->min_extent);
}

static ld_rectf normalize_rectf(ld_pointf a, ld_pointf b)
{
	float x0 = a.x < b.x ? a.x : b.x;
	float y0 = a.y < b.y ? a.y : b.y;
	float x1 = a.x > b.x ? a.x : b.x;
	float y1 = a.y > b.y ? a.y : b.y;
	return (ld_rectf){x0, y0, x1 - x0, y1 - y0};
}

df_gesture_phase df_rubber_band_pointer(df_rubber_band* rb, const ui_input* in, ld_rectf* out_rect, bool* out_valid)
{
	if (out_valid != NULL)
	{
		*out_valid = false;
	}
	if (rb == NULL)
	{
		return DF_GESTURE_NONE;
	}

	df_gesture_phase phase = df_drag_gesture_pointer(&rb->drag, in);
	if (phase == DF_GESTURE_BEGAN || phase == DF_GESTURE_MOVED || phase == DF_GESTURE_ENDED)
	{
		ld_rectf r = normalize_rectf(rb->drag.start, rb->drag.last);
		if (out_rect != NULL)
		{
			*out_rect = r;
		}
		if (out_valid != NULL && phase == DF_GESTURE_ENDED)
		{
			*out_valid = r.width >= rb->min_extent && r.height >= rb->min_extent;
		}
	}
	return phase;
}

df_gesture_phase df_rubber_band_key(df_rubber_band* rb, const ui_input* in)
{
	if (rb == NULL)
	{
		return DF_GESTURE_NONE;
	}
	return df_drag_gesture_key(&rb->drag, in);
}

/* ---- Selection move and handle move controllers -------------------------------------------------------------- */

void df_selection_move_init(df_selection_move_controller* c)
{
	if (c == NULL)
	{
		return;
	}
	memset(c, 0, sizeof *c);
	df_drag_gesture_init(&c->drag, UI_POINTER_LEFT, 0.0f);
}

ui_cursor df_selection_move_cursor(const df_selection_move_controller* c)
{
	if (c != NULL && c->tracking)
	{
		return UI_CURSOR_GRABBING;
	}
	return UI_CURSOR_GRAB;
}

df_gesture_phase df_selection_move_pointer(df_selection_move_controller* c, const ui_input* in, df_rect_d* out_rect)
{
	if (c == NULL || in == NULL)
	{
		return DF_GESTURE_NONE;
	}

	df_gesture_phase phase = df_drag_gesture_pointer(&c->drag, in);
	if (phase == DF_GESTURE_BEGAN)
	{
		c->tracking = true;
	}
	else if (phase == DF_GESTURE_MOVED || phase == DF_GESTURE_ENDED)
	{
		if (phase == DF_GESTURE_ENDED)
		{
			c->tracking = false;
		}
		if (out_rect != NULL)
		{
			double dx = (double)c->drag.last.x - (double)c->drag.start.x;
			double dy = (double)c->drag.last.y - (double)c->drag.start.y;
			out_rect->left = c->device_start.left + dx;
			out_rect->top = c->device_start.top + dy;
			out_rect->right = c->device_start.right + dx;
			out_rect->bottom = c->device_start.bottom + dy;
		}
	}
	else if (phase == DF_GESTURE_CANCELLED)
	{
		c->tracking = false;
	}
	return phase;
}

df_gesture_phase df_selection_move_key(df_selection_move_controller* c, const ui_input* in)
{
	if (c == NULL)
	{
		return DF_GESTURE_NONE;
	}
	df_gesture_phase phase = df_drag_gesture_key(&c->drag, in);
	if (phase == DF_GESTURE_CANCELLED)
	{
		c->tracking = false;
	}
	return phase;
}

void df_handle_move_init(df_handle_move_controller* c, bool left, bool top, bool right, bool bottom)
{
	if (c == NULL)
	{
		return;
	}
	memset(c, 0, sizeof *c);
	df_drag_gesture_init(&c->drag, UI_POINTER_LEFT, 0.0f);
	c->left = left;
	c->top = top;
	c->right = right;
	c->bottom = bottom;
}

ui_cursor df_handle_move_cursor(void)
{
	return UI_CURSOR_MOVE;
}

df_gesture_phase df_handle_move_pointer(df_handle_move_controller* c, const ui_input* in, df_rect_d* out_rect,
                                        int32_t* out_active_point)
{
	if (c == NULL || in == NULL)
	{
		return DF_GESTURE_NONE;
	}

	df_gesture_phase phase = df_drag_gesture_pointer(&c->drag, in);
	if (phase == DF_GESTURE_BEGAN)
	{
		c->tracking = true;
	}
	else if (phase == DF_GESTURE_MOVED || phase == DF_GESTURE_ENDED)
	{
		if (phase == DF_GESTURE_ENDED)
		{
			c->tracking = false;
		}
		if (out_rect != NULL)
		{
			double dx = (double)c->drag.last.x - (double)c->drag.start.x;
			double dy = (double)c->drag.last.y - (double)c->drag.start.y;
			double l = floor(c->device_start.left + 0.5);
			double t = floor(c->device_start.top + 0.5);
			double r = floor(c->device_start.right + 0.5);
			double b = floor(c->device_start.bottom + 0.5);

			if (c->left)
			{
				double nl = l + dx;
				l = nl < (r - 1.0) ? nl : (r - 1.0);
			}
			if (c->top)
			{
				double nt = t + dy;
				t = nt < (b - 1.0) ? nt : (b - 1.0);
			}
			if (c->right)
			{
				double nr = r + dx;
				r = nr > (l + 1.0) ? nr : (l + 1.0);
			}
			if (c->bottom)
			{
				double nb = b + dy;
				b = nb > (t + 1.0) ? nb : (t + 1.0);
			}

			out_rect->left = l;
			out_rect->top = t;
			out_rect->right = r;
			out_rect->bottom = b;
		}
		if (out_active_point != NULL)
		{
			int32_t pt = 0;
			if (c->top && c->right)
			{
				pt = 1;
			}
			if (c->bottom && c->right)
			{
				pt = 2;
			}
			if (c->bottom && c->left)
			{
				pt = 3;
			}
			*out_active_point = pt;
		}
	}
	else if (phase == DF_GESTURE_CANCELLED)
	{
		c->tracking = false;
	}
	return phase;
}

df_gesture_phase df_handle_move_key(df_handle_move_controller* c, const ui_input* in)
{
	if (c == NULL)
	{
		return DF_GESTURE_NONE;
	}
	df_gesture_phase phase = df_drag_gesture_key(&c->drag, in);
	if (phase == DF_GESTURE_CANCELLED)
	{
		c->tracking = false;
	}
	return phase;
}

/* ---- Hover dwell and edge scrolling -------------------------------------------------------------------------- */

void df_hover_dwell_init(df_hover_dwell* d, double delay_seconds, float tolerance)
{
	if (d == NULL)
	{
		return;
	}
	memset(d, 0, sizeof *d);
	d->delay_seconds = delay_seconds > 0.0 ? delay_seconds : 0.4;
	d->tolerance = tolerance > 0.0f ? tolerance : 4.0f;
}

void df_hover_dwell_pointer(df_hover_dwell* d, const ui_input* in, double now)
{
	if (d == NULL || in == NULL)
	{
		return;
	}

	if (in->kind == UI_IN_POINTER_LEAVE)
	{
		d->inside = false;
		d->fired = false;
		return;
	}

	if (in->kind == UI_IN_POINTER_MOVE)
	{
		if (!d->inside)
		{
			d->inside = true;
			d->fired = false;
			d->anchor = in->at;
			d->entered_at = now;
			return;
		}
		float dx = in->at.x - d->anchor.x;
		float dy = in->at.y - d->anchor.y;
		if (dx * dx + dy * dy > d->tolerance * d->tolerance)
		{
			d->anchor = in->at;
			d->entered_at = now;
			d->fired = false;
		}
	}
}

bool df_hover_dwell_ready(df_hover_dwell* d, double now)
{
	if (d == NULL || !d->inside || d->fired)
	{
		return false;
	}
	if (now - d->entered_at >= d->delay_seconds)
	{
		d->fired = true;
		return true;
	}
	return false;
}

void df_hover_dwell_reset(df_hover_dwell* d)
{
	if (d == NULL)
	{
		return;
	}
	d->inside = false;
	d->fired = false;
}

static float edge_axis_delta(float pos, float min_edge, float max_edge, float margin, float max_speed, double dt)
{
	if (margin <= 0.0f || max_speed <= 0.0f)
	{
		return 0.0f;
	}
	if (pos < min_edge + margin)
	{
		float t = (min_edge + margin - pos) / margin;
		if (t > 1.0f)
		{
			t = 1.0f;
		}
		return -max_speed * t * (float)dt;
	}
	if (pos > max_edge - margin)
	{
		float t = (pos - (max_edge - margin)) / margin;
		if (t > 1.0f)
		{
			t = 1.0f;
		}
		return max_speed * t * (float)dt;
	}
	return 0.0f;
}

ld_pointf df_edge_scroll_step(ld_rectf viewport, ld_pointf pointer, float margin, float max_speed, double dt)
{
	if (dt <= 0.0 || viewport.width <= 0.0f || viewport.height <= 0.0f)
	{
		return (ld_pointf){0.0f, 0.0f};
	}

	float dx = edge_axis_delta(pointer.x, viewport.x, viewport.x + viewport.width, margin, max_speed, dt);
	float dy = edge_axis_delta(pointer.y, viewport.y, viewport.y + viewport.height, margin, max_speed, dt);
	return (ld_pointf){dx, dy};
}
