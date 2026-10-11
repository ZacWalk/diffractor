// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Edit view. Implements a photo's pixel adjustments - drawn with a live histogram and compared with the
// original by a before-and-after handle or side by side - and a video's or a sound file's lossless trim, sound
// removal and turn, previewed on the player before a save copies - or repairs - the file.

#include "view_edit.h"

#include "app.h"
#include "app_commands.h"
#include "app_util.h"
#include "app_version.h"
#include "media_edit.h"
#include "model_display.h"
#include "model_index.h"
#include "ui_controls.h"
#include "ui_dialog.h"
#include "ui_elements.h"

#include "libdesktop/draw/list.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/theme.h"
#include "libdesktop/ui/window.h"

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- Constants ----------------------------------------------------------------------------------------------- */

enum
{
	DF_EDIT_LOG_SLIDER_RANGE = 100,
	DF_EDIT_AV_MAX_UNDO = 64,
	DF_EDIT_HISTOGRAM_PLOT_H = 56,
	DF_EDIT_HISTOGRAM_TRACK_H = 16,
	DF_EDIT_HISTOGRAM_PAD = 4,
	DF_EDIT_SCRUBBER_HEIGHT = 56,
	DF_EDIT_TRACK_PAD = 16,
	DF_EDIT_MAX_AUTO_PREVIEW = 192,
	DF_EDIT_SAVE_POST_TOKEN = 0x44464553,
	DF_EDIT_ANIM_TIMER_ID = 1,
	DF_EDIT_ANIM_TIMER_MS = 16
};

static const double DF_EDIT_PI = 3.14159265358979323846;
static const double DF_EDIT_MIN_DOC_CONFIDENCE = 0.55;
static const double DF_EDIT_CLEAR_DOC_CONFIDENCE = 0.80;
static const double DF_EDIT_TONE_HANDLE_POINTS[3] = {0.2, 0.5, 0.8};
static const double DF_EDIT_TONE_HANDLE_REACH = 0.1;

/* ---- Control IDs --------------------------------------------------------------------------------------------- */

enum
{
	ID_EDIT_MAIN_SWITCH = 1,
	ID_EDIT_CANVAS,
	ID_EDIT_MEDIA_CANVAS,
	ID_EDIT_PLAY_BTN,
	ID_EDIT_SCRUBBER_CANVAS,
	ID_EDIT_PANEL_SCROLL,
	ID_EDIT_INFO,
	ID_EDIT_GEO_GROUP,
	ID_EDIT_STRAIGHTEN_SLIDER,
	ID_EDIT_STRAIGHTEN_EDIT,
	ID_EDIT_PERSP_H_SLIDER,
	ID_EDIT_PERSP_H_EDIT,
	ID_EDIT_PERSP_V_SLIDER,
	ID_EDIT_PERSP_V_EDIT,
	ID_EDIT_ROTATE_CCW,
	ID_EDIT_ROTATE_CW,
	ID_EDIT_AUTO_STRAIGHTEN,
	ID_EDIT_AUTO_DOCUMENT,
	ID_EDIT_ROTATE_RESET,
	ID_EDIT_COLOR_DIVIDER,
	ID_EDIT_COLOR_GROUP,
	ID_EDIT_HISTOGRAM,
	ID_EDIT_VIBRANCE_SLIDER,
	ID_EDIT_VIBRANCE_EDIT,
	ID_EDIT_DARKS_SLIDER,
	ID_EDIT_DARKS_EDIT,
	ID_EDIT_MIDTONES_SLIDER,
	ID_EDIT_MIDTONES_EDIT,
	ID_EDIT_LIGHTS_SLIDER,
	ID_EDIT_LIGHTS_EDIT,
	ID_EDIT_CONTRAST_SLIDER,
	ID_EDIT_CONTRAST_EDIT,
	ID_EDIT_BRIGHTNESS_SLIDER,
	ID_EDIT_BRIGHTNESS_EDIT,
	ID_EDIT_SATURATION_SLIDER,
	ID_EDIT_SATURATION_EDIT,
	ID_EDIT_TEMPERATURE_SLIDER,
	ID_EDIT_TEMPERATURE_EDIT,
	ID_EDIT_TINT_SLIDER,
	ID_EDIT_TINT_EDIT,
	ID_EDIT_AUTO_COLOR,
	ID_EDIT_COLOR_RESET,
	ID_EDIT_TRIM_GROUP,
	ID_EDIT_TRIM_RESET,
	ID_EDIT_REMOVE_SOUND,
	ID_EDIT_TURN_GROUP,
	ID_EDIT_TURN_LEFT,
	ID_EDIT_TURN_RIGHT,
	ID_EDIT_TURN_RESET,
	ID_EDIT_NOTE,
	ID_EDIT_SAVE_DIVIDER,
	ID_EDIT_BACKUP_CHECK,
	ID_EDIT_INDEX_FIRST_CHECK,
	ID_EDIT_REPAIR_CHECK,
	ID_EDIT_QUALITY_GROUP,
	ID_EDIT_JPEG_QUALITY,
	ID_EDIT_JPEG_QUALITY_NUMBER,
	ID_EDIT_WEBP_QUALITY,
	ID_EDIT_WEBP_QUALITY_NUMBER,
	ID_EDIT_WEBP_LOSSLESS,
	ID_EDIT_JXL_QUALITY,
	ID_EDIT_JXL_QUALITY_NUMBER,
	ID_EDIT_JXL_LOSSLESS,
	ID_EDIT_AVIF_QUALITY,
	ID_EDIT_AVIF_QUALITY_NUMBER,
	ID_EDIT_AVIF_LOSSLESS,
	ID_EDIT_INFO_ICON
};

/* ---- 2D Affine & Geometry Helpers ---------------------------------------------------------------------------- */

typedef struct df_affined
{
	double m11;
	double m12;
	double m21;
	double m22;
	double dx;
	double dy;
} df_affined;

static df_affined affined_identity(void)
{
	df_affined t = {1.0, 0.0, 0.0, 1.0, 0.0, 0.0};
	return t;
}

static df_affined affined_mul(df_affined a, df_affined b)
{
	df_affined r;
	r.m11 = a.m11 * b.m11 + a.m12 * b.m21;
	r.m12 = a.m11 * b.m12 + a.m12 * b.m22;
	r.m21 = a.m21 * b.m11 + a.m22 * b.m21;
	r.m22 = a.m21 * b.m12 + a.m22 * b.m22;
	r.dx = a.dx * b.m11 + a.dy * b.m21 + b.dx;
	r.dy = a.dx * b.m12 + a.dy * b.m22 + b.dy;
	return r;
}

static df_affined affined_translate(df_affined a, double tx, double ty)
{
	df_affined t = {1.0, 0.0, 0.0, 1.0, tx, ty};
	return affined_mul(a, t);
}

static df_affined affined_scale(df_affined a, double s)
{
	df_affined t = {s, 0.0, 0.0, s, 0.0, 0.0};
	return affined_mul(a, t);
}

static df_affined affined_rotate(df_affined a, double degrees)
{
	const double rad = degrees * DF_EDIT_PI / 180.0;
	const double c = cos(rad);
	const double s = sin(rad);
	df_affined t = {c, s, -s, c, 0.0, 0.0};
	return affined_mul(a, t);
}

static df_affined affined_invert(df_affined a)
{
	const double det = a.m11 * a.m22 - a.m12 * a.m21;
	if (fabs(det) < 1e-12)
	{
		return affined_identity();
	}
	const double inv = 1.0 / det;
	df_affined r;
	r.m11 = a.m22 * inv;
	r.m12 = -a.m12 * inv;
	r.m21 = -a.m21 * inv;
	r.m22 = a.m11 * inv;
	r.dx = (a.m21 * a.dy - a.m22 * a.dx) * inv;
	r.dy = (a.m12 * a.dx - a.m11 * a.dy) * inv;
	return r;
}

static df_pointd affined_point(df_affined a, df_pointd p)
{
	df_pointd r;
	r.x = p.x * a.m11 + p.y * a.m21 + a.dx;
	r.y = p.x * a.m12 + p.y * a.m22 + a.dy;
	return r;
}

static df_quadd affined_quad(df_affined a, df_quadd q)
{
	df_quadd r;
	for (int i = 0; i < 4; ++i)
	{
		r.points[i] = affined_point(a, q.points[i]);
	}
	return r;
}

static df_quadd quadd_from_rectd(df_rectd r)
{
	df_quadd q;
	q.points[0].x = r.x;
	q.points[0].y = r.y;
	q.points[1].x = r.x + r.width;
	q.points[1].y = r.y;
	q.points[2].x = r.x + r.width;
	q.points[2].y = r.y + r.height;
	q.points[3].x = r.x;
	q.points[3].y = r.y + r.height;
	return q;
}

static df_pointd rectd_center(df_rectd r)
{
	df_pointd p;
	p.x = r.x + r.width * 0.5;
	p.y = r.y + r.height * 0.5;
	return p;
}

static bool rectd_contains(df_rectd r, df_pointd p)
{
	return p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height;
}

static bool recti_contains(ld_rect r, int32_t x, int32_t y)
{
	return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static ld_rect recti_intersect(ld_rect a, ld_rect b)
{
	const int32_t x1 = df_max_i32(a.left, b.left);
	const int32_t y1 = df_max_i32(a.top, b.top);
	const int32_t x2 = df_max_i32(x1, df_min_i32(a.right, b.right));
	const int32_t y2 = df_max_i32(y1, df_min_i32(a.bottom, b.bottom));
	ld_rect out = {x1, y1, x2, y2};
	return out;
}

static int32_t round_f64_i32(double v)
{
	return (int32_t)llround(v);
}

static bool equiv_f64(double a, double b)
{
	return fabs(a - b) < 1e-6;
}

static draw_quad quadd_to_draw_quad(df_quadd q, float scale)
{
	draw_quad dq;
	dq.a.x = (float)q.points[0].x * scale;
	dq.a.y = (float)q.points[0].y * scale;
	dq.b.x = (float)q.points[1].x * scale;
	dq.b.y = (float)q.points[1].y * scale;
	dq.c.x = (float)q.points[2].x * scale;
	dq.c.y = (float)q.points[2].y * scale;
	dq.d.x = (float)q.points[3].x * scale;
	dq.d.y = (float)q.points[3].y * scale;
	return dq;
}

static draw_simple_transform orientation_to_simple_inv(dd_orientation o)
{
	switch (o)
	{
	case DD_ORIENTATION_TOP_RIGHT: return DRAW_SIMPLE_FLIP_H;
	case DD_ORIENTATION_BOTTOM_RIGHT: return DRAW_SIMPLE_ROT_180;
	case DD_ORIENTATION_BOTTOM_LEFT: return DRAW_SIMPLE_FLIP_V;
	case DD_ORIENTATION_LEFT_TOP: return DRAW_SIMPLE_TRANSPOSE;
	case DD_ORIENTATION_RIGHT_TOP: return DRAW_SIMPLE_ROT_270;
	case DD_ORIENTATION_RIGHT_BOTTOM: return DRAW_SIMPLE_TRANSVERSE;
	case DD_ORIENTATION_LEFT_BOTTOM: return DRAW_SIMPLE_ROT_90;
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT: return DRAW_SIMPLE_NONE;
	}
	return DRAW_SIMPLE_NONE;
}

static double pointd_dist(df_pointd a, df_pointd b)
{
	return hypot(b.x - a.x, b.y - a.y);
}

/* ---- Adjustment Formatting ----------------------------------------------------------------------------------- */

dd_string df_format_edit_adjustment(double value, dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		dd_string empty = {NULL, 0};
		return empty;
	}
	char tmp[32];
	const int n = snprintf(tmp, sizeof tmp, "%.2f", value);
	if (n <= 0)
	{
		out.p[0] = 0;
		dd_string empty = {out.p, 0};
		return empty;
	}
	const char* start = tmp;
	if (strcmp(tmp, "-0.00") == 0)
	{
		start = tmp + 1;
	}
	return df_text_copy(out, df_cs(start));
}

/* ---- Document Detection & Correction ------------------------------------------------------------------------- */

/* The BT.709 luma of a packed pixel, 0 to 1 - the luma the colour grade's tone curve reads. */
static double packed_luma_bgra(const uint8_t* p)
{
	return (0.2126 * (double)p[2] + 0.7152 * (double)p[1] + 0.0722 * (double)p[0]) / 255.0;
}

typedef struct df_doc_candidate
{
	df_pointd corners[4];
	double confidence;
} df_doc_candidate;

static double convex_quad_area(const df_pointd corners[4])
{
	double area = 0.0;
	for (int32_t i = 0; i < 4; ++i)
	{
		const df_pointd a = corners[i];
		const df_pointd b = corners[(i + 1) % 4];
		const df_pointd c = corners[(i + 2) % 4];
		if ((b.x - a.x) * (c.y - b.y) - (b.y - a.y) * (c.x - b.x) <= 0.0)
		{
			return 0.0;
		}
		area += a.x * b.y - a.y * b.x;
	}
	return fabs(area) * 0.5;
}

static df_doc_candidate detect_document_by_region(dd_image_view view, const float* luminance, int32_t width,
                                                  int32_t height, dd_arena* scratch)
{
	df_doc_candidate candidate;
	memset(&candidate, 0, sizeof candidate);

	const size_t pixel_count = (size_t)width * (size_t)height;
	uint32_t histogram[256];
	memset(histogram, 0, sizeof histogram);

	for (size_t i = 0; i < pixel_count; ++i)
	{
		const int32_t bin = df_clamp_i32(round_f64_i32((double)luminance[i] * 255.0), 0, 255);
		++histogram[bin];
	}

	double p50 = 1.0;
	double p90 = 1.0;
	{
		const size_t t50 = (size_t)((double)pixel_count * 0.50);
		const size_t t90 = (size_t)((double)pixel_count * 0.90);
		size_t count = 0;
		bool got50 = false;
		for (int32_t i = 0; i < 256; ++i)
		{
			count += histogram[i];
			if (!got50 && count >= t50)
			{
				p50 = (double)i / 255.0;
				got50 = true;
			}
			if (count >= t90)
			{
				p90 = (double)i / 255.0;
				break;
			}
		}
	}

	const double threshold = df_clamp_f64((p50 + p90) * 0.5, 0.55, 0.88);
	uint8_t* mask = (uint8_t*)dd_arena_alloc(scratch, pixel_count, 1);
	uint8_t* expanded = (uint8_t*)dd_arena_alloc(scratch, pixel_count, 1);
	int32_t* labels = (int32_t*)dd_arena_alloc(scratch, pixel_count * sizeof(int32_t), _Alignof(int32_t));
	int32_t* queue = (int32_t*)dd_arena_alloc(scratch, pixel_count * sizeof(int32_t), _Alignof(int32_t));
	int32_t* best_component = (int32_t*)dd_arena_alloc(scratch, pixel_count * sizeof(int32_t), _Alignof(int32_t));
	uint8_t* outside = (uint8_t*)dd_arena_alloc(scratch, pixel_count, 1);
	if (mask == NULL || expanded == NULL || labels == NULL || queue == NULL || best_component == NULL ||
	    outside == NULL)
	{
		return candidate;
	}

	for (int32_t y = 0; y < height; ++y)
	{
		const uint8_t* row = view.pixels + (size_t)y * (size_t)view.stride;
		for (int32_t x = 0; x < width; ++x)
		{
			const uint8_t* px = row + (size_t)x * 4;
			const uint8_t maximum = (uint8_t)df_max_i32(px[0], df_max_i32(px[1], px[2]));
			const uint8_t minimum = (uint8_t)df_min_i32(px[0], df_min_i32(px[1], px[2]));
			const double chroma = (double)(maximum - minimum) / 255.0;
			const size_t idx = (size_t)y * (size_t)width + (size_t)x;
			mask[idx] = ((double)luminance[idx] >= threshold && chroma <= 0.28) ? 1 : 0;
		}
	}

	memset(expanded, 0, pixel_count);
	for (int32_t y = 0; y < height; ++y)
	{
		for (int32_t x = 0; x < width; ++x)
		{
			const size_t idx = (size_t)y * (size_t)width + (size_t)x;
			for (int32_t yy = df_max_i32(0, y - 2); yy <= df_min_i32(height - 1, y + 2) && !expanded[idx]; ++yy)
			{
				for (int32_t xx = df_max_i32(0, x - 2); xx <= df_min_i32(width - 1, x + 2); ++xx)
				{
					if (mask[(size_t)yy * (size_t)width + (size_t)xx] != 0)
					{
						expanded[idx] = 1;
						break;
					}
				}
			}
		}
	}

	for (int32_t y = 2; y < height - 2; ++y)
	{
		for (int32_t x = 2; x < width - 2; ++x)
		{
			bool solid = true;
			for (int32_t yy = y - 2; yy <= y + 2 && solid; ++yy)
			{
				for (int32_t xx = x - 2; xx <= x + 2; ++xx)
				{
					if (expanded[(size_t)yy * (size_t)width + (size_t)xx] == 0)
					{
						solid = false;
						break;
					}
				}
			}
			mask[(size_t)y * (size_t)width + (size_t)x] = solid ? 1 : 0;
		}
	}

	for (size_t i = 0; i < pixel_count; ++i)
	{
		labels[i] = -1;
	}

	size_t best_count = 0;
	for (int32_t start = 0; start < (int32_t)pixel_count; ++start)
	{
		if (mask[start] == 0 || labels[start] != -1)
		{
			continue;
		}
		size_t q_len = 0;
		queue[q_len++] = start;
		labels[start] = start;
		for (size_t pos = 0; pos < q_len; ++pos)
		{
			const int32_t idx = queue[pos];
			const int32_t x = idx % width;
			const int32_t y = idx / width;
			const int32_t neighbors[4] = {idx - 1, idx + 1, idx - width, idx + width};
			for (int32_t n = 0; n < 4; ++n)
			{
				const int32_t nb = neighbors[n];
				if (nb < 0 || nb >= (int32_t)pixel_count)
				{
					continue;
				}
				if (abs(nb % width - x) + abs(nb / width - y) != 1)
				{
					continue;
				}
				if (mask[nb] != 0 && labels[nb] == -1)
				{
					labels[nb] = start;
					queue[q_len++] = nb;
				}
			}
		}
		if (q_len > best_count)
		{
			memcpy(best_component, queue, q_len * sizeof(int32_t));
			best_count = q_len;
		}
	}

	if (best_count == 0)
	{
		return candidate;
	}

	memset(outside, 0, pixel_count);
	size_t out_q_len = 0;
	for (int32_t x = 0; x < width; ++x)
	{
		const int32_t top_i = x;
		const int32_t bot_i = (height - 1) * width + x;
		if (mask[top_i] == 0 && outside[top_i] == 0)
		{
			outside[top_i] = 1;
			queue[out_q_len++] = top_i;
		}
		if (mask[bot_i] == 0 && outside[bot_i] == 0)
		{
			outside[bot_i] = 1;
			queue[out_q_len++] = bot_i;
		}
	}
	for (int32_t y = 0; y < height; ++y)
	{
		const int32_t left_i = y * width;
		const int32_t right_i = y * width + width - 1;
		if (mask[left_i] == 0 && outside[left_i] == 0)
		{
			outside[left_i] = 1;
			queue[out_q_len++] = left_i;
		}
		if (mask[right_i] == 0 && outside[right_i] == 0)
		{
			outside[right_i] = 1;
			queue[out_q_len++] = right_i;
		}
	}
	for (size_t pos = 0; pos < out_q_len; ++pos)
	{
		const int32_t idx = queue[pos];
		const int32_t x = idx % width;
		const int32_t y = idx / width;
		const int32_t neighbors[4] = {idx - 1, idx + 1, idx - width, idx + width};
		for (int32_t n = 0; n < 4; ++n)
		{
			const int32_t nb = neighbors[n];
			if (nb < 0 || nb >= (int32_t)pixel_count)
			{
				continue;
			}
			if (abs(nb % width - x) + abs(nb / width - y) != 1)
			{
				continue;
			}
			if (mask[nb] == 0 && outside[nb] == 0)
			{
				outside[nb] = 1;
				queue[out_q_len++] = nb;
			}
		}
	}

	const int32_t best_label = labels[best_component[0]];
	for (int32_t idx = 0; idx < (int32_t)pixel_count; ++idx)
	{
		if (outside[idx] == 0 && labels[idx] != best_label)
		{
			labels[idx] = best_label;
			best_component[best_count++] = idx;
		}
	}

	const double area_fraction = (double)best_count / (double)pixel_count;
	if (area_fraction < 0.18 || area_fraction > 0.92)
	{
		return candidate;
	}

	df_pointd top_left = {(double)width, (double)height};
	df_pointd top_right = {0.0, (double)height};
	df_pointd bottom_right = {0.0, 0.0};
	df_pointd bottom_left = {(double)width, 0.0};
	double min_sum = (double)(width + height);
	double max_sum = 0.0;
	double max_diff = (double)(-height);
	double min_diff = (double)width;

	for (size_t i = 0; i < best_count; ++i)
	{
		const int32_t idx = best_component[i];
		const double x = (double)(idx % width) + 0.5;
		const double y = (double)(idx / width) + 0.5;
		if (x + y < min_sum)
		{
			min_sum = x + y;
			top_left.x = x;
			top_left.y = y;
		}
		if (x + y > max_sum)
		{
			max_sum = x + y;
			bottom_right.x = x;
			bottom_right.y = y;
		}
		if (x - y > max_diff)
		{
			max_diff = x - y;
			top_right.x = x;
			top_right.y = y;
		}
		if (x - y < min_diff)
		{
			min_diff = x - y;
			bottom_left.x = x;
			bottom_left.y = y;
		}
	}

	const df_pointd corners[4] = {top_left, top_right, bottom_right, bottom_left};
	const double polygon_area = convex_quad_area(corners);
	if (polygon_area / (double)pixel_count < 0.16)
	{
		return candidate;
	}

	double edge_support = 0.0;
	for (int32_t edge = 0; edge < 4; ++edge)
	{
		const df_pointd a = corners[edge];
		const df_pointd b = corners[(edge + 1) % 4];
		int32_t supported = 0;
		const int32_t samples = 64;
		for (int32_t s = 0; s < samples; ++s)
		{
			const double pos = ((double)s + 0.5) / (double)samples;
			const int32_t x = df_clamp_i32(round_f64_i32(a.x + (b.x - a.x) * pos), 2, width - 3);
			const int32_t y = df_clamp_i32(round_f64_i32(a.y + (b.y - a.y) * pos), 2, height - 3);
			bool found = false;
			for (int32_t yy = y - 2; yy <= y + 2 && !found; ++yy)
			{
				for (int32_t xx = x - 2; xx <= x + 2; ++xx)
				{
					if (labels[(size_t)yy * (size_t)width + (size_t)xx] == best_label)
					{
						found = true;
						break;
					}
				}
			}
			if (found)
			{
				++supported;
			}
		}
		edge_support += (double)supported / (double)samples;
	}
	edge_support /= 4.0;
	if (edge_support < 0.82)
	{
		return candidate;
	}

	memcpy(candidate.corners, corners, sizeof corners);
	candidate.confidence = df_clamp_f64(edge_support * 0.55 + area_fraction * 0.45, 0.0, 1.0);
	return candidate;
}

typedef struct df_hough_line
{
	double theta;
	double rho;
	double votes;
} df_hough_line;

static size_t collect_hough_lines(const float* accumulator, int32_t theta_steps, int32_t rho_bins, int32_t diagonal,
                                  bool vertical, df_hough_line out[10])
{
	double family_max = 0.0;
	for (int32_t step = 0; step < theta_steps; ++step)
	{
		const bool in_fam = vertical ? (step <= 35 || step >= 145) : (step >= 55 && step <= 125);
		if (!in_fam)
		{
			continue;
		}
		for (int32_t bin = 0; bin < rho_bins; ++bin)
		{
			const double v = (double)accumulator[(size_t)step * (size_t)rho_bins + (size_t)bin];
			if (v > family_max)
			{
				family_max = v;
			}
		}
	}
	if (family_max <= 0.0)
	{
		return 0;
	}

	df_hough_line peaks[64];
	size_t peak_count = 0;
	const double min_votes = family_max * 0.20;

	for (int32_t step = 0; step < theta_steps; ++step)
	{
		const bool in_fam = vertical ? (step <= 35 || step >= 145) : (step >= 55 && step <= 125);
		if (!in_fam)
		{
			continue;
		}
		for (int32_t bin = 3; bin < rho_bins - 3; ++bin)
		{
			const double votes = (double)accumulator[(size_t)step * (size_t)rho_bins + (size_t)bin];
			if (votes < min_votes)
			{
				continue;
			}
			bool is_peak = true;
			for (int32_t dt = -2; dt <= 2 && is_peak; ++dt)
			{
				const int32_t nb = ((step + dt) % theta_steps + theta_steps) % theta_steps;
				for (int32_t dr = -3; dr <= 3; ++dr)
				{
					if (dt == 0 && dr == 0)
					{
						continue;
					}
					if ((double)accumulator[(size_t)nb * (size_t)rho_bins + (size_t)(bin + dr)] > votes)
					{
						is_peak = false;
						break;
					}
				}
			}
			if (!is_peak)
			{
				continue;
			}

			double theta = (double)step * DF_EDIT_PI / (double)theta_steps;
			double rho = (double)(bin - diagonal);
			if (vertical && step > 90)
			{
				theta -= DF_EDIT_PI;
				rho = -rho;
			}

			if (peak_count < 64)
			{
				peaks[peak_count].theta = theta;
				peaks[peak_count].rho = rho;
				peaks[peak_count].votes = votes;
				++peak_count;
			}
			else
			{
				size_t min_idx = 0;
				for (size_t k = 1; k < 64; ++k)
				{
					if (peaks[k].votes < peaks[min_idx].votes)
					{
						min_idx = k;
					}
				}
				if (votes > peaks[min_idx].votes)
				{
					peaks[min_idx].theta = theta;
					peaks[min_idx].rho = rho;
					peaks[min_idx].votes = votes;
				}
			}
		}
	}

	for (size_t i = 0; i < peak_count; ++i)
	{
		for (size_t j = i + 1; j < peak_count; ++j)
		{
			if (peaks[j].votes > peaks[i].votes)
			{
				const df_hough_line tmp = peaks[i];
				peaks[i] = peaks[j];
				peaks[j] = tmp;
			}
		}
	}

	size_t selected = 0;
	for (size_t i = 0; i < peak_count && selected < 10; ++i)
	{
		bool dup = false;
		for (size_t j = 0; j < selected; ++j)
		{
			if (fabs(peaks[i].theta - out[j].theta) < 6.0 * DF_EDIT_PI / 180.0 &&
			    fabs(peaks[i].rho - out[j].rho) < 12.0)
			{
				dup = true;
				break;
			}
		}
		if (!dup)
		{
			out[selected++] = peaks[i];
		}
	}
	return selected;
}

static df_doc_candidate detect_document_by_edges(const float* luminance, int32_t width, int32_t height,
                                                 dd_arena* scratch)
{
	df_doc_candidate candidate;
	memset(&candidate, 0, sizeof candidate);

	if (width < 64 || height < 64)
	{
		return candidate;
	}

	const size_t pixel_count = (size_t)width * (size_t)height;
	float* magnitude = (float*)dd_arena_alloc(scratch, pixel_count * sizeof(float), _Alignof(float));
	float* orientation = (float*)dd_arena_alloc(scratch, pixel_count * sizeof(float), _Alignof(float));
	if (magnitude == NULL || orientation == NULL)
	{
		return candidate;
	}
	memset(magnitude, 0, pixel_count * sizeof(float));
	memset(orientation, 0, pixel_count * sizeof(float));

	float max_mag = 0.0f;
	for (int32_t y = 1; y < height - 1; ++y)
	{
		for (int32_t x = 1; x < width - 1; ++x)
		{
			const float tl = luminance[(size_t)(y - 1) * (size_t)width + (size_t)(x - 1)];
			const float tc = luminance[(size_t)(y - 1) * (size_t)width + (size_t)x];
			const float tr = luminance[(size_t)(y - 1) * (size_t)width + (size_t)(x + 1)];
			const float ml = luminance[(size_t)y * (size_t)width + (size_t)(x - 1)];
			const float mr = luminance[(size_t)y * (size_t)width + (size_t)(x + 1)];
			const float bl = luminance[(size_t)(y + 1) * (size_t)width + (size_t)(x - 1)];
			const float bc = luminance[(size_t)(y + 1) * (size_t)width + (size_t)x];
			const float br = luminance[(size_t)(y + 1) * (size_t)width + (size_t)(x + 1)];

			const float gx = -tl - 2.0f * ml - bl + tr + 2.0f * mr + br;
			const float gy = -tl - 2.0f * tc - tr + bl + 2.0f * bc + br;
			const size_t idx = (size_t)y * (size_t)width + (size_t)x;
			const float mag = hypotf(gx, gy);
			magnitude[idx] = mag;
			orientation[idx] = atan2f(gy, gx);
			if (mag > max_mag)
			{
				max_mag = mag;
			}
		}
	}
	if (max_mag < 0.02f)
	{
		return candidate;
	}

	uint32_t mag_hist[256];
	memset(mag_hist, 0, sizeof mag_hist);
	for (size_t i = 0; i < pixel_count; ++i)
	{
		const int32_t bin = df_clamp_i32(round_f64_i32((double)magnitude[i] / (double)max_mag * 255.0), 0, 255);
		++mag_hist[bin];
	}
	const size_t strong_target = (size_t)((double)pixel_count * 0.06);
	size_t strong_count = 0;
	int32_t strong_bin = 0;
	for (int32_t bin = 255; bin >= 0; --bin)
	{
		strong_count += mag_hist[bin];
		if (strong_count >= strong_target)
		{
			strong_bin = bin;
			break;
		}
	}
	const float edge_threshold = fmaxf(max_mag * 0.06f, max_mag * (float)strong_bin / 255.0f);

	enum
	{
		THETA_STEPS = 180,
		THETA_WINDOW = 4
	};
	const int32_t diagonal = (int32_t)ceil(hypot((double)width, (double)height));
	const int32_t rho_bins = diagonal * 2 + 1;
	double cos_table[THETA_STEPS];
	double sin_table[THETA_STEPS];
	for (int32_t step = 0; step < THETA_STEPS; ++step)
	{
		const double theta = (double)step * DF_EDIT_PI / (double)THETA_STEPS;
		cos_table[step] = cos(theta);
		sin_table[step] = sin(theta);
	}

	const size_t acc_len = (size_t)THETA_STEPS * (size_t)rho_bins;
	float* accumulator = (float*)dd_arena_alloc(scratch, acc_len * sizeof(float), _Alignof(float));
	if (accumulator == NULL)
	{
		return candidate;
	}
	memset(accumulator, 0, acc_len * sizeof(float));

	int32_t edge_count = 0;
	for (int32_t y = 1; y < height - 1; ++y)
	{
		for (int32_t x = 1; x < width - 1; ++x)
		{
			const size_t idx = (size_t)y * (size_t)width + (size_t)x;
			const float weight = magnitude[idx];
			if (weight < edge_threshold)
			{
				continue;
			}
			++edge_count;
			const int32_t center = (int32_t)llround((double)orientation[idx] * (double)THETA_STEPS / DF_EDIT_PI);
			for (int32_t off = -THETA_WINDOW; off <= THETA_WINDOW; ++off)
			{
				const int32_t step = ((center + off) % THETA_STEPS + THETA_STEPS) % THETA_STEPS;
				const double rho = (double)x * cos_table[step] + (double)y * sin_table[step];
				const int32_t bin = df_clamp_i32((int32_t)llround(rho) + diagonal, 0, rho_bins - 1);
				accumulator[(size_t)step * (size_t)rho_bins + (size_t)bin] += weight;
			}
		}
	}
	if (edge_count < width + height)
	{
		return candidate;
	}

	df_hough_line v_lines[10];
	df_hough_line h_lines[10];
	const size_t v_count = collect_hough_lines(accumulator, THETA_STEPS, rho_bins, diagonal, true, v_lines);
	const size_t h_count = collect_hough_lines(accumulator, THETA_STEPS, rho_bins, diagonal, false, h_lines);
	if (v_count < 2 || h_count < 2)
	{
		return candidate;
	}

	const double center_y = (double)height * 0.5;
	const double center_x = (double)width * 0.5;

	int32_t va = -1;
	int32_t vb = -1;
	double best_v = 0.0;
	for (size_t a = 0; a < v_count; ++a)
	{
		const double pa = (v_lines[a].rho - center_y * sin(v_lines[a].theta)) / cos(v_lines[a].theta);
		for (size_t b = a + 1; b < v_count; ++b)
		{
			if (fabs(v_lines[a].theta - v_lines[b].theta) > 15.0 * DF_EDIT_PI / 180.0)
			{
				continue;
			}
			const double pb = (v_lines[b].rho - center_y * sin(v_lines[b].theta)) / cos(v_lines[b].theta);
			const double sep = fabs(pa - pb);
			if (sep < (double)width * 0.35)
			{
				continue;
			}
			const double score = (v_lines[a].votes + v_lines[b].votes) * (0.5 + sep / (double)width);
			if (score > best_v)
			{
				best_v = score;
				va = (int32_t)a;
				vb = (int32_t)b;
			}
		}
	}

	int32_t ha = -1;
	int32_t hb = -1;
	double best_h = 0.0;
	for (size_t a = 0; a < h_count; ++a)
	{
		const double pa = (h_lines[a].rho - center_x * cos(h_lines[a].theta)) / sin(h_lines[a].theta);
		for (size_t b = a + 1; b < h_count; ++b)
		{
			if (fabs(h_lines[a].theta - h_lines[b].theta) > 15.0 * DF_EDIT_PI / 180.0)
			{
				continue;
			}
			const double pb = (h_lines[b].rho - center_x * cos(h_lines[b].theta)) / sin(h_lines[b].theta);
			const double sep = fabs(pa - pb);
			if (sep < (double)height * 0.35)
			{
				continue;
			}
			const double score = (h_lines[a].votes + h_lines[b].votes) * (0.5 + sep / (double)height);
			if (score > best_h)
			{
				best_h = score;
				ha = (int32_t)a;
				hb = (int32_t)b;
			}
		}
	}

	if (va < 0 || ha < 0)
	{
		return candidate;
	}

	df_hough_line left = v_lines[va];
	df_hough_line right = v_lines[vb];
	if ((left.rho - center_y * sin(left.theta)) / cos(left.theta) >
	    (right.rho - center_y * sin(right.theta)) / cos(right.theta))
	{
		const df_hough_line tmp = left;
		left = right;
		right = tmp;
	}

	df_hough_line top = h_lines[ha];
	df_hough_line bottom = h_lines[hb];
	if ((top.rho - center_x * cos(top.theta)) / sin(top.theta) >
	    (bottom.rho - center_x * cos(bottom.theta)) / sin(bottom.theta))
	{
		const df_hough_line tmp = top;
		top = bottom;
		bottom = tmp;
	}

	const df_hough_line pairs_a[4] = {left, right, right, left};
	const df_hough_line pairs_b[4] = {top, top, bottom, bottom};
	df_pointd corners[4];
	for (int32_t i = 0; i < 4; ++i)
	{
		const df_hough_line la = pairs_a[i];
		const df_hough_line lb = pairs_b[i];
		const double det = cos(la.theta) * sin(lb.theta) - sin(la.theta) * cos(lb.theta);
		if (fabs(det) < 1e-6)
		{
			return candidate;
		}
		corners[i].x = (la.rho * sin(lb.theta) - lb.rho * sin(la.theta)) / det;
		corners[i].y = (lb.rho * cos(la.theta) - la.rho * cos(lb.theta)) / det;
	}

	const double margin_x = (double)width * 0.04;
	const double margin_y = (double)height * 0.04;
	for (int32_t i = 0; i < 4; ++i)
	{
		if (corners[i].x < -margin_x || corners[i].x > (double)width + margin_x || corners[i].y < -margin_y ||
		    corners[i].y > (double)height + margin_y)
		{
			return candidate;
		}
		corners[i].x = df_clamp_f64(corners[i].x, 0.0, (double)width);
		corners[i].y = df_clamp_f64(corners[i].y, 0.0, (double)height);
	}

	const double area_fraction = convex_quad_area(corners) / (double)pixel_count;
	if (area_fraction < 0.15)
	{
		return candidate;
	}

	double edge_support = 0.0;
	for (int32_t edge = 0; edge < 4; ++edge)
	{
		const df_pointd a = corners[edge];
		const df_pointd b = corners[(edge + 1) % 4];
		int32_t supported = 0;
		const int32_t samples = 64;
		for (int32_t s = 0; s < samples; ++s)
		{
			const double pos = ((double)s + 0.5) / (double)samples;
			const int32_t x = df_clamp_i32(round_f64_i32(a.x + (b.x - a.x) * pos), 1, width - 2);
			const int32_t y = df_clamp_i32(round_f64_i32(a.y + (b.y - a.y) * pos), 1, height - 2);
			bool found = false;
			for (int32_t yy = df_max_i32(1, y - 2); yy <= df_min_i32(height - 2, y + 2) && !found; ++yy)
			{
				for (int32_t xx = df_max_i32(1, x - 2); xx <= df_min_i32(width - 2, x + 2); ++xx)
				{
					if (magnitude[(size_t)yy * (size_t)width + (size_t)xx] >= edge_threshold)
					{
						found = true;
						break;
					}
				}
			}
			if (found)
			{
				++supported;
			}
		}
		edge_support += (double)supported / (double)samples;
	}
	edge_support /= 4.0;
	if (edge_support < 0.70)
	{
		return candidate;
	}

	memcpy(candidate.corners, corners, sizeof corners);
	candidate.confidence = df_clamp_f64(edge_support * 0.70 + fmin(area_fraction, 1.0) * 0.30, 0.0, 1.0);
	return candidate;
}

typedef struct df_homogeneous
{
	double x;
	double y;
	double w;
} df_homogeneous;

static df_homogeneous homogeneous_cross(df_homogeneous a, df_homogeneous b)
{
	df_homogeneous r;
	r.x = a.y * b.w - a.w * b.y;
	r.y = a.w * b.x - a.x * b.w;
	r.w = a.x * b.y - a.y * b.x;
	return r;
}

df_document_correction df_fit_document_correction(const df_pointd corners[4], ld_size extent,
                                                  dd_orientation orientation)
{
	df_document_correction result;
	memset(&result, 0, sizeof result);
	if (corners == NULL || extent.width < 2 || extent.height < 2)
	{
		return result;
	}

	df_homogeneous page[4];
	for (int32_t i = 0; i < 4; ++i)
	{
		page[i].x = corners[i].x / (double)extent.width - 0.5;
		page[i].y = corners[i].y / (double)extent.height - 0.5;
		page[i].w = 1.0;
	}

	const df_homogeneous horizon = homogeneous_cross(homogeneous_cross(homogeneous_cross(page[0], page[1]),
	                                                                   homogeneous_cross(page[3], page[2])),
	                                                 homogeneous_cross(homogeneous_cross(page[0], page[3]),
	                                                                   homogeneous_cross(page[1], page[2])));

	double horizontal = 0.0;
	double vertical = 0.0;
	const double horizon_scale = hypot(horizon.x, horizon.y);
	if (horizon_scale > 1e-9 && fabs(horizon.w) > horizon_scale * 1e-4)
	{
		horizontal = -horizon.x / horizon.w;
		vertical = -horizon.y / horizon.w;
	}

	const double max_perspective = 0.6;
	const double strength = hypot(horizontal, vertical);
	if (strength > max_perspective)
	{
		const double reduction = max_perspective / strength;
		horizontal *= reduction;
		vertical *= reduction;
	}

	df_quadd warped;
	for (int32_t i = 0; i < 4; ++i)
	{
		const double denom = 1.0 - horizontal * page[i].x - vertical * page[i].y;
		if (denom < 0.05)
		{
			return result;
		}
		warped.points[i].x = (0.5 + page[i].x / denom) * (double)extent.width;
		warped.points[i].y = (0.5 + page[i].y / denom) * (double)extent.height;
	}

	const double edge_x = (warped.points[1].x - warped.points[0].x) + (warped.points[2].x - warped.points[3].x);
	const double edge_y = (warped.points[1].y - warped.points[0].y) + (warped.points[2].y - warped.points[3].y);
	const double rotation = atan2(edge_y, edge_x) * 180.0 / DF_EDIT_PI;

	const df_pointd centre = df_quadd_center_point(warped);
	const df_quadd upright = df_quadd_rotate(warped, -rotation, centre);
	const double left = fmax(upright.points[0].x, upright.points[3].x);
	const double right = fmin(upright.points[1].x, upright.points[2].x);
	const double top = fmax(upright.points[0].y, upright.points[1].y);
	const double bottom = fmin(upright.points[2].y, upright.points[3].y);
	if (right - left < 2.0 || bottom - top < 2.0)
	{
		return result;
	}

	const df_rectd inscribed = {left, top, right - left, bottom - top};
	result.crop = df_quadd_transform(df_quadd_rotate(quadd_from_rectd(inscribed), rotation, centre),
	                                 orientation_to_simple_inv(orientation));
	result.straighten = df_edit_view_state_calc_straighten(df_quadd_angle(result.crop));

	const double crop_angle = df_quadd_angle(result.crop) * DF_EDIT_PI / 180.0;
	const double angle_sin = sin(crop_angle);
	const double angle_cos = cos(crop_angle);
	result.perspective_horizontal = horizontal * angle_cos - vertical * angle_sin;
	result.perspective_vertical = horizontal * angle_sin + vertical * angle_cos;
	return result;
}

df_document_detection_result df_detect_document(const df_image* picture, ld_size source_extent)
{
	df_document_detection_result result;
	memset(&result, 0, sizeof result);
	if (picture == NULL)
	{
		return result;
	}

	const dd_image_view src = df_image_view(picture);
	if (src.width < 32 || src.height < 32)
	{
		return result;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 64 * 1024);
	dd_image_view view8 = src;
	if (!draw_pixel_is_packed(src.format))
	{
		size_t stride = 0;
		size_t bytes = 0;
		if (!draw_surface_layout(DD_PIXEL_BGRA8, src.width, src.height, &stride, &bytes))
		{
			dd_arena_free(&scratch);
			return result;
		}
		uint8_t* buf = (uint8_t*)dd_arena_alloc(&scratch, bytes, 16);
		dd_image_slice dst8;
		if (buf == NULL ||
		    draw_surface_make((dd_slice_u8){buf, bytes}, DD_PIXEL_BGRA8, src.width, src.height, &dst8) != DD_OK ||
		    draw_surface_to_8_bit(src, dst8) != DD_OK)
		{
			dd_arena_free(&scratch);
			return result;
		}
		view8 = dd_image_slice_view(dst8);
	}

	const int32_t width = view8.width;
	const int32_t height = view8.height;
	const size_t pixel_count = (size_t)width * (size_t)height;
	float* luminance = (float*)dd_arena_alloc(&scratch, pixel_count * sizeof(float), _Alignof(float));
	if (luminance == NULL)
	{
		dd_arena_free(&scratch);
		return result;
	}

	for (int32_t y = 0; y < height; ++y)
	{
		const uint8_t* row = view8.pixels + (size_t)y * (size_t)view8.stride;
		for (int32_t x = 0; x < width; ++x)
		{
			luminance[(size_t)y * (size_t)width + (size_t)x] = (float)packed_luma_bgra(row + (size_t)x * 4);
		}
	}

	df_doc_candidate candidate = detect_document_by_region(view8, luminance, width, height, &scratch);
	if (candidate.confidence < DF_EDIT_CLEAR_DOC_CONFIDENCE)
	{
		const df_doc_candidate fallback = detect_document_by_edges(luminance, width, height, &scratch);
		if (fallback.confidence > candidate.confidence)
		{
			candidate = fallback;
		}
	}

	if (candidate.confidence >= DF_EDIT_MIN_DOC_CONFIDENCE)
	{
		for (int32_t i = 0; i < 4; ++i)
		{
			result.corners[i].x = candidate.corners[i].x / (double)width * (double)source_extent.width;
			result.corners[i].y = candidate.corners[i].y / (double)height * (double)source_extent.height;
		}
		const double top_w = pointd_dist(candidate.corners[0], candidate.corners[1]);
		const double bot_w = pointd_dist(candidate.corners[3], candidate.corners[2]);
		const double left_h = pointd_dist(candidate.corners[0], candidate.corners[3]);
		const double right_h = pointd_dist(candidate.corners[1], candidate.corners[2]);
		result.extent.width = df_max_i32(32, round_f64_i32((top_w + bot_w) * 0.5 / (double)width *
		                                                   (double)source_extent.width));
		result.extent.height = df_max_i32(32, round_f64_i32((left_h + right_h) * 0.5 / (double)height *
		                                                    (double)source_extent.height));
		result.confidence = df_clamp_f64(candidate.confidence, 0.0, 1.0);
	}

	dd_arena_free(&scratch);
	return result;
}

/* ---- Auto Colour --------------------------------------------------------------------------------------------- */

bool df_analyze_auto_color(const df_image* picture, df_auto_color_settings* out)
{
	if (picture == NULL || out == NULL)
	{
		return false;
	}

	const dd_image_view src = df_image_view(picture);
	if (src.width <= 0 || src.height <= 0)
	{
		return false;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 64 * 1024);
	dd_image_view view8 = src;
	if (!draw_pixel_is_packed(src.format))
	{
		size_t stride = 0;
		size_t bytes = 0;
		if (!draw_surface_layout(DD_PIXEL_BGRA8, src.width, src.height, &stride, &bytes))
		{
			dd_arena_free(&scratch);
			return false;
		}
		uint8_t* buf = (uint8_t*)dd_arena_alloc(&scratch, bytes, 16);
		dd_image_slice dst8;
		if (buf == NULL ||
		    draw_surface_make((dd_slice_u8){buf, bytes}, DD_PIXEL_BGRA8, src.width, src.height, &dst8) != DD_OK ||
		    draw_surface_to_8_bit(src, dst8) != DD_OK)
		{
			dd_arena_free(&scratch);
			return false;
		}
		view8 = dd_image_slice_view(dst8);
	}

	const bool has_alpha = draw_pixel_has_alpha(view8.format);
	uint32_t lum_hist[256];
	memset(lum_hist, 0, sizeof lum_hist);

	double neutral_r = 0.0;
	double neutral_g = 0.0;
	double neutral_b = 0.0;
	size_t neutral_count = 0;
	size_t sample_count = 0;
	double chroma_sum = 0.0;

	for (int32_t y = 0; y < view8.height; ++y)
	{
		const uint8_t* px = view8.pixels + (size_t)y * (size_t)view8.stride;
		for (int32_t x = 0; x < view8.width; ++x, px += 4)
		{
			if (has_alpha && px[3] < 128)
			{
				continue;
			}
			const double b = (double)px[0] / 255.0;
			const double g = (double)px[1] / 255.0;
			const double r = (double)px[2] / 255.0;
			const double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
			const double mx = fmax(r, fmax(g, b));
			const double mn = fmin(r, fmin(g, b));
			const double chroma = mx - mn;

			++lum_hist[df_clamp_i32(round_f64_i32(lum * 255.0), 0, 255)];
			chroma_sum += chroma;
			++sample_count;

			if (lum > 0.15 && lum < 0.85 && chroma < 0.12)
			{
				neutral_r += r;
				neutral_g += g;
				neutral_b += b;
				++neutral_count;
			}
		}
	}

	dd_arena_free(&scratch);

	if (sample_count == 0)
	{
		return false;
	}

	const double fracs[5] = {0.02, 0.20, 0.50, 0.80, 0.98};
	double pct[5] = {1.0, 1.0, 1.0, 1.0, 1.0};
	for (int32_t k = 0; k < 5; ++k)
	{
		const size_t target = df_max_size(1, (size_t)ceil((double)sample_count * fracs[k]));
		size_t acc = 0;
		for (size_t i = 0; i < 256; ++i)
		{
			acc += lum_hist[i];
			if (acc >= target)
			{
				pct[k] = (double)i / 255.0;
				break;
			}
		}
	}

	const double low = pct[0];
	const double p20 = pct[1];
	const double median = pct[2];
	const double p80 = pct[3];
	const double high = pct[4];
	const double range = fmax(0.05, high - low);

	memset(out, 0, sizeof *out);
	if (high - low >= 0.02)
	{
		out->brightness = df_clamp_f64((0.48 - median) * 4.0, -0.65, 0.65);
		out->contrast = df_clamp_f64((0.82 / range - 1.0) * 0.75, -0.35, 0.35);
		out->darks = df_clamp_f64((0.08 - p20) * 2.5, -0.3, 0.3);
		out->lights = df_clamp_f64((0.82 - p80) * 2.5, -0.3, 0.3);
		out->midtones = df_clamp_f64((0.5 - median) * 1.2, -0.25, 0.25);
		out->vibrance = (chroma_sum / (double)sample_count) < 0.18 ? 0.08 : 0.0;
	}

	if (neutral_count > sample_count / 50)
	{
		const double r = neutral_r / (double)neutral_count;
		const double g = neutral_g / (double)neutral_count;
		const double b = neutral_b / (double)neutral_count;
		const double mean = fmax(0.05, (r + g + b) / 3.0);
		out->temperature = df_clamp_f64((b - r) / (0.4 * mean), -0.4, 0.4);
		out->tint = df_clamp_f64((g - (r + b) * 0.5) / (0.3 * mean), -0.35, 0.35);
	}

	return true;
}

/* ---- Pure Load / Preview / Save / Histogram Helpers ---------------------------------------------------------- */

bool df_edit_load_has_source_pixels(const df_file_load_result* loaded)
{
	return loaded != NULL && loaded->success && loaded->reason == DF_LOAD_FAILURE_NONE &&
	       !df_file_load_result_is_empty(loaded);
}

dd_string df_edit_load_status_text(const df_file_load_result* loaded, bool source_loading)
{
	if (source_loading)
	{
		return df_tt(DF_T_LOADING);
	}
	if (loaded != NULL && loaded->reason == DF_LOAD_FAILURE_TOO_LARGE)
	{
		return df_tt(DF_T_IMAGE_TOO_LARGE);
	}
	if (loaded == NULL || !loaded->success)
	{
		return df_tt(DF_T_IMAGE_DISPLAY_FAILED);
	}
	dd_string empty = {NULL, 0};
	return empty;
}

bool df_should_accept_edit_async_result(size_t current_display_generation, size_t result_display_generation)
{
	return current_display_generation == result_display_generation;
}

bool df_should_accept_edit_preview_result(size_t current_display_generation, size_t result_display_generation,
                                          size_t current_preview_generation, size_t result_preview_generation,
                                          ld_size current_request_dimensions, ld_size result_dimensions)
{
	return df_should_accept_edit_async_result(current_display_generation, result_display_generation) &&
	       current_preview_generation == result_preview_generation &&
	       current_request_dimensions.width == result_dimensions.width &&
	       current_request_dimensions.height == result_dimensions.height;
}

bool df_should_accept_edit_analysis(size_t current_display_generation, size_t result_display_generation,
                                    size_t current_edit_generation, size_t result_edit_generation)
{
	return df_should_accept_edit_async_result(current_display_generation, result_display_generation) &&
	       current_edit_generation == result_edit_generation;
}

bool df_edit_preview_is_current(const df_image* preview, ld_size answered_request, ld_size wanted)
{
	return preview != NULL && answered_request.width == wanted.width && answered_request.height == wanted.height;
}

df_file_load_failure df_edit_preview_failure(const df_image* preview, const df_file_load_result* loaded,
                                             ld_size request)
{
	if (preview != NULL)
	{
		return DF_LOAD_FAILURE_NONE;
	}
	return (loaded != NULL && df_files_exceeds_decode_budget_image(loaded->i, request)) ? DF_LOAD_FAILURE_TOO_LARGE
	                                                                                    : DF_LOAD_FAILURE_UNREADABLE;
}

df_file_load_result df_edit_load_without_preview(const df_file_load_result* loaded, df_file_load_failure failure)
{
	df_file_load_result result;
	df_file_load_result_init(&result);
	result.reason = failure;
	result.source_dimensions = loaded != NULL ? df_file_load_result_dimensions(loaded) : (ld_size){0, 0};
	return result;
}

bool df_edit_pending_crop_for_loaded_photo(bool has_pending_crop, df_rectd pending_crop,
                                           const df_file_load_result* loaded, bool show_rotated, df_quadd* out)
{
	if (!has_pending_crop || pending_crop.width <= 0.0 || pending_crop.height <= 0.0 ||
	    !df_edit_load_has_source_pixels(loaded) || out == NULL)
	{
		return false;
	}
	*out = df_edit_view_state_crop_from_displayed_rect(pending_crop, df_file_load_result_dimensions(loaded),
	                                                   df_file_load_result_orientation(loaded), show_rotated);
	return true;
}

bool df_edit_pixel_controls_visible(bool is_bitmap, bool can_edit_pixels)
{
	return is_bitmap && can_edit_pixels;
}

df_edit_preview_render_decision df_decide_edit_preview_render(bool has_texture, bool has_current_preview,
                                                              bool has_loading_status)
{
	df_edit_preview_render_decision d;
	d.draw_texture = has_texture || has_current_preview;
	d.show_loading = !has_texture && !has_current_preview && has_loading_status;
	d.crop_interactive = has_texture || has_current_preview;
	return d;
}

df_edit_request_coalescing_decision df_decide_edit_request_coalescing(bool request_in_flight)
{
	df_edit_request_coalescing_decision d;
	d.start_now = !request_in_flight;
	d.remember_latest = request_in_flight;
	return d;
}

bool df_should_start_edit_follow_up_request(bool has_latest_request)
{
	return has_latest_request;
}

int32_t df_edit_compare_rest_x(int32_t picture_left, int32_t knob_diameter, int32_t margin, int32_t edge_gap)
{
	const int32_t radius = knob_diameter / 2;
	return df_max_i32(radius + edge_gap, picture_left - radius - margin);
}

const df_image* df_edit_build_preview_surface(const df_image* source, ld_size loaded_dimensions,
                                              const df_image_edits* edits)
{
	if (source == NULL || loaded_dimensions.width <= 0 || loaded_dimensions.height <= 0 || edits == NULL)
	{
		return NULL;
	}

	df_image_edits preview_edits = *edits;
	const ld_size preview_dims = {source->pixels.width, source->pixels.height};
	if (df_image_edits_has_crop_bounds(&preview_edits))
	{
		const df_quadd crop = df_image_edits_effective_crop_bounds(edits, loaded_dimensions);
		const double sx = (double)preview_dims.width / (double)loaded_dimensions.width;
		const double sy = (double)preview_dims.height / (double)loaded_dimensions.height;
		for (int32_t i = 0; i < 4; ++i)
		{
			preview_edits.crop.points[i].x = crop.points[i].x * sx;
			preview_edits.crop.points[i].y = crop.points[i].y * sy;
		}
	}
	preview_edits.scale.width = 128;
	preview_edits.scale.height = 128;
	return df_apply_image_edits(source, &preview_edits, NULL, 0, NULL, (dd_view_u8){NULL, 0});
}

dd_string df_edit_save_suggestion(dd_string source, bool (*exists)(void* ctx, dd_string path), void* exists_ctx,
                                  bool as_avif, dd_slice_u8 out)
{
	const df_file_type_ref ft = df_files_file_type_from_name(source);
	const bool is_av = df_file_type_has_trait(ft, DF_FILE_TRAIT_AV);
	const dd_string ext_src = sys_path_extension(source);
	const bool keeps_format = is_av ? (df_av_edit_muxer(ext_src).len > 0) : df_files_can_save(source);

	dd_string ext;
	if (keeps_format)
	{
		ext = ext_src;
	}
	else if (is_av)
	{
		ext = df_cs(".mp4");
	}
	else if (as_avif)
	{
		ext = df_cs(".avif");
	}
	else
	{
		ext = df_cs(".jpg");
	}

	const dd_string folder = sys_path_folder(source);
	const dd_string fname = sys_path_file_name(source);
	dd_string stem = fname;
	if (ext_src.len > 0 && fname.len > ext_src.len)
	{
		stem.len = fname.len - ext_src.len;
	}

	char base_name[DF_NAME_CAP];
	snprintf(base_name, sizeof base_name, "%.*s-edit", (int)stem.len, (const char*)stem.p);

	char candidate[DF_PATH_CAP];
	snprintf(candidate, sizeof candidate, "%.*s%c%s%.*s", (int)folder.len, (const char*)folder.p,
	         (char)df_path_separator(), base_name, (int)ext.len, (const char*)ext.p);

	if (exists != NULL)
	{
		for (int32_t n = 2; exists(exists_ctx, df_cs(candidate)); ++n)
		{
			snprintf(candidate, sizeof candidate, "%.*s%c%s %" PRId32 "%.*s", (int)folder.len, (const char*)folder.p,
			         (char)df_path_separator(), base_name, n, (int)ext.len, (const char*)ext.p);
		}
	}

	return df_text_copy(out, df_cs(candidate));
}

bool df_edit_offers_avif(dd_string source, const df_file_load_result* loaded)
{
	if (loaded == NULL || df_files_can_save(source))
	{
		return false;
	}
	const dd_string ext = sys_path_extension(source);
	if (lf_file_type_from_extension(ext) != LF_FILE_TYPE_HEIF)
	{
		return false;
	}
	return loaded->signal.has_hdr || loaded->signal.gain_map ||
	       (loaded->s != NULL && draw_pixel_is_wide(loaded->s->pixels.format));
}

dd_string df_edit_save_loss(const df_picture_signal* signal, dd_string destination, bool repacks, dd_slice_u8 out)
{
	if (signal == NULL || !df_files_can_save(destination))
	{
		dd_string empty = {NULL, 0};
		return empty;
	}
	const dd_string ext = sys_path_extension(destination);
	const bool is_jpeg = df_files_is_jpeg(destination);
	const bool is_avif = df_text_ieq(ext, df_cs(".avif"));
	const bool is_jxl = df_text_ieq(ext, df_cs(".jxl"));
	const bool is_png = df_text_ieq(ext, df_cs(".png"));

	if (signal->has_hdr && !(is_jpeg || is_avif || is_jxl || is_png))
	{
		return df_format1(df_tt(DF_T_EDIT_HDR_LOST_FMT), ext, out);
	}
	if (signal->gain_map && !signal->has_hdr && !(is_jpeg || is_avif || (repacks && is_jxl)))
	{
		return df_format1(df_tt(DF_T_EDIT_GAIN_MAP_LOST_FMT), ext, out);
	}

	dd_string empty = {NULL, 0};
	return empty;
}

dd_string df_edit_photo_note(const df_picture_signal* signal)
{
	if (signal != NULL)
	{
		if (signal->tone_mapped)
		{
			return df_tt(DF_T_EDIT_HDR_TOO_LARGE);
		}
		if (signal->has_hdr)
		{
			return df_tt(DF_T_EDIT_HDR);
		}
		if (signal->narrowed)
		{
			return df_tt(DF_T_EDIT_TOO_LARGE_FOR_DEPTH);
		}
	}
	dd_string empty = {NULL, 0};
	return empty;
}

uint32_t df_edit_histogram_peak(const df_edit_histogram* h)
{
	if (h == NULL)
	{
		return 0;
	}
	uint32_t result = 0;
	for (int32_t c = 0; c < 3; ++c)
	{
		for (int32_t level = 1; level < DF_EDIT_HISTOGRAM_LEVELS - 1; ++level)
		{
			if (h->counts[c][level] > result)
			{
				result = h->counts[c][level];
			}
		}
	}
	return result;
}

dd_status df_edit_histogram_samples(const df_image* surface, int32_t most, df_array* out)
{
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	df_array_clear(out);
	if (surface == NULL || most <= 0)
	{
		return DD_OK;
	}

	const dd_image_view view = df_image_view(surface);
	const bool wide = draw_pixel_is_wide(view.format);
	if (!wide && !draw_pixel_is_packed(view.format))
	{
		return DD_OK;
	}

	const bool has_alpha = draw_pixel_has_alpha(view.format);
	const int32_t step = df_max_i32(1, (int32_t)ceil(sqrt((double)view.width * (double)view.height / (double)most)));
	const size_t est = (size_t)((view.width + step - 1) / step) * (size_t)((view.height + step - 1) / step);
	const dd_status st = df_array_reserve(out, est);
	if (st != DD_OK)
	{
		return st;
	}

	for (int32_t y = step / 2; y < view.height; y += step)
	{
		const uint8_t* row = view.pixels + (size_t)y * (size_t)view.stride;
		for (int32_t x = step / 2; x < view.width; x += step)
		{
			if (wide)
			{
				uint16_t px[4];
				memcpy(px, row + (size_t)x * 8, sizeof px);
				if (has_alpha && px[3] == 0)
				{
					continue;
				}
				df_edit_rgb_sample* s = (df_edit_rgb_sample*)df_array_push(out);
				if (s == NULL)
				{
					return DD_NO_MEMORY;
				}
				s->c[0] = (float)px[0] / 65535.0f;
				s->c[1] = (float)px[1] / 65535.0f;
				s->c[2] = (float)px[2] / 65535.0f;
			}
			else
			{
				const uint8_t* px = row + (size_t)x * 4;
				if (has_alpha && px[3] == 0)
				{
					continue;
				}
				const size_t idx_base = out->count * 3;
				df_edit_rgb_sample* s = (df_edit_rgb_sample*)df_array_push(out);
				if (s == NULL)
				{
					return DD_NO_MEMORY;
				}
				const uint8_t ch[3] = {px[2], px[1], px[0]};
				for (int32_t c = 0; c < 3; ++c)
				{
					const double n = (double)(idx_base + (size_t)c) * 0.6180339887498949;
					const double offset = n - floor(n) - 0.5;
					s->c[c] = df_clamp_f32((float)(((double)ch[c] + offset) / 255.0), 0.0f, 1.0f);
				}
			}
		}
	}

	return DD_OK;
}

df_edit_histogram df_count_edit_histogram(df_edit_rgb_sample_view samples, const draw_transform* grade)
{
	df_edit_histogram result;
	memset(&result, 0, sizeof result);
	const bool grades = grade != NULL && grade->has_color_changes;

	for (size_t i = 0; i < samples.len; ++i)
	{
		float r = samples.p[i].c[0];
		float g = samples.p[i].c[1];
		float b = samples.p[i].c[2];
		if (grades)
		{
			draw_grade_pixel(&r, &g, &b, grade);
		}
		const int32_t lr = df_clamp_i32((int32_t)(r * (float)DF_EDIT_HISTOGRAM_LEVELS), 0,
		                                DF_EDIT_HISTOGRAM_LEVELS - 1);
		const int32_t lg = df_clamp_i32((int32_t)(g * (float)DF_EDIT_HISTOGRAM_LEVELS), 0,
		                                DF_EDIT_HISTOGRAM_LEVELS - 1);
		const int32_t lb = df_clamp_i32((int32_t)(b * (float)DF_EDIT_HISTOGRAM_LEVELS), 0,
		                                DF_EDIT_HISTOGRAM_LEVELS - 1);
		++result.counts[0][lr];
		++result.counts[1][lg];
		++result.counts[2][lb];
	}

	result.samples = (uint32_t)samples.len;
	return result;
}

double df_edit_tone_handle_position(int32_t handle, double value)
{
	const int32_t idx = df_clamp_i32(handle, 0, 2);
	return DF_EDIT_TONE_HANDLE_POINTS[idx] + DF_EDIT_TONE_HANDLE_REACH * df_clamp_f64(value, -1.0, 1.0);
}

double df_edit_tone_handle_value(int32_t handle, double position)
{
	const int32_t idx = df_clamp_i32(handle, 0, 2);
	return df_clamp_f64((position - DF_EDIT_TONE_HANDLE_POINTS[idx]) / DF_EDIT_TONE_HANDLE_REACH, -1.0, 1.0);
}

size_t df_edit_save_filters(dd_string source, bool offers_mp4, pf_file_filter out[2], char pattern_bufs[2][128])
{
	size_t count = 0;
	const dd_string ext = sys_path_extension(source);
	const dd_string mp4_ext = df_cs(".mp4");

	df_av_edit_format own;
	df_av_edit_format_init(&own);
	df_av_edit_format_of(ext, &own);
	if (own.extensions.count > 0 && count < 2)
	{
		size_t pos = 0;
		for (size_t i = 0; i < own.extensions.count; ++i)
		{
			const dd_string* e = (const dd_string*)df_array_at(&own.extensions, i);
			if (i > 0 && pos + 1 < 128)
			{
				pattern_bufs[count][pos++] = ';';
			}
			const int n = snprintf(pattern_bufs[count] + pos, 128 - pos, "*.%.*s", (int)e->len, (const char*)e->p);
			if (n > 0)
			{
				pos += (size_t)n;
			}
		}
		pattern_bufs[count][pos] = 0;
		out[count].name = own.name;
		out[count].patterns = df_cs(pattern_bufs[count]);
		++count;
	}
	df_av_edit_format_free(&own);

	if (offers_mp4 && !dd_string_eq(df_av_edit_muxer(ext), df_av_edit_muxer(mp4_ext)) && count < 2)
	{
		df_av_edit_format mp4;
		df_av_edit_format_init(&mp4);
		df_av_edit_format_of(mp4_ext, &mp4);
		if (mp4.extensions.count > 0)
		{
			size_t pos = 0;
			for (size_t i = 0; i < mp4.extensions.count; ++i)
			{
				const dd_string* e = (const dd_string*)df_array_at(&mp4.extensions, i);
				if (i > 0 && pos + 1 < 128)
				{
					pattern_bufs[count][pos++] = ';';
				}
				const int n = snprintf(pattern_bufs[count] + pos, 128 - pos, "*.%.*s", (int)e->len, (const char*)e->p);
				if (n > 0)
				{
					pos += (size_t)n;
				}
			}
			pattern_bufs[count][pos] = 0;
			out[count].name = mp4.name;
			out[count].patterns = df_cs(pattern_bufs[count]);
			++count;
		}
		df_av_edit_format_free(&mp4);
	}

	return count;
}

dd_string df_format_trim_time(double seconds, dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		dd_string empty = {NULL, 0};
		return empty;
	}
	const int64_t tenths = llround(fmax(0.0, seconds) * 10.0);
	const int64_t hours = tenths / 36000;
	const int64_t minutes = (tenths / 600) % 60;
	const int64_t rest = tenths % 600;
	char buf[48];
	if (hours > 0)
	{
		snprintf(buf, sizeof buf, "%" PRId64 ":%02" PRId64 ":%02" PRId64 ".%" PRId64, hours, minutes, rest / 10,
		         rest % 10);
	}
	else
	{
		snprintf(buf, sizeof buf, "%" PRId64 ":%02" PRId64 ".%" PRId64, minutes, rest / 10, rest % 10);
	}
	return df_text_copy(out, df_cs(buf));
}

dd_string df_edit_repair_report(int32_t skipped, double ended_at, dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		dd_string empty = {NULL, 0};
		return empty;
	}
	out.p[0] = 0;
	df_text_copy(out, df_tt(DF_T_EDIT_REPAIRED));
	if (skipped > 0)
	{
		df_text_append(out, df_cs("\n\n"));
		char line[DF_LINE_CAP];
		const df_fmt_arg arg = df_arg_int(skipped);
		const df_fmt_args args = {&arg, 1};
		df_text_append(out, df_format(df_tt(DF_T_EDIT_REPAIR_SKIPPED_FMT), args, dd_slice_of(line, sizeof line)));
	}
	if (ended_at >= 0.0)
	{
		df_text_append(out, df_cs("\n\n"));
		char tbuf[48];
		char line[DF_LINE_CAP];
		const dd_string tstr = df_format_trim_time(ended_at, dd_slice_of(tbuf, sizeof tbuf));
		df_text_append(out, df_format1(df_tt(DF_T_EDIT_REPAIR_ENDED_FMT), tstr, dd_slice_of(line, sizeof line)));
	}
	return df_text_of((dd_view_u8){out.p, out.len});
}

static draw_transform edit_color_transform(const df_image_edits* edits, draw_grade* scratch)
{
	draw_transform transform;
	draw_transform_identity(&transform);
	if (edits != NULL && df_image_edits_has_color_changes(edits))
	{
		draw_grade_set(scratch, edits->vibrance, edits->saturation, edits->darks, edits->midtones, edits->lights,
		               edits->contrast, edits->brightness, edits->temperature, edits->tint);
		draw_grade_transform(scratch, &transform);
	}
	return transform;
}

/* ---- Module State & View Block ------------------------------------------------------------------------------- */

typedef struct df_edit_source_load_req
{
	dd_string path; /* interned */
	size_t display_generation;
	bool has_pending_crop;
	df_rectd pending_crop;
} df_edit_source_load_req;

typedef struct df_edit_preview_decode_req
{
	df_file_load_result loaded;
	ld_size dimensions;
	size_t display_generation;
	size_t preview_generation;
} df_edit_preview_decode_req;

typedef struct df_av_draft_snapshot
{
	double trim_start;
	double trim_end;
	bool remove_sound;
	int32_t quarter_turns;
} df_av_draft_snapshot;

static bool av_draft_snapshot_eq(df_av_draft_snapshot a, df_av_draft_snapshot b)
{
	return a.trim_start == b.trim_start && a.trim_end == b.trim_end && a.remove_sound == b.remove_sound &&
	       a.quarter_turns == b.quarter_turns;
}

typedef enum df_av_change
{
	DF_AV_CHANGE_DRAGGED_TRIM = 0,
	DF_AV_CHANGE_TRIM,
	DF_AV_CHANGE_LAYOUT
} df_av_change;

typedef enum df_edit_drag_kind
{
	DF_EDIT_DRAG_NONE = 0,
	DF_EDIT_DRAG_COMPARE,
	DF_EDIT_DRAG_CROP_TL,
	DF_EDIT_DRAG_CROP_TR,
	DF_EDIT_DRAG_CROP_BL,
	DF_EDIT_DRAG_CROP_BR,
	DF_EDIT_DRAG_CROP_MOVE
} df_edit_drag_kind;

typedef enum df_edit_save_action
{
	DF_EDIT_SAVE_ACTION_NONE = 0,
	DF_EDIT_SAVE_ACTION_CURRENT,
	DF_EDIT_SAVE_ACTION_AS,
	DF_EDIT_SAVE_ACTION_NEXT,
	DF_EDIT_SAVE_ACTION_PREV,
	DF_EDIT_SAVE_ACTION_CLOSE,
	DF_EDIT_SAVE_ACTION_EXIT,
	DF_EDIT_SAVE_ACTION_SELECT_ITEM
} df_edit_save_action;

typedef struct df_edit_canvas_block
{
	ui_view view;

	ui_switch_state main_switch;
	ui_canvas_state canvas;
	ui_canvas_state media_canvas;
	ui_button_state play_btn;
	ui_canvas_state scrubber_canvas;
} df_edit_canvas_block;

typedef struct df_edit_view_block
{
	ui_view view;
	ui_scroll_state panel_scroll;
	ui_box_state header;
	ui_canvas_state info_icon;
	ui_label_state info_title;
	ui_label_state info_label;
	ui_label_state lbl[24];

	ui_box_state geo_group;
	ui_slider_state straighten_slider;
	ui_edit_state straighten_edit;
	char straighten_buf[32];
	ui_slider_state persp_h_slider;
	ui_edit_state persp_h_edit;
	char persp_h_buf[32];
	ui_slider_state persp_v_slider;
	ui_edit_state persp_v_edit;
	char persp_v_buf[32];
	ui_button_state rotate_ccw_btn;
	ui_button_state rotate_cw_btn;
	ui_button_state auto_straighten_btn;
	ui_button_state auto_document_btn;
	ui_button_state rotate_reset_btn;

	ui_separator_state color_divider;
	ui_box_state color_group;
	ui_canvas_state histogram_canvas;
	ui_slider_state vibrance_slider;
	ui_edit_state vibrance_edit;
	char vibrance_buf[32];
	ui_slider_state darks_slider;
	ui_edit_state darks_edit;
	char darks_buf[32];
	ui_slider_state midtones_slider;
	ui_edit_state midtones_edit;
	char midtones_buf[32];
	ui_slider_state lights_slider;
	ui_edit_state lights_edit;
	char lights_buf[32];
	ui_slider_state contrast_slider;
	ui_edit_state contrast_edit;
	char contrast_buf[32];
	ui_slider_state brightness_slider;
	ui_edit_state brightness_edit;
	char brightness_buf[32];
	ui_slider_state saturation_slider;
	ui_edit_state saturation_edit;
	char saturation_buf[32];
	ui_slider_state temperature_slider;
	ui_edit_state temperature_edit;
	char temperature_buf[32];
	ui_slider_state tint_slider;
	ui_edit_state tint_edit;
	char tint_buf[32];
	ui_button_state auto_color_btn;
	ui_button_state color_reset_btn;

	ui_box_state trim_group;
	ui_button_state trim_reset_btn;
	ui_check_state remove_sound_check;
	ui_box_state turn_group;
	ui_button_state turn_left_btn;
	ui_button_state turn_right_btn;
	ui_button_state turn_reset_btn;
	ui_label_state note_label;
	char note_buf[DF_MESSAGE_CAP];

	ui_separator_state save_divider;
	ui_check_state backup_check;
	ui_check_state index_first_check;
	ui_check_state repair_check;
	ui_box_state quality_group;
	ui_slider_state jpeg_quality_slider;
	ui_number_state jpeg_quality_number;
	ui_slider_state webp_quality_slider;
	ui_number_state webp_quality_number;
	ui_check_state webp_lossless_check;
	ui_slider_state jxl_quality_slider;
	ui_number_state jxl_quality_number;
	ui_check_state jxl_lossless_check;
	ui_slider_state avif_quality_slider;
	ui_number_state avif_quality_number;
	ui_check_state avif_lossless_check;
} df_edit_view_block;

typedef struct df_edit_view_module
{
	df_edit_view_block block;
	df_edit_canvas_block picture;
	df_view_state* vs;
	df_edit_view_state edit_state;
	bool edit_state_initialized;

	ld_size extent;
	df_affined image_transform;

	df_rectd crop_bounds;
	df_rectd crop_handle_tl;
	df_rectd crop_handle_tr;
	df_rectd crop_handle_bl;
	df_rectd crop_handle_br;

	char title[DF_LINE_CAP];
	dd_string path;     /* interned */
	dd_string xmp_name; /* interned */
	df_file_type_ref mt;
	df_file_load_result loaded;
	df_edit_source_revision source_revision;
	const df_image* preview_source; /* retained */
	ld_size preview_source_request;
	const df_image* dialog_preview_source; /* retained */
	draw_texture_ref texture;

	size_t display_generation;
	size_t preview_generation;
	ld_size preview_request_dimensions;
	ld_size preview_failed_request;

	bool source_load_in_flight;
	bool has_pending_source_load;
	df_edit_source_load_req pending_source_load;

	bool preview_decode_in_flight;
	bool has_pending_preview_decode;
	df_edit_preview_decode_req pending_preview_decode;

	size_t edit_generation;
	bool source_loading;
	bool invalid;

	df_av_edit_plan av_plan;
	df_av_edit_plan av_mp4_plan;
	bool is_av;
	bool av_plan_pending;
	char status[DF_LINE_CAP];

	df_av_draft_snapshot av_undo[DF_EDIT_AV_MAX_UNDO];
	size_t av_undo_count;
	bool has_av_drag_undo;
	df_av_draft_snapshot av_drag_undo;

	draw_grade grade_scratch;
	df_array histogram_samples; /* df_edit_rgb_sample */
	df_edit_histogram histogram_counts;
	bool has_histogram_counted;
	size_t histogram_counted_at;

	/* Histogram handle interaction */
	int32_t hist_hover;
	int32_t hist_held;
	int32_t hist_grab;
	double hist_start_val;
	ld_rect hist_plot;
	ld_rect hist_track;

	/* Before-and-after compare handle */
	float compare_val;
	float compare_target;
	bool comparing;
	ld_rect compare_track;
	ld_rect compare_handle;
	int32_t compare_grab;

	/* Canvas drag state */
	df_edit_drag_kind drag_kind;
	ld_pointf drag_start_pt;
	df_rectd drag_start_rect;
	df_quadd drag_start_crop;
	bool slider_tracking;

	/* Scrubber trim drag */
	int32_t scrubber_drag; /* 0: none, 1: start handle, 2: end handle, 3: seek */
	float scrubber_grab;
	double scrubber_position;
	double scrubber_origin;

	/* Pending save/confirm flow */
	df_edit_save_action pending_action;
	uint64_t picker_token;
	size_t pending_display_generation;
	size_t pending_edit_generation;
	size_t save_generation;
	char pending_dst_path[DF_PATH_CAP];
	uint64_t pending_select_item_key;
	bool has_pending_select_item;
	uint32_t saving_count;
	bool anim_timer_running;
} df_edit_view_module;

/* Defined, with its view's definition, after it. */
static df_edit_view_module g_edit;

/* The saving status's Cancel, outside g_edit so df_edit_view_reset never writes what a save's worker reads: each AV
   save takes the generation as it starts, so a Cancel stops every save running then, whichever owns the dialog. */
static df_cancel g_edit_save_cancel;
static df_cancel g_edit_load_cancel;
static uint64_t g_edit_picker_sequence = DF_EDIT_SAVE_POST_TOKEN;

/* Forward declarations */
static void edit_changed(void);
static void edit_av_changed(df_av_change change);
static void edit_display_changed(df_view_state* s);
static void edit_populate_controls(void);
static void edit_update_panel_visibility(void);
static void edit_queue_source_load(df_edit_source_load_req req);
static void edit_start_source_load(df_edit_source_load_req req);
static void edit_queue_preview_decode(void);
static void edit_start_preview_decode(const df_edit_preview_decode_req* req);
static void edit_queue_av_plan(void);
static void edit_save_internal(dd_string src_path, dd_string dst_path, dd_string xmp_name,
                               df_edit_save_action next_action);
static bool edit_check_path(char path_buf[DF_PATH_CAP], df_edit_save_action after_select);
static void edit_start_save_as_dialog(df_edit_save_action after_select, dd_string suggested_path);

static df_view_state* edit_vs(void)
{
	return g_edit.vs != NULL ? g_edit.vs : df_view_state_instance();
}

static df_edit_view_state* edit_es(void)
{
	if (!g_edit.edit_state_initialized)
	{
		df_edit_view_state_init(&g_edit.edit_state, edit_vs());
		df_array_init(&g_edit.histogram_samples, sizeof(df_edit_rgb_sample));
		df_file_load_result_init(&g_edit.loaded);
		df_av_edit_plan_init(&g_edit.av_plan);
		df_av_edit_plan_init(&g_edit.av_mp4_plan);
		g_edit.hist_hover = -1;
		g_edit.hist_held = -1;
		if (g_edit.mt == NULL)
		{
			g_edit.mt = &df_file_type_other;
		}
		g_edit.edit_state_initialized = true;
	}
	return &g_edit.edit_state;
}

static void edit_release_texture(void)
{
	if (g_edit.texture.generation != 0 && edit_vs()->textures != NULL)
	{
		draw_textures_remove(edit_vs()->textures, g_edit.texture);
	}
	g_edit.texture.index = 0;
	g_edit.texture.generation = 0;
}

static void edit_clear_crop_interaction_bounds(void)
{
	memset(&g_edit.crop_bounds, 0, sizeof g_edit.crop_bounds);
	memset(&g_edit.crop_handle_tl, 0, sizeof g_edit.crop_handle_tl);
	memset(&g_edit.crop_handle_tr, 0, sizeof g_edit.crop_handle_tr);
	memset(&g_edit.crop_handle_bl, 0, sizeof g_edit.crop_handle_bl);
	memset(&g_edit.crop_handle_br, 0, sizeof g_edit.crop_handle_br);
	memset(&g_edit.compare_handle, 0, sizeof g_edit.compare_handle);
}

/* ---- Log Slider Helpers -------------------------------------------------------------------------------------- */

typedef struct df_log_slider_desc
{
	uint32_t slider_id;
	uint32_t edit_id;
	ui_slider_state* slider;
	ui_edit_state* edit;
	char* buf;
	size_t buf_cap;
	double* val;
	double min_val;
	double max_val;
} df_log_slider_desc;

static void edit_get_log_sliders(df_log_slider_desc out[12])
{
	df_edit_view_state* es = edit_es();
	df_edit_view_block* b = &g_edit.block;

	const df_log_slider_desc table[12] = {
		{ID_EDIT_STRAIGHTEN_SLIDER, ID_EDIT_STRAIGHTEN_EDIT, &b->straighten_slider, &b->straighten_edit,
	     b->straighten_buf, sizeof b->straighten_buf, &es->straighten, -44.9, 44.9},
		{ID_EDIT_PERSP_H_SLIDER, ID_EDIT_PERSP_H_EDIT, &b->persp_h_slider, &b->persp_h_edit, b->persp_h_buf,
	     sizeof b->persp_h_buf, &es->perspective_horizontal, -0.6, 0.6},
		{ID_EDIT_PERSP_V_SLIDER, ID_EDIT_PERSP_V_EDIT, &b->persp_v_slider, &b->persp_v_edit, b->persp_v_buf,
	     sizeof b->persp_v_buf, &es->perspective_vertical, -0.6, 0.6},
		{ID_EDIT_VIBRANCE_SLIDER, ID_EDIT_VIBRANCE_EDIT, &b->vibrance_slider, &b->vibrance_edit, b->vibrance_buf,
	     sizeof b->vibrance_buf, &es->vibrance, -1.0, 1.0},
		{ID_EDIT_DARKS_SLIDER, ID_EDIT_DARKS_EDIT, &b->darks_slider, &b->darks_edit, b->darks_buf, sizeof b->darks_buf,
	     &es->darks, -1.0, 1.0},
		{ID_EDIT_MIDTONES_SLIDER, ID_EDIT_MIDTONES_EDIT, &b->midtones_slider, &b->midtones_edit, b->midtones_buf,
	     sizeof b->midtones_buf, &es->midtones, -1.0, 1.0},
		{ID_EDIT_LIGHTS_SLIDER, ID_EDIT_LIGHTS_EDIT, &b->lights_slider, &b->lights_edit, b->lights_buf,
	     sizeof b->lights_buf, &es->lights, -1.0, 1.0},
		{ID_EDIT_CONTRAST_SLIDER, ID_EDIT_CONTRAST_EDIT, &b->contrast_slider, &b->contrast_edit, b->contrast_buf,
	     sizeof b->contrast_buf, &es->contrast, -1.0, 1.0},
		{ID_EDIT_BRIGHTNESS_SLIDER, ID_EDIT_BRIGHTNESS_EDIT, &b->brightness_slider, &b->brightness_edit,
	     b->brightness_buf, sizeof b->brightness_buf, &es->brightness, -1.0, 1.0},
		{ID_EDIT_SATURATION_SLIDER, ID_EDIT_SATURATION_EDIT, &b->saturation_slider, &b->saturation_edit,
	     b->saturation_buf, sizeof b->saturation_buf, &es->saturation, -1.0, 1.0},
		{ID_EDIT_TEMPERATURE_SLIDER, ID_EDIT_TEMPERATURE_EDIT, &b->temperature_slider, &b->temperature_edit,
	     b->temperature_buf, sizeof b->temperature_buf, &es->temperature, -1.0, 1.0},
		{ID_EDIT_TINT_SLIDER, ID_EDIT_TINT_EDIT, &b->tint_slider, &b->tint_edit, b->tint_buf, sizeof b->tint_buf,
	     &es->tint, -1.0, 1.0},
	};
	memcpy(out, table, sizeof table);
}

static double log_slider_to_value(double s, double min_val, double max_val)
{
	const double d = s / (double)DF_EDIT_LOG_SLIDER_RANGE;
	return d * d * (s < 0.0 ? min_val : max_val);
}

static double log_value_to_slider(double a, double max_val)
{
	const double d = a / max_val;
	return (double)round_f64_i32(sqrt(fabs(d)) *
	                             (a < 0.0 ? -(double)DF_EDIT_LOG_SLIDER_RANGE : (double)DF_EDIT_LOG_SLIDER_RANGE));
}

static void sync_log_slider_position(const df_log_slider_desc* d)
{
	const double cur_val = log_slider_to_value(d->slider->value, d->min_val, d->max_val);
	if (!equiv_f64(*d->val, cur_val))
	{
		d->slider->value = log_value_to_slider(*d->val, d->max_val);
		if (ui_view_shown(&g_edit.block.view))
		{
			ui_update(&g_edit.block.view, d->slider_id);
		}
	}
}

static void sync_log_slider_controls(const df_log_slider_desc* d)
{
	char expected[32];
	const dd_string exp = df_format_edit_adjustment(*d->val, dd_slice_of(expected, sizeof expected));
	if (strcmp(d->buf, (const char*)exp.p) != 0)
	{
		df_text_copy((dd_slice_u8){(uint8_t*)d->buf, d->buf_cap}, exp);
		if (ui_view_shown(&g_edit.block.view))
		{
			ui_update(&g_edit.block.view, d->edit_id);
		}
	}
	sync_log_slider_position(d);
}

/* ---- Queries ------------------------------------------------------------------------------------------------- */

bool df_edit_view_can_edit_pixels(void)
{
	return df_edit_load_has_source_pixels(&g_edit.loaded);
}

bool df_edit_view_is_photo(void)
{
	return df_edit_view_can_edit_pixels() && g_edit.mt != NULL &&
	       df_file_type_has_trait(g_edit.mt, DF_FILE_TRAIT_BITMAP);
}

bool df_edit_view_edits_av(void)
{
	return g_edit.av_plan.can_edit;
}

bool df_edit_view_has_changes(void)
{
	df_edit_view_state* es = edit_es();
	if (df_edit_view_is_photo())
	{
		return df_edit_view_state_has_pixel_changes(es);
	}
	return df_edit_view_edits_av() && df_edit_view_state_has_av_changes(es);
}

static df_av_edits edit_av_draft(void)
{
	const df_edit_view_state* es = edit_es();
	df_av_edits result;
	memset(&result, 0, sizeof result);
	result.start = es->trim_start;
	result.end = es->trim_end > 0.0 ? es->trim_end + 0.001 : 0.0;
	result.remove_audio = es->remove_sound && g_edit.av_plan.has_video && g_edit.av_plan.has_audio;
	result.quarter_turns = g_edit.av_plan.can_rotate ? ((es->quarter_turns % 4) + 4) % 4 : 0;
	return result;
}

static const df_av_edit_plan* edit_av_plan_for(dd_string path)
{
	const dd_string own = df_av_edit_muxer(sys_path_extension(g_edit.path));
	if (own.len > 0 && dd_string_eq(df_av_edit_muxer(sys_path_extension(path)), own))
	{
		return &g_edit.av_plan;
	}
	return &g_edit.av_mp4_plan;
}

static bool edit_saves_av_as(dd_string path)
{
	const dd_string muxer = df_av_edit_muxer(sys_path_extension(path));
	if (muxer.len == 0)
	{
		return false;
	}
	if (dd_string_eq(muxer, df_av_edit_muxer(sys_path_extension(g_edit.path))))
	{
		return g_edit.av_plan.can_edit;
	}
	return dd_string_eq(muxer, df_av_edit_muxer(df_cs(".mp4"))) && g_edit.av_mp4_plan.can_edit;
}

/* ---- AV Undo & Draft Changes --------------------------------------------------------------------------------- */

static df_av_draft_snapshot edit_current_av_snapshot(void)
{
	const df_edit_view_state* es = edit_es();
	df_av_draft_snapshot snap = {es->trim_start, es->trim_end, es->remove_sound, es->quarter_turns};
	return snap;
}

static void edit_push_av_undo(df_av_draft_snapshot before)
{
	if (g_edit.av_undo_count > 0 && av_draft_snapshot_eq(g_edit.av_undo[g_edit.av_undo_count - 1], before))
	{
		return;
	}
	if (g_edit.av_undo_count >= DF_EDIT_AV_MAX_UNDO)
	{
		memmove(&g_edit.av_undo[0], &g_edit.av_undo[1], (DF_EDIT_AV_MAX_UNDO - 1) * sizeof(df_av_draft_snapshot));
		g_edit.av_undo_count = DF_EDIT_AV_MAX_UNDO - 1;
	}
	g_edit.av_undo[g_edit.av_undo_count++] = before;
}

static void edit_clear_av_undo(void)
{
	g_edit.scrubber_drag = 0;
	g_edit.av_undo_count = 0;
	g_edit.has_av_drag_undo = false;
}

bool df_edit_view_can_undo_av(void)
{
	return df_edit_view_edits_av() && g_edit.av_undo_count > 0;
}

bool df_edit_view_undo_av(void)
{
	if (!df_edit_view_can_undo_av())
	{
		return false;
	}
	const df_av_draft_snapshot prev = g_edit.av_undo[--g_edit.av_undo_count];
	g_edit.has_av_drag_undo = false;
	df_edit_view_state* es = edit_es();
	es->trim_start = prev.trim_start;
	es->trim_end = prev.trim_end;
	es->remove_sound = prev.remove_sound;
	es->quarter_turns = prev.quarter_turns;
	edit_av_changed(DF_AV_CHANGE_LAYOUT);
	return true;
}

static void edit_clear_av_preview(void)
{
	df_view_state* vs = edit_vs();
	if (vs->display != NULL)
	{
		vs->display->trim_start = 0.0;
		vs->display->trim_end = 0.0;
		vs->display->trim_handles = false;
		vs->display->mute_preview = false;
		if (vs->display->selected_texture1 != NULL)
		{
			vs->display->selected_texture1->preview_quarter_turns = 0;
		}
	}
	vs->playback_end = 0.0;
}

static void edit_update_status(void)
{
	char next_status[DF_LINE_CAP];
	next_status[0] = 0;

	if (df_edit_view_edits_av())
	{
		const df_edit_view_state* es = edit_es();
		const df_av_edits draft = edit_av_draft();
		dd_slice_u8 dst = dd_slice_of(next_status, sizeof next_status);
		size_t parts = 0;

		if (es->trim_start > 0.0 || es->trim_end > 0.0)
		{
			const double media_end = g_edit.av_plan.duration;
			const double start = es->trim_start;
			const double end = es->trim_end > 0.0 ? es->trim_end : media_end;
			char s_buf[48];
			char e_buf[48];
			char d_buf[48];
			const df_fmt_arg args[3] = {
				df_arg_text(df_format_trim_time(start, dd_slice_of(s_buf, sizeof s_buf))),
				df_arg_text(df_format_trim_time(end, dd_slice_of(e_buf, sizeof e_buf))),
				df_arg_text(df_format_trim_time(end - start, dd_slice_of(d_buf, sizeof d_buf))),
			};
			char line[DF_LINE_CAP];
			df_text_copy(dst, df_format(df_tt(DF_T_EDIT_STATUS_TRIM_FMT), (df_fmt_args){args, 3},
			                            dd_slice_of(line, sizeof line)));
			++parts;
		}
		if (draft.remove_audio)
		{
			if (parts++ > 0)
			{
				df_text_append(dst, df_cs(" \xC2\xB7 "));
			}
			df_text_append(dst, df_tt(DF_T_EDIT_STATUS_NO_SOUND));
		}
		if (draft.quarter_turns == 1)
		{
			if (parts++ > 0)
			{
				df_text_append(dst, df_cs(" \xC2\xB7 "));
			}
			df_text_append(dst, df_tt(DF_T_EDIT_STATUS_ROTATED_RIGHT));
		}
		else if (draft.quarter_turns == 2)
		{
			if (parts++ > 0)
			{
				df_text_append(dst, df_cs(" \xC2\xB7 "));
			}
			df_text_append(dst, df_tt(DF_T_EDIT_STATUS_UPSIDE_DOWN));
		}
		else if (draft.quarter_turns == 3)
		{
			if (parts++ > 0)
			{
				df_text_append(dst, df_cs(" \xC2\xB7 "));
			}
			df_text_append(dst, df_tt(DF_T_EDIT_STATUS_ROTATED_LEFT));
		}
		if (parts == 0)
		{
			df_text_copy(dst, df_tt(DF_T_EDIT_STATUS_UNCHANGED));
		}
	}

	if (strcmp(next_status, g_edit.status) != 0)
	{
		df_text_copy(dd_slice_of(g_edit.status, sizeof g_edit.status), df_cs(next_status));
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	}
}

static bool edit_update_notes(void)
{
	df_edit_view_state* es = edit_es();
	char note_buf[DF_MESSAGE_CAP];
	note_buf[0] = 0;
	dd_slice_u8 dst = dd_slice_of(note_buf, sizeof note_buf);
	size_t count = 0;

	if (df_edit_view_edits_av())
	{
		const df_av_edit_plan* plan = &g_edit.av_plan;
		if (plan->has_video && !plan->exact_start && es->trim_start > 0.0)
		{
			df_text_append(dst, df_tt(DF_T_EDIT_TRIM_KEY_FRAME));
			++count;
		}
		if (plan->dropped.count > 0)
		{
			char joined[DF_LINE_CAP];
			joined[0] = 0;
			dd_slice_u8 jdst = dd_slice_of(joined, sizeof joined);
			for (size_t i = 0; i < plan->dropped.count; ++i)
			{
				if (i > 0)
				{
					df_text_append(jdst, df_cs(", "));
				}
				const dd_string* s = (const dd_string*)df_array_at(&plan->dropped, i);
				df_text_append(jdst, *s);
			}
			if (count++ > 0)
			{
				df_text_append(dst, df_cs("\n\n"));
			}
			char line[DF_LINE_CAP];
			df_text_append(dst,
			               df_format1(df_tt(DF_T_EDIT_NOT_KEPT_FMT), df_cs(joined), dd_slice_of(line, sizeof line)));
		}
		const df_av_edit_plan* mp4 = &g_edit.av_mp4_plan;
		if (mp4->can_edit && mp4->dropped.count > 0)
		{
			bool same = mp4->dropped.count == plan->dropped.count;
			for (size_t i = 0; same && i < mp4->dropped.count; ++i)
			{
				const dd_string* a = (const dd_string*)df_array_at(&mp4->dropped, i);
				const dd_string* b = (const dd_string*)df_array_at(&plan->dropped, i);
				if (!dd_string_eq(*a, *b))
				{
					same = false;
				}
			}
			if (!same)
			{
				char joined[DF_LINE_CAP];
				joined[0] = 0;
				dd_slice_u8 jdst = dd_slice_of(joined, sizeof joined);
				for (size_t i = 0; i < mp4->dropped.count; ++i)
				{
					if (i > 0)
					{
						df_text_append(jdst, df_cs(", "));
					}
					const dd_string* s = (const dd_string*)df_array_at(&mp4->dropped, i);
					df_text_append(jdst, *s);
				}
				if (count++ > 0)
				{
					df_text_append(dst, df_cs("\n\n"));
				}
				char line[DF_LINE_CAP];
				df_text_append(dst, df_format1(df_tt(DF_T_EDIT_NOT_KEPT_MP4_FMT), df_cs(joined),
				                               dd_slice_of(line, sizeof line)));
			}
		}
	}
	else if (g_edit.is_av && !g_edit.av_plan_pending)
	{
		df_text_copy(dst, df_tt(g_edit.av_plan.readable ? DF_T_EDIT_AV_UNAVAILABLE : DF_T_EDIT_AV_UNREADABLE));
		++count;
	}
	else if (df_edit_view_is_photo())
	{
		const dd_string note = df_edit_photo_note(&g_edit.loaded.signal);
		if (note.len > 0)
		{
			df_text_copy(dst, note);
			++count;
		}
	}

	if (ui_view_shown(&g_edit.block.view))
	{
		ui_enable(&g_edit.block.view, ID_EDIT_TRIM_RESET, es->trim_start > 0.0 || es->trim_end > 0.0);
		ui_enable(&g_edit.block.view, ID_EDIT_TURN_RESET, (es->quarter_turns % 4) != 0);
	}

	const bool changed = strcmp(note_buf, g_edit.block.note_buf) != 0;
	if (changed)
	{
		df_text_copy(dd_slice_of(g_edit.block.note_buf, sizeof g_edit.block.note_buf), df_cs(note_buf));
		if (ui_view_shown(&g_edit.block.view))
		{
			ui_update(&g_edit.block.view, ID_EDIT_NOTE);
			ui_show(&g_edit.block.view, ID_EDIT_NOTE, count > 0);
		}
	}
	return changed;
}

static void edit_update_panel_visibility(void)
{
	const bool is_bitmap = g_edit.mt != NULL && df_file_type_has_trait(g_edit.mt, DF_FILE_TRAIT_BITMAP);
	const bool show_pixels = df_edit_pixel_controls_visible(is_bitmap, df_edit_view_can_edit_pixels());
	const bool is_av = g_edit.is_av;
	const bool edits_av = df_edit_view_edits_av();
	const bool can_trim = edits_av && g_edit.av_plan.duration > 0.0;

	g_edit.picture.main_switch.shown = is_av ? 1u : 0u;
	if (ui_view_shown(&g_edit.picture.view))
	{
		ui_update(&g_edit.picture.view, ID_EDIT_MAIN_SWITCH);
	}
	if (!ui_view_shown(&g_edit.block.view))
	{
		return;
	}

	ui_set_text(&g_edit.block.view, ID_EDIT_INFO, df_tt(is_av ? DF_T_EDIT_AV_INFO : DF_T_EDIT_INFO));
	ui_show(&g_edit.block.view, ID_EDIT_GEO_GROUP, show_pixels);
	ui_show(&g_edit.block.view, ID_EDIT_COLOR_DIVIDER, show_pixels);
	ui_show(&g_edit.block.view, ID_EDIT_COLOR_GROUP, show_pixels);

	ui_show(&g_edit.block.view, ID_EDIT_TRIM_GROUP, can_trim);
	ui_show(&g_edit.block.view, ID_EDIT_REMOVE_SOUND, edits_av && g_edit.av_plan.has_video && g_edit.av_plan.has_audio);
	ui_show(&g_edit.block.view, ID_EDIT_TURN_GROUP, edits_av && g_edit.av_plan.can_rotate);
	ui_show(&g_edit.block.view, ID_EDIT_INDEX_FIRST_CHECK, edits_av && g_edit.av_plan.can_index_first);
	ui_show(&g_edit.block.view, ID_EDIT_REPAIR_CHECK, edits_av);
	ui_show(&g_edit.block.view, ID_EDIT_QUALITY_GROUP, !is_av);
	edit_update_notes();
}

static void edit_populate_controls(void)
{
	df_edit_view_state* es = edit_es();
	const df_settings* st = df_setting();
	df_edit_view_block* b = &g_edit.block;

	df_log_slider_desc sliders[12];
	edit_get_log_sliders(sliders);
	for (int32_t i = 0; i < 12; ++i)
	{
		sync_log_slider_controls(&sliders[i]);
	}

	b->remove_sound_check.value = es->remove_sound ? UI_CHECK_ON : UI_CHECK_OFF;
	b->backup_check.value = st->create_originals ? UI_CHECK_ON : UI_CHECK_OFF;
	b->index_first_check.value = st->media_index_first ? UI_CHECK_ON : UI_CHECK_OFF;
	b->repair_check.value = st->media_repair ? UI_CHECK_ON : UI_CHECK_OFF;
	b->jpeg_quality_slider.value = (double)st->jpeg_save_quality;
	b->jpeg_quality_number.value = (double)st->jpeg_save_quality;
	b->webp_quality_slider.value = (double)st->webp_quality;
	b->webp_quality_number.value = (double)st->webp_quality;
	b->webp_lossless_check.value = st->webp_lossless ? UI_CHECK_ON : UI_CHECK_OFF;
	b->jxl_quality_slider.value = (double)st->jxl_quality;
	b->jxl_quality_number.value = (double)st->jxl_quality;
	b->jxl_lossless_check.value = st->jxl_lossless ? UI_CHECK_ON : UI_CHECK_OFF;
	b->avif_quality_slider.value = (double)st->avif_quality;
	b->avif_quality_number.value = (double)st->avif_quality;
	b->avif_lossless_check.value = st->avif_lossless ? UI_CHECK_ON : UI_CHECK_OFF;

	edit_update_panel_visibility();
	if (ui_view_shown(&b->view))
	{
		ui_enable(&b->view, ID_EDIT_WEBP_QUALITY, !st->webp_lossless);
		ui_enable(&b->view, ID_EDIT_WEBP_QUALITY_NUMBER, !st->webp_lossless);
		ui_enable(&b->view, ID_EDIT_JXL_QUALITY, !st->jxl_lossless);
		ui_enable(&b->view, ID_EDIT_JXL_QUALITY_NUMBER, !st->jxl_lossless);
		ui_enable(&b->view, ID_EDIT_AVIF_QUALITY, !st->avif_lossless);
		ui_enable(&b->view, ID_EDIT_AVIF_QUALITY_NUMBER, !st->avif_lossless);
		ui_update_view(&b->view);
	}
}

static void edit_sync_quality(int32_t slider_id, int32_t number_id, ui_slider_state* slider, ui_number_state* number,
                              int32_t value)
{
	slider->value = (double)value;
	number->value = (double)value;
	ui_update(&g_edit.block.view, (uint32_t)slider_id);
	ui_update(&g_edit.block.view, (uint32_t)number_id);
}

void df_edit_view_media_changed(bool frame)
{
	if (g_edit.is_av && ui_view_shown(&g_edit.picture.view))
	{
		ui_update(&g_edit.picture.view, ID_EDIT_SCRUBBER_CANVAS);
		if (frame)
		{
			ui_update(&g_edit.picture.view, ID_EDIT_MEDIA_CANVAS);
		}
	}
}

static void edit_av_changed(df_av_change change)
{
	df_cancel_begin(&g_edit_save_cancel);
	++g_edit.edit_generation;
	const bool shows = df_edit_view_edits_av();
	const df_av_edits draft = edit_av_draft();
	df_view_state* vs = edit_vs();
	if (vs->display != NULL)
	{
		vs->display->trim_start = shows ? edit_es()->trim_start : 0.0;
		vs->display->trim_end = shows ? edit_es()->trim_end : 0.0;
		vs->display->trim_handles = shows && g_edit.av_plan.duration > 0.0;
		vs->display->mute_preview = shows && draft.remove_audio;
		if (vs->display->selected_texture1 != NULL)
		{
			vs->display->selected_texture1->preview_quarter_turns = shows ? draft.quarter_turns : 0;
		}
	}
	vs->playback_end = shows ? edit_es()->trim_end : 0.0;
	edit_update_status();

	if (ui_view_shown(&g_edit.block.view))
	{
		g_edit.block.remove_sound_check.value = edit_es()->remove_sound ? UI_CHECK_ON : UI_CHECK_OFF;
		ui_update(&g_edit.block.view, ID_EDIT_REMOVE_SOUND);
		edit_update_notes();
		if (change == DF_AV_CHANGE_LAYOUT)
		{
			edit_update_panel_visibility();
		}
	}
	df_edit_view_media_changed(true);

	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_VIEW_REDRAW |
	                         (change == DF_AV_CHANGE_LAYOUT ? DF_VIEW_INVALID_VIEW_LAYOUT : DF_VIEW_INVALID_NONE));
}

static void edit_start_anim_timer(void)
{
	if (!g_edit.anim_timer_running && ui_view_shown(&g_edit.picture.view))
	{
		if (ui_view_timer(&g_edit.picture.view, DF_EDIT_ANIM_TIMER_ID, DF_EDIT_ANIM_TIMER_MS) == DD_OK)
		{
			g_edit.anim_timer_running = true;
		}
	}
}

static void edit_changed(void)
{
	df_cancel_begin(&g_edit_save_cancel);
	++g_edit.edit_generation;
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);

	if (g_edit.mt != NULL)
	{
		df_edit_view_state* es = edit_es();
		df_edit_view_state_changed(es, g_edit.extent, g_edit.slider_tracking);
		if (es->grid_alpha != es->grid_alpha_target)
		{
			edit_start_anim_timer();
		}
		if (ui_view_shown(&g_edit.picture.view))
		{
			ui_update(&g_edit.picture.view, ID_EDIT_CANVAS);
		}
		if (ui_view_shown(&g_edit.block.view))
		{
			ui_update(&g_edit.block.view, ID_EDIT_HISTOGRAM);
		}
	}
}

void df_edit_view_trim_drag(bool active)
{
	if (!df_edit_view_edits_av())
	{
		g_edit.has_av_drag_undo = false;
		return;
	}
	if (active)
	{
		g_edit.av_drag_undo = edit_current_av_snapshot();
		g_edit.has_av_drag_undo = true;
		return;
	}
	if (g_edit.has_av_drag_undo)
	{
		const df_av_draft_snapshot before = g_edit.av_drag_undo;
		g_edit.has_av_drag_undo = false;
		if (!av_draft_snapshot_eq(before, edit_current_av_snapshot()))
		{
			edit_push_av_undo(before);
		}
	}
}

void df_edit_view_trim(double start, double end)
{
	if (!df_edit_view_edits_av())
	{
		return;
	}
	const df_av_draft_snapshot before = edit_current_av_snapshot();
	df_edit_view_state* es = edit_es();
	es->trim_start = fmax(0.0, start);
	es->trim_end = fmax(0.0, end);
	if (!g_edit.has_av_drag_undo && !av_draft_snapshot_eq(before, edit_current_av_snapshot()))
	{
		edit_push_av_undo(before);
	}
	edit_av_changed(DF_AV_CHANGE_DRAGGED_TRIM);
}

static bool edit_trim_position(double* pos)
{
	const df_display_state* display = edit_vs()->display;
	if (!df_edit_view_edits_av() || display == NULL || (!display->has_position_override && display->session == NULL))
	{
		return false;
	}
	*pos = df_display_state_playback_position(display, df_av_now()) - df_display_state_media_start(display);
	return isfinite(*pos) && *pos >= 0.0;
}

void df_edit_view_trim_start_here(void)
{
	double pos;
	if (!edit_trim_position(&pos))
	{
		return;
	}
	const df_av_draft_snapshot before = edit_current_av_snapshot();
	df_edit_view_state* es = edit_es();
	if (es->trim_end > 0.0 && pos >= es->trim_end)
	{
		es->trim_end = 0.0;
	}
	es->trim_start = pos;
	if (!av_draft_snapshot_eq(before, edit_current_av_snapshot()))
	{
		edit_push_av_undo(before);
	}
	edit_av_changed(DF_AV_CHANGE_TRIM);
}

void df_edit_view_trim_end_here(void)
{
	double pos;
	if (!edit_trim_position(&pos) || pos <= 0.0)
	{
		return;
	}
	const df_av_draft_snapshot before = edit_current_av_snapshot();
	df_edit_view_state* es = edit_es();
	if (pos <= es->trim_start)
	{
		es->trim_start = 0.0;
	}
	const double media_end = g_edit.av_plan.duration;
	es->trim_end = (media_end > 0.0 && pos >= media_end - 0.05) ? 0.0 : pos;
	if (!av_draft_snapshot_eq(before, edit_current_av_snapshot()))
	{
		edit_push_av_undo(before);
	}
	edit_av_changed(DF_AV_CHANGE_TRIM);
}

void df_edit_view_trim_clear(void)
{
	const df_av_draft_snapshot before = edit_current_av_snapshot();
	df_edit_view_state* es = edit_es();
	es->trim_start = 0.0;
	es->trim_end = 0.0;
	if (!av_draft_snapshot_eq(before, edit_current_av_snapshot()))
	{
		edit_push_av_undo(before);
	}
	edit_av_changed(DF_AV_CHANGE_TRIM);
}

void df_edit_view_set_av_plan_for_tests(const df_av_edit_plan* plan)
{
	if (plan == NULL)
	{
		return;
	}
	(void)edit_es();
	g_edit.av_plan.readable = plan->readable;
	g_edit.av_plan.can_edit = plan->can_edit;
	g_edit.av_plan.has_video = plan->has_video;
	g_edit.av_plan.has_audio = plan->has_audio;
	g_edit.av_plan.can_rotate = plan->can_rotate;
	g_edit.av_plan.exact_start = plan->exact_start;
	g_edit.av_plan.can_index_first = plan->can_index_first;
	g_edit.av_plan.duration = plan->duration;
	if (plan->dropped.count > 0 && plan->dropped.stride > 0)
	{
		if (g_edit.av_plan.dropped.stride == 0)
		{
			df_array_init(&g_edit.av_plan.dropped, plan->dropped.stride);
		}
		df_array_copy(&g_edit.av_plan.dropped, &plan->dropped);
	}
	else
	{
		df_array_clear(&g_edit.av_plan.dropped);
	}
	g_edit.is_av = plan->can_edit;
}

/* ---- Async Workers ------------------------------------------------------------------------------------------- */

typedef struct df_edit_av_plan_task
{
	dd_string path;
	df_edit_source_revision source_revision;
	uint32_t cancel_gen;
	size_t display_generation;
	df_av_edit_plan plan;
	df_av_edit_plan mp4_plan;
} df_edit_av_plan_task;

static void edit_av_plan_free(df_edit_av_plan_task* task)
{
	df_av_edit_plan_free(&task->plan);
	df_av_edit_plan_free(&task->mp4_plan);
	dd_free(df_alloc(), task, sizeof *task);
}

/* A plan that will not reach the UI: it lets go of the loading hold its post took, too. */
static void edit_av_plan_release(void* block)
{
	df_loading_media_release();
	edit_av_plan_free((df_edit_av_plan_task*)block);
}

static void edit_av_plan_ui(void* block)
{
	df_edit_av_plan_task* task = (df_edit_av_plan_task*)block;
	df_loading_media_release();

	if (df_should_accept_edit_async_result(g_edit.display_generation, task->display_generation) &&
	    dd_string_eq(g_edit.path, task->path))
	{
		df_av_edit_plan_free(&g_edit.av_plan);
		df_av_edit_plan_free(&g_edit.av_mp4_plan);
		g_edit.av_plan = task->plan;
		g_edit.source_revision = task->source_revision;
		g_edit.av_mp4_plan = task->mp4_plan;
		df_av_edit_plan_init(&task->plan); /* moved out: the free skips it */
		df_av_edit_plan_init(&task->mp4_plan);
		g_edit.av_plan_pending = false;
		edit_av_changed(DF_AV_CHANGE_LAYOUT);
	}

	edit_av_plan_free(task);
}

static bool edit_read_revision(dd_string path, uint32_t cancel_gen, df_edit_source_revision* revision)
{
	return sys_path_info(path, &revision->attributes, NULL) == DD_OK &&
	       df_file_crc32_checked(path, &g_edit_load_cancel, cancel_gen, &revision->crc);
}

static void edit_av_plan_worker(void* block)
{
	df_edit_av_plan_task* task = (df_edit_av_plan_task*)block;

	if (!edit_read_revision(task->path, task->cancel_gen, &task->source_revision))
	{
		(void)df_ui_post_owned(edit_av_plan_ui, task, edit_av_plan_release);
		return;
	}
	df_av_plan_edits(task->path, df_cs(""), &task->plan);
	const dd_string own = df_av_edit_muxer(sys_path_extension(task->path));
	const dd_string mp4_ext = df_cs(".mp4");
	if (own.len == 0 || dd_string_eq(own, df_av_edit_muxer(mp4_ext)))
	{
		task->mp4_plan = task->plan;
		df_av_edit_plan_init(&task->mp4_plan);
		task->mp4_plan.readable = task->plan.readable;
		task->mp4_plan.can_edit = task->plan.can_edit;
		task->mp4_plan.has_video = task->plan.has_video;
		task->mp4_plan.has_audio = task->plan.has_audio;
		task->mp4_plan.can_rotate = task->plan.can_rotate;
		task->mp4_plan.exact_start = task->plan.exact_start;
		task->mp4_plan.can_index_first = task->plan.can_index_first;
		task->mp4_plan.duration = task->plan.duration;
		df_array_copy(&task->mp4_plan.dropped, &task->plan.dropped);
	}
	else
	{
		df_av_plan_edits(task->path, mp4_ext, &task->mp4_plan);
	}

	/* Refused, the plan is released with the hold: the UI cannot take it. */
	(void)df_ui_post_owned(edit_av_plan_ui, task, edit_av_plan_release);
}

static void edit_queue_av_plan(void)
{
	df_edit_av_plan_task* task = (df_edit_av_plan_task*)dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		return;
	}
	memset(task, 0, sizeof *task);
	task->path = g_edit.path;
	task->display_generation = g_edit.display_generation;
	task->cancel_gen = df_cancel_current(&g_edit_load_cancel);
	df_av_edit_plan_init(&task->plan);
	df_av_edit_plan_init(&task->mp4_plan);

	g_edit.av_plan_pending = true;
	df_loading_media_hold();
	/* Refused, the plan is released with the hold. */
	if (df_async_post_owned(DF_QUEUE_LOAD, edit_av_plan_worker, task, edit_av_plan_release) != DD_OK)
	{
		g_edit.av_plan_pending = false;
	}
}

typedef struct df_edit_source_load_task
{
	df_edit_source_load_req req;
	df_edit_source_revision source_revision;
	uint32_t cancel_gen;
	df_file_load_result loaded;
} df_edit_source_load_task;

typedef struct df_edit_dialog_preview_task
{
	size_t display_generation;
	df_file_load_result loaded;
	ld_size dimensions;
	const df_image* source;
} df_edit_dialog_preview_task;

static void edit_dialog_preview_release(void* block)
{
	df_edit_dialog_preview_task* task = (df_edit_dialog_preview_task*)block;
	df_image_release(task->source);
	df_file_load_result_free(&task->loaded);
	dd_free(df_alloc(), task, sizeof *task);
}

static void edit_dialog_preview_ui(void* block)
{
	df_edit_dialog_preview_task* task = (df_edit_dialog_preview_task*)block;

	if (g_edit.display_generation == task->display_generation)
	{
		df_image_release(g_edit.dialog_preview_source);
		g_edit.dialog_preview_source = task->source;
		task->source = NULL; /* moved out: the release skips it */
	}
	edit_dialog_preview_release(task);
}

static void edit_dialog_preview_worker(void* block)
{
	df_edit_dialog_preview_task* task = (df_edit_dialog_preview_task*)block;

	const df_image* surf = df_file_load_result_to_surface(&task->loaded, task->dimensions, false, NULL, 0,
	                                                      DF_DECODE_INTENT_DISPLAY);
	if (surf != NULL)
	{
		const dd_image_view view = df_image_view(surf);
		if (!draw_pixel_is_packed(view.format))
		{
			df_image* dst8 = df_image_create(DD_PIXEL_BGRA8, view.width, view.height);
			if (dst8 != NULL && draw_surface_to_8_bit(view, dst8->pixels) == DD_OK)
			{
				dst8->orientation = surf->orientation;
				task->source = dst8;
			}
			else
			{
				df_image_release(dst8);
			}
			df_image_release(surf);
		}
		else
		{
			task->source = surf;
		}
	}

	/* Refused, the preview is released: the dialog keeps the source it has. */
	(void)df_ui_post_owned(edit_dialog_preview_ui, task, edit_dialog_preview_release);
}

static void edit_source_load_free(df_edit_source_load_task* task)
{
	df_file_load_result_free(&task->loaded);
	dd_free(df_alloc(), task, sizeof *task);
}

/* A load that will not reach the UI: it lets go of the loading hold its post took, too. */
static void edit_source_load_release(void* block)
{
	df_loading_media_release();
	edit_source_load_free((df_edit_source_load_task*)block);
}

static void edit_source_load_ui(void* block)
{
	df_edit_source_load_task* task = (df_edit_source_load_task*)block;
	df_loading_media_release();
	g_edit.source_load_in_flight = false;

	if (df_should_accept_edit_async_result(g_edit.display_generation, task->req.display_generation) &&
	    dd_string_eq(g_edit.path, task->req.path))
	{
		g_edit.source_loading = false;
		df_file_load_result_free(&g_edit.loaded);
		g_edit.loaded = task->loaded;
		g_edit.source_revision = task->source_revision;
		df_file_load_result_init(&task->loaded); /* moved out: the free skips it */

		df_image_release(g_edit.preview_source);
		g_edit.preview_source = NULL;
		df_image_release(g_edit.dialog_preview_source);
		g_edit.dialog_preview_source = NULL;
		df_array_clear(&g_edit.histogram_samples);
		g_edit.has_histogram_counted = false;
		g_edit.compare_val = 0.0f;
		g_edit.compare_target = 0.0f;
		g_edit.comparing = false;
		g_edit.preview_request_dimensions = (ld_size){0, 0};
		g_edit.preview_failed_request = (ld_size){0, 0};
		++g_edit.preview_generation;
		g_edit.invalid = true;

		df_edit_view_state* es = edit_es();
		const df_item* edited = df_view_state_edit_item(edit_vs());
		const df_item_metadata* md = edited != NULL ? df_item_metadata_of(edited) : NULL;
		df_edit_view_state_reset(es, md, df_file_load_result_dimensions(&g_edit.loaded),
		                         df_file_load_result_orientation(&g_edit.loaded));

		df_quadd crop;
		if (df_edit_pending_crop_for_loaded_photo(task->req.has_pending_crop, task->req.pending_crop, &g_edit.loaded,
		                                          df_setting()->show_rotated, &crop))
		{
			es->edits.crop = crop;
		}

		edit_queue_preview_decode();

		if (df_edit_view_is_photo())
		{
			df_edit_dialog_preview_task* dtask = (df_edit_dialog_preview_task*)dd_alloc(df_alloc(), sizeof *dtask);
			if (dtask != NULL)
			{
				memset(dtask, 0, sizeof *dtask);
				df_file_load_result_init(&dtask->loaded);
				df_file_load_result_copy(&dtask->loaded, &g_edit.loaded);
				dtask->dimensions = draw_scale_dimensions_to_square(df_file_load_result_dimensions(&g_edit.loaded), 192,
				                                                    true);
				dtask->display_generation = g_edit.display_generation;
				/* Refused, no preview is made: the dialog keeps the source it has. */
				(void)df_async_post_owned(DF_QUEUE_RENDER, edit_dialog_preview_worker, dtask,
				                          edit_dialog_preview_release);
			}
		}

		edit_populate_controls();
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_VIEW_REDRAW |
		                         DF_VIEW_INVALID_CONTROLLER);
	}

	edit_source_load_free(task);

	if (df_should_start_edit_follow_up_request(g_edit.has_pending_source_load))
	{
		const df_edit_source_load_req next = g_edit.pending_source_load;
		g_edit.has_pending_source_load = false;
		edit_start_source_load(next);
	}
}

static void edit_source_load_worker(void* block)
{
	df_edit_source_load_task* task = (df_edit_source_load_task*)block;

	df_files loader;
	if (edit_read_revision(task->req.path, task->cancel_gen, &task->source_revision) && df_files_init(&loader) == DD_OK)
	{
		task->loaded = df_files_load(&loader, task->req.path, false, DF_DECODE_INTENT_EDIT);
		df_files_free(&loader);
	}

	/* Refused, the load is released with the hold: the UI cannot take it. */
	(void)df_ui_post_owned(edit_source_load_ui, task, edit_source_load_release);
}

static void edit_start_source_load(df_edit_source_load_req req)
{
	df_edit_source_load_task* task = (df_edit_source_load_task*)dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		return;
	}
	memset(task, 0, sizeof *task);
	task->req = req;
	task->cancel_gen = df_cancel_current(&g_edit_load_cancel);
	df_file_load_result_init(&task->loaded);

	g_edit.source_load_in_flight = true;
	df_loading_media_hold();
	/* Refused, the load is released with the hold. */
	if (df_async_post_owned(DF_QUEUE_LOAD, edit_source_load_worker, task, edit_source_load_release) != DD_OK)
	{
		g_edit.source_load_in_flight = false;
	}
}

static void edit_queue_source_load(df_edit_source_load_req req)
{
	const df_edit_request_coalescing_decision dec = df_decide_edit_request_coalescing(g_edit.source_load_in_flight);
	if (dec.remember_latest)
	{
		g_edit.pending_source_load = req;
		g_edit.has_pending_source_load = true;
		return;
	}
	edit_start_source_load(req);
}

typedef struct df_edit_preview_decode_task
{
	df_edit_preview_decode_req req;
	const df_image* source;
	df_file_load_failure failure;
} df_edit_preview_decode_task;

static void edit_preview_decode_release(void* block)
{
	df_edit_preview_decode_task* task = (df_edit_preview_decode_task*)block;
	df_image_release(task->source);
	df_file_load_result_free(&task->req.loaded);
	dd_free(df_alloc(), task, sizeof *task);
}

static void edit_preview_decode_ui(void* block)
{
	df_edit_preview_decode_task* task = (df_edit_preview_decode_task*)block;
	g_edit.preview_decode_in_flight = false;

	if (df_should_accept_edit_preview_result(g_edit.display_generation, task->req.display_generation,
	                                         g_edit.preview_generation, task->req.preview_generation,
	                                         g_edit.preview_request_dimensions, task->req.dimensions))
	{
		g_edit.preview_request_dimensions = (ld_size){0, 0};
		if (task->source != NULL)
		{
			df_image_release(g_edit.preview_source);
			g_edit.preview_source = task->source;
			task->source = NULL; /* moved out: the release skips it */
			g_edit.preview_source_request = task->req.dimensions;
			df_edit_histogram_samples(g_edit.preview_source, 16384, &g_edit.histogram_samples);
			g_edit.has_histogram_counted = false;
			g_edit.invalid = true;
			if (ui_view_shown(&g_edit.picture.view))
			{
				ui_update(&g_edit.picture.view, ID_EDIT_CANVAS);
			}
			if (ui_view_shown(&g_edit.block.view))
			{
				ui_update(&g_edit.block.view, ID_EDIT_HISTOGRAM);
			}
		}
		else if (g_edit.preview_source != NULL)
		{
			g_edit.preview_failed_request = task->req.dimensions;
		}
		else
		{
			df_file_load_result next_loaded = df_edit_load_without_preview(&g_edit.loaded, task->failure);
			df_file_load_result_free(&g_edit.loaded);
			g_edit.loaded = next_loaded;
			g_edit.invalid = true;
			edit_populate_controls();
			df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_VIEW_REDRAW |
			                         DF_VIEW_INVALID_CONTROLLER);
		}
	}

	edit_preview_decode_release(task);

	if (df_should_start_edit_follow_up_request(g_edit.has_pending_preview_decode))
	{
		df_edit_preview_decode_req next = g_edit.pending_preview_decode;
		g_edit.has_pending_preview_decode = false;
		edit_start_preview_decode(&next);
		df_file_load_result_free(&next.loaded);
	}
}

static void edit_preview_decode_worker(void* block)
{
	df_edit_preview_decode_task* task = (df_edit_preview_decode_task*)block;

	const df_image* source = df_file_load_result_to_surface(&task->req.loaded, task->req.dimensions, false, NULL, 0,
	                                                        DF_DECODE_INTENT_EDIT);
	if (source != NULL)
	{
		if (task->req.loaded.signal.has_hdr)
		{
			df_image* sdr = df_sdr_rendition(source, &task->req.loaded.signal.hdr, true);
			df_image_release(source);
			source = sdr;
		}
		else if (task->req.loaded.signal.profile.count > 0)
		{
			const dd_view_u8 prof = df_array_bytes(&task->req.loaded.signal.profile);
			const df_image* mapped = df_profile_rendition(source, prof, true);
			df_image_release(source);
			source = mapped;
		}
	}

	task->source = source;
	task->failure = df_edit_preview_failure(source, &task->req.loaded, task->req.dimensions);

	/* Refused, the decode is released: the view keeps the preview it has. */
	(void)df_ui_post_owned(edit_preview_decode_ui, task, edit_preview_decode_release);
}

static void edit_start_preview_decode(const df_edit_preview_decode_req* req)
{
	df_edit_preview_decode_task* task = (df_edit_preview_decode_task*)dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		return;
	}
	memset(task, 0, sizeof *task);
	df_file_load_result_init(&task->req.loaded);
	df_file_load_result_copy(&task->req.loaded, &req->loaded);
	task->req.dimensions = req->dimensions;
	task->req.display_generation = req->display_generation;
	task->req.preview_generation = req->preview_generation;

	g_edit.preview_decode_in_flight = true;
	g_edit.preview_request_dimensions = req->dimensions;
	if (df_async_post_owned(DF_QUEUE_RENDER, edit_preview_decode_worker, task, edit_preview_decode_release) != DD_OK)
	{
		g_edit.preview_decode_in_flight = false;
		g_edit.preview_request_dimensions = (ld_size){0, 0};
	}
}

static void edit_queue_preview_decode(void)
{
	if (!df_edit_view_can_edit_pixels() || g_edit.extent.width <= 0 || g_edit.extent.height <= 0)
	{
		return;
	}
	const ld_size dims = draw_scale_dimensions_to_size(df_file_load_result_dimensions(&g_edit.loaded), g_edit.extent,
	                                                   true);
	if (dims.width <= 0 || dims.height <= 0)
	{
		return;
	}
	if (df_edit_preview_is_current(g_edit.preview_source, g_edit.preview_source_request, dims))
	{
		return;
	}
	if ((g_edit.preview_request_dimensions.width == dims.width &&
	     g_edit.preview_request_dimensions.height == dims.height) ||
	    (g_edit.preview_failed_request.width == dims.width && g_edit.preview_failed_request.height == dims.height))
	{
		return;
	}

	df_edit_preview_decode_req req;
	df_file_load_result_init(&req.loaded);
	df_file_load_result_copy(&req.loaded, &g_edit.loaded);
	req.dimensions = dims;
	req.display_generation = g_edit.display_generation;
	req.preview_generation = ++g_edit.preview_generation;

	const df_edit_request_coalescing_decision dec = df_decide_edit_request_coalescing(g_edit.preview_decode_in_flight);
	if (dec.remember_latest)
	{
		if (g_edit.has_pending_preview_decode)
		{
			df_file_load_result_free(&g_edit.pending_preview_decode.loaded);
		}
		g_edit.pending_preview_decode = req;
		g_edit.has_pending_preview_decode = true;
		return;
	}

	edit_start_preview_decode(&req);
	df_file_load_result_free(&req.loaded);
}

/* ---- Auto Adjust Workers ------------------------------------------------------------------------------------- */

typedef enum df_auto_adjust_kind
{
	DF_AUTO_ADJUST_COLOR = 0,
	DF_AUTO_ADJUST_STRAIGHTEN,
	DF_AUTO_ADJUST_DOCUMENT
} df_auto_adjust_kind;

typedef struct df_edit_auto_task
{
	df_auto_adjust_kind kind;
	df_file_load_result loaded;
	ld_size scale_hint;
	size_t display_generation;
	size_t edit_generation;
	ld_size source_dimensions;
	dd_orientation source_orientation;
	double current_straighten;
	double rotation_angle;
	bool found;
	df_auto_color_settings color;
	double detected_straighten;
	double persp_h;
	double persp_v;
	df_document_correction doc;
} df_edit_auto_task;

static void analyze_auto_straighten_task(df_edit_auto_task* task, const df_image* picture)
{
	if (picture == NULL || picture->pixels.width < 3 || picture->pixels.height < 3)
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 64 * 1024);
	dd_image_view view8 = df_image_view(picture);
	if (!draw_pixel_is_packed(view8.format))
	{
		size_t stride = 0;
		size_t bytes = 0;
		if (!draw_surface_layout(DD_PIXEL_BGRA8, view8.width, view8.height, &stride, &bytes))
		{
			dd_arena_free(&scratch);
			return;
		}
		uint8_t* buf = (uint8_t*)dd_arena_alloc(&scratch, bytes, 16);
		dd_image_slice dst8;
		if (buf == NULL ||
		    draw_surface_make((dd_slice_u8){buf, bytes}, DD_PIXEL_BGRA8, view8.width, view8.height, &dst8) != DD_OK ||
		    draw_surface_to_8_bit(view8, dst8) != DD_OK)
		{
			dd_arena_free(&scratch);
			return;
		}
		view8 = dd_image_slice_view(dst8);
	}

	const int32_t width = view8.width;
	const int32_t height = view8.height;
	const size_t pixel_count = (size_t)width * (size_t)height;
	float* gray = (float*)dd_arena_alloc(&scratch, pixel_count * sizeof(float), _Alignof(float));
	if (gray == NULL)
	{
		dd_arena_free(&scratch);
		return;
	}

	for (int32_t y = 0; y < height; ++y)
	{
		const uint8_t* row = view8.pixels + (size_t)y * (size_t)view8.stride;
		for (int32_t x = 0; x < width; ++x)
		{
			gray[(size_t)y * (size_t)width + (size_t)x] = (float)packed_luma_bgra(row + (size_t)x * 4);
		}
	}

	float max_grad = 0.0f;
	for (int32_t y = 1; y < height - 1; ++y)
	{
		for (int32_t x = 1; x < width - 1; ++x)
		{
			const float tl = gray[(size_t)(y - 1) * (size_t)width + (size_t)(x - 1)];
			const float tc = gray[(size_t)(y - 1) * (size_t)width + (size_t)x];
			const float tr = gray[(size_t)(y - 1) * (size_t)width + (size_t)(x + 1)];
			const float ml = gray[(size_t)y * (size_t)width + (size_t)(x - 1)];
			const float mr = gray[(size_t)y * (size_t)width + (size_t)(x + 1)];
			const float bl = gray[(size_t)(y + 1) * (size_t)width + (size_t)(x - 1)];
			const float bc = gray[(size_t)(y + 1) * (size_t)width + (size_t)x];
			const float br = gray[(size_t)(y + 1) * (size_t)width + (size_t)(x + 1)];
			const float gx = -tl - 2.0f * ml - bl + tr + 2.0f * mr + br;
			const float gy = -tl - 2.0f * tc - tr + bl + 2.0f * bc + br;
			const float mag = hypotf(gx, gy);
			if (mag > max_grad)
			{
				max_grad = mag;
			}
		}
	}
	if (max_grad < 0.02f)
	{
		dd_arena_free(&scratch);
		return;
	}

	typedef struct df_edge_sample
	{
		double angle;
		double position;
		double weight;
		bool horizontal;
	} df_edge_sample;

	const double half_pi = DF_EDIT_PI / 2.0;
	const double max_axis_angle = 25.0 * DF_EDIT_PI / 180.0;
	const float grad_thresh = fmaxf(0.08f, max_grad * 0.10f);
	df_edge_sample* samples = (df_edge_sample*)dd_arena_alloc(&scratch, pixel_count * sizeof(df_edge_sample),
	                                                          _Alignof(df_edge_sample));
	if (samples == NULL)
	{
		dd_arena_free(&scratch);
		return;
	}

	size_t sample_count = 0;
	for (int32_t y = 1; y < height - 1; ++y)
	{
		for (int32_t x = 1; x < width - 1; ++x)
		{
			const float tl = gray[(size_t)(y - 1) * (size_t)width + (size_t)(x - 1)];
			const float tc = gray[(size_t)(y - 1) * (size_t)width + (size_t)x];
			const float tr = gray[(size_t)(y - 1) * (size_t)width + (size_t)(x + 1)];
			const float ml = gray[(size_t)y * (size_t)width + (size_t)(x - 1)];
			const float mr = gray[(size_t)y * (size_t)width + (size_t)(x + 1)];
			const float bl = gray[(size_t)(y + 1) * (size_t)width + (size_t)(x - 1)];
			const float bc = gray[(size_t)(y + 1) * (size_t)width + (size_t)x];
			const float br = gray[(size_t)(y + 1) * (size_t)width + (size_t)(x + 1)];
			const float gx = -tl - 2.0f * ml - bl + tr + 2.0f * mr + br;
			const float gy = -tl - 2.0f * tc - tr + bl + 2.0f * bc + br;
			const float mag = hypotf(gx, gy);
			if (mag < grad_thresh)
			{
				continue;
			}
			const double tangent = atan2((double)gy, (double)gx) + half_pi;
			const double axis_angle = fmod(tangent + DF_EDIT_PI, DF_EDIT_PI);
			const bool horizontal = axis_angle < DF_EDIT_PI / 4.0 || axis_angle > 3.0 * DF_EDIT_PI / 4.0;
			const double residual = remainder(tangent, half_pi);
			if (fabs(residual) > max_axis_angle)
			{
				continue;
			}
			samples[sample_count].angle = residual;
			samples[sample_count].position = horizontal ? ((double)y + 0.5) / (double)height - 0.5
			                                            : ((double)x + 0.5) / (double)width - 0.5;
			samples[sample_count].weight = (double)mag;
			samples[sample_count].horizontal = horizontal;
			++sample_count;
		}
	}

	if (sample_count < 100)
	{
		dd_arena_free(&scratch);
		return;
	}

	const double inlier_angle = 12.0 * DF_EDIT_PI / 180.0;
	double h_angle = 0.0;
	double h_weight = 0.0;
	double h_total = 0.0;
	double v_angle = 0.0;
	double v_weight = 0.0;
	double v_total = 0.0;

	for (int32_t pass = 0; pass < 2; ++pass)
	{
		const bool horiz = (pass == 0);
		double init_sum = 0.0;
		double init_w = 0.0;
		for (size_t i = 0; i < sample_count; ++i)
		{
			if (samples[i].horizontal == horiz)
			{
				init_sum += samples[i].angle * samples[i].weight;
				init_w += samples[i].weight;
			}
		}
		if (init_w > 0.0)
		{
			const double init = init_sum / init_w;
			double a_sum = 0.0;
			double w_sum = 0.0;
			for (size_t i = 0; i < sample_count; ++i)
			{
				if (samples[i].horizontal == horiz && fabs(samples[i].angle - init) <= inlier_angle)
				{
					a_sum += samples[i].angle * samples[i].weight;
					w_sum += samples[i].weight;
				}
			}
			if (horiz)
			{
				h_angle = w_sum > 0.0 ? a_sum / w_sum : 0.0;
				h_weight = w_sum;
				h_total = init_w;
			}
			else
			{
				v_angle = w_sum > 0.0 ? a_sum / w_sum : 0.0;
				v_weight = w_sum;
				v_total = init_w;
			}
		}
	}

	if (h_weight <= 0.0 && v_weight <= 0.0)
	{
		dd_arena_free(&scratch);
		return;
	}

	const bool use_horizontal = h_weight >= v_weight;
	const double winning_weight = use_horizontal ? h_weight : v_weight;
	const double available_weight = use_horizontal ? h_total : v_total;
	if (available_weight <= 0.0 || winning_weight / available_weight < 0.65)
	{
		dd_arena_free(&scratch);
		return;
	}

	const double detected_angle = use_horizontal ? h_angle : v_angle;
	const double straighten_corr = df_clamp_f64(detected_angle * 180.0 / DF_EDIT_PI, -15.0, 15.0);
	const double detected_straighten = df_clamp_f64(straighten_corr, -45.0, 45.0);

	double slopes[2] = {0.0, 0.0};
	for (int32_t pass = 0; pass < 2; ++pass)
	{
		const bool horiz = (pass == 0);
		const double base_angle = horiz ? h_angle : v_angle;
		double bin_sum[10];
		double bin_w[10];
		memset(bin_sum, 0, sizeof bin_sum);
		memset(bin_w, 0, sizeof bin_w);
		for (size_t i = 0; i < sample_count; ++i)
		{
			if (samples[i].horizontal == horiz && fabs(samples[i].angle - base_angle) <= inlier_angle)
			{
				const int32_t bin = df_clamp_i32((int32_t)((samples[i].position + 0.5) * 10.0), 0, 9);
				bin_sum[bin] += samples[i].angle * samples[i].weight;
				bin_w[bin] += samples[i].weight;
			}
		}
		double num = 0.0;
		double den = 0.0;
		int32_t pop = 0;
		int32_t first_b = 10;
		int32_t last_b = -1;
		for (int32_t b = 0; b < 10; ++b)
		{
			if (bin_w[b] > 0.0)
			{
				const double pos = ((double)b + 0.5) / 10.0 - 0.5;
				const double ang = bin_sum[b] / bin_w[b];
				num += pos * (ang - base_angle);
				den += pos * pos;
				++pop;
				first_b = df_min_i32(first_b, b);
				last_b = df_max_i32(last_b, b);
			}
		}
		if (pop >= 5 && last_b - first_b >= 6 && den > 0.1)
		{
			slopes[pass] = num / den;
		}
	}

	const double src_h = df_clamp_f64(-slopes[0], -0.4, 0.4);
	const double src_v = df_clamp_f64(slopes[1], -0.4, 0.4);
	const double target_rot = task->rotation_angle - task->current_straighten + detected_straighten;
	const double disp_ang = (-target_rot) * DF_EDIT_PI / 180.0;
	const double s = sin(disp_ang);
	const double c = cos(disp_ang);

	task->detected_straighten = detected_straighten;
	task->persp_h = src_h * c + src_v * s;
	task->persp_v = -src_h * s + src_v * c;
	task->found = true;

	dd_arena_free(&scratch);
}

static void edit_auto_adjust_release(void* block)
{
	df_edit_auto_task* task = (df_edit_auto_task*)block;
	df_file_load_result_free(&task->loaded);
	dd_free(df_alloc(), task, sizeof *task);
}

static void edit_auto_adjust_ui(void* block)
{
	df_edit_auto_task* task = (df_edit_auto_task*)block;

	if (df_should_accept_edit_analysis(g_edit.display_generation, task->display_generation, g_edit.edit_generation,
	                                   task->edit_generation))
	{
		if (!task->found)
		{
			dd_string title = df_tt(DF_T_COMMAND_AUTO_COLOR);
			switch (task->kind)
			{
			case DF_AUTO_ADJUST_COLOR: title = df_tt(DF_T_COMMAND_AUTO_COLOR); break;
			case DF_AUTO_ADJUST_STRAIGHTEN: title = df_tt(DF_T_COMMAND_AUTO_STRAIGHTEN); break;
			case DF_AUTO_ADJUST_DOCUMENT: title = df_tt(DF_T_COMMAND_AUTO_DOCUMENT); break;
			}
			df_dialog_message(DF_ICON_QUESTION, title, df_tt(DF_T_NOTHING_FOUND1), NULL, NULL);
		}
		else
		{
			df_edit_view_state* es = edit_es();
			switch (task->kind)
			{
			case DF_AUTO_ADJUST_COLOR:
				es->brightness = task->color.brightness;
				es->contrast = task->color.contrast;
				es->darks = task->color.darks;
				es->lights = task->color.lights;
				es->midtones = task->color.midtones;
				es->vibrance = task->color.vibrance;
				es->saturation = 0.0;
				es->temperature = task->color.temperature;
				es->tint = task->color.tint;
				break;
			case DF_AUTO_ADJUST_STRAIGHTEN:
				es->straighten = task->detected_straighten;
				es->perspective_horizontal = task->persp_h;
				es->perspective_vertical = task->persp_v;
				break;
			case DF_AUTO_ADJUST_DOCUMENT:
				es->edits.crop = task->doc.crop;
				es->straighten = task->doc.straighten;
				es->perspective_horizontal = task->doc.perspective_horizontal;
				es->perspective_vertical = task->doc.perspective_vertical;
				break;
			}
			edit_populate_controls();
			edit_changed();
		}
	}

	edit_auto_adjust_release(task);
}

static void edit_auto_adjust_worker(void* block)
{
	df_edit_auto_task* task = (df_edit_auto_task*)block;

	const df_image* surface = df_file_load_result_to_surface(&task->loaded, task->scale_hint, false, NULL, 0,
	                                                         DF_DECODE_INTENT_DISPLAY);
	if (surface != NULL)
	{
		switch (task->kind)
		{
		case DF_AUTO_ADJUST_COLOR: task->found = df_analyze_auto_color(surface, &task->color); break;
		case DF_AUTO_ADJUST_STRAIGHTEN: analyze_auto_straighten_task(task, surface); break;
		case DF_AUTO_ADJUST_DOCUMENT:
		{
			const df_document_detection_result det = df_detect_document(surface, task->source_dimensions);
			if (df_document_detection_result_valid(&det))
			{
				task->doc = df_fit_document_correction(det.corners, task->source_dimensions, task->source_orientation);
				task->found = df_document_correction_valid(&task->doc);
			}
			break;
		}
		}
		df_image_release(surface);
	}

	/* Refused, the analysis is released: no adjustment is applied. */
	(void)df_ui_post_owned(edit_auto_adjust_ui, task, edit_auto_adjust_release);
}

static void edit_queue_auto_adjust(df_auto_adjust_kind kind, int32_t max_dim)
{
	if (!df_edit_view_can_edit_pixels())
	{
		return;
	}
	df_edit_auto_task* task = (df_edit_auto_task*)dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		return;
	}
	memset(task, 0, sizeof *task);
	task->kind = kind;
	df_file_load_result_init(&task->loaded);
	df_file_load_result_copy(&task->loaded, &g_edit.loaded);
	task->source_dimensions = df_file_load_result_dimensions(&g_edit.loaded);
	task->source_orientation = df_file_load_result_orientation(&g_edit.loaded);
	task->scale_hint = draw_scale_dimensions_to_square(task->source_dimensions, max_dim, true);
	task->display_generation = g_edit.display_generation;
	task->edit_generation = g_edit.edit_generation;
	task->current_straighten = df_edit_view_state_calc_straighten(df_quadd_angle(edit_es()->edits.crop));
	task->rotation_angle = df_image_edits_rotation_angle(&edit_es()->edits);

	/* Refused, no analysis runs: no adjustment is applied. */
	(void)df_async_post_owned(DF_QUEUE_RENDER, edit_auto_adjust_worker, task, edit_auto_adjust_release);
}

/* ---- Save Workers & Dialog Flow ------------------------------------------------------------------------------ */

typedef struct df_edit_save_task
{
	bool is_av;
	bool in_place;
	df_edit_source_revision source_revision;
	char src_path[DF_PATH_CAP];
	char dst_path[DF_PATH_CAP];
	char xmp_name[DF_NAME_CAP];
	df_edit_save_action next_action;
	size_t display_generation;
	size_t edit_generation;
	size_t save_generation;
	df_metadata_edits metadata_edits;
	df_image_edits photo_edits;
	df_av_edits av_edits;
	df_file_encode_params encode_params;
	bool create_originals;
	/* Taken on the UI thread as the save starts: the worker reads no view state. */
	df_index_state* item_index;
	bool has_scan_request;
	df_item_scan_request scan_request;
	df_rescan_spec rescan;
	bool force_scan;
	uint32_t cancel_gen;
	/* The display lets the file go while it is written: begun as the save starts, ended once its result is shown,
	   or by the release when it never is. */
	df_detach_file_handles detach;
	bool detached;
	df_file_update_result result;
} df_edit_save_task;

static void edit_finish_action(df_edit_save_action action, dd_string saved_path)
{
	df_view_state* vs = edit_vs();
	switch (action)
	{
	case DF_EDIT_SAVE_ACTION_NONE: break;
	case DF_EDIT_SAVE_ACTION_CURRENT:
		if (!dd_string_eq(saved_path, g_edit.path))
		{
			df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
			df_view_state_open_file(vs, saved_path);
		}
		else
		{
			edit_display_changed(vs);
		}
		break;
	case DF_EDIT_SAVE_ACTION_AS:
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		df_view_state_open_file(vs, saved_path);
		break;
	case DF_EDIT_SAVE_ACTION_CLOSE:
	{
		const bool saved_copy = !dd_string_eq(saved_path, g_edit.path);
		edit_es()->original_edits = edit_es()->edits;
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		if (saved_copy)
		{
			df_view_state_open_file(vs, saved_path);
		}
		break;
	}
	case DF_EDIT_SAVE_ACTION_NEXT:
	case DF_EDIT_SAVE_ACTION_PREV:
	{
		const bool forward = (action == DF_EDIT_SAVE_ACTION_NEXT);
		df_item* next = NULL;
		/* Walk listing items for next editable item */
		const size_t count = vs->listing.items.count;
		if (count > 0)
		{
			size_t cur = 0;
			for (size_t i = 0; i < count; ++i)
			{
				const df_item* it = (const df_item*)df_array_at(&vs->listing.items, i);
				if (it->key == vs->focus_key)
				{
					cur = i;
					break;
				}
			}
			for (size_t step = 1; step < count; ++step)
			{
				const size_t idx = forward ? (cur + step) % count : (cur + count - (step % count)) % count;
				df_item* cand = (df_item*)df_array_at(&vs->listing.items, idx);
				if (df_can_edit_in_edit_view(cand))
				{
					next = cand;
					break;
				}
			}
		}
		if (next != NULL)
		{
			df_view_state_select_item(vs, next->key, false, false, false);
		}
		break;
	}
	case DF_EDIT_SAVE_ACTION_EXIT:
		edit_es()->original_edits = edit_es()->edits;
		df_view_state_set_view_mode(vs, DF_VIEW_TYPE_ITEMS);
		break;
	case DF_EDIT_SAVE_ACTION_SELECT_ITEM:
		if (g_edit.has_pending_select_item)
		{
			g_edit.has_pending_select_item = false;
			df_view_state_select_item(vs, g_edit.pending_select_item_key, false, false, false);
		}
		break;
	}
}

static void edit_save_end_detach(df_edit_save_task* task)
{
	if (task->detached)
	{
		task->detached = false;
		df_detach_file_handles_end(&task->detach);
	}
}

static void edit_save_release(void* block)
{
	df_edit_save_task* task = (df_edit_save_task*)block;
	edit_save_end_detach(task);
	df_metadata_edits_free(&task->metadata_edits);
	df_file_update_result_free(&task->result);
	dd_free(df_alloc(), task, sizeof *task);
}

/* The saved item, rescanned for its thumbnail while it is still listed under the path it was saved to. */
static void edit_save_scan_item(const df_edit_save_task* task, const df_view_state* vs)
{
	const df_item* item = df_listing_find(&vs->listing, task->scan_request.item_key);
	char buf[DF_PATH_CAP];
	if (item == NULL || !df_text_ieq(df_item_path(item, dd_slice_of(buf, sizeof buf)), task->scan_request.path))
	{
		return;
	}
	df_item_set items;
	df_item_set_init(&items);
	if (df_item_set_add(&items, item) == DD_OK)
	{
		df_index_state_queue_scan_modified_items(task->item_index, &items, task->force_scan);
	}
	df_item_set_free(&items);
}

static bool edit_save_owner_is_current(const df_view_state* vs, size_t display_generation, size_t edit_generation)
{
	return vs->view_mode == DF_VIEW_TYPE_EDIT && g_edit.display_generation == display_generation &&
	       g_edit.edit_generation == edit_generation;
}

static void edit_save_ui(void* block)
{
	df_edit_save_task* task = (df_edit_save_task*)block;

	if (g_edit.saving_count > 0)
	{
		--g_edit.saving_count;
		if (g_edit.saving_count == 0)
		{
			df_dialog_status_close();
		}
	}

	const bool success = df_file_op_result_success(&task->result.op);
	const dd_string dst_path = df_cs(task->dst_path);
	df_view_state* vs = edit_vs();

	if (success && task->in_place)
	{
		if (!task->is_av)
		{
			/* The writer's own pixels, so the display never reads back what it just saved. */
			df_view_state_publish_written_image(vs, dst_path, &task->result.loaded, task->result.op.modified);
		}
		if (task->has_scan_request && task->item_index != NULL)
		{
			edit_save_scan_item(task, vs);
		}
	}
	if (success && task->is_av && task->result.display_handle.native != 0)
	{
		/* Handed to the reopen before the display is let go, so playing again reads the bytes just written. */
		df_view_state_publish_written_handle(vs, dst_path, task->result.display_handle);
		task->result.display_handle = (sys_file){0}; /* moved out: the release skips it */
	}
	edit_save_end_detach(task);

	if (success)
	{
		const dd_string paths[1] = {df_intern(dst_path)};
		df_view_state_record_change(vs, DF_ICON_EDIT, df_tt(DF_T_COMMAND_EDIT), (dd_view_string){paths, 1});

		const bool current = task->save_generation == g_edit.save_generation &&
		                     edit_save_owner_is_current(vs, task->display_generation, task->edit_generation);
		if (current && task->is_av && dd_string_eq(g_edit.path, dst_path))
		{
			df_edit_view_state_clear_av(edit_es());
			edit_clear_av_undo();
			edit_av_changed(DF_AV_CHANGE_LAYOUT);
			edit_queue_av_plan();
		}

		if (task->is_av && (task->result.repair_skipped > 0 || task->result.repair_ended_at >= 0.0))
		{
			char report[DF_MESSAGE_CAP];
			const dd_string msg = df_edit_repair_report(task->result.repair_skipped, task->result.repair_ended_at,
			                                            dd_slice_of(report, sizeof report));
			df_dialog_message(DF_ICON_REPAIR, df_cs("Diffractor"), msg, NULL, NULL);
		}

		if (current)
		{
			edit_finish_action(task->next_action, dst_path);
		}
	}
	else if (task->is_av && task->result.repair_needs_backup)
	{
		df_dialog_message(DF_ICON_ERROR, df_cs("Diffractor"), df_tt(DF_T_EDIT_REPAIR_NEEDS_BACKUP), NULL, NULL);
	}
	else if (task->result.op.code != DF_FILE_OP_CANCELLED)
	{
		char msg[DF_MESSAGE_CAP];
		if (task->result.op.error_message[0] != 0)
		{
			df_text_copy(dd_slice_of(msg, sizeof msg), df_cs(task->result.op.error_message));
		}
		else
		{
			df_format1(df_tt(DF_T_ERROR_CREATE_FILE_FAILED_FMT), dst_path, dd_slice_of(msg, sizeof msg));
		}
		df_dialog_message(DF_ICON_ERROR, df_cs("Diffractor"), df_cs(msg), NULL, NULL);
	}

	edit_save_release(task);
}

static void edit_save_worker(void* block)
{
	df_edit_save_task* task = (df_edit_save_task*)block;

	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		task->result.op.code = DF_FILE_OP_FAILED;
	}
	else
	{
		const dd_string src = df_cs(task->src_path);
		const dd_string dst = df_cs(task->dst_path);
		const dd_string xmp = df_cs(task->xmp_name);
		const df_rescan_spec* rescan = task->in_place ? &task->rescan : NULL;
		const df_file_update_publish publish = {.fail_if_exists = !task->in_place,
		                                        .require_unchanged_destination = task->in_place,
		                                        .destination_attributes = task->source_revision.attributes,
		                                        .source = &task->source_revision,
		                                        .cancel = &g_edit_save_cancel,
		                                        .cancel_gen = task->cancel_gen};

		if (task->is_av)
		{
			task->result = df_files_update_av(&ff, src, dst, &task->av_edits, &task->metadata_edits,
			                                  task->create_originals, xmp, df_cs(""), rescan, &publish);
		}
		else
		{
			task->result = df_files_update(&ff, src, dst, &task->metadata_edits, &task->photo_edits,
			                               &task->encode_params, task->create_originals, xmp, df_cs(""), rescan,
			                               &publish);
		}

		if (df_file_op_result_success(&task->result.op) && task->item_index != NULL)
		{
			if (!task->in_place)
			{
				df_index_state_queue_scan_folder(task->item_index, sys_path_folder(dst));
			}
			else if (task->has_scan_request)
			{
				task->force_scan = df_index_state_apply_write_scan(task->item_index, &task->scan_request, &task->result,
				                                                   false);
			}
		}

		df_files_free(&ff);
	}

	/* Refused, the result is released, letting the file go: no window is open to report the save. */
	(void)df_ui_post_owned(edit_save_ui, task, edit_save_release);
}

static void edit_on_save_cancel(void* ctx, uint32_t button)
{
	(void)ctx;
	(void)button;
	df_cancel_begin(&g_edit_save_cancel);
}

static void edit_save_internal(dd_string src_path, dd_string dst_path, dd_string xmp_name,
                               df_edit_save_action next_action)
{
	if (g_edit.saving_count != 0)
	{
		return;
	}
	g_edit.picker_token = 0;
	df_edit_save_task* task = (df_edit_save_task*)dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		df_log(df_cs("Edit save"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(task, 0, sizeof *task);
	df_file_update_result_init(&task->result);
	df_path_copy(dd_slice_of(task->src_path, sizeof task->src_path), src_path);
	df_path_copy(dd_slice_of(task->dst_path, sizeof task->dst_path), dst_path);
	df_text_copy(dd_slice_of(task->xmp_name, sizeof task->xmp_name), xmp_name);
	task->next_action = next_action;
	task->display_generation = g_edit.display_generation;
	task->edit_generation = g_edit.edit_generation;
	task->save_generation = ++g_edit.save_generation;
	task->is_av = df_edit_view_edits_av();
	task->in_place = dd_string_eq(src_path, dst_path);
	task->source_revision = g_edit.source_revision;
	task->cancel_gen = df_cancel_current(&g_edit_save_cancel);
	task->create_originals = df_setting()->create_originals;

	df_view_state* vs = edit_vs();
	task->item_index = vs->item_index;
	df_detach_file_handles_begin(&task->detach, vs);
	task->detached = true;

	const df_item* edited = df_view_state_edit_item(vs);
	if (edited != NULL)
	{
		/* A player reopening what was saved in place plays from the handle that wrote it. */
		const bool want_handle = task->is_av && task->in_place &&
		                         dd_string_eq(dst_path, df_view_state_detached_display_av_path(vs));
		task->scan_request = df_index_state_make_scan_request(edited, true);
		task->has_scan_request = true;
		task->rescan = df_index_state_make_rescan_spec(&task->scan_request, xmp_name, !task->is_av, want_handle);
	}

	if (task->is_av)
	{
		df_metadata_edits_init(&task->metadata_edits);
		task->av_edits = edit_av_draft();
		task->av_edits.index_first = df_setting()->media_index_first && edit_av_plan_for(dst_path)->can_index_first;
		task->av_edits.repair = df_setting()->media_repair;
		const df_item_metadata* md = edited != NULL ? df_item_metadata_of(edited) : NULL;
		if (md != NULL)
		{
			if (md->rating != 0)
			{
				task->metadata_edits.has_rating = true;
				task->metadata_edits.rating = md->rating;
			}
			if (df_interned_text(md->tags).len > 0)
			{
				df_tag_set_parse(&task->metadata_edits.add_tags, df_interned_text(md->tags));
			}
		}
	}
	else
	{
		const bool has_px = df_edit_view_state_has_pixel_changes(edit_es());
		df_edit_view_state_save_metadata_edits(&task->metadata_edits, has_px,
		                                       df_file_load_result_orientation(&g_edit.loaded));
		if (has_px)
		{
			task->photo_edits = edit_es()->edits;
		}
		else
		{
			df_image_edits_init(&task->photo_edits);
		}
		task->encode_params = df_make_file_encode_params();
		task->create_originals = df_setting()->create_originals &&
		                         df_image_edits_has_changes(&task->photo_edits,
		                                                    df_file_load_result_dimensions(&g_edit.loaded));
	}

	char status_text[DF_LINE_CAP];
	df_format1(df_tt(DF_T_SAVING_FILE_NAME), sys_path_file_name(dst_path),
	           dd_slice_of(status_text, sizeof status_text));
	++g_edit.saving_count;
	df_dialog_status_show(DF_ICON_SAVE, df_cs(status_text), task->is_av, task->is_av ? edit_on_save_cancel : NULL,
	                      NULL);

	/* Refused, the release lets the file go again. */
	const dd_status posted = df_async_post_owned(DF_QUEUE_WORK, edit_save_worker, task, edit_save_release);
	if (posted != DD_OK)
	{
		df_log(df_cs("Edit save"), dd_status_name(posted));
		--g_edit.saving_count;
		if (g_edit.saving_count == 0)
		{
			df_dialog_status_close();
		}
	}
}

static bool edit_path_exists(void* ctx, dd_string path)
{
	(void)ctx;
	sys_file_info info;
	return sys_path_info(path, &info, NULL) == DD_OK;
}

static void edit_set_pending_save(df_edit_save_action action)
{
	g_edit.picker_token = 0;
	g_edit.pending_action = action;
	g_edit.pending_display_generation = g_edit.display_generation;
	g_edit.pending_edit_generation = g_edit.edit_generation;
}

static bool edit_can_continue_pending_save(void)
{
	return g_edit.saving_count == 0 &&
	       edit_save_owner_is_current(edit_vs(), g_edit.pending_display_generation, g_edit.pending_edit_generation);
}

static void edit_show_save_picker(const pf_file_dialog* dialog)
{
	const dd_status status = pf_file_dialog_show(dialog);
	if (status != DD_OK)
	{
		df_log(df_cs("Edit save chooser"), dd_status_name(status));
	}
}

static void edit_start_save_as_dialog(df_edit_save_action after_select, dd_string suggested_path)
{
	edit_set_pending_save(after_select);
	pf_file_dialog dlg;
	memset(&dlg, 0, sizeof dlg);
	dlg.kind = PF_DIALOG_SAVE;
	dlg.window = DF_WINDOW_MAIN;
	dlg.view = &g_edit.picture.view;
	g_edit.picker_token = ++g_edit_picker_sequence;
	dlg.token = g_edit.picker_token;
	dlg.generation = g_edit.picture.view.generation;
	dlg.folder = sys_path_folder(suggested_path);
	dlg.name = sys_path_file_name(suggested_path);

	if (df_edit_view_edits_av())
	{
		pf_file_filter av_filters[2];
		char pat_bufs[2][128];
		const size_t n = df_edit_save_filters(g_edit.path, g_edit.av_mp4_plan.can_edit, av_filters, pat_bufs);
		if (n == 0)
		{
			return;
		}
		dlg.filters.p = av_filters;
		dlg.filters.len = n;
		edit_show_save_picker(&dlg);
		return;
	}

	pf_file_filter pic_filters[5];
	dlg.filters = df_files_picture_save_filters(pic_filters);
	edit_show_save_picker(&dlg);
}

static void edit_on_loss_confirm(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_OK && edit_can_continue_pending_save())
	{
		edit_save_internal(g_edit.path, df_cs(g_edit.pending_dst_path), g_edit.xmp_name, g_edit.pending_action);
	}
}

static void edit_on_copy_confirm(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK || !edit_can_continue_pending_save())
	{
		return;
	}
	char suggested[DF_PATH_CAP];
	const bool as_avif = df_edit_offers_avif(g_edit.path, &g_edit.loaded);
	const dd_string sug = df_edit_save_suggestion(g_edit.path, edit_path_exists, NULL, as_avif,
	                                              dd_slice_of(suggested, sizeof suggested));
	edit_start_save_as_dialog(g_edit.pending_action, sug);
}

static bool edit_check_path(char path_buf[DF_PATH_CAP], df_edit_save_action after_select)
{
	const dd_string path = df_cs(path_buf);
	if (path.len == 0 || sys_path_file_name(path).len == 0)
	{
		char msg[DF_LINE_CAP];
		df_format_invalid_name_message(sys_path_file_name(path), dd_slice_of(msg, sizeof msg));
		df_dialog_message(DF_ICON_ERROR, df_cs("Diffractor"), df_cs(msg), NULL, NULL);
		return false;
	}

	if (df_edit_view_edits_av())
	{
		if (df_av_edit_muxer(sys_path_extension(g_edit.path)).len == 0 && dd_string_eq(path, g_edit.path))
		{
			char sug[DF_PATH_CAP];
			const dd_string s = df_edit_save_suggestion(g_edit.path, edit_path_exists, NULL, false,
			                                            dd_slice_of(sug, sizeof sug));
			edit_start_save_as_dialog(after_select, s);
			return false;
		}
		if (!edit_saves_av_as(path))
		{
			df_dialog_message(DF_ICON_ERROR, df_cs("Diffractor"), df_tt(DF_T_EDIT_AV_SAME_FORMAT), NULL, NULL);
			return false;
		}
	}

	if (df_edit_view_is_photo())
	{
		const df_edit_view_state* es = edit_es();
		const ld_size dims = df_file_load_result_dimensions(&g_edit.loaded);
		const bool over_itself = dd_string_eq(path, g_edit.path);
		const bool writes = over_itself ? df_files_saves_in_place(path, &es->edits, dims) : df_files_can_save(path);
		const bool keeps_original = over_itself && g_edit.loaded.signal.tone_mapped &&
		                            df_edit_view_state_has_pixel_changes(es) &&
		                            !df_files_turns_in_place(path, &es->edits, dims);

		if (df_edit_view_state_has_pixel_changes(es) && (!writes || keeps_original))
		{
			const bool as_avif = df_edit_offers_avif(g_edit.path, &g_edit.loaded);
			char msg[DF_LINE_CAP];
			dd_string message;
			dd_string ok_btn;
			if (keeps_original)
			{
				message = df_tt(DF_T_EDIT_HDR_COPY);
				ok_btn = df_tt(DF_T_BUTTON_SAVE_COPY);
			}
			else if (as_avif)
			{
				message = df_format1(df_tt(DF_T_SAVE_AS_AVIF_FMT), sys_path_extension(path),
				                     dd_slice_of(msg, sizeof msg));
				ok_btn = df_tt(DF_T_BUTTON_SAVE_AS_AVIF);
			}
			else
			{
				message = df_format1(df_tt(DF_T_SAVE_AS_JPEG_FMT), sys_path_extension(path),
				                     dd_slice_of(msg, sizeof msg));
				ok_btn = df_tt(DF_T_BUTTON_SAVE_AS_JPEG);
			}
			edit_set_pending_save(after_select);
			df_dialog_confirm(DF_ICON_SAVE, df_tt(DF_T_SAVE_CHANGES), message, ok_btn, edit_on_copy_confirm, NULL);
			return false;
		}

		const bool repacks = df_encoded_image_is_jpeg(g_edit.loaded.i) && df_setting()->jxl_lossless &&
		                     df_image_edits_is_no_loss(&es->edits, dims);
		char loss[DF_LINE_CAP];
		const dd_string loss_msg = df_edit_save_loss(&g_edit.loaded.signal, path, repacks,
		                                             dd_slice_of(loss, sizeof loss));
		if (loss_msg.len > 0)
		{
			edit_set_pending_save(after_select);
			df_path_copy(dd_slice_of(g_edit.pending_dst_path, sizeof g_edit.pending_dst_path), path);
			df_dialog_confirm(DF_ICON_SAVE, df_tt(DF_T_SAVE_CHANGES), loss_msg, df_tt(DF_T_BUTTON_SAVE),
			                  edit_on_loss_confirm, NULL);
			return false;
		}
	}

	return true;
}

static void edit_on_unsaved_choice(void* ctx, uint32_t button)
{
	(void)ctx;
	if (!edit_can_continue_pending_save())
	{
		return;
	}
	const df_edit_save_action action = g_edit.pending_action;
	if (button == DF_DIALOG_YES)
	{
		char path_buf[DF_PATH_CAP];
		df_path_copy(dd_slice_of(path_buf, sizeof path_buf), g_edit.path);
		if (edit_check_path(path_buf, action))
		{
			edit_save_internal(g_edit.path, df_cs(path_buf), g_edit.xmp_name, action);
		}
	}
	else if (button == DF_DIALOG_NO)
	{
		if (action == DF_EDIT_SAVE_ACTION_EXIT)
		{
			df_image_edits_clear(&edit_es()->edits);
			df_edit_view_state_clear_av(edit_es());
			df_view_state_set_view_mode(edit_vs(), DF_VIEW_TYPE_ITEMS);
		}
		else
		{
			edit_finish_action(action, g_edit.path);
		}
	}
}

/* ---- Commands ------------------------------------------------------------------------------------------------ */

static void edit_save_current(df_edit_save_action action)
{
	if (!df_edit_view_can_edit_pixels() && !df_edit_view_edits_av())
	{
		return;
	}
	char path_buf[DF_PATH_CAP];
	df_path_copy(dd_slice_of(path_buf, sizeof path_buf), g_edit.path);
	if (edit_check_path(path_buf, action))
	{
		edit_save_internal(g_edit.path, df_cs(path_buf), g_edit.xmp_name, action);
	}
}

void df_edit_view_save_current(void)
{
	edit_save_current(DF_EDIT_SAVE_ACTION_CURRENT);
}

void df_edit_view_save_and_close(void)
{
	if (edit_vs()->view_mode == DF_VIEW_TYPE_EDIT && df_edit_view_has_changes())
	{
		edit_save_current(DF_EDIT_SAVE_ACTION_CLOSE);
	}
}

void df_edit_view_save_and_next(bool forward)
{
	const df_edit_save_action act = forward ? DF_EDIT_SAVE_ACTION_NEXT : DF_EDIT_SAVE_ACTION_PREV;
	if (df_edit_view_has_changes())
	{
		char path_buf[DF_PATH_CAP];
		df_path_copy(dd_slice_of(path_buf, sizeof path_buf), g_edit.path);
		if (edit_check_path(path_buf, act))
		{
			edit_save_internal(g_edit.path, df_cs(path_buf), g_edit.xmp_name, act);
		}
		return;
	}
	edit_finish_action(act, g_edit.path);
}

void df_edit_view_save_as(void)
{
	if (!df_edit_view_can_edit_pixels() && !df_edit_view_edits_av())
	{
		return;
	}
	char suggested[DF_PATH_CAP];
	const bool as_avif = df_edit_offers_avif(g_edit.path, &g_edit.loaded);
	const dd_string sug = df_edit_save_suggestion(g_edit.path, edit_path_exists, NULL, as_avif,
	                                              dd_slice_of(suggested, sizeof suggested));
	edit_start_save_as_dialog(DF_EDIT_SAVE_ACTION_AS, sug);
}

void df_edit_view_rotate_anticlockwise(void)
{
	df_edit_view_state* es = edit_es();
	if (df_edit_view_edits_av())
	{
		if (!g_edit.av_plan.can_rotate)
		{
			return;
		}
		edit_push_av_undo(edit_current_av_snapshot());
		es->quarter_turns = (es->quarter_turns + 3) % 4;
		edit_av_changed(DF_AV_CHANGE_LAYOUT);
		return;
	}
	if (!df_edit_view_can_edit_pixels())
	{
		return;
	}
	es->edits.crop = df_quadd_transform(es->edits.crop, DRAW_SIMPLE_ROT_270);
	const double h = es->perspective_horizontal;
	es->perspective_horizontal = es->perspective_vertical;
	es->perspective_vertical = -h;
	edit_populate_controls();
	edit_changed();
}

void df_edit_view_rotate_clockwise(void)
{
	df_edit_view_state* es = edit_es();
	if (df_edit_view_edits_av())
	{
		if (!g_edit.av_plan.can_rotate)
		{
			return;
		}
		edit_push_av_undo(edit_current_av_snapshot());
		es->quarter_turns = (es->quarter_turns + 1) % 4;
		edit_av_changed(DF_AV_CHANGE_LAYOUT);
		return;
	}
	if (!df_edit_view_can_edit_pixels())
	{
		return;
	}
	es->edits.crop = df_quadd_transform(es->edits.crop, DRAW_SIMPLE_ROT_90);
	const double h = es->perspective_horizontal;
	es->perspective_horizontal = -es->perspective_vertical;
	es->perspective_vertical = h;
	edit_populate_controls();
	edit_changed();
}

void df_edit_view_rotate_reset(void)
{
	df_edit_view_state* es = edit_es();
	if (df_edit_view_edits_av())
	{
		const df_av_draft_snapshot before = edit_current_av_snapshot();
		es->quarter_turns = 0;
		if (!av_draft_snapshot_eq(before, edit_current_av_snapshot()))
		{
			edit_push_av_undo(before);
		}
		edit_av_changed(DF_AV_CHANGE_LAYOUT);
		return;
	}
	if (!df_edit_view_can_edit_pixels())
	{
		return;
	}
	es->edits.crop = df_edit_view_state_initial_crop(df_file_load_result_dimensions(&g_edit.loaded),
	                                                 df_file_load_result_orientation(&g_edit.loaded));
	es->straighten = 0.0;
	es->perspective_horizontal = 0.0;
	es->perspective_vertical = 0.0;
	edit_populate_controls();
	edit_changed();
}

void df_edit_view_color_reset(void)
{
	if (!df_edit_view_can_edit_pixels())
	{
		return;
	}
	df_edit_view_state_color_reset(edit_es());
	edit_populate_controls();
	edit_changed();
}

void df_edit_view_auto_color(void)
{
	edit_queue_auto_adjust(DF_AUTO_ADJUST_COLOR, 512);
}

void df_edit_view_auto_straighten(void)
{
	edit_queue_auto_adjust(DF_AUTO_ADJUST_STRAIGHTEN, 768);
}

void df_edit_view_auto_document(void)
{
	edit_queue_auto_adjust(DF_AUTO_ADJUST_DOCUMENT, 768);
}

void df_edit_view_toggle_preview(void)
{
	df_edit_view_state* es = edit_es();
	es->preview_mode = !es->preview_mode;
	g_edit.drag_kind = DF_EDIT_DRAG_NONE;
	g_edit.comparing = false;
	g_edit.compare_val = 0.0f;
	g_edit.compare_target = 0.0f;
	edit_clear_crop_interaction_bounds();
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_VIEW_REDRAW);
	if (ui_view_shown(&g_edit.picture.view))
	{
		ui_update(&g_edit.picture.view, ID_EDIT_CANVAS);
	}
}

void df_edit_view_select_item(const df_item* item)
{
	if (item == NULL || item->key == edit_vs()->focus_key)
	{
		return;
	}
	if (!df_edit_view_has_changes())
	{
		df_view_state_select_item(edit_vs(), item->key, false, false, false);
		return;
	}
	g_edit.pending_select_item_key = item->key;
	g_edit.has_pending_select_item = true;
	edit_set_pending_save(DF_EDIT_SAVE_ACTION_SELECT_ITEM);
	char msg[DF_LINE_CAP];
	df_format1(df_tt(DF_T_HAS_CHANGES), sys_path_file_name(g_edit.path), dd_slice_of(msg, sizeof msg));
	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_tt(DF_T_CHANGES);
	spec.icon = DF_ICON_SAVE;
	spec.text = df_cs(msg);
	spec.buttons[0] = DF_DIALOG_YES;
	spec.buttons[1] = DF_DIALOG_NO;
	spec.buttons[2] = DF_DIALOG_CANCEL;
	spec.button_text[0] = df_tt(DF_T_BUTTON_SAVE);
	spec.button_text[1] = df_tt(DF_T_BUTTON_DONT_SAVE);
	spec.default_button = DF_DIALOG_YES;
	df_dialog_show(&spec, edit_on_unsaved_choice, NULL);
}

void df_edit_view_options_changed(void)
{
	edit_update_panel_visibility();
}

void df_edit_view_reset(void)
{
	edit_release_texture();
	df_image_release(g_edit.preview_source);
	g_edit.preview_source = NULL;
	df_image_release(g_edit.dialog_preview_source);
	g_edit.dialog_preview_source = NULL;
	df_file_load_result_free(&g_edit.loaded);
	df_av_edit_plan_free(&g_edit.av_plan);
	df_av_edit_plan_free(&g_edit.av_mp4_plan);
	df_array_free(&g_edit.histogram_samples);
	const ui_view view = g_edit.block.view;
	const ui_view picture = g_edit.picture.view;
	const uint32_t wants[4] = {g_edit.picture.canvas.wants, g_edit.block.histogram_canvas.wants,
	                           g_edit.picture.scrubber_canvas.wants, g_edit.picture.media_canvas.wants};
	memset(&g_edit, 0, sizeof g_edit);
	g_edit.block.view = (ui_view){.def = view.def, .count = view.count, .size = view.size, .name = view.name};
	g_edit.picture.view = (ui_view){.def = picture.def,
	                                .count = picture.count,
	                                .size = picture.size,
	                                .name = picture.name};
	g_edit.picture.canvas.wants = wants[0];
	g_edit.block.histogram_canvas.wants = wants[1];
	g_edit.picture.scrubber_canvas.wants = wants[2];
	g_edit.picture.media_canvas.wants = wants[3];
}

/* ---- Canvas Painting & Interaction --------------------------------------------------------------------------- */

static const df_edit_histogram* edit_get_histogram(void)
{
	if (!g_edit.has_histogram_counted || g_edit.histogram_counted_at != g_edit.edit_generation)
	{
		const draw_transform grade = edit_color_transform(&edit_es()->edits, &g_edit.grade_scratch);
		const df_edit_rgb_sample_view sv = {(const df_edit_rgb_sample*)g_edit.histogram_samples.p,
		                                    g_edit.histogram_samples.count};
		g_edit.histogram_counts = df_count_edit_histogram(sv, &grade);
		g_edit.histogram_counted_at = g_edit.edit_generation;
		g_edit.has_histogram_counted = true;
	}
	return &g_edit.histogram_counts;
}

static void edit_paint_histogram(const ui_paint_event* p)
{
	ui_theme theme;
	ui_theme_defaults(true, &theme);

	const float scale = p->scale;
	/* The canvas paints in the layer's pixels; hist_plot and hist_track stay in its own dips, as its pointer is. */
	const int32_t ox = p->pixels.left;
	const int32_t oy = p->pixels.top;
	const int32_t bw = (int32_t)(g_edit.block.histogram_canvas.control.bounds.width);
	const int32_t inset = DF_EDIT_HISTOGRAM_TRACK_H / 2 + DF_EDIT_HISTOGRAM_PAD;
	const int32_t top = DF_EDIT_HISTOGRAM_PAD;
	const int32_t plot_w = df_max_i32(1, bw - inset * 2);
	g_edit.hist_plot = (ld_rect){inset, top, inset + plot_w, top + DF_EDIT_HISTOGRAM_PLOT_H};
	g_edit.hist_track = (ld_rect){inset, top + DF_EDIT_HISTOGRAM_PLOT_H, inset + plot_w,
	                              top + DF_EDIT_HISTOGRAM_PLOT_H + DF_EDIT_HISTOGRAM_TRACK_H};

	const ld_rect plot_px = {ox + (int32_t)((float)g_edit.hist_plot.left * scale),
	                         oy + (int32_t)((float)g_edit.hist_plot.top * scale),
	                         ox + (int32_t)((float)g_edit.hist_plot.right * scale),
	                         oy + (int32_t)((float)g_edit.hist_plot.bottom * scale)};
	draw_list_fill_rect(p->rec, plot_px, draw_color_rgba8(0, 0, 0, 64));

	const df_edit_histogram* hist = edit_get_histogram();
	if (hist->samples > 0)
	{
		const double peak = (double)(df_max_i32(1, (int32_t)df_edit_histogram_peak(hist)));
		const double w = (double)(plot_px.right - plot_px.left);
		const double h = (double)(plot_px.bottom - plot_px.top);
		const double bot = (double)plot_px.bottom;
		const double left = (double)plot_px.left;
		const double right = (double)plot_px.right;

		ld_pointf outline[DF_EDIT_HISTOGRAM_LEVELS * 2 + 8];
		draw_polygon_style style;
		memset(&style, 0, sizeof style);

		/* Common grey area */
		size_t n = 0;
		outline[n++] = (ld_pointf){(float)left, (float)bot};
		for (int32_t lv = 0; lv < DF_EDIT_HISTOGRAM_LEVELS; ++lv)
		{
			const double c0 = h * fmin(1.0, sqrt((double)hist->counts[0][lv] / peak));
			const double c1 = h * fmin(1.0, sqrt((double)hist->counts[1][lv] / peak));
			const double c2 = h * fmin(1.0, sqrt((double)hist->counts[2][lv] / peak));
			const double common = fmin(c0, fmin(c1, c2));
			const double x = (lv == 0) ? left : (left + w * ((double)lv + 0.5) / (double)DF_EDIT_HISTOGRAM_LEVELS);
			outline[n++] = (ld_pointf){(float)x, (float)(bot - common)};
		}
		{
			const double c0 = h * fmin(1.0, sqrt((double)hist->counts[0][DF_EDIT_HISTOGRAM_LEVELS - 1] / peak));
			const double c1 = h * fmin(1.0, sqrt((double)hist->counts[1][DF_EDIT_HISTOGRAM_LEVELS - 1] / peak));
			const double c2 = h * fmin(1.0, sqrt((double)hist->counts[2][DF_EDIT_HISTOGRAM_LEVELS - 1] / peak));
			outline[n++] = (ld_pointf){(float)right, (float)(bot - fmin(c0, fmin(c1, c2)))};
		}
		outline[n++] = (ld_pointf){(float)right, (float)bot};
		style.fill = draw_paint_solid(draw_color_rgba8(204, 204, 204, 140));
		draw_list_polygon(p->rec, (draw_pointf_view){outline, n}, &style);

		const draw_color ch_fills[3] = {
			draw_color_rgba8(242, 64, 64, 153),
			draw_color_rgba8(77, 217, 77, 153),
			draw_color_rgba8(77, 128, 255, 153),
		};
		for (int32_t c = 0; c < 3; ++c)
		{
			n = 0;
			outline[n++] = (ld_pointf){(float)left,
			                           (float)(bot - h * fmin(1.0, sqrt((double)hist->counts[c][0] / peak)))};
			for (int32_t lv = 0; lv < DF_EDIT_HISTOGRAM_LEVELS; ++lv)
			{
				const double x = left + w * ((double)lv + 0.5) / (double)DF_EDIT_HISTOGRAM_LEVELS;
				const double ch = h * fmin(1.0, sqrt((double)hist->counts[c][lv] / peak));
				outline[n++] = (ld_pointf){(float)x, (float)(bot - ch)};
			}
			outline[n++] = (ld_pointf){
				(float)right,
				(float)(bot - h * fmin(1.0, sqrt((double)hist->counts[c][DF_EDIT_HISTOGRAM_LEVELS - 1] / peak)))};
			for (int32_t lv = DF_EDIT_HISTOGRAM_LEVELS - 1; lv >= 0; --lv)
			{
				const double c0 = h * fmin(1.0, sqrt((double)hist->counts[0][lv] / peak));
				const double c1 = h * fmin(1.0, sqrt((double)hist->counts[1][lv] / peak));
				const double c2 = h * fmin(1.0, sqrt((double)hist->counts[2][lv] / peak));
				const double common = fmin(c0, fmin(c1, c2));
				const double x = left + w * ((double)lv + 0.5) / (double)DF_EDIT_HISTOGRAM_LEVELS;
				outline[n++] = (ld_pointf){(float)x, (float)(bot - common)};
			}
			style.fill = draw_paint_solid(ch_fills[c]);
			draw_list_polygon(p->rec, (draw_pointf_view){outline, n}, &style);
		}
	}

	const df_edit_view_state* es = edit_es();
	const double handle_vals[3] = {es->darks, es->midtones, es->lights};
	const float half = (float)DF_EDIT_HISTOGRAM_TRACK_H * 0.5f * scale;
	const float track_top = (float)oy + (float)g_edit.hist_track.top * scale;
	const float track_bot = (float)oy + (float)g_edit.hist_track.bottom * scale;

	for (int32_t i = 0; i < 3; ++i)
	{
		const int32_t hist_w = g_edit.hist_plot.right - g_edit.hist_plot.left;
		const float hx = (float)ox +
		                 (float)(g_edit.hist_plot.left +
		                         round_f64_i32(df_edit_tone_handle_position(i, handle_vals[i]) * (double)hist_w)) *
		                     scale;
		const bool lit = (i == g_edit.hist_hover || i == g_edit.hist_held);
		if (lit)
		{
			draw_list_fill_rect(p->rec,
			                    (ld_rect){(int32_t)hx, plot_px.top, (int32_t)hx + df_max_i32(1, (int32_t)scale),
			                              plot_px.bottom},
			                    draw_color_rgba8(255, 255, 255, 153));
		}
		const uint8_t grey = (uint8_t)(38 + 89 * i);
		const ld_pointf tri[3] = {{hx, track_top}, {hx + half, track_bot}, {hx - half, track_bot}};
		draw_polygon_style hstyle;
		memset(&hstyle, 0, sizeof hstyle);
		hstyle.fill = draw_paint_solid(draw_color_rgba8(grey, grey, grey, 255));
		hstyle.border = lit ? ui_color_draw(theme.accent) : draw_color_rgba8(255, 255, 255, 178);
		hstyle.border_width = scale;
		draw_list_polygon(p->rec, (draw_pointf_view){tri, 3}, &hstyle);
	}
}

static void edit_draw_compare_overlay(const ui_paint_event* p, ld_rect shown, int32_t line_x, bool engaged)
{
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	const float scale = p->scale;
	const int32_t scale1 = df_max_i32(1, (int32_t)scale);
	const draw_color accent = ui_color_draw(theme.accent);
	const draw_color text_clr = ui_color_draw(theme.text);

	if (engaged)
	{
		const int32_t lx = (int32_t)((float)(line_x - 1) * scale);
		const ld_rect line_r = {lx, (int32_t)((float)shown.top * scale), lx + df_max_i32(2, scale1 * 2),
		                        (int32_t)((float)shown.bottom * scale)};
		draw_list_fill_rect(p->rec, line_r, accent);

		if (p->text != NULL && p->scratch != NULL)
		{
			draw_font font = 0;
			const draw_font_desc fd = {.family = DD_STR("Segoe UI"), .size = 13.0f * scale};
			if (draw_font_make(p->text, &fd, &font) == DD_OK && font != 0)
			{
				const dd_string names[2] = {df_tt(DF_T_EDIT_ORIGINAL), df_tt(DF_T_COMMAND_EDIT_PREVIEW)};
				const int32_t pad1 = df_max_i32(2, (int32_t)(4.0f * scale));
				const int32_t pad2 = df_max_i32(4, (int32_t)(8.0f * scale));
				const int32_t shown_w = df_max_i32(1, (int32_t)((float)(shown.right - shown.left) * scale));
				for (int32_t side = 0; side < 2; ++side)
				{
					ld_size sz = {0, 0};
					if (draw_text_measure(p->text, font, DRAW_TEXT_SINGLE_LINE, names[side], shown_w, 0, &sz) == DD_OK)
					{
						const int32_t bw = sz.width + pad1 * 2;
						const int32_t bh = sz.height + pad1 * 2;
						const int32_t room = side == 0 ? lx - (int32_t)((float)shown.left * scale)
						                               : (int32_t)((float)shown.right * scale) - lx;
						if (room >= bw + pad2 * 2)
						{
							const int32_t bx = side == 0 ? lx - pad2 - bw : lx + pad2;
							const int32_t by = (int32_t)((float)shown.top * scale) + pad2;
							const ld_rect b = {bx, by, bx + bw, by + bh};
							draw_list_fill_rounded_rect(p->rec, b, pad1, draw_color_rgba8(0, 0, 0, 153));
							const draw_text_layout* layout = NULL;
							if (draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE_CENTRE,
							                           names[side], bw, bh, &layout) == DD_OK &&
							    layout != NULL)
							{
								draw_list_text(p->rec, layout, (ld_point){bx, by + pad1}, text_clr,
								               (draw_highlight_view){NULL, 0});
							}
						}
					}
				}
			}
		}
	}

	const int32_t diameter = 24;
	const int32_t cy = (shown.top + shown.bottom) / 2;
	g_edit.compare_handle = (ld_rect){line_x - diameter / 2, cy - diameter / 2, line_x - diameter / 2 + diameter,
	                                  cy - diameter / 2 + diameter};
	const ld_rect hpx = {(int32_t)((float)g_edit.compare_handle.left * scale),
	                     (int32_t)((float)g_edit.compare_handle.top * scale),
	                     (int32_t)((float)g_edit.compare_handle.right * scale),
	                     (int32_t)((float)g_edit.compare_handle.bottom * scale)};
	draw_list_fill_ellipse(p->rec, hpx, accent);
	draw_list_ellipse(p->rec, hpx, scale, text_clr);

	const float arrow = (float)diameter * 0.16f * scale;
	const float gap = (float)diameter * 0.1f * scale;
	const float cx_px = (float)line_x * scale;
	const float cy_px = (float)cy * scale;
	draw_list_fill_triangle(p->rec, (ld_pointf){cx_px - gap - arrow, cy_px}, (ld_pointf){cx_px - gap, cy_px - arrow},
	                        (ld_pointf){cx_px - gap, cy_px + arrow}, text_clr);
	draw_list_fill_triangle(p->rec, (ld_pointf){cx_px + gap + arrow, cy_px}, (ld_pointf){cx_px + gap, cy_px + arrow},
	                        (ld_pointf){cx_px + gap, cy_px - arrow}, text_clr);
}

/* The photo is laid out in the canvas, not the view: the panel beside it takes the rest of the view's width. */
static ld_size edit_canvas_extent(void)
{
	const ld_rectf b = g_edit.picture.canvas.control.bounds;
	return (ld_size){(int32_t)b.width, (int32_t)b.height};
}

/* The photo before its edits, turned upright as its stored orientation asks and fitted in room around centre. */
static df_quadd edit_original_quad(ld_size dimensions, df_pointd room, df_pointd centre)
{
	const df_quadd image = df_quadd_from_size(dimensions);
	const df_pointd middle = df_quadd_center_point(image);
	const df_quadd upright = df_edit_view_state_initial_crop(dimensions,
	                                                         df_file_load_result_orientation(&g_edit.loaded));
	df_affined tf = affined_translate(affined_identity(), -middle.x, -middle.y);
	tf = affined_rotate(tf, -df_quadd_angle(upright));
	const df_rectd turned = df_quadd_bounding_rect(affined_quad(tf, image));
	tf = affined_scale(tf, fmin(room.x / turned.width, room.y / turned.height));
	tf = affined_translate(tf, centre.x, centre.y);
	return affined_quad(tf, image);
}

/* What the canvas says where it has no photo to draw. */
static dd_string edit_canvas_notice(void)
{
	if (g_edit.path.len == 0 || g_edit.mt == NULL || !df_file_type_has_trait(g_edit.mt, DF_FILE_TRAIT_BITMAP))
	{
		return (dd_string){NULL, 0};
	}
	if (!g_edit.source_loading && df_edit_view_can_edit_pixels())
	{
		return df_tt(g_edit.preview_source != NULL ? DF_T_IMAGE_DISPLAY_FAILED : DF_T_LOADING);
	}
	return df_edit_load_status_text(&g_edit.loaded, g_edit.source_loading);
}

static void edit_paint_notice(const ui_paint_event* p, draw_color color)
{
	const dd_string text = edit_canvas_notice();
	if (text.len == 0 || p->text == NULL || p->scratch == NULL)
	{
		return;
	}
	const ld_rect b = p->pixels;
	draw_font font = 0;
	const draw_font_desc fd = {.family = DD_STR("Segoe UI"), .size = 13.0f * p->scale};
	const draw_text_layout* layout = NULL;
	if (draw_font_make(p->text, &fd, &font) == DD_OK &&
	    draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE_CENTRE, text, b.right - b.left,
	                           b.bottom - b.top, &layout) == DD_OK &&
	    layout != NULL)
	{
		draw_list_text(p->rec, layout, (ld_point){b.left, b.top}, color, (draw_highlight_view){NULL, 0});
	}
}

static void edit_draw_graded_photo(draw_recorder* rec, const draw_quad* quad, const draw_transform* grade)
{
	const ld_rect src = {0};
	if (draw_transform_has_changes(grade))
	{
		draw_list_image_graded(rec, g_edit.texture, quad, src, 1.0f, DRAW_SAMPLER_BICUBIC, grade);
	}
	else
	{
		draw_list_image_quad(rec, g_edit.texture, quad, src, 1.0f, DRAW_SAMPLER_BICUBIC);
	}
}

static void edit_paint_canvas(const ui_paint_event* p)
{
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	const float scale = p->scale;
	const ld_size extent = edit_canvas_extent();
	if (extent.width != g_edit.extent.width || extent.height != g_edit.extent.height)
	{
		g_edit.extent = extent;
		edit_queue_preview_decode();
	}

	if (df_edit_view_is_photo())
	{
		const ld_size image_extent = df_file_load_result_dimensions(&g_edit.loaded);
		const df_quadd image_bounds = df_quadd_from_size(image_extent);
		const double pad30 = 16.0;
		const df_edit_view_state* es = edit_es();
		const df_quadd sel_bounds = df_image_edits_effective_crop_bounds(&es->edits, image_extent);
		const double sel_angle = -df_quadd_angle(sel_bounds);
		const bool show_saved_result = es->preview_mode || g_edit.comparing;
		const df_quadd preview_bounds = show_saved_result ? sel_bounds : image_bounds;
		const df_rectd sel_rot = df_quadd_bounding_rect(
			affined_quad(affined_rotate(affined_identity(), sel_angle), preview_bounds));
		const double vw = (double)extent.width;
		const double vh = (double)extent.height;
		const double split = es->preview_mode ? (double)(extent.width / 2) : 0.0;
		const double view_scale = fmin((vw - split - pad30) / sel_rot.width, (vh - pad30) / sel_rot.height);
		const df_pointd img_center = df_quadd_center_point(image_bounds);
		const df_pointd view_center = {(vw + split) * 0.5, vh * 0.5};
		if (view_scale <= 0.0 || (es->preview_mode && split <= pad30))
		{
			edit_clear_crop_interaction_bounds();
			return;
		}

		df_affined tf = affined_identity();
		tf = affined_translate(tf, -img_center.x, -img_center.y);
		tf = affined_rotate(tf, sel_angle);
		tf = affined_scale(tf, view_scale);
		tf = affined_translate(tf, view_center.x, view_center.y);
		if (show_saved_result)
		{
			const df_rectd tc = df_quadd_bounding_rect(affined_quad(tf, sel_bounds));
			const df_pointd tcc = rectd_center(tc);
			tf = affined_translate(tf, view_center.x - tcc.x, view_center.y - tcc.y);
		}
		g_edit.image_transform = tf;

		if (g_edit.invalid || g_edit.texture.generation == 0)
		{
			const ld_size wanted = draw_scale_dimensions_to_size(image_extent, extent, true);
			const bool has_cur = df_edit_preview_is_current(g_edit.preview_source, g_edit.preview_source_request,
			                                                wanted);
			if (!has_cur)
			{
				edit_queue_preview_decode();
			}
			if (g_edit.preview_source != NULL && edit_vs()->textures != NULL)
			{
				edit_release_texture();
				if (draw_textures_put(edit_vs()->textures, df_image_view(g_edit.preview_source), &g_edit.texture) ==
				    DD_OK)
				{
					if (has_cur)
					{
						g_edit.invalid = false;
					}
				}
			}
		}

		if (g_edit.texture.generation == 0)
		{
			edit_clear_crop_interaction_bounds();
			edit_paint_notice(p, ui_color_draw(theme.text));
			return;
		}

		const df_quadd image_view_bounds = affined_quad(tf, image_bounds);
		draw_transform tex_tf = edit_color_transform(&es->edits, &g_edit.grade_scratch);
		if (df_image_edits_has_perspective(&es->edits))
		{
			const double disp_ang = (-df_image_edits_rotation_angle(&es->edits)) * DF_EDIT_PI / 180.0;
			const double s = sin(disp_ang);
			const double c = cos(disp_ang);
			tex_tf.perspective_horizontal = (float)(es->edits.perspective_horizontal * c -
			                                        es->edits.perspective_vertical * s);
			tex_tf.perspective_vertical = (float)(es->edits.perspective_horizontal * s +
			                                      es->edits.perspective_vertical * c);
			tex_tf.has_perspective = true;
		}

		const draw_quad dq = quadd_to_draw_quad(image_view_bounds, scale);
		const ld_rect src_empty = {0, 0, 0, 0};

		if (es->preview_mode)
		{
			const df_quadd original = edit_original_quad(image_extent, (df_pointd){split - pad30, vh - pad30},
			                                             (df_pointd){split * 0.5, view_center.y});
			const draw_quad original_draw = quadd_to_draw_quad(original, scale);
			draw_list_image_quad(p->rec, g_edit.texture, &original_draw, src_empty, 1.0f, DRAW_SAMPLER_BICUBIC);

			const df_rectd crop = df_quadd_bounding_rect(affined_quad(tf, sel_bounds));
			const ld_rect clip = {round_f64_i32(crop.x * (double)scale), round_f64_i32(crop.y * (double)scale),
			                      round_f64_i32((crop.x + crop.width) * (double)scale),
			                      round_f64_i32((crop.y + crop.height) * (double)scale)};
			draw_list_clip_push(p->rec, clip);
			edit_draw_graded_photo(p->rec, &dq, &tex_tf);
			draw_list_clip_pop(p->rec);
			return;
		}

		const df_rectd pic_r = df_quadd_bounding_rect(image_view_bounds);
		const ld_rect picture = recti_intersect((ld_rect){round_f64_i32(pic_r.x), round_f64_i32(pic_r.y),
		                                                  round_f64_i32(pic_r.x + pic_r.width),
		                                                  round_f64_i32(pic_r.y + pic_r.height)},
		                                        (ld_rect){0, 0, extent.width, extent.height});
		const int32_t rest_x = df_edit_compare_rest_x(picture.left, 24, 8, 4);
		g_edit.compare_track = (ld_rect){rest_x, picture.top, df_max_i32(rest_x + 1, extent.width - 8), picture.bottom};
		const int32_t line_x = g_edit.compare_track.left +
		                       round_f64_i32((double)g_edit.compare_val *
		                                     (double)(g_edit.compare_track.right - g_edit.compare_track.left));

		if (line_x > g_edit.compare_track.left)
		{
			const df_quadd orig_view_bounds = edit_original_quad(image_extent, (df_pointd){vw - pad30, vh - pad30},
			                                                     view_center);
			const draw_quad orig_dq = quadd_to_draw_quad(orig_view_bounds, scale);
			const int32_t line_px = (int32_t)((float)line_x * scale);

			const ld_rect left_clip = {0, 0, line_px, p->pixels.bottom};
			draw_list_clip_push(p->rec, left_clip);
			draw_list_image_quad(p->rec, g_edit.texture, &orig_dq, src_empty, 1.0f, DRAW_SAMPLER_BICUBIC);
			draw_list_clip_pop(p->rec);

			const ld_rect right_clip = {line_px, 0, p->pixels.right, p->pixels.bottom};
			const df_rectd result = df_quadd_bounding_rect(affined_quad(tf, sel_bounds));
			const ld_rect result_clip = {round_f64_i32(result.x * (double)scale),
			                             round_f64_i32(result.y * (double)scale),
			                             round_f64_i32((result.x + result.width) * (double)scale),
			                             round_f64_i32((result.y + result.height) * (double)scale)};
			const ld_rect after_clip = recti_intersect(right_clip, result_clip);
			draw_list_clip_push(p->rec, after_clip);
			edit_draw_graded_photo(p->rec, &dq, &tex_tf);
			draw_list_clip_pop(p->rec);

			const df_rectd orig_r = df_quadd_bounding_rect(orig_view_bounds);
			const ld_rect orig_pic = {round_f64_i32(orig_r.x), round_f64_i32(orig_r.y),
			                          round_f64_i32(orig_r.x + orig_r.width), round_f64_i32(orig_r.y + orig_r.height)};
			const ld_rect combined = {df_min_i32(picture.left, orig_pic.left), df_min_i32(picture.top, orig_pic.top),
			                          df_max_i32(picture.right, orig_pic.right),
			                          df_max_i32(picture.bottom, orig_pic.bottom)};
			const ld_rect shown = recti_intersect(combined, (ld_rect){0, 0, extent.width, extent.height});
			edit_draw_compare_overlay(p, shown, line_x, true);
			return;
		}

		edit_draw_graded_photo(p->rec, &dq, &tex_tf);

		const df_quadd draw_crop = df_quadd_crop(sel_bounds, (df_rectd){0.0, 0.0, (double)image_extent.width,
		                                                                (double)image_extent.height});
		const df_rectd crop_bounding = df_quadd_bounding_rect(affined_quad(tf, draw_crop));
		g_edit.crop_bounds = crop_bounding;

		const double h8 = 8.0;
		const double h16 = 16.0;
		g_edit.crop_handle_tl = (df_rectd){crop_bounding.x - h16, crop_bounding.y - h16, h16 + h8, h16 + h8};
		g_edit.crop_handle_tr = (df_rectd){crop_bounding.x + crop_bounding.width - h8, crop_bounding.y - h16, h8 + h16,
		                                   h16 + h8};
		g_edit.crop_handle_bl = (df_rectd){crop_bounding.x - h16, crop_bounding.y + crop_bounding.height - h8, h16 + h8,
		                                   h8 + h16};
		g_edit.crop_handle_br = (df_rectd){crop_bounding.x + crop_bounding.width - h8,
		                                   crop_bounding.y + crop_bounding.height - h8, h8 + h16, h8 + h16};

		const ld_rect inside_px = {(int32_t)(crop_bounding.x * (double)scale),
		                           (int32_t)(crop_bounding.y * (double)scale),
		                           (int32_t)((crop_bounding.x + crop_bounding.width) * (double)scale),
		                           (int32_t)((crop_bounding.y + crop_bounding.height) * (double)scale)};
		const ld_rect outside_px = {0, 0, p->pixels.right, p->pixels.bottom};
		draw_list_fill_border(p->rec, inside_px, outside_px, draw_color_rgba8(0, 0, 0, 128),
		                      draw_color_rgba8(0, 0, 0, 128));
		draw_list_stroke_rect(p->rec, inside_px, df_max_i32(1, (int32_t)scale), ui_color_draw(theme.accent));

		if (es->grid_alpha > 0.0f)
		{
			const uint8_t ga = (uint8_t)df_clamp_i32((int32_t)(es->grid_alpha * 255.0f), 0, 255);
			const draw_color gc = draw_color_rgba8(0, 0, 0, ga);
			const int32_t lw = df_max_i32(1, (int32_t)scale);
			const int32_t cx = (inside_px.left + inside_px.right) / 2;
			const int32_t cy = (inside_px.top + inside_px.bottom) / 2;
			draw_list_fill_rect(p->rec, (ld_rect){cx, inside_px.top, cx + lw, inside_px.bottom}, gc);
			draw_list_fill_rect(p->rec, (ld_rect){inside_px.left, cy, inside_px.right, cy + lw}, gc);
		}

		const df_rectd handles[4] = {g_edit.crop_handle_tl, g_edit.crop_handle_tr, g_edit.crop_handle_bl,
		                             g_edit.crop_handle_br};
		for (int32_t i = 0; i < 4; ++i)
		{
			const ld_rect hr = {(int32_t)(handles[i].x * (double)scale), (int32_t)(handles[i].y * (double)scale),
			                    (int32_t)((handles[i].x + handles[i].width) * (double)scale),
			                    (int32_t)((handles[i].y + handles[i].height) * (double)scale)};
			draw_list_stroke_rect(p->rec, hr, df_max_i32(2, (int32_t)(2.0f * scale)), ui_color_draw(theme.accent));
		}

		edit_draw_compare_overlay(p, picture, line_x, false);
	}
	else
	{
		bool drawn = false;
		if (!df_file_load_result_is_empty(&g_edit.loaded) && g_edit.preview_source != NULL &&
		    edit_vs()->textures != NULL)
		{
			if (g_edit.texture.generation == 0)
			{
				draw_textures_put(edit_vs()->textures, df_image_view(g_edit.preview_source), &g_edit.texture);
			}
			if (g_edit.texture.generation != 0)
			{
				const ld_size dims = draw_scale_dimensions_to_size(df_file_load_result_dimensions(&g_edit.loaded),
				                                                   extent, true);
				const int32_t dx = (int32_t)((float)((extent.width - dims.width) / 2) * scale);
				const int32_t dy = (int32_t)((float)((extent.height - dims.height) / 2) * scale);
				const ld_rect dst = {dx, dy, dx + (int32_t)((float)dims.width * scale),
				                     dy + (int32_t)((float)dims.height * scale)};
				draw_list_image(p->rec, g_edit.texture, dst, (ld_rect){0, 0, 0, 0}, 0, 1.0f, DRAW_SAMPLER_BICUBIC);
				drawn = true;
			}
		}
		if (!drawn)
		{
			edit_paint_notice(p, ui_color_draw(theme.text));
		}
	}
}

static void edit_paint_media(const ui_paint_event* p)
{
	const df_display_state* display = edit_vs()->display;
	const df_texture_state* texture = display != NULL ? display->selected_texture1 : NULL;
	const ld_rect b = p->pixels;
	draw_list_fill_rect(p->rec, b, draw_color_rgba8(0, 0, 0, 255));
	if (texture == NULL)
	{
		return;
	}
	const draw_texture_ref frame = texture->vid_tex.generation != 0 ? texture->vid_tex : texture->tex;
	ld_size size = texture->display_dimensions;
	if (frame.generation == 0 || size.width <= 0 || size.height <= 0)
	{
		return;
	}
	const int32_t turns = texture->preview_quarter_turns;
	if (dd_orientation_swaps_axes(texture->display_orientation) != (turns % 2 != 0))
	{
		size = (ld_size){size.height, size.width};
	}
	const ld_size extent = {b.right - b.left, b.bottom - b.top};
	const ld_size fit = draw_scale_dimensions_to_size(size, extent, true);
	const int32_t x = b.left + (extent.width - fit.width) / 2;
	const int32_t y = b.top + (extent.height - fit.height) / 2;
	draw_quad q = df_oriented_quad((ld_rect){x, y, x + fit.width, y + fit.height}, texture->display_orientation);
	for (int32_t i = 0; i < turns; ++i)
	{
		q = (draw_quad){q.b, q.c, q.d, q.a};
	}
	draw_list_image_quad(p->rec, frame, &q, (ld_rect){0}, 1.0f, DRAW_SAMPLER_BILINEAR);
}

static void edit_paint_scrubber(const ui_paint_event* p)
{
	const double dur = g_edit.av_plan.duration;
	const int32_t pad = round_f64_i32(DF_EDIT_TRACK_PAD * (double)p->scale);
	const int32_t left = p->pixels.left + pad;
	const int32_t right = p->pixels.right - pad;
	if (!df_edit_view_edits_av() || dur <= 0.0 || right <= left)
	{
		return;
	}
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	const draw_color accent = ui_color_draw(theme.accent);
	const draw_color text = ui_color_draw(theme.text);
	const int32_t top = p->pixels.top;
	const int32_t unit = df_max_i32(1, pad / 8);
	const int32_t y = top + pad;
	const double width = (double)(right - left);
	double start, end;
	df_scrubber_kept_range(edit_es()->trim_start, edit_es()->trim_end, 0.0, dur, &start, &end);
	const int32_t sx = left + round_f64_i32(start / dur * width);
	const int32_t ex = left + round_f64_i32(end / dur * width);
	double pos = g_edit.scrubber_position;
	if (g_edit.scrubber_drag == 0 && !edit_trim_position(&pos))
	{
		pos = 0.0;
	}
	pos = df_clamp_f64(pos, 0.0, dur);
	const int32_t now = left + round_f64_i32(pos / dur * width);

	// Keep the source scale fixed above the clip, including the old boundaries during a drag.
	draw_list_fill_rect(p->rec, (ld_rect){left, top + 3 * unit, right, top + 5 * unit}, ui_color_draw(theme.thumb));
	if (g_edit.has_av_drag_undo)
	{
		df_scrubber_kept_range(g_edit.av_drag_undo.trim_start, g_edit.av_drag_undo.trim_end, 0.0, dur, &start, &end);
		draw_list_fill_rect(p->rec,
		                    (ld_rect){left + round_f64_i32(start / dur * width), top + 3 * unit,
		                              left + round_f64_i32(end / dur * width), top + 5 * unit},
		                    accent);
	}
	draw_list_fill_rect(p->rec, (ld_rect){left, y, right, y + 4 * unit}, ui_color_draw(theme.track));
	draw_list_fill_rect(p->rec, (ld_rect){sx, y, ex, y + 4 * unit}, accent);
	draw_list_fill_rect(p->rec, (ld_rect){sx - pad / 2, y - 3 * unit, sx, y + 7 * unit}, accent);
	draw_list_fill_rect(p->rec, (ld_rect){ex, y - 3 * unit, ex + pad / 2, y + 7 * unit}, accent);
	draw_list_fill_rect(p->rec, (ld_rect){now - unit / 2, top + unit, now + (unit + 1) / 2, y + pad}, text);

	if (p->text != NULL && p->scratch != NULL)
	{
		char current[48], total[48], line[104];
		df_format_trim_time(pos, dd_slice_of(current, sizeof current));
		df_format_trim_time(dur, dd_slice_of(total, sizeof total));
		snprintf(line, sizeof line, "%s / %s", current, total);
		draw_font font = 0;
		const draw_font_desc fd = {.family = DD_STR("Segoe UI"), .size = 13.0f * p->scale};
		const draw_text_layout* layout = NULL;
		if (draw_font_make(p->text, &fd, &font) == DD_OK &&
		    draw_text_layout_build(p->text, p->scratch, font, DRAW_TEXT_SINGLE_LINE_CENTRE, df_cs(line), right - left,
		                           p->pixels.bottom - y - pad, &layout) == DD_OK &&
		    layout != NULL)
		{
			draw_list_text(p->rec, layout, (ld_point){left, y + pad}, text, (draw_highlight_view){NULL, 0});
		}
	}
}

/* ---- View Lifecycle & Callback ------------------------------------------------------------------------------- */

static void edit_seek(double elapsed, bool dragging)
{
	df_view_state* vs = edit_vs();
	df_display_state* d = vs->display;
	if (d != NULL && d->session != NULL)
	{
		df_av_player_seek(vs->player, d->session, df_display_state_media_start(d) + elapsed, dragging);
	}
}

static void edit_finish_scrub(bool cancel)
{
	const int32_t drag = g_edit.scrubber_drag;
	if (drag == 0)
	{
		return;
	}
	g_edit.scrubber_drag = 0;
	if (drag != 3)
	{
		if (cancel)
		{
			df_edit_view_trim(g_edit.av_drag_undo.trim_start, g_edit.av_drag_undo.trim_end);
		}
		df_edit_view_trim_drag(false);
	}
	edit_seek(!cancel && drag == 3 ? g_edit.scrubber_position : g_edit.scrubber_origin, false);
	df_edit_view_media_changed(false);
}

/* Takes back the drag in hand, as Escape or a lost capture does. Returns whether there was one. */
static bool edit_cancel_drag(void)
{
	bool cancelled = false;
	if (g_edit.scrubber_drag != 0)
	{
		edit_finish_scrub(true);
		cancelled = true;
	}
	if (g_edit.drag_kind == DF_EDIT_DRAG_COMPARE)
	{
		g_edit.drag_kind = DF_EDIT_DRAG_NONE;
		g_edit.comparing = false;
		g_edit.compare_target = 0.0f;
		edit_start_anim_timer();
		cancelled = true;
	}
	else if (g_edit.drag_kind != DF_EDIT_DRAG_NONE)
	{
		g_edit.drag_kind = DF_EDIT_DRAG_NONE;
		edit_es()->edits.crop = g_edit.drag_start_crop;
		edit_changed();
		cancelled = true;
	}
	if (g_edit.hist_held >= 0)
	{
		df_edit_view_state* es = edit_es();
		double* ptrs[3] = {&es->darks, &es->midtones, &es->lights};
		*ptrs[g_edit.hist_held] = g_edit.hist_start_val;
		g_edit.hist_held = -1;
		g_edit.block.histogram_canvas.cursor = g_edit.hist_hover >= 0 ? UI_CURSOR_SIZE_H : UI_CURSOR_ARROW;
		edit_populate_controls();
		edit_changed();
		ui_update(&g_edit.block.view, ID_EDIT_HISTOGRAM);
		cancelled = true;
	}
	return cancelled;
}

/* The file a drag was over has gone: nothing is put back, and the next one is not dragged. */
static void edit_forget_drag(void)
{
	g_edit.drag_kind = DF_EDIT_DRAG_NONE;
	g_edit.scrubber_drag = 0;
	g_edit.hist_held = -1;
}

/* The part of the way from one crop to another, both in the view, that keeps every corner on the photo. */
static df_rectd edit_limit_crop(df_affined to_photo, ld_size photo, df_rectd from, df_rectd to)
{
	const df_quadd a = affined_quad(to_photo, quadd_from_rectd(from));
	const df_quadd b = affined_quad(to_photo, quadd_from_rectd(to));
	double part = 1.0;
	for (size_t i = 0; i < 4; ++i)
	{
		const double start[2] = {a.points[i].x, a.points[i].y};
		const double end[2] = {b.points[i].x, b.points[i].y};
		const double limit[2] = {(double)photo.width, (double)photo.height};
		for (size_t axis = 0; axis < 2; ++axis)
		{
			const double step = end[axis] - start[axis];
			if (step > 0.0 && end[axis] > limit[axis])
			{
				part = fmin(part, (limit[axis] - start[axis]) / step);
			}
			else if (step < 0.0 && end[axis] < 0.0)
			{
				part = fmin(part, -start[axis] / step);
			}
		}
	}
	part = fmax(part, 0.0);
	return (df_rectd){from.x + (to.x - from.x) * part, from.y + (to.y - from.y) * part,
	                  from.width + (to.width - from.width) * part, from.height + (to.height - from.height) * part};
}

/* A crop dragged to the photo's edge is on it exactly, so a crop put back to the whole photo is no edit. */
static double edit_snap_to_edge(double v, double edge)
{
	return fabs(v) < 1e-6 ? 0.0 : fabs(v - edge) < 1e-6 ? edge : v;
}

static void edit_activate(df_view_state* s, ld_size extent)
{
	(void)extent;
	g_edit.vs = s;
	g_edit.extent = edit_canvas_extent();
	edit_display_changed(s);
	df_view_state_stop(s);
	edit_changed();
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_APP_LAYOUT);
}

static void edit_deactivate(df_view_state* s)
{
	edit_finish_scrub(true);
	edit_forget_drag();
	df_cancel_begin(&g_edit_load_cancel);
	df_cancel_begin(&g_edit_save_cancel);
	g_edit.picker_token = 0;
	df_view_state_stop(s);
	edit_clear_av_preview();
	df_av_edit_plan_free(&g_edit.av_plan);
	df_av_edit_plan_init(&g_edit.av_plan);
	df_av_edit_plan_free(&g_edit.av_mp4_plan);
	df_av_edit_plan_init(&g_edit.av_mp4_plan);
	g_edit.is_av = false;
	g_edit.av_plan_pending = false;
	edit_clear_av_undo();
	g_edit.status[0] = 0;

	df_image_release(g_edit.preview_source);
	g_edit.preview_source = NULL;
	df_image_release(g_edit.dialog_preview_source);
	g_edit.dialog_preview_source = NULL;
	df_array_clear(&g_edit.histogram_samples);
	g_edit.has_histogram_counted = false;
	g_edit.compare_val = 0.0f;
	g_edit.compare_target = 0.0f;
	g_edit.comparing = false;
	++g_edit.display_generation;
	++g_edit.preview_generation;
	g_edit.has_pending_source_load = false;
	if (g_edit.has_pending_preview_decode)
	{
		df_file_load_result_free(&g_edit.pending_preview_decode.loaded);
		g_edit.has_pending_preview_decode = false;
	}
	g_edit.source_loading = false;
	edit_release_texture();
	df_file_load_result_clear(&g_edit.loaded);
	edit_clear_crop_interaction_bounds();
	g_edit.vs = NULL;
}

static void edit_refresh(df_view_state* s)
{
	(void)s;
	g_edit.invalid = true;
	if (ui_view_shown(&g_edit.picture.view))
	{
		ui_update_view(&g_edit.picture.view);
	}
	if (ui_view_shown(&g_edit.block.view))
	{
		ui_update_view(&g_edit.block.view);
	}
}

static void edit_display_changed(df_view_state* s)
{
	df_cancel_begin(&g_edit_load_cancel);
	g_edit.vs = s;
	edit_forget_drag();
	edit_clear_av_preview();
	df_file_load_result_clear(&g_edit.loaded);
	df_image_release(g_edit.preview_source);
	g_edit.preview_source = NULL;
	df_image_release(g_edit.dialog_preview_source);
	g_edit.dialog_preview_source = NULL;
	g_edit.preview_request_dimensions = (ld_size){0, 0};
	g_edit.preview_failed_request = (ld_size){0, 0};
	edit_release_texture();
	g_edit.invalid = true;
	edit_clear_crop_interaction_bounds();
	g_edit.source_loading = false;
	g_edit.has_pending_source_load = false;
	if (g_edit.has_pending_preview_decode)
	{
		df_file_load_result_free(&g_edit.pending_preview_decode.loaded);
		g_edit.has_pending_preview_decode = false;
	}
	df_av_edit_plan_free(&g_edit.av_plan);
	df_av_edit_plan_init(&g_edit.av_plan);
	df_av_edit_plan_free(&g_edit.av_mp4_plan);
	df_av_edit_plan_init(&g_edit.av_mp4_plan);
	g_edit.is_av = false;
	g_edit.av_plan_pending = false;
	edit_clear_av_undo();

	const size_t disp_gen = ++g_edit.display_generation;
	++g_edit.preview_generation;

	const df_item* item = (s->display != NULL && s->display->item1_key != 0)
	                          ? df_listing_find(&s->listing, s->display->item1_key)
	                          : NULL;
	df_view_state_set_edit_item(s, item);
	const df_item_metadata* md = NULL;
	if (item != NULL)
	{
		char path_buf[DF_PATH_CAP];
		g_edit.path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
		g_edit.xmp_name = df_intern(df_item_xmp(item));
		g_edit.mt = item->ft;
		md = df_item_metadata_of(item);

		df_rectd pending_crop = {0};
		const bool has_crop = df_view_state_take_pending_edit_crop(s, g_edit.path, &pending_crop);
		if (df_file_type_has_trait(g_edit.mt, DF_FILE_TRAIT_BITMAP))
		{
			g_edit.source_loading = true;
			df_edit_source_load_req req = {g_edit.path, disp_gen, has_crop, pending_crop};
			edit_queue_source_load(req);
		}
		else if (df_can_edit_in_edit_view(item))
		{
			g_edit.is_av = true;
		}
	}
	else
	{
		g_edit.path = (dd_string){NULL, 0};
		g_edit.xmp_name = (dd_string){NULL, 0};
		g_edit.mt = &df_file_type_other;
	}

	df_edit_view_state_reset(edit_es(), md, df_file_load_result_dimensions(&g_edit.loaded),
	                         df_file_load_result_orientation(&g_edit.loaded));
	if (g_edit.is_av)
	{
		edit_queue_av_plan();
	}
	edit_populate_controls();
	edit_changed();
	edit_av_changed(DF_AV_CHANGE_LAYOUT);
}

static bool edit_can_exit(df_view_state* s)
{
	(void)s;
	if (g_edit.saving_count != 0)
	{
		return false;
	}
	if (!df_edit_view_has_changes())
	{
		return true;
	}
	edit_set_pending_save(DF_EDIT_SAVE_ACTION_EXIT);
	char msg[DF_LINE_CAP];
	df_format1(df_tt(DF_T_HAS_CHANGES), sys_path_file_name(g_edit.path), dd_slice_of(msg, sizeof msg));
	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_tt(DF_T_CHANGES);
	spec.icon = DF_ICON_SAVE;
	spec.text = df_cs(msg);
	spec.buttons[0] = DF_DIALOG_YES;
	spec.buttons[1] = DF_DIALOG_NO;
	spec.buttons[2] = DF_DIALOG_CANCEL;
	spec.button_text[0] = df_tt(DF_T_BUTTON_SAVE);
	spec.button_text[1] = df_tt(DF_T_BUTTON_DONT_SAVE);
	spec.default_button = DF_DIALOG_YES;
	df_dialog_show(&spec, edit_on_unsaved_choice, NULL);
	return false;
}

static bool edit_escape(df_view_state* s)
{
	(void)s;
	if (edit_cancel_drag())
	{
		return true;
	}
	if (!edit_es()->preview_mode)
	{
		return false;
	}
	df_edit_view_toggle_preview();
	return true;
}

static void edit_exit(df_view_state* s)
{
	if (s->view_mode == DF_VIEW_TYPE_EDIT && edit_can_exit(s))
	{
		df_image_edits_clear(&edit_es()->edits);
		df_edit_view_state_clear_av(edit_es());
		df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
	}
}

static dd_string edit_title(df_view_state* s)
{
	if (df_view_state_edit_item(s) != NULL)
	{
		snprintf(g_edit.title, sizeof g_edit.title, "Diffractor: %.*s", (int)df_tt(DF_T_EDITING_TITLE).len,
		         (const char*)df_tt(DF_T_EDITING_TITLE).p);
	}
	else
	{
		snprintf(g_edit.title, sizeof g_edit.title, "Diffractor");
	}
	return df_cs(g_edit.title);
}

static dd_string edit_status(df_view_state* s)
{
	(void)s;
	return df_cs(g_edit.status);
}

static const df_view_bars* edit_bars(df_view_state* s)
{
	(void)s;
	static df_view_bars bars;
	const df_bar_entry entries[] = {
		df_bar_cmd(DF_CMD_EDIT_ITEM_PREVIEW),       df_bar_cmd(DF_CMD_EDIT_ITEM_SAVE_AND_PREV),
		df_bar_cmd(DF_CMD_EDIT_ITEM_SAVE_AND_NEXT), df_bar_cmd(DF_CMD_EDIT_ITEM_SAVE_AS),
		df_bar_cmd(DF_CMD_EDIT_ITEM_SAVE),          df_bar_cmd(DF_CMD_EDIT_ITEM_SAVE_AND_CLOSE),
	};
	bars = df_task_view_bars((df_bar_entry_view){entries, sizeof entries / sizeof entries[0]});
	return &bars;
}

static bool edit_key_down(df_view_state* s, uint16_t key, uint16_t mods)
{
	const bool ctrl = (mods & UI_MOD_CTRL) != 0;
	const bool alt = (mods & UI_MOD_ALT) != 0;
	const bool shift = (mods & UI_MOD_SHIFT) != 0;

	if (ctrl && !alt && !shift && key == 'Z' && df_edit_view_edits_av())
	{
		df_edit_view_undo_av();
		return true;
	}
	if ((mods & (UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_META | UI_MOD_SHIFT)) != 0)
	{
		return false;
	}
	if (key == UI_KEY_SPACE && g_edit.is_av)
	{
		df_view_state_play(s);
		return true;
	}
	if (!df_edit_view_edits_av())
	{
		return false;
	}
	if (key == 'I')
	{
		df_edit_view_trim_start_here();
		return true;
	}
	if (key == 'O')
	{
		df_edit_view_trim_end_here();
		return true;
	}
	return false;
}

static uint32_t edit_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	if (view == &g_edit.block.view && df_frame_task_event(view, e, DF_VIEW_TYPE_EDIT))
	{
		return UI_DONE;
	}

	switch (e->type)
	{
	case UI_EV_OPENED: edit_populate_controls(); return UI_DONE;

	case UI_EV_RESIZED:
		if (view == &g_edit.picture.view)
		{
			g_edit.extent = edit_canvas_extent();
			edit_queue_preview_decode();
		}
		return UI_DONE;

	case UI_EV_TIMER:
		if (e->id == DF_EDIT_ANIM_TIMER_ID)
		{
			df_edit_view_state* es = edit_es();
			bool active = false;
			if (fabsf(g_edit.compare_val - g_edit.compare_target) > 0.005f)
			{
				g_edit.compare_val += (g_edit.compare_target - g_edit.compare_val) * 0.25f;
				active = true;
			}
			else
			{
				g_edit.compare_val = g_edit.compare_target;
			}
			if (fabsf(es->grid_alpha - es->grid_alpha_target) > 0.01f)
			{
				es->grid_alpha += (es->grid_alpha_target - es->grid_alpha) * 0.25f;
				active = true;
			}
			else
			{
				es->grid_alpha = es->grid_alpha_target;
			}
			ui_update(&g_edit.picture.view, ID_EDIT_CANVAS);
			if (!active)
			{
				ui_view_timer(&g_edit.picture.view, DF_EDIT_ANIM_TIMER_ID, 0);
				g_edit.anim_timer_running = false;
			}
			return UI_DONE;
		}
		break;

	case UI_EV_POSTED:
		if (g_edit.picker_token != 0 && e->in.posted.token == g_edit.picker_token)
		{
			g_edit.picker_token = 0;
			const pf_paths_block* pb = pf_paths_check(e->in.posted.payload);
			if (pb != NULL && pb->kind == PF_PATHS_FILES && (pb->flags & PF_PATHS_CANCELLED) == 0 &&
			    pb->items.count > 0 && edit_can_continue_pending_save())
			{
				const df_edit_save_action action = g_edit.pending_action;
				char path_buf[DF_PATH_CAP];
				df_path_copy(dd_slice_of(path_buf, sizeof path_buf), pf_paths_at(pb, 0));
				if (dd_string_eq(df_cs(path_buf), g_edit.path))
				{
					df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_SAVE_AS), df_tt(DF_T_COLLISION_EXISTS), NULL,
					                  NULL);
				}
				else if (edit_check_path(path_buf, action))
				{
					edit_save_internal(g_edit.path, df_cs(path_buf), g_edit.xmp_name, action);
				}
			}
			return UI_DONE;
		}
		break;

	case UI_EV_PAINT:
		if (e->id == ID_EDIT_MEDIA_CANVAS)
		{
			edit_paint_media(&e->in.paint);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_CANVAS)
		{
			edit_paint_canvas(&e->in.paint);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_HISTOGRAM)
		{
			edit_paint_histogram(&e->in.paint);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_SCRUBBER_CANVAS)
		{
			edit_paint_scrubber(&e->in.paint);
			return UI_DONE;
		}
		break;

	case UI_EV_POINTER:
	{
		const ui_input* in = &e->in.input;
		const int32_t px = (int32_t)in->at.x;
		const int32_t py = (int32_t)in->at.y;

		if (in->kind == UI_IN_CAPTURE_LOST && (e->id == ID_EDIT_CANVAS || e->id == ID_EDIT_HISTOGRAM))
		{
			(void)edit_cancel_drag();
			return UI_DONE;
		}

		if (e->id == ID_EDIT_CANVAS && df_edit_view_is_photo() && !edit_es()->preview_mode)
		{
			if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
			{
				if (recti_contains(g_edit.compare_handle, px, py))
				{
					g_edit.drag_kind = DF_EDIT_DRAG_COMPARE;
					const int32_t track_w = g_edit.compare_track.right - g_edit.compare_track.left;
					const int32_t lx = g_edit.compare_track.left +
					                   round_f64_i32((double)g_edit.compare_val * (double)track_w);
					g_edit.compare_grab = px - lx;
					return UI_DONE;
				}
				const df_pointd pt = {(double)px, (double)py};
				if (rectd_contains(g_edit.crop_handle_tl, pt))
				{
					g_edit.drag_kind = DF_EDIT_DRAG_CROP_TL;
				}
				else if (rectd_contains(g_edit.crop_handle_tr, pt))
				{
					g_edit.drag_kind = DF_EDIT_DRAG_CROP_TR;
				}
				else if (rectd_contains(g_edit.crop_handle_bl, pt))
				{
					g_edit.drag_kind = DF_EDIT_DRAG_CROP_BL;
				}
				else if (rectd_contains(g_edit.crop_handle_br, pt))
				{
					g_edit.drag_kind = DF_EDIT_DRAG_CROP_BR;
				}
				else if (rectd_contains(g_edit.crop_bounds, pt))
				{
					g_edit.drag_kind = DF_EDIT_DRAG_CROP_MOVE;
				}
				g_edit.drag_start_pt = in->at;
				g_edit.drag_start_rect = g_edit.crop_bounds;
				g_edit.drag_start_crop = edit_es()->edits.crop;
				return UI_DONE;
			}
			if (in->kind == UI_IN_POINTER_MOVE && g_edit.drag_kind == DF_EDIT_DRAG_NONE)
			{
				g_edit.picture.canvas.cursor = recti_contains(g_edit.compare_handle, px, py) ? UI_CURSOR_SIZE_H
				                                                                             : UI_CURSOR_ARROW;
			}
			if (in->kind == UI_IN_POINTER_MOVE && g_edit.drag_kind != DF_EDIT_DRAG_NONE)
			{
				if (g_edit.drag_kind == DF_EDIT_DRAG_COMPARE)
				{
					const int32_t track_w = g_edit.compare_track.right - g_edit.compare_track.left;
					if (track_w > 0)
					{
						g_edit.comparing = true;
						g_edit.compare_val = (float)df_clamp_f64((double)(px - g_edit.compare_grab -
						                                                  g_edit.compare_track.left) /
						                                             (double)track_w,
						                                         0.0, 1.0);
						g_edit.compare_target = g_edit.compare_val;
						ui_update(&g_edit.picture.view, ID_EDIT_CANVAS);
					}
					return UI_DONE;
				}
				const double dx = (double)(in->at.x - g_edit.drag_start_pt.x);
				const double dy = (double)(in->at.y - g_edit.drag_start_pt.y);
				double r_left = g_edit.drag_start_rect.x;
				double r_top = g_edit.drag_start_rect.y;
				double r_right = r_left + g_edit.drag_start_rect.width;
				double r_bottom = r_top + g_edit.drag_start_rect.height;
				switch (g_edit.drag_kind)
				{
				case DF_EDIT_DRAG_CROP_TL:
					r_left = fmin(r_right - 8.0, r_left + dx);
					r_top = fmin(r_bottom - 8.0, r_top + dy);
					break;
				case DF_EDIT_DRAG_CROP_TR:
					r_right = fmax(r_left + 8.0, r_right + dx);
					r_top = fmin(r_bottom - 8.0, r_top + dy);
					break;
				case DF_EDIT_DRAG_CROP_BL:
					r_left = fmin(r_right - 8.0, r_left + dx);
					r_bottom = fmax(r_top + 8.0, r_bottom + dy);
					break;
				case DF_EDIT_DRAG_CROP_BR:
					r_right = fmax(r_left + 8.0, r_right + dx);
					r_bottom = fmax(r_top + 8.0, r_bottom + dy);
					break;
				case DF_EDIT_DRAG_CROP_MOVE:
					r_left += dx;
					r_right += dx;
					r_top += dy;
					r_bottom += dy;
					break;
				case DF_EDIT_DRAG_NONE:
				case DF_EDIT_DRAG_COMPARE: break;
				}
				const ld_size dims = df_file_load_result_dimensions(&g_edit.loaded);
				const df_affined to_photo = affined_invert(g_edit.image_transform);
				/* Each way on its own, so a crop held at one edge still slides along it. */
				df_rectd r = g_edit.drag_start_rect;
				r = edit_limit_crop(to_photo, dims, r, (df_rectd){r_left, r.y, r_right - r_left, r.height});
				r = edit_limit_crop(to_photo, dims, r, (df_rectd){r.x, r_top, r.width, r_bottom - r_top});
				df_quadd sel = affined_quad(to_photo, quadd_from_rectd(r));
				for (size_t i = 0; i < 4; ++i)
				{
					sel.points[i].x = edit_snap_to_edge(sel.points[i].x, (double)dims.width);
					sel.points[i].y = edit_snap_to_edge(sel.points[i].y, (double)dims.height);
				}
				edit_es()->edits.crop = sel;
				edit_changed();
				return UI_DONE;
			}
			if (in->kind == UI_IN_POINTER_UP && g_edit.drag_kind != DF_EDIT_DRAG_NONE)
			{
				if (g_edit.drag_kind == DF_EDIT_DRAG_COMPARE)
				{
					g_edit.comparing = false;
					g_edit.compare_target = 0.0f;
					edit_start_anim_timer();
				}
				g_edit.drag_kind = DF_EDIT_DRAG_NONE;
				return UI_DONE;
			}
		}

		if (e->id == ID_EDIT_HISTOGRAM)
		{
			df_edit_view_state* es = edit_es();
			double* ptrs[3] = {&es->darks, &es->midtones, &es->lights};
			const int32_t hist_w = df_max_i32(1, g_edit.hist_plot.right - g_edit.hist_plot.left);
			if (in->kind == UI_IN_POINTER_MOVE && g_edit.hist_held < 0)
			{
				const int32_t reach = df_max_i32(4, (g_edit.hist_track.bottom - g_edit.hist_track.top) * 2 / 3);
				int32_t found = -1;
				int32_t nearest = reach + 1;
				if (py >= g_edit.hist_plot.top && py < g_edit.hist_track.bottom)
				{
					for (int32_t i = 0; i < 3; ++i)
					{
						const int32_t hx = g_edit.hist_plot.left +
						                   round_f64_i32(df_edit_tone_handle_position(i, *ptrs[i]) * (double)hist_w);
						const int32_t dist = abs(px - hx);
						if (dist < nearest)
						{
							nearest = dist;
							found = i;
						}
					}
				}
				if (found != g_edit.hist_hover)
				{
					g_edit.hist_hover = found;
					g_edit.block.histogram_canvas.cursor = found >= 0 ? UI_CURSOR_SIZE_H : UI_CURSOR_ARROW;
					ui_update(&g_edit.block.view, ID_EDIT_HISTOGRAM);
				}
				return UI_DONE;
			}
			if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT && g_edit.hist_hover >= 0)
			{
				if (in->clicks >= 2)
				{
					*ptrs[g_edit.hist_hover] = 0.0;
					g_edit.hist_held = -1;
					g_edit.block.histogram_canvas.cursor = UI_CURSOR_SIZE_H;
					edit_populate_controls();
					edit_changed();
					return UI_DONE;
				}
				g_edit.hist_held = g_edit.hist_hover;
				g_edit.hist_start_val = *ptrs[g_edit.hist_held];
				const int32_t hx = g_edit.hist_plot.left +
				                   round_f64_i32(
									   df_edit_tone_handle_position(g_edit.hist_held, *ptrs[g_edit.hist_held]) *
									   (double)hist_w);
				g_edit.hist_grab = px - hx;
				ui_update(&g_edit.block.view, ID_EDIT_HISTOGRAM);
				return UI_DONE;
			}
			if (in->kind == UI_IN_POINTER_MOVE && g_edit.hist_held >= 0)
			{
				const double pos = (double)(px - g_edit.hist_grab - g_edit.hist_plot.left) / (double)hist_w;
				char buf[32];
				df_format_edit_adjustment(df_edit_tone_handle_value(g_edit.hist_held, pos),
				                          dd_slice_of(buf, sizeof buf));
				*ptrs[g_edit.hist_held] = txt_to_double(df_cs(buf));
				edit_populate_controls();
				edit_changed();
				return UI_DONE;
			}
			if (in->kind == UI_IN_POINTER_UP && g_edit.hist_held >= 0)
			{
				g_edit.hist_held = -1;
				g_edit.block.histogram_canvas.cursor = g_edit.hist_hover >= 0 ? UI_CURSOR_SIZE_H : UI_CURSOR_ARROW;
				ui_update(&g_edit.block.view, ID_EDIT_HISTOGRAM);
				return UI_DONE;
			}
		}

		if (e->id == ID_EDIT_SCRUBBER_CANVAS && df_edit_view_edits_av() && g_edit.av_plan.duration > 0.0)
		{
			const float bw = g_edit.picture.scrubber_canvas.control.bounds.width;
			const float track_w = fmaxf(1.0f, bw - 2 * DF_EDIT_TRACK_PAD);
			const double dur = g_edit.av_plan.duration;
			const df_edit_view_state* es = edit_es();
			const bool down = in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT;
			if (down)
			{
				const double sx = DF_EDIT_TRACK_PAD + es->trim_start / dur * (double)track_w;
				const double end_t = es->trim_end > 0.0 ? es->trim_end : dur;
				const double ex = DF_EDIT_TRACK_PAD + end_t / dur * (double)track_w;
				const double x = (double)in->at.x;
				const bool left = x >= sx - 10.0 && x <= fmin(sx + 3.0, (sx + ex) / 2.0);
				const bool right = x >= ex - 3.0 && x <= ex + 10.0;
				g_edit.scrubber_drag = left ? 1 : right ? 2 : 3;
				g_edit.scrubber_grab = in->at.x;
				if (!edit_trim_position(&g_edit.scrubber_origin))
				{
					g_edit.scrubber_origin = 0.0;
				}
				if (g_edit.scrubber_drag != 3)
				{
					df_edit_view_trim_drag(true);
				}
			}
			if ((down || in->kind == UI_IN_POINTER_MOVE) && g_edit.scrubber_drag != 0)
			{
				const float dx = in->at.x - g_edit.scrubber_grab;
				const df_av_draft_snapshot before = g_edit.av_drag_undo;
				const double end = before.trim_end > 0.0 ? before.trim_end : dur;
				if (g_edit.scrubber_drag == 1)
				{
					const double pos = df_scrubber_time_moved(before.trim_start, dx, track_w, 0.0, dur);
					g_edit.scrubber_position = fmin(pos, fmax(before.trim_start, end - 0.01));
					if (es->trim_start != g_edit.scrubber_position)
					{
						df_edit_view_trim(g_edit.scrubber_position, before.trim_end);
					}
				}
				else if (g_edit.scrubber_drag == 2)
				{
					const double pos = df_scrubber_time_moved(end, dx, track_w, 0.0, dur);
					g_edit.scrubber_position = fmax(pos, fmin(end, before.trim_start + 0.01));
					const double out = g_edit.scrubber_position >= dur ? 0.0 : g_edit.scrubber_position;
					if (es->trim_end != out)
					{
						df_edit_view_trim(before.trim_start, out);
					}
				}
				else
				{
					g_edit.scrubber_position = df_scrubber_time_moved(0.0, in->at.x - DF_EDIT_TRACK_PAD, track_w, 0.0,
					                                                  dur);
				}
				edit_seek(g_edit.scrubber_position, true);
				df_edit_view_media_changed(false);
				return UI_DONE;
			}
			if ((in->kind == UI_IN_POINTER_UP || in->kind == UI_IN_CAPTURE_LOST) && g_edit.scrubber_drag != 0)
			{
				edit_finish_scrub(in->kind == UI_IN_CAPTURE_LOST);
				return UI_DONE;
			}
		}
		break;
	}

	case UI_EV_KEY:
		if ((e->id == ID_EDIT_CANVAS || e->id == ID_EDIT_HISTOGRAM) && e->in.input.kind == UI_IN_KEY_DOWN &&
		    e->in.input.key == UI_KEY_ESCAPE && edit_cancel_drag())
		{
			return UI_DONE;
		}
		break;

	case UI_EV_CANCEL:
	{
		df_log_slider_desc sliders[12];
		edit_get_log_sliders(sliders);
		for (int32_t i = 0; i < 12; ++i)
		{
			if (e->id == sliders[i].edit_id)
			{
				sync_log_slider_controls(&sliders[i]);
				return UI_DONE;
			}
		}
		break;
	}

	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
	{
		df_log_slider_desc sliders[12];
		edit_get_log_sliders(sliders);
		for (int32_t i = 0; i < 12; ++i)
		{
			if (e->id == sliders[i].slider_id)
			{
				g_edit.slider_tracking = (e->type == UI_EV_CHANGE);
				char buf[32];
				df_format_edit_adjustment(log_slider_to_value(e->in.number, sliders[i].min_val, sliders[i].max_val),
				                          dd_slice_of(buf, sizeof buf));
				*sliders[i].val = df_clamp_f64(txt_to_double(df_cs(buf)), sliders[i].min_val, sliders[i].max_val);
				sync_log_slider_controls(&sliders[i]);
				edit_changed();
				return UI_DONE;
			}
			if (e->id == sliders[i].edit_id)
			{
				*sliders[i].val = df_clamp_f64(txt_to_double(e->in.text), sliders[i].min_val, sliders[i].max_val);
				if (e->type == UI_EV_COMMIT)
				{
					sync_log_slider_controls(&sliders[i]);
				}
				else
				{
					/* The text is still being typed: it is left as it is until it is committed. */
					sync_log_slider_position(&sliders[i]);
				}
				edit_changed();
				return UI_DONE;
			}
		}

		df_settings* st = df_setting();
		if (e->id == ID_EDIT_JPEG_QUALITY || e->id == ID_EDIT_JPEG_QUALITY_NUMBER)
		{
			st->jpeg_save_quality = (int32_t)e->in.number;
			edit_sync_quality(ID_EDIT_JPEG_QUALITY, ID_EDIT_JPEG_QUALITY_NUMBER, &g_edit.block.jpeg_quality_slider,
			                  &g_edit.block.jpeg_quality_number, st->jpeg_save_quality);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_WEBP_QUALITY || e->id == ID_EDIT_WEBP_QUALITY_NUMBER)
		{
			st->webp_quality = (int32_t)e->in.number;
			edit_sync_quality(ID_EDIT_WEBP_QUALITY, ID_EDIT_WEBP_QUALITY_NUMBER, &g_edit.block.webp_quality_slider,
			                  &g_edit.block.webp_quality_number, st->webp_quality);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_JXL_QUALITY || e->id == ID_EDIT_JXL_QUALITY_NUMBER)
		{
			st->jxl_quality = (int32_t)e->in.number;
			edit_sync_quality(ID_EDIT_JXL_QUALITY, ID_EDIT_JXL_QUALITY_NUMBER, &g_edit.block.jxl_quality_slider,
			                  &g_edit.block.jxl_quality_number, st->jxl_quality);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_AVIF_QUALITY || e->id == ID_EDIT_AVIF_QUALITY_NUMBER)
		{
			st->avif_quality = (int32_t)e->in.number;
			edit_sync_quality(ID_EDIT_AVIF_QUALITY, ID_EDIT_AVIF_QUALITY_NUMBER, &g_edit.block.avif_quality_slider,
			                  &g_edit.block.avif_quality_number, st->avif_quality);
			return UI_DONE;
		}
		break;
	}

	case UI_EV_TOGGLE:
	{
		df_settings* st = df_setting();
		if (e->id == ID_EDIT_REMOVE_SOUND)
		{
			const bool val = (e->in.value != 0);
			const df_av_draft_snapshot before = {edit_es()->trim_start, edit_es()->trim_end, !val,
			                                     edit_es()->quarter_turns};
			edit_es()->remove_sound = val;
			if (df_edit_view_edits_av() && !av_draft_snapshot_eq(before, edit_current_av_snapshot()))
			{
				edit_push_av_undo(before);
			}
			edit_av_changed(DF_AV_CHANGE_LAYOUT);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_BACKUP_CHECK)
		{
			st->create_originals = (e->in.value != 0);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_INDEX_FIRST_CHECK)
		{
			st->media_index_first = (e->in.value != 0);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_REPAIR_CHECK)
		{
			st->media_repair = (e->in.value != 0);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_WEBP_LOSSLESS)
		{
			st->webp_lossless = (e->in.value != 0);
			ui_enable(view, ID_EDIT_WEBP_QUALITY, !st->webp_lossless);
			ui_enable(view, ID_EDIT_WEBP_QUALITY_NUMBER, !st->webp_lossless);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_JXL_LOSSLESS)
		{
			st->jxl_lossless = (e->in.value != 0);
			ui_enable(view, ID_EDIT_JXL_QUALITY, !st->jxl_lossless);
			ui_enable(view, ID_EDIT_JXL_QUALITY_NUMBER, !st->jxl_lossless);
			return UI_DONE;
		}
		if (e->id == ID_EDIT_AVIF_LOSSLESS)
		{
			st->avif_lossless = (e->in.value != 0);
			ui_enable(view, ID_EDIT_AVIF_QUALITY, !st->avif_lossless);
			ui_enable(view, ID_EDIT_AVIF_QUALITY_NUMBER, !st->avif_lossless);
			return UI_DONE;
		}
		break;
	}

	case UI_EV_PRESS:
		if (e->id == ID_EDIT_PLAY_BTN)
		{
			df_view_state_play(edit_vs());
			return UI_DONE;
		}
		if (e->id == ID_EDIT_TRIM_RESET)
		{
			df_edit_view_trim_clear();
			return UI_DONE;
		}
		if (e->id == ID_EDIT_TURN_LEFT)
		{
			df_edit_view_rotate_anticlockwise();
			return UI_DONE;
		}
		if (e->id == ID_EDIT_TURN_RIGHT)
		{
			df_edit_view_rotate_clockwise();
			return UI_DONE;
		}
		if (e->id == ID_EDIT_TURN_RESET)
		{
			df_edit_view_rotate_reset();
			return UI_DONE;
		}
		break;

	case UI_Q_TOOLTIP:
		if (e->id == ID_EDIT_CANVAS && recti_contains(g_edit.compare_handle, (int32_t)g_edit.picture.canvas.pointer.x,
		                                              (int32_t)g_edit.picture.canvas.pointer.y))
		{
			ui_reply_text(reply, df_tt(DF_T_COMPARE));
			ui_reply_detail(reply, df_tt(DF_T_EDIT_COMPARE_TOOLTIP));
			return UI_ANSWERED;
		}
		if (e->id == ID_EDIT_HISTOGRAM && g_edit.hist_hover >= 0 && g_edit.hist_held < 0)
		{
			const df_edit_view_state* es = edit_es();
			const df_text_id labels[3] = {DF_T_DARKS, DF_T_MIDTONES, DF_T_LIGHTS};
			const double vals[3] = {es->darks, es->midtones, es->lights};
			char vbuf[32];
			char tip[DF_LINE_CAP];
			const dd_string lbl = df_tt(labels[g_edit.hist_hover]);
			const dd_string vstr = df_format_edit_adjustment(vals[g_edit.hist_hover], dd_slice_of(vbuf, sizeof vbuf));
			snprintf(tip, sizeof tip, "%.*s: %.*s", (int)lbl.len, (const char*)lbl.p, (int)vstr.len,
			         (const char*)vstr.p);
			ui_reply_text(reply, df_cs(tip));
			return UI_ANSWERED;
		}
		break;

	case UI_Q_SNAPSHOT:
		if (e->id == ID_EDIT_CANVAS)
		{
			ui_access_node node;
			memset(&node, 0, sizeof node);
			node.key = 1;
			node.name = df_tt(DF_T_EDITING_TITLE);
			node.bounds = (ld_rectf){0.0f, 0.0f, g_edit.picture.canvas.control.bounds.width,
			                         g_edit.picture.canvas.control.bounds.height};
			node.role = UI_ROLE_IMAGE;
			node.parent = UINT32_MAX;
			ui_reply_node(reply, &node);
			return UI_ANSWERED;
		}
		break;

	default: break;
	}

	return df_frame_common_event(view, e, reply);
}

/* ---- View Definition ----------------------------------------------------------------------------------------- */

static const ui_def edit_picture_def[] = {
	{.kind = UI_SWITCH,
     .id = ID_EDIT_MAIN_SWITCH,
     .children = 2,
     .grow = 1,
     .align = UI_ALIGN_STRETCH,
     .state = offsetof(df_edit_canvas_block, main_switch)},
	{.kind = UI_CANVAS,
     .id = ID_EDIT_CANVAS,
     .grow = 1,
     .state = offsetof(df_edit_canvas_block, canvas),
     .flags = UI_FOCUSABLE},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .pad = 8, .gap = DF_GAP_CONTROL},
	{.kind = UI_CANVAS,
     .id = ID_EDIT_MEDIA_CANVAS,
     .grow = 1,
     .state = offsetof(df_edit_canvas_block, media_canvas),
     .flags = UI_FOCUSABLE},
	{.kind = UI_ROW, .children = 2, .gap = 6},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_PLAY_BTN,
     .label = DF_T_COMMAND_PLAY,
     .state = offsetof(df_edit_canvas_block, play_btn),
     .icon = DF_ICON_PLAY,
     .style = UI_BUTTON_ICON},
	{.kind = UI_CANVAS,
     .id = ID_EDIT_SCRUBBER_CANVAS,
     .height = DF_EDIT_SCRUBBER_HEIGHT,
     .grow = 1,
     .state = offsetof(df_edit_canvas_block, scrubber_canvas)},
};

static const ui_def edit_panel_def[] = {
	{.kind = UI_SCROLL,
     .id = ID_EDIT_PANEL_SCROLL,
     .children = 1,
     .state = offsetof(df_edit_view_block, panel_scroll),
     .style = UI_SCROLL_VERTICAL},
	{.kind = UI_COLUMN, .children = 10, .pad = 8, .gap = DF_GAP_CONTROL},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_edit_view_block, header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_EDIT_INFO_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_EDIT,
     .state = offsetof(df_edit_view_block, info_icon)},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_COMMAND_EDIT,
     .state = offsetof(df_edit_view_block, info_title)},
	{.kind = UI_LABEL,
     .id = ID_EDIT_INFO,
     .state = offsetof(df_edit_view_block, info_label),
     .label = DF_T_EDIT_INFO,
     .flags = UI_WRAP},
	{.kind = UI_COLUMN,
     .id = ID_EDIT_GEO_GROUP,
     .children = 7,
     .gap = DF_GAP_COMPACT,
     .state = offsetof(df_edit_view_block, geo_group)},
	{.kind = UI_LABEL, .label = DF_T_STRAIGHTEN, .state = (uint32_t)offsetof(df_edit_view_block, lbl[0])},
	{.kind = UI_ROW, .children = 2, .gap = 6},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_STRAIGHTEN_SLIDER,
     .grow = 1,
     .state = offsetof(df_edit_view_block, straighten_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_STRAIGHTEN_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, straighten_edit),
     .buffer = offsetof(df_edit_view_block, straighten_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->straighten_buf)},
	{.kind = UI_LABEL, .label = DF_T_PERSPECTIVE_HORIZONTAL, .state = (uint32_t)offsetof(df_edit_view_block, lbl[1])},
	{.kind = UI_ROW, .children = 2, .gap = 6},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_PERSP_H_SLIDER,
     .grow = 1,
     .state = offsetof(df_edit_view_block, persp_h_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_PERSP_H_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, persp_h_edit),
     .buffer = offsetof(df_edit_view_block, persp_h_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->persp_h_buf)},
	{.kind = UI_LABEL, .label = DF_T_PERSPECTIVE_VERTICAL, .state = (uint32_t)offsetof(df_edit_view_block, lbl[2])},
	{.kind = UI_ROW, .children = 2, .gap = 6},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_PERSP_V_SLIDER,
     .grow = 1,
     .state = offsetof(df_edit_view_block, persp_v_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_PERSP_V_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, persp_v_edit),
     .buffer = offsetof(df_edit_view_block, persp_v_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->persp_v_buf)},
	{.kind = UI_ROW, .children = 5, .gap = 4},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_ROTATE_CCW,
     .state = offsetof(df_edit_view_block, rotate_ccw_btn),
     .icon = DF_ICON_ROTATE_ANTICLOCKWISE,
     .command = DF_CMD_TOOL_ROTATE_ANTICLOCKWISE,
     .style = UI_BUTTON_ICON},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_ROTATE_CW,
     .state = offsetof(df_edit_view_block, rotate_cw_btn),
     .icon = DF_ICON_ROTATE_CLOCKWISE,
     .command = DF_CMD_TOOL_ROTATE_CLOCKWISE,
     .style = UI_BUTTON_ICON},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_AUTO_STRAIGHTEN,
     .state = offsetof(df_edit_view_block, auto_straighten_btn),
     .icon = DF_ICON_LIGHTBULB,
     .command = DF_CMD_EDIT_ITEM_AUTO_STRAIGHTEN,
     .style = UI_BUTTON_ICON},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_AUTO_DOCUMENT,
     .state = offsetof(df_edit_view_block, auto_document_btn),
     .icon = DF_ICON_SCAN_TEXT,
     .command = DF_CMD_EDIT_ITEM_AUTO_DOCUMENT,
     .style = UI_BUTTON_ICON},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_ROTATE_RESET,
     .state = offsetof(df_edit_view_block, rotate_reset_btn),
     .icon = DF_ICON_UNDO,
     .command = DF_CMD_TOOL_ROTATE_RESET,
     .style = UI_BUTTON_ICON},
	{.kind = UI_SEPARATOR, .id = ID_EDIT_COLOR_DIVIDER, .state = offsetof(df_edit_view_block, color_divider)},
	{.kind = UI_COLUMN,
     .id = ID_EDIT_COLOR_GROUP,
     .children = 12,
     .gap = DF_GAP_COMPACT,
     .state = offsetof(df_edit_view_block, color_group)},
	{.kind = UI_LABEL,
     .label = DF_T_COLOR,
     .style = UI_TEXT_HEADING,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[3])},
	{.kind = UI_CANVAS,
     .id = ID_EDIT_HISTOGRAM,
     .height = DF_EDIT_HISTOGRAM_PAD + DF_EDIT_HISTOGRAM_PLOT_H + DF_EDIT_HISTOGRAM_TRACK_H,
     .state = offsetof(df_edit_view_block, histogram_canvas)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL, .width = 88, .label = DF_T_VIBRANCE, .state = (uint32_t)offsetof(df_edit_view_block, lbl[4])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_VIBRANCE_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, vibrance_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_VIBRANCE_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, vibrance_edit),
     .buffer = offsetof(df_edit_view_block, vibrance_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->vibrance_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL, .width = 88, .label = DF_T_DARKS, .state = (uint32_t)offsetof(df_edit_view_block, lbl[5])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_DARKS_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, darks_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_DARKS_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, darks_edit),
     .buffer = offsetof(df_edit_view_block, darks_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->darks_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL, .width = 88, .label = DF_T_MIDTONES, .state = (uint32_t)offsetof(df_edit_view_block, lbl[6])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_MIDTONES_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, midtones_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_MIDTONES_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, midtones_edit),
     .buffer = offsetof(df_edit_view_block, midtones_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->midtones_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL, .width = 88, .label = DF_T_LIGHTS, .state = (uint32_t)offsetof(df_edit_view_block, lbl[7])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_LIGHTS_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, lights_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_LIGHTS_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, lights_edit),
     .buffer = offsetof(df_edit_view_block, lights_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->lights_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL, .width = 88, .label = DF_T_CONTRAST, .state = (uint32_t)offsetof(df_edit_view_block, lbl[8])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_CONTRAST_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, contrast_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_CONTRAST_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, contrast_edit),
     .buffer = offsetof(df_edit_view_block, contrast_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->contrast_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL, .width = 88, .label = DF_T_BRIGHTNESS, .state = (uint32_t)offsetof(df_edit_view_block, lbl[9])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_BRIGHTNESS_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, brightness_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_BRIGHTNESS_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, brightness_edit),
     .buffer = offsetof(df_edit_view_block, brightness_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->brightness_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL, .width = 88, .label = DF_T_SATURATION, .state = (uint32_t)offsetof(df_edit_view_block, lbl[10])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_SATURATION_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, saturation_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_SATURATION_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, saturation_edit),
     .buffer = offsetof(df_edit_view_block, saturation_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->saturation_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 88,
     .label = DF_T_TEMPERATURE,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[11])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_TEMPERATURE_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, temperature_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_TEMPERATURE_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, temperature_edit),
     .buffer = offsetof(df_edit_view_block, temperature_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->temperature_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL, .width = 88, .label = DF_T_TINT, .state = (uint32_t)offsetof(df_edit_view_block, lbl[12])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_TINT_SLIDER,
     .width = 48,
     .grow = 1,
     .state = offsetof(df_edit_view_block, tint_slider),
     .min = -(double)DF_EDIT_LOG_SLIDER_RANGE,
     .max = (double)DF_EDIT_LOG_SLIDER_RANGE},
	{.kind = UI_EDIT,
     .id = ID_EDIT_TINT_EDIT,
     .width = 56,
     .state = offsetof(df_edit_view_block, tint_edit),
     .buffer = offsetof(df_edit_view_block, tint_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->tint_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 4},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_AUTO_COLOR,
     .state = offsetof(df_edit_view_block, auto_color_btn),
     .icon = DF_ICON_LIGHTBULB,
     .command = DF_CMD_EDIT_ITEM_AUTO_COLOR,
     .style = UI_BUTTON_ICON},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_COLOR_RESET,
     .state = offsetof(df_edit_view_block, color_reset_btn),
     .icon = DF_ICON_UNDO,
     .command = DF_CMD_EDIT_ITEM_COLOR_RESET,
     .style = UI_BUTTON_ICON},
	{.kind = UI_COLUMN,
     .id = ID_EDIT_TRIM_GROUP,
     .children = 3,
     .gap = DF_GAP_COMPACT,
     .state = offsetof(df_edit_view_block, trim_group)},
	{.kind = UI_LABEL,
     .label = DF_T_EDIT_TRIM_TITLE,
     .style = UI_TEXT_HEADING,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[13])},
	{.kind = UI_LABEL,
     .label = DF_T_EDIT_TRIM_HINT,
     .flags = UI_WRAP,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[14])},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_TRIM_RESET,
     .state = offsetof(df_edit_view_block, trim_reset_btn),
     .label = DF_T_EDIT_TRIM_CLEAR,
     .icon = DF_ICON_UNDO},
	{.kind = UI_CHECK,
     .id = ID_EDIT_REMOVE_SOUND,
     .state = offsetof(df_edit_view_block, remove_sound_check),
     .label = DF_T_EDIT_REMOVE_SOUND},
	{.kind = UI_COLUMN,
     .id = ID_EDIT_TURN_GROUP,
     .children = 2,
     .gap = DF_GAP_COMPACT,
     .state = offsetof(df_edit_view_block, turn_group)},
	{.kind = UI_LABEL,
     .label = DF_T_EDIT_TURN_TITLE,
     .style = UI_TEXT_HEADING,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[15])},
	{.kind = UI_ROW, .children = 3, .gap = 4},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_TURN_LEFT,
     .state = offsetof(df_edit_view_block, turn_left_btn),
     .label = DF_T_EDIT_ROTATE_LEFT,
     .icon = DF_ICON_ROTATE_ANTICLOCKWISE},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_TURN_RIGHT,
     .state = offsetof(df_edit_view_block, turn_right_btn),
     .label = DF_T_EDIT_ROTATE_RIGHT,
     .icon = DF_ICON_ROTATE_CLOCKWISE},
	{.kind = UI_BUTTON,
     .id = ID_EDIT_TURN_RESET,
     .state = offsetof(df_edit_view_block, turn_reset_btn),
     .label = DF_T_COMMAND_ROTATE_RESET,
     .icon = DF_ICON_UNDO},
	{.kind = UI_LABEL,
     .id = ID_EDIT_NOTE,
     .state = offsetof(df_edit_view_block, note_label),
     .buffer = offsetof(df_edit_view_block, note_buf),
     .capacity = sizeof(((df_edit_view_block*)0)->note_buf),
     .flags = UI_WRAP | UI_HIDDEN},
	{.kind = UI_SEPARATOR, .id = ID_EDIT_SAVE_DIVIDER, .state = offsetof(df_edit_view_block, save_divider)},
	{.kind = UI_COLUMN, .children = 5, .gap = DF_GAP_COMPACT},
	{.kind = UI_LABEL,
     .label = DF_T_OPTIONS_SAVE_OPTIONS,
     .style = UI_TEXT_HEADING,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[16])},
	{.kind = UI_CHECK,
     .id = ID_EDIT_BACKUP_CHECK,
     .state = offsetof(df_edit_view_block, backup_check),
     .label = DF_T_OPTIONS_BACKUP_COPY},
	{.kind = UI_CHECK,
     .id = ID_EDIT_INDEX_FIRST_CHECK,
     .state = offsetof(df_edit_view_block, index_first_check),
     .label = DF_T_EDIT_INDEX_FIRST},
	{.kind = UI_CHECK,
     .id = ID_EDIT_REPAIR_CHECK,
     .state = offsetof(df_edit_view_block, repair_check),
     .label = DF_T_EDIT_REPAIR},
	{.kind = UI_COLUMN,
     .id = ID_EDIT_QUALITY_GROUP,
     .children = 7,
     .gap = DF_GAP_COMPACT,
     .state = offsetof(df_edit_view_block, quality_group)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 128,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_JPEG_QUALITY,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[17])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_JPEG_QUALITY,
     .width = 48,
     .label = DF_T_OPTIONS_JPEG_QUALITY,
     .grow = 1,
     .state = offsetof(df_edit_view_block, jpeg_quality_slider),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_NUMBER,
     .id = ID_EDIT_JPEG_QUALITY_NUMBER,
     .label = DF_T_OPTIONS_JPEG_QUALITY,
     .width = 56,
     .style = UI_NUMBER_PLAIN,
     .state = offsetof(df_edit_view_block, jpeg_quality_number),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 128,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_WEBP_QUALITY,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[18])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_WEBP_QUALITY,
     .width = 48,
     .label = DF_T_OPTIONS_WEBP_QUALITY,
     .grow = 1,
     .state = offsetof(df_edit_view_block, webp_quality_slider),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_NUMBER,
     .id = ID_EDIT_WEBP_QUALITY_NUMBER,
     .label = DF_T_OPTIONS_WEBP_QUALITY,
     .width = 56,
     .style = UI_NUMBER_PLAIN,
     .state = offsetof(df_edit_view_block, webp_quality_number),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_EDIT_WEBP_LOSSLESS,
     .state = offsetof(df_edit_view_block, webp_lossless_check),
     .label = DF_T_LOSSLESS_COMPRESSION},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 128,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_JXL_QUALITY,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[19])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_JXL_QUALITY,
     .width = 48,
     .label = DF_T_OPTIONS_JXL_QUALITY,
     .grow = 1,
     .state = offsetof(df_edit_view_block, jxl_quality_slider),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_NUMBER,
     .id = ID_EDIT_JXL_QUALITY_NUMBER,
     .label = DF_T_OPTIONS_JXL_QUALITY,
     .width = 56,
     .style = UI_NUMBER_PLAIN,
     .state = offsetof(df_edit_view_block, jxl_quality_number),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_EDIT_JXL_LOSSLESS,
     .state = offsetof(df_edit_view_block, jxl_lossless_check),
     .label = DF_T_LOSSLESS_COMPRESSION},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 128,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_AVIF_QUALITY,
     .state = (uint32_t)offsetof(df_edit_view_block, lbl[20])},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_EDIT_AVIF_QUALITY,
     .width = 48,
     .label = DF_T_OPTIONS_AVIF_QUALITY,
     .grow = 1,
     .state = offsetof(df_edit_view_block, avif_quality_slider),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_NUMBER,
     .id = ID_EDIT_AVIF_QUALITY_NUMBER,
     .label = DF_T_OPTIONS_AVIF_QUALITY,
     .width = 56,
     .style = UI_NUMBER_PLAIN,
     .state = offsetof(df_edit_view_block, avif_quality_number),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_EDIT_AVIF_LOSSLESS,
     .state = offsetof(df_edit_view_block, avif_lossless_check),
     .label = DF_T_LOSSLESS_COMPRESSION},
};

/* The view's rows are its own from the start: its controls take updates before any window shows it. */
static df_edit_view_module g_edit = {
	.block = {.view = {.def = edit_panel_def,
                       .count = (uint32_t)(sizeof edit_panel_def / sizeof edit_panel_def[0]),
                       .size = (uint32_t)sizeof(df_edit_view_block),
                       .name = DD_STR("edit_controls")},
              .histogram_canvas = {.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS | UI_CANVAS_SNAPSHOT}},
	.picture = {.view = {.def = edit_picture_def,
                         .count = (uint32_t)(sizeof edit_picture_def / sizeof edit_picture_def[0]),
                         .size = (uint32_t)sizeof(df_edit_canvas_block),
                         .name = DD_STR("edit")},
                .canvas = {.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS | UI_CANVAS_STEP |
                                    UI_CANVAS_SNAPSHOT},
                .scrubber_canvas = {.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_SNAPSHOT},
                .media_canvas = {.wants = UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_SNAPSHOT}},
};

static ui_view* edit_view_get(void)
{
	return &g_edit.picture.view;
}

ui_view* df_edit_panel_view(void)
{
	return &g_edit.block.view;
}

const df_view_ops df_view_edit_ops = {
	.type = DF_VIEW_TYPE_EDIT,
	.view = edit_view_get,
	.fn = edit_view_fn,
	.activate = edit_activate,
	.deactivate = edit_deactivate,
	.refresh = edit_refresh,
	.display_changed = edit_display_changed,
	.can_exit = edit_can_exit,
	.escape = edit_escape,
	.exit = edit_exit,
	.title = edit_title,
	.status = edit_status,
	.bars = edit_bars,
	.key_down = edit_key_down,
};

struct df_av_edits df_edit_view_av_draft(void)
{
	return edit_av_draft();
}

bool df_edit_view_preview_mode(void)
{
	return edit_es()->preview_mode;
}

const df_edit_histogram* df_edit_view_histogram(void)
{
	return edit_get_histogram();
}

float df_edit_view_compare_position(void)
{
	return g_edit.compare_val;
}

bool df_edit_view_av_plan_pending(void)
{
	return g_edit.av_plan_pending;
}

const df_av_edit_plan* df_edit_view_av_plan(void)
{
	return &g_edit.av_plan;
}

void df_edit_view_remove_sound(bool remove)
{
	const df_av_draft_snapshot before = edit_current_av_snapshot();
	edit_es()->remove_sound = remove;
	if (df_edit_view_edits_av() && !av_draft_snapshot_eq(before, edit_current_av_snapshot()))
	{
		edit_push_av_undo(before);
	}
	g_edit.block.remove_sound_check.value = remove ? UI_CHECK_ON : UI_CHECK_OFF;
	if (ui_view_shown(&g_edit.block.view))
	{
		ui_update(&g_edit.block.view, ID_EDIT_REMOVE_SOUND);
	}
}

uint32_t df_edit_view_histogram_id_for_tests(void)
{
	return ID_EDIT_HISTOGRAM;
}

ui_canvas_state* df_edit_view_histogram_canvas_for_tests(void)
{
	return &g_edit.block.histogram_canvas;
}

uint32_t df_edit_view_canvas_id_for_tests(void)
{
	return ID_EDIT_CANVAS;
}

ui_canvas_state* df_edit_view_canvas_for_tests(void)
{
	return &g_edit.picture.canvas;
}

ld_rect df_edit_view_compare_handle_for_tests(void)
{
	return g_edit.compare_handle;
}

void df_edit_view_settle_compare_for_tests(void)
{
	g_edit.compare_val = g_edit.compare_target;
	g_edit.comparing = false;
}

void df_edit_view_post_save_selection_for_tests(dd_view_u8 payload)
{
	const ui_event event = {.type = UI_EV_POSTED, .in.posted = {.token = g_edit.picker_token, .payload = payload}};
	(void)edit_view_fn(NULL, &g_edit.picture.view, &event, NULL);
}

void df_edit_view_set_brightness_for_tests(double v)
{
	edit_es()->brightness = v;
	edit_es()->edits.brightness = v;
	edit_changed();
}

void df_edit_view_set_straighten_for_tests(double v)
{
	edit_es()->straighten = v;
	edit_changed();
}

uint32_t df_edit_view_brightness_edit_id_for_tests(void)
{
	return ID_EDIT_BRIGHTNESS_EDIT;
}

const char* df_edit_view_brightness_text_for_tests(void)
{
	return g_edit.block.brightness_buf;
}

double df_edit_view_brightness_for_tests(void)
{
	return edit_es()->brightness;
}

df_quadd df_edit_view_crop_for_tests(void)
{
	return edit_es()->edits.crop;
}

df_rectd df_edit_view_crop_bounds_for_tests(void)
{
	return g_edit.crop_bounds;
}

double df_edit_view_darks_for_tests(void)
{
	return edit_es()->darks;
}

double df_edit_view_edits_darks_for_tests(void)
{
	return edit_es()->edits.darks;
}
