// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for the rendering layer (render*) -- YUV conversion for the software backend, packed-surface area
// downscaling, surface transforms (resize, rotate) and the drawn logo.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include "app_sidebar.h"
#include "app_util.h"
#include "av_format.h"
#include "files.h"
#include "model_property.h"
#include "render_globe.h"
#include "ui_elements.h"
#include "ui_globe.h"
#include "ui_panorama.h"

#include "libdesktop/draw/color.h"
#include "libdesktop/draw/grade.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/panorama.h"
#include "libdesktop/draw/raster.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/textures.h"
#include "libfiles/pixels.h"
#include "libmug/image.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Compile-time contracts across unified dd_image_view ----------------------------------------------------- */

_Static_assert((uint8_t)DD_PIXEL_BGRX8 == 0, "DD_PIXEL_BGRX8 must be 0");
_Static_assert((uint8_t)DD_PIXEL_NV12 == 1, "DD_PIXEL_NV12 must be 1");
_Static_assert((uint8_t)DD_PIXEL_BGRA8 == 2, "DD_PIXEL_BGRA8 must be 2");
_Static_assert((uint8_t)DD_PIXEL_RGBX16 == 3, "DD_PIXEL_RGBX16 must be 3");
_Static_assert((uint8_t)DD_PIXEL_RGBA16 == 4, "DD_PIXEL_RGBA16 must be 4");
_Static_assert((uint8_t)DD_PIXEL_GRAY8 == 5, "DD_PIXEL_GRAY8 must be 5");

_Static_assert((uint8_t)DD_ORIENTATION_TOP_LEFT == 1, "DD_ORIENTATION_TOP_LEFT must be 1");
_Static_assert((uint8_t)DD_ORIENTATION_TOP_RIGHT == 2, "DD_ORIENTATION_TOP_RIGHT must be 2");
_Static_assert((uint8_t)DD_ORIENTATION_BOTTOM_RIGHT == 3, "DD_ORIENTATION_BOTTOM_RIGHT must be 3");
_Static_assert((uint8_t)DD_ORIENTATION_BOTTOM_LEFT == 4, "DD_ORIENTATION_BOTTOM_LEFT must be 4");
_Static_assert((uint8_t)DD_ORIENTATION_LEFT_TOP == 5, "DD_ORIENTATION_LEFT_TOP must be 5");
_Static_assert((uint8_t)DD_ORIENTATION_RIGHT_TOP == 6, "DD_ORIENTATION_RIGHT_TOP must be 6");
_Static_assert((uint8_t)DD_ORIENTATION_RIGHT_BOTTOM == 7, "DD_ORIENTATION_RIGHT_BOTTOM must be 7");
_Static_assert((uint8_t)DD_ORIENTATION_LEFT_BOTTOM == 8, "DD_ORIENTATION_LEFT_BOTTOM must be 8");

/* ---- Path helpers -------------------------------------------------------------------------------------------- */

static dd_string path_join(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static dd_string test_file_in(dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	return path_join(folder, name, out);
}

static dd_string test_subfile_in(dd_string sub, dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t sub_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string sub_folder = path_join(folder, sub, dd_slice_of(sub_buf, sizeof sub_buf));
	return path_join(sub_folder, name, out);
}

/* ---- Surface and pixel helpers ------------------------------------------------------------------------------- */

static uint32_t image_get_pixel(const df_image* img, int32_t x, int32_t y)
{
	uint32_t px = 0;
	(void)draw_surface_get_pixel(df_image_view(img), x, y, &px);
	return px;
}

static uint32_t color_rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
	return ((a & 0xffu) << 24) | ((r & 0xffu) << 16) | ((g & 0xffu) << 8) | (b & 0xffu);
}

static uint32_t color_rgb(uint32_t r, uint32_t g, uint32_t b)
{
	return color_rgba(r, g, b, 255u);
}

static uint32_t color_r(uint32_t c)
{
	return (c >> 16) & 0xffu;
}

static uint32_t color_g(uint32_t c)
{
	return (c >> 8) & 0xffu;
}

static uint32_t color_b(uint32_t c)
{
	return c & 0xffu;
}

static uint32_t color_a(uint32_t c)
{
	return (c >> 24) & 0xffu;
}

/* ---- Tests --------------------------------------------------------------------------------------------------- */

static void should_keep_planar_surface_colour_across_views(dd_test* t)
{
	df_image* source = df_image_create(DD_PIXEL_NV12, 4, 2);
	if (!df_expect_bool_eq(t, true, source != NULL, "source allocated", __FILE__, __LINE__))
	{
		return;
	}
	source->orientation = DD_ORIENTATION_RIGHT_TOP;
	source->limited_range = false;
	source->matrix = DD_YUV_BT709;
	source->siting = DD_CHROMA_LEFT;

	dd_image_view borrowed = df_image_view(source);

	df_image* copied = df_image_copy(borrowed);
	if (!df_expect_bool_eq(t, true, copied != NULL, "planar copy", __FILE__, __LINE__))
	{
		df_image_release(source);
		return;
	}

	const dd_image_view copied_view = df_image_view(copied);
	df_expect_bool_eq(t, true,
	                  copied_view.orientation == borrowed.orientation &&
	                      copied_view.limited_range == borrowed.limited_range &&
	                      copied_view.matrix == borrowed.matrix && copied_view.siting == borrowed.siting,
	                  "copy preserves the matrix, range and chroma siting", __FILE__, __LINE__);

	/* The C++ views of libfiles and libmug had no matrix, so a BT.709 picture could not be handed to them; dd.h's view
	   carries its matrix, and both libraries convert NV12 by it. */
	df_expect_bool_eq(t, true, lf_image_view_valid(&borrowed), "libfiles reads a BT.709 view by its matrix", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, mug_view_check(&borrowed) == DD_OK, "libmug reads a BT.709 view by its matrix", __FILE__,
	                  __LINE__);

	/* In C, libdesktop, libfiles, and libmug all share dd_image_view directly. */
	borrowed.matrix = DD_YUV_BT601;
	borrowed.limited_range = true;
	source->matrix = DD_YUV_BT601;
	source->limited_range = true;

	const dd_image_view files = borrowed;
	const dd_image_view mug = borrowed;
	df_expect_bool_eq(t, true,
	                  lf_image_view_valid(&files) && mug_view_check(&mug) == DD_OK &&
	                      files.pixels == mug.pixels && files.chroma == mug.chroma,
	                  "the real sibling views share the same borrowed planes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  files.limited_range && mug.limited_range && files.orientation == 6 &&
	                      mug.orientation == DD_ORIENTATION_RIGHT_TOP,
	                  "the real sibling views keep the range and orientation", __FILE__, __LINE__);

	df_image_release(copied);
	df_image_release(source);
}

static void should_unpremultiply_surface_alpha(dd_test* t)
{
	df_image* surface = df_image_create(DD_PIXEL_BGRA8, 3, 1);
	if (!df_expect_bool_eq(t, true, surface != NULL, "alpha fixture allocated", __FILE__, __LINE__))
	{
		return;
	}

	(void)draw_surface_set_pixel(surface->pixels, 0, 0, 0x80402010u);
	(void)draw_surface_set_pixel(surface->pixels, 1, 0, 0x00112233u);
	(void)draw_surface_set_pixel(surface->pixels, 2, 0, 0xff336699u);
	(void)draw_surface_unpremultiply(surface->pixels);

	df_expect_u32_eq(t, 0x80804020u, image_get_pixel(surface, 0, 0),
	                 "associated channels are divided by alpha", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0u, image_get_pixel(surface, 1, 0), "transparent pixels have defined zero colors",
	                 __FILE__, __LINE__);
	df_expect_u32_eq(t, 0xff336699u, image_get_pixel(surface, 2, 0), "opaque pixels are unchanged", __FILE__,
	                 __LINE__);

	df_image_release(surface);
}

static void cube_sample_at(int32_t n, int32_t r, int32_t g, int32_t b, double out[3])
{
	const double fr = (double)r / (double)(n - 1);
	const double fg = (double)g / (double)(n - 1);
	const double fb = (double)b / (double)(n - 1);
	out[0] = fr;
	out[1] = fg * fg * (1.0 - 0.5 * fb);
	out[2] = fb * (1.0 - 0.5 * fr) + 0.25 * fg * fr;
}

static void cube_expected_trilinear(const uint16_t* rgba, int32_t n, const uint16_t* px, double result[3])
{
	int32_t index[3] = {0, 0, 0};
	double weight[3] = {0.0, 0.0, 0.0};
	result[0] = 0.0;
	result[1] = 0.0;
	result[2] = 0.0;

	for (int32_t axis = 0; axis < 3; ++axis)
	{
		const double x = (double)px[axis] / 65535.0 * (double)(n - 1);
		const int32_t ix = (int32_t)x;
		index[axis] = ix < n - 2 ? ix : n - 2;
		weight[axis] = x - (double)index[axis];
	}

	for (int32_t corner = 0; corner < 8; ++corner)
	{
		double w = 1.0;
		int32_t sample[3] = {0, 0, 0};

		for (int32_t axis = 0; axis < 3; ++axis)
		{
			const bool upper = ((corner >> axis) & 1) != 0;
			sample[axis] = index[axis] + (upper ? 1 : 0);
			w *= upper ? weight[axis] : 1.0 - weight[axis];
		}

		const uint16_t* s =
			rgba + (((size_t)sample[2] * (size_t)n + (size_t)sample[1]) * (size_t)n + (size_t)sample[0]) * 4u;
		for (int32_t c = 0; c < 3; ++c)
		{
			result[c] += w * (double)s[c];
		}
	}
}

static uint32_t cube_sample_pixel(const uint16_t* rgba, int32_t n, int32_t r, int32_t g, int32_t b)
{
	const uint16_t* s = rgba + (((size_t)b * (size_t)n + (size_t)g) * (size_t)n + (size_t)r) * 4u;
	const uint32_t rb = (uint32_t)llround((double)s[0] * 255.0 / 65535.0);
	const uint32_t gb = (uint32_t)llround((double)s[1] * 255.0 / 65535.0);
	const uint32_t bb = (uint32_t)llround((double)s[2] * 255.0 / 65535.0);
	return 0xff000000u | (rb << 16) | (gb << 8) | bb;
}

// The CPU renderer and every CPU conversion map HDR through the cube the GPU samples, so the lookup has
// to be the arithmetic of a trilinear texture sample: the signal scaled onto the samples, with 0 and
// 65535 on the end samples, and the eight around it blended by distance. Each output channel is a
// different function of the axes, so a swapped axis, channel or byte order shows; the SIMD path and
// the one other architectures run must both agree with an independent double-precision sample.
static void should_tone_map_through_a_cube_as_a_trilinear_sample(dd_test* t)
{
	enum
	{
		CUBE_N = 5,
		CUBE_SAMPLES = CUBE_N * CUBE_N * CUBE_N * 4,
		FIXED_PIXELS = 6,
		RAND_PIXELS = 500,
		TOTAL_PIXELS = FIXED_PIXELS + RAND_PIXELS
	};

	uint16_t rgba[CUBE_SAMPLES];
	for (int32_t b = 0; b < CUBE_N; ++b)
	{
		for (int32_t g = 0; g < CUBE_N; ++g)
		{
			for (int32_t r = 0; r < CUBE_N; ++r)
			{
				double v[3];
				cube_sample_at(CUBE_N, r, g, b, v);
				uint16_t* out =
					rgba + (((size_t)b * (size_t)CUBE_N + (size_t)g) * (size_t)CUBE_N + (size_t)r) * 4u;
				for (int32_t c = 0; c < 3; ++c)
				{
					const double clamped = df_clamp_f64(v[c], 0.0, 1.0);
					out[c] = (uint16_t)llround(clamped * 65535.0);
				}
				out[3] = 0xffffu;
			}
		}
	}

	const draw_tone_map lut = {CUBE_N, dd_view_u16_make(rgba, CUBE_SAMPLES)};

	uint16_t signal[TOTAL_PIXELS * 3] = {
		0, 0,     0,     65535, 65535, 65535, 65535, 0,     0,
		0, 65535, 0,     0,     0,     65535, 32768, 16384, 49152,
	};
	uint32_t seed = 12345u;
	for (int32_t i = 0; i < 3 * RAND_PIXELS; ++i)
	{
		seed = seed * 1664525u + 1013904223u;
		signal[FIXED_PIXELS * 3 + i] = (uint16_t)(seed >> 16);
	}

	uint32_t fast[TOTAL_PIXELS];
	const dd_status st = draw_tone_map_apply(&lut, dd_view_u16_make(signal, TOTAL_PIXELS * 3),
	                                         dd_slice_u32_make(fast, TOTAL_PIXELS));
	if (!df_expect_bool_eq(t, true, st == DD_OK, "tone map apply succeeds", __FILE__, __LINE__))
	{
		return;
	}

	int32_t worst = 0;
	for (size_t i = 0; i < TOTAL_PIXELS; ++i)
	{
		double want[3];
		cube_expected_trilinear(rgba, CUBE_N, signal + i * 3u, want);

		const uint32_t got = fast[i];
		const int32_t channels[3] = {
			(int32_t)((got >> 16) & 0xffu),
			(int32_t)((got >> 8) & 0xffu),
			(int32_t)(got & 0xffu),
		};

		char msg[64];
		(void)snprintf(msg, sizeof msg, "pixel %zu is opaque", i);
		df_expect_u32_eq(t, 0xffu, got >> 24, msg, __FILE__, __LINE__);

		for (int32_t c = 0; c < 3; ++c)
		{
			const int32_t expected_c = (int32_t)llround(want[c] * 255.0 / 65535.0);
			const int32_t diff = channels[c] > expected_c ? channels[c] - expected_c : expected_c - channels[c];
			if (diff > worst)
			{
				worst = diff;
			}
		}
	}

	char worst_msg[96];
	(void)snprintf(worst_msg, sizeof worst_msg,
	               "lookup takes the trilinear sample to within one level (%d)", (int)worst);
	df_expect_bool_eq(t, true, worst <= 1, worst_msg, __FILE__, __LINE__);

	df_expect_u32_eq(t, cube_sample_pixel(rgba, CUBE_N, CUBE_N - 1, CUBE_N - 1, CUBE_N - 1), fast[1],
	                 "the brightest signal takes the last sample", __FILE__, __LINE__);
	df_expect_u32_eq(t, cube_sample_pixel(rgba, CUBE_N, 0, 0, 0), fast[0], "and the darkest the first", __FILE__,
	                 __LINE__);
	df_expect_u32_eq(t, cube_sample_pixel(rgba, CUBE_N, CUBE_N - 1, 0, 0), fast[2],
	                 "full red takes the sample at the end of the red axis", __FILE__, __LINE__);
}

static void check_yuv_output(dd_test* t, const df_image* output)
{
	if (!df_expect_bool_eq(t, true, output != NULL, "converted YUV surface is valid", __FILE__, __LINE__))
	{
		return;
	}
	df_expect_i32_eq(t, 4, output->pixels.width, "converted YUV width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, output->pixels.height, "converted YUV height", __FILE__, __LINE__);
	for (int32_t y = 0; y < 2; ++y)
	{
		const uint8_t* row = output->pixels.pixels + (ptrdiff_t)y * output->pixels.stride;
		for (int32_t x = 0; x < 4; ++x)
		{
			const uint8_t* pixel = row + x * 4;
			const int32_t expected = x < 2 ? 0 : 255;
			df_expect_bool_eq(t, true, abs((int)pixel[0] - expected) <= 2, "YUV blue channel", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, abs((int)pixel[1] - expected) <= 2, "YUV green channel", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, abs((int)pixel[2] - expected) <= 2, "YUV red channel", __FILE__, __LINE__);
			df_expect_i32_eq(t, 255, (int32_t)pixel[3], "YUV alpha channel", __FILE__, __LINE__);
		}
	}
}

static void should_convert_yuv_surfaces_for_software_rendering(dd_test* t)
{
	df_av_scaler* scaler = df_av_scaler_create();
	if (!df_expect_bool_eq(t, true, scaler != NULL, "scaler created", __FILE__, __LINE__))
	{
		return;
	}

	df_image* output = NULL;
	df_image* scaled = NULL;

	df_image* nv12 = df_image_create(DD_PIXEL_NV12, 4, 2);
	if (!df_expect_bool_eq(t, true, nv12 != NULL, "nv12 allocated", __FILE__, __LINE__))
	{
		df_av_scaler_destroy(scaler);
		return;
	}
	nv12->limited_range = true;
	for (int32_t y = 0; y < 2; ++y)
	{
		uint8_t* row = nv12->pixels.pixels + (ptrdiff_t)y * nv12->pixels.stride;
		row[0] = 16;
		row[1] = 16;
		row[2] = 235;
		row[3] = 235;
	}
	memset(nv12->pixels.chroma, 128, (size_t)nv12->pixels.chroma_stride);

	df_expect_bool_eq(t, true,
	                  df_av_scaler_convert_yuv_surface(scaler, nv12, NULL, DD_YUV_BT601, DD_CHROMA_CENTRE, &output),
	                  "convert NV12 surface", __FILE__, __LINE__);
	check_yuv_output(t, output);

	df_expect_bool_eq(t, true, df_av_scaler_scale_surface(scaler, nv12, &scaled, (ld_size){2, 1}, false),
	                  "scale NV12 surface", __FILE__, __LINE__);
	if (scaled != NULL)
	{
		df_expect_bool_eq(t, true, scaled->pixels.width == 2 && scaled->pixels.height == 1,
		                  "scaled NV12 dimensions", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, scaled->pixels.format == DD_PIXEL_BGRX8, "scaled NV12 format", __FILE__,
		                  __LINE__);
		df_image_release(scaled);
		scaled = NULL;
	}
	df_image_release(nv12);
	df_image_release(output);
	output = NULL;

	df_image* p010 = df_image_create(DD_PIXEL_P010, 4, 2);
	if (!df_expect_bool_eq(t, true, p010 != NULL, "p010 allocated", __FILE__, __LINE__))
	{
		df_av_scaler_destroy(scaler);
		return;
	}
	p010->limited_range = true;
	for (int32_t y = 0; y < 2; ++y)
	{
		uint16_t* row = (uint16_t*)(p010->pixels.pixels + (ptrdiff_t)y * p010->pixels.stride);
		row[0] = (uint16_t)(64u << 6);
		row[1] = (uint16_t)(64u << 6);
		row[2] = (uint16_t)(940u << 6);
		row[3] = (uint16_t)(940u << 6);
	}
	{
		uint16_t* chroma = (uint16_t*)p010->pixels.chroma;
		const size_t chroma_count = (size_t)p010->pixels.chroma_stride / sizeof(uint16_t);
		for (size_t i = 0; i < chroma_count; ++i)
		{
			chroma[i] = (uint16_t)(512u << 6);
		}
	}

	df_expect_bool_eq(t, true,
	                  df_av_scaler_convert_yuv_surface(scaler, p010, NULL, DD_YUV_BT601, DD_CHROMA_CENTRE, &output),
	                  "convert P010 surface", __FILE__, __LINE__);
	check_yuv_output(t, output);

	df_expect_bool_eq(t, true, df_av_scaler_scale_surface(scaler, p010, &scaled, (ld_size){2, 1}, false),
	                  "scale P010 surface", __FILE__, __LINE__);
	if (scaled != NULL)
	{
		df_expect_bool_eq(t, true, scaled->pixels.width == 2 && scaled->pixels.height == 1,
		                  "scaled P010 dimensions", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, scaled->pixels.format == DD_PIXEL_BGRX8, "scaled P010 format", __FILE__,
		                  __LINE__);
		df_image_release(scaled);
	}

	df_image_release(output);
	df_image_release(p010);
	df_av_scaler_destroy(scaler);
}

static df_image* make_test_surface(int32_t cx, int32_t cy, dd_pixel_format format)
{
	df_image* s = df_image_create(format, cx, cy);
	if (s != NULL)
	{
		s->orientation = DD_ORIENTATION_LEFT_BOTTOM;
		s->limited_range = true;
		s->matrix = DD_YUV_BT709;
	}
	return s;
}

// An enlargement is what area_downscale refuses, and it is the case the software backend hits every
// frame when the window is larger than the video. swscale answers it with an RGB->YUV->RGB round
// trip through its scalar full-chroma converter, so this path exists to keep it out of that.
static void should_bilinear_resize_packed_surfaces(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);

	// Two samples widened to four. Sampling at centres and clamping the outer half sample is what
	// keeps the ends exact; extrapolating instead is what puts a dark fringe round an enlargement.
	{
		df_image* src = make_test_surface(2, 1, DD_PIXEL_BGRA8);
		df_image* dst = df_image_create(DD_PIXEL_BGRA8, 4, 1);
		if (src != NULL && dst != NULL)
		{
			uint8_t* row = src->pixels.pixels;
			row[0] = row[1] = row[2] = row[3] = 0;
			row[4] = row[5] = row[6] = row[7] = 200;

			df_expect_bool_eq(
				t, true, draw_surface_bilinear_resize(df_image_view(src), &scratch, dst->pixels) == DD_OK,
				"widen a two sample ramp", __FILE__, __LINE__);
			dst->orientation = src->orientation;
			dst->limited_range = src->limited_range;
			dst->matrix = src->matrix;

			df_expect_bool_eq(t, true, dst->pixels.width == 4 && dst->pixels.height == 1, "enlarged dimensions",
			                  __FILE__, __LINE__);
			df_expect_bool_eq(t, true, dst->pixels.format == DD_PIXEL_BGRA8, "enlarged format", __FILE__, __LINE__);
			df_expect_orientation_eq(t, DD_ORIENTATION_LEFT_BOTTOM, dst->orientation, "enlarged orientation",
			                         __FILE__, __LINE__);
			df_expect_bool_eq(t, true, dst->matrix == DD_YUV_BT709 && dst->limited_range, "enlarged colour space",
			                  __FILE__, __LINE__);

			const uint8_t* out = dst->pixels.pixels;
			df_expect_i32_eq(t, 0, (int32_t)out[0], "first sample keeps the source end", __FILE__, __LINE__);
			df_expect_i32_eq(t, 50, (int32_t)out[4], "quarter weight", __FILE__, __LINE__);
			df_expect_i32_eq(t, 150, (int32_t)out[8], "three quarter weight", __FILE__, __LINE__);
			df_expect_i32_eq(t, 200, (int32_t)out[12], "last sample keeps the source end", __FILE__, __LINE__);
		}
		df_image_release(dst);
		df_image_release(src);
	}

	// A flat surface must survive any enlargement untouched, which a pair of weights not summing to
	// 256 would shift.
	{
		df_image* src = make_test_surface(7, 5, DD_PIXEL_BGRA8);
		df_image* dst = df_image_create(DD_PIXEL_BGRA8, 31, 22);
		if (src != NULL && dst != NULL)
		{
			for (int32_t y = 0; y < 5; ++y)
			{
				uint8_t* row = src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride;
				for (int32_t x = 0; x < 7; ++x)
				{
					row[x * 4 + 0] = 19;
					row[x * 4 + 1] = 140;
					row[x * 4 + 2] = 233;
					row[x * 4 + 3] = 77;
				}
			}

			df_expect_bool_eq(
				t, true, draw_surface_bilinear_resize(df_image_view(src), &scratch, dst->pixels) == DD_OK,
				"enlarge a flat surface", __FILE__, __LINE__);

			bool flat = true;
			for (int32_t y = 0; y < 22; ++y)
			{
				const uint8_t* row = dst->pixels.pixels + (ptrdiff_t)y * dst->pixels.stride;
				for (int32_t x = 0; x < 31; ++x)
				{
					flat = flat && row[x * 4 + 0] == 19 && row[x * 4 + 1] == 140 && row[x * 4 + 2] == 233 &&
					       row[x * 4 + 3] == 77;
				}
			}

			df_expect_bool_eq(t, true, flat, "an enlarged flat surface is unchanged", __FILE__, __LINE__);
		}
		df_image_release(dst);
		df_image_release(src);
	}

	// One axis growing while the other shrinks is neither a reduction nor an enlargement, so
	// area_downscale refuses it and this is what answers it.
	{
		df_image* src = make_test_surface(16, 16, DD_PIXEL_BGRA8);
		df_image* dst = df_image_create(DD_PIXEL_BGRA8, 32, 8);
		if (src != NULL && dst != NULL)
		{
			df_expect_bool_eq(
				t, false, draw_surface_area_downscale(df_image_view(src), &scratch, dst->pixels) == DD_OK,
				"the area filter refuses a mixed resize", __FILE__, __LINE__);
			df_expect_bool_eq(
				t, true, draw_surface_bilinear_resize(df_image_view(src), &scratch, dst->pixels) == DD_OK,
				"bilinear takes a mixed resize", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, dst->pixels.width == 32 && dst->pixels.height == 8,
			                  "mixed resize dimensions", __FILE__, __LINE__);
		}
		df_image_release(dst);
		df_image_release(src);
	}

	// Planar surfaces are four bytes a pixel to this walk; they belong to swscale.
	{
		df_image* nv12 = df_image_create(DD_PIXEL_NV12, 8, 8);
		df_image* dst = df_image_create(DD_PIXEL_BGRA8, 16, 16);
		if (nv12 != NULL && dst != NULL)
		{
			df_expect_bool_eq(
				t, false, draw_surface_bilinear_resize(df_image_view(nv12), &scratch, dst->pixels) == DD_OK,
				"refuse a planar format", __FILE__, __LINE__);
		}
		df_image_release(dst);
		df_image_release(nv12);
	}

	dd_arena_free(&scratch);
}

static void should_area_downscale_packed_and_planar_surfaces(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 8192);

	// A flat source must survive a reduction untouched. Any weight run that does not sum to exactly
	// 256 shifts the level here, which is the failure this whole scheme has to rule out.
	{
		df_image* src = make_test_surface(97, 61, DD_PIXEL_BGRA8);
		df_image* dst = df_image_create(DD_PIXEL_BGRA8, 13, 9);
		if (src != NULL && dst != NULL)
		{
			for (int32_t y = 0; y < 61; ++y)
			{
				uint8_t* row = src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride;
				for (int32_t x = 0; x < 97; ++x)
				{
					row[x * 4 + 0] = 17;
					row[x * 4 + 1] = 134;
					row[x * 4 + 2] = 251;
					row[x * 4 + 3] = 200;
				}
			}

			df_expect_bool_eq(
				t, true, draw_surface_area_downscale(df_image_view(src), &scratch, dst->pixels) == DD_OK,
				"reduce a flat surface", __FILE__, __LINE__);
			dst->orientation = src->orientation;
			dst->limited_range = src->limited_range;
			dst->matrix = src->matrix;

			df_expect_bool_eq(t, true, dst->pixels.width == 13 && dst->pixels.height == 9, "reduced dimensions",
			                  __FILE__, __LINE__);
			df_expect_bool_eq(t, true, dst->pixels.format == DD_PIXEL_BGRA8, "reduced format", __FILE__, __LINE__);
			df_expect_orientation_eq(t, DD_ORIENTATION_LEFT_BOTTOM, dst->orientation, "reduced orientation",
			                         __FILE__, __LINE__);
			df_expect_bool_eq(t, true, dst->matrix == DD_YUV_BT709 && dst->limited_range, "reduced colour space",
			                  __FILE__, __LINE__);

			for (int32_t y = 0; y < 9; ++y)
			{
				const uint8_t* row = dst->pixels.pixels + (ptrdiff_t)y * dst->pixels.stride;
				for (int32_t x = 0; x < 13; ++x)
				{
					df_expect_i32_eq(t, 17, (int32_t)row[x * 4 + 0], "flat blue", __FILE__, __LINE__);
					df_expect_i32_eq(t, 134, (int32_t)row[x * 4 + 1], "flat green", __FILE__, __LINE__);
					df_expect_i32_eq(t, 251, (int32_t)row[x * 4 + 2], "flat red", __FILE__, __LINE__);
					df_expect_i32_eq(t, 200, (int32_t)row[x * 4 + 3], "flat alpha", __FILE__, __LINE__);
				}
			}
		}
		df_image_release(dst);
		df_image_release(src);
	}

	// An exact 2:1 reduction must be the mean of each 2x2 block, so a checkerboard of 0 and 200
	// answers 100 everywhere. Nearest neighbour or a dropped contribution cannot produce that.
	{
		df_image* src = make_test_surface(64, 64, DD_PIXEL_BGRX8);
		df_image* dst = df_image_create(DD_PIXEL_BGRX8, 32, 32);
		if (src != NULL && dst != NULL)
		{
			for (int32_t y = 0; y < 64; ++y)
			{
				uint8_t* row = src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride;
				for (int32_t x = 0; x < 64; ++x)
				{
					const uint8_t v = (uint8_t)(((x + y) & 1) != 0 ? 200 : 0);
					row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = row[x * 4 + 3] = v;
				}
			}

			df_expect_bool_eq(
				t, true, draw_surface_area_downscale(df_image_view(src), &scratch, dst->pixels) == DD_OK,
				"reduce a checkerboard", __FILE__, __LINE__);

			for (int32_t y = 0; y < 32; ++y)
			{
				const uint8_t* row = dst->pixels.pixels + (ptrdiff_t)y * dst->pixels.stride;
				for (int32_t x = 0; x < 32; ++x)
				{
					df_expect_i32_eq(t, 100, (int32_t)row[x * 4 + 1], "checkerboard mean", __FILE__, __LINE__);
				}
			}
		}
		df_image_release(dst);
		df_image_release(src);
	}

	// A horizontal ramp reduced 4:1 must stay monotonic and keep its ends, which a wrong first index
	// or a truncated run would break.
	{
		df_image* src = make_test_surface(256, 8, DD_PIXEL_BGRX8);
		df_image* dst = df_image_create(DD_PIXEL_BGRX8, 64, 2);
		if (src != NULL && dst != NULL)
		{
			for (int32_t y = 0; y < 8; ++y)
			{
				uint8_t* row = src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride;
				for (int32_t x = 0; x < 256; ++x)
				{
					row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = (uint8_t)x;
					row[x * 4 + 3] = 255;
				}
			}

			df_expect_bool_eq(
				t, true, draw_surface_area_downscale(df_image_view(src), &scratch, dst->pixels) == DD_OK,
				"reduce a ramp", __FILE__, __LINE__);

			const uint8_t* row = dst->pixels.pixels;
			df_expect_i32_eq(t, 2, (int32_t)row[0], "ramp first sample", __FILE__, __LINE__);
			df_expect_i32_eq(t, 254, (int32_t)row[63 * 4], "ramp last sample", __FILE__, __LINE__);

			bool monotonic = true;
			for (int32_t x = 1; x < 64; ++x)
			{
				monotonic = monotonic && row[x * 4] > row[(x - 1) * 4];
			}
			df_expect_bool_eq(t, true, monotonic, "ramp stays monotonic", __FILE__, __LINE__);
		}
		df_image_release(dst);
		df_image_release(src);
	}

	// Refusals hand the work back to swscale rather than producing a wrong picture.
	{
		df_image* rgb = make_test_surface(8, 8, DD_PIXEL_BGRX8);
		df_image* dst_enlarge = df_image_create(DD_PIXEL_BGRX8, 16, 4);
		if (rgb != NULL && dst_enlarge != NULL)
		{
			df_expect_bool_eq(
				t, false, draw_surface_area_downscale(df_image_view(rgb), &scratch, dst_enlarge->pixels) == DD_OK,
				"refuse an enlargement", __FILE__, __LINE__);
			dd_image_slice empty_dst = {0};
			empty_dst.format = DD_PIXEL_BGRX8;
			empty_dst.width = 0;
			empty_dst.height = 4;
			df_expect_bool_eq(t, false,
			                  draw_surface_area_downscale(df_image_view(rgb), &scratch, empty_dst) == DD_OK,
			                  "refuse an empty extent", __FILE__, __LINE__);
		}
		df_image_release(dst_enlarge);
		df_image_release(rgb);

		// P010 samples are 16 bit, which the Q8 accumulators cannot hold.
		df_image* p010 = df_image_create(DD_PIXEL_P010, 8, 8);
		df_image* dst_p010 = df_image_create(DD_PIXEL_P010, 4, 4);
		if (p010 != NULL && dst_p010 != NULL)
		{
			df_expect_bool_eq(
				t, false, draw_surface_area_downscale(df_image_view(p010), &scratch, dst_p010->pixels) == DD_OK,
				"refuse a 16 bit planar format", __FILE__, __LINE__);
		}
		df_image_release(dst_p010);
		df_image_release(p010);

		// NV12 chroma is one pair per 2x2 luma block, so an odd extent has no whole answer.
		df_image* nv12 = df_image_create(DD_PIXEL_NV12, 8, 8);
		df_image* dst_nv12 = df_image_create(DD_PIXEL_NV12, 5, 4);
		if (nv12 != NULL && dst_nv12 != NULL)
		{
			df_expect_bool_eq(
				t, false, draw_surface_area_downscale(df_image_view(nv12), &scratch, dst_nv12->pixels) == DD_OK,
				"refuse an odd nv12 extent", __FILE__, __LINE__);
		}
		df_image_release(dst_nv12);
		df_image_release(nv12);
	}

	// NV12 reduces as two planes: the luma on its own, and the interleaved chroma pair at half the
	// extent. A flat picture must survive both, and U must not bleed into V.
	{
		df_image* nv12 = df_image_create(DD_PIXEL_NV12, 64, 32);
		df_image* dst = df_image_create(DD_PIXEL_NV12, 32, 16);
		if (nv12 != NULL && dst != NULL)
		{
			nv12->limited_range = false;
			nv12->matrix = DD_YUV_BT601;
			const ptrdiff_t stride = nv12->pixels.stride;
			uint8_t* luma = nv12->pixels.pixels;
			uint8_t* chroma = luma + stride * 32;

			for (int32_t y = 0; y < 32; ++y)
			{
				uint8_t* row = luma + stride * y;
				for (int32_t x = 0; x < 64; ++x)
				{
					row[x] = (uint8_t)(((x + y) & 1) != 0 ? 200 : 0);
				}
			}

			for (int32_t y = 0; y < 16; ++y)
			{
				uint8_t* row = chroma + stride * y;
				for (int32_t x = 0; x < 32; ++x)
				{
					row[x * 2] = 90;
					row[x * 2 + 1] = 210;
				}
			}

			dd_image_view nv12_view = df_image_view(nv12);
			df_expect_bool_eq(t, true, draw_surface_area_downscale(nv12_view, &scratch, dst->pixels) == DD_OK,
			                  "reduce an nv12 surface", __FILE__, __LINE__);
			dst->matrix = nv12->matrix;
			dst->limited_range = nv12->limited_range;
			df_expect_bool_eq(t, true, dst->pixels.format == DD_PIXEL_NV12, "reduced nv12 format", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, dst->matrix == DD_YUV_BT601 && !dst->limited_range, "reduced nv12 colour space",
			                  __FILE__, __LINE__);

			const ptrdiff_t dst_stride = dst->pixels.stride;
			bool luma_correct = true;
			for (int32_t y = 0; y < 16; ++y)
			{
				const uint8_t* row = dst->pixels.pixels + dst_stride * y;
				for (int32_t x = 0; x < 32; ++x)
				{
					luma_correct = luma_correct && row[x] == 100;
				}
			}
			df_expect_bool_eq(t, true, luma_correct, "nv12 luma is the 2x2 mean", __FILE__, __LINE__);

			bool chroma_correct = true;
			for (int32_t y = 0; y < 8; ++y)
			{
				const uint8_t* row = dst->pixels.pixels + dst_stride * 16 + dst_stride * y;
				for (int32_t x = 0; x < 16; ++x)
				{
					chroma_correct = chroma_correct && row[x * 2] == 90 && row[x * 2 + 1] == 210;
				}
			}
			df_expect_bool_eq(t, true, chroma_correct, "nv12 chroma keeps u and v apart", __FILE__, __LINE__);
		}
		df_image_release(dst);
		df_image_release(nv12);
	}

	// Same size on one axis is still a reduction; the identity run must not be rejected or shifted.
	{
		df_image* src = make_test_surface(40, 10, DD_PIXEL_BGRX8);
		df_image* dst = df_image_create(DD_PIXEL_BGRX8, 40, 5);
		if (src != NULL && dst != NULL)
		{
			for (int32_t y = 0; y < 10; ++y)
			{
				uint8_t* row = src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride;
				for (int32_t x = 0; x < 40; ++x)
				{
					const uint8_t v = (uint8_t)(x == 20 ? 240 : 10);
					row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = row[x * 4 + 3] = v;
				}
			}

			df_expect_bool_eq(
				t, true, draw_surface_area_downscale(df_image_view(src), &scratch, dst->pixels) == DD_OK,
				"reduce one axis only", __FILE__, __LINE__);
			df_expect_i32_eq(t, 240, (int32_t)dst->pixels.pixels[20 * 4], "identity axis keeps the column", __FILE__,
			                 __LINE__);
			df_expect_i32_eq(t, 10, (int32_t)dst->pixels.pixels[19 * 4], "identity axis keeps its neighbour",
			                 __FILE__, __LINE__);
		}
		df_image_release(dst);
		df_image_release(src);
	}

	// The AVX2 and SSE2 accumulators must agree byte for byte, or a picture would depend on the CPU
	// it was reduced on. Sizes are deliberately not multiples of the vector widths so both the wide
	// loops and their scalar tails are covered.
	{
		df_image* src = make_test_surface(211, 97, DD_PIXEL_BGRA8);
		if (src != NULL)
		{
			uint32_t seed = 0x9e3779b9u;
			for (int32_t y = 0; y < 97; ++y)
			{
				uint8_t* row = src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride;
				for (int32_t x = 0; x < 211 * 4; ++x)
				{
					seed = seed * 1664525u + 1013904223u;
					row[x] = (uint8_t)(seed >> 24);
				}
			}

			static const ld_size extents[4] = {{53, 29}, {211, 12}, {7, 97}, {210, 96}};
			for (size_t e = 0; e < 4; ++e)
			{
				const ld_size extent = extents[e];
				df_image* wide = df_image_create(DD_PIXEL_BGRA8, extent.width, extent.height);
				df_image* baseline = df_image_create(DD_PIXEL_BGRA8, extent.width, extent.height);
				if (wide != NULL && baseline != NULL)
				{
					df_expect_bool_eq(
						t, true, draw_surface_area_downscale(df_image_view(src), &scratch, wide->pixels) == DD_OK,
						"reduce with the selected width", __FILE__, __LINE__);
					df_expect_bool_eq(
						t, true,
						df_area_downscale_baseline(df_image_view(src), &scratch, baseline->pixels) == DD_OK,
						"reduce with the SSE2 baseline", __FILE__, __LINE__);

					bool identical = true;
					for (int32_t y = 0; y < extent.height; ++y)
					{
						const uint8_t* wrow = wide->pixels.pixels + (ptrdiff_t)y * wide->pixels.stride;
						const uint8_t* brow = baseline->pixels.pixels + (ptrdiff_t)y * baseline->pixels.stride;
						identical = identical && memcmp(wrow, brow, (size_t)extent.width * 4u) == 0;
					}
					char msg[64];
					(void)snprintf(msg, sizeof msg, "SIMD widths agree at %dx%d", (int)extent.width, (int)extent.height);
					df_expect_bool_eq(t, true, identical, msg, __FILE__, __LINE__);
				}
				df_image_release(baseline);
				df_image_release(wide);
			}
			df_image_release(src);
		}
	}

	dd_arena_free(&scratch);
}

static void should_estimate_decode_cost(dd_test* t)
{
	uint8_t bytes[16];
	memset(bytes, 0, sizeof bytes);

	df_encoded_image* png =
		df_encoded_image_make(dd_view_u8_make(bytes, sizeof bytes), (ld_size){4000, 3000}, DF_IMAGE_FORMAT_PNG,
		                      DD_ORIENTATION_TOP_LEFT);
	df_encoded_image* jpeg =
		df_encoded_image_make(dd_view_u8_make(bytes, sizeof bytes), (ld_size){4000, 3000}, DF_IMAGE_FORMAT_JPEG,
		                      DD_ORIENTATION_TOP_LEFT);
	if (!df_expect_bool_eq(t, true, png != NULL && jpeg != NULL, "test encoded images allocated", __FILE__, __LINE__))
	{
		df_encoded_image_release(png);
		df_encoded_image_release(jpeg);
		return;
	}

	df_expect_u64_eq(t, UINT64_C(4000) * UINT64_C(3000) * 4u,
	                 (uint64_t)df_files_estimate_decode_bytes_image(png, (ld_size){400, 300}),
	                 "a PNG builds the whole frame however small a target is asked for", __FILE__, __LINE__);

	df_expect_u64_eq(t, UINT64_C(500) * UINT64_C(375) * 4u,
	                 (uint64_t)df_files_estimate_decode_bytes_image(jpeg, (ld_size){400, 300}),
	                 "libjpeg reduces by up to 1/8 while decoding", __FILE__, __LINE__);
	df_expect_u64_eq(t, UINT64_C(4000) * UINT64_C(3000) * 4u,
	                 (uint64_t)df_files_estimate_decode_bytes_image(jpeg, (ld_size){4000, 3000}),
	                 "a full-size request costs a JPEG its whole frame", __FILE__, __LINE__);

	df_expect_u64_eq(t, UINT64_C(1000) * UINT64_C(1000) * 4u,
	                 (uint64_t)df_files_estimate_decode_bytes((ld_size){1000, 1000}, 4),
	                 "a bare source size costs four bytes a pixel", __FILE__, __LINE__);

	df_encoded_image_release(png);
	df_encoded_image_release(jpeg);
}

static void should_refuse_over_budget_sources(dd_test* t)
{
	const int64_t restore_budget = df_render_max_decode_bytes();
	df_render_set_max_decode_bytes(INT64_C(64) * 1024 * 1024);

	df_load_diagnostic fits = {0};
	df_expect_bool_eq(t, false, df_reject_over_budget_source(&fits, (ld_size){4096, 4096}, df_cs("test"), 4),
	                  "a source at the budget is decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fits.over_budget, "a source that fits is not flagged", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4096, fits.source_dimensions.width, "the size is reported whether or not it fits", __FILE__,
	                 __LINE__);

	df_load_diagnostic refused = {0};
	df_expect_bool_eq(t, true, df_reject_over_budget_source(&refused, (ld_size){4097, 4096}, df_cs("test"), 4),
	                  "one column over is refused", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, refused.over_budget, "the refusal reaches the caller", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4097, refused.source_dimensions.width, "the refused size is reported so it can be shown",
	                 __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_files_exceeds_decode_budget((ld_size){8000, 8000}, 4),
	                  "the predicate agrees with the loader", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_reject_over_budget_source(NULL, (ld_size){8000, 8000}, df_cs("test"), 4),
	                  "a caller that wants no diagnostic is still told to refuse", __FILE__, __LINE__);

	df_render_set_max_decode_bytes(restore_budget);
}

// LibRaw builds the whole frame inside unpack/dcraw_process, so the budget has to be asked before
// that starts. RAW was the one source that allocated a full frame without asking, so a raw large
// enough to exhaust the machine walked straight past the ceiling every other decoder observes.
static void should_refuse_an_over_budget_raw(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_subfile_in(df_cs("raw"), df_cs("Screws.CR2"), dd_slice_of(path_buf, sizeof path_buf));

	const int64_t restore_budget = df_render_max_decode_bytes();
	df_files ff;
	df_files_init(&ff);

	// The preview path answers first and is not the subject, so it is asked for the full decode.
	df_file_load_result whole = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	if (!df_expect_bool_eq(t, true, whole.success, "the fixture decodes within the default budget", __FILE__, __LINE__))
	{
		df_file_load_result_free(&whole);
		df_files_free(&ff);
		return;
	}

	const ld_size dimensions = df_file_load_result_dimensions(&whole);
	df_expect_bool_eq(t, false, dimensions.width <= 0 || dimensions.height <= 0, "and reports its size", __FILE__,
	                  __LINE__);

	// One pixel's worth under what this source needs.
	df_render_set_max_decode_bytes((int64_t)dimensions.width * dimensions.height * 4 - 4);

	df_file_load_result refused = df_files_load(&ff, path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, false, refused.success, "a raw past the budget is refused", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, refused.reason == DF_LOAD_FAILURE_TOO_LARGE,
	                  "and says so as a property of the file", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, refused.s != NULL, "no frame was committed", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_encoded_image_is_valid(refused.i), "and no image either", __FILE__, __LINE__);

	df_file_load_result_free(&refused);
	df_file_load_result_free(&whole);
	df_files_free(&ff);
	df_render_set_max_decode_bytes(restore_budget);
}

/* ---- The software rasterizer's reference scene ---------------------------------------------------------------------- */

enum
{
	DF_RASTERIZER_SAMPLE_COUNT = 24
};

typedef struct df_software_rasterizer_probe
{
	int32_t tiles;
	int32_t painted_pixels;
	int32_t mismatched_pixels;
	uint32_t samples[DF_RASTERIZER_SAMPLE_COUNT];
} df_software_rasterizer_probe;

static draw_color probe_colour(float r, float g, float b, float a)
{
	const draw_color c = {r, g, b, a};
	return c;
}

static draw_quad probe_quad(ld_pointf a, ld_pointf b, ld_pointf c, ld_pointf d)
{
	draw_quad q;
	q.a = a;
	q.b = b;
	q.c = c;
	q.d = d;
	return q;
}

/* The scene libdesktop's C++ software rasterizer was probed with (render::probe_software_rasterizer): every primitive
   that does non-trivial per-pixel arithmetic, positioned to straddle tile edges, on an extent indivisible by the tile
   edge, drawn whole and tile by tile into an opaque surface filled with 0x40. The C++ scene also blended two glyph masks;
   the C draw list has no raw mask primitive, so they are left out - no sample but the sixth lies under them. */
static void probe_scene(draw_recorder* rec, draw_texture_ref source)
{
	const ld_rect source_rect = {0, 0, 19, 13};
	/* A parallelogram spelled out rather than rotated, so the samples are the rasterizer's answer and not the C
	   library's sin and cos. */
	const draw_quad rotated = probe_quad((ld_pointf){30.5f, 92.25f}, (ld_pointf){118.75f, 71.5f},
	                                     (ld_pointf){139.25f, 149.75f}, (ld_pointf){51.0f, 170.5f});
	draw_list_fill_rect(rec, (ld_rect){5, 7, 190, 44}, probe_colour(0.2f, 0.4f, 0.9f, 1.0f));
	draw_list_fill_rect(rec, (ld_rect){11, 15, 170, 39}, probe_colour(0.9f, 0.1f, 0.3f, 0.45f));
	draw_list_fill_rect_gradient(rec, (ld_rect){3, 33, 199, 96}, probe_colour(0.9f, 0.8f, 0.2f, 1.0f),
	                             probe_colour(0.1f, 0.2f, 0.6f, 0.7f));
	draw_list_fill_rounded_rect(rec, (ld_rect){17, 51, 145, 121}, 23, probe_colour(0.3f, 0.7f, 0.4f, 0.8f));
	draw_list_fill_border(rec, (ld_rect){41, 63, 161, 111}, (ld_rect){29, 55, 173, 123},
	                      probe_colour(0.95f, 0.35f, 0.15f, 0.9f), probe_colour(0.05f, 0.55f, 0.85f, 0.4f));
	draw_list_fill_shadow(rec, (ld_rect){37, 21, 171, 117}, 19, 0.6f);
	draw_list_fill_triangle(rec, (ld_pointf){13.5f, 97.25f}, (ld_pointf){121.75f, 71.5f}, (ld_pointf){87.25f, 137.75f},
	                        probe_colour(0.6f, 0.2f, 0.8f, 0.55f));
	draw_list_image(rec, source, (ld_rect){63, 29, 187, 119}, source_rect, 0, 0.75f, DRAW_SAMPLER_BILINEAR);
	draw_list_image(rec, source, (ld_rect){9, 83, 101, 133}, source_rect, 0, 0.6f, DRAW_SAMPLER_BICUBIC);
	draw_list_image(rec, source, (ld_rect){151, 5, 199, 67}, source_rect, 0, 1.0f, DRAW_SAMPLER_POINT);
	draw_list_image_quad(rec, source, &rotated, source_rect, 0.8f, DRAW_SAMPLER_BILINEAR);
}

static df_software_rasterizer_probe probe_software_rasterizer(void)
{
	enum
	{
		PROBE_W = 203,
		PROBE_H = 141,
		TILE_EDGE = 32,
		SOURCE_W = 19,
		SOURCE_H = 13,
		FILL = 0x40
	};
	df_software_rasterizer_probe probe;
	memset(&probe, 0, sizeof probe);

	static uint8_t source_pixels[SOURCE_W * SOURCE_H * 4];
	for (int32_t y = 0; y < SOURCE_H; ++y)
	{
		for (int32_t x = 0; x < SOURCE_W; ++x)
		{
			uint8_t* const p = source_pixels + ((size_t)y * SOURCE_W + (size_t)x) * 4;
			p[0] = (uint8_t)(x * 11 + y * 3);
			p[1] = (uint8_t)(x * 5 + y * 17);
			p[2] = (uint8_t)(x * 23 + y * 7);
			p[3] = (uint8_t)(128 + ((x + y) & 63));
		}
	}

	const size_t bytes = (size_t)PROBE_W * PROBE_H * 4;
	uint8_t* const whole = (uint8_t*)dd_alloc(df_alloc(), bytes);
	uint8_t* const tiled = (uint8_t*)dd_alloc(df_alloc(), bytes);
	draw_textures* textures = NULL;
	const draw_textures_config tcfg = {.slots = 1, .alloc = df_alloc()};
	if (whole == NULL || tiled == NULL || draw_textures_create(&tcfg, df_alloc(), &textures) != DD_OK)
	{
		dd_free(df_alloc(), whole, bytes);
		dd_free(df_alloc(), tiled, bytes);
		return probe;
	}
	memset(whole, FILL, bytes);
	memset(tiled, FILL, bytes);

	dd_image_view source_view;
	memset(&source_view, 0, sizeof source_view);
	source_view.pixels = source_pixels;
	source_view.stride = SOURCE_W * 4;
	source_view.width = SOURCE_W;
	source_view.height = SOURCE_H;
	source_view.format = DD_PIXEL_BGRA8;
	source_view.orientation = DD_ORIENTATION_TOP_LEFT;
	draw_texture_ref source = {0};
	(void)draw_textures_put(textures, source_view, &source);

	dd_arena list_arena;
	dd_arena_init_growable(&list_arena, df_alloc(), 16384);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 65536);
	draw_list list;
	memset(&list, 0, sizeof list);
	draw_recorder rec = draw_list_begin(&list, &list_arena);
	probe_scene(&rec, source);
	(void)draw_list_end(&rec);

	/* The C++ canvas was opaque: an opaque target, whose untouched pixels keep the fill. */
	const dd_image_slice whole_slice = {whole, PROBE_W * 4, PROBE_W, PROBE_H, DD_PIXEL_BGRX8, NULL, 0};
	const dd_image_slice tiled_slice = {tiled, PROBE_W * 4, PROBE_W, PROBE_H, DD_PIXEL_BGRX8, NULL, 0};
	const draw_frame whole_frame = {
		.target = whole_slice,
		.damage = {0, 0, PROBE_W, PROBE_H},
		.list = &list,
		.textures = textures,
		.kernels = DRAW_KERNELS_BEST,
	};
	(void)draw_raster(&whole_frame, &scratch, NULL);

	for (int32_t ty = 0; ty < PROBE_H; ty += TILE_EDGE)
	{
		for (int32_t tx = 0; tx < PROBE_W; tx += TILE_EDGE)
		{
			const ld_rect tile = {tx, ty, tx + TILE_EDGE < PROBE_W ? tx + TILE_EDGE : PROBE_W,
			                      ty + TILE_EDGE < PROBE_H ? ty + TILE_EDGE : PROBE_H};
			const draw_frame tile_frame = {
				.target = tiled_slice,
				.damage = tile,
				.list = &list,
				.textures = textures,
				.kernels = DRAW_KERNELS_BEST,
			};
			(void)draw_raster(&tile_frame, &scratch, NULL);
			probe.tiles += 1;
		}
	}

	static const uint8_t untouched[4] = {FILL, FILL, FILL, FILL};
	for (size_t i = 0; i < bytes; i += 4)
	{
		if (memcmp(whole + i, tiled + i, 4) != 0)
		{
			probe.mismatched_pixels += 1;
		}
		if (memcmp(whole + i, untouched, 4) != 0)
		{
			probe.painted_pixels += 1;
		}
	}

	/* An even spread across the whole rendering, so every primitive in the scene is represented. */
	const size_t pixel_count = bytes / 4;
	const size_t step = pixel_count / DF_RASTERIZER_SAMPLE_COUNT;
	for (int32_t i = 0; i < DF_RASTERIZER_SAMPLE_COUNT; ++i)
	{
		const uint8_t* const p = whole + ((size_t)i * step + step / 2) * 4;
		probe.samples[i] = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
	}

	dd_arena_free(&scratch);
	dd_arena_free(&list_arena);
	draw_textures_destroy(textures, df_alloc());
	dd_free(df_alloc(), whole, bytes);
	dd_free(df_alloc(), tiled, bytes);
	return probe;
}

static void should_rasterise_tiles_identically_to_the_whole_surface(dd_test* t)
{
	const df_software_rasterizer_probe probe = probe_software_rasterizer();

	df_expect_bool_eq(t, true, probe.tiles > 1, "the scene was split across tiles", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, probe.painted_pixels > 1000, "the scene painted something to compare", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 0, probe.mismatched_pixels, "tiled rasterisation matches the whole surface", __FILE__,
	                 __LINE__);
}

static void format_rasterizer_samples(const uint32_t samples[DF_RASTERIZER_SAMPLE_COUNT], dd_slice_u8 out)
{
	size_t pos = 0;
	for (int32_t i = 0; i < DF_RASTERIZER_SAMPLE_COUNT; ++i)
	{
		if (pos < out.len)
		{
			const int n = snprintf((char*)out.p + pos, out.len - pos, "0x%08" PRIx32 ", ", samples[i]);
			if (n > 0)
			{
				pos += (size_t)n;
			}
		}
	}
}

// The backend parity contract says the same scene is the same picture everywhere, and nothing
// checked that across a machine: probe_software_rasterizer compares two renderings inside one
// process, which cannot see one platform disagreeing with another. These samples are that artifact.
static void should_rasterise_one_scene_to_one_answer_on_every_platform(dd_test* t)
{
	static const uint32_t recorded[DF_RASTERIZER_SAMPLE_COUNT] = {
		// clang-format off
		0x40404040u, 0xff543e8bu, 0xff3366e6u, 0xff8344a1u, 0xff793f95u, 0xff542b67u,
		0xff4e4b8eu, 0xff2d3d7cu, 0xff6ba8a5u, 0xff6a925bu, 0xff6c7561u, 0xff869a5au,
		0xff5e954bu, 0xff234328u, 0xff406e73u, 0xff26377eu, 0xff838387u, 0xff4a7662u,
		0xff33ad66u, 0xff83a27bu, 0xff9b888cu, 0xff40703fu, 0xff5c7440u, 0x40404040u,
		// clang-format on
	};
	/* The C++ software canvas's record, but for the sixth sample: it lay under a glyph mask the C++ scene blended, which
	   the C draw list has no primitive for (probe_scene), so it is the picture beneath, 0xff542b67, not 0xffdcd466. */

	enum
	{
		SAMPLE_TOLERANCE = 3
	};

	const df_software_rasterizer_probe probe = probe_software_rasterizer();

	bool within = true;
	for (int32_t i = 0; i < DF_RASTERIZER_SAMPLE_COUNT; ++i)
	{
		for (int32_t shift = 0; shift < 32; shift += 8)
		{
			const int32_t expected = (int32_t)((recorded[i] >> shift) & 0xffu);
			const int32_t actual = (int32_t)((probe.samples[i] >> shift) & 0xffu);
			if (abs(expected - actual) > SAMPLE_TOLERANCE)
			{
				within = false;
			}
		}
	}

	uint8_t exp_buf[512];
	uint8_t act_buf[512];
	format_rasterizer_samples(recorded, dd_slice_of(exp_buf, sizeof exp_buf));
	format_rasterizer_samples(probe.samples, dd_slice_of(act_buf, sizeof act_buf));

	df_expect_text_eq(t, df_text_of(dd_view_of(exp_buf, sizeof exp_buf)),
	                  within ? df_text_of(dd_view_of(exp_buf, sizeof exp_buf))
	                         : df_text_of(dd_view_of(act_buf, sizeof act_buf)),
	                  "the reference scene rasterises to the recorded pixels", __FILE__, __LINE__);
}

static void should_animate_alpha_between_values(dd_test* t)
{
	// The gate is off when the CPU software backend is active, so force the animated
	// behaviour under test and restore whatever the running renderer selected.
	const bool restore_animations = df_render_animations_enabled();
	df_render_enable_animations(true);

	df_animate_alpha alpha;
	df_animate_alpha_reset(&alpha, 0.0f, 1.0f);
	df_expect_f64_eq(t, 0.0, (double)df_animate_alpha_val(&alpha), "fade-in starts at zero", __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.0, (double)df_animate_alpha_target(&alpha), "fade-in targets one", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_animate_alpha_step(&alpha), "fade-in advances", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_animate_alpha_val(&alpha) > 0.0f && df_animate_alpha_val(&alpha) < 1.0f,
	                  "fade-in interpolates", __FILE__, __LINE__);

	df_animate_alpha_set_target(&alpha, 0.0f);
	df_expect_bool_eq(t, true, df_animate_alpha_val(&alpha) > 0.0f, "retarget preserves current value", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_animate_alpha_step(&alpha), "fade-out advances", __FILE__, __LINE__);

	for (int32_t i = 0; i < 100; ++i)
	{
		(void)df_animate_alpha_step(&alpha);
	}
	df_expect_f64_eq(t, 0.0, (double)df_animate_alpha_val(&alpha), "fade-out reaches target", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_animate_alpha_step(&alpha), "completed animation stops", __FILE__, __LINE__);

	df_animate_alpha_reset(&alpha, 0.0005f, 0.0f);
	df_expect_bool_eq(t, true, df_animate_alpha_step(&alpha), "final snap requests a frame", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, (double)df_animate_alpha_val(&alpha), "final snap reaches target", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_animate_alpha_step(&alpha), "final snap completes once", __FILE__, __LINE__);

	df_render_enable_animations(restore_animations);
}

static float fade_for_rate(int32_t frames_per_second, double seconds)
{
	df_step_animations(1.0 / (double)frames_per_second);
	df_animate_alpha alpha;
	df_animate_alpha_reset(&alpha, 0.0f, 1.0f);
	const int32_t steps = (int32_t)(seconds * (double)frames_per_second);
	for (int32_t i = 0; i < steps; ++i)
	{
		(void)df_animate_alpha_step(&alpha);
	}
	return df_animate_alpha_val(&alpha);
}

// A fade used to advance a fixed fraction per frame, so the same fade ran twice as fast on a 120Hz
// display as on a 60Hz one. It now advances by elapsed time, so equal wall-clock time must leave it
// in the same place whatever the refresh rate that produced it.
static void should_fade_at_the_same_rate_on_any_refresh_rate(dd_test* t)
{
	const bool restore_animations = df_render_animations_enabled();
	const float restore_factor = df_animation_step();
	df_render_enable_animations(true);

	const double quarter_second = 0.25;
	const float at_60 = fade_for_rate(60, quarter_second);
	const float at_120 = fade_for_rate(120, quarter_second);
	const float at_30 = fade_for_rate(30, quarter_second);

	df_expect_bool_eq(t, true, at_60 > 0.1f && at_60 < 0.999f, "a quarter second is mid-fade", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabsf(at_120 - at_60) < 0.02f, "120Hz matches 60Hz at the same elapsed time", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, fabsf(at_30 - at_60) < 0.02f, "30Hz matches 60Hz at the same elapsed time", __FILE__,
	                  __LINE__);

	// The replaced constant: a 60Hz frame must still close a third of the remaining distance, so
	// nothing about the feel of a fade changes on the refresh rate almost every display reports.
	df_step_animations(1.0 / 60.0);
	df_expect_bool_eq(t, true, fabsf(df_animation_step() - 0.333f) < 0.001f, "60Hz reproduces the old step", __FILE__,
	                  __LINE__);

	df_render_enable_animations(restore_animations);
	df_step_animations(-log(1.0 - (double)restore_factor) / DF_ALPHA_FADE_RATE);
}

static void should_skip_alpha_animation_when_disabled(dd_test* t)
{
	// CPU software rendering cannot afford per-frame fades: every alpha reaches its target
	// immediately so draws stay on the opaque fast paths and no extra frames are requested.
	const bool restore_animations = df_render_animations_enabled();
	df_render_enable_animations(false);

	df_animate_alpha alpha;
	df_animate_alpha_reset(&alpha, 0.0f, 1.0f);
	df_expect_f64_eq(t, 1.0, (double)df_animate_alpha_val(&alpha), "fade-in starts complete", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_animate_alpha_step(&alpha), "fade-in requests no frame", __FILE__, __LINE__);

	df_animate_alpha_set_target(&alpha, 0.0f);
	df_expect_f64_eq(t, 0.0, (double)df_animate_alpha_val(&alpha), "fade-out completes immediately", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, df_animate_alpha_step(&alpha), "fade-out requests no frame", __FILE__, __LINE__);

	df_render_enable_animations(restore_animations);
}

static void should_scale_month_blocks_logarithmically(dd_test* t)
{
	df_expect_f64_eq(t, 0.0, df_chart_log_height(0, 1000), "an empty month has no block", __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.0, df_chart_log_height(1000, 1000), "the fullest month fills the row", __FILE__, __LINE__);

	// The point of the log: a month holding a hundredth of the busiest month still earns a third of
	// the height. Scaled linearly it would be a line the user cannot see, let alone judge.
	const double hundredth = df_chart_log_height(10, 1000);
	df_expect_bool_eq(t, true, hundredth > 0.3, "a quiet month stays visible beside a holiday month", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, hundredth < 1.0, "and still reads as the smaller of the two", __FILE__, __LINE__);

	bool monotonic = true;
	double previous = -1.0;
	for (uint64_t count = 0; count <= 1000; count += 7)
	{
		const double height = df_chart_log_height(count, 1000);
		if (height < previous)
		{
			monotonic = false;
		}
		previous = height;
	}

	df_expect_bool_eq(t, true, monotonic, "more items are never shorter", __FILE__, __LINE__);
}

static void build_test_pie_chart(dd_test* t, bool raise_back, df_chart_surface* chart)
{
	df_expect_bool_eq(t, true, df_chart_surface_prepare(chart, (ld_size){160, 160}), "prepare the pie surface",
	                  __FILE__, __LINE__);

	df_pie_chart_scene scene;
	memset(&scene, 0, sizeof scene);

	// Two halves, two colours, two identities. Segment zero is the back of the tilted disc,
	// which is where the largest media type is placed, so a pixel that reports the wrong half
	// would put the wrong search behind a click.
	for (int32_t i = 0; i < DF_PIE_CHART_SEGMENT_COUNT; ++i)
	{
		const bool back = i < DF_PIE_CHART_SEGMENT_COUNT / 2;
		scene.wedges[i].color = back ? color_rgb(255, 0, 0) : color_rgb(0, 0, 255);
		scene.wedges[i].id = (uint16_t)(back ? DF_PIE_CHART_WEDGE_ID_BASE : DF_PIE_CHART_WEDGE_ID_BASE + 1);
		scene.wedges[i].raised = back && raise_back;
	}

	scene.hole_color = color_rgb(0, 255, 0);
	df_render_pie_chart(chart, &scene);
}

static void should_point_at_the_pie_wedge_that_was_drawn(dd_test* t)
{
	df_chart_surface chart;
	df_chart_surface_init(&chart);
	build_test_pie_chart(t, false, &chart);

	const ld_size extent = df_chart_surface_extent(&chart);
	df_expect_i32_eq(t, (int32_t)DF_PIE_CHART_HOLE_ID,
	                 (int32_t)df_chart_surface_id_at(&chart, (ld_point){extent.width / 2, extent.height / 2}),
	                 "the well floor is what the centre of the chart points at", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_PIE_CHART_WEDGE_ID_BASE,
	                 df_chart_surface_id_at(&chart, (ld_point){80, 30}),
	                 "the first half of the wedges occupies the back of the disc", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_PIE_CHART_WEDGE_ID_BASE + 1,
	                 df_chart_surface_id_at(&chart, (ld_point){80, 128}),
	                 "the second half of the wedges occupies the front of the disc", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_PIE_CHART_WEDGE_ID_BASE,
	                 df_chart_surface_id_at(&chart, (ld_point){80, 48}),
	                 "the inner wall points at its wedge, not the well floor", __FILE__, __LINE__);

	int32_t back_pixels = 0;
	int32_t front_pixels = 0;
	int32_t mismatches = 0;
	int32_t back_top = extent.height;

	for (int32_t y = 1; y < extent.height - 1; ++y)
	{
		for (int32_t x = 1; x < extent.width - 1; ++x)
		{
			const uint16_t id = df_chart_surface_id_at(&chart, (ld_point){x, y});
			if (id < DF_PIE_CHART_WEDGE_ID_BASE)
			{
				continue;
			}

			const bool back = id == DF_PIE_CHART_WEDGE_ID_BASE;
			if (back && y < back_top)
			{
				back_top = y;
			}

			if (df_chart_surface_id_at(&chart, (ld_point){x - 1, y}) != id ||
			    df_chart_surface_id_at(&chart, (ld_point){x + 1, y}) != id ||
			    df_chart_surface_id_at(&chart, (ld_point){x, y - 1}) != id ||
			    df_chart_surface_id_at(&chart, (ld_point){x, y + 1}) != id)
			{
				continue;
			}

			const uint32_t c = image_get_pixel(df_chart_surface_pixels(&chart), x, y);
			if (back)
			{
				back_pixels += 1;
				if (color_r(c) <= color_b(c))
				{
					mismatches += 1;
				}
			}
			else
			{
				front_pixels += 1;
				if (color_b(c) <= color_r(c))
				{
					mismatches += 1;
				}
			}
		}
	}

	df_expect_bool_eq(t, true, back_pixels > 200, "the back half is drawn", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, front_pixels > 200, "the front half is drawn", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, mismatches, "every identity names the wedge whose colour that pixel is", __FILE__,
	                 __LINE__);

	df_chart_surface raised;
	df_chart_surface_init(&raised);
	build_test_pie_chart(t, true, &raised);

	int32_t raised_back_top = extent.height;
	for (int32_t y = 0; y < extent.height; ++y)
	{
		for (int32_t x = 0; x < extent.width; ++x)
		{
			if (df_chart_surface_id_at(&raised, (ld_point){x, y}) == DF_PIE_CHART_WEDGE_ID_BASE && y < raised_back_top)
			{
				raised_back_top = y;
			}
		}
	}

	df_expect_bool_eq(t, true, raised_back_top < back_top, "a hovered media type lifts out of the disc", __FILE__,
	                  __LINE__);

	df_chart_surface_free(&raised);
	df_chart_surface_free(&chart);
}

static void build_test_calendar_chart(dd_test* t, ld_size extent, const df_calendar_chart_style* style, bool raise,
                                      df_chart_surface* chart, df_calendar_chart_cell out_cells[12])
{
	df_expect_bool_eq(t, true, df_chart_surface_prepare(chart, extent), "prepare the calendar surface", __FILE__,
	                  __LINE__);

	for (int32_t m = 0; m < 12; ++m)
	{
		const bool future = m == 11;
		out_cells[m].cell.left = (int32_t)df_mul_div(m, extent.width, 12);
		out_cells[m].cell.top = 0;
		out_cells[m].cell.right = (int32_t)df_mul_div(m + 1, extent.width, 12);
		out_cells[m].cell.bottom = extent.height;
		out_cells[m].height = future ? 0 : m;
		out_cells[m].color = color_rgb(200, 200, 200);
		out_cells[m].id = future ? DF_CHART_SURFACE_NO_ID : (uint16_t)(m + 1);
		out_cells[m].raised = raise && m == 5;
	}

	df_expect_bool_eq(t, true, df_render_calendar_chart(chart, out_cells, 12, style), "render the calendar",
	                  __FILE__, __LINE__);
}

static void should_reach_every_month_block_in_the_calendar(dd_test* t)
{
	const ld_size extent = {240, 20};
	const df_calendar_chart_style style = {3, 2, 4, 2};

	df_chart_surface chart;
	df_chart_surface_init(&chart);
	df_calendar_chart_cell cells[12];
	build_test_calendar_chart(t, extent, &style, false, &chart, cells);

	int32_t found[13] = {0};
	int32_t top[13];
	for (int32_t i = 0; i < 13; ++i)
	{
		top[i] = extent.height;
	}
	int32_t strays = 0;
	int32_t future_pixels = 0;
	const ld_rect future_cell = cells[11].cell;

	for (int32_t y = 0; y < extent.height; ++y)
	{
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const uint16_t id = df_chart_surface_id_at(&chart, (ld_point){x, y});
			if (id == DF_CHART_SURFACE_NO_ID)
			{
				continue;
			}

			found[id] += 1;
			if (y < top[id])
			{
				top[id] = y;
			}

			const ld_rect cell = cells[id - 1].cell;
			if (x < cell.left || x > cell.right + style.depth_x)
			{
				strays += 1;
			}
			if (x >= future_cell.left + style.depth_x)
			{
				future_pixels += 1;
			}
		}
	}

	for (int32_t m = 0; m < 11; ++m)
	{
		df_expect_bool_eq(t, true, found[m + 1] > 0, "every month the collection covers can be pointed at", __FILE__,
		                  __LINE__);
	}

	df_expect_i32_eq(t, 0, strays, "no block claims a pixel outside its own column", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, future_pixels, "a month the collection has not reached cannot be aimed at", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, top[11] < top[2], "a busier month rises further", __FILE__, __LINE__);

	df_chart_surface raised;
	df_chart_surface_init(&raised);
	df_calendar_chart_cell raised_cells[12];
	build_test_calendar_chart(t, extent, &style, true, &raised, raised_cells);

	// A lifted month must not move the hit target out from under the pointer.
	const df_image* pixels = df_chart_surface_pixels(&raised);
	int32_t changed_hits = 0;
	for (int32_t y = 0; y < extent.height; ++y)
	{
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const ld_point at = {x, y};
			if (df_chart_surface_id_at(&raised, at) != df_chart_surface_id_at(&chart, at))
			{
				++changed_hits;
			}
		}
	}

	df_expect_i32_eq(t, 0, changed_hits, "hover preserves every calendar hit", __FILE__, __LINE__);
	const int32_t center = (cells[5].cell.left + cells[5].cell.right) / 2;
	df_expect_bool_eq(t, true, pixels != NULL && image_get_pixel(pixels, center, top[6] - style.lift) != 0,
	                  "a hovered month floats above the row", __FILE__, __LINE__);

	df_chart_surface_free(&raised);
	df_chart_surface_free(&chart);
}

static void should_retest_calendar_hover_after_refresh_and_pan(dd_test* t)
{
	df_sidebar_init(NULL);
	DD_EXPECT(t, df_sidebar_test_calendar_hover(1));
	DD_EXPECT(t, df_sidebar_test_calendar_hover(2));
	df_sidebar_reset();
}

static void should_draw_sloped_calendar_faces(dd_test* t)
{
	df_chart_surface chart;
	df_chart_surface_init(&chart);
	const df_calendar_chart_style style = {4, 4, 2, 2};
	const df_calendar_chart_cell cell = {{6, 8, 26, 21}, 8, color_rgb(200, 100, 40), 7, false};
	const bool rendered =
		df_chart_surface_prepare(&chart, (ld_size){32, 24}) && df_render_calendar_chart(&chart, &cell, 1, &style);
	df_expect_bool_eq(t, true, rendered, "render one raised profile", __FILE__, __LINE__);
	if (rendered)
	{
		const df_image* image = df_chart_surface_pixels(&chart);
		df_expect_u32_eq(t, color_rgb(180, 90, 36), image_get_pixel(image, 10, 17), "front face", __FILE__, __LINE__);
		df_expect_u32_eq(t, color_rgb(219, 153, 113), image_get_pixel(image, 16, 9), "lit cap", __FILE__, __LINE__);
		df_expect_u32_eq(t, color_rgb(96, 48, 19), image_get_pixel(image, 22, 14), "shaded side", __FILE__, __LINE__);
		df_expect_u32_eq(t, 0, image_get_pixel(image, 7, 9), "cap has a diagonal, not a rectangular edge", __FILE__,
		                 __LINE__);
		const uint32_t edge_alpha = image_get_pixel(image, 8, 9) >> 24;
		df_expect_bool_eq(t, true, edge_alpha > 0 && edge_alpha < 255, "the diagonal is antialiased", __FILE__, __LINE__);
		df_expect_i32_eq(t, 7, df_chart_surface_id_at(&chart, (ld_point){22, 14}), "the side hits the month", __FILE__,
		                 __LINE__);
	}
	df_chart_surface_free(&chart);
}

static void count_calendar_overlap_ids(dd_test* t, ld_size extent, const df_calendar_chart_style* style,
                                       int32_t row_height, int32_t upper_height, int32_t lower_height,
                                       int32_t out_found[5])
{
	memset(out_found, 0, sizeof(int32_t) * 5);
	df_chart_surface chart;
	df_chart_surface_init(&chart);
	df_expect_bool_eq(t, true, df_chart_surface_prepare(&chart, extent), "prepare the calendar surface", __FILE__,
	                  __LINE__);

	const df_calendar_chart_cell cells[4] = {
		{{0, 0, 30, row_height}, upper_height, color_rgb(200, 200, 200), 1, false},
		{{30, 0, 60, row_height}, 0, color_rgb(200, 200, 200), 2, false},
		{{0, row_height, 30, row_height * 2}, lower_height, color_rgb(120, 120, 120), 3, false},
		{{30, row_height, 60, row_height * 2}, 10, color_rgb(120, 120, 120), 4, false},
	};

	df_expect_bool_eq(t, true, df_render_calendar_chart(&chart, cells, 4, style), "render overlapping months",
	                  __FILE__, __LINE__);

	for (int32_t y = 0; y < extent.height; ++y)
	{
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const uint16_t id = df_chart_surface_id_at(&chart, (ld_point){x, y});
			if (id != DF_CHART_SURFACE_NO_ID && id < 5)
			{
				out_found[id] += 1;
			}
		}
	}

	df_chart_surface_free(&chart);
}

static void should_keep_an_overlapped_month_selectable(dd_test* t)
{
	// A block tall enough to clear its own row leans over the row above. That is only allowed
	// because the sidebar cuts it short of the block above, so the month it leans over keeps a band
	// of its own to be pointed at. This is the contract that clamp has to honour, and the second
	// pass here is the negative control: without the clamp the month above is simply gone.
	const ld_size extent = {60, 32};
	const df_calendar_chart_style style = {2, 2, 3, 2};
	enum
	{
		ROW_HEIGHT = 16,
		DEPTH_Y = 2,
		MIN_EXPOSED = 4,
		UPPER_HEIGHT = 4,
		UPPER_TOP = ROW_HEIGHT - 1 - UPPER_HEIGHT - DEPTH_Y,
		CLAMPED = ROW_HEIGHT * 2 - 1 - DEPTH_Y - UPPER_TOP - MIN_EXPOSED
	};

	int32_t clamped_found[5];
	count_calendar_overlap_ids(t, extent, &style, ROW_HEIGHT, UPPER_HEIGHT, CLAMPED, clamped_found);

	df_expect_bool_eq(t, true, clamped_found[3] > 0, "the overlapping block is drawn", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, clamped_found[1] > 0, "the month it leans over can still be pointed at", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, clamped_found[2] > 0, "and so can an empty month beside it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, clamped_found[4] > 0, "as can the month that did not overlap", __FILE__, __LINE__);

	int32_t unclamped_found[5];
	count_calendar_overlap_ids(t, extent, &style, ROW_HEIGHT, UPPER_HEIGHT, ROW_HEIGHT * 2 - DEPTH_Y, unclamped_found);

	df_expect_i32_eq(t, 0, unclamped_found[1], "an unbounded block would bury the month above", __FILE__, __LINE__);
}

static draw_grade* alloc_test_grade(dd_test* t)
{
	draw_grade* grade = dd_alloc(t->alloc, sizeof *grade);
	(void)DD_EXPECT(t, grade != NULL);
	return grade;
}

// The neutral parameter set is the one a picture with no edits is rendered through, so any drift in
// the tone curve, the luma ratio or the rounding shows up here as a picture the app quietly
// altered. Truncating instead of rounding moves every channel a level and fails this.
static void should_leave_colour_unchanged_when_neutral(dd_test* t)
{
	draw_grade* adjust = alloc_test_grade(t);
	if (adjust == NULL)
	{
		return;
	}
	df_image* src = df_image_create(DD_PIXEL_BGRA8, 16, 4);
	if (!df_expect_bool_eq(t, true, src != NULL, "neutral source allocated", __FILE__, __LINE__))
	{
		dd_free(t->alloc, adjust, sizeof *adjust);
		return;
	}

	for (int32_t y = 0; y < 4; ++y)
	{
		uint8_t* row = src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride;
		for (int32_t x = 0; x < 16; ++x)
		{
			row[x * 4 + 0] = (uint8_t)(x * 17);
			row[x * 4 + 1] = (uint8_t)(255 - x * 17);
			row[x * 4 + 2] = (uint8_t)((x * 37 + y * 11) & 0xff);
			row[x * 4 + 3] = 255;
		}
	}

	df_image* dst = df_image_create(DD_PIXEL_BGRA8, 16, 4);
	if (!df_expect_bool_eq(t, true, dst != NULL, "neutral destination allocated", __FILE__, __LINE__))
	{
		df_image_release(src);
		dd_free(t->alloc, adjust, sizeof *adjust);
		return;
	}

	draw_grade_set(adjust, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
	(void)draw_grade_apply(adjust, df_image_view(src), dst->pixels);
	dd_free(t->alloc, adjust, sizeof *adjust);

	int32_t worst = 0;
	int32_t bias = 0;
	int32_t samples = 0;

	for (int32_t y = 0; y < 4; ++y)
	{
		const uint8_t* in = src->pixels.pixels + (ptrdiff_t)y * src->pixels.stride;
		const uint8_t* out = dst->pixels.pixels + (ptrdiff_t)y * dst->pixels.stride;
		for (int32_t i = 0; i < 16 * 4; ++i)
		{
			const int32_t delta = (int32_t)out[i] - (int32_t)in[i];
			const int32_t abs_delta = delta < 0 ? -delta : delta;
			if (abs_delta > worst)
			{
				worst = abs_delta;
			}
			bias += delta;
			samples += 1;
		}
	}

	df_expect_bool_eq(t, true, worst <= 1, "neutral adjustment leaves the picture alone", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, abs(bias) * 8 <= samples, "the neutral residual is not biased in one direction",
	                  __FILE__, __LINE__);

	df_image_release(src);
	df_image_release(dst);
}

// The GPU preview and the saved result must agree: populate_texture_transform is a decimation of the
// same curve apply() uses, so a preview that does not track it shows the user one picture and commits
// another.
static void should_match_the_preview_curve_to_the_applied_curve(dd_test* t)
{
	draw_grade* grade = alloc_test_grade(t);
	if (grade == NULL)
	{
		return;
	}
	// A neutral adjustment must leave the preview at the identity ramp the transform is born with,
	// or an unedited picture is previewed through a curve.
	{
		draw_grade_set(grade, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);

		draw_transform transform;
		draw_transform identity;
		draw_transform_identity(&transform);
		draw_transform_identity(&identity);
		draw_grade_transform(grade, &transform);

		float worst = 0.0f;
		for (int32_t index = 0; index < DRAW_TRANSFORM_CURVE_LEN; ++index)
		{
			const float d = fabsf(transform.curve[index] - identity.curve[index]);
			if (d > worst)
			{
				worst = d;
			}
		}

		df_expect_bool_eq(t, true, worst < 0.01f, "a neutral adjustment previews as the identity curve", __FILE__,
		                  __LINE__);
	}

	draw_grade_set(grade, 0.0, 0.0, 0.5, 0.0, -0.5, 0.4, 0.1, 0.0, 0.0);

	draw_transform transform;
	draw_transform identity;
	draw_transform_identity(&transform);
	draw_transform_identity(&identity);
	draw_grade_transform(grade, &transform);

	df_expect_bool_eq(t, true, transform.has_color_changes, "an adjusted curve reports colour changes", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, memcmp(transform.curve, identity.curve, sizeof transform.curve) == 0,
	                  "an adjusted curve is not the identity", __FILE__, __LINE__);

	// A grey ramp isolates the curve: with no saturation change the output luma is the curve itself.
	df_image* src = df_image_create(DD_PIXEL_BGRA8, DRAW_TRANSFORM_CURVE_LEN, 1);
	if (!df_expect_bool_eq(t, true, src != NULL, "ramp source allocated", __FILE__, __LINE__))
	{
		dd_free(t->alloc, grade, sizeof *grade);
		return;
	}

	for (int32_t x = 0; x < DRAW_TRANSFORM_CURVE_LEN; ++x)
	{
		uint8_t* row = src->pixels.pixels;
		row[x * 4 + 0] = (uint8_t)x;
		row[x * 4 + 1] = (uint8_t)x;
		row[x * 4 + 2] = (uint8_t)x;
		row[x * 4 + 3] = 255;
	}

	df_image* dst = df_image_create(DD_PIXEL_BGRA8, DRAW_TRANSFORM_CURVE_LEN, 1);
	if (!df_expect_bool_eq(t, true, dst != NULL, "ramp destination allocated", __FILE__, __LINE__))
	{
		df_image_release(src);
		dd_free(t->alloc, grade, sizeof *grade);
		return;
	}

	(void)draw_grade_apply(grade, df_image_view(src), dst->pixels);

	const uint8_t* out = dst->pixels.pixels;
	int32_t worst = 0;
	for (int32_t x = 0; x < DRAW_TRANSFORM_CURVE_LEN; ++x)
	{
		const int32_t previewed = (int32_t)llround((double)transform.curve[x] * 255.0);
		const int32_t diff = abs(previewed - (int32_t)out[x * 4 + 1]);
		if (diff > worst)
		{
			worst = diff;
		}
	}

	df_expect_bool_eq(t, true, worst <= 2, "the preview curve tracks the curve apply uses", __FILE__, __LINE__);

	for (int32_t x = 1; x < DRAW_TRANSFORM_CURVE_LEN; ++x)
	{
		df_expect_bool_eq(t, true, transform.curve[x] >= transform.curve[x - 1], "the tone curve never folds back",
		                  __FILE__, __LINE__);
	}

	df_image_release(src);
	df_image_release(dst);

	// MEDIA-001 - raw BGRA primaries catch a saved-path red/blue swap that a grey ramp cannot.
	{
		draw_grade_set(grade, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);

		df_image* primaries = df_image_create(DD_PIXEL_BGRA8, 3, 1);
		df_image* primary_out = df_image_create(DD_PIXEL_BGRA8, 3, 1);
		if (df_expect_bool_eq(t, true, primaries != NULL, "primary source allocated", __FILE__, __LINE__) &&
		    df_expect_bool_eq(t, true, primary_out != NULL, "primary destination allocated", __FILE__, __LINE__))
		{
			static const uint8_t bgra_pixels[3][4] = {
				{0, 0, 255, 255},
				{0, 255, 0, 255},
				{255, 0, 0, 255},
			};
			for (int32_t x = 0; x < 3; ++x)
			{
				memcpy(primaries->pixels.pixels + x * 4, bgra_pixels[x], 4);
			}

			df_expect_bool_eq(t, true,
			                  draw_grade_apply(grade, df_image_view(primaries), primary_out->pixels) == DD_OK,
			                  "primary desaturation applied", __FILE__, __LINE__);

			const uint8_t* desaturated = primary_out->pixels.pixels;
			static const int32_t expected_luma[3] = {54, 182, 18};
			for (int32_t x = 0; x < 3; ++x)
			{
				const int32_t b = (int32_t)desaturated[x * 4 + 0];
				const int32_t g = (int32_t)desaturated[x * 4 + 1];
				const int32_t r = (int32_t)desaturated[x * 4 + 2];
				df_expect_bool_eq(t, true, abs(r - expected_luma[x]) <= 1, "primary red-channel luminance", __FILE__,
				                  __LINE__);
				df_expect_bool_eq(t, true, abs(g - expected_luma[x]) <= 1, "primary green-channel luminance", __FILE__,
				                  __LINE__);
				df_expect_bool_eq(t, true, abs(b - expected_luma[x]) <= 1, "primary blue-channel luminance", __FILE__,
				                  __LINE__);
			}
		}
		df_image_release(primaries);
		df_image_release(primary_out);
	}

	// MEDIA-001 - temperature is channel-directed: warming a red pixel should not boost the stored
	// blue byte, and cooling a blue pixel should not boost the stored red byte.
	{
		draw_grade_set(grade, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0);

		df_image* src_warm = df_image_create(DD_PIXEL_BGRA8, 2, 1);
		df_image* dst_warm = df_image_create(DD_PIXEL_BGRA8, 2, 1);
		if (df_expect_bool_eq(t, true, src_warm != NULL, "temperature source allocated", __FILE__, __LINE__) &&
		    df_expect_bool_eq(t, true, dst_warm != NULL, "temperature destination allocated", __FILE__, __LINE__))
		{
			static const uint8_t bgra_pixels[2][4] = {{10, 20, 160, 255}, {160, 20, 10, 255}};
			for (int32_t x = 0; x < 2; ++x)
			{
				memcpy(src_warm->pixels.pixels + x * 4, bgra_pixels[x], 4);
			}

			df_expect_bool_eq(t, true, draw_grade_apply(grade, df_image_view(src_warm), dst_warm->pixels) == DD_OK,
			                  "temperature adjustment applied", __FILE__, __LINE__);

			const uint8_t* row_warm = src_warm->pixels.pixels;
			const uint8_t* out_warm = dst_warm->pixels.pixels;
			df_expect_bool_eq(t, true, out_warm[2] > row_warm[2], "warming raises red for a red-biased pixel",
			                  __FILE__, __LINE__);
			df_expect_bool_eq(t, true, out_warm[0] < row_warm[0], "warming lowers blue for a blue-biased pixel",
			                  __FILE__, __LINE__);
		}
		df_image_release(src_warm);
		df_image_release(dst_warm);
	}
	dd_free(t->alloc, grade, sizeof *grade);
}

// Full desaturation is the one adjustment with an answer that can be stated exactly, so it pins the
// chroma path independently of the tone curve.
static void should_desaturate_to_grey(dd_test* t)
{
	draw_grade* adjust = alloc_test_grade(t);
	if (adjust == NULL)
	{
		return;
	}
	df_image* src = df_image_create(DD_PIXEL_BGRA8, 8, 1);
	if (!df_expect_bool_eq(t, true, src != NULL, "chroma source allocated", __FILE__, __LINE__))
	{
		dd_free(t->alloc, adjust, sizeof *adjust);
		return;
	}

	uint8_t* row = src->pixels.pixels;
	for (int32_t x = 0; x < 8; ++x)
	{
		row[x * 4 + 0] = (uint8_t)(x * 30);
		row[x * 4 + 1] = (uint8_t)(200 - x * 20);
		row[x * 4 + 2] = (uint8_t)(40 + x * 25);
		row[x * 4 + 3] = 255;
	}

	df_image* dst = df_image_create(DD_PIXEL_BGRA8, 8, 1);
	if (!df_expect_bool_eq(t, true, dst != NULL, "chroma destination allocated", __FILE__, __LINE__))
	{
		df_image_release(src);
		dd_free(t->alloc, adjust, sizeof *adjust);
		return;
	}

	draw_grade_set(adjust, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
	(void)draw_grade_apply(adjust, df_image_view(src), dst->pixels);
	dd_free(t->alloc, adjust, sizeof *adjust);

	const uint8_t* out = dst->pixels.pixels;
	for (int32_t x = 0; x < 8; ++x)
	{
		const int32_t b = (int32_t)out[x * 4 + 0];
		const int32_t g = (int32_t)out[x * 4 + 1];
		const int32_t r = (int32_t)out[x * 4 + 2];
		df_expect_bool_eq(t, true, abs(r - g) <= 1 && abs(g - b) <= 1,
		                  "saturation of -1 leaves every pixel grey", __FILE__, __LINE__);
		df_expect_u32_eq(t, 255u, (uint32_t)out[x * 4 + 3], "alpha survives desaturation", __FILE__, __LINE__);
	}

	df_image_release(src);
	df_image_release(dst);
}

#if defined(__GNUC__) || defined(__clang__)
#define DF_TEST_NOINLINE __attribute__((noinline))
#else
#define DF_TEST_NOINLINE
#endif

/* The update result is about 9 KB. Keeping it in this helper's frame, rather than inlined into each test, keeps
   every test frame under the limit. */
DF_TEST_NOINLINE static void update_file_and_free(df_files* ff, dd_string load_path, dd_string save_path,
                                                  const df_metadata_edits* md_edits, const df_image_edits* edits)
{
	df_file_update_result upd = df_files_update(ff, load_path, save_path, md_edits, edits, NULL, false,
	                                            df_string_empty(), df_string_empty(), NULL, NULL);
	df_file_update_result_free(&upd);
}

static void should_resize(dd_test* t)
{
	uint8_t* save_buf = dd_alloc(t->alloc, DF_PATH_CAP);
	if (!DD_EXPECT(t, save_buf != NULL))
	{
		return;
	}
	uint8_t load_buf[DF_PATH_CAP];
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(save_buf, DF_PATH_CAP));
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(load_buf, sizeof load_buf));

	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.scale = (ld_size){200, 150};

	df_files ff;
	df_files_init(&ff);
	update_file_and_free(&ff, load_path, save_path, NULL, &edits);
	df_files_free(&ff);

	const df_item_metadata actual = df_extract_properties(save_path, DF_TEST_META_ALL);
	df_expect_i32_eq(t, 200, (int32_t)actual.width, "resized width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 133, (int32_t)actual.height, "resized height", __FILE__, __LINE__);
	dd_free(t->alloc, save_buf, DF_PATH_CAP);
}

// Issue #102 - Rotating an image (the transform behind the [ and ] shortcuts and
// the rotate_clockwise/anticlockwise commands). These tests validate the 90-degree
// rotation pipeline across JPEG (incl. lossless + EXIF-oriented), PNG and WebP;
// the keyboard-shortcut dispatch reported in #102 is a UI-level concern.
static void should_rotate(dd_test* t)
{
	df_metadata_edits* md_edits = dd_alloc(t->alloc, sizeof *md_edits);
	if (!DD_EXPECT(t, md_edits != NULL))
	{
		return;
	}
	const size_t path_bytes = 3 * DF_PATH_CAP;
	uint8_t (*paths)[DF_PATH_CAP] = dd_alloc(t->alloc, path_bytes);
	if (!DD_EXPECT(t, paths != NULL))
	{
		dd_free(t->alloc, md_edits, sizeof *md_edits);
		return;
	}
	const dd_slice_u8 save_buf = dd_slice_of(paths[0], DF_PATH_CAP);
	const dd_slice_u8 load_buf = dd_slice_of(paths[1], DF_PATH_CAP);
	const dd_slice_u8 exp_buf = dd_slice_of(paths[2], DF_PATH_CAP);
	df_metadata_edits_init(md_edits);
	md_edits->has_orientation = true;
	md_edits->orientation = DD_ORIENTATION_TOP_LEFT;
	df_files ff;
	df_files_init(&ff);

	{
		const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), save_buf);
		const dd_string load_path = test_file_in(df_cs("Test.jpg"), load_buf);
		const dd_string exp_path = test_file_in(df_cs("Test90.jpg"), exp_buf);

		df_file_load_result loaded = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
		const ld_size dims = df_file_load_result_dimensions(&loaded);

		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.crop = df_quadd_transform(df_quadd_from_size(dims), DRAW_SIMPLE_ROT_90);

		update_file_and_free(&ff, load_path, save_path, md_edits, &edits);

		df_item_metadata expected = df_extract_properties(exp_path, DF_TEST_META_ALL);
		const df_item_metadata actual = df_extract_properties(save_path, DF_TEST_META_ALL);
		expected.width = (uint16_t)dims.height;
		expected.height = (uint16_t)dims.width;

		df_expect_metadata(t, &expected, &actual, "Should rotate Test.jpg", __FILE__, __LINE__);

		df_file_load_result_free(&loaded);
	}

	{
		const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), save_buf);
		const dd_string load_path = test_file_in(df_cs("exif-rotated.jpg"), load_buf);

		df_file_load_result loaded = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
		const ld_size dims = df_file_load_result_dimensions(&loaded);

		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.crop = df_quadd_transform(df_quadd_from_size(dims), DRAW_SIMPLE_ROT_90);

		update_file_and_free(&ff, load_path, save_path, md_edits, &edits);

		const df_item_metadata actual_exif = df_extract_properties(save_path, DF_TEST_META_EXIF);
		df_expect_orientation_eq(t, DD_ORIENTATION_TOP_LEFT, actual_exif.orientation, "orientation", __FILE__,
		                         __LINE__);

		df_file_load_result_free(&loaded);
	}

	{
		const dd_string save_path = df_test_temps_next_path(df_cs(".png"), save_buf);
		const dd_string load_path = test_file_in(df_cs("engine.png"), load_buf);

		df_file_load_result loaded = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
		const ld_size dims = df_file_load_result_dimensions(&loaded);

		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.crop = df_quadd_transform(df_quadd_from_size(dims), DRAW_SIMPLE_ROT_90);

		update_file_and_free(&ff, load_path, save_path, NULL, &edits);

		df_file_load_result updated = df_files_load(&ff, save_path, false, DF_DECODE_INTENT_DISPLAY);
		const ld_size up_dims = df_file_load_result_dimensions(&updated);
		df_expect_i32_eq(t, dims.height, up_dims.width, "png width", __FILE__, __LINE__);
		df_expect_i32_eq(t, dims.width, up_dims.height, "png height", __FILE__, __LINE__);

		df_file_load_result_free(&updated);
		df_file_load_result_free(&loaded);
	}

	{
		const dd_string save_path = df_test_temps_next_path(df_cs(".webp"), save_buf);
		const dd_string load_path = test_file_in(df_cs("lake.webp"), load_buf);

		df_file_load_result loaded = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
		const ld_size dims = df_file_load_result_dimensions(&loaded);

		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.crop = df_quadd_transform(df_quadd_from_size(dims), DRAW_SIMPLE_ROT_90);

		update_file_and_free(&ff, load_path, save_path, NULL, &edits);

		df_file_load_result updated = df_files_load(&ff, save_path, false, DF_DECODE_INTENT_DISPLAY);
		const ld_size up_dims = df_file_load_result_dimensions(&updated);
		df_expect_bool_eq(t, false, df_file_load_result_is_empty(&updated), "webp result empty", __FILE__, __LINE__);
		df_expect_i32_eq(t, dims.height, up_dims.width, "webp width", __FILE__, __LINE__);
		df_expect_i32_eq(t, dims.width, up_dims.height, "webp height", __FILE__, __LINE__);

		df_file_load_result_free(&updated);
		df_file_load_result_free(&loaded);
	}

	df_files_free(&ff);
	df_metadata_edits_free(md_edits);
	dd_free(t->alloc, md_edits, sizeof *md_edits);
	dd_free(t->alloc, paths, path_bytes);
}

static void should_not_cpu_transform_planar_surfaces(dd_test* t)
{
	df_image* planar = df_image_create(DD_PIXEL_NV12, 8, 8);
	df_image* rotated = df_image_create(DD_PIXEL_NV12, 8, 8);
	if (!df_expect_bool_eq(t, true, planar != NULL && rotated != NULL, "nv12 surface allocates", __FILE__, __LINE__))
	{
		df_image_release(planar);
		df_image_release(rotated);
		return;
	}

	const dd_status st = draw_surface_transform(df_image_view(planar), DRAW_SIMPLE_ROT_90, rotated->pixels);
	df_expect_bool_eq(t, false, st == DD_OK, "planar surfaces are not transformed as packed pixels", __FILE__,
	                  __LINE__);

	df_image_release(rotated);
	df_image_release(planar);
}

static void should_rotate133(dd_test* t)
{
	uint8_t* save_buf = dd_alloc(t->alloc, DF_PATH_CAP);
	if (!DD_EXPECT(t, save_buf != NULL))
	{
		return;
	}
	uint8_t load_buf[DF_PATH_CAP];
	const dd_string save_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(save_buf, DF_PATH_CAP));
	const dd_string load_path = test_file_in(df_cs("Test.jpg"), dd_slice_of(load_buf, sizeof load_buf));

	df_files ff;
	df_files_init(&ff);
	df_file_load_result loaded = df_files_load(&ff, load_path, false, DF_DECODE_INTENT_DISPLAY);
	const ld_size dims = df_file_load_result_dimensions(&loaded);

	const df_quadd crop = df_quadd_from_size(dims);
	df_image_edits edits;
	df_image_edits_init(&edits);
	edits.crop = df_quadd_rotate(crop, 133.0, df_quadd_center_point(crop));

	update_file_and_free(&ff, load_path, save_path, NULL, &edits);

	const df_item_metadata actual = df_extract_properties(save_path, DF_TEST_META_ALL);
	df_item_metadata expected = df_expected_test_jpg();
	expected.width = 576;
	expected.height = 384;
	df_expect_metadata(t, &expected, &actual, "Should rotate 133", __FILE__, __LINE__);

	df_file_load_result_free(&loaded);
	df_files_free(&ff);
	dd_free(t->alloc, save_buf, DF_PATH_CAP);
}

/* ---- Globe rasteriser helpers & tests ------------------------------------------------------------------------ */

static const df_image* make_globe_test_source(void)
{
	df_image* source = df_image_create(DD_PIXEL_BGRA8, 256, 128);
	if (source == NULL)
	{
		return NULL;
	}
	for (int32_t y = 0; y < 128; ++y)
	{
		uint32_t* line = (uint32_t*)(source->pixels.pixels + (ptrdiff_t)y * source->pixels.stride);
		for (int32_t x = 0; x < 256; ++x)
		{
			line[x] = y < 32 ? color_rgb(0, 255, 0) : (x < 128 ? color_rgb(255, 0, 0) : color_rgb(0, 0, 255));
		}
	}
	return source;
}

static const df_image* make_globe_ramp_source(void)
{
	df_image* source = df_image_create(DD_PIXEL_BGRA8, 256, 128);
	if (source == NULL)
	{
		return NULL;
	}
	for (int32_t y = 0; y < 128; ++y)
	{
		uint32_t* line = (uint32_t*)(source->pixels.pixels + (ptrdiff_t)y * source->pixels.stride);
		for (int32_t x = 0; x < 256; ++x)
		{
			const uint32_t ramp = (uint32_t)(x < 128 ? x * 2 : (255 - x) * 2);
			line[x] = color_rgb(255, 0, ramp);
		}
	}
	return source;
}

static char globe_hue(uint32_t c)
{
	if (color_a(c) < 128u)
	{
		return '-';
	}
	const uint32_t r = color_r(c);
	const uint32_t g = color_g(c);
	const uint32_t b = color_b(c);
	if (r > g && r > b)
	{
		return 'r';
	}
	if (g > r && g > b)
	{
		return 'g';
	}
	if (b > r && b > g)
	{
		return 'b';
	}
	return '?';
}

typedef struct globe_tile_req
{
	int32_t z;
	int32_t x;
	int32_t y;
} globe_tile_req;

typedef struct one_tile_ctx
{
	df_image* blue;
	df_array wanted; /* globe_tile_req */
	int32_t deepest;
} one_tile_ctx;

static int32_t one_tile_max_level(void* ctx)
{
	return ((const one_tile_ctx*)ctx)->deepest;
}

static const df_image* one_tile_get(void* ctx, int32_t z, int32_t x, int32_t y)
{
	const one_tile_ctx* self = (const one_tile_ctx*)ctx;
	if (z == 0 && x == 0 && y == 0)
	{
		return df_image_retain(self->blue);
	}
	return NULL;
}

static void one_tile_want(void* ctx, int32_t z, int32_t x, int32_t y)
{
	one_tile_ctx* self = (one_tile_ctx*)ctx;
	globe_tile_req* req = (globe_tile_req*)df_array_push(&self->wanted);
	if (req != NULL)
	{
		req->z = z;
		req->x = x;
		req->y = y;
	}
}

// Explore drapes map tiles over the globe at the level each part of it needs, standing the nearest loaded
// ancestor in for a tile still on its way, and the world map in where no tile reaches - round the poles, past
// the latitudes Web Mercator covers.
static void should_drape_map_tiles_over_the_globe(dd_test* t)
{
	one_tile_ctx tiles_ctx;
	tiles_ctx.blue = df_image_create(DD_PIXEL_BGRA8, 256, 256);
	df_array_init(&tiles_ctx.wanted, sizeof(globe_tile_req));
	tiles_ctx.deepest = 3;
	if (!df_expect_bool_eq(t, true, tiles_ctx.blue != NULL, "tile allocated", __FILE__, __LINE__))
	{
		df_array_free(&tiles_ctx.wanted);
		return;
	}
	for (int32_t y = 0; y < 256; ++y)
	{
		uint32_t* line = (uint32_t*)(tiles_ctx.blue->pixels.pixels + (ptrdiff_t)y * tiles_ctx.blue->pixels.stride);
		for (int32_t x = 0; x < 256; ++x)
		{
			line[x] = color_rgb(0, 0, 255);
		}
	}

	df_globe_tile_source tiles = {&tiles_ctx, one_tile_max_level, one_tile_get, one_tile_want};

	const df_image* world = make_globe_test_source();
	df_image* destination = df_image_create(DD_PIXEL_BGRA8, 208, 208);
	if (!df_expect_bool_eq(t, true, world != NULL && destination != NULL, "globe buffers allocated", __FILE__,
	                       __LINE__))
	{
		df_image_release(world);
		df_image_release(destination);
		df_image_release(tiles_ctx.blue);
		df_array_free(&tiles_ctx.wanted);
		return;
	}

	df_globe_renderer renderer;
	df_globe_renderer_init(&renderer);
	df_globe_renderer_set_source(&renderer, world);

	const double radius = 100.0;
	const ld_point center = {104, 104};
	const df_globe_projection west = df_globe_projection_make((df_gps){0.0, -90.0}, center, radius);

	df_expect_bool_eq(t, true, df_globe_renderer_render(&renderer, destination->pixels, &west, NULL, NULL),
	                  "the globe renders without tiles", __FILE__, __LINE__);
	df_expect_i32_eq(t, 'r', (int32_t)globe_hue(image_get_pixel(destination, center.x, center.y)),
	                 "from the world map", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_globe_renderer_render(&renderer, destination->pixels, &west, &tiles, NULL),
	                  "and with them", __FILE__, __LINE__);
	df_expect_i32_eq(t, 'b', (int32_t)globe_hue(image_get_pixel(destination, center.x, center.y)),
	                 "the tile it has stands in for the finer one it wants", __FILE__, __LINE__);

	bool any_finer = false;
	bool all_within_deepest = true;
	for (size_t i = 0; i < tiles_ctx.wanted.count; ++i)
	{
		const globe_tile_req* req = (const globe_tile_req*)df_array_at(&tiles_ctx.wanted, i);
		if (req->z > 0)
		{
			any_finer = true;
		}
		if (req->z > tiles_ctx.deepest)
		{
			all_within_deepest = false;
		}
	}
	df_expect_bool_eq(t, true, any_finer, "the finer tile is asked for", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, all_within_deepest, "and none finer than the view reads", __FILE__, __LINE__);

	df_array_clear(&tiles_ctx.wanted);
	const df_globe_projection pole = df_globe_projection_make((df_gps){90.0, 0.0}, center, radius);
	df_expect_bool_eq(t, true, df_globe_renderer_render(&renderer, destination->pixels, &pole, &tiles, NULL),
	                  "a view of the pole renders", __FILE__, __LINE__);
	df_expect_i32_eq(t, 'g', (int32_t)globe_hue(image_get_pixel(destination, center.x, center.y)),
	                 "and the pole, which no tile covers, is the world map's", __FILE__, __LINE__);

	tiles_ctx.deepest = -1;
	df_array_clear(&tiles_ctx.wanted);
	(void)df_globe_renderer_render(&renderer, destination->pixels, &west, &tiles, NULL);
	df_expect_i32_eq(t, 'r', (int32_t)globe_hue(image_get_pixel(destination, center.x, center.y)),
	                 "a source offering no level draws none", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, tiles_ctx.wanted.count == 0, "and asks for none", __FILE__, __LINE__);

	df_globe_renderer_free(&renderer);
	df_image_release(world);
	df_image_release(destination);
	df_image_release(tiles_ctx.blue);
	df_array_free(&tiles_ctx.wanted);
}

typedef struct finer_tiles_ctx
{
	df_image* green;
	df_array wanted; /* globe_tile_req */
} finer_tiles_ctx;

static int32_t finer_tiles_max_level(void* ctx)
{
	(void)ctx;
	return 1;
}

static const df_image* finer_tiles_get(void* ctx, int32_t z, int32_t x, int32_t y)
{
	(void)x;
	(void)y;
	const finer_tiles_ctx* self = (const finer_tiles_ctx*)ctx;
	if (z == 2)
	{
		return df_image_retain(self->green);
	}
	return NULL;
}

static void finer_tiles_want(void* ctx, int32_t z, int32_t x, int32_t y)
{
	finer_tiles_ctx* self = (finer_tiles_ctx*)ctx;
	globe_tile_req* req = (globe_tile_req*)df_array_push(&self->wanted);
	if (req != NULL)
	{
		req->z = z;
		req->x = x;
		req->y = y;
	}
}

// After a zoom out, the finer tiles still held stand in for their quarters of a tile on its way - sharper than any
// ancestor - and are wanted meanwhile, so they are not let go while they do.
static void should_stand_finer_map_tiles_in_after_a_zoom_out(dd_test* t)
{
	finer_tiles_ctx tiles_ctx;
	tiles_ctx.green = df_image_create(DD_PIXEL_BGRA8, 256, 256);
	df_array_init(&tiles_ctx.wanted, sizeof(globe_tile_req));
	if (!df_expect_bool_eq(t, true, tiles_ctx.green != NULL, "tile allocated", __FILE__, __LINE__))
	{
		df_array_free(&tiles_ctx.wanted);
		return;
	}
	for (int32_t y = 0; y < 256; ++y)
	{
		uint32_t* line = (uint32_t*)(tiles_ctx.green->pixels.pixels + (ptrdiff_t)y * tiles_ctx.green->pixels.stride);
		for (int32_t x = 0; x < 256; ++x)
		{
			line[x] = color_rgb(0, 255, 0);
		}
	}

	df_globe_tile_source tiles = {&tiles_ctx, finer_tiles_max_level, finer_tiles_get, finer_tiles_want};

	const df_image* world = make_globe_test_source();
	df_image* destination = df_image_create(DD_PIXEL_BGRA8, 208, 208);
	if (!df_expect_bool_eq(t, true, world != NULL && destination != NULL, "globe buffers allocated", __FILE__,
	                       __LINE__))
	{
		df_image_release(world);
		df_image_release(destination);
		df_image_release(tiles_ctx.green);
		df_array_free(&tiles_ctx.wanted);
		return;
	}

	df_globe_renderer renderer;
	df_globe_renderer_init(&renderer);
	df_globe_renderer_set_source(&renderer, world);

	const ld_point center = {104, 104};
	const df_globe_projection proj = df_globe_projection_make((df_gps){0.0, -90.0}, center, 100.0);

	df_expect_bool_eq(t, true, df_globe_renderer_render(&renderer, destination->pixels, &proj, &tiles, NULL),
	                  "the globe renders", __FILE__, __LINE__);
	df_expect_i32_eq(t, 'g', (int32_t)globe_hue(image_get_pixel(destination, center.x, center.y)),
	                 "the finer tile held stands in for the one wanted", __FILE__, __LINE__);

	bool wanted_z1 = false;
	bool wanted_z2 = false;
	for (size_t i = 0; i < tiles_ctx.wanted.count; ++i)
	{
		const globe_tile_req* req = (const globe_tile_req*)df_array_at(&tiles_ctx.wanted, i);
		if (req->z == 1)
		{
			wanted_z1 = true;
		}
		if (req->z == 2)
		{
			wanted_z2 = true;
		}
	}
	df_expect_bool_eq(t, true, wanted_z1, "the tile wanted is still asked for", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, wanted_z2, "and the finer one kept while it stands in", __FILE__, __LINE__);

	df_globe_renderer_free(&renderer);
	df_image_release(world);
	df_image_release(destination);
	df_image_release(tiles_ctx.green);
	df_array_free(&tiles_ctx.wanted);
}

static void globe_seam_at(const df_globe_renderer* renderer, df_image* destination, df_gps view, ld_point center,
                          int32_t radius, int32_t* out_seam, int32_t* out_seams)
{
	const df_globe_projection proj = df_globe_projection_make(view, center, (double)radius);
	(void)df_globe_renderer_render(renderer, destination->pixels, &proj, NULL, NULL);

	char previous = globe_hue(image_get_pixel(destination, center.x - radius + 2, center.y));
	int32_t seam = -1000;
	int32_t seams = 0;

	for (int32_t x = center.x - radius + 3; x <= center.x + radius - 2; ++x)
	{
		const char hue = globe_hue(image_get_pixel(destination, x, center.y));
		if (hue == '-' || hue == '?')
		{
			continue;
		}
		if (hue != previous)
		{
			seams += 1;
			seam = x - center.x;
		}
		previous = hue;
	}

	*out_seam = seam;
	*out_seams = seams;
}

static void should_render_the_globe(dd_test* t)
{
	const df_image* world = make_globe_test_source();
	df_image* destination = df_image_create(DD_PIXEL_BGRA8, 208, 208);
	if (!df_expect_bool_eq(t, true, world != NULL && destination != NULL, "globe buffers allocated", __FILE__,
	                       __LINE__))
	{
		df_image_release(world);
		df_image_release(destination);
		return;
	}

	df_globe_renderer renderer;
	df_globe_renderer_init(&renderer);
	df_globe_renderer_set_source(&renderer, world);
	df_expect_bool_eq(t, true, df_globe_renderer_is_ready(&renderer), "the renderer keeps the world it was given",
	                  __FILE__, __LINE__);

	enum
	{
		RADIUS = 100
	};
	const ld_point center = {104, 104};

	{
		const df_globe_projection p = df_globe_projection_make((df_gps){0.0, -90.0}, center, (double)RADIUS);
		df_expect_bool_eq(t, true, df_globe_renderer_render(&renderer, destination->pixels, &p, NULL, NULL),
		                  "a view renders", __FILE__, __LINE__);
		df_expect_i32_eq(t, 'r', (int32_t)globe_hue(image_get_pixel(destination, center.x, center.y)),
		                 "the western hemisphere holds the centre", __FILE__, __LINE__);
	}
	{
		const df_globe_projection p = df_globe_projection_make((df_gps){0.0, 90.0}, center, (double)RADIUS);
		df_expect_bool_eq(t, true, df_globe_renderer_render(&renderer, destination->pixels, &p, NULL, NULL),
		                  "the opposite view renders", __FILE__, __LINE__);
		df_expect_i32_eq(t, 'b', (int32_t)globe_hue(image_get_pixel(destination, center.x, center.y)),
		                 "and so does the eastern", __FILE__, __LINE__);
	}
	{
		const df_globe_projection p = df_globe_projection_make((df_gps){60.0, 0.0}, center, (double)RADIUS);
		df_expect_bool_eq(t, true, df_globe_renderer_render(&renderer, destination->pixels, &p, NULL, NULL),
		                  "a northern view renders", __FILE__, __LINE__);
		df_expect_i32_eq(t, 'g', (int32_t)globe_hue(image_get_pixel(destination, center.x, center.y)),
		                 "the north faces the viewer", __FILE__, __LINE__);
	}

	df_expect_u32_eq(t, 0u, color_a(image_get_pixel(destination, center.x + RADIUS + 4, center.y)),
	                 "beyond the sphere is transparent", __FILE__, __LINE__);
	df_expect_u32_eq(t, 255u, color_a(image_get_pixel(destination, center.x, center.y)), "the centre is opaque",
	                 __FILE__, __LINE__);

	bool feathered = false;
	for (int32_t x = center.x + RADIUS - 3; x <= center.x + RADIUS + 1; ++x)
	{
		const uint32_t alpha = color_a(image_get_pixel(destination, x, center.y));
		if (alpha > 0u && alpha < 255u)
		{
			feathered = true;
		}
	}
	df_expect_bool_eq(t, true, feathered, "the limb is antialiased rather than a staircase", __FILE__, __LINE__);

	int32_t meridian = 0;
	int32_t meridian_seams = 0;
	globe_seam_at(&renderer, destination, (df_gps){0.0, 0.0}, center, RADIUS, &meridian, &meridian_seams);
	df_expect_i32_eq(t, 1, meridian_seams, "the meridian is crossed once", __FILE__, __LINE__);
	df_expect_near(t, 0.0, (double)meridian, 2.0, "and sits at the centre", __FILE__, __LINE__);

	int32_t offset = 0;
	int32_t offset_seams = 0;
	globe_seam_at(&renderer, destination, (df_gps){0.0, -45.0}, center, RADIUS, &offset, &offset_seams);
	df_expect_i32_eq(t, 1, offset_seams, "an offset view still crosses once", __FILE__, __LINE__);
	df_expect_near(t, (double)RADIUS * 0.7071, (double)offset, 3.0, "at the sine of the turn", __FILE__, __LINE__);

	const df_gps date_line_view = {0.0, 179.9};
	int32_t date_line = 0;
	int32_t date_line_seams = 0;
	globe_seam_at(&renderer, destination, date_line_view, center, RADIUS, &date_line, &date_line_seams);
	df_expect_i32_eq(t, 1, date_line_seams, "the date line is crossed once, not many times", __FILE__, __LINE__);
	df_expect_near(t, 0.0, (double)date_line, 2.0, "and it too sits where the view says", __FILE__, __LINE__);

	const df_image* ramp_src = make_globe_ramp_source();
	df_globe_renderer ramp;
	df_globe_renderer_init(&ramp);
	df_globe_renderer_set_source(&ramp, ramp_src);
	const df_globe_projection dl_proj = df_globe_projection_make(date_line_view, center, (double)RADIUS);
	df_expect_bool_eq(t, true, df_globe_renderer_render(&ramp, destination->pixels, &dl_proj, NULL, NULL),
	                  "a world that says where each pixel came from renders", __FILE__, __LINE__);

	int32_t jumps = 0;
	double previous = -1.0;
	for (int32_t x = center.x - RADIUS / 2; x <= center.x + RADIUS / 2; ++x)
	{
		const uint32_t c = image_get_pixel(destination, x, center.y);
		const double red = (double)color_r(c);
		if (color_a(c) != 255u || red < 16.0)
		{
			continue;
		}
		const double position = 255.0 * (double)color_b(c) / red;
		if (previous >= 0.0 && fabs(position - previous) > 8.0)
		{
			jumps += 1;
		}
		previous = position;
	}
	df_expect_i32_eq(t, 0, jumps, "the row samples the map continuously across the date line", __FILE__, __LINE__);

	df_globe_renderer_free(&ramp);
	df_image_release(ramp_src);
	df_globe_renderer_free(&renderer);
	df_image_release(world);
	df_image_release(destination);
}

/* ---- Panorama rasteriser helpers & test ---------------------------------------------------------------------- */

static const df_image* make_panorama_test_source(void)
{
	df_image* source = df_image_create(DD_PIXEL_BGRA8, 512, 256);
	if (source == NULL)
	{
		return NULL;
	}
	for (int32_t y = 0; y < 256; ++y)
	{
		uint32_t* line = (uint32_t*)(source->pixels.pixels + (ptrdiff_t)y * source->pixels.stride);
		for (int32_t x = 0; x < 512; ++x)
		{
			line[x] = y < 128 ? color_rgb(0, 255, 0) : (x < 256 ? color_rgb(255, 0, 0) : color_rgb(0, 0, 255));
		}
	}
	return source;
}

static bool draw_panorama(const draw_panorama_source* image, const df_panorama_geometry* geometry,
                          const df_panorama_view* view, df_image* destination)
{
	const ld_sizef size = {(float)destination->pixels.width, (float)destination->pixels.height};
	const draw_panorama_params camera = df_panorama_shader_params(geometry, view, size);
	return draw_panorama_render(image, &camera, destination->pixels) == DD_OK;
}

static void check_panorama_edges(dd_test* t, const df_image* destination, const df_panorama_view* probe,
                                 const df_panorama_geometry* strip, const char* what)
{
	const ld_size dims = {destination->pixels.width, destination->pixels.height};
	const ld_sizef fdims = {(float)dims.width, (float)dims.height};
	int32_t over = 0;
	int32_t under = 0;

	for (int32_t x = 0; x < dims.width; ++x)
	{
		int32_t first = -1;
		int32_t last = -2;

		for (int32_t y = 0; y < dims.height; ++y)
		{
			double u = 0.0;
			double v = 0.0;
			if (!df_panorama_view_texel_at(probe, (double)x + 0.5, (double)y + 0.5, fdims, strip, &u, &v))
			{
				continue;
			}
			if (first < 0)
			{
				first = y;
			}
			last = y;
		}

		for (int32_t y = 0; y < dims.height; ++y)
		{
			const bool drawn = color_a(image_get_pixel(destination, x, y)) >= 128u;
			if (drawn && (y < first - 1 || y > last + 1))
			{
				over += 1;
			}
			if (!drawn && y > first && y < last)
			{
				under += 1;
			}
		}
	}

	char msg_over[96];
	char msg_under[96];
	(void)snprintf(msg_over, sizeof msg_over, "%s: nothing is drawn outside the file's own band", what);
	(void)snprintf(msg_under, sizeof msg_under, "%s: nothing inside it is left out", what);
	df_expect_i32_eq(t, 0, over, msg_over, __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, under, msg_under, __FILE__, __LINE__);
}

static void should_render_a_projected_panorama(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 16384);
	const df_image* source = make_panorama_test_source();
	df_image* destination = df_image_create(DD_PIXEL_BGRA8, 240, 160);
	if (!df_expect_bool_eq(t, true, source != NULL && destination != NULL, "panorama buffers allocated", __FILE__,
	                       __LINE__))
	{
		df_image_release(source);
		df_image_release(destination);
		dd_arena_free(&scratch);
		return;
	}

	draw_panorama_source* renderer = NULL;
	df_expect_bool_eq(
		t, true,
		draw_panorama_source_create(df_panorama_pixels(source), t->alloc, &scratch, &renderer) == DD_OK &&
			renderer != NULL,
		"the C renderer prepares the source it was given", __FILE__, __LINE__);

	const df_panorama_geometry sphere = {512, 256, 0, 0, 512, 256};

	enum
	{
		MIDDLE_X = 120,
		MIDDLE_Y = 80
	};

	df_panorama_view view;
	df_panorama_view_init(&view);
	df_panorama_view_reset(&view, &sphere);
	df_expect_bool_eq(t, true, draw_panorama(renderer, &sphere, &view, destination), "a view renders", __FILE__,
	                  __LINE__);

	df_expect_i32_eq(t, 'r', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X - 8, MIDDLE_Y + 40)),
	                 "west of the centre is the western quadrant", __FILE__, __LINE__);
	df_expect_i32_eq(t, 'b', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X + 8, MIDDLE_Y + 40)),
	                 "and east of it is the eastern", __FILE__, __LINE__);
	df_expect_i32_eq(t, 'g', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X, MIDDLE_Y - 40)),
	                 "above the horizon is the northern half", __FILE__, __LINE__);

	df_panorama_view_look_at(&view, DF_PANORAMA_PI / 2.0, 0.0);
	df_expect_bool_eq(t, true, draw_panorama(renderer, &sphere, &view, destination), "a turned view renders",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 'b', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X - 8, MIDDLE_Y + 40)),
	                 "a quarter turn east puts the eastern quadrant under the whole centre", __FILE__, __LINE__);
	df_expect_i32_eq(t, 'b', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X + 8, MIDDLE_Y + 40)),
	                 "on both sides of it", __FILE__, __LINE__);

	df_panorama_view_look_at(&view, 0.0, DF_PANORAMA_PI / 2.0);
	df_expect_bool_eq(t, true, draw_panorama(renderer, &sphere, &view, destination), "an upward view renders",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 'g', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X, MIDDLE_Y + 40)),
	                 "looking up is the northern half all the way down the frame", __FILE__, __LINE__);

	// A partial panorama ends.
	const df_panorama_geometry strip = df_panorama_geometry_assumed((ld_size){512, 64});
	df_image* strip_source = df_image_create(DD_PIXEL_BGRA8, 512, 64);
	if (strip_source != NULL)
	{
		for (int32_t y = 0; y < 64; ++y)
		{
			uint32_t* line = (uint32_t*)(strip_source->pixels.pixels + (ptrdiff_t)y * strip_source->pixels.stride);
			for (int32_t x = 0; x < 512; ++x)
			{
				line[x] = color_rgb(255, 0, 0);
			}
		}

		draw_panorama_source* partial = NULL;
		df_expect_bool_eq(
			t, true,
			draw_panorama_source_create(df_panorama_pixels(strip_source), t->alloc, &scratch, &partial) == DD_OK &&
				partial != NULL,
			"the C renderer prepares the strip", __FILE__, __LINE__);

		df_panorama_view strip_view;
		df_panorama_view_init(&strip_view);
		df_panorama_view_reset(&strip_view, &strip);
		df_expect_bool_eq(t, true, draw_panorama(partial, &strip, &strip_view, destination),
		                  "a partial panorama renders", __FILE__, __LINE__);
		df_expect_i32_eq(t, 'r', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X, MIDDLE_Y)),
		                 "the strip itself is drawn on the horizon", __FILE__, __LINE__);
		df_expect_i32_eq(t, '-', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X, 2)),
		                 "and above it is sphere the file does not hold", __FILE__, __LINE__);
		df_expect_i32_eq(t, '-', (int32_t)globe_hue(image_get_pixel(destination, MIDDLE_X, 157)),
		                 "as is below it", __FILE__, __LINE__);

		check_panorama_edges(t, destination, &strip_view, &strip, "level");

		df_panorama_view_look_at(&strip_view, 0.0, 12.0 * DF_PANORAMA_PI / 180.0);
		df_expect_bool_eq(t, true, draw_panorama(partial, &strip, &strip_view, destination),
		                  "a pitched partial renders", __FILE__, __LINE__);
		check_panorama_edges(t, destination, &strip_view, &strip, "pitched");

		draw_panorama_source_destroy(partial, t->alloc);
		df_image_release(strip_source);
	}

	// Planar YUV source is refused outright.
	df_image* planar = df_image_create(DD_PIXEL_NV12, 512, 256);
	if (planar != NULL)
	{
		draw_panorama_source* refused = NULL;
		df_expect_bool_eq(
			t, true,
			draw_panorama_source_create(df_panorama_pixels(planar), t->alloc, &scratch, &refused) == DD_UNSUPPORTED &&
				refused == NULL,
			"a planar source is refused rather than misread", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, draw_panorama(refused, &sphere, &view, destination), "and renders nothing",
		                  __FILE__, __LINE__);
		df_image_release(planar);
	}

	draw_panorama_source_destroy(renderer, t->alloc);
	df_image_release(destination);
	df_image_release(source);
	dd_arena_free(&scratch);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case render_cases[] = {
	{"Should unpremultiply surface alpha", should_unpremultiply_surface_alpha},
	{"Should keep planar surface colour across views", should_keep_planar_surface_colour_across_views},
	{"Should rasterise tiles identically to the whole surface",
	 should_rasterise_tiles_identically_to_the_whole_surface},
	{"Should rasterise one scene to one answer on every platform",
	 should_rasterise_one_scene_to_one_answer_on_every_platform},
	{"Should convert YUV surfaces for software rendering", should_convert_yuv_surfaces_for_software_rendering},
	{"Should tone map through a cube as a trilinear sample", should_tone_map_through_a_cube_as_a_trilinear_sample},
	{"Should area downscale packed and planar surfaces", should_area_downscale_packed_and_planar_surfaces},
	{"Should bilinear resize packed surfaces", should_bilinear_resize_packed_surfaces},
	{"Should estimate decode cost", should_estimate_decode_cost},
	{"Should refuse over budget sources", should_refuse_over_budget_sources},
	{"Should refuse an over budget raw", should_refuse_an_over_budget_raw},
	{"Should animate alpha between values", should_animate_alpha_between_values},
	{"Should fade at the same rate on any refresh rate", should_fade_at_the_same_rate_on_any_refresh_rate},
	{"Should skip alpha animation when disabled", should_skip_alpha_animation_when_disabled},

	// Sidebar charts
	{"Should scale month blocks logarithmically", should_scale_month_blocks_logarithmically},
	{"Should point at the pie chart wedge that was drawn", should_point_at_the_pie_wedge_that_was_drawn},
	{"Should reach every month block in the calendar chart", should_reach_every_month_block_in_the_calendar},
	{"Should retest calendar hover after refresh and pan", should_retest_calendar_hover_after_refresh_and_pan},
	{"Should draw sloped calendar faces", should_draw_sloped_calendar_faces},
	{"Should keep an overlapped calendar month selectable", should_keep_an_overlapped_month_selectable},

	// Colour adjustment
	{"Should leave colour unchanged when neutral", should_leave_colour_unchanged_when_neutral},
	// MEDIA-001 - saved colour adjustment must use the same BGRA channel order as preview paths.
	{"Should match the preview curve to the applied curve", should_match_the_preview_curve_to_the_applied_curve},
	{"Should desaturate to grey", should_desaturate_to_grey},

	// Surface transforms
	{"Should resize", should_resize},
	{"Should rotate", should_rotate},
	{"Should not CPU transform planar surfaces", should_not_cpu_transform_planar_surfaces},
	{"Should rotate 133", should_rotate133},
	{"Should render the globe", should_render_the_globe},
	{"Should drape map tiles over the globe", should_drape_map_tiles_over_the_globe},
	{"Should stand finer map tiles in after a zoom out", should_stand_finer_map_tiles_in_after_a_zoom_out},
	{"Should render a projected panorama", should_render_a_projected_panorama},
};

const dd_test_suite df_test_render_suite = {
	"render",
	render_cases,
	sizeof render_cases / sizeof render_cases[0],
};
