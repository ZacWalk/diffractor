// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's embedded assets via sys_resource_bytes and its runtime-drawn mark.

#include "app_resources.h"

#include "libdesktop/sys/resources.h"

#include <math.h>

dd_view_u8 df_load_app_resource(df_app_resource r)
{
	switch (r)
	{
	case DF_RESOURCE_SQL: return sys_resource_bytes(df_cs("sql"));
	case DF_RESOURCE_MAP_PNG: return sys_resource_bytes(df_cs("map_png"));
	case DF_RESOURCE_ICON_FONT: return sys_resource_bytes(df_cs("icon_font"));
	}
	return df_bytes_empty();
}

dd_view_u8 df_resource_sql(void)
{
	return df_load_app_resource(DF_RESOURCE_SQL);
}

dd_view_u8 df_resource_map_png(void)
{
	return df_load_app_resource(DF_RESOURCE_MAP_PNG);
}

dd_view_u8 df_resource_icon_font(void)
{
	return df_load_app_resource(DF_RESOURCE_ICON_FONT);
}

typedef struct df_logo_square
{
	double cx;
	double cy;
	uint32_t fill;
	uint32_t border;
} df_logo_square;

typedef struct df_logo_clip
{
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
} df_logo_clip;

enum
{
	DF_LOGO_SUPERSAMPLE = 4
};

/* Surface pixels are stored blue first (BGRA8: B in byte 0, G in byte 1, R in byte 2, A in byte 3). */
static inline uint32_t logo_bgra(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
	return (b & 0xFFu) | ((g & 0xFFu) << 8) | ((r & 0xFFu) << 16) | ((a & 0xFFu) << 24);
}

static inline int32_t logo_round(double v)
{
	return (int32_t)llround(v);
}

static void logo_fill_rect(uint32_t* buffer, int32_t n, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t c,
                           df_logo_clip clip)
{
	if (x0 < 0)
	{
		x0 = 0;
	}
	if (x0 < clip.left)
	{
		x0 = clip.left;
	}
	if (y0 < 0)
	{
		y0 = 0;
	}
	if (y0 < clip.top)
	{
		y0 = clip.top;
	}
	if (x1 > n - 1)
	{
		x1 = n - 1;
	}
	if (x1 > clip.right - 1)
	{
		x1 = clip.right - 1;
	}
	if (y1 > n - 1)
	{
		y1 = n - 1;
	}
	if (y1 > clip.bottom - 1)
	{
		y1 = clip.bottom - 1;
	}

	for (int32_t y = y0; y <= y1; ++y)
	{
		uint32_t* line = buffer + (size_t)y * (size_t)n;
		for (int32_t x = x0; x <= x1; ++x)
		{
			line[x] = c;
		}
	}
}

static void logo_draw_square(uint32_t* buffer, int32_t n, df_logo_square sq, double size, int32_t border_width,
                             df_logo_clip clip)
{
	const double half = size / 2.0;
	const int32_t x0 = logo_round(sq.cx - half);
	const int32_t y0 = logo_round(sq.cy - half);
	const int32_t x1 = logo_round(sq.cx + half);
	const int32_t y1 = logo_round(sq.cy + half);

	logo_fill_rect(buffer, n, x0, y0, x1, y1, sq.border, clip);
	logo_fill_rect(buffer, n, x0 + border_width, y0 + border_width, x1 - border_width, y1 - border_width, sq.fill,
	               clip);
}

void df_fill_app_logo(dd_image_slice surface)
{
	const int32_t cx = surface.width;
	const int32_t cy = surface.height;
	const int32_t extent = df_min_i32(cx, cy);
	if (extent <= 0 || surface.pixels == NULL)
	{
		return;
	}

	const int32_t n = extent * DF_LOGO_SUPERSAMPLE;
	size_t buf_bytes = 0;
	if (!dd_mul_size((size_t)n, (size_t)n, &buf_bytes) || !dd_mul_size(buf_bytes, sizeof(uint32_t), &buf_bytes))
	{
		return;
	}

	const dd_allocator* alloc = df_alloc();
	uint32_t* buffer = (uint32_t*)alloc->alloc(alloc->ctx, buf_bytes);
	if (buffer == NULL)
	{
		return;
	}
	memset(buffer, 0, buf_bytes);

	const double size = (double)n * 0.45;
	const double offset = size * 1.11;
	const double middle = (double)n / 2.0;
	const int32_t raw_border = (int32_t)(size * 0.08);
	const int32_t border_width = raw_border > 1 ? raw_border : 1;
	const df_logo_clip no_clip = {0, 0, n, n};

	const df_logo_square green = {middle, middle - offset / 2.0, logo_bgra(0x00, 0xb0, 0x50, 0xff),
	                              logo_bgra(0x00, 0x8a, 0x3e, 0xff)};
	const df_logo_square blue = {middle + offset / 2.0, middle, logo_bgra(0x00, 0x70, 0xc0, 0xff),
	                             logo_bgra(0x00, 0x54, 0x90, 0xff)};
	const df_logo_square red = {middle, middle + offset / 2.0, logo_bgra(0xc0, 0x00, 0x00, 0xff),
	                            logo_bgra(0x90, 0x00, 0x00, 0xff)};
	const df_logo_square yellow = {middle - offset / 2.0, middle, logo_bgra(0xff, 0xc0, 0x00, 0xff),
	                               logo_bgra(0xbf, 0x90, 0x00, 0xff)};

	logo_draw_square(buffer, n, green, size, border_width, no_clip);
	logo_draw_square(buffer, n, blue, size, border_width, no_clip);
	logo_draw_square(buffer, n, red, size, border_width, no_clip);
	logo_draw_square(buffer, n, yellow, size, border_width, no_clip);

	const double half = size / 2.0;
	const df_logo_clip green_patch = {logo_round(green.cx - half - (double)border_width), logo_round(green.cy),
	                                  logo_round(green.cx), logo_round(green.cy + half + (double)border_width)};
	logo_draw_square(buffer, n, green, size, border_width, green_patch);

	const int32_t left = (cx - extent) / 2;
	const int32_t top = (cy - extent) / 2;
	const uint32_t samples = (uint32_t)(DF_LOGO_SUPERSAMPLE * DF_LOGO_SUPERSAMPLE);

	for (int32_t y = 0; y < cy; ++y)
	{
		uint8_t* row_bytes = surface.pixels + (ptrdiff_t)y * surface.stride;
		for (int32_t x = 0; x < cx; ++x)
		{
			const int32_t sx = (x - left) * DF_LOGO_SUPERSAMPLE;
			const int32_t sy = (y - top) * DF_LOGO_SUPERSAMPLE;

			uint32_t out_pixel = 0;
			if (sx >= 0 && sy >= 0 && sx < n && sy < n)
			{
				uint32_t r = 0;
				uint32_t g = 0;
				uint32_t b = 0;
				uint32_t opaque = 0;

				for (int32_t j = 0; j < DF_LOGO_SUPERSAMPLE; ++j)
				{
					const uint32_t* src = buffer + (size_t)(sy + j) * (size_t)n + (size_t)sx;
					for (int32_t i = 0; i < DF_LOGO_SUPERSAMPLE; ++i)
					{
						const uint32_t c = src[i];
						if (c == 0)
						{
							continue;
						}
						b += c & 0xFFu;
						g += (c >> 8) & 0xFFu;
						r += (c >> 16) & 0xFFu;
						++opaque;
					}
				}

				if (opaque != 0)
				{
					out_pixel = logo_bgra(r / opaque, g / opaque, b / opaque, (opaque * 255u) / samples);
				}
			}

			memcpy(row_bytes + (size_t)x * 4u, &out_pixel, sizeof out_pixel);
		}
	}

	alloc->free(alloc->ctx, buffer, buf_bytes);
}
