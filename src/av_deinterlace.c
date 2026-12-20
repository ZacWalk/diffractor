// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Interlaced video made progressive on the CPU, a field at a time. A line between a field's own is
// predicted from the other field's lines in the frames either side of the instant the field was taken, and
// held to that prediction as closely as the motion around it allows: where nothing moved it is the other
// field's line, at full vertical detail, and where something did it is made from the field's own lines. The
// motion test is yadif's and the filters are the Weston three-field deinterlacer's (BBC R&D White Paper
// WHP 102), as FFmpeg's bwdif combines them. Only the frame before is read, so no picture waits for the
// frame after it.

#include "av_deinterlace.h"

#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>

/* Out of 8192. Across a field's own lines, the rows either side and the rows beyond them - near and far -
   as a low-pass beside the other field's detail, or alone where the other field cannot be used. Across
   the other field's lines, a high-pass from the row itself and the rows two and four away, which brings
   back the vertical detail a field alone cannot hold. Over a flat picture each low-pass sums to 8192 and
   the high-pass to nothing. */
enum
{
	DF_DEINT_LOW_NEAR = 4309,
	DF_DEINT_LOW_FAR = 213,
	DF_DEINT_HIGH_0 = 5570,
	DF_DEINT_HIGH_2 = 3801,
	DF_DEINT_HIGH_4 = 1016,
	DF_DEINT_ALONE_NEAR = 5077,
	DF_DEINT_ALONE_FAR = 981
};

static int32_t abs_i32(int32_t v)
{
	return v < 0 ? -v : v;
}

/* The row a field holds nearest y: y itself inside the plane, and past its top or bottom that field's
   nearest row, so a filter reaching over an edge reads the field it meant to. */
static int32_t field_row(int32_t y, int32_t height)
{
	if (y < 0)
	{
		return y & 1;
	}
	if (y >= height)
	{
		return height - 1 - (((height - 1) ^ y) & 1);
	}
	return y;
}

typedef struct plane_view
{
	const uint8_t* data;
	ptrdiff_t stride;
} plane_view;

typedef struct plane_job
{
	plane_view current;
	/* No rows where there is no frame before. */
	plane_view previous;
	uint8_t* out;
	ptrdiff_t out_stride;
	int32_t samples;
	int32_t height;
	/* The largest value a sample holds: 255, or 1023 shifted up into P010's top ten bits. */
	int32_t top;
} plane_job;

static const uint8_t* row_u8(plane_view plane, int32_t y, int32_t height)
{
	return plane.data + plane.stride * field_row(y, height);
}

static const uint16_t* row_u16(plane_view plane, int32_t y, int32_t height)
{
	return (const uint16_t*)(const void*)(plane.data + plane.stride * field_row(y, height));
}

static void fill_plane_u8(const plane_job* job, int32_t kept, bool second_field)
{
	const int32_t height = job->height;
	const bool has_previous = job->previous.data != NULL;
	const plane_view current = job->current;
	const plane_view earlier = second_field ? current : job->previous;

	for (int32_t y = 0; y < height; ++y)
	{
		uint8_t* const dst = job->out + job->out_stride * y;
		const uint8_t* const own = current.data + current.stride * y;

		if ((y & 1) == kept || height < 2)
		{
			memcpy(dst, own, (size_t)job->samples);
			continue;
		}

		const uint8_t* const up = row_u8(current, y - 1, height);
		const uint8_t* const down = row_u8(current, y + 1, height);
		const uint8_t* const up3 = row_u8(current, y - 3, height);
		const uint8_t* const down3 = row_u8(current, y + 3, height);

		if (!has_previous)
		{
			for (int32_t x = 0; x < job->samples; ++x)
			{
				const int32_t value = (DF_DEINT_ALONE_NEAR * ((int32_t)up[x] + (int32_t)down[x]) -
				                       DF_DEINT_ALONE_FAR * ((int32_t)up3[x] + (int32_t)down3[x])) >>
				                      13;
				dst[x] = (uint8_t)df_clamp_i32(value, 0, job->top);
			}
			continue;
		}

		const uint8_t* const a0 = row_u8(earlier, y, height);
		const uint8_t* const a2 = row_u8(earlier, y - 2, height);
		const uint8_t* const a2_below = row_u8(earlier, y + 2, height);
		const uint8_t* const a4 = row_u8(earlier, y - 4, height);
		const uint8_t* const a4_below = row_u8(earlier, y + 4, height);
		const uint8_t* const b2 = row_u8(current, y - 2, height);
		const uint8_t* const b2_below = row_u8(current, y + 2, height);
		const uint8_t* const b4 = row_u8(current, y - 4, height);
		const uint8_t* const b4_below = row_u8(current, y + 4, height);
		const uint8_t* const before = row_u8(job->previous, y, height);
		const uint8_t* const before_up = row_u8(job->previous, y - 1, height);
		const uint8_t* const before_down = row_u8(job->previous, y + 1, height);

		for (int32_t x = 0; x < job->samples; ++x)
		{
			const int32_t c = up[x];
			const int32_t e = down[x];
			const int32_t across = (int32_t)a0[x] + (int32_t)own[x];
			const int32_t predicted = across >> 1;
			const int32_t moved_here = abs_i32((int32_t)before[x] - (int32_t)own[x]);
			const int32_t moved_beside = (abs_i32((int32_t)before_up[x] - c) + abs_i32((int32_t)before_down[x] - e)) >>
			                             1;
			int32_t allowed = df_max_i32(moved_here >> 1, moved_beside);

			if (allowed == 0)
			{
				dst[x] = (uint8_t)predicted;
				continue;
			}

			const int32_t above = (((int32_t)a2[x] + (int32_t)b2[x]) >> 1) - c;
			const int32_t below = (((int32_t)a2_below[x] + (int32_t)b2_below[x]) >> 1) - e;
			const int32_t from_up = predicted - c;
			const int32_t from_down = predicted - e;
			const int32_t most = df_max_i32(df_max_i32(from_down, from_up), df_min_i32(above, below));
			const int32_t least = df_min_i32(df_min_i32(from_down, from_up), df_max_i32(above, below));
			allowed = df_max_i32(df_max_i32(allowed, least), -most);

			int32_t value = 0;
			if (abs_i32(c - e) > moved_here)
			{
				const int32_t near_other = (int32_t)a2[x] + (int32_t)b2[x] + (int32_t)a2_below[x] +
				                           (int32_t)b2_below[x];
				const int32_t far_other = (int32_t)a4[x] + (int32_t)b4[x] + (int32_t)a4_below[x] + (int32_t)b4_below[x];
				value = (((DF_DEINT_HIGH_0 * across - DF_DEINT_HIGH_2 * near_other + DF_DEINT_HIGH_4 * far_other) >>
				          2) +
				         DF_DEINT_LOW_NEAR * (c + e) - DF_DEINT_LOW_FAR * ((int32_t)up3[x] + (int32_t)down3[x])) >>
				        13;
			}
			else
			{
				value = (DF_DEINT_ALONE_NEAR * (c + e) - DF_DEINT_ALONE_FAR * ((int32_t)up3[x] + (int32_t)down3[x])) >>
				        13;
			}

			value = df_clamp_i32(value, predicted - allowed, predicted + allowed);
			dst[x] = (uint8_t)df_clamp_i32(value, 0, job->top);
		}
	}
}

static void fill_plane_u16(const plane_job* job, int32_t kept, bool second_field)
{
	const int32_t height = job->height;
	const bool has_previous = job->previous.data != NULL;
	const plane_view current = job->current;
	const plane_view earlier = second_field ? current : job->previous;

	for (int32_t y = 0; y < height; ++y)
	{
		uint16_t* const dst = (uint16_t*)(void*)(job->out + job->out_stride * y);
		const uint16_t* const own = (const uint16_t*)(const void*)(current.data + current.stride * y);

		if ((y & 1) == kept || height < 2)
		{
			memcpy(dst, own, sizeof(uint16_t) * (size_t)job->samples);
			continue;
		}

		const uint16_t* const up = row_u16(current, y - 1, height);
		const uint16_t* const down = row_u16(current, y + 1, height);
		const uint16_t* const up3 = row_u16(current, y - 3, height);
		const uint16_t* const down3 = row_u16(current, y + 3, height);

		if (!has_previous)
		{
			for (int32_t x = 0; x < job->samples; ++x)
			{
				const int32_t value = (DF_DEINT_ALONE_NEAR * ((int32_t)up[x] + (int32_t)down[x]) -
				                       DF_DEINT_ALONE_FAR * ((int32_t)up3[x] + (int32_t)down3[x])) >>
				                      13;
				dst[x] = (uint16_t)df_clamp_i32(value, 0, job->top);
			}
			continue;
		}

		const uint16_t* const a0 = row_u16(earlier, y, height);
		const uint16_t* const a2 = row_u16(earlier, y - 2, height);
		const uint16_t* const a2_below = row_u16(earlier, y + 2, height);
		const uint16_t* const a4 = row_u16(earlier, y - 4, height);
		const uint16_t* const a4_below = row_u16(earlier, y + 4, height);
		const uint16_t* const b2 = row_u16(current, y - 2, height);
		const uint16_t* const b2_below = row_u16(current, y + 2, height);
		const uint16_t* const b4 = row_u16(current, y - 4, height);
		const uint16_t* const b4_below = row_u16(current, y + 4, height);
		const uint16_t* const before = row_u16(job->previous, y, height);
		const uint16_t* const before_up = row_u16(job->previous, y - 1, height);
		const uint16_t* const before_down = row_u16(job->previous, y + 1, height);

		for (int32_t x = 0; x < job->samples; ++x)
		{
			const int32_t c = up[x];
			const int32_t e = down[x];
			const int32_t across = (int32_t)a0[x] + (int32_t)own[x];
			const int32_t predicted = across >> 1;
			const int32_t moved_here = abs_i32((int32_t)before[x] - (int32_t)own[x]);
			const int32_t moved_beside = (abs_i32((int32_t)before_up[x] - c) + abs_i32((int32_t)before_down[x] - e)) >>
			                             1;
			int32_t allowed = df_max_i32(moved_here >> 1, moved_beside);

			if (allowed == 0)
			{
				dst[x] = (uint16_t)predicted;
				continue;
			}

			const int32_t above = (((int32_t)a2[x] + (int32_t)b2[x]) >> 1) - c;
			const int32_t below = (((int32_t)a2_below[x] + (int32_t)b2_below[x]) >> 1) - e;
			const int32_t from_up = predicted - c;
			const int32_t from_down = predicted - e;
			const int32_t most = df_max_i32(df_max_i32(from_down, from_up), df_min_i32(above, below));
			const int32_t least = df_min_i32(df_min_i32(from_down, from_up), df_max_i32(above, below));
			allowed = df_max_i32(df_max_i32(allowed, least), -most);

			int32_t value = 0;
			if (abs_i32(c - e) > moved_here)
			{
				const int32_t near_other = (int32_t)a2[x] + (int32_t)b2[x] + (int32_t)a2_below[x] +
				                           (int32_t)b2_below[x];
				const int32_t far_other = (int32_t)a4[x] + (int32_t)b4[x] + (int32_t)a4_below[x] + (int32_t)b4_below[x];
				value = (((DF_DEINT_HIGH_0 * across - DF_DEINT_HIGH_2 * near_other + DF_DEINT_HIGH_4 * far_other) >>
				          2) +
				         DF_DEINT_LOW_NEAR * (c + e) - DF_DEINT_LOW_FAR * ((int32_t)up3[x] + (int32_t)down3[x])) >>
				        13;
			}
			else
			{
				value = (DF_DEINT_ALONE_NEAR * (c + e) - DF_DEINT_ALONE_FAR * ((int32_t)up3[x] + (int32_t)down3[x])) >>
				        13;
			}

			value = df_clamp_i32(value, predicted - allowed, predicted + allowed);
			dst[x] = (uint16_t)df_clamp_i32(value, 0, job->top);
		}
	}
}

bool df_av_can_deinterlace(int32_t pixel_format)
{
	const AVPixFmtDescriptor* const desc = av_pix_fmt_desc_get((enum AVPixelFormat)pixel_format);
	if (desc == NULL || desc->nb_components < 1)
	{
		return false;
	}

	const uint64_t refused = AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BITSTREAM |
	                         AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BAYER | AV_PIX_FMT_FLAG_FLOAT;
	if ((desc->flags & refused) != 0)
	{
		return false;
	}

	/* A packed layout shares a plane between luma and chroma - YUYV - or a word between samples. */
	if (desc->nb_components > 1 && (desc->flags & AV_PIX_FMT_FLAG_PLANAR) == 0)
	{
		return false;
	}

	for (int c = 0; c < desc->nb_components; ++c)
	{
		if (desc->comp[c].depth + desc->comp[c].shift > 16)
		{
			return false;
		}
	}

	return true;
}

bool df_av_is_interlaced(const AVFrame* frame)
{
	if (frame == NULL)
	{
		return false;
	}
	return (frame->flags & AV_FRAME_FLAG_INTERLACED) != 0;
}

bool df_av_deinterlace_field(const AVFrame* current, const AVFrame* previous, bool second_field, AVFrame* out)
{
	if (current == NULL || out == NULL)
	{
		return false;
	}

	const enum AVPixelFormat format = (enum AVPixelFormat)current->format;
	if (!df_av_can_deinterlace(current->format) || current->width < 1 || current->height < 1 ||
	    current->data[0] == NULL)
	{
		return false;
	}

	/* A frame of another shape - where the stream changed size - says nothing of what moved in this one. */
	if (previous != NULL && (previous->format != current->format || previous->width != current->width ||
	                         previous->height != current->height || previous->data[0] == NULL))
	{
		previous = NULL;
	}

	av_frame_unref(out);
	out->format = current->format;
	out->width = current->width;
	out->height = current->height;

	if (av_frame_get_buffer(out, 0) < 0 || av_frame_copy_props(out, current) < 0)
	{
		av_frame_unref(out);
		return false;
	}

	out->flags &= ~(AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST);

	const AVPixFmtDescriptor* const desc = av_pix_fmt_desc_get(format);
	/* The field shown first holds the even rows where the top field leads, and the odd where the bottom does. */
	const int32_t first_rows = (current->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) != 0 ? 0 : 1;
	const int32_t kept = second_field ? 1 - first_rows : first_rows;
	const int plane_count = av_pix_fmt_count_planes(format);

	for (int plane = 0; plane < plane_count; ++plane)
	{
		/* The first component a plane holds says how deep its samples are, and whether it is chroma, which a
		   layout may hold at fewer rows. */
		int component = 0;
		while (component < desc->nb_components && desc->comp[component].plane != plane)
		{
			++component;
		}
		if (component == desc->nb_components)
		{
			continue;
		}

		const AVComponentDescriptor comp = desc->comp[component];
		const int32_t bytes = comp.depth + comp.shift > 8 ? 2 : 1;
		const int32_t row_bytes = av_image_get_linesize(format, current->width, plane);
		if (row_bytes <= 0)
		{
			continue;
		}

		plane_job job;
		memset(&job, 0, sizeof(job));
		job.current.data = current->data[plane];
		job.current.stride = current->linesize[plane];
		if (previous != NULL)
		{
			job.previous.data = previous->data[plane];
			job.previous.stride = previous->linesize[plane];
		}
		job.out = out->data[plane];
		job.out_stride = out->linesize[plane];
		job.samples = row_bytes / bytes;
		job.height = (component == 1 || component == 2) ? AV_CEIL_RSHIFT(current->height, desc->log2_chroma_h)
		                                                : current->height;
		job.top = ((1 << comp.depth) - 1) << comp.shift;

		if (bytes == 1)
		{
			fill_plane_u8(&job, kept, second_field);
		}
		else
		{
			fill_plane_u16(&job, kept, second_field);
		}
	}

	return true;
}
