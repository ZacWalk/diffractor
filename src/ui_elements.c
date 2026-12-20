// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared UI drawing functions over ui_paint_event*, collage layout, zoom overlay, and
// picture faces overlay.

#include "ui_elements.h"

#include "app_command_ids.h"
#include "app_icons.h"
#include "libdesktop/text/utf.h"
#include "model.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Rate / label definitions -------------------------------------------------------------------------------- */

/* ---- Geometry helpers ---------------------------------------------------------------------------------------- */

static ld_rect dip_to_px(const ui_paint_event* p, ld_rectf r)
{
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	const ld_point org = {p->pixels.left, p->pixels.top};
	return (ld_rect){
		org.x + (int32_t)lroundf(r.x * s),
		org.y + (int32_t)lroundf(r.y * s),
		org.x + (int32_t)lroundf((r.x + r.width) * s),
		org.y + (int32_t)lroundf((r.y + r.height) * s),
	};
}

static int32_t dip_px(const ui_paint_event* p, float dip)
{
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	const int32_t v = (int32_t)lroundf(dip * s);
	return v < 1 ? 1 : v;
}

static ui_theme resolve_theme(const ui_theme* theme)
{
	ui_theme out;
	if (theme != NULL)
	{
		ui_theme_resolve(theme, &out);
	}
	else
	{
		ui_theme_defaults(true, &out);
	}
	return out;
}

static ld_rectf rectf_from_edges(float left, float top, float right, float bottom)
{
	return (ld_rectf){left, top, right > left ? right - left : 0.0f, bottom > top ? bottom - top : 0.0f};
}

static bool rectf_empty(ld_rectf r)
{
	return r.width <= 0.0f || r.height <= 0.0f;
}

static ld_rectf rectf_union(ld_rectf a, ld_rectf b)
{
	if (rectf_empty(a))
	{
		return b;
	}
	if (rectf_empty(b))
	{
		return a;
	}
	const float left = a.x < b.x ? a.x : b.x;
	const float top = a.y < b.y ? a.y : b.y;
	const float right = (a.x + a.width) > (b.x + b.width) ? (a.x + a.width) : (b.x + b.width);
	const float bottom = (a.y + a.height) > (b.y + b.height) ? (a.y + a.height) : (b.y + b.height);
	return (ld_rectf){left, top, right - left, bottom - top};
}

/* ---- Panel, icon, text and badge drawing --------------------------------------------------------------------- */

void df_draw_stack_panel(const ui_paint_event* p, const ui_theme* theme, ld_rectf bounds)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	const ld_rect px = dip_to_px(p, bounds);
	const int32_t radius = dip_px(p, (float)t.metrics.radius);
	draw_list_fill_rounded_rect(p->rec, px, radius, ui_color_draw(t.panel));
}

void df_draw_icon(const ui_paint_event* p, const ui_theme* theme, draw_font icon_font, uint32_t icon, ld_rectf bounds,
                  draw_color fg, draw_color bg)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	const ld_rect px = dip_to_px(p, bounds);

	if (bg.a > 0.0f)
	{
		draw_list_fill_rounded_rect(p->rec, px, dip_px(p, (float)t.metrics.radius), bg);
	}
	if (icon == 0 || icon_font == 0 || p->text == NULL || p->scratch == NULL)
	{
		return;
	}

	uint8_t utf8[8];
	const size_t n = txt_utf8_encode(icon, dd_slice_of(utf8, sizeof utf8));
	if (n == 0)
	{
		return;
	}

	const draw_text_layout* layout = NULL;
	if (draw_text_layout_build(p->text, p->scratch, icon_font, DRAW_TEXT_SINGLE_LINE, dd_string_make(utf8, n),
	                           INT32_MAX, 0, &layout) == DD_OK &&
	    layout != NULL)
	{
		draw_list_text(p->rec, layout, df_icon_origin(px, layout), fg, (draw_highlight_view){NULL, 0});
	}
}

ld_point df_icon_origin(ld_rect box, const draw_text_layout* layout)
{
	const float cx = (float)(box.left + box.right) * 0.5f;
	const float cy = (float)(box.top + box.bottom) * 0.5f;
	if (layout == NULL)
	{
		return (ld_point){box.left, box.top};
	}
	if (layout->glyphs.len == 0)
	{
		return (ld_point){(int32_t)lroundf(cx - (float)layout->extent.width * 0.5f),
		                  (int32_t)lroundf(cy - (float)layout->extent.height * 0.5f)};
	}
	const float half = layout->glyphs.p[0].advance * 0.5f;
	return (ld_point){(int32_t)lroundf(cx - half - layout->glyphs.p[0].x), (int32_t)lroundf(cy - half)};
}

void df_draw_rating(const ui_paint_event* p, const ui_theme* theme, draw_font icon_font, ld_rectf bounds,
                    int32_t rating, int32_t hover_rating, bool can_edit)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	const float cell_w = bounds.width / 5.0f;
	const float alpha = can_edit ? 1.0f : 0.35f;

	for (int32_t i = 1; i <= 5; ++i)
	{
		const ld_rectf cell = {
			bounds.x + (float)(i - 1) * cell_w,
			bounds.y,
			cell_w,
			bounds.height,
		};
		const bool filled = (hover_rating > 0 ? i <= hover_rating : i <= rating);
		const uint32_t glyph = filled ? DF_ICON_STAR_SOLID : DF_ICON_STAR;
		const draw_color base = ui_color_draw(filled ? t.rating : t.text_muted);
		const draw_color fg = draw_color_with_alpha(base, base.a * alpha);
		df_draw_icon(p, &t, icon_font, glyph, cell, fg, (draw_color){0.0f, 0.0f, 0.0f, 0.0f});
	}
}

int32_t df_rating_hit(ld_rectf bounds, ld_pointf at)
{
	if (rectf_empty(bounds) || !ld_rectf_contains(bounds, at))
	{
		return 0;
	}
	const float cell_w = bounds.width / 5.0f;
	if (cell_w <= 0.0f)
	{
		return 0;
	}
	int32_t star = (int32_t)((at.x - bounds.x) / cell_w) + 1;
	if (star < 1)
	{
		star = 1;
	}
	if (star > 5)
	{
		star = 5;
	}
	return star;
}

void df_paint_rate_label_badge(const ui_paint_event* p, const ui_theme* theme, draw_font icon_font, ld_rectf bounds,
                               dd_string label, int32_t rating, float alpha)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	const df_rate_label_def* def = df_find_rate_label_def(label);
	uint32_t icon = DF_ICON_FLAG;
	draw_color fg = ui_color_draw(t.text_muted);

	if (rating < 0)
	{
		icon = df_rate_label_defs[0].icon;
		fg = ui_color_draw(df_rate_label_defs[0].clr);
	}
	else if (def != NULL)
	{
		icon = def->icon;
		fg = ui_color_draw(def->clr);
	}

	fg = draw_color_with_alpha(fg, fg.a * alpha);
	df_draw_icon(p, &t, icon_font, icon, bounds, fg, (draw_color){0.0f, 0.0f, 0.0f, 0.0f});
}

void df_draw_badge(const ui_paint_event* p, const ui_theme* theme, draw_font text_font, draw_font icon_font,
                   ld_rectf bounds, dd_string text, uint32_t icon, ui_color bg_color, ui_color fg_color)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	const draw_color bg = ui_color_draw(bg_color != 0 ? bg_color : t.badge);
	const draw_color fg = ui_color_draw(fg_color != 0 ? fg_color : t.badge_text);
	const ld_rect px = dip_to_px(p, bounds);
	const int32_t radius = dip_px(p, (float)t.metrics.radius);
	const int32_t pad = dip_px(p, (float)t.metrics.pad_x * 0.5f);

	draw_list_fill_rounded_rect(p->rec, px, radius, bg);

	float left = bounds.x + (float)t.metrics.pad_x * 0.5f;
	if (icon != 0 && icon_font != 0)
	{
		const float side = bounds.height;
		const ld_rectf icon_rect = {left, bounds.y, side, side};
		df_draw_icon(p, &t, icon_font, icon, icon_rect, fg, (draw_color){0.0f, 0.0f, 0.0f, 0.0f});
		left += side + (float)t.metrics.gap * 0.5f;
	}

	if (text.len > 0 && text_font != 0 && p->text != NULL && p->scratch != NULL)
	{
		const ld_rect text_px = dip_to_px(p, rectf_from_edges(left, bounds.y, bounds.x + bounds.width,
		                                                      bounds.y + bounds.height));
		const int32_t w = text_px.right - text_px.left - pad;
		const int32_t h = text_px.bottom - text_px.top;
		if (w > 0 && h > 0)
		{
			const draw_text_layout* layout = NULL;
			if (draw_text_layout_build(p->text, p->scratch, text_font, DRAW_TEXT_SINGLE_LINE, text, w, h, &layout) ==
			        DD_OK &&
			    layout != NULL)
			{
				const int32_t y = text_px.top + (h - layout->extent.height) / 2;
				draw_list_text(p->rec, layout, (ld_point){text_px.left, y}, fg, (draw_highlight_view){NULL, 0});
			}
		}
	}
}

void df_draw_progress_bar(const ui_paint_event* p, const ui_theme* theme, ld_rectf bounds, double fraction, bool paused,
                          bool failed)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	const ld_rect px = dip_to_px(p, bounds);
	const int32_t radius = dip_px(p, (float)t.metrics.progress * 0.5f);

	draw_list_fill_rounded_rect(p->rec, px, radius, ui_color_draw(t.track));

	if (fraction < 0.0)
	{
		fraction = 0.0;
	}
	if (fraction > 1.0)
	{
		fraction = 1.0;
	}

	const int32_t fill_w = (int32_t)lround((double)(px.right - px.left) * fraction);
	if (fill_w > 0)
	{
		const ld_rect fill_px = {px.left, px.top, px.left + fill_w, px.bottom};
		const ui_color c = failed ? t.error : (paused ? t.warning : t.fill);
		draw_list_fill_rounded_rect(p->rec, fill_px, radius, ui_color_draw(c));
	}
}

void df_draw_scrubber(const ui_paint_event* p, const ui_theme* theme, ld_rectf bounds, double position, double duration,
                      double hover_fraction, bool tracking)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	const float mid_y = bounds.y + bounds.height * 0.5f;
	const float track_h = (float)t.metrics.slider_track;
	const ld_rectf track = {bounds.x, mid_y - track_h * 0.5f, bounds.width, track_h};
	const double frac = (duration > 0.0) ? (position / duration) : 0.0;

	df_draw_progress_bar(p, &t, track, frac, false, false);

	if (hover_fraction >= 0.0 && hover_fraction <= 1.0)
	{
		const float hx = bounds.x + bounds.width * (float)hover_fraction;
		const ld_rectf hover_line = {hx - 1.0f, bounds.y, 2.0f, bounds.height};
		draw_list_fill_rect(p->rec, dip_to_px(p, hover_line), draw_color_with_alpha(ui_color_draw(t.text), 0.45f));
	}

	const float clamped = frac < 0.0 ? 0.0f : (frac > 1.0 ? 1.0f : (float)frac);
	const float thumb_d = tracking ? (float)t.metrics.slider_thumb : (float)t.metrics.slider_thumb * 0.75f;
	const float tx = bounds.x + bounds.width * clamped;
	const ld_rectf thumb = {tx - thumb_d * 0.5f, mid_y - thumb_d * 0.5f, thumb_d, thumb_d};
	draw_list_fill_ellipse(p->rec, dip_to_px(p, thumb), ui_color_draw(tracking ? t.accent : t.thumb));
}

double df_scrubber_fraction_at(ld_rectf bounds, ld_pointf at)
{
	const float w = bounds.width;
	if (w <= 0.0f)
	{
		return 0.0;
	}
	const double frac = (double)(at.x - bounds.x) / (double)w;
	if (frac < 0.0)
	{
		return 0.0;
	}
	if (frac > 1.0)
	{
		return 1.0;
	}
	return frac;
}

void df_draw_text_runs(const ui_paint_event* p, draw_font font, draw_text_style style, dd_string text, ld_rectf bounds,
                       draw_color base_colour, draw_highlight_view highlights)
{
	if (p == NULL || p->rec == NULL || p->text == NULL || p->scratch == NULL || font == 0 || text.len == 0 ||
	    rectf_empty(bounds))
	{
		return;
	}
	const ld_rect px = dip_to_px(p, bounds);
	const draw_text_layout* layout = NULL;
	if (draw_text_layout_build(p->text, p->scratch, font, style, text, px.right - px.left, px.bottom - px.top,
	                           &layout) == DD_OK &&
	    layout != NULL)
	{
		draw_list_text(p->rec, layout, (ld_point){px.left, px.top}, base_colour, highlights);
	}
}

void df_draw_link_run(const ui_paint_event* p, const ui_theme* theme, draw_font font, dd_string text, ld_rectf bounds,
                      bool hovered)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	const draw_color c = ui_color_draw(t.link);
	df_draw_text_runs(p, font, DRAW_TEXT_SINGLE_LINE, text, bounds, c, (draw_highlight_view){NULL, 0});

	if (hovered)
	{
		const float s = p->scale > 0.0f ? p->scale : 1.0f;
		const ld_rect px = dip_to_px(p, bounds);
		const float y = (float)(px.bottom - 1);
		draw_list_line(p->rec, (ld_pointf){(float)px.left, y}, (ld_pointf){(float)px.right, y}, s, c);
	}
}

void df_draw_view_info(const ui_paint_event* p, const ui_theme* theme, draw_font heading_font, draw_font body_font,
                       draw_font icon_font, ld_rectf bounds, uint32_t icon, dd_string heading, dd_string detail)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ui_theme t = resolve_theme(theme);
	df_draw_stack_panel(p, &t, bounds);

	const float inset = 12.0f;
	const float gap = (float)t.metrics.unit;
	const float pad2 = (float)(t.metrics.unit * 2);
	const float inner = bounds.width - 2.0f * inset;
	if (inner <= 1.0f)
	{
		return;
	}

	const float icon_sz = (float)t.metrics.icon;
	const float badge_sz = (inner >= 4.0f * icon_sz) ? (icon_sz + 2.0f * gap) : 0.0f;
	const float indent = badge_sz > 0.0f ? (badge_sz + pad2) : 0.0f;

	if (badge_sz > 0.0f && icon != 0)
	{
		const ld_rectf badge = {bounds.x + inset, bounds.y + inset, badge_sz, badge_sz};
		const draw_color bg = draw_color_with_alpha(ui_color_draw(t.accent), 0.30f);
		df_draw_icon(p, &t, icon_font, icon, badge, ui_color_draw(t.text), bg);
	}

	const ld_rectf head_rect = rectf_from_edges(bounds.x + inset + indent, bounds.y + inset,
	                                            bounds.x + bounds.width - inset, bounds.y + inset + badge_sz + 24.0f);
	df_draw_text_runs(p, heading_font, DRAW_TEXT_MULTILINE, heading, head_rect, ui_color_draw(t.text),
	                  (draw_highlight_view){NULL, 0});

	if (detail.len > 0)
	{
		const float detail_top = bounds.y + inset + (badge_sz > 24.0f ? badge_sz : 24.0f) + gap;
		const ld_rectf detail_rect = rectf_from_edges(bounds.x + inset, detail_top, bounds.x + bounds.width - inset,
		                                              bounds.y + bounds.height - inset);
		df_draw_text_runs(p, body_font, DRAW_TEXT_MULTILINE, detail, detail_rect, ui_color_draw(t.text_muted),
		                  (draw_highlight_view){NULL, 0});
	}
}

void df_draw_shown_elsewhere(const ui_paint_event* p, ld_rectf bounds, float alpha)
{
	if (p == NULL || p->rec == NULL || rectf_empty(bounds))
	{
		return;
	}
	const ld_rect px = dip_to_px(p, bounds);
	const int32_t line = dip_px(p, 2.0f);
	const int32_t edge = dip_px(p, 1.0f);
	const draw_color white = {1.0f, 1.0f, 1.0f, alpha * 0.9f};
	const draw_color black = {0.0f, 0.0f, 0.0f, alpha * 0.5f};

	const ld_rect inner = {px.left + edge, px.top + edge, px.right - edge, px.bottom - edge};
	const ld_rect mid = {px.left - line, px.top - line, px.right + line, px.bottom + line};
	const ld_rect outer = {mid.left - edge, mid.top - edge, mid.right + edge, mid.bottom + edge};

	draw_list_fill_border(p->rec, inner, px, black, black);
	draw_list_fill_border(p->rec, px, mid, white, white);
	draw_list_fill_border(p->rec, mid, outer, black, black);
}

/* ---- Collage layout ------------------------------------------------------------------------------------------ */

enum
{
	DF_COLLAGE_MAX_CELLS = 24
};

static void layout_collage_split(ld_rect* results, const double* weights, size_t start, size_t end, ld_rect bounds)
{
	if (end - start == 1)
	{
		results[start] = bounds;
		return;
	}

	double total_weight = 0.0;
	for (size_t i = start; i < end; ++i)
	{
		total_weight += weights[i];
	}

	size_t split = start + 1;
	double best_balance = DBL_MAX;
	double prefix = 0.0;

	for (size_t candidate = start + 1; candidate < end; ++candidate)
	{
		prefix += weights[candidate - 1];
		const double balance = fabs(prefix / total_weight - 0.5);
		if (balance < best_balance)
		{
			best_balance = balance;
			split = candidate;
		}
	}

	double first_weight = 0.0;
	for (size_t i = start; i < split; ++i)
	{
		first_weight += weights[i];
	}
	const double first_fraction = first_weight / total_weight;
	const int32_t w = bounds.right - bounds.left;
	const int32_t h = bounds.bottom - bounds.top;

	if (w > 1 && (w >= h || h <= 1))
	{
		int32_t split_x = bounds.left + (int32_t)lround((double)w * first_fraction);
		if (split_x < bounds.left + 1)
		{
			split_x = bounds.left + 1;
		}
		if (split_x > bounds.right - 1)
		{
			split_x = bounds.right - 1;
		}
		layout_collage_split(results, weights, start, split,
		                     (ld_rect){bounds.left, bounds.top, split_x, bounds.bottom});
		layout_collage_split(results, weights, split, end, (ld_rect){split_x, bounds.top, bounds.right, bounds.bottom});
	}
	else if (h > 1)
	{
		int32_t split_y = bounds.top + (int32_t)lround((double)h * first_fraction);
		if (split_y < bounds.top + 1)
		{
			split_y = bounds.top + 1;
		}
		if (split_y > bounds.bottom - 1)
		{
			split_y = bounds.bottom - 1;
		}
		layout_collage_split(results, weights, start, split, (ld_rect){bounds.left, bounds.top, bounds.right, split_y});
		layout_collage_split(results, weights, split, end,
		                     (ld_rect){bounds.left, split_y, bounds.right, bounds.bottom});
	}
	else
	{
		for (size_t i = start; i < end; ++i)
		{
			results[i] = bounds;
		}
	}
}

size_t df_layout_collage(ld_rect draw_bounds, df_size_view dimensions, df_rect_slice out_rects)
{
	size_t cell_count = dimensions.len;
	if (cell_count > DF_COLLAGE_MAX_CELLS)
	{
		cell_count = DF_COLLAGE_MAX_CELLS;
	}
	if (cell_count > out_rects.len)
	{
		cell_count = out_rects.len;
	}
	if (cell_count == 0 || draw_bounds.right <= draw_bounds.left || draw_bounds.bottom <= draw_bounds.top)
	{
		return 0;
	}
	if (cell_count == 1)
	{
		out_rects.p[0] = draw_bounds;
		return 1;
	}

	const double phi = 1.6180339887498948482;
	const double canvas_aspect = (double)(draw_bounds.right - draw_bounds.left) /
	                             (double)(draw_bounds.bottom - draw_bounds.top);

	size_t feature = 0;
	double best_diff = DBL_MAX;
	for (size_t i = 0; i < cell_count; ++i)
	{
		const ld_size d = dimensions.p[i];
		const double ar = (d.width > 0 && d.height > 0) ? ((double)d.width / (double)d.height) : 1.0;
		const double diff = fabs(log(ar / canvas_aspect));
		if (diff < best_diff)
		{
			best_diff = diff;
			feature = i;
		}
	}

	double weights[DF_COLLAGE_MAX_CELLS];
	for (size_t i = 0; i < cell_count; ++i)
	{
		weights[i] = 1.0;
	}
	weights[feature] = phi * phi;
	if (cell_count >= 6)
	{
		weights[(feature + cell_count / 2) % cell_count] = phi;
	}

	layout_collage_split(out_rects.p, weights, 0, cell_count, draw_bounds);
	return cell_count;
}

/* ---- Zoom navigator ------------------------------------------------------------------------------------------ */

static ld_sizef scale_dims_fit(ld_size dims, float limit)
{
	if (dims.width <= 0 || dims.height <= 0 || limit <= 0.0f)
	{
		return (ld_sizef){limit, limit};
	}
	const float w = (float)dims.width;
	const float h = (float)dims.height;
	const float scale = (w > h) ? (limit / w) : (limit / h);
	return (ld_sizef){w * scale, h * scale};
}

static float min_f(float a, float b)
{
	return a < b ? a : b;
}

static float max_f(float a, float b)
{
	return a > b ? a : b;
}

draw_quad df_oriented_quad(ld_rect px, dd_orientation o)
{
	const ld_pointf tl = {(float)px.left, (float)px.top};
	const ld_pointf tr = {(float)px.right, (float)px.top};
	const ld_pointf br = {(float)px.right, (float)px.bottom};
	const ld_pointf bl = {(float)px.left, (float)px.bottom};
	switch (o)
	{
	case DD_ORIENTATION_TOP_RIGHT: return (draw_quad){tr, tl, bl, br};
	case DD_ORIENTATION_BOTTOM_RIGHT: return (draw_quad){br, bl, tl, tr};
	case DD_ORIENTATION_BOTTOM_LEFT: return (draw_quad){bl, br, tr, tl};
	case DD_ORIENTATION_LEFT_TOP: return (draw_quad){tl, bl, br, tr};
	case DD_ORIENTATION_RIGHT_TOP: return (draw_quad){tr, br, bl, tl};
	case DD_ORIENTATION_RIGHT_BOTTOM: return (draw_quad){br, tr, tl, bl};
	case DD_ORIENTATION_LEFT_BOTTOM: return (draw_quad){bl, tl, tr, br};
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT:
	default: return (draw_quad){tl, tr, br, bl};
	}
}

static void zoom_part_back(const ui_paint_event* p, const df_zoom_overlay_params* params, df_zoom_part part,
                           ld_rectf bounds)
{
	if (rectf_empty(bounds) || params->hover != (uint8_t)part)
	{
		return;
	}
	const float strength = params->pressed == (uint8_t)part ? 0.25f : 0.15f;
	draw_list_fill_rect(p->rec, dip_to_px(p, bounds), (draw_color){1.0f, 1.0f, 1.0f, params->alpha * strength});
}

void df_draw_zoom_overlay(const ui_paint_event* p, const ui_theme* theme, draw_font text_font, draw_font icon_font,
                          ld_rectf bounds, const df_zoom_overlay_params* params, df_zoom_overlay_layout* out_layout)
{
	df_zoom_overlay_layout l;
	memset(&l, 0, sizeof l);
	if (out_layout != NULL)
	{
		*out_layout = l;
	}
	if (p == NULL || p->rec == NULL || params == NULL || rectf_empty(bounds) || params->zoom_texture.generation == 0)
	{
		return;
	}

	const ui_theme t = resolve_theme(theme);
	const bool readout_only = params->readout_only;
	const bool projected = params->is_panorama_projected;

	char text_buf[96];
	if (projected)
	{
		snprintf(text_buf, sizeof text_buf, "%.0f\xC2\xB0", params->fov_degrees);
	}
	else if (!readout_only && params->is_provisional && params->preview_text.len > 0)
	{
		snprintf(text_buf, sizeof text_buf, "%d%% - %.*s", params->scale_percent, (int)params->preview_text.len,
		         (const char*)params->preview_text.p);
	}
	else
	{
		snprintf(text_buf, sizeof text_buf, "%d%%", params->scale_percent);
	}
	const dd_string text = dd_string_cstr(text_buf);

	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	ld_size text_px = {(int32_t)lroundf(48.0f * s), (int32_t)lroundf(16.0f * s)};
	if (p->text != NULL && text_font != 0)
	{
		ld_size measured = {0, 0};
		if (draw_text_measure(p->text, text_font, DRAW_TEXT_SINGLE_LINE, text, (int32_t)lroundf(400.0f * s), 0,
		                      &measured) == DD_OK &&
		    measured.height > 0)
		{
			text_px = measured;
		}
	}

	const float unit = (float)t.metrics.unit > 0.0f ? (float)t.metrics.unit : 4.0f;
	const float margin = unit * 2.0f;
	const float label_h = (float)text_px.height / s + unit * 2.0f;
	const float room_w = bounds.width - margin * 2.0f;
	const float room_h = bounds.height - margin * 2.0f - label_h;
	const float zoom_dim = min_f((float)(params->navigator_dip > 0 ? params->navigator_dip : DF_ZOOM_NAVIGATOR_DIP),
	                             min_f(room_w, room_h));
	if (zoom_dim < 32.0f)
	{
		/* No room for a thumbnail worth reading: no navigator, and so nothing held from the picture. */
		return;
	}

	ld_size shown_dims = params->zoom_tex_dims;
	if (dd_orientation_swaps_axes(params->zoom_tex_orientation))
	{
		shown_dims = (ld_size){shown_dims.height, shown_dims.width};
	}
	const ld_sizef zoom_dims = scale_dims_fit(shown_dims, zoom_dim);
	const float text_w = (float)text_px.width / s + unit * 2.0f;
	const float panel_w = readout_only ? max_f(zoom_dims.width, min_f(text_w, room_w)) : zoom_dim;
	const float right = bounds.x + bounds.width - margin;
	const float top = bounds.y + margin;

	l.panel = (ld_rectf){right - panel_w, top + label_h, panel_w, zoom_dims.height};
	l.navigator = (ld_rectf){l.panel.x + (panel_w - zoom_dims.width) * 0.5f, l.panel.y, zoom_dims.width,
	                         zoom_dims.height};
	const float label_w = readout_only ? min_f(text_w, panel_w) : panel_w;
	l.label = (ld_rectf){right - label_w, top, label_w, label_h};

	if (!readout_only)
	{
		const float count = params->has_projection_toggle ? 6.0f : 5.0f;
		const float btn_w = min_f(label_h, label_w / count);
		const float lx = l.label.x;
		const float lr = l.label.x + l.label.width;
		const float ly = l.label.y;
		const float lb = l.label.y + l.label.height;
		l.fit = rectf_from_edges(lx, ly, lx + btn_w, lb);
		l.out = rectf_from_edges(lx + btn_w, ly, lx + btn_w * 2.0f, lb);
		l.options = rectf_from_edges(lr - btn_w, ly, lr, lb);
		float right_of_in = l.options.x;
		if (params->has_projection_toggle)
		{
			l.projection = rectf_from_edges(l.options.x - btn_w, ly, l.options.x, lb);
			right_of_in = l.projection.x;
		}
		l.in = rectf_from_edges(right_of_in - btn_w, ly, right_of_in, lb);
		l.actual = rectf_from_edges(l.out.x + l.out.width, ly, l.in.x, lb);
	}
	if (out_layout != NULL)
	{
		*out_layout = l;
	}

	const float alpha = params->alpha;
	if (alpha <= 0.0f)
	{
		return;
	}

	ld_rectf shown = l.navigator;
	const ld_rectf f = params->shown_fraction;
	if (!rectf_empty(f))
	{
		shown = ld_rectf_intersect((ld_rectf){l.navigator.x + f.x * l.navigator.width,
		                                      l.navigator.y + f.y * l.navigator.height, f.width * l.navigator.width,
		                                      f.height * l.navigator.height},
		                           l.navigator);
	}

	draw_list_fill_rect(p->rec, dip_to_px(p, l.label), (draw_color){0.0f, 0.0f, 0.0f, alpha * 0.5f});
	const draw_color fg = {1.0f, 1.0f, 1.0f, alpha};
	const draw_color no_bg = {0.0f, 0.0f, 0.0f, 0.0f};
	if (readout_only)
	{
		df_draw_text_runs(p, text_font, DRAW_TEXT_SINGLE_LINE_CENTRE, text, l.label, fg,
		                  (draw_highlight_view){NULL, 0});
	}
	else
	{
		zoom_part_back(p, params, DF_ZOOM_PART_FIT, l.fit);
		zoom_part_back(p, params, DF_ZOOM_PART_OUT, l.out);
		zoom_part_back(p, params, DF_ZOOM_PART_ACTUAL, l.actual);
		zoom_part_back(p, params, DF_ZOOM_PART_IN, l.in);
		zoom_part_back(p, params, DF_ZOOM_PART_PROJECTION, l.projection);
		zoom_part_back(p, params, DF_ZOOM_PART_MORE, l.options);
		df_draw_icon(p, &t, icon_font, DF_ICON_FIT, l.fit, fg, no_bg);
		df_draw_icon(p, &t, icon_font, DF_ICON_ZOOM_OUT, l.out, fg, no_bg);
		df_draw_text_runs(p, text_font, DRAW_TEXT_SINGLE_LINE_CENTRE, text, l.actual, fg,
		                  (draw_highlight_view){NULL, 0});
		df_draw_icon(p, &t, icon_font, DF_ICON_ZOOM_IN, l.in, fg, no_bg);
		if (params->has_projection_toggle)
		{
			const draw_color proj_fg = projected ? fg : (draw_color){1.0f, 1.0f, 1.0f, alpha * 0.45f};
			df_draw_icon(p, &t, icon_font, DF_ICON_WORLD, l.projection, proj_fg, no_bg);
		}
		df_draw_icon(p, &t, icon_font, DF_ICON_MORE, l.options, fg, no_bg);
	}

	draw_list_fill_rect(p->rec, dip_to_px(p, l.panel), draw_color_with_alpha(ui_color_draw(t.panel), alpha));
	const draw_quad quad = df_oriented_quad(dip_to_px(p, l.navigator), params->zoom_tex_orientation);
	draw_list_image_quad(p->rec, params->zoom_texture, &quad, (ld_rect){0, 0, 0, 0}, alpha, DRAW_SAMPLER_BILINEAR);
	const draw_color excluded = {0.0f, 0.0f, 0.0f, alpha * 0.5f};
	draw_list_fill_border(p->rec, dip_to_px(p, shown), dip_to_px(p, l.navigator), excluded, excluded);
	if (params->hover == (uint8_t)DF_ZOOM_PART_THUMB)
	{
		const float strength = params->pressed == (uint8_t)DF_ZOOM_PART_THUMB ? 0.9f : 0.6f;
		draw_list_stroke_rect(p->rec, dip_to_px(p, shown), dip_px(p, 1.0f),
		                      (draw_color){1.0f, 1.0f, 1.0f, alpha * strength});
	}
}

static bool rectf_holds(ld_rectf r, ld_pointf at)
{
	return !rectf_empty(r) && at.x >= r.x && at.y >= r.y && at.x < r.x + r.width && at.y < r.y + r.height;
}

df_zoom_part df_zoom_overlay_hit(const df_zoom_overlay_layout* layout, ld_pointf at)
{
	if (layout == NULL)
	{
		return DF_ZOOM_PART_NONE;
	}
	if (rectf_holds(layout->navigator, at))
	{
		return DF_ZOOM_PART_THUMB;
	}
	const struct
	{
		ld_rectf r;
		df_zoom_part part;
	} parts[] = {
		{layout->fit, DF_ZOOM_PART_FIT},
		{layout->out, DF_ZOOM_PART_OUT},
		{layout->actual, DF_ZOOM_PART_ACTUAL},
		{layout->in, DF_ZOOM_PART_IN},
		{layout->projection, DF_ZOOM_PART_PROJECTION},
		{layout->options, DF_ZOOM_PART_MORE},
	};
	for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
	{
		if (rectf_holds(parts[i].r, at))
		{
			return parts[i].part;
		}
	}
	return DF_ZOOM_PART_NONE;
}

/* ---- Faces on a picture -------------------------------------------------------------------------------------- */

bool df_can_place_faces(bool is_one, bool has_item1, bool is_panorama_projected, const df_texture_state* tex1,
                        bool show_rotated)
{
	if (tex1 == NULL || !is_one || !has_item1 || is_panorama_projected)
	{
		return false;
	}
	if (tex1->preview_quarter_turns != 0)
	{
		return false;
	}
	return show_rotated || df_file_load_result_orientation(&tex1->loaded) == DD_ORIENTATION_TOP_LEFT;
}

void df_picture_faces_init(df_picture_faces* self)
{
	memset(self, 0, sizeof *self);
	df_array_init(&self->faces, sizeof(df_picture_face));
	self->hover_face = -1;
	self->hover_button = -1;
	self->buttons_face = -1;
}

void df_picture_faces_free(df_picture_faces* self)
{
	df_array_free(&self->faces);
	self->hover_face = -1;
	self->hover_button = -1;
	self->buttons_face = -1;
}

dd_status df_picture_faces_set_faces(df_picture_faces* self, df_picture_face_view faces)
{
	uint32_t hovered_id = 0;
	bool has_hovered = false;
	if (self->hover_face >= 0 && (size_t)self->hover_face < self->faces.count)
	{
		const df_picture_face* f = (const df_picture_face*)df_array_at(&self->faces, (size_t)self->hover_face);
		hovered_id = f->face;
		has_hovered = true;
	}

	uint32_t buttons_id = 0;
	bool has_buttons = false;
	if (self->buttons_face >= 0 && (size_t)self->buttons_face < self->faces.count)
	{
		const df_picture_face* f = (const df_picture_face*)df_array_at(&self->faces, (size_t)self->buttons_face);
		buttons_id = f->face;
		has_buttons = true;
	}

	df_array_clear(&self->faces);
	self->hover_face = -1;
	self->buttons_face = -1;

	if (faces.len > 0)
	{
		const dd_status st = df_array_append(&self->faces, dd_view_u8_make((const uint8_t*)faces.p,
		                                                                   faces.len * sizeof(df_picture_face)));
		if (st != DD_OK)
		{
			return st;
		}
		for (size_t i = 0; i < faces.len; ++i)
		{
			if (has_hovered && faces.p[i].face == hovered_id)
			{
				self->hover_face = (int32_t)i;
			}
			if (has_buttons && faces.p[i].face == buttons_id)
			{
				self->buttons_face = (int32_t)i;
			}
		}
	}
	return DD_OK;
}

ld_rectf df_picture_faces_bounds(const df_picture_faces* self, size_t face, ld_rectf image_bounds)
{
	if (face >= self->faces.count)
	{
		return (ld_rectf){0};
	}
	const df_picture_face* f = (const df_picture_face*)df_array_at(&self->faces, face);
	return (ld_rectf){
		image_bounds.x + (float)f->box.x * image_bounds.width,
		image_bounds.y + (float)f->box.y * image_bounds.height,
		(float)f->box.width * image_bounds.width,
		(float)f->box.height * image_bounds.height,
	};
}

ld_rectf df_picture_faces_strip(const df_picture_faces* self)
{
	if (self->buttons_face < 0)
	{
		return (ld_rectf){0};
	}
	ld_rectf strip = {0};
	for (size_t b = 0; b < DF_PICTURE_FACE_BUTTON_CAP; ++b)
	{
		if (!rectf_empty(self->buttons[b]))
		{
			strip = rectf_union(strip, self->buttons[b]);
		}
	}
	return strip;
}

bool df_picture_faces_hover(df_picture_faces* self, int32_t face, int32_t button)
{
	if (self->hover_face == face && self->hover_button == button)
	{
		return false;
	}
	self->hover_face = face;
	self->hover_button = button;
	return true;
}

int32_t df_picture_faces_hit(const df_picture_faces* self, ld_rectf image_bounds, ld_rectf limit, ld_pointf at,
                             int32_t* out_button)
{
	if (out_button != NULL)
	{
		*out_button = -1;
	}
	const ld_rectf strip = df_picture_faces_strip(self);
	if (self->buttons_face >= 0 && ld_rectf_contains(strip, at))
	{
		for (size_t b = 0; b < DF_PICTURE_FACE_BUTTON_CAP; ++b)
		{
			if (ld_rectf_contains(self->buttons[b], at))
			{
				if (out_button != NULL)
				{
					*out_button = (int32_t)b;
				}
				break;
			}
		}
		return self->buttons_face;
	}

	for (size_t i = 0; i < self->faces.count; ++i)
	{
		const ld_rectf fb = ld_rectf_intersect(df_picture_faces_bounds(self, i, image_bounds), limit);
		if (ld_rectf_contains(fb, at))
		{
			return (int32_t)i;
		}
	}

	if (self->buttons_face >= 0 && !rectf_empty(strip))
	{
		const ld_rectf bridge = df_picture_faces_bounds(self, (size_t)self->buttons_face, image_bounds);
		const ld_rectf span = ld_rectf_intersect(rectf_union(strip, bridge), limit);
		if (ld_rectf_contains(span, at))
		{
			return self->buttons_face;
		}
	}
	return -1;
}

void df_picture_faces_render(df_picture_faces* self, const ui_paint_event* p, const ui_theme* theme,
                             draw_font text_font, draw_font icon_font, ld_rectf image_bounds, ld_rectf limit,
                             bool can_change_book)
{
	self->buttons_face = -1;
	memset(self->buttons, 0, sizeof self->buttons);
	if (p == NULL || p->rec == NULL || self->hover_face < 0 || (size_t)self->hover_face >= self->faces.count)
	{
		return;
	}

	const ui_theme t = resolve_theme(theme);
	const size_t face = (size_t)self->hover_face;
	const ld_rectf box = df_picture_faces_bounds(self, face, image_bounds);
	const ld_rectf box_clipped = ld_rectf_intersect(box, limit);
	if (rectf_empty(box_clipped))
	{
		return;
	}

	const ld_rect box_px = dip_to_px(p, box);
	const int32_t ring = dip_px(p, 2.0f);
	const ld_rect box_outer = {box_px.left - ring, box_px.top - ring, box_px.right + ring, box_px.bottom + ring};
	const draw_color border = ui_color_draw(t.selection);
	draw_list_fill_border(p->rec, box_px, box_outer, border, border);

	const df_picture_face* f = (const df_picture_face*)df_array_at(&self->faces, face);
	const float pad = (float)t.metrics.unit;
	const float side = (float)t.metrics.control;
	const float lim_w = limit.width;
	const float lim_h = limit.height;
	const float height = lim_h < side ? lim_h : side;
	const float icon_width = lim_w < side ? lim_w : side;

	float name_w = 0.0f;
	if (f->shown.len > 0 && p->text != NULL && text_font != 0)
	{
		ld_size measured = {0, 0};
		const float s = p->scale > 0.0f ? p->scale : 1.0f;
		if (draw_text_measure(p->text, text_font, DRAW_TEXT_SINGLE_LINE, f->shown, (int32_t)(lim_w * s), 0,
		                      &measured) == DD_OK)
		{
			name_w = pad + (float)measured.width / s;
		}
	}
	const float show_w = (icon_width + name_w) < lim_w ? (icon_width + name_w) : lim_w;

	df_face_button_action actions[3];
	size_t action_count = 0;
	if (can_change_book)
	{
		if (f->offered)
		{
			actions[0] = DF_FACE_BTN_CONFIRM;
			actions[1] = DF_FACE_BTN_REJECT;
			actions[2] = DF_FACE_BTN_NAME;
			action_count = 3;
		}
		else
		{
			actions[0] = DF_FACE_BTN_NAME;
			action_count = 1;
		}
	}

	const float actions_w = action_count > 0 ? ((float)action_count * icon_width + (float)(action_count - 1) * pad)
	                                         : 0.0f;
	const bool stacked = action_count > 0 && (show_w + pad + actions_w > lim_w);
	const float width = stacked ? (show_w > actions_w ? show_w : actions_w)
	                            : (show_w + (actions_w > 0.0f ? pad + actions_w : 0.0f));
	const float row_h = stacked ? (height < (lim_h * 0.5f) ? height : (lim_h * 0.5f)) : height;
	const float total_h = stacked ? row_h * 2.0f : row_h;

	const float box_cx = box.x + box.width * 0.5f;
	float left = box_cx - width * 0.5f;
	if (left > limit.x + limit.width - width)
	{
		left = limit.x + limit.width - width;
	}
	if (left < limit.x)
	{
		left = limit.x;
	}

	const float box_bottom = box.y + box.height;
	const float lim_bottom = limit.y + limit.height;
	float top = (box_bottom + total_h <= lim_bottom) ? box_bottom : (box_bottom - total_h);
	if (top > lim_bottom - total_h)
	{
		top = lim_bottom - total_h;
	}
	if (top < limit.y)
	{
		top = limit.y;
	}

	self->buttons[0] = (ld_rectf){left, top, stacked ? width : show_w, row_h};
	self->button_actions[0] = DF_FACE_BTN_SHOW;

	float x = stacked ? (left + (width - actions_w) * 0.5f) : (left + show_w + pad);
	const float y = stacked ? (top + row_h) : top;
	for (size_t i = 0; i < action_count && i + 1 < DF_PICTURE_FACE_BUTTON_CAP; ++i)
	{
		self->buttons[i + 1] = (ld_rectf){x, y, icon_width, row_h};
		self->button_actions[i + 1] = actions[i];
		x += icon_width + pad;
	}
	self->buttons_face = self->hover_face;

	const int32_t pad_px = dip_px(p, pad);
	const draw_color ink = {1.0f, 1.0f, 1.0f, 1.0f};
	const draw_color bg_dark = {0.0f, 0.0f, 0.0f, 0.82f};
	const draw_color bg_hot = draw_color_with_alpha(ui_color_draw(t.selection), 0.85f);
	const draw_color no_bg = {0.0f, 0.0f, 0.0f, 0.0f};

	for (size_t b = 0; b < DF_PICTURE_FACE_BUTTON_CAP; ++b)
	{
		const ld_rectf btn = self->buttons[b];
		if (rectf_empty(btn))
		{
			continue;
		}
		draw_list_fill_rounded_rect(p->rec, dip_to_px(p, btn), pad_px,
		                            ((int32_t)b == self->hover_button) ? bg_hot : bg_dark);
		ld_rectf icon_r = btn;
		if (icon_r.width > icon_width)
		{
			icon_r.width = icon_width;
		}

		uint32_t glyph = DF_ICON_RENAME;
		switch (self->button_actions[b])
		{
		case DF_FACE_BTN_SHOW: glyph = DF_ICON_ALBUM_ARTIST; break;
		case DF_FACE_BTN_CONFIRM: glyph = DF_ICON_CHECK; break;
		case DF_FACE_BTN_REJECT: glyph = DF_ICON_REMOVE2; break;
		case DF_FACE_BTN_NAME: glyph = DF_ICON_RENAME; break;
		}

		df_draw_icon(p, &t, icon_font, glyph, icon_r, ink, no_bg);
		if (self->button_actions[b] == DF_FACE_BTN_SHOW && f->shown.len > 0)
		{
			const ld_rectf text_r = rectf_from_edges(icon_r.x + icon_r.width, btn.y, btn.x + btn.width - pad,
			                                         btn.y + btn.height);
			if (!rectf_empty(text_r))
			{
				df_draw_text_runs(p, text_font, DRAW_TEXT_SINGLE_LINE, f->shown, text_r, ink,
				                  (draw_highlight_view){NULL, 0});
			}
		}
	}
}

/* ---- Alpha animation helpers --------------------------------------------------------------------------------- */

static bool g_animations_enabled = true;
static float g_animation_step = 0.33302274f; /* 1 - exp(-24.3 / 60.0) */

bool df_render_animations_enabled(void)
{
	return g_animations_enabled;
}

void df_render_enable_animations(bool enabled)
{
	g_animations_enabled = enabled;
}

void df_step_animations(double seconds)
{
	if (seconds <= 0.0)
	{
		g_animation_step = 0.0f;
		return;
	}
	const double factor = 1.0 - exp(-DF_ALPHA_FADE_RATE * seconds);
	g_animation_step = (float)df_clamp_f64(factor, 0.0, 1.0);
}

float df_animation_step(void)
{
	return g_animation_step;
}

void df_animate_alpha_reset(df_animate_alpha* self, float val, float target)
{
	if (self == NULL)
	{
		return;
	}
	self->target = target;
	self->val = g_animations_enabled ? val : target;
}

float df_animate_alpha_val(const df_animate_alpha* self)
{
	return self != NULL ? self->val : 0.0f;
}

float df_animate_alpha_target(const df_animate_alpha* self)
{
	return self != NULL ? self->target : 0.0f;
}

bool df_animate_alpha_step(df_animate_alpha* self)
{
	if (self == NULL)
	{
		return false;
	}
	if (!g_animations_enabled)
	{
		if (self->val == self->target)
		{
			return false;
		}
		self->val = self->target;
		return true;
	}
	const float dd = self->target - self->val;
	if (dd == 0.0f)
	{
		return false;
	}
	if (fabsf(dd) <= 0.001f)
	{
		self->val = self->target;
		return true;
	}
	self->val += dd * g_animation_step;
	return true;
}

void df_animate_alpha_set_target(df_animate_alpha* self, float target)
{
	if (self == NULL)
	{
		return;
	}
	self->target = target;
	if (!g_animations_enabled)
	{
		self->val = target;
	}
}

ld_size df_surface_preview_outline_for_tests(const struct df_image* img, ld_size canvas_size, df_rectd area,
                                             ld_point hover, ld_rect* out_outline, uint32_t* out_color)
{
	ld_size fit = {0, 0};
	if (img != NULL && img->pixels.width > 0 && img->pixels.height > 0 && canvas_size.width > 0 &&
	    canvas_size.height > 0)
	{
		const bool swaps = dd_orientation_swaps_axes(img->orientation);
		const double uw = (double)(swaps ? img->pixels.height : img->pixels.width);
		const double uh = (double)(swaps ? img->pixels.width : img->pixels.height);
		const double sx = (double)canvas_size.width / uw;
		const double sy = (double)canvas_size.height / uh;
		const double s = sx < sy ? sx : sy;
		fit.width = (int32_t)llround(uw * s);
		fit.height = (int32_t)llround(uh * s);
	}

	if (out_outline != NULL)
	{
		if (area.width <= 0.0 || area.height <= 0.0 || fit.width <= 0 || fit.height <= 0)
		{
			*out_outline = (ld_rect){0, 0, 0, 0};
		}
		else
		{
			const double x0 = df_clamp_f64(area.x, 0.0, 1.0);
			const double y0 = df_clamp_f64(area.y, 0.0, 1.0);
			const double x1 = df_clamp_f64(area.x + area.width, 0.0, 1.0);
			const double y1 = df_clamp_f64(area.y + area.height, 0.0, 1.0);
			out_outline->left = hover.x + (int32_t)llround(x0 * (double)fit.width);
			out_outline->top = hover.y + (int32_t)llround(y0 * (double)fit.height);
			out_outline->right = hover.x + (int32_t)llround(x1 * (double)fit.width);
			out_outline->bottom = hover.y + (int32_t)llround(y1 * (double)fit.height);
		}
	}

	if (out_color != NULL)
	{
		*out_color = UINT32_C(0xffcc6620);
	}
	return fit;
}
