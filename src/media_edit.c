// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A photo's edits applied to its pixels, a byte a channel or sixteen bits: perspective,
// straightening, crop and scale - resampled with Catmull-Rom, as the edit preview draws - and then the
// colour adjustments, which an HDR picture's signal takes as its SDR rendition is shown taking them, and
// colours an ICC profile describes as their sRGB rendition is.

#include "media_edit.h"

#include "libdesktop/draw/grade.h"
#include "libdesktop/draw/surface.h"
#include "libfiles/icc.h"

#include <math.h>
#include <string.h>

static const double DF_EDIT_PI = 3.14159265358979323846;

static inline bool edit_is_zero(double v)
{
	return fabs(v) < 1e-6;
}

static inline bool edit_equiv(double a, double b)
{
	return fabs(a - b) < 1e-6;
}

static inline double edit_to_radian(double deg)
{
	return deg * DF_EDIT_PI / 180.0;
}

static inline int32_t edit_round_i32(double v)
{
	return (int32_t)llround(v);
}

typedef struct df_affined
{
	double m11;
	double m12;
	double m21;
	double m22;
	double dx;
	double dy;
} df_affined;

static df_affined df_affined_identity(void)
{
	return (df_affined){1.0, 0.0, 0.0, 1.0, 0.0, 0.0};
}

static df_affined df_affined_mul(df_affined a, df_affined b)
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

static df_affined df_affined_translate(df_affined a, df_pointd offset)
{
	const df_affined t = {1.0, 0.0, 0.0, 1.0, offset.x, offset.y};
	return df_affined_mul(a, t);
}

static df_affined df_affined_scale(df_affined a, double s)
{
	const df_affined t = {s, 0.0, 0.0, s, 0.0, 0.0};
	return df_affined_mul(a, t);
}

static df_affined df_affined_rotate(df_affined a, double degrees)
{
	const double rad = edit_to_radian(degrees);
	const double c = cos(rad);
	const double s = sin(rad);
	const df_affined t = {c, s, -s, c, 0.0, 0.0};
	return df_affined_mul(a, t);
}

static df_affined df_affined_invert(df_affined a)
{
	const double det = a.m11 * a.m22 - a.m12 * a.m21;
	if (fabs(det) < 1e-12)
	{
		return df_affined_identity();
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

static df_pointd df_affined_transform_point(df_affined a, df_pointd p)
{
	return (df_pointd){p.x * a.m11 + p.y * a.m21 + a.dx, p.x * a.m12 + p.y * a.m22 + a.dy};
}

static df_quadd df_affined_transform_quad(df_affined a, df_quadd q)
{
	df_quadd r;
	for (int i = 0; i < 4; ++i)
	{
		r.points[i] = df_affined_transform_point(a, q.points[i]);
	}
	return r;
}

static inline double edit_min_f64(double a, double b)
{
	return a < b ? a : b;
}

static draw_simple_transform to_simple_transform(const df_image_edits* pe)
{
	const double a = df_image_edits_rotation_angle(pe);

	if (edit_equiv(a, -90.0) || edit_equiv(a, 270.0))
	{
		return DRAW_SIMPLE_ROT_270;
	}

	if (edit_equiv(a, 90.0) || edit_equiv(a, -270.0))
	{
		return DRAW_SIMPLE_ROT_90;
	}

	if (edit_equiv(a, 180.0) || edit_equiv(a, -180.0))
	{
		return DRAW_SIMPLE_ROT_180;
	}

	return DRAW_SIMPLE_NONE;
}

/* Pixels are four channels, a byte each or sixteen bits each, the fourth alpha where the format has it:
   what follows treats the three colour channels alike, so their order does not matter to it. */

/* get_pixel answers transparent black outside the surface, so an interpolated edge sample would drag
   every rotated, straightened or perspective-corrected border toward black. Clamp to the edge instead. */
static inline const uint8_t* clamped_pixel_u8(const dd_image_view* src, int32_t x, int32_t y)
{
	const int32_t cx = df_clamp_i32(x, 0, src->width - 1);
	const int32_t cy = df_clamp_i32(y, 0, src->height - 1);
	return src->pixels + (ptrdiff_t)cy * src->stride + (size_t)cx * 4u;
}

static inline const uint16_t* clamped_pixel_u16(const dd_image_view* src, int32_t x, int32_t y)
{
	const int32_t cx = df_clamp_i32(x, 0, src->width - 1);
	const int32_t cy = df_clamp_i32(y, 0, src->height - 1);
	return (const uint16_t*)(src->pixels + (ptrdiff_t)cy * src->stride) + (size_t)cx * 4u;
}

/* A pixel where it lies, or transparent black outside the surface, as get_pixel answers. */
static inline void copy_pixel_u8(const dd_image_view* src, int32_t x, int32_t y, uint8_t* out)
{
	if (x < 0 || y < 0 || x >= src->width || y >= src->height)
	{
		out[0] = 0;
		out[1] = 0;
		out[2] = 0;
		out[3] = 0;
		return;
	}
	memcpy(out, src->pixels + (ptrdiff_t)y * src->stride + (size_t)x * 4u, 4u);
}

static inline void copy_pixel_u16(const dd_image_view* src, int32_t x, int32_t y, uint16_t* out)
{
	if (x < 0 || y < 0 || x >= src->width || y >= src->height)
	{
		out[0] = 0;
		out[1] = 0;
		out[2] = 0;
		out[3] = 0;
		return;
	}
	memcpy(out, (const uint16_t*)(src->pixels + (ptrdiff_t)y * src->stride) + (size_t)x * 4u, 4u * sizeof(uint16_t));
}

static inline double catmull_rom_weight(double t)
{
	const double a = fabs(t);
	if (a < 1.0)
	{
		return ((1.5 * a - 2.5) * a) * a + 1.0;
	}
	if (a < 2.0)
	{
		return ((-0.5 * a + 2.5) * a - 4.0) * a + 2.0;
	}
	return 0.0;
}

/* Catmull-Rom, the same sampler the edit preview draws with, so a saved straighten keeps the detail
   the preview showed rather than the extra softening bilinear leaves behind. */
static void sample_catmull_rom_u8(const dd_image_view* src, double x, double y, bool has_alpha, uint8_t* out)
{
	const double maximum = 255.0;
	const double left_f = floor(x);
	const double top_f = floor(y);
	const int32_t left = (int32_t)left_f;
	const int32_t top = (int32_t)top_f;
	const double offset_x = x - left_f;
	const double offset_y = y - top_f;

	double weights_x[4];
	double weights_y[4];

	for (int32_t i = 0; i < 4; ++i)
	{
		weights_x[i] = catmull_rom_weight(offset_x - (double)(i - 1));
		weights_y[i] = catmull_rom_weight(offset_y - (double)(i - 1));
	}

	double colour[3] = {0.0, 0.0, 0.0};
	double alpha = 0.0;

	for (int32_t j = 0; j < 4; ++j)
	{
		for (int32_t i = 0; i < 4; ++i)
		{
			const uint8_t* c = clamped_pixel_u8(src, left + i - 1, top + j - 1);
			const double weight = weights_x[i] * weights_y[j];
			/* Filtering straight alpha would let a transparent pixel pull its colour into the result. */
			const double coverage = has_alpha ? weight * ((double)c[3] / maximum) : weight;

			for (int32_t channel = 0; channel < 3; ++channel)
			{
				colour[channel] += (double)c[channel] * coverage;
			}
			alpha += coverage;
		}
	}

	if (alpha > 1e-6)
	{
		for (int32_t channel = 0; channel < 3; ++channel)
		{
			colour[channel] /= alpha;
		}
	}

	for (int32_t channel = 0; channel < 3; ++channel)
	{
		out[channel] = (uint8_t)df_clamp_f64(round(colour[channel]), 0.0, maximum);
	}

	out[3] = (uint8_t)(has_alpha ? df_clamp_f64(round(alpha * maximum), 0.0, maximum) : maximum);
}

static void sample_catmull_rom_u16(const dd_image_view* src, double x, double y, bool has_alpha, uint16_t* out)
{
	const double maximum = 65535.0;
	const double left_f = floor(x);
	const double top_f = floor(y);
	const int32_t left = (int32_t)left_f;
	const int32_t top = (int32_t)top_f;
	const double offset_x = x - left_f;
	const double offset_y = y - top_f;

	double weights_x[4];
	double weights_y[4];

	for (int32_t i = 0; i < 4; ++i)
	{
		weights_x[i] = catmull_rom_weight(offset_x - (double)(i - 1));
		weights_y[i] = catmull_rom_weight(offset_y - (double)(i - 1));
	}

	double colour[3] = {0.0, 0.0, 0.0};
	double alpha = 0.0;

	for (int32_t j = 0; j < 4; ++j)
	{
		for (int32_t i = 0; i < 4; ++i)
		{
			const uint16_t* c = clamped_pixel_u16(src, left + i - 1, top + j - 1);
			const double weight = weights_x[i] * weights_y[j];
			/* Filtering straight alpha would let a transparent pixel pull its colour into the result. */
			const double coverage = has_alpha ? weight * ((double)c[3] / maximum) : weight;

			for (int32_t channel = 0; channel < 3; ++channel)
			{
				colour[channel] += (double)c[channel] * coverage;
			}
			alpha += coverage;
		}
	}

	if (alpha > 1e-6)
	{
		for (int32_t channel = 0; channel < 3; ++channel)
		{
			colour[channel] /= alpha;
		}
	}

	for (int32_t channel = 0; channel < 3; ++channel)
	{
		out[channel] = (uint16_t)df_clamp_f64(round(colour[channel]), 0.0, maximum);
	}

	out[3] = (uint16_t)(has_alpha ? df_clamp_f64(round(alpha * maximum), 0.0, maximum) : maximum);
}

static bool is_cancelled(const df_cancel* cancel, uint32_t cancel_gen)
{
	return cancel != NULL && df_cancelled(cancel, cancel_gen);
}

static const df_image* grade_surface(const df_image* surface_result, const draw_grade* grade, const df_cancel* cancel,
                                     uint32_t cancel_gen, const lf_hdr_description* hdr, dd_view_u8 profile)
{
	const dd_image_view res_view = df_image_view(surface_result);

	if (hdr != NULL && draw_pixel_is_wide(res_view.format))
	{
		/* An HDR picture's colour is changed as its SDR rendition - what the edit shows - is: the rendition is
		   adjusted, and the signal's light scaled to match, so what lies above SDR white keeps its headroom over
		   the picture beneath it. */
		const df_image* before = df_sdr_rendition(surface_result, hdr, true);
		df_image* after = before != NULL
		                      ? df_image_create(before->pixels.format, before->pixels.width, before->pixels.height)
		                      : NULL;
		df_image* signal = df_image_create(res_view.format, res_view.width, res_view.height);

		if (before == NULL || after == NULL || signal == NULL)
		{
			df_image_release(before);
			df_image_release(after);
			df_image_release(signal);
			df_image_release(surface_result);
			return NULL;
		}

		if (is_cancelled(cancel, cancel_gen) ||
		    draw_grade_apply(grade, df_image_view(before), after->pixels) != DD_OK || is_cancelled(cancel, cancel_gen))
		{
			df_image_release(before);
			df_image_release(after);
			df_image_release(signal);
			df_image_release(surface_result);
			return NULL;
		}

		const dd_image_view before_view = df_image_view(before);
		const dd_image_view after_view = df_image_view(after);
		dd_arena scratch;
		dd_arena_init_growable(&scratch, df_alloc(), 0);
		dd_error error;
		memset(&error, 0, sizeof error);
		const dd_status st = lf_carry_sdr_edit(&res_view, hdr, &before_view, &after_view, &scratch, signal->pixels,
		                                       &error);
		dd_arena_free(&scratch);

		df_image_release(before);
		df_image_release(after);
		df_image_release(surface_result);

		if (st != DD_OK)
		{
			df_image_release(signal);
			return NULL;
		}

		return signal;
	}

	if (hdr == NULL && profile.len != 0)
	{
		/* Colours a profile describes are changed as their sRGB rendition - what the edit shows - is: the
		   rendition is adjusted, and the change carried back into the profile's colours, which the profile kept
		   with them still describes, and which keep what of its gamut lies past sRGB's where the edit left it. */
		const df_image* before = df_profile_rendition(surface_result, profile, true);
		if (before == NULL)
		{
			df_image_release(surface_result);
			return NULL;
		}

		if (before != surface_result)
		{
			df_image* after = df_image_create(before->pixels.format, before->pixels.width, before->pixels.height);
			df_image* carried = df_image_create(res_view.format, res_view.width, res_view.height);

			if (after == NULL || carried == NULL)
			{
				df_image_release(before);
				df_image_release(after);
				df_image_release(carried);
				df_image_release(surface_result);
				return NULL;
			}

			if (is_cancelled(cancel, cancel_gen) ||
			    draw_grade_apply(grade, df_image_view(before), after->pixels) != DD_OK ||
			    is_cancelled(cancel, cancel_gen))
			{
				df_image_release(before);
				df_image_release(after);
				df_image_release(carried);
				df_image_release(surface_result);
				return NULL;
			}

			const dd_image_view before_view = df_image_view(before);
			const dd_image_view after_view = df_image_view(after);
			dd_arena scratch;
			dd_arena_init_growable(&scratch, df_alloc(), 0);
			dd_error error;
			memset(&error, 0, sizeof error);
			const dd_status st = lf_carry_srgb_edit(&res_view, profile, &before_view, &after_view, &scratch,
			                                        carried->pixels, &error);
			dd_arena_free(&scratch);

			df_image_release(before);
			df_image_release(after);
			df_image_release(surface_result);

			if (st != DD_OK)
			{
				df_image_release(carried);
				return NULL;
			}

			return carried;
		}

		df_image_release(before);
	}

	df_image* canvas = df_image_create(res_view.format, res_view.width, res_view.height);
	if (canvas == NULL)
	{
		df_image_release(surface_result);
		return NULL;
	}

	/* A cancelled pass leaves the rows it never reached uninitialised, so the canvas is
	   dropped rather than published: the caller asked for this result and no longer wants it. */
	if (is_cancelled(cancel, cancel_gen) || draw_grade_apply(grade, res_view, canvas->pixels) != DD_OK ||
	    is_cancelled(cancel, cancel_gen))
	{
		df_image_release(canvas);
		df_image_release(surface_result);
		return NULL;
	}

	df_image_release(surface_result);
	return canvas;
}

const df_image* df_apply_image_edits(const df_image* source, const df_image_edits* photo_edits, const df_cancel* cancel,
                                     uint32_t cancel_gen, const lf_hdr_description* hdr, dd_view_u8 profile)
{
	if (source == NULL || photo_edits == NULL)
	{
		return NULL;
	}

	const dd_image_view src_view = df_image_view(source);
	const ld_size dimensions = {src_view.width, src_view.height};
	const dd_pixel_format format = src_view.format;
	/* Sixteen bits a channel are resampled at sixteen, so a wide picture keeps its precision to the save. */
	const bool wide = draw_pixel_is_wide(format);
	const bool has_alpha = draw_pixel_has_alpha(format);

	if (dimensions.width <= 0 || dimensions.height <= 0 || src_view.pixels == NULL)
	{
		return NULL;
	}

	if (df_image_edits_has_perspective(photo_edits))
	{
		df_image* canvas = df_image_create(format, dimensions.width, dimensions.height);
		if (canvas == NULL)
		{
			return NULL;
		}

		const df_quadd crop_b = df_image_edits_crop_bounds(photo_edits, dimensions);
		const double display_angle = edit_to_radian(-df_quadd_angle(crop_b));
		const double angle_sin = sin(display_angle);
		const double angle_cos = cos(display_angle);
		const double ph = photo_edits->perspective_horizontal;
		const double pv = photo_edits->perspective_vertical;
		const double horizontal = ph * angle_cos - pv * angle_sin;
		const double vertical = ph * angle_sin + pv * angle_cos;

		for (int32_t y = 0; y < canvas->pixels.height; ++y)
		{
			if (is_cancelled(cancel, cancel_gen))
			{
				df_image_release(canvas);
				return NULL;
			}

			const double normalized_y = ((double)y + 0.5) / (double)canvas->pixels.height - 0.5;
			uint8_t* dst_row = canvas->pixels.pixels + (ptrdiff_t)y * canvas->pixels.stride;

			for (int32_t x = 0; x < canvas->pixels.width; ++x)
			{
				const double normalized_x = ((double)x + 0.5) / (double)canvas->pixels.width - 0.5;
				const double denominator = 1.0 + horizontal * normalized_x + vertical * normalized_y;
				/* A vanishing denominator produces infinite or NaN source coordinates, and the sampling
				   below indexes with them. */
				if (fabs(denominator) < 1e-12)
				{
					continue;
				}
				const double source_x = (0.5 + normalized_x / denominator) * (double)dimensions.width - 0.5;
				const double source_y = (0.5 + normalized_y / denominator) * (double)dimensions.height - 0.5;

				if (wide)
				{
					sample_catmull_rom_u16(&src_view, source_x, source_y, has_alpha,
					                       (uint16_t*)dst_row + (size_t)x * 4u);
				}
				else
				{
					sample_catmull_rom_u8(&src_view, source_x, source_y, has_alpha, dst_row + (size_t)x * 4u);
				}
			}
		}

		df_image_edits remaining_edits = *photo_edits;
		remaining_edits.perspective_horizontal = 0.0;
		remaining_edits.perspective_vertical = 0.0;
		if (df_image_edits_has_crop_bounds(photo_edits))
		{
			remaining_edits.crop = df_image_edits_effective_crop_bounds(photo_edits, dimensions);
		}

		const df_image* result = df_apply_image_edits(canvas, &remaining_edits, cancel, cancel_gen, hdr, profile);
		df_image_release(canvas);
		return result;
	}

	const df_image* surface_result = NULL;

	const double rot_angle = df_image_edits_rotation_angle(photo_edits);
	const bool is_flip_rotate = !edit_is_zero(rot_angle) && edit_is_zero(fabs(fmod(rot_angle, 90.0))) &&
	                            !df_image_edits_has_crop(photo_edits, dimensions) &&
	                            !df_image_edits_has_scale(photo_edits);

	if (is_flip_rotate)
	{
		const draw_simple_transform t = to_simple_transform(photo_edits);
		if (t == DRAW_SIMPLE_NONE)
		{
			surface_result = df_image_retain(source);
		}
		else
		{
			const bool swaps = draw_simple_transform_swaps(t);
			const int32_t dst_w = swaps ? dimensions.height : dimensions.width;
			const int32_t dst_h = swaps ? dimensions.width : dimensions.height;
			df_image* canvas = df_image_create(format, dst_w, dst_h);
			if (canvas != NULL)
			{
				if (draw_surface_transform(src_view, t, canvas->pixels) == DD_OK)
				{
					surface_result = canvas;
				}
				else
				{
					df_image_release(canvas);
				}
			}
		}
	}
	else if (!df_image_edits_has_rotation(photo_edits) && !df_image_edits_has_scale(photo_edits) &&
	         df_image_edits_has_crop(photo_edits, dimensions))
	{
		/* A crop must not resample. The rectangle arrives from device coordinates and lands on
		   fractional source pixels, so interpolating would shift and soften every pixel it keeps. */
		const df_rectd full_rect = {0.0, 0.0, (double)dimensions.width, (double)dimensions.height};
		const df_rectd crop = df_quadd_bounding_rect(
			df_quadd_crop(df_image_edits_crop_bounds(photo_edits, dimensions), full_rect));
		const ld_size extent = {edit_round_i32(crop.width), edit_round_i32(crop.height)};
		const ld_size canvas_extent = {df_clamp_i32(extent.width, 1, dimensions.width),
		                               df_clamp_i32(extent.height, 1, dimensions.height)};
		const int32_t left = df_clamp_i32(edit_round_i32(crop.x), 0, dimensions.width - canvas_extent.width);
		const int32_t top = df_clamp_i32(edit_round_i32(crop.y), 0, dimensions.height - canvas_extent.height);

		df_image* canvas = df_image_create(format, canvas_extent.width, canvas_extent.height);
		if (canvas != NULL)
		{
			const size_t pixel_bytes = draw_pixel_size(format);

			for (int32_t y = 0; y < canvas_extent.height; ++y)
			{
				const uint8_t* src_row = src_view.pixels + (ptrdiff_t)(top + y) * src_view.stride +
				                         (size_t)left * pixel_bytes;
				uint8_t* dst_row = canvas->pixels.pixels + (ptrdiff_t)y * canvas->pixels.stride;
				memcpy(dst_row, src_row, (size_t)canvas_extent.width * pixel_bytes);
			}

			surface_result = canvas;
		}
	}
	else if (df_image_edits_has_crop(photo_edits, dimensions) || df_image_edits_has_scale(photo_edits) ||
	         df_image_edits_has_rotation(photo_edits))
	{
		const df_rectd full_rect = {0.0, 0.0, (double)dimensions.width, (double)dimensions.height};
		const df_quadd crop = df_quadd_crop(df_image_edits_crop_bounds(photo_edits, dimensions), full_rect);
		const double angle = -df_quadd_angle(crop);
		const df_quadd bounds = df_quadd_from_size(dimensions);
		const df_pointd center = df_quadd_center_point(bounds);
		const df_pointd neg_center = {-center.x, -center.y};
		df_affined aff = df_affined_rotate(df_affined_translate(df_affined_identity(), neg_center), angle);

		if (df_image_edits_has_scale(photo_edits))
		{
			const df_rectd res_rect = df_quadd_bounding_rect(df_affined_transform_quad(aff, crop));
			const ld_size limit = photo_edits->scale;
			const double scale = edit_min_f64((double)limit.width / res_rect.width,
			                                  (double)limit.height / res_rect.height);
			aff = df_affined_scale(aff, scale);
		}

		const df_rectd transformed_crop = df_quadd_bounding_rect(df_affined_transform_quad(aff, crop));
		const df_pointd neg_tl = {-transformed_crop.x, -transformed_crop.y};
		aff = df_affined_translate(aff, neg_tl);

		const df_affined inc_aff = df_affined_invert(aff);
		const ld_size canvas_extent = {df_max_i32(1, edit_round_i32(transformed_crop.width)),
		                               df_max_i32(1, edit_round_i32(transformed_crop.height))};

		df_image* canvas = df_image_create(format, canvas_extent.width, canvas_extent.height);
		if (canvas != NULL)
		{
			const df_pointd p0 = df_affined_transform_point(inc_aff, (df_pointd){0.0, 0.0});
			const df_pointd p1 = df_affined_transform_point(inc_aff, (df_pointd){1.0, 0.0});
			const df_pointd p2 = df_affined_transform_point(inc_aff, (df_pointd){0.0, 1.0});

			const double x_dx = p1.x - p0.x;
			const double x_dy = p1.y - p0.y;
			const double y_dx = p2.x - p0.x;
			const double y_dy = p2.y - p0.y;

			for (int32_t y = 0; y < canvas->pixels.height; ++y)
			{
				uint8_t* dst_row = canvas->pixels.pixels + (ptrdiff_t)y * canvas->pixels.stride;

				for (int32_t x = 0; x < canvas->pixels.width; ++x)
				{
					const double sx = p0.x + (double)x * x_dx + (double)y * y_dx;
					const double sy = p0.y + (double)x * x_dy + (double)y * y_dy;

					const int32_t leftx = (int32_t)floor(sx);
					const int32_t rightx = (int32_t)ceil(sx);
					const int32_t topy = (int32_t)floor(sy);
					const int32_t bottomy = (int32_t)ceil(sy);

					if (leftx == rightx && topy == bottomy)
					{
						if (wide)
						{
							copy_pixel_u16(&src_view, leftx, topy, (uint16_t*)dst_row + (size_t)x * 4u);
						}
						else
						{
							copy_pixel_u8(&src_view, leftx, topy, dst_row + (size_t)x * 4u);
						}
					}
					else
					{
						if (wide)
						{
							sample_catmull_rom_u16(&src_view, sx, sy, has_alpha, (uint16_t*)dst_row + (size_t)x * 4u);
						}
						else
						{
							sample_catmull_rom_u8(&src_view, sx, sy, has_alpha, dst_row + (size_t)x * 4u);
						}
					}
				}
			}

			surface_result = canvas;
		}
	}
	else
	{
		surface_result = df_image_retain(source);
	}

	if (surface_result == NULL || !df_image_edits_has_color_changes(photo_edits))
	{
		return surface_result;
	}

	const dd_allocator* alloc = df_alloc();
	draw_grade* grade = dd_alloc(alloc, sizeof *grade);
	if (grade == NULL)
	{
		df_log(df_cs("Photo edit"), df_cs("could not allocate color grading scratch"));
		df_image_release(surface_result);
		return NULL;
	}
	draw_grade_set(grade, photo_edits->vibrance, photo_edits->saturation, photo_edits->darks, photo_edits->midtones,
	               photo_edits->lights, photo_edits->contrast, photo_edits->brightness, photo_edits->temperature,
	               photo_edits->tint);
	const df_image* graded = grade_surface(surface_result, grade, cancel, cancel_gen, hdr, profile);
	dd_free(alloc, grade, sizeof *grade);
	return graded;
}
