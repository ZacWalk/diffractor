// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Audio resampler, video scaler, HDR tone mapping, still image fallback decoder,
// decoder frame reception, and lossless packet-copy remuxing (trim, audio removal, turn, repair,
// and ISO BMFF moov-before-mdat relocation).

#include "av_format_internal.h"

#include "app.h"
#include "app_settings.h"
#include "av_deinterlace.h"
#include "libdesktop/platform/image.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libfiles/hdr.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>

/* ---- Audio resampler ----------------------------------------------------------------------------------------- */

struct df_audio_resampler
{
	df_audio_info stream_info;
	df_audio_info frame_info;
	df_audio_info output_info;
	SwrContext* aud_resampler;
	uint8_t* out_buffer;
	int32_t out_buffer_size;
	double gain;
};

df_audio_resampler* df_audio_resampler_create(const df_audio_info* info)
{
	if (info == NULL)
	{
		return NULL;
	}
	const dd_allocator* alloc = df_alloc();
	df_audio_resampler* self = (df_audio_resampler*)dd_alloc(alloc, sizeof *self);
	if (self == NULL)
	{
		return NULL;
	}
	memset(self, 0, sizeof *self);
	self->stream_info = df_audio_info_copy(info);
	df_audio_info_init(&self->frame_info);
	df_audio_info_init(&self->output_info);
	self->gain = 1.0;
	return self;
}

void df_audio_resampler_destroy(df_audio_resampler* self)
{
	if (self == NULL)
	{
		return;
	}
	if (self->aud_resampler != NULL)
	{
		swr_close(self->aud_resampler);
		swr_free(&self->aud_resampler);
	}
	av_free(self->out_buffer);
	df_audio_info_free(&self->stream_info);
	df_audio_info_free(&self->frame_info);
	df_audio_info_free(&self->output_info);
	dd_free(df_alloc(), self, sizeof *self);
}

void df_audio_resampler_set_gain(df_audio_resampler* self, double gain)
{
	if (self != NULL)
	{
		self->gain = gain;
	}
}

/* Points `planes` at the reusable output buffer, growing it when the requested run
   of samples does not fit. Keeping one buffer for the whole session removes an
   allocate/free pair from every decoded audio frame and gives resample(), drain()
   and flush() a single, correctly sized place to convert into. */
static bool resampler_prepare_output(df_audio_resampler* self, uint8_t** planes, int32_t samples,
                                     const df_audio_info* format)
{
	const int32_t channels = (int32_t)df_audio_info_channel_count(format);
	const enum AVSampleFormat fmt = df_av_to_sample_format(format->sample_fmt);

	if (samples <= 0 || channels <= 0 || fmt == AV_SAMPLE_FMT_NONE)
	{
		return false;
	}

	if (av_sample_fmt_is_planar(fmt) && channels > AV_NUM_DATA_POINTERS)
	{
		return false;
	}

	const int32_t needed = av_samples_get_buffer_size(NULL, channels, samples, fmt, 0);
	if (needed <= 0)
	{
		return false;
	}

	if (needed > self->out_buffer_size)
	{
		av_free(self->out_buffer);
		self->out_buffer = (uint8_t*)av_malloc((size_t)needed);
		self->out_buffer_size = self->out_buffer != NULL ? needed : 0;
	}

	return self->out_buffer != NULL &&
	       av_samples_fill_arrays(planes, NULL, self->out_buffer, channels, samples, fmt, 0) >= 0;
}

void df_audio_resampler_flush(df_audio_resampler* self)
{
	if (self == NULL || self->aud_resampler == NULL)
	{
		return;
	}

	if (swr_init(self->aud_resampler) < 0)
	{
		df_log(df_cs("df_audio_resampler_flush"), df_cs("Cannot reset audio resampler after discontinuity"));
		swr_close(self->aud_resampler);
		swr_free(&self->aud_resampler);
	}
}

void df_audio_resampler_drain(df_audio_resampler* self, df_audio_buffer* audio_buffer, int32_t gen)
{
	if (self == NULL || self->aud_resampler == NULL || audio_buffer == NULL)
	{
		return;
	}

	const df_audio_info dest_format = audio_buffer->format;
	const uint32_t out_num_channels = df_audio_info_channel_count(&dest_format);
	const uint32_t out_sample_size = df_audio_info_bytes_per_sample(&dest_format);

	if (out_num_channels == 0 || out_sample_size == 0)
	{
		return;
	}

	for (int guard = 0; guard < 8; ++guard)
	{
		const int32_t pending = swr_get_out_samples(self->aud_resampler, 0);
		if (pending <= 0)
		{
			break;
		}

		uint8_t* planes[AV_NUM_DATA_POINTERS];
		memset(planes, 0, sizeof planes);

		if (!resampler_prepare_output(self, planes, pending, &dest_format))
		{
			break;
		}

		/* NULL input flushes the resampler's internal buffer. */
		const int32_t out_samples = swr_convert(self->aud_resampler, planes, pending, NULL, 0);
		if (out_samples <= 0)
		{
			break;
		}

		const size_t bytes = (size_t)out_samples * (size_t)out_num_channels * (size_t)out_sample_size;
		df_audio_buffer_append(audio_buffer, dd_view_u8_make(planes[0], bytes), df_audio_buffer_end_time(audio_buffer),
		                       gen);
	}
}

/* Scales `total_samples` interleaved samples in place by `gain`, clamping to the
   format's range so a boost above 1.0 hard-limits instead of wrapping/overflowing. */
static void apply_audio_gain(uint8_t* data, int32_t total_samples, enum AVSampleFormat fmt, double gain)
{
	switch ((int32_t)fmt)
	{
	case AV_SAMPLE_FMT_FLT:
	{
		// cppcheck-suppress invalidPointerCast ; data is plane 0 of av_malloc'd output, so it is aligned for float
		float* p = (float*)data;
		const float g = (float)gain;
		for (int32_t i = 0; i < total_samples; ++i)
		{
			const float v = p[i] * g;
			p[i] = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
		}
		break;
	}
	case AV_SAMPLE_FMT_S16:
	{
		int16_t* p = (int16_t*)data;
		for (int32_t i = 0; i < total_samples; ++i)
		{
			const int32_t v = (int32_t)((double)p[i] * gain);
			p[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
		}
		break;
	}
	case AV_SAMPLE_FMT_S32:
	{
		int32_t* p = (int32_t*)data;
		for (int32_t i = 0; i < total_samples; ++i)
		{
			const double v = (double)p[i] * gain;
			p[i] = (int32_t)(v > 2147483647.0 ? 2147483647.0 : (v < -2147483648.0 ? -2147483648.0 : v));
		}
		break;
	}
	default: break;
	}
}

void df_audio_resampler_resample_frame(df_audio_resampler* self, const df_av_frame* frame,
                                       df_audio_buffer* audio_buffer)
{
	if (self == NULL || frame == NULL || frame->frm == NULL || audio_buffer == NULL)
	{
		return;
	}
	df_audio_resampler_resample(self, frame->frm, audio_buffer, frame->time, frame->gen);
}

void df_audio_resampler_resample(df_audio_resampler* self, const AVFrame* frame, df_audio_buffer* audio_buffer,
                                 double time, int32_t generation)
{
	if (self == NULL || frame == NULL || audio_buffer == NULL)
	{
		return;
	}

	df_audio_info source_format = df_av_frame_audio_info(frame, &self->stream_info);
	const df_audio_info dest_format = audio_buffer->format;
	const enum AVSampleFormat dest_sample_fmt = df_av_to_sample_format(dest_format.sample_fmt);

	if (self->aud_resampler == NULL || !df_audio_info_eq(&source_format, &self->frame_info) ||
	    !df_audio_info_eq(&dest_format, &self->output_info))
	{
		SwrContext* swr = self->aud_resampler;
		self->aud_resampler = NULL;

		const AVChannelLayout* dst_layout = df_channel_layout_handle(dest_format.channel_layout);
		const AVChannelLayout* src_layout = df_channel_layout_handle(source_format.channel_layout);

		if (dst_layout != NULL && src_layout != NULL &&
		    swr_alloc_set_opts2(&swr, dst_layout, dest_sample_fmt, (int32_t)dest_format.sample_rate, src_layout,
		                        df_av_to_sample_format(source_format.sample_fmt), (int32_t)source_format.sample_rate, 0,
		                        NULL) == 0 &&
		    swr != NULL && swr_init(swr) == 0)
		{
			self->aud_resampler = swr;
			df_audio_info_free(&self->frame_info);
			self->frame_info = df_audio_info_copy(&source_format);
			df_audio_info_free(&self->output_info);
			self->output_info = df_audio_info_copy(&dest_format);
		}
		else if (swr != NULL)
		{
			/* Leave the cached formats alone so a later frame retries the setup
			   rather than silently dropping every remaining sample. */
			swr_free(&swr);
		}
	}

	if (self->aud_resampler == NULL)
	{
		df_audio_info_free(&source_format);
		return;
	}

	/* Use the resolved source format/layout (which may fall back to the stream
	   info) so planarity and the expected plane count match what swr was set up
	   with, even when the frame left format/ch_layout unset. */
	const bool is_planar = av_sample_fmt_is_planar(df_av_to_sample_format(source_format.sample_fmt)) != 0;
	const int32_t planes_expected = is_planar ? (int32_t)df_audio_info_channel_count(&source_format) : 1;

	bool is_valid = frame->linesize[0] != 0 && frame->extended_data != NULL;
	for (int32_t i = 0; is_valid && i < planes_expected; ++i)
	{
		is_valid = frame->extended_data[i] != NULL;
	}

	const int32_t expected_out_samples = swr_get_out_samples(self->aud_resampler, frame->nb_samples);
	const uint32_t out_num_channels = df_audio_info_channel_count(&dest_format);
	const uint32_t out_sample_size = df_audio_info_bytes_per_sample(&dest_format);

	uint8_t* planes[AV_NUM_DATA_POINTERS];
	memset(planes, 0, sizeof planes);

	if (!resampler_prepare_output(self, planes, expected_out_samples, &dest_format))
	{
		df_audio_info_free(&source_format);
		return;
	}

	if (!is_valid)
	{
		/* The frame carries no usable sample data - emit the equivalent run of
		   silence so the timeline does not jump. */
		const size_t silence_size = (size_t)expected_out_samples * (size_t)out_num_channels * (size_t)out_sample_size;
		memset(planes[0], 0, silence_size);
		df_audio_buffer_append(audio_buffer, dd_view_u8_make(planes[0], silence_size), time, generation);
		df_audio_info_free(&source_format);
		return;
	}

	const int32_t out_samples = swr_convert(self->aud_resampler, planes, expected_out_samples,
	                                        (const uint8_t* const*)frame->extended_data, frame->nb_samples);

	if (out_samples < 0)
	{
		df_log(df_cs("df_audio_resampler_resample"), df_cs("swr_convert failed"));
		df_audio_info_free(&source_format);
		return;
	}

	if (self->gain != 1.0 && out_samples > 0)
	{
		apply_audio_gain(planes[0], out_samples * (int32_t)out_num_channels, dest_sample_fmt, self->gain);
	}

	const size_t bytes = (size_t)out_samples * (size_t)out_num_channels * (size_t)out_sample_size;
	df_audio_buffer_append(audio_buffer, dd_view_u8_make(planes[0], bytes), time, generation);
	df_audio_info_free(&source_format);
}

/* ---- Video scaler & HDR tone mapping ------------------------------------------------------------------------- */

enum
{
	DF_AV_PRESENTATION_POOL_CAP = DF_AV_READ_AHEAD_MAX_FRAMES + 2,
	DF_TONE_MAP_KEY_LEN = 21,
	DF_TONE_MAP_CACHE_CAP = 8,
	DF_TONE_MAP_SIZE = 33
};

struct df_av_scaler
{
	const dd_allocator* alloc;
	SwsContext* scaler;
	AVFrame* progressive;
	uint16_t* hdr_signal;
	size_t hdr_signal_cap;
	df_image* presentation_surfaces[DF_AV_PRESENTATION_POOL_CAP];
	size_t presentation_surface_count;
	dd_arena scratch;
	bool hw_download_failure_logged;
	bool allow_gpu_conversion;
	pf_tone_mapper* mapper;
};

df_av_scaler* df_av_scaler_create_in(const dd_allocator* alloc)
{
	if (alloc == NULL)
	{
		alloc = df_alloc();
	}
	df_av_scaler* self = (df_av_scaler*)dd_alloc(alloc, sizeof *self);
	if (self == NULL)
	{
		return NULL;
	}
	memset(self, 0, sizeof *self);
	self->alloc = alloc;
	dd_arena_init_growable(&self->scratch, alloc, 16 * 1024);
	return self;
}

df_av_scaler* df_av_scaler_create(void)
{
	return df_av_scaler_create_in(df_alloc());
}

void df_av_scaler_destroy(df_av_scaler* self)
{
	if (self == NULL)
	{
		return;
	}
	const dd_allocator* alloc = self->alloc != NULL ? self->alloc : df_alloc();
	for (size_t i = 0; i < self->presentation_surface_count; ++i)
	{
		df_image_release(self->presentation_surfaces[i]);
	}
	dd_arena_free(&self->scratch);
	pf_tone_mapper_destroy(self->mapper);
	if (self->hdr_signal != NULL)
	{
		dd_free(alloc, self->hdr_signal, self->hdr_signal_cap * sizeof(uint16_t));
	}
	av_frame_free(&self->progressive);
	sws_freeContext(self->scaler);
	dd_free(alloc, self, sizeof *self);
}

static uint64_t image_timestamp_from_seconds(double time)
{
	return time > 0.0 ? (uint64_t)llround(time * 1000000.0) : 0;
}

static float chroma_shift_x(dd_chroma_siting siting)
{
	switch (siting)
	{
	case DD_CHROMA_LEFT:
	case DD_CHROMA_TOP_LEFT:
	case DD_CHROMA_BOTTOM_LEFT: return -0.5f;
	case DD_CHROMA_CENTRE:
	case DD_CHROMA_TOP:
	case DD_CHROMA_BOTTOM: return 0.0f;
	}
	return 0.0f;
}

static float chroma_shift_y(dd_chroma_siting siting)
{
	switch (siting)
	{
	case DD_CHROMA_TOP_LEFT:
	case DD_CHROMA_TOP: return 0.5f;
	case DD_CHROMA_BOTTOM_LEFT:
	case DD_CHROMA_BOTTOM: return -0.5f;
	case DD_CHROMA_CENTRE:
	case DD_CHROMA_LEFT: return 0.0f;
	}
	return 0.0f;
}

/* swscale's source chroma position for a layout sited so, in luma pixels times 256 from the first luma
   sample. An axis the layout does not subsample keeps swscale's own, -513, which puts chroma with luma:
   any other value there would move it half a pixel. So does a centred one, swscale's default. */
static void sws_chroma_position(enum AVPixelFormat format, dd_chroma_siting siting, int32_t* out_across,
                                int32_t* out_down)
{
	int32_t across = -513;
	int32_t down = -513;
	const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);

	if (desc != NULL && (desc->flags & AV_PIX_FMT_FLAG_RGB) == 0)
	{
		if (desc->log2_chroma_w > 0 && chroma_shift_x(siting) != 0.0f)
		{
			across = 0;
		}
		if (desc->log2_chroma_h > 0)
		{
			if (chroma_shift_y(siting) > 0.0f)
			{
				down = 0;
			}
			else if (chroma_shift_y(siting) < 0.0f)
			{
				down = ((1 << desc->log2_chroma_h) - 1) * 256;
			}
		}
	}

	*out_across = across;
	*out_down = down;
}

/* sws_getCachedContext with the source's chroma where it is sited. A context's chroma position is fixed
   when it is made, and sws_getCachedContext neither sets nor compares it, so this makes the context
   itself, and keeps the one it has only while every input matches. */
static SwsContext* cached_scaler(SwsContext* previous, int32_t src_w, int32_t src_h, enum AVPixelFormat src_format,
                                 int32_t dst_w, int32_t dst_h, enum AVPixelFormat dst_format, uint32_t flags,
                                 dd_chroma_siting siting)
{
	int32_t across = -513;
	int32_t down = -513;
	sws_chroma_position(src_format, siting, &across, &down);

	if (previous != NULL && previous->src_w == src_w && previous->src_h == src_h &&
	    previous->src_format == (int)src_format && previous->dst_w == dst_w && previous->dst_h == dst_h &&
	    previous->dst_format == (int)dst_format && previous->flags == flags && previous->src_h_chr_pos == across &&
	    previous->src_v_chr_pos == down)
	{
		return previous;
	}

	SwsContext* stale = previous;
	sws_free_context(&stale);

	SwsContext* sws = sws_alloc_context();
	if (sws == NULL)
	{
		return NULL;
	}

	sws->src_w = src_w;
	sws->src_h = src_h;
	sws->src_format = src_format;
	sws->dst_w = dst_w;
	sws->dst_h = dst_h;
	sws->dst_format = dst_format;
	sws->flags = flags;
	sws->src_h_chr_pos = across;
	sws->src_v_chr_pos = down;

	if (sws_init_context(sws, NULL, NULL) < 0)
	{
		sws_free_context(&sws);
	}
	return sws;
}

/* swscale defaults to BT.601 limited range for any YUV source, which is wrong for most HD and for
   anything full range, so the signalled matrix has to be pushed into the context explicitly. */
static void apply_colorspace_details(SwsContext* scaler, dd_yuv_matrix matrix, bool limited_range)
{
	int colorspace = SWS_CS_ITU601;
	switch (matrix)
	{
	case DD_YUV_BT709: colorspace = SWS_CS_ITU709; break;
	case DD_YUV_BT2020: colorspace = SWS_CS_BT2020; break;
	case DD_YUV_DEFAULT:
	case DD_YUV_BT601: colorspace = SWS_CS_ITU601; break;
	}

	const int* coefficients = sws_getCoefficients(colorspace);
	const int src_range = limited_range ? 0 : 1;

	/* Refused when the source is RGB and there is no matrix to set, which is not an error here. */
	sws_setColorspaceDetails(scaler, coefficients, src_range, coefficients, 1, 0, 1 << 16, 1 << 16);
}

/* PQ and HLG carry light an SDR display cannot show. Drawn as they are, the signal is read as if it
   were SDR: reference white comes out a dull grey and the colours wash out. */
static bool is_hdr(const AVFrame* frame)
{
	return frame->color_trc == AVCOL_TRC_SMPTE2084 || frame->color_trc == AVCOL_TRC_ARIB_STD_B67;
}

/* What an SDR picture shows as white, in the light PQ and HLG describe: 203 nits, where BT.2408 puts
   HDR reference white. */
static const double DF_SDR_WHITE_NITS = 203.0;

/* The brightest light a PQ picture is meant to hold: the content's own measured peak where the file
   records it, else its mastering display's, else the 1000 nits most PQ is graded to. */
static double pq_source_peak_nits(const AVFrame* frame)
{
	const AVFrameSideData* sd = av_frame_get_side_data(frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
	if (sd != NULL && sd->size >= sizeof(AVContentLightMetadata))
	{
		AVContentLightMetadata cll;
		memcpy(&cll, sd->data, sizeof cll);
		if (cll.MaxCLL > 0)
		{
			return df_clamp_f64((double)cll.MaxCLL, DF_SDR_WHITE_NITS, 10000.0);
		}
	}

	sd = av_frame_get_side_data(frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
	if (sd != NULL && sd->size >= sizeof(AVMasteringDisplayMetadata))
	{
		AVMasteringDisplayMetadata mdm;
		memcpy(&mdm, sd->data, sizeof mdm);
		if (mdm.has_luminance && mdm.max_luminance.num > 0 && mdm.max_luminance.den > 0)
		{
			return df_clamp_f64(av_q2d(mdm.max_luminance), DF_SDR_WHITE_NITS, 10000.0);
		}
	}

	return 1000.0;
}

typedef struct tone_map_key_data
{
	int32_t v[DF_TONE_MAP_KEY_LEN];
} tone_map_key_data;

/* Everything the mapping reads from a frame. HLG is rendered from its transfer and primaries alone;
   PQ adds the peak its highlights roll off from and what swscale reads of its mastering display.
   HDR10+ per-scene metadata is set aside: a cached cube can only hold the static mapping, and the CPU
   paths must show what the GPU shows. */
static tone_map_key_data make_tone_map_key(const AVFrame* frame)
{
	tone_map_key_data key;
	memset(&key, 0, sizeof key);
	key.v[0] = (int32_t)frame->color_trc;
	key.v[1] = (int32_t)frame->color_primaries;

	if (frame->color_trc != AVCOL_TRC_SMPTE2084)
	{
		return key;
	}

	key.v[2] = (int32_t)lround(pq_source_peak_nits(frame));

	const AVFrameSideData* sd = av_frame_get_side_data(frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
	if (sd != NULL && sd->size >= sizeof(AVMasteringDisplayMetadata))
	{
		AVMasteringDisplayMetadata mdm;
		memcpy(&mdm, sd->data, sizeof mdm);

		if (mdm.has_luminance)
		{
			key.v[3] = 1;
			key.v[4] = mdm.min_luminance.num;
			key.v[5] = mdm.min_luminance.den;
			key.v[6] = mdm.max_luminance.num;
			key.v[7] = mdm.max_luminance.den;
		}

		if (mdm.has_primaries)
		{
			key.v[8] = 1;
			for (int32_t i = 0; i < 3; ++i)
			{
				key.v[9 + i * 4] = mdm.display_primaries[i][0].num;
				key.v[10 + i * 4] = mdm.display_primaries[i][0].den;
				key.v[11 + i * 4] = mdm.display_primaries[i][1].num;
				key.v[12 + i * 4] = mdm.display_primaries[i][1].den;
			}
		}
	}

	return key;
}

static const df_tone_map_lut* make_tone_map_lut(const AVFrame* frame)
{
	/* 33 samples an axis is the size colour grading uses: fine enough that trilinear blending between
	   samples stays well inside one 8-bit step of the mapping it approximates. */
	const int32_t n = DF_TONE_MAP_SIZE;

	AVFrame* src = av_frame_alloc();
	AVFrame* dst = av_frame_alloc();
	SwsContext* ctx = sws_alloc_context();
	const df_tone_map_lut* result = NULL;

	if (src == NULL || dst == NULL || ctx == NULL)
	{
		av_frame_free(&src);
		av_frame_free(&dst);
		sws_free_context(&ctx);
		return NULL;
	}

	/* Every R'G'B' signal the YUV matrix can produce, laid out as one picture tagged with the video's
	   own transfer and primaries. */
	src->format = AV_PIX_FMT_RGB48LE;
	src->width = n * n;
	src->height = n;
	src->color_trc = frame->color_trc;
	src->color_primaries = frame->color_primaries;
	src->colorspace = AVCOL_SPC_RGB;
	src->color_range = AVCOL_RANGE_JPEG;

	const bool hlg = frame->color_trc == AVCOL_TRC_ARIB_STD_B67;

	if (hlg)
	{
		/* HLG describes the scene, and a display renders it for its own peak - which swscale reads from
		   the mastering display, else the 1000-nit HLG reference display. Rendered for 1000 nits and
		   then compressed into SDR white, as PQ is, a phone's HLG lands mostly in the compressed top of
		   the range and is blown out. Named here as SDR white, the display is the one the picture is
		   going to: BT.2100's HLG EOTF at FFmpeg's system gamma below 1000 nits, 1.0, puts the signal's
		   peak on white with highlights already rolled off by HLG's own log segment, and reference
		   white at a quarter of white's light, close to how the platform's own player shows it. */
		AVMasteringDisplayMetadata* display = av_mastering_display_metadata_create_side_data(src);
		if (display == NULL)
		{
			av_frame_free(&src);
			av_frame_free(&dst);
			sws_free_context(&ctx);
			return NULL;
		}
		display->has_luminance = 1;
		display->min_luminance = av_make_q(0, 1);
		display->max_luminance = av_make_q((int)DF_SDR_WHITE_NITS, 1);
	}
	else
	{
		const AVFrameSideData* sd = av_frame_get_side_data(frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
		if (sd != NULL)
		{
			AVFrameSideData* copy = av_frame_new_side_data(src, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA, sd->size);
			if (copy != NULL)
			{
				memcpy(copy->data, sd->data, sd->size);
			}
		}
	}

	if (av_frame_get_buffer(src, 0) < 0)
	{
		av_frame_free(&src);
		av_frame_free(&dst);
		sws_free_context(&ctx);
		return NULL;
	}

	for (int32_t b = 0; b < n; ++b)
	{
		uint16_t* row = (uint16_t*)(src->data[0] + (ptrdiff_t)src->linesize[0] * b);
		for (int32_t g = 0; g < n; ++g)
		{
			for (int32_t r = 0; r < n; ++r)
			{
				uint16_t* px = row + (size_t)(g * n + r) * 3;
				px[0] = (uint16_t)(r * 65535 / (n - 1));
				px[1] = (uint16_t)(g * 65535 / (n - 1));
				px[2] = (uint16_t)(b * 65535 / (n - 1));
			}
		}
	}

	/* swscale takes the signal to light: it decodes PQ, or renders HLG for the display named above, and
	   maps the wide gamut into BT.709 -- colorimetrically, so every light level stays where it was. Its
	   own perceptual tone mapping is not used: it rescales the whole PQ range, which pulls reference
	   white down to a grey darker than the untouched signal shows. */
	dst->format = AV_PIX_FMT_RGB48LE;
	dst->width = src->width;
	dst->height = src->height;
	dst->color_trc = AVCOL_TRC_SMPTE2084;
	dst->color_primaries = AVCOL_PRI_BT709;
	dst->colorspace = AVCOL_SPC_RGB;
	dst->color_range = AVCOL_RANGE_JPEG;

	ctx->intent = SWS_INTENT_RELATIVE_COLORIMETRIC;

	if (sws_scale_frame(ctx, dst, src) < 0)
	{
		df_log(df_cs("make_tone_map_lut"), df_cs("swscale could not map this HDR signal"));
		av_frame_free(&src);
		av_frame_free(&dst);
		sws_free_context(&ctx);
		return NULL;
	}

	const double source_peak = hlg ? 0.0 : lf_pq_from_nits(pq_source_peak_nits(frame));
	const double target_peak = lf_pq_from_nits(DF_SDR_WHITE_NITS);

	const size_t sample_count = (size_t)n * (size_t)n * (size_t)n * 4;
	const size_t total_size = sizeof(df_tone_map_lut) + sample_count * sizeof(uint16_t);
	const dd_allocator* proc_alloc = df_alloc_process();
	df_tone_map_lut* lut = (df_tone_map_lut*)df_shared_alloc_in(proc_alloc, total_size, DF_SHARED_TONE_MAP_LUT, NULL);
	if (lut == NULL)
	{
		av_frame_free(&src);
		av_frame_free(&dst);
		sws_free_context(&ctx);
		return NULL;
	}
	lut->size = n;
	lut->rgba.p = (uint8_t*)(lut + 1);
	lut->rgba.count = sample_count;
	lut->rgba.capacity = sample_count;
	lut->rgba.stride = sizeof(uint16_t);

	uint16_t* rgba = (uint16_t*)lut->rgba.p;

	for (int32_t b = 0; b < n; ++b)
	{
		const uint16_t* row = (const uint16_t*)(dst->data[0] + (ptrdiff_t)dst->linesize[0] * b);
		for (int32_t i = 0; i < n * n; ++i)
		{
			const uint16_t* px = row + (size_t)i * 3;
			const double light[3] = {
				lf_pq_to_nits((double)px[0] / 65535.0),
				lf_pq_to_nits((double)px[1] / 65535.0),
				lf_pq_to_nits((double)px[2] / 65535.0),
			};

			/* PQ is rolled off on luminance, by BT.2390's EETF, with every channel scaled alike so a
			   highlight keeps its hue as it compresses. Luminance is a smooth function of the signal, so the
			   cube's blending between samples follows it; the brightest channel bends along the grey axis,
			   and blended there it would darken every neutral tone. HLG already peaks at white. */
			const double luminance = 0.2126 * light[0] + 0.7152 * light[1] + 0.0722 * light[2];
			const double mapped = hlg ? luminance
			                          : lf_pq_to_nits(
											lf_bt2390_eetf(lf_pq_from_nits(luminance), source_peak, target_peak));
			const double gain = luminance > 0.0 ? mapped / luminance : 1.0;
			const double white = mapped / DF_SDR_WHITE_NITS < 1.0 ? mapped / DF_SDR_WHITE_NITS : 1.0;

			double relative[3];
			for (int32_t c = 0; c < 3; ++c)
			{
				relative[c] = light[c] * gain / DF_SDR_WHITE_NITS;
			}

			/* A saturated highlight can carry one channel past white while its luminance fits. It is
			   desaturated towards that luminance until it fits, where clipping the channel would shift
			   its hue. */
			double brightest = relative[0];
			if (relative[1] > brightest)
			{
				brightest = relative[1];
			}
			if (relative[2] > brightest)
			{
				brightest = relative[2];
			}

			if (brightest > 1.0 && brightest > white)
			{
				const double fit = (1.0 - white) / (brightest - white);
				for (int32_t c = 0; c < 3; ++c)
				{
					relative[c] = white + (relative[c] - white) * fit;
				}
			}

			uint16_t* out = rgba + ((size_t)b * (size_t)n * (size_t)n + (size_t)i) * 4;

			/* Encoded for BT.1886, the display an SDR video signal is made for, with 203 nits as white. */
			for (int32_t c = 0; c < 3; ++c)
			{
				out[c] = (uint16_t)llround(pow(df_clamp_f64(relative[c], 0.0, 1.0), 1.0 / 2.4) * 65535.0);
			}
			out[3] = 0xffffu;
		}
	}

	result = lut;
	av_frame_free(&src);
	av_frame_free(&dst);
	sws_free_context(&ctx);
	return result;
}

typedef struct tone_map_cache_entry
{
	tone_map_key_data key;
	const df_tone_map_lut* lut;
} tone_map_cache_entry;

static sys_mutex g_tone_map_cache_mutex;
static tone_map_cache_entry g_tone_map_cache[DF_TONE_MAP_CACHE_CAP];
static size_t g_tone_map_cache_count = 0;

/* The mapping a clip's frames share, generated once per clip rather than per frame: swscale's colour
   management is far too costly to run that often, and a paint must never wait on it. */
static const df_tone_map_lut* tone_map_lut_for(const AVFrame* frame)
{
	const tone_map_key_data key = make_tone_map_key(frame);

	sys_mutex_lock_exclusive(&g_tone_map_cache_mutex);
	for (size_t i = 0; i < g_tone_map_cache_count; ++i)
	{
		if (memcmp(&g_tone_map_cache[i].key, &key, sizeof key) == 0)
		{
			const df_tone_map_lut* found = df_tone_map_lut_retain(g_tone_map_cache[i].lut);
			sys_mutex_unlock_exclusive(&g_tone_map_cache_mutex);
			return found;
		}
	}
	sys_mutex_unlock_exclusive(&g_tone_map_cache_mutex);

	/* Made outside the lock, so two clips opening together do not wait on each other's mapping. */
	const df_tone_map_lut* lut = make_tone_map_lut(frame);
	if (lut == NULL)
	{
		return NULL;
	}

	sys_mutex_lock_exclusive(&g_tone_map_cache_mutex);
	for (size_t i = 0; i < g_tone_map_cache_count; ++i)
	{
		if (memcmp(&g_tone_map_cache[i].key, &key, sizeof key) == 0)
		{
			const df_tone_map_lut* existing = df_tone_map_lut_retain(g_tone_map_cache[i].lut);
			sys_mutex_unlock_exclusive(&g_tone_map_cache_mutex);
			df_tone_map_lut_release(lut);
			return existing;
		}
	}

	if (g_tone_map_cache_count >= DF_TONE_MAP_CACHE_CAP)
	{
		df_tone_map_lut_release(g_tone_map_cache[0].lut);
		memmove(&g_tone_map_cache[0], &g_tone_map_cache[1], (DF_TONE_MAP_CACHE_CAP - 1) * sizeof(g_tone_map_cache[0]));
		g_tone_map_cache_count = DF_TONE_MAP_CACHE_CAP - 1;
	}

	g_tone_map_cache[g_tone_map_cache_count].key = key;
	g_tone_map_cache[g_tone_map_cache_count].lut = df_tone_map_lut_retain(lut);
	g_tone_map_cache_count += 1;
	sys_mutex_unlock_exclusive(&g_tone_map_cache_mutex);
	return lut;
}

/* R'G'B' signal rows, three 16-bit samples a pixel, through the cube into packed BGRX. */
static void tone_map_rows(const uint16_t* signal, ld_size extent, const df_tone_map_lut* lut, df_image* surface_out)
{
	const draw_tone_map map = df_tone_map_lut_view(lut);
	const size_t row_samples = (size_t)extent.width * 3;

	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint32_t* dst_row = (uint32_t*)(surface_out->pixels.pixels + (ptrdiff_t)y * surface_out->pixels.stride);
		/* All sizes are validated by the caller; surface_out is BGRX8 of extent.width x extent.height. */
		(void)draw_tone_map_apply(&map, dd_view_u16_make(signal + row_samples * (size_t)y, row_samples),
		                          dd_slice_u32_make(dst_row, (size_t)extent.width));
	}
}

static uint16_t* scaler_hdr_signal_rows(df_av_scaler* self, ld_size extent)
{
	const size_t samples = (size_t)extent.width * 3 * (size_t)extent.height;
	if (self->hdr_signal_cap < samples)
	{
		const dd_allocator* alloc = self->alloc != NULL ? self->alloc : df_alloc();
		uint16_t* next = (uint16_t*)dd_alloc(alloc, samples * sizeof(uint16_t));
		if (next == NULL)
		{
			return NULL;
		}
		if (self->hdr_signal != NULL)
		{
			dd_free(alloc, self->hdr_signal, self->hdr_signal_cap * sizeof(uint16_t));
		}
		self->hdr_signal = next;
		self->hdr_signal_cap = samples;
	}
	return self->hdr_signal;
}

static df_image* scaler_reusable_surface(df_av_scaler* self, dd_pixel_format format, int32_t width, int32_t height,
                                         dd_orientation orientation, bool limited_range, double time)
{
	const uint64_t ts = image_timestamp_from_seconds(time);
	size_t free_slot = SIZE_MAX;

	for (size_t i = 0; i < self->presentation_surface_count; ++i)
	{
		df_image* s = self->presentation_surfaces[i];
		/* Held here alone: nothing else can reach it again. */
		if (s != NULL && sys_atomic_load_u32(&s->shared.refs) == 1u)
		{
			if (s->pixels.format == format && s->pixels.width == width && s->pixels.height == height)
			{
				(void)df_image_retain(s);
				s->orientation = orientation;
				s->limited_range = limited_range;
				s->timestamp = ts;
				return s;
			}
			if (free_slot == SIZE_MAX)
			{
				free_slot = i;
			}
		}
	}

	df_image* result = df_image_create(format, width, height);
	if (result == NULL)
	{
		return NULL;
	}
	result->orientation = orientation;
	result->limited_range = limited_range;
	result->timestamp = ts;

	if (free_slot != SIZE_MAX)
	{
		df_image_release(self->presentation_surfaces[free_slot]);
		(void)df_image_retain(result);
		self->presentation_surfaces[free_slot] = result;
	}
	else if (self->presentation_surface_count < DF_AV_PRESENTATION_POOL_CAP)
	{
		(void)df_image_retain(result);
		self->presentation_surfaces[self->presentation_surface_count++] = result;
	}

	return result;
}

static bool convert_hdr(df_av_scaler* self, const AVFrame* frame, const df_tone_map_lut* lut, df_image* surface_out,
                        ld_size dimensions_out, bool high_quality)
{
	/* The YUV matrix alone, into 16-bit R'G'B' for the cube: the same two steps the renderer takes, so a
	   picture made here matches one the GPU draws. */
	self->scaler = cached_scaler(self->scaler, frame->width, frame->height, (enum AVPixelFormat)frame->format,
	                             dimensions_out.width, dimensions_out.height, AV_PIX_FMT_RGB48LE,
	                             high_quality ? SWS_BICUBIC : SWS_BILINEAR,
	                             df_av_chroma_siting(frame->chroma_location));
	if (self->scaler == NULL)
	{
		return false;
	}

	dd_yuv_matrix matrix = DD_YUV_DEFAULT;
	bool limited_range = true;
	df_av_frame_color_space(frame, &matrix, &limited_range);
	apply_colorspace_details(self->scaler, matrix, limited_range);

	const size_t row_samples = (size_t)dimensions_out.width * 3;
	uint16_t* signal = scaler_hdr_signal_rows(self, dimensions_out);
	if (signal == NULL)
	{
		return false;
	}

	uint8_t* dst_data[4] = {(uint8_t*)signal, NULL, NULL, NULL};
	const int dst_stride[4] = {(int)(row_samples * sizeof(uint16_t)), 0, 0, 0};

	if (sws_scale(self->scaler, (const uint8_t* const*)frame->data, frame->linesize, 0, frame->height, dst_data,
	              dst_stride) != dimensions_out.height)
	{
		return false;
	}

	tone_map_rows(signal, dimensions_out, lut, surface_out);
	return true;
}

AVFrame* df_av_scaler_download(df_av_scaler* self, const AVFrame* frame)
{
	if (frame == NULL)
	{
		return NULL;
	}

	AVFrame* result = av_frame_alloc();

	/* av_hwframe_transfer_data moves pixels, not properties, and the matrix, range and transfer the
	   conversion needs are properties. */
	if (result != NULL && av_hwframe_transfer_data(result, frame, 0) == 0 && av_frame_copy_props(result, frame) == 0)
	{
		return result;
	}

	/* Left as a hardware frame, sws would refuse the pixel format and answer null - a black picture
	   with nothing in the log to attribute it to. */
	if (self != NULL && !self->hw_download_failure_logged)
	{
		self->hw_download_failure_logged = true;
		df_log(df_cs("df_av_scaler_download"), df_cs("could not download the hardware frame"));
	}

	av_frame_free(&result);
	return NULL;
}

bool df_av_scaler_convert_yuv_surface(df_av_scaler* self, const df_image* surface_in, const df_tone_map_lut* lut,
                                      dd_yuv_matrix matrix, dd_chroma_siting siting, df_image** surface_out)
{
	if (self == NULL || surface_in == NULL || surface_out == NULL)
	{
		return false;
	}
	*surface_out = NULL;

	const ld_size source_extent = {surface_in->pixels.width, surface_in->pixels.height};
	const dd_pixel_format fmt = surface_in->pixels.format;
	enum AVPixelFormat source_fmt = AV_PIX_FMT_NONE;
	switch (fmt)
	{
	case DD_PIXEL_NV12: source_fmt = AV_PIX_FMT_NV12; break;
	case DD_PIXEL_P010: source_fmt = AV_PIX_FMT_P010LE; break;
	case DD_PIXEL_BGRX8:
	case DD_PIXEL_BGRA8:
	case DD_PIXEL_RGBX16:
	case DD_PIXEL_RGBA16:
	case DD_PIXEL_GRAY8: return false;
	}

	/* HDR planes are taken to 16-bit R'G'B' and mapped through their cube with the shader's own
	   arithmetic, so a backend without the shader still shows what the GPU shows. */
	const enum AVPixelFormat render_fmt = lut != NULL ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_BGRA;

	self->scaler = cached_scaler(self->scaler, source_extent.width, source_extent.height, source_fmt,
	                             source_extent.width, source_extent.height, render_fmt, SWS_POINT, siting);
	if (self->scaler == NULL)
	{
		return false;
	}

	apply_colorspace_details(self->scaler, matrix, surface_in->limited_range);

	df_image* out = df_image_create(DD_PIXEL_BGRX8, source_extent.width, source_extent.height);
	if (out == NULL)
	{
		return false;
	}
	out->orientation = surface_in->orientation;
	out->limited_range = surface_in->limited_range;
	out->timestamp = surface_in->timestamp;

	const int stride = (int)surface_in->pixels.stride;
	const uint8_t* y_plane = surface_in->pixels.pixels;
	const uint8_t* uv_plane = surface_in->pixels.chroma != NULL ? surface_in->pixels.chroma
	                                                            : y_plane + (ptrdiff_t)stride * source_extent.height;
	const int uv_stride = surface_in->pixels.chroma != NULL ? (int)surface_in->pixels.chroma_stride : stride;
	const uint8_t* src_data[4] = {y_plane, uv_plane, NULL, NULL};
	const int src_stride[4] = {stride, uv_stride, 0, 0};

	if (lut == NULL)
	{
		uint8_t* dst_data[4] = {out->pixels.pixels, NULL, NULL, NULL};
		const int dst_stride[4] = {(int)out->pixels.stride, 0, 0, 0};

		if (sws_scale(self->scaler, src_data, src_stride, 0, source_extent.height, dst_data, dst_stride) !=
		    source_extent.height)
		{
			df_image_release(out);
			return false;
		}
		*surface_out = out;
		return true;
	}

	const size_t row_samples = (size_t)source_extent.width * 3;
	uint16_t* signal = scaler_hdr_signal_rows(self, source_extent);
	if (signal == NULL)
	{
		df_image_release(out);
		return false;
	}

	uint8_t* dst_data[4] = {(uint8_t*)signal, NULL, NULL, NULL};
	const int dst_stride[4] = {(int)(row_samples * sizeof(uint16_t)), 0, 0, 0};

	if (sws_scale(self->scaler, src_data, src_stride, 0, source_extent.height, dst_data, dst_stride) !=
	    source_extent.height)
	{
		df_image_release(out);
		return false;
	}

	tone_map_rows(signal, source_extent, lut, out);
	*surface_out = out;
	return true;
}

bool df_av_scaler_scale_surface(df_av_scaler* self, const df_image* surface_in, df_image** surface_out,
                                ld_size dimensions_out, bool high_quality)
{
	if (self == NULL || surface_in == NULL || surface_out == NULL || dimensions_out.width <= 0 ||
	    dimensions_out.height <= 0)
	{
		return false;
	}
	*surface_out = NULL;

	const ld_size source_extent = {surface_in->pixels.width, surface_in->pixels.height};
	const dd_pixel_format fmt = surface_in->pixels.format;
	enum AVPixelFormat source_fmt = AV_PIX_FMT_NONE;

	switch (fmt)
	{
	case DD_PIXEL_NV12: source_fmt = AV_PIX_FMT_NV12; break;
	case DD_PIXEL_P010: source_fmt = AV_PIX_FMT_P010LE; break;
	case DD_PIXEL_BGRX8:
	case DD_PIXEL_BGRA8: source_fmt = AV_PIX_FMT_BGRA; break;
	case DD_PIXEL_RGBX16:
	case DD_PIXEL_RGBA16:
	case DD_PIXEL_GRAY8: return false;
	}

	/* swscale has no RGB->RGB scaler: it converts to planar YUV and back, and a BGRA source carries
	   no chroma subsampling, so libswscale forces SWS_FULL_CHR_H_INT and the scalar
	   yuv2bgra32_full_X_c output converter. Packed surfaces are answered directly instead - by the
	   area filter when this is a reduction, and bilinear when an axis grows. */
	if (source_fmt == AV_PIX_FMT_BGRA)
	{
		df_image* out = df_image_create(fmt, dimensions_out.width, dimensions_out.height);
		if (out == NULL)
		{
			return false;
		}
		out->orientation = surface_in->orientation;
		out->limited_range = surface_in->limited_range;
		out->timestamp = surface_in->timestamp;

		const dd_arena_mark mark = dd_arena_save(&self->scratch);
		dd_status st = DD_INVALID_ARGUMENT;
		if (dimensions_out.width <= source_extent.width && dimensions_out.height <= source_extent.height)
		{
			st = draw_surface_area_downscale(df_image_view(surface_in), &self->scratch, out->pixels);
		}
		else
		{
			st = draw_surface_bilinear_resize(df_image_view(surface_in), &self->scratch, out->pixels);
		}
		dd_arena_restore(&self->scratch, mark);

		if (st == DD_OK)
		{
			*surface_out = out;
			return true;
		}
		df_image_release(out);
		return false;
	}

	/* A reduction averages the source pixels each output pixel covers, as area_downscale does for a packed
	   picture: fast bilinear takes two of them whatever the reduction, and shimmers below half size. */
	const bool reduces = dimensions_out.width < source_extent.width || dimensions_out.height < source_extent.height;
	const uint32_t flags = high_quality ? SWS_BICUBIC : (reduces ? SWS_AREA : SWS_FAST_BILINEAR);

	self->scaler = cached_scaler(self->scaler, source_extent.width, source_extent.height, source_fmt,
	                             dimensions_out.width, dimensions_out.height, AV_PIX_FMT_BGRA, flags, DD_CHROMA_CENTRE);
	if (self->scaler == NULL)
	{
		return false;
	}

	apply_colorspace_details(self->scaler, DD_YUV_DEFAULT, surface_in->limited_range);

	/* YUV carries no alpha, so a converted frame is opaque BGRX8 - flagging it BGRA8 would force the
	   software canvas down its per-pixel Porter-Duff path for every draw. */
	df_image* out = df_image_create(DD_PIXEL_BGRX8, dimensions_out.width, dimensions_out.height);
	if (out == NULL)
	{
		return false;
	}
	out->orientation = surface_in->orientation;
	out->limited_range = surface_in->limited_range;
	out->timestamp = surface_in->timestamp;

	const int stride = (int)surface_in->pixels.stride;
	const uint8_t* pixels = surface_in->pixels.pixels;
	const uint8_t* uv = surface_in->pixels.chroma != NULL ? surface_in->pixels.chroma
	                                                      : pixels + (ptrdiff_t)stride * source_extent.height;
	const int uv_stride = surface_in->pixels.chroma != NULL ? (int)surface_in->pixels.chroma_stride : stride;
	const uint8_t* src_data[4] = {pixels, uv, NULL, NULL};
	const int src_stride[4] = {stride, uv_stride, 0, 0};

	uint8_t* dst_data[4] = {out->pixels.pixels, NULL, NULL, NULL};
	const int dst_stride[4] = {(int)out->pixels.stride, 0, 0, 0};

	const int scaled = sws_scale(self->scaler, src_data, src_stride, 0, source_extent.height, dst_data, dst_stride);
	if (scaled == dimensions_out.height)
	{
		*surface_out = out;
		return true;
	}

	df_image_release(out);
	return false;
}

static bool gpu_convert_hdr(df_av_scaler* self, const AVFrame* frame, dd_yuv_matrix matrix, bool limited_range,
                            const df_tone_map_lut* lut, dd_image_slice dst)
{
	const bool separate = frame->format == AV_PIX_FMT_YUV420P || frame->format == AV_PIX_FMT_YUV420P10LE ||
	                      frame->format == AV_PIX_FMT_YUVJ420P;
	if (!self->allow_gpu_conversion ||
	    (!separate && frame->format != AV_PIX_FMT_NV12 && frame->format != AV_PIX_FMT_P010LE) ||
	    frame->linesize[0] <= 0 || frame->linesize[1] <= 0 || (separate && frame->linesize[2] <= 0))
	{
		return false;
	}
	const pf_video_planes src = {.y = frame->data[0],
	                             .u = frame->data[1],
	                             .v = separate ? frame->data[2] : NULL,
	                             .y_stride = frame->linesize[0],
	                             .u_stride = frame->linesize[1],
	                             .v_stride = frame->linesize[2],
	                             .matrix = matrix,
	                             .siting = df_av_chroma_siting(frame->chroma_location),
	                             .limited_range = limited_range,
	                             .ten_bit = frame->format == AV_PIX_FMT_YUV420P10LE ||
	                                        frame->format == AV_PIX_FMT_P010LE};
	const draw_tone_map map = df_tone_map_lut_view(lut);
	if ((self->mapper != NULL || pf_tone_mapper_create(self->alloc, &self->mapper) == DD_OK) &&
	    pf_tone_mapper_apply(self->mapper, &src, &map, dst) == DD_OK)
	{
		return true;
	}
	pf_tone_mapper_destroy(self->mapper);
	self->mapper = NULL;
	self->allow_gpu_conversion = false;
	df_log(df_cs("gpu_convert_hdr"), df_cs("GPU tone mapping unavailable - converting in software"));
	return false;
}

static bool convert_frame_into(df_av_scaler* self, const AVFrame* frame, dd_yuv_matrix matrix, bool limited_range,
                               df_image* surface_out)
{
	/* Without its cube an HDR picture is converted as SDR, as it always was, rather than not at all. */
	if (is_hdr(frame))
	{
		const df_tone_map_lut* lut = tone_map_lut_for(frame);
		if (lut != NULL)
		{
			const ld_size dims = {frame->width, frame->height};
			const bool ok = gpu_convert_hdr(self, frame, matrix, limited_range, lut, surface_out->pixels) ||
			                convert_hdr(self, frame, lut, surface_out, dims, false);
			df_tone_map_lut_release(lut);
			return ok;
		}
	}

	const ld_size src_extent = {frame->width, frame->height};
	const enum AVPixelFormat source_fmt = (enum AVPixelFormat)frame->format;

	self->scaler = cached_scaler(self->scaler, src_extent.width, src_extent.height, source_fmt, src_extent.width,
	                             src_extent.height, AV_PIX_FMT_BGRA, SWS_BILINEAR,
	                             df_av_chroma_siting(frame->chroma_location));
	if (self->scaler == NULL)
	{
		return false;
	}

	apply_colorspace_details(self->scaler, matrix, limited_range);

	uint8_t* data[4] = {surface_out->pixels.pixels, NULL, NULL, NULL};
	const int linesize[4] = {(int)surface_out->pixels.stride, 0, 0, 0};

	const int ret = sws_scale(self->scaler, (const uint8_t* const*)frame->data, frame->linesize, 0, src_extent.height,
	                          data, linesize);

	/* alloc does not zero, so a short conversion would publish uninitialised heap below the rows it
	   did convert. The sibling call sites require the full height for the same reason. */
	if (ret != src_extent.height)
	{
		char msg[128];
		snprintf(msg, sizeof msg, "sws_scale converted %d of %d rows", ret, src_extent.height);
		df_log(df_cs("convert_frame_into"), df_cs(msg));
		return false;
	}

	return true;
}

bool df_av_scaler_scale_av_frame(df_av_scaler* self, const df_av_frame* frame_in, df_image** surface_out)
{
	if (self == NULL || frame_in == NULL || surface_out == NULL)
	{
		return false;
	}
	*surface_out = NULL;

	/* A picture the decode thread already prepared needs copying, or converting out of its planes. */
	if (frame_in->surface != NULL)
	{
		if (!draw_pixel_is_packed(frame_in->surface->pixels.format))
		{
			return df_av_scaler_convert_yuv_surface(self, frame_in->surface, frame_in->tone_map, frame_in->matrix,
			                                        frame_in->siting, surface_out);
		}
		df_image* copy = df_image_copy(df_image_view(frame_in->surface));
		if (copy == NULL)
		{
			return false;
		}
		copy->timestamp = frame_in->surface->timestamp;
		*surface_out = copy;
		return true;
	}

	const AVFrame* frame = frame_in->frm;
	if (frame == NULL)
	{
		return false;
	}

	AVFrame* downloaded = NULL;
	if (frame->hw_frames_ctx != NULL)
	{
		downloaded = df_av_scaler_download(self, frame);
		if (downloaded == NULL)
		{
			return false;
		}
		frame = downloaded;
	}

	dd_yuv_matrix matrix = DD_YUV_DEFAULT;
	bool limited_range = true;
	df_av_frame_color_space(frame, &matrix, &limited_range);

	df_image* out = df_image_create(DD_PIXEL_BGRX8, frame->width, frame->height);
	if (out == NULL)
	{
		av_frame_free(&downloaded);
		return false;
	}
	out->orientation = frame_in->orientation;
	out->limited_range = limited_range;
	out->timestamp = image_timestamp_from_seconds(frame_in->time);

	const bool ok = convert_frame_into(self, frame, matrix, limited_range, out);
	av_frame_free(&downloaded);
	if (!ok)
	{
		df_image_release(out);
		return false;
	}
	*surface_out = out;
	return true;
}

/* NV12 and P010 are one allocation: the full-height luma plane, then the half-height interleaved
   chroma plane at stride * height. These copy a decoder's 4:2:0 planes into that layout, in the surface
   they are given. */
static df_image* copy_to_nv12(df_av_scaler* self, const AVFrame* frame, bool limited_range, double time,
                              dd_orientation orientation)
{
	df_image* result = scaler_reusable_surface(self, DD_PIXEL_NV12, frame->width, frame->height, orientation,
	                                           limited_range, time);
	if (result == NULL)
	{
		return NULL;
	}

	const size_t width = (size_t)frame->width;
	const ptrdiff_t stride = result->pixels.stride;
	uint8_t* luma = result->pixels.pixels;
	uint8_t* chroma = result->pixels.chroma != NULL ? result->pixels.chroma : luma + stride * frame->height;
	const ptrdiff_t chroma_stride = result->pixels.chroma != NULL ? result->pixels.chroma_stride : stride;

	for (int32_t y = 0; y < frame->height; ++y)
	{
		memcpy(luma + stride * y, frame->data[0] + (ptrdiff_t)frame->linesize[0] * y, width);
	}

	for (int32_t y = 0; y < frame->height / 2; ++y)
	{
		uint8_t* dst = chroma + chroma_stride * y;

		if (frame->format == AV_PIX_FMT_NV12)
		{
			memcpy(dst, frame->data[1] + (ptrdiff_t)frame->linesize[1] * y, width);
			continue;
		}

		const uint8_t* u = frame->data[1] + (ptrdiff_t)frame->linesize[1] * y;
		const uint8_t* v = frame->data[2] + (ptrdiff_t)frame->linesize[2] * y;

		for (size_t x = 0; x < width / 2; ++x)
		{
			dst[x * 2] = u[x];
			dst[x * 2 + 1] = v[x];
		}
	}

	return result;
}

/* P010 keeps its 10 bits at the top of each 16-bit sample, where a decoder's planar 10-bit output
   keeps them at the bottom. */
static df_image* copy_to_p010(df_av_scaler* self, const AVFrame* frame, bool limited_range, double time,
                              dd_orientation orientation)
{
	df_image* result = scaler_reusable_surface(self, DD_PIXEL_P010, frame->width, frame->height, orientation,
	                                           limited_range, time);
	if (result == NULL)
	{
		return NULL;
	}

	const size_t width = (size_t)frame->width;
	const ptrdiff_t stride = result->pixels.stride;
	uint8_t* luma = result->pixels.pixels;
	uint8_t* chroma = result->pixels.chroma != NULL ? result->pixels.chroma : luma + stride * frame->height;
	const ptrdiff_t chroma_stride = result->pixels.chroma != NULL ? result->pixels.chroma_stride : stride;
	const bool already_p010 = frame->format == AV_PIX_FMT_P010LE;

	for (int32_t y = 0; y < frame->height; ++y)
	{
		const uint16_t* src = (const uint16_t*)(frame->data[0] + (ptrdiff_t)frame->linesize[0] * y);
		uint16_t* dst = (uint16_t*)(luma + stride * y);

		if (already_p010)
		{
			memcpy(dst, src, width * 2);
		}
		else
		{
			for (size_t x = 0; x < width; ++x)
			{
				dst[x] = (uint16_t)(src[x] << 6);
			}
		}
	}

	for (int32_t y = 0; y < frame->height / 2; ++y)
	{
		uint16_t* dst = (uint16_t*)(chroma + chroma_stride * y);

		if (already_p010)
		{
			memcpy(dst, frame->data[1] + (ptrdiff_t)frame->linesize[1] * y, width * 2);
			continue;
		}

		const uint16_t* u = (const uint16_t*)(frame->data[1] + (ptrdiff_t)frame->linesize[1] * y);
		const uint16_t* v = (const uint16_t*)(frame->data[2] + (ptrdiff_t)frame->linesize[2] * y);

		for (size_t x = 0; x < width / 2; ++x)
		{
			dst[x * 2] = (uint16_t)(u[x] << 6);
			dst[x * 2 + 1] = (uint16_t)(v[x] << 6);
		}
	}

	return result;
}

df_image* df_av_scaler_presentable_surface(df_av_scaler* self, const AVFrame* frame_in, double time,
                                           dd_orientation orientation, dd_yuv_matrix* out_matrix,
                                           dd_chroma_siting* out_siting)
{
	if (out_matrix != NULL)
	{
		*out_matrix = DD_YUV_DEFAULT;
	}
	if (out_siting != NULL)
	{
		*out_siting = DD_CHROMA_CENTRE;
	}
	if (self == NULL || frame_in == NULL)
	{
		return NULL;
	}

	const AVFrame* frame = frame_in;
	AVFrame* downloaded = NULL;

	if (frame->hw_frames_ctx != NULL)
	{
		downloaded = df_av_scaler_download(self, frame);
		if (downloaded == NULL)
		{
			return NULL;
		}
		frame = downloaded;
	}

	dd_yuv_matrix matrix = DD_YUV_DEFAULT;
	bool limited_range = true;
	df_av_frame_color_space(frame, &matrix, &limited_range);
	const dd_chroma_siting siting = df_av_chroma_siting(frame->chroma_location);

	if (out_matrix != NULL)
	{
		*out_matrix = matrix;
	}
	if (out_siting != NULL)
	{
		*out_siting = siting;
	}

	const enum AVPixelFormat format = (enum AVPixelFormat)frame->format;

	/* Only SDR goes straight to a planar texture. HDR needs its cube before layer composition. */
	const bool even = frame->width > 0 && frame->height > 0 && (frame->width % 2) == 0 && (frame->height % 2) == 0;

	if (df_yuv_textures_allowed() && even && !is_hdr(frame))
	{
		df_image* planes = NULL;

		if (format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P || format == AV_PIX_FMT_NV12)
		{
			planes = copy_to_nv12(self, frame, limited_range, time, orientation);
		}
		else if ((format == AV_PIX_FMT_YUV420P10LE || format == AV_PIX_FMT_P010LE) && df_render_p010_textures_enabled())
		{
			planes = copy_to_p010(self, frame, limited_range, time, orientation);
		}

		if (planes != NULL)
		{
			av_frame_free(&downloaded);
			return planes;
		}
	}

	df_image* result = scaler_reusable_surface(self, DD_PIXEL_BGRX8, frame->width, frame->height, orientation,
	                                           limited_range, time);
	if (result == NULL)
	{
		av_frame_free(&downloaded);
		return NULL;
	}

	const bool ok = convert_frame_into(self, frame, matrix, limited_range, result);
	av_frame_free(&downloaded);
	if (!ok)
	{
		df_image_release(result);
		return NULL;
	}
	return result;
}

bool df_av_scaler_scale_frame(df_av_scaler* self, const AVFrame* frame, df_image** surface_out, ld_size max_dim,
                              double time, dd_orientation orientation, df_av_rational container_sar,
                              bool preserve_alpha, const AVFrame* previous, bool second_field)
{
	if (self == NULL || frame == NULL || surface_out == NULL)
	{
		return false;
	}
	*surface_out = NULL;

	/* Scaled as it is, an interlaced frame shows the motion between its two fields as combs along every edge
	   that moved, so the field wanted is made whole first. */
	if (df_av_is_interlaced(frame) && df_av_can_deinterlace(frame->format))
	{
		if (self->progressive == NULL)
		{
			self->progressive = av_frame_alloc();
		}

		if (self->progressive != NULL && df_av_deinterlace_field(frame, previous, second_field, self->progressive))
		{
			return df_av_scaler_scale_frame(self, self->progressive, surface_out, max_dim, time, orientation,
			                                container_sar, preserve_alpha, NULL, false);
		}
	}

	const enum AVPixelFormat fmt = (enum AVPixelFormat)frame->format;
	const ld_size src_dims = {frame->width, frame->height};

	/* Correct for the pixel (sample) aspect ratio so anamorphic / non-square-pixel
	   video is scaled to its display shape rather than the stored frame shape (#78). */
	ld_size disp_dims = src_dims;
	AVRational sar = frame->sample_aspect_ratio;

	/* A pasp box in an MP4 reaches AVStream::sample_aspect_ratio only, so a file whose bitstream
	   VUI carries no aspect ratio hands the decoder a square-pixel frame the container contradicts. */
	if (sar.num == 0 || sar.den == 0 || sar.num == sar.den)
	{
		sar.num = container_sar.num;
		sar.den = container_sar.den;
	}

	if (sar.num > 0 && sar.den > 0 && sar.num != sar.den && frame->width > 0 && frame->height > 0)
	{
		const int64_t w = (int64_t)frame->width;
		disp_dims.height = (int32_t)df_mul_div(w, (int64_t)sar.den * (int64_t)frame->height, (int64_t)sar.num * w);
	}

	const ld_size dst_dims = draw_scale_dimensions_to_size(disp_dims, max_dim, true);
	if (dst_dims.width <= 0 || dst_dims.height <= 0)
	{
		return false;
	}

	if (is_hdr(frame))
	{
		const df_tone_map_lut* lut = tone_map_lut_for(frame);
		if (lut != NULL)
		{
			df_image* surface = df_image_create(DD_PIXEL_BGRX8, dst_dims.width, dst_dims.height);
			if (surface == NULL)
			{
				df_tone_map_lut_release(lut);
				return false;
			}
			surface->orientation = orientation;
			surface->timestamp = image_timestamp_from_seconds(time);
			const bool ok = convert_hdr(self, frame, lut, surface, dst_dims, true);
			df_tone_map_lut_release(lut);
			if (ok)
			{
				*surface_out = surface;
				return true;
			}
			df_image_release(surface);
			return false;
		}
	}

	self->scaler = cached_scaler(self->scaler, src_dims.width, src_dims.height, fmt, dst_dims.width, dst_dims.height,
	                             AV_PIX_FMT_BGRA, SWS_BICUBIC, df_av_chroma_siting(frame->chroma_location));
	if (self->scaler == NULL)
	{
		return false;
	}

	dd_yuv_matrix matrix = DD_YUV_DEFAULT;
	bool limited_range = true;
	df_av_frame_color_space(frame, &matrix, &limited_range);
	apply_colorspace_details(self->scaler, matrix, limited_range);

	const dd_pixel_format destination_format = (preserve_alpha && df_av_frame_uses_alpha(frame)) ? DD_PIXEL_BGRA8
	                                                                                             : DD_PIXEL_BGRX8;

	df_image* surface = df_image_create(destination_format, dst_dims.width, dst_dims.height);
	if (surface == NULL)
	{
		return false;
	}
	surface->orientation = orientation;
	surface->limited_range = limited_range;
	surface->timestamp = image_timestamp_from_seconds(time);

	uint8_t* data[4] = {surface->pixels.pixels, NULL, NULL, NULL};
	const int linesize[4] = {(int)surface->pixels.stride, 0, 0, 0};

	const bool success = sws_scale(self->scaler, (const uint8_t* const*)frame->data, frame->linesize, 0,
	                               src_dims.height, data, linesize) == dst_dims.height;

	if (!success)
	{
		df_log(df_cs("df_av_scaler_scale_frame"), df_cs("sws_scale failed"));
		df_image_release(surface);
		return false;
	}

	*surface_out = surface;
	return true;
}

/* ---- Still image fallback decoder ---------------------------------------------------------------------------- */

typedef struct still_memory_source
{
	const uint8_t* data;
	int64_t size;
	int64_t pos;
} still_memory_source;

static int still_memory_read(void* opaque, uint8_t* buffer, int wanted)
{
	still_memory_source* source = (still_memory_source*)opaque;
	const int64_t available = source->size - source->pos;
	if (available <= 0)
	{
		return AVERROR_EOF;
	}
	const int64_t count = (int64_t)wanted < available ? (int64_t)wanted : available;
	memcpy(buffer, source->data + source->pos, (size_t)count);
	source->pos += count;
	return (int)count;
}

static int64_t still_memory_seek(void* opaque, int64_t offset, int whence)
{
	still_memory_source* source = (still_memory_source*)opaque;
	if (whence == AVSEEK_SIZE)
	{
		return source->size;
	}

	const int64_t base = whence == SEEK_CUR ? source->pos : (whence == SEEK_END ? source->size : 0);
	const int64_t target = base + offset;
	if (target < 0 || target > source->size)
	{
		return AVERROR(EINVAL);
	}

	source->pos = target;
	return target;
}

static df_image* decode_still_from_codec(AVFormatContext* fc, AVCodecContext* cc, int stream_index, ld_size max_dim,
                                         bool still_can_use_alpha)
{
	AVFrame* frame = av_frame_alloc();
	AVPacket* packet = av_packet_alloc();
	df_image* result = NULL;

	if (frame != NULL && packet != NULL)
	{
		/* One frame is the whole image. An animation stops at its first, which is the frame the browser
		   and the still viewer both show. */
		while (av_read_frame(fc, packet) >= 0)
		{
			const bool match = packet->stream_index == stream_index && avcodec_send_packet(cc, packet) == 0 &&
			                   avcodec_receive_frame(cc, frame) == 0;
			av_packet_unref(packet);

			if (match)
			{
				df_av_scaler* scaler = df_av_scaler_create();
				if (scaler != NULL)
				{
					const df_av_rational sar = {0, 0};
					(void)df_av_scaler_scale_frame(scaler, frame, &result, max_dim, 0.0, DD_ORIENTATION_TOP_LEFT, sar,
					                               still_can_use_alpha, NULL, false);
					df_av_scaler_destroy(scaler);
				}
				break;
			}
		}
	}

	av_frame_free(&frame);
	av_packet_free(&packet);
	return result;
}

static df_image* decode_still_from_format(AVFormatContext* fc, dd_view_u8 data, ld_size max_dim,
                                          dd_string normalized_extension_hint, bool still_can_use_alpha,
                                          struct df_load_diagnostic* diagnostic)
{
	if (fc->nb_streams > (unsigned int)INT_MAX)
	{
		df_log(df_cs("decode_still_from_format"), df_cs("Stream count cannot be represented as an FFmpeg limit"));
		if (diagnostic != NULL && !diagnostic->over_budget)
		{
			(void)df_av_reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		}
		return NULL;
	}
	fc->max_streams = (int)fc->nb_streams;
	const uint32_t opts_stream_count = fc->nb_streams;
	AVDictionary** stream_opts = df_av_alloc_stream_probe_options(fc);
	const int find_res = avformat_find_stream_info(fc, stream_opts);
	df_av_free_stream_probe_options(&stream_opts, opts_stream_count);

	if (find_res < 0)
	{
		for (uint32_t i = 0; i < fc->nb_streams; ++i)
		{
			const AVStream* stream = fc->streams[i];
			if (stream == NULL || stream->codecpar == NULL)
			{
				continue;
			}
			const ld_size probed_dimensions = {stream->codecpar->width, stream->codecpar->height};
			if (probed_dimensions.width > 0 && probed_dimensions.height > 0 &&
			    (df_reject_over_budget_source(diagnostic, probed_dimensions, df_cs("ffmpeg"), 4) ||
			     df_av_reject_over_budget_codec_working(diagnostic, stream->codecpar->codec_id, probed_dimensions,
			                                            df_cs("ffmpeg"))))
			{
				break;
			}
		}

		if (diagnostic != NULL && !diagnostic->over_budget)
		{
			(void)df_av_reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		}
		return NULL;
	}

	const int stream_index = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
	if (stream_index < 0)
	{
		if (diagnostic != NULL && !diagnostic->over_budget)
		{
			(void)df_av_reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		}
		return NULL;
	}

	const AVCodecParameters* params = fc->streams[stream_index]->codecpar;

	/* Every still decoder with a format of its own refuses an over-budget source by returning an
	   empty surface, and an empty surface is exactly what routes a file here - so without this gate
	   the fallback re-decodes what the budget just refused. It is also the only gate the formats
	   ffmpeg alone carries (TGA, SGI, the portable pixmaps, DPX) ever get, because scan_photo reads
	   no header for them and the caller's check is skipped when the geometry is unknown. */
	const ld_size source_dimensions = {params->width, params->height};
	if (df_reject_over_budget_source(diagnostic, source_dimensions, df_cs("ffmpeg"), 4) ||
	    df_av_reject_over_budget_codec_working(diagnostic, params->codec_id, source_dimensions, df_cs("ffmpeg")))
	{
		return NULL;
	}

	const AVCodec* codec = avcodec_find_decoder(params->codec_id);
	if (codec == NULL)
	{
		return NULL;
	}

	AVCodecContext* cc = avcodec_alloc_context3(codec);
	if (cc == NULL)
	{
		return NULL;
	}

	if (avcodec_parameters_to_context(cc, params) < 0)
	{
		avcodec_free_context(&cc);
		return NULL;
	}

	/* codecpar can understate what the bitstream then asks for, so the ceiling is restated where the
	   decoder itself will enforce it. */
	const int64_t max_pixels = df_av_codec_pixel_ceiling(params->codec_id);
	if (max_pixels > 0)
	{
		cc->max_pixels = max_pixels;
	}

	if (avcodec_open2(cc, codec, NULL) != 0)
	{
		avcodec_free_context(&cc);
		if (diagnostic != NULL && !diagnostic->over_budget)
		{
			(void)df_av_reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		}
		return NULL;
	}

	df_image* result = decode_still_from_codec(fc, cc, stream_index, max_dim, still_can_use_alpha);
	avcodec_free_context(&cc);

	if (result == NULL && diagnostic != NULL && !diagnostic->over_budget)
	{
		(void)df_av_reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
	}
	return result;
}

df_image* df_av_decode_still(dd_view_u8 data, ld_size max_dim, dd_string extension_hint,
                             struct df_load_diagnostic* diagnostic)
{
	if (data.p == NULL || data.len == 0)
	{
		return NULL;
	}

	char ext_buf[64];
	const dd_string normalized_extension_hint = df_av_normalize_still_extension_hint(extension_hint,
	                                                                                 dd_slice_u8_make((uint8_t*)ext_buf,
	                                                                                                  sizeof ext_buf));
	const bool still_can_use_alpha = df_av_tga_declares_alpha(data, normalized_extension_hint);

	const ld_size hinted_dimensions = df_av_hinted_tga_dimensions(data, normalized_extension_hint);
	if (hinted_dimensions.width > 0 && hinted_dimensions.height > 0 &&
	    df_av_reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint))
	{
		return NULL;
	}

	still_memory_source source = {data.p, (int64_t)data.len, 0};

	enum
	{
		STILL_IO_BUFFER_SIZE = 64 * 1024
	};

	uint8_t* io_buffer = (uint8_t*)av_mallocz(STILL_IO_BUFFER_SIZE + 16);
	if (io_buffer == NULL)
	{
		return NULL;
	}

	AVIOContext* pb = avio_alloc_context(io_buffer, STILL_IO_BUFFER_SIZE, 0, &source, still_memory_read, NULL,
	                                     still_memory_seek);
	if (pb == NULL)
	{
		av_free(io_buffer);
		return NULL;
	}

	AVFormatContext* fc = avformat_alloc_context();
	if (fc == NULL)
	{
		av_freep(&pb->buffer);
		avio_context_free(&pb);
		return NULL;
	}

	fc->pb = pb;

	char probe_name[80];
	probe_name[0] = '\0';
	if (normalized_extension_hint.len > 0)
	{
		snprintf(probe_name, sizeof probe_name, "image%.*s", (int)normalized_extension_hint.len,
		         (const char*)normalized_extension_hint.p);
	}

	if (avformat_open_input(&fc, probe_name[0] != '\0' ? probe_name : NULL, NULL, NULL) != 0)
	{
		av_freep(&pb->buffer);
		avio_context_free(&pb);
		if (diagnostic != NULL)
		{
			(void)df_av_reject_hinted_over_budget_still(diagnostic, data, normalized_extension_hint);
		}
		return NULL;
	}

	df_image* result = decode_still_from_format(fc, data, max_dim, normalized_extension_hint, still_can_use_alpha,
	                                            diagnostic);

	avformat_close_input(&fc);
	av_freep(&pb->buffer);
	avio_context_free(&pb);
	return result;
}

/* ---- Decoder frame reception --------------------------------------------------------------------------------- */

static bool prepare_presentation_scaler(df_av_format_decoder* self)
{
	if (self->presentation_scaler == NULL)
	{
		self->presentation_scaler = df_av_scaler_create();
		if (self->presentation_scaler == NULL)
		{
			return false;
		}
		self->presentation_scaler->allow_gpu_conversion = self->allow_gpu_conversion;
	}
	return true;
}

/* The picture source shows for frame, made in memory and in the form the renderer uploads: source is frame's
   own decoded picture, or a view of it already in memory. */
static void present_from(df_av_format_decoder* self, df_av_frame* frame, const AVFrame* source)
{
	if (!prepare_presentation_scaler(self))
	{
		return;
	}

	dd_yuv_matrix matrix = DD_YUV_DEFAULT;
	dd_chroma_siting siting = DD_CHROMA_CENTRE;
	df_image* surface = df_av_scaler_presentable_surface(self->presentation_scaler, source, frame->time,
	                                                     frame->orientation, &matrix, &siting);
	if (surface == NULL)
	{
		return;
	}

	df_image_release(frame->surface);
	frame->surface = surface;
	df_tone_map_lut_release(frame->tone_map);
	frame->tone_map = NULL;
	frame->matrix = matrix;
	frame->siting = siting;
}

/* Reads the pending picture out of its staging copy, which the GPU has had since it was queued, and queues
   it behind the pictures before it. */
static void finish_download(df_av_format_decoder* self, df_av_queue* frames)
{
	df_av_frame* frame = self->download_pending;
	if (frame == NULL)
	{
		return;
	}
	self->download_pending = NULL;

	if (self->download_view == NULL)
	{
		self->download_view = av_frame_alloc();
	}

	AVFrame* view = self->download_view;
	if (view != NULL && df_av_platform_download_map(&self->download, self->download_slot, frame->frm, view))
	{
		present_from(self, frame, view);
		/* Unmap needs the decode device held by the original hardware frame. */
		df_av_platform_download_unmap(&self->download, self->download_slot, frame->frm);
		av_frame_unref(view);
	}
	else
	{
		present_from(self, frame, frame->frm);
	}
	if (frame->surface != NULL)
	{
		av_frame_unref(frame->frm);
	}

	(void)df_av_queue_push_frame(frames, frame);
	df_av_frame_release(frame);
}

void df_av_decoder_drop_download(df_av_format_decoder* self)
{
	df_av_frame_release(self->download_pending);
	self->download_pending = NULL;
}

static bool prepare_video_surface(df_av_format_decoder* self, df_av_frame* frame)
{
	const AVFrame* source = frame->frm;
	if (!self->gpu_presentation || source->format != AV_PIX_FMT_D3D11 || frame->orientation > DD_ORIENTATION_TOP_LEFT)
	{
		return false;
	}
	const bool hdr = is_hdr(source);
	const df_tone_map_lut* lut = hdr ? tone_map_lut_for(source) : NULL;
	if (hdr && lut == NULL)
	{
		return false;
	}
	const draw_tone_map map = df_tone_map_lut_view(lut);
	bool limited = true;
	df_av_frame_color_space(source, &frame->matrix, &limited);
	frame->siting = df_av_chroma_siting(source->chroma_location);
	pf_video_surface* video = NULL;
	const dd_status status = pf_video_surface_create(df_alloc(), source->data[0], (uint32_t)(uintptr_t)source->data[1],
	                                                 source->width, source->height, frame->matrix, frame->siting,
	                                                 limited, hdr ? &map : NULL, &video);
	df_tone_map_lut_release(lut);
	if (status != DD_OK)
	{
		return false;
	}
	df_image* image = df_image_from_video(video, source->width, source->height);
	if (image == NULL)
	{
		return false;
	}
	image->timestamp = image_timestamp_from_seconds(frame->time);
	image->orientation = frame->orientation;
	frame->surface = image;
	return true;
}

/* A progressive hardware picture stays on the GPU when possible, otherwise pipeline its download. In both
   cases finish an older pending picture first. Interlaced pictures need their fields in memory immediately. */
static bool queue_hardware_picture(df_av_format_decoder* self, df_av_frame* frame, df_av_queue* frames)
{
	if (frame->frm->hw_frames_ctx == NULL || df_av_is_interlaced(frame->frm))
	{
		return false;
	}

	df_av_frame_release(self->field_history);
	self->field_history = NULL;
	self->field_history_gen = frame->gen;

	if (prepare_video_surface(self, frame))
	{
		av_frame_unref(frame->frm);
		finish_download(self, frames);
		(void)df_av_queue_push_frame(frames, frame);
		df_av_frame_release(frame);
		return true;
	}

	/* A picture from another pool may remake the ring, so the one pending is read out first. */
	const df_av_frame* pending = self->download_pending;
	if (pending != NULL && pending->frm->hw_frames_ctx->data != frame->frm->hw_frames_ctx->data)
	{
		finish_download(self, frames);
	}

	const int32_t slot = df_av_platform_download_queue(&self->download, frame->frm);
	if (slot < 0)
	{
		return false;
	}

	finish_download(self, frames);
	self->download_pending = frame;
	self->download_slot = slot;

	return true;
}

static df_av_frame* prepare_fields(df_av_format_decoder* self, df_av_frame* frame, df_av_rational base)
{
	AVFrame* decoded = frame->frm;
	const bool interlaced = df_av_is_interlaced(decoded);

	/* What moved is measured against the frame before, which a seek or a progressive stretch leaves nothing to
	   say about. */
	if (frame->gen != self->field_history_gen || !interlaced)
	{
		df_av_frame_release(self->field_history);
		self->field_history = NULL;
		self->field_history_gen = frame->gen;
	}

	if (!interlaced)
	{
		return NULL;
	}

	if (!prepare_presentation_scaler(self))
	{
		return NULL;
	}

	/* The fields are made on the CPU, so a hardware frame comes into memory first. */
	AVFrame* downloaded = NULL;
	const AVFrame* source = decoded;

	if (decoded->hw_frames_ctx != NULL)
	{
		downloaded = df_av_scaler_download(self->presentation_scaler, decoded);
		if (downloaded == NULL)
		{
			return NULL;
		}
		source = downloaded;
	}

	if (!df_av_can_deinterlace(source->format))
	{
		av_frame_free(&downloaded);
		return NULL;
	}

	AVFrame* picture = av_frame_alloc();
	if (picture == NULL)
	{
		av_frame_free(&downloaded);
		return NULL;
	}

	const AVFrame* previous = self->field_history != NULL ? self->field_history->frm : NULL;
	df_av_frame* second = df_av_frame_create();
	if (second == NULL)
	{
		av_frame_free(&picture);
		av_frame_free(&downloaded);
		return NULL;
	}

	second->gen = frame->gen;
	second->time = frame->time + df_av_decoder_field_period(self, decoded, base);
	second->orientation = frame->orientation;

	df_image* surfaces[2] = {NULL, NULL};
	dd_yuv_matrix matrices[2] = {DD_YUV_DEFAULT, DD_YUV_DEFAULT};
	dd_chroma_siting sitings[2] = {DD_CHROMA_CENTRE, DD_CHROMA_CENTRE};

	for (int32_t field = 0; field < 2; ++field)
	{
		const df_av_frame* target = field == 0 ? frame : second;
		if (!df_av_deinterlace_field(source, previous, field == 1, picture))
		{
			df_image_release(surfaces[0]);
			df_av_frame_release(second);
			av_frame_free(&picture);
			av_frame_free(&downloaded);
			return NULL;
		}

		surfaces[field] = df_av_scaler_presentable_surface(self->presentation_scaler, picture, target->time,
		                                                   target->orientation, &matrices[field], &sitings[field]);
		if (surfaces[field] == NULL)
		{
			df_image_release(surfaces[0]);
			df_av_frame_release(second);
			av_frame_free(&picture);
			av_frame_free(&downloaded);
			return NULL;
		}
	}

	df_image_release(frame->surface);
	frame->surface = surfaces[0];
	df_tone_map_lut_release(frame->tone_map);
	frame->tone_map = NULL;
	frame->matrix = matrices[0];
	frame->siting = sitings[0];

	second->surface = surfaces[1];
	second->matrix = matrices[1];
	second->siting = sitings[1];

	/* Kept for the next frame's fields: in memory, as they are made from it. */
	df_av_frame_release(self->field_history);
	self->field_history = NULL;

	df_av_frame* history = df_av_frame_create();
	if (history != NULL)
	{
		if (downloaded != NULL)
		{
			av_frame_move_ref(history->frm, downloaded);
		}
		else
		{
			(void)av_frame_ref(history->frm, decoded);
		}
		self->field_history = history;
	}

	av_frame_unref(decoded);
	av_frame_free(&picture);
	av_frame_free(&downloaded);
	return second;
}

void df_av_format_decoder_set_video_deadline(df_av_format_decoder* self, double clock, int32_t gen)
{
	if (self == NULL)
	{
		return;
	}
	if (gen != self->video_deadline_gen)
	{
		self->video_kept_time = -INFINITY;
	}
	self->video_deadline = clock;
	self->video_deadline_gen = gen;
	if (isnan(clock) && self->video_context != NULL)
	{
		self->video_context->skip_frame = AVDISCARD_DEFAULT;
	}
}

/* Whether frame, just out of the decoder, is let go before it is copied or converted: its time has passed on the
   clock the decode keeps up with, and a picture was passed on within the last DF_AV_CATCH_UP_MAX_GAP. The decoder
   skips the pictures no other refers to while those it makes are DF_AV_CATCH_UP_SKIP_LAG behind, and decodes all of
   them again once one is on time. */
static bool is_late_picture(df_av_format_decoder* self, const df_av_frame* frame, df_av_rational base)
{
	const double deadline = self->video_deadline;
	if (isnan(deadline) || frame->gen != self->video_deadline_gen)
	{
		return false;
	}

	const double end = frame->time + 2.0 * df_av_decoder_field_period(self, frame->frm, base);
	const bool late = end <= deadline;
	self->video_context->skip_frame = (late && deadline - frame->time >= DF_AV_CATCH_UP_SKIP_LAG) ? AVDISCARD_NONREF
	                                                                                              : AVDISCARD_DEFAULT;
	if (late && frame->time - self->video_kept_time < DF_AV_CATCH_UP_MAX_GAP)
	{
		return true;
	}

	self->video_kept_time = frame->time;
	return false;
}

static void receive_available_frames(df_av_format_decoder* self, AVCodecContext* ctx, df_av_pts_correction* pts,
                                     df_av_rational base, int64_t start, int32_t seek_gen, df_av_queue* frames)
{
	const AVRational time_base = {base.num, base.den};

	for (;;)
	{
		df_av_frame* frame = df_av_frame_create();
		if (frame == NULL)
		{
			break;
		}

		if (avcodec_receive_frame(ctx, frame->frm) != 0)
		{
			df_av_frame_release(frame);
			break;
		}

		df_av_decoder_update_orientation(self, frame->frm);

		frame->gen = seek_gen;
		frame->time = df_av_calc_duration_q(df_av_pts_correction_guess(pts, frame->frm->best_effort_timestamp,
		                                                               frame->frm->pts, frame->frm->pkt_dts,
		                                                               frame->frm->duration),
		                                    time_base, start);
		frame->orientation = df_av_format_decoder_orientation(self);

		if (ctx == self->video_context)
		{
			if (is_late_picture(self, frame, base))
			{
				/* Nor is it there for the next frame's fields to be measured against. */
				df_av_frame_release(self->field_history);
				self->field_history = NULL;
				df_av_frame_release(frame);
				continue;
			}

			if (queue_hardware_picture(self, frame, frames))
			{
				continue;
			}
			finish_download(self, frames);

			/* An interlaced frame is two pictures, shown in turn as the camera took them. */
			df_av_frame* second = prepare_fields(self, frame, base);
			if (second != NULL)
			{
				(void)df_av_queue_push_frame(frames, frame);
				(void)df_av_queue_push_frame(frames, second);
				df_av_frame_release(frame);
				df_av_frame_release(second);
				continue;
			}

			present_from(self, frame, frame->frm);
			if (frame->surface != NULL)
			{
				av_frame_unref(frame->frm);
			}
		}

		(void)df_av_queue_push_frame(frames, frame);
		df_av_frame_release(frame);
	}
}

void df_av_format_decoder_receive_frames(df_av_format_decoder* self, df_av_queue* packets, df_av_queue* frames)
{
	if (self == NULL || packets == NULL || frames == NULL)
	{
		return;
	}

	const df_av_packet* packet = NULL;
	if (!df_av_queue_pop_packet(packets, &packet) || packet == NULL)
	{
		return;
	}

	AVCodecContext* c = NULL;
	df_av_pts_correction* pts = NULL;
	df_av_rational base = {0, 1};
	int64_t start = AV_NOPTS_VALUE;
	const int32_t si = packet->pkt->stream_index;

	if (si == self->video_stream_index)
	{
		c = self->video_context;
		pts = &self->pts_vid;
		base = self->video_base;
		start = self->video_start_time;
	}
	else if (si == self->audio_stream_index)
	{
		c = self->audio_context;
		pts = &self->pts_aud;
		base = self->audio_base;
		start = self->audio_start_time;
	}

	const int32_t seek_gen = packet->seek_ver;

	if (packet->eof)
	{
		if (c != NULL)
		{
			/* Drain the decoder so frames it still holds (codecs such as AAC delay
			   output) are emitted rather than dropped - that lost tail is what cut the
			   sound short at the end - then push an EOF marker for the output path to
			   follow with silence. */
			avcodec_send_packet(c, NULL);
			receive_available_frames(self, c, pts, base, start, seek_gen, frames);
			avcodec_flush_buffers(c); /* reset for a later seek / replay */
			if (c == self->video_context)
			{
				finish_download(self, frames);
				df_av_frame_release(self->field_history);
				self->field_history = NULL;
			}
		}

		df_av_frame* eof_frame = df_av_frame_create();
		if (eof_frame != NULL)
		{
			eof_frame->eof = true;
			eof_frame->gen = seek_gen;
			(void)df_av_queue_push_frame(frames, eof_frame);
			df_av_frame_release(eof_frame);
		}
		df_av_packet_release(packet);
		return;
	}

	if (c == NULL)
	{
		df_av_packet_release(packet);
		return;
	}

	if (df_av_packet_is_empty(packet))
	{
		/* A seek queues an empty packet as a flush marker: drop the frames decoded
		   for the old position and reset the decoder and timestamp estimator. */
		df_av_queue_clear(frames);
		df_av_pts_correction_clear(pts);
		avcodec_flush_buffers(c);
		if (c == self->video_context)
		{
			df_av_decoder_drop_download(self);
			df_av_frame_release(self->field_history);
			self->field_history = NULL;
			self->video_kept_time = -INFINITY;
			c->skip_frame = AVDISCARD_DEFAULT;
		}
		df_av_packet_release(packet);
		return;
	}

	/* The decoder refuses a new packet with EAGAIN while it still has output
	   buffered, so alternate sending and draining until it takes the packet. The
	   iteration cap keeps a misbehaving decoder from spinning this thread forever. */
	for (int attempt = 0; attempt < 64; ++attempt)
	{
		const int32_t send_res = df_av_try_send_packet(c, packet->pkt);
		if (send_res != 0 && send_res != AVERROR(EAGAIN))
		{
			break;
		}

		receive_available_frames(self, c, pts, base, start, seek_gen, frames);

		if (send_res == 0)
		{
			break;
		}
	}

	/* With nothing more to decode for now, the pending picture would wait for packets that may be a while
	   coming - a seek while paused waits on it. */
	if (c == self->video_context && df_av_queue_is_empty(packets))
	{
		finish_download(self, frames);
	}

	df_av_packet_release(packet);
}

/* ---- Lossless edits & remuxing ------------------------------------------------------------------------------- */

typedef struct edit_muxer_entry
{
	dd_string extension;
	dd_string muxer;
} edit_muxer_entry;

/* Every extension Edit writes, and the muxer that writes it. A file is written back in its own format: a .mov
   by the QuickTime muxer and an .m4a by the iPod one, as such files are made; any other is copied as an MP4. */
// clang-format off
static const edit_muxer_entry g_edit_muxers[] = {
	{DD_STR("mov"), DD_STR("mov")},   {DD_STR("qt"), DD_STR("mov")},
	{DD_STR("mp4"), DD_STR("mp4")},   {DD_STR("m4v"), DD_STR("mp4")},   {DD_STR("mp4v"), DD_STR("mp4")},
	{DD_STR("3gp"), DD_STR("3gp")},   {DD_STR("3gpp"), DD_STR("3gp")},  {DD_STR("3g2"), DD_STR("3g2")}, {DD_STR("3gp2"), DD_STR("3g2")},
	{DD_STR("m4a"), DD_STR("ipod")},  {DD_STR("m4b"), DD_STR("ipod")},  {DD_STR("m4r"), DD_STR("ipod")}, {DD_STR("mp4a"), DD_STR("ipod")},
	{DD_STR("mkv"), DD_STR("matroska")}, {DD_STR("mk3d"), DD_STR("matroska")}, {DD_STR("mka"), DD_STR("matroska")}, {DD_STR("webm"), DD_STR("webm")},
	{DD_STR("ts"), DD_STR("mpegts")}, {DD_STR("m2t"), DD_STR("mpegts")}, {DD_STR("m2ts"), DD_STR("mpegts")}, {DD_STR("mts"), DD_STR("mpegts")},
	{DD_STR("avi"), DD_STR("avi")},
	{DD_STR("wmv"), DD_STR("asf")},   {DD_STR("wma"), DD_STR("asf")},   {DD_STR("asf"), DD_STR("asf")},
	{DD_STR("flv"), DD_STR("flv")},
	{DD_STR("mp3"), DD_STR("mp3")},
	{DD_STR("aac"), DD_STR("adts")},
	{DD_STR("flac"), DD_STR("flac")},
	{DD_STR("ogg"), DD_STR("ogg")},   {DD_STR("ogv"), DD_STR("ogg")},   {DD_STR("oga"), DD_STR("oga")}, {DD_STR("opus"), DD_STR("opus")},
	{DD_STR("wav"), DD_STR("wav")},
	{DD_STR("aif"), DD_STR("aiff")},  {DD_STR("aiff"), DD_STR("aiff")}, {DD_STR("aifc"), DD_STR("aiff")},
};
// clang-format on

static dd_string strip_leading_dot(dd_string ext)
{
	if (ext.len > 0 && ext.p[0] == '.')
	{
		ext.p += 1;
		ext.len -= 1;
	}
	return ext;
}

static bool is_extension_eq(dd_string extension, dd_string wanted)
{
	return txt_icmp(strip_leading_dot(extension), wanted) == 0;
}

/* The name a save dialog gives each format: its own, which is not translated. */
static dd_string edit_format_name(dd_string muxer)
{
	// clang-format off
	static const edit_muxer_entry names[] = {
		{DD_STR("mov"), DD_STR("QuickTime")},
		{DD_STR("mp4"), DD_STR("MP4")},
		{DD_STR("3gp"), DD_STR("3GP")},
		{DD_STR("3g2"), DD_STR("3G2")},
		{DD_STR("ipod"), DD_STR("MPEG-4 Audio")},
		{DD_STR("matroska"), DD_STR("Matroska")},
		{DD_STR("webm"), DD_STR("WebM")},
		{DD_STR("mpegts"), DD_STR("MPEG-TS")},
		{DD_STR("avi"), DD_STR("AVI")},
		{DD_STR("asf"), DD_STR("Windows Media")},
		{DD_STR("flv"), DD_STR("Flash Video")},
		{DD_STR("mp3"), DD_STR("MP3")},
		{DD_STR("adts"), DD_STR("AAC")},
		{DD_STR("flac"), DD_STR("FLAC")},
		{DD_STR("ogg"), DD_STR("Ogg")},
		{DD_STR("oga"), DD_STR("Ogg")},
		{DD_STR("opus"), DD_STR("Opus")},
		{DD_STR("wav"), DD_STR("WAV")},
		{DD_STR("aiff"), DD_STR("AIFF")},
	};
	// clang-format on

	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if (dd_string_eq(names[i].extension, muxer))
		{
			return names[i].muxer;
		}
	}
	return muxer;
}

/* The ISO base media family: an edit list hides what a trimmed copy keeps before its start. */
static bool is_iso_media_muxer(dd_string muxer)
{
	return dd_string_eq(muxer, df_cs("mov")) || dd_string_eq(muxer, df_cs("mp4")) ||
	       dd_string_eq(muxer, df_cs("3gp")) || dd_string_eq(muxer, df_cs("3g2")) || dd_string_eq(muxer, df_cs("ipod"));
}

/* Where a track's matrix turns the picture for every player. Matroska can say so too, but few honour it. */
static bool turns_in_muxer(dd_string muxer)
{
	return is_iso_media_muxer(muxer) && !dd_string_eq(muxer, df_cs("ipod"));
}

/* Whether the copy writes every tag as a QuickTime metadata key, which is the only way it keeps a phone's -
   the place, the camera, a Live Photo's pairing. */
static bool writes_quicktime_keys(dd_string muxer, const AVDictionary* metadata)
{
	return is_iso_media_muxer(muxer) &&
	       av_dict_get(metadata, "com.apple.quicktime.", NULL, AV_DICT_IGNORE_SUFFIX) != NULL;
}

/* Where a copy writes a cover back. MP4's is in the iTunes tags, which a copy writing QuickTime keys has no
   place for, as QuickTime's and 3GP's own tags never do; Matroska keeps it as the attachment it was. */
static bool holds_cover_art(dd_string muxer, const AVDictionary* metadata)
{
	if (dd_string_eq(muxer, df_cs("mp4")) || dd_string_eq(muxer, df_cs("ipod")) || dd_string_eq(muxer, df_cs("3g2")))
	{
		return !writes_quicktime_keys(muxer, metadata);
	}
	return dd_string_eq(muxer, df_cs("mp3")) || dd_string_eq(muxer, df_cs("flac")) ||
	       dd_string_eq(muxer, df_cs("matroska"));
}

static bool is_attached_picture(const AVStream* stream)
{
	return (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
}

/* Whether the copy keeps a stream: its writer has to know the codec. An attachment, such as a subtitle's
   font, is kept by Matroska alone, an attached picture only where the copy writes a cover, and a stream
   FFmpeg could not name never. `metadata` is the source's own tags, which decide how an MP4 is tagged. */
static bool muxer_keeps(const AVOutputFormat* format, dd_string muxer, const AVStream* stream,
                        const AVDictionary* metadata)
{
	const AVCodecParameters* par = stream->codecpar;

	if (par->codec_type == AVMEDIA_TYPE_ATTACHMENT)
	{
		return dd_string_eq(muxer, df_cs("matroska")) &&
		       (par->codec_id != AV_CODEC_ID_NONE || av_dict_get(stream->metadata, "mimetype", NULL, 0) != NULL);
	}

	if (par->codec_id == AV_CODEC_ID_NONE)
	{
		return false;
	}
	if (is_attached_picture(stream))
	{
		return stream->attached_pic.size > 0 && holds_cover_art(muxer, metadata);
	}

	/* A negative answer is a muxer that cannot say, and writing the header then judges. */
	return avformat_query_codec(format, par->codec_id, FF_COMPLIANCE_NORMAL) != 0;
}

/* An attached image as Matroska holds it: an attachment whose bytes are its stream's extradata, under the
   name and type it had. One with no name, which Matroska requires, is given the name a cover goes by. */
static bool as_matroska_attachment(AVStream* os, const AVStream* st)
{
	const AVPacket* picture = &st->attached_pic;
	AVCodecParameters* par = os->codecpar;
	av_freep(&par->extradata);
	par->extradata_size = 0;

	par->extradata = (uint8_t*)av_mallocz((size_t)picture->size + AV_INPUT_BUFFER_PADDING_SIZE);
	if (par->extradata == NULL)
	{
		return false;
	}

	memcpy(par->extradata, picture->data, (size_t)picture->size);
	par->extradata_size = picture->size;
	par->codec_type = AVMEDIA_TYPE_ATTACHMENT;
	par->codec_tag = 0;
	os->disposition = 0;

	if (av_dict_get(os->metadata, "filename", NULL, 0) == NULL)
	{
		const char* name = par->codec_id == AV_CODEC_ID_PNG    ? "cover.png"
		                   : par->codec_id == AV_CODEC_ID_GIF  ? "cover.gif"
		                   : par->codec_id == AV_CODEC_ID_TIFF ? "cover.tif"
		                                                       : "cover.jpg";
		av_dict_set(&os->metadata, "filename", name, 0);
	}

	return true;
}

/* The tag the source declares is kept wherever this muxer reads it back as the same codec - an HEVC
   QuickTime's hvc1, which Apple's players need, rather than the hev1 FFmpeg would choose. */
static bool keeps_codec_tag(const AVOutputFormat* format, const AVCodecParameters* par)
{
	uint32_t tag = 0;
	return format->codec_tag == NULL || av_codec_get_id(format->codec_tag, par->codec_tag) == par->codec_id ||
	       av_codec_get_tag2(format->codec_tag, par->codec_id, &tag) == 0;
}

static dd_string describe_dropped_stream(const AVStream* stream)
{
	const AVCodecParameters* par = stream->codecpar;
	dd_string codec = df_string_empty();
	char fourcc[AV_FOURCC_MAX_STRING_SIZE];
	memset(fourcc, 0, sizeof fourcc);

	if (par->codec_id != AV_CODEC_ID_NONE)
	{
		const char* name = avcodec_get_name(par->codec_id);
		if (name != NULL)
		{
			codec = df_cs(name);
		}
	}
	else if (par->codec_tag != 0)
	{
		av_fourcc_make_string(fourcc, par->codec_tag);
		codec = txt_str_trim(df_cs(fourcc));
	}

	const char* kind = is_attached_picture(stream) ? "cover art" : av_get_media_type_string(par->codec_type);
	const char* kind_name = kind != NULL ? kind : "stream";

	if (codec.len == 0)
	{
		return df_intern(df_cs(kind_name));
	}

	char buf[128];
	snprintf(buf, sizeof buf, "%s (%.*s)", kind_name, (int)codec.len, (const char*)codec.p);
	return df_intern(df_cs(buf));
}

typedef struct display_matrix
{
	int32_t v[9];
} display_matrix;

/* A display matrix applies to a row vector, (x y 1) M, so a further clockwise quarter turn R follows it:
   M R, with R = [0 1; -1 0] on the linear part. The translation is chosen again so the turned picture
   lies in the positive quadrant, as QuickTime writes it; players read the turn from the linear part. */
static display_matrix turned_display_matrix(const AVStream* stream, int32_t quarter_turns)
{
	display_matrix m = {{0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000}};
	const AVPacketSideData* side = av_packet_side_data_get(stream->codecpar->coded_side_data,
	                                                       stream->codecpar->nb_coded_side_data,
	                                                       AV_PKT_DATA_DISPLAYMATRIX);
	if (side != NULL && side->size >= sizeof(m.v))
	{
		memcpy(m.v, side->data, sizeof(m.v));
	}

	int64_t a = m.v[0];
	int64_t b = m.v[1];
	int64_t c = m.v[3];
	int64_t d = m.v[4];

	const int32_t turns = (quarter_turns % 4 + 4) % 4;
	for (int32_t i = 0; i < turns; ++i)
	{
		const int64_t na = -b;
		const int64_t nb = a;
		const int64_t nc = -d;
		const int64_t nd = c;
		a = na;
		b = nb;
		c = nc;
		d = nd;
	}

	const double w = (double)stream->codecpar->width;
	const double h = (double)stream->codecpar->height;
	const double fa = (double)a / 65536.0;
	const double fb = (double)b / 65536.0;
	const double fc = (double)c / 65536.0;
	const double fd = (double)d / 65536.0;

	const double xs[3] = {w, 0.0, w};
	const double ys[3] = {0.0, h, h};
	double min_x = 0.0;
	double min_y = 0.0;

	for (size_t i = 0; i < 3; ++i)
	{
		const double tx = xs[i] * fa + ys[i] * fc;
		const double ty = xs[i] * fb + ys[i] * fd;
		if (tx < min_x)
		{
			min_x = tx;
		}
		if (ty < min_y)
		{
			min_y = ty;
		}
	}

	m.v[0] = (int32_t)a;
	m.v[1] = (int32_t)b;
	m.v[3] = (int32_t)c;
	m.v[4] = (int32_t)d;
	m.v[6] = (int32_t)llround(-min_x * 65536.0);
	m.v[7] = (int32_t)llround(-min_y * 65536.0);
	return m;
}

static bool set_display_matrix(AVStream* stream, display_matrix m)
{
	AVCodecParameters* par = stream->codecpar;
	av_packet_side_data_remove(par->coded_side_data, &par->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);

	/* No transform at all is written as none. */
	static const display_matrix identity = {{0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000}};
	if (memcmp(&m, &identity, sizeof m) == 0)
	{
		return true;
	}

	AVPacketSideData* side = av_packet_side_data_new(&par->coded_side_data, &par->nb_coded_side_data,
	                                                 AV_PKT_DATA_DISPLAYMATRIX, sizeof(m.v), 0);
	if (side == NULL)
	{
		return false;
	}
	memcpy(side->data, m.v, sizeof(m.v));
	return true;
}

/* A timecode names the first frame, so a copy that starts later starts that many frames on. */
static void advance_timecode(AVDictionary** metadata, AVRational rate, double seconds)
{
	const AVDictionaryEntry* entry = av_dict_get(*metadata, "timecode", NULL, 0);
	if (entry == NULL || rate.num <= 0 || rate.den <= 0 || seconds <= 0.0)
	{
		return;
	}

	AVTimecode tc;
	memset(&tc, 0, sizeof tc);
	if (av_timecode_init_from_string(&tc, rate, entry->value, NULL) < 0)
	{
		return;
	}

	char text[AV_TIMECODE_STR_SIZE];
	memset(text, 0, sizeof text);
	const int frames = (int)llround(seconds * av_q2d(rate));
	av_dict_set(metadata, "timecode", av_timecode_make_string(&tc, text, frames), 0);
}

enum
{
	DF_FLAC_STREAMINFO_SIZE = 34
};

/* A FLAC's STREAMINFO with the samples the copy holds; its MD5 is of the whole source, so it is cleared,
   which the format reads as not known. */
static bool make_flac_streaminfo(const AVCodecParameters* par, int64_t total_samples,
                                 uint8_t out[DF_FLAC_STREAMINFO_SIZE])
{
	if (par->extradata_size < DF_FLAC_STREAMINFO_SIZE)
	{
		return false;
	}

	memcpy(out, par->extradata, DF_FLAC_STREAMINFO_SIZE);
	uint64_t packed = 0;
	for (size_t i = 10; i < 18; ++i)
	{
		packed = (packed << 8) | out[i];
	}
	const uint64_t clamped = total_samples > 0 ? (uint64_t)total_samples : 0;
	packed = (packed & ~UINT64_C(0xFFFFFFFFF)) | (clamped & UINT64_C(0xFFFFFFFFF));
	for (size_t i = 18; i > 10; --i)
	{
		out[i - 1] = (uint8_t)(packed & 0xFFu);
		packed >>= 8;
	}
	memset(out + 18, 0, DF_FLAC_STREAMINFO_SIZE - 18);
	return true;
}

static void ffmpeg_error_text(int32_t code, char* buf, size_t cap)
{
	if (cap > 0)
	{
		buf[0] = '\0';
		av_strerror(code, buf, cap);
	}
}

/* ---- Remux source & destination ------------------------------------------------------------------------------ */

typedef struct remux_source
{
	const df_cancel* cancel;
	uint32_t cancel_gen;
	sys_file file;
	uint64_t pos;
	AVIOContext* pb;
	AVFormatContext* fc;
	bool failed;
} remux_source;

static bool remux_source_should_stop(const remux_source* self)
{
	return df_av_is_closing() || (self->cancel != NULL && df_cancelled(self->cancel, self->cancel_gen));
}

static int remux_source_read(void* opaque, uint8_t* buf, int buf_size)
{
	remux_source* self = (remux_source*)opaque;
	if (remux_source_should_stop(self))
	{
		return AVERROR_EXIT;
	}

	const bool fails = df_av_test_remux_read_fails != NULL &&
	                   df_av_test_remux_read_fails(df_av_test_remux_read_fails_ctx, self->pos);
	size_t got = 0;
	if (!fails && buf_size > 0 &&
	    sys_file_read_at(&self->file, self->pos, dd_slice_u8_make(buf, (size_t)buf_size), &got, NULL) == DD_OK &&
	    got > 0)
	{
		self->pos += got;
		return (int)got;
	}

	/* The file layer reports a failed read only as a short one, so nothing read short of the end is the
	   failure, and a size it cannot give is not taken for the end. */
	uint64_t fsize = 0;
	if (sys_file_size(&self->file, &fsize, NULL) == DD_OK && self->pos >= fsize)
	{
		return AVERROR_EOF;
	}

	self->failed = true;
	return AVERROR(EIO);
}

static int64_t remux_source_seek(void* opaque, int64_t offset, int whence)
{
	remux_source* self = (remux_source*)opaque;
	const int w = whence & ~AVSEEK_FORCE;
	uint64_t fsize = 0;

	switch (w)
	{
	case AVSEEK_SIZE:
		if (sys_file_size(&self->file, &fsize, NULL) != DD_OK)
		{
			return -1;
		}
		return (int64_t)fsize;
	case SEEK_SET:
		if (offset < 0)
		{
			return -1;
		}
		self->pos = (uint64_t)offset;
		return offset;
	case SEEK_CUR:
	{
		const int64_t target = (int64_t)self->pos + offset;
		if (target < 0)
		{
			return -1;
		}
		self->pos = (uint64_t)target;
		return target;
	}
	case SEEK_END:
	{
		if (sys_file_size(&self->file, &fsize, NULL) != DD_OK)
		{
			return -1;
		}
		const int64_t target = (int64_t)fsize + offset;
		if (target < 0)
		{
			return -1;
		}
		self->pos = (uint64_t)target;
		return target;
	}
	default: return -1;
	}
}

static int remux_source_interrupt(void* opaque)
{
	return remux_source_should_stop((const remux_source*)opaque) ? 1 : 0;
}

static void remux_source_close(remux_source* self)
{
	if (self->fc != NULL)
	{
		avformat_close_input(&self->fc);
	}
	if (self->pb != NULL)
	{
		av_freep(&self->pb->buffer);
		avio_context_free(&self->pb);
	}
	sys_file_close(&self->file);
}

static bool remux_source_open(remux_source* self, dd_string path, const df_cancel* cancel, uint32_t cancel_gen)
{
	memset(self, 0, sizeof *self);
	self->cancel = cancel;
	self->cancel_gen = cancel_gen;

	const sys_open_mode mode = {
		.access = SYS_ACCESS_READ,
		.disposition = SYS_OPEN_EXISTING,
		.share = SYS_SHARE_ALL,
		.sequential = false,
	};
	if (sys_file_open(path, mode, &self->file, NULL) != DD_OK)
	{
		return false;
	}

	enum
	{
		REMUX_IN_BUFFER_SIZE = 256 * 1024
	};
	uint8_t* buffer = (uint8_t*)av_malloc(REMUX_IN_BUFFER_SIZE);
	if (buffer == NULL)
	{
		remux_source_close(self);
		return false;
	}

	self->pb = avio_alloc_context(buffer, REMUX_IN_BUFFER_SIZE, 0, self, remux_source_read, NULL, remux_source_seek);
	if (self->pb == NULL)
	{
		av_free(buffer);
		remux_source_close(self);
		return false;
	}

	AVFormatContext* fc = avformat_alloc_context();
	if (fc == NULL)
	{
		remux_source_close(self);
		return false;
	}

	fc->pb = self->pb;
	fc->interrupt_callback.callback = remux_source_interrupt;
	fc->interrupt_callback.opaque = self;

	char path_cstr[DF_PATH_CAP];
	(void)df_path_copy(dd_slice_u8_make((uint8_t*)path_cstr, sizeof path_cstr), path);

	/* On failure FFmpeg frees fc and nulls it; the I/O context stays this object's. */
	if (avformat_open_input(&fc, path_cstr, NULL, NULL) != 0)
	{
		remux_source_close(self);
		return false;
	}
	self->fc = fc;

	if (avformat_find_stream_info(self->fc, NULL) < 0)
	{
		remux_source_close(self);
		return false;
	}
	return true;
}

static void remux_source_clear_error(remux_source* self)
{
	if (self->pb == NULL)
	{
		return;
	}
	self->pb->error = 0;
	self->pb->eof_reached = 0;
}

typedef struct remux_destination
{
	sys_file file;
	uint64_t pos;
	AVIOContext* pb;
	AVFormatContext* oc;
	bool failed;
} remux_destination;

static int remux_dest_write(void* opaque, const uint8_t* buf, int buf_size)
{
	remux_destination* self = (remux_destination*)opaque;
	if (buf_size <= 0)
	{
		return 0;
	}

	size_t done = 0;
	if (sys_file_write_at(&self->file, self->pos, dd_view_u8_make(buf, (size_t)buf_size), &done, NULL) != DD_OK ||
	    done != (size_t)buf_size)
	{
		self->failed = true;
		return AVERROR(EIO);
	}

	self->pos += done;
	return buf_size;
}

static int64_t remux_dest_seek(void* opaque, int64_t offset, int whence)
{
	remux_destination* self = (remux_destination*)opaque;
	const int w = whence & ~AVSEEK_FORCE;
	uint64_t fsize = 0;

	switch (w)
	{
	case AVSEEK_SIZE:
		if (sys_file_size(&self->file, &fsize, NULL) != DD_OK)
		{
			return -1;
		}
		return (int64_t)fsize;
	case SEEK_SET:
		if (offset < 0)
		{
			return -1;
		}
		self->pos = (uint64_t)offset;
		return offset;
	case SEEK_CUR:
	{
		const int64_t target = (int64_t)self->pos + offset;
		if (target < 0)
		{
			return -1;
		}
		self->pos = (uint64_t)target;
		return target;
	}
	case SEEK_END:
	{
		if (sys_file_size(&self->file, &fsize, NULL) != DD_OK)
		{
			return -1;
		}
		const int64_t target = (int64_t)fsize + offset;
		if (target < 0)
		{
			return -1;
		}
		self->pos = (uint64_t)target;
		return target;
	}
	default: return -1;
	}
}

static void remux_destination_close(remux_destination* self)
{
	if (self->oc != NULL)
	{
		avformat_free_context(self->oc);
		self->oc = NULL;
	}
	if (self->pb != NULL)
	{
		av_freep(&self->pb->buffer);
		avio_context_free(&self->pb);
	}
	sys_file_close(&self->file);
}

static bool remux_destination_create(remux_destination* self, dd_string path, dd_string muxer)
{
	memset(self, 0, sizeof *self);

	char muxer_cstr[64];
	char url_cstr[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_u8_make((uint8_t*)muxer_cstr, sizeof muxer_cstr), muxer);
	(void)df_text_copy(dd_slice_u8_make((uint8_t*)url_cstr, sizeof url_cstr), path);

	if (avformat_alloc_output_context2(&self->oc, NULL, muxer_cstr, url_cstr) < 0 || self->oc == NULL)
	{
		return false;
	}

	const sys_open_mode mode = {
		.access = SYS_ACCESS_READ | SYS_ACCESS_WRITE,
		.disposition = SYS_CREATE_ALWAYS,
		.share = SYS_SHARE_READ,
		.sequential = false,
	};
	if (sys_file_open(path, mode, &self->file, NULL) != DD_OK)
	{
		remux_destination_close(self);
		return false;
	}

	enum
	{
		REMUX_OUT_BUFFER_SIZE = 256 * 1024 * 4
	};
	uint8_t* buffer = (uint8_t*)av_malloc(REMUX_OUT_BUFFER_SIZE);
	if (buffer == NULL)
	{
		remux_destination_close(self);
		return false;
	}

	self->pb = avio_alloc_context(buffer, REMUX_OUT_BUFFER_SIZE, 1, self, NULL, remux_dest_write, remux_dest_seek);
	if (self->pb == NULL)
	{
		av_free(buffer);
		remux_destination_close(self);
		return false;
	}

	self->oc->pb = self->pb;
	self->oc->flags |= AVFMT_FLAG_CUSTOM_IO;
	return true;
}

static bool remux_destination_finish(remux_destination* self)
{
	avio_flush(self->pb);
	return self->pb->error == 0 && !self->failed && sys_file_flush(&self->file, NULL) == DD_OK;
}

/* ---- Remux timeline helpers ---------------------------------------------------------------------------------- */

static int64_t to_av_time(int64_t ts, AVRational base)
{
	return ts == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : av_rescale_q(ts, base, AV_TIME_BASE_Q);
}

static int64_t packet_time(const AVPacket* pkt, AVRational base)
{
	return to_av_time(pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts, base);
}

/* Where the player's timeline starts, in AV_TIME_BASE units: the earliest start among the streams it
   plays, as df_av_format_decoder_init_streams sets it, so a time the user chose means the same instant here. */
static int64_t presentation_origin(const AVFormatContext* fc)
{
	int64_t origin = INT64_MAX;

	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		const AVStream* st = fc->streams[i];
		const enum AVMediaType type = st->codecpar->codec_type;

		if ((type == AVMEDIA_TYPE_VIDEO && !is_attached_picture(st)) || type == AVMEDIA_TYPE_AUDIO)
		{
			if (st->start_time != AV_NOPTS_VALUE)
			{
				const int64_t t = to_av_time(st->start_time, st->time_base);
				if (t < origin)
				{
					origin = t;
				}
			}
		}
	}

	if (origin == INT64_MAX)
	{
		origin = fc->start_time != AV_NOPTS_VALUE ? fc->start_time : 0;
	}

	/* As the player does: what an edit list hides before zero is not on the timeline. */
	return origin > 0 ? origin : 0;
}

static bool is_other_picture(const AVFormatContext* ic, const df_array* mapping, int32_t index, int32_t key_stream)
{
	if (index < 0 || (size_t)index >= mapping->count)
	{
		return false;
	}
	const int32_t mapped = *(const int32_t*)df_array_at(mapping, (size_t)index);
	const AVStream* st = ic->streams[index];
	return index != key_stream && mapped >= 0 && st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
	       !is_attached_picture(st);
}

static void free_packet_array(df_array* packets)
{
	for (size_t i = 0; i < packets->count; ++i)
	{
		AVPacket** slot = (AVPacket**)df_array_at(packets, i);
		av_packet_free(slot);
	}
	df_array_clear(packets);
}

typedef enum picture_hold
{
	PICTURE_HOLD_UNREAD = 0,
	PICTURE_HOLD_KEYED,
	PICTURE_HOLD_LATE,
	PICTURE_HOLD_UNKEYED
} picture_hold;

/* The packets of every kept stream from the last key frame of key_stream at or before `start`, read from a
   point far enough back to have passed one, and on until the stream is decoding beyond `start` by a little,
   so every frame shown near it has been read. Any other picture stream is held from a key frame of its own -
   its last at or before `start`, or the first read when nothing of it came before - as its frames are decoded
   from it. An index lands the first seek on those key frames; a container without one, one whose seek
   overshoots, or one that seeks every stream to the key stream's time is read from further back, and in the end
   from the beginning. */
static bool read_from_key_frame(AVFormatContext* ic, int32_t key_stream, int64_t start, const df_array* mapping,
                                const remux_source* source, df_array* packets, int64_t* key_time)
{
	static const int64_t back_table[5] = {0, 2, 10, 60, INT64_MIN};
	const int64_t read_past = AV_TIME_BASE;
	const AVStream* key = ic->streams[key_stream];

	df_array held;
	df_array_init(&held, sizeof(uint8_t));
	if (df_array_reserve(&held, ic->nb_streams) != DD_OK)
	{
		df_array_free(&held);
		return false;
	}
	held.count = ic->nb_streams;

	bool result = false;

	for (size_t bi = 0; bi < 5; ++bi)
	{
		const int64_t back_seconds = back_table[bi];
		free_packet_array(packets);
		memset(held.p, PICTURE_HOLD_UNREAD, held.count);

		const int64_t first = ic->start_time != AV_NOPTS_VALUE ? ic->start_time : 0;
		const int64_t target = back_seconds == INT64_MIN ? first : start - back_seconds * AV_TIME_BASE;
		const int sought = avformat_seek_file(ic, -1, INT64_MIN, target, target, 0);

		if (sought < 0)
		{
			if (back_seconds == INT64_MIN)
			{
				break;
			}
			continue;
		}

		bool found = false;
		bool overshot = false;

		for (;;)
		{
			if (remux_source_should_stop(source))
			{
				df_array_free(&held);
				return false;
			}

			AVPacket* pkt = av_packet_alloc();
			if (pkt == NULL || av_read_frame(ic, pkt) < 0)
			{
				av_packet_free(&pkt);
				break;
			}

			const int32_t index = pkt->stream_index;
			if (index < 0 || (size_t)index >= mapping->count ||
			    *(const int32_t*)df_array_at(mapping, (size_t)index) < 0 || is_attached_picture(ic->streams[index]))
			{
				av_packet_free(&pkt);
				continue;
			}

			if (index == key_stream)
			{
				const int64_t t = packet_time(pkt, key->time_base);

				if (!found && t != AV_NOPTS_VALUE && t > start)
				{
					/* Past the start with no key frame behind it: this seek landed too late. */
					overshot = true;
					av_packet_free(&pkt);
					break;
				}

				if ((pkt->flags & AV_PKT_FLAG_KEY) != 0 && t != AV_NOPTS_VALUE && t <= start)
				{
					/* A later key frame at or before the start replaces the one before it, and with it every
					   packet of this stream and what of the others ends before it, but for the other picture
					   streams, held from key frames of their own. */
					found = true;
					*key_time = t;

					size_t write_idx = 0;
					for (size_t pi = 0; pi < packets->count; ++pi)
					{
						AVPacket* p = *(AVPacket**)df_array_at(packets, pi);
						bool drop = false;
						if (p->stream_index == key_stream)
						{
							drop = true;
						}
						else if (!is_other_picture(ic, mapping, p->stream_index, key_stream))
						{
							const AVStream* ps = ic->streams[p->stream_index];
							const int64_t pt = packet_time(p, ps->time_base);
							const int64_t duration = to_av_time(p->duration, ps->time_base);
							drop = pt != AV_NOPTS_VALUE && duration > 0 && pt + duration <= t;
						}

						if (drop)
						{
							av_packet_free(&p);
						}
						else
						{
							*(AVPacket**)df_array_at(packets, write_idx++) = p;
						}
					}
					packets->count = write_idx;
				}
				else if (!found)
				{
					av_packet_free(&pkt);
					continue;
				}

				/* Decoded order reaches every frame shown before a time by the first packet decoded after it. */
				const int64_t decoded_at = to_av_time(pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts, key->time_base);
				AVPacket** slot = (AVPacket**)df_array_push(packets);
				if (slot == NULL)
				{
					av_packet_free(&pkt);
					df_array_free(&held);
					return false;
				}
				*slot = pkt;
				if (decoded_at != AV_NOPTS_VALUE && decoded_at > start + read_past)
				{
					break;
				}
				continue;
			}

			if (is_other_picture(ic, mapping, index, key_stream))
			{
				uint8_t* hold = (uint8_t*)df_array_at(&held, (size_t)index);
				const int64_t t = packet_time(pkt, ic->streams[index]->time_base);

				if ((pkt->flags & AV_PKT_FLAG_KEY) != 0)
				{
					if (t == AV_NOPTS_VALUE || t <= start)
					{
						/* As for the key stream, a later key frame at or before the start replaces the one before. */
						size_t write_idx = 0;
						for (size_t pi = 0; pi < packets->count; ++pi)
						{
							AVPacket* p = *(AVPacket**)df_array_at(packets, pi);
							if (p->stream_index == index)
							{
								av_packet_free(&p);
							}
							else
							{
								*(AVPacket**)df_array_at(packets, write_idx++) = p;
							}
						}
						packets->count = write_idx;
						*hold = PICTURE_HOLD_KEYED;
					}
					else if (*hold == PICTURE_HOLD_UNREAD)
					{
						*hold = PICTURE_HOLD_KEYED;
					}
					else if (*hold == PICTURE_HOLD_UNKEYED)
					{
						*hold = PICTURE_HOLD_LATE;
					}
				}
				else if (*hold == PICTURE_HOLD_UNREAD || *hold == PICTURE_HOLD_UNKEYED)
				{
					/* Nothing decodes a frame whose key frame was not read. */
					*hold = PICTURE_HOLD_UNKEYED;
					av_packet_free(&pkt);
					continue;
				}
			}

			AVPacket** slot = (AVPacket**)df_array_push(packets);
			if (slot == NULL)
			{
				av_packet_free(&pkt);
				df_array_free(&held);
				return false;
			}
			*slot = pkt;
		}

		bool pictures_held = true;
		for (size_t hi = 0; hi < held.count; ++hi)
		{
			const uint8_t h = *(const uint8_t*)df_array_at(&held, hi);
			if (h == PICTURE_HOLD_LATE || h == PICTURE_HOLD_UNKEYED)
			{
				pictures_held = false;
				break;
			}
		}

		/* From the beginning there is nothing further back to read, and a picture stream with no key frame there
		   is held from the first it has. */
		if (found && !overshot && (pictures_held || back_seconds == INT64_MIN))
		{
			result = true;
			break;
		}
		if (back_seconds == INT64_MIN)
		{
			break;
		}
	}

	df_array_free(&held);
	return result;
}

/* Where a copy with an edit list starts playing: the frame nearest the chosen time, which is the frame the
   player shows there, rather than a point between two frames that would hide the first of them. */
static int64_t nearest_frame_time(const AVFormatContext* ic, int32_t key_stream, const df_array* packets, int64_t start)
{
	const AVStream* key = ic->streams[key_stream];
	if (key->codecpar->codec_type != AVMEDIA_TYPE_VIDEO)
	{
		return start;
	}

	int64_t nearest = start;
	int64_t best = INT64_MAX;

	for (size_t i = 0; i < packets->count; ++i)
	{
		const AVPacket* p = *(const AVPacket* const*)df_array_at(packets, i);
		if (p->stream_index != key_stream)
		{
			continue;
		}
		const int64_t t = to_av_time(p->pts, key->time_base);
		if (t == AV_NOPTS_VALUE)
		{
			continue;
		}

		const int64_t distance = t > start ? t - start : start - t;
		if (distance < best)
		{
			best = distance;
			nearest = t;
		}
	}

	return nearest;
}

/* ---- Public edit planning & format API ----------------------------------------------------------------------- */

void df_av_edit_plan_init(df_av_edit_plan* plan)
{
	if (plan == NULL)
	{
		return;
	}
	memset(plan, 0, sizeof *plan);
	df_array_init(&plan->dropped, sizeof(dd_string));
}

void df_av_edit_plan_free(df_av_edit_plan* plan)
{
	if (plan == NULL)
	{
		return;
	}
	df_array_free(&plan->dropped);
	memset(plan, 0, sizeof *plan);
}

dd_string df_av_edit_muxer(dd_string extension)
{
	const dd_string ext = strip_leading_dot(extension);
	for (size_t i = 0; i < sizeof g_edit_muxers / sizeof g_edit_muxers[0]; ++i)
	{
		if (txt_icmp(ext, g_edit_muxers[i].extension) == 0)
		{
			return g_edit_muxers[i].muxer;
		}
	}
	return df_string_empty();
}

void df_av_edit_format_init(df_av_edit_format* fmt)
{
	if (fmt == NULL)
	{
		return;
	}
	memset(fmt, 0, sizeof *fmt);
	df_array_init(&fmt->extensions, sizeof(dd_string));
}

void df_av_edit_format_free(df_av_edit_format* fmt)
{
	if (fmt == NULL)
	{
		return;
	}
	df_array_free(&fmt->extensions);
	memset(fmt, 0, sizeof *fmt);
}

void df_av_edit_format_of(dd_string extension, df_av_edit_format* out)
{
	if (out == NULL)
	{
		return;
	}
	df_array_clear(&out->extensions);
	out->name = df_string_empty();

	const dd_string ext = strip_leading_dot(extension);
	const dd_string muxer = df_av_edit_muxer(ext);
	if (muxer.len == 0)
	{
		return;
	}

	out->name = edit_format_name(muxer);

	for (size_t i = 0; i < sizeof g_edit_muxers / sizeof g_edit_muxers[0]; ++i)
	{
		if (!dd_string_eq(g_edit_muxers[i].muxer, muxer))
		{
			continue;
		}

		dd_string* slot = NULL;
		if (txt_icmp(ext, g_edit_muxers[i].extension) == 0)
		{
			slot = (dd_string*)df_array_insert(&out->extensions, 0);
		}
		else
		{
			slot = (dd_string*)df_array_push(&out->extensions);
		}
		if (slot != NULL)
		{
			*slot = g_edit_muxers[i].extension;
		}
	}
}

void df_av_plan_edits(dd_string path, dd_string extension, df_av_edit_plan* out)
{
	if (out == NULL)
	{
		return;
	}
	df_av_edit_plan_free(out);
	df_av_edit_plan_init(out);

	if (extension.len == 0)
	{
		const dd_string path_ext = sys_path_extension(path);
		extension = df_av_edit_muxer(path_ext).len == 0 ? df_cs("mp4") : path_ext;
	}

	const dd_string muxer = df_av_edit_muxer(extension);
	if (muxer.len == 0)
	{
		return;
	}

	char muxer_cstr[64];
	(void)df_text_copy(dd_slice_u8_make((uint8_t*)muxer_cstr, sizeof muxer_cstr), muxer);
	const AVOutputFormat* format = av_guess_format(muxer_cstr, NULL, NULL);
	if (format == NULL)
	{
		return;
	}

	remux_source source;
	if (!remux_source_open(&source, path, NULL, 0))
	{
		return;
	}

	out->readable = true;
	const AVFormatContext* fc = source.fc;

	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		const AVStream* st = fc->streams[i];

		if (!muxer_keeps(format, muxer, st, fc->metadata))
		{
			dd_string* slot = (dd_string*)df_array_push(&out->dropped);
			if (slot != NULL)
			{
				*slot = describe_dropped_stream(st);
			}
			continue;
		}

		if (is_attached_picture(st))
		{
			continue;
		}
		if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
		{
			out->has_video = true;
		}
		if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
		{
			out->has_audio = true;
		}
	}

	out->duration = fc->duration != AV_NOPTS_VALUE ? (double)fc->duration / (double)AV_TIME_BASE : 0.0;
	out->can_edit = out->has_video || out->has_audio;
	out->can_rotate = out->has_video && turns_in_muxer(muxer);
	out->exact_start = is_iso_media_muxer(muxer);
	out->can_index_first = is_iso_media_muxer(muxer);

	remux_source_close(&source);
}

/* ---- Remux execution ----------------------------------------------------------------------------------------- */

typedef struct remux_ctx
{
	remux_source in;
	remux_destination out;
	AVDictionary* options;
	df_array mapping;      /* int32_t */
	df_array pending;      /* AVPacket* */
	df_array flac_samples; /* int64_t */
	df_array last_dts;     /* int64_t */
	df_array finished;     /* uint8_t */
	df_array awaits_key;   /* uint8_t */
	df_array goes_on;      /* uint8_t */
	dd_string muxer;
	const df_av_edits* edits;
	int64_t origin;
	int64_t start;
	int64_t end;
	int64_t cut;
	bool has_end;
	bool strict_dts;
	int32_t streams_left;
	int32_t key_stream;
	bool has_timing_restart;
	double timing_restarts_at;
	int64_t copied_to;
	int32_t packets_written;
	int32_t refused_in_a_row;
	df_av_remux_result result;
} remux_ctx;

static void remux_fail(remux_ctx* ctx, const char* msg)
{
	ctx->result.status = DF_AV_REMUX_FAILED;
	(void)df_text_copy(dd_slice_u8_make((uint8_t*)ctx->result.error, sizeof ctx->result.error), df_cs(msg));
	df_log(df_cs("av_remux"), df_cs(ctx->result.error));
}

static bool remux_is_timeline_stream(const AVFormatContext* ic, uint32_t i)
{
	const enum AVMediaType type = ic->streams[i]->codecpar->codec_type;
	return !is_attached_picture(ic->streams[i]) && (type == AVMEDIA_TYPE_VIDEO || type == AVMEDIA_TYPE_AUDIO);
}

static const char* remux_media_kind(const AVStream* st)
{
	const char* name = av_get_media_type_string(st->codecpar->codec_type);
	return name != NULL ? name : "data";
}

static void remux_format_refusal(const remux_ctx* ctx, const char* kind, int64_t pts, int64_t dts, int32_t r, char* buf,
                                 size_t cap)
{
	if (ctx->has_timing_restart)
	{
		snprintf(buf, cap, "the file's timing starts again at %.1f seconds, which a copy cannot keep",
		         ctx->timing_restarts_at);
		return;
	}

	char err[AV_ERROR_MAX_STRING_SIZE];
	ffmpeg_error_text(r, err, sizeof err);
	snprintf(buf, cap, "a %s packet (pts %" PRId64 ", dts %" PRId64 ") could not be written: %s", kind, pts, dts, err);
}

static int32_t remux_write_packet(remux_ctx* ctx, AVPacket* pkt)
{
	const AVFormatContext* ic = ctx->in.fc;
	AVFormatContext* oc = ctx->out.oc;
	const int32_t index = pkt->stream_index;
	const AVStream* st = ic->streams[index];
	const int32_t out_idx = *(const int32_t*)df_array_at(&ctx->mapping, (size_t)index);
	AVStream* os = oc->streams[out_idx];

	const int64_t at = is_attached_picture(st) ? AV_NOPTS_VALUE : packet_time(pkt, st->time_base);
	const int64_t dur_av = to_av_time(pkt->duration, st->time_base);
	const int64_t until = at == AV_NOPTS_VALUE ? at : at + (dur_av > 0 ? dur_av : 0);

	/* Cover art has no place on the timeline to move. */
	if (ctx->cut != 0 && !is_attached_picture(st))
	{
		const int64_t offset = av_rescale_q(ctx->cut, AV_TIME_BASE_Q, st->time_base);
		if (pkt->pts != AV_NOPTS_VALUE)
		{
			pkt->pts -= offset;
		}
		if (pkt->dts != AV_NOPTS_VALUE)
		{
			pkt->dts -= offset;
		}
	}

	if (st->codecpar->codec_id == AV_CODEC_ID_FLAC && dd_string_eq(ctx->muxer, df_cs("flac")) && pkt->duration > 0)
	{
		int64_t* samples = (int64_t*)df_array_at(&ctx->flac_samples, (size_t)index);
		const AVRational sr_tb = {1, st->codecpar->sample_rate > 1 ? st->codecpar->sample_rate : 1};
		*samples += av_rescale_q(pkt->duration, st->time_base, sr_tb);

		uint8_t info[DF_FLAC_STREAMINFO_SIZE];
		if (make_flac_streaminfo(st->codecpar, *samples, info))
		{
			uint8_t* side = av_packet_new_side_data(pkt, AV_PKT_DATA_NEW_EXTRADATA, sizeof info);
			if (side != NULL)
			{
				memcpy(side, info, sizeof info);
			}
		}
	}

	av_packet_rescale_ts(pkt, st->time_base, os->time_base);
	pkt->stream_index = os->index;
	pkt->pos = -1;

	/* Some files repeat a decode time - sound in an AVI that has no parser is timed by counting blocks -
	   and a muxer refuses one that goes back. Moved on by one, as FFmpeg's own copy does. */
	int64_t* previous = (int64_t*)df_array_at(&ctx->last_dts, (size_t)os->index);

	/* A damaged file can decode a frame after showing it, which no muxer takes. A repairing copy times it between
	   its neighbours, as FFmpeg's own copy does. */
	if (ctx->edits->repair && pkt->dts != AV_NOPTS_VALUE && pkt->pts != AV_NOPTS_VALUE && pkt->dts > pkt->pts)
	{
		const int64_t next = *previous != AV_NOPTS_VALUE ? *previous + 1 : pkt->pts;
		int64_t lo = pkt->pts < pkt->dts ? pkt->pts : pkt->dts;
		if (next < lo)
		{
			lo = next;
		}
		int64_t hi = pkt->pts > pkt->dts ? pkt->pts : pkt->dts;
		if (next > hi)
		{
			hi = next;
		}
		const int64_t mid = pkt->pts + pkt->dts + next - lo - hi;
		pkt->pts = mid;
		pkt->dts = mid;
	}

	if (pkt->dts != AV_NOPTS_VALUE && *previous != AV_NOPTS_VALUE)
	{
		const int64_t least = *previous + (ctx->strict_dts ? 1 : 0);

		if (pkt->dts < least)
		{
			/* Back by more than a second is not a repeated time but the timing starting again - a transport
			   stream's recording, clips joined end to end - and moving each packet on by one would squeeze all
			   that follows into a fraction of a second. The packet is refused instead, so a copy never replaces
			   a file with that, and a repairing one leaves out what it cannot time. */
			if (least - pkt->dts > av_rescale_q(AV_TIME_BASE, AV_TIME_BASE_Q, os->time_base))
			{
				if (!ctx->has_timing_restart)
				{
					ctx->has_timing_restart = true;
					if (ctx->copied_to == AV_NOPTS_VALUE)
					{
						ctx->timing_restarts_at = 0.0;
					}
					else
					{
						const double sec = (double)(ctx->copied_to - ctx->origin) / (double)AV_TIME_BASE;
						ctx->timing_restarts_at = sec > 0.0 ? sec : 0.0;
					}
				}
				return AVERROR(ERANGE);
			}

			if (pkt->pts != AV_NOPTS_VALUE && pkt->pts >= pkt->dts && least > pkt->pts)
			{
				pkt->pts = least;
			}
			pkt->dts = least;
		}
	}

	if (pkt->dts != AV_NOPTS_VALUE)
	{
		*previous = pkt->dts;
	}

	const int32_t written = av_interleaved_write_frame(oc, pkt);
	if (written >= 0)
	{
		if (!is_attached_picture(st))
		{
			ctx->packets_written += 1;
		}
		ctx->refused_in_a_row = 0;
		if (until != AV_NOPTS_VALUE && (ctx->copied_to == AV_NOPTS_VALUE || until > ctx->copied_to))
		{
			ctx->copied_to = until;
		}
	}
	return written;
}

static bool remux_leaves_out_refused(remux_ctx* ctx)
{
	enum
	{
		MOST_REFUSED_IN_A_ROW = 256
	};
	if (!ctx->edits->repair || ctx->out.failed || ++ctx->refused_in_a_row > MOST_REFUSED_IN_A_ROW)
	{
		return false;
	}
	ctx->result.repairs.skipped += 1;
	return true;
}

static bool remux_past_end(remux_ctx* ctx, AVPacket* pkt)
{
	const int32_t index = pkt->stream_index;
	uint8_t* fin = (uint8_t*)df_array_at(&ctx->finished, (size_t)index);
	if (*fin != 0)
	{
		return true;
	}
	if (!ctx->has_end)
	{
		return false;
	}

	const AVStream* st = ctx->in.fc->streams[index];
	const enum AVMediaType type = st->codecpar->codec_type;
	const int64_t decoded_at = to_av_time(pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts, st->time_base);
	const int64_t shown_at = packet_time(pkt, st->time_base);
	const int64_t at = type == AVMEDIA_TYPE_VIDEO ? decoded_at : shown_at;

	if (at != AV_NOPTS_VALUE && at >= ctx->end)
	{
		*fin = 1;
		if (remux_is_timeline_stream(ctx->in.fc, (uint32_t)index))
		{
			ctx->streams_left -= 1;
		}
		return true;
	}

	if (type == AVMEDIA_TYPE_SUBTITLE && shown_at != AV_NOPTS_VALUE && pkt->duration > 0)
	{
		const int64_t until = shown_at + to_av_time(pkt->duration, st->time_base);
		if (until > ctx->end)
		{
			pkt->duration = av_rescale_q(ctx->end - shown_at, AV_TIME_BASE_Q, st->time_base);
		}
	}

	return false;
}

static bool remux_before_its_key(remux_ctx* ctx, const AVPacket* pkt)
{
	const int32_t index = pkt->stream_index;
	uint8_t* awaits = (uint8_t*)df_array_at(&ctx->awaits_key, (size_t)index);
	if (*awaits == 0)
	{
		return false;
	}

	const int64_t t = packet_time(pkt, ctx->in.fc->streams[index]->time_base);
	if ((pkt->flags & AV_PKT_FLAG_KEY) == 0 || t == AV_NOPTS_VALUE || t < ctx->cut)
	{
		return true;
	}

	*awaits = 0;
	return false;
}

static bool remux_resize_stream_arrays(remux_ctx* ctx, uint32_t nb_streams)
{
	const size_t prev = ctx->mapping.count;
	if (df_array_reserve(&ctx->mapping, nb_streams) != DD_OK ||
	    df_array_reserve(&ctx->flac_samples, nb_streams) != DD_OK ||
	    df_array_reserve(&ctx->finished, nb_streams) != DD_OK ||
	    df_array_reserve(&ctx->awaits_key, nb_streams) != DD_OK || df_array_reserve(&ctx->goes_on, nb_streams) != DD_OK)
	{
		return false;
	}
	ctx->mapping.count = nb_streams;
	ctx->flac_samples.count = nb_streams;
	ctx->finished.count = nb_streams;
	ctx->awaits_key.count = nb_streams;
	ctx->goes_on.count = nb_streams;
	for (size_t i = prev; i < nb_streams; ++i)
	{
		*(int32_t*)df_array_at(&ctx->mapping, i) = -1;
		*(int64_t*)df_array_at(&ctx->flac_samples, i) = 0;
		*(uint8_t*)df_array_at(&ctx->finished, i) = 0;
		*(uint8_t*)df_array_at(&ctx->awaits_key, i) = 0;
		*(uint8_t*)df_array_at(&ctx->goes_on, i) = 0;
	}
	return true;
}

static void remux_run(remux_ctx* ctx, dd_string source, dd_string destination, const df_cancel* cancel,
                      uint32_t cancel_gen)
{
	ctx->muxer = df_av_edit_muxer(sys_path_extension(destination));
	if (ctx->muxer.len == 0)
	{
		remux_fail(ctx, "Edit does not write this format");
		return;
	}

	/* A copy into another container than its source's, an MP4 from anything else. */
	const bool converts = !dd_string_eq(ctx->muxer, df_av_edit_muxer(sys_path_extension(source)));

	if (!remux_source_open(&ctx->in, source, cancel, cancel_gen))
	{
		if (!remux_source_should_stop(&ctx->in))
		{
			remux_fail(ctx, "the file could not be read");
		}
		else
		{
			ctx->result.status = DF_AV_REMUX_CANCELLED;
		}
		return;
	}

	if (!remux_destination_create(&ctx->out, destination, ctx->muxer))
	{
		remux_fail(ctx, "the copy could not be created");
		return;
	}

	AVFormatContext* ic = ctx->in.fc;
	AVFormatContext* oc = ctx->out.oc;

	if (!remux_resize_stream_arrays(ctx, ic->nb_streams))
	{
		remux_fail(ctx, "out of memory");
		return;
	}

	ctx->key_stream = -1;
	int32_t first_audio = -1;

	for (uint32_t i = 0; i < ic->nb_streams; ++i)
	{
		const AVStream* st = ic->streams[i];
		const enum AVMediaType type = st->codecpar->codec_type;

		if (ctx->edits->remove_audio && type == AVMEDIA_TYPE_AUDIO)
		{
			continue;
		}
		if (!muxer_keeps(oc->oformat, ctx->muxer, st, ic->metadata))
		{
			continue;
		}

		AVStream* os = avformat_new_stream(oc, NULL);
		if (os == NULL || avcodec_parameters_copy(os->codecpar, st->codecpar) < 0)
		{
			remux_fail(ctx, "a stream could not be copied");
			return;
		}

		os->codecpar->codec_tag = keeps_codec_tag(oc->oformat, st->codecpar) ? st->codecpar->codec_tag : 0;
		av_dict_copy(&os->metadata, st->metadata, 0);
		os->disposition = st->disposition;
		os->time_base = st->time_base;
		os->avg_frame_rate = st->avg_frame_rate;
		os->r_frame_rate = st->r_frame_rate;

		/* A pasp box reaches the demuxed stream alone, while the MP4 muxer writes one from the codec parameters, so the
		   copy is given the aspect on both, the container's first, as FFmpeg's own stream copy does. */
		const AVRational aspect = st->sample_aspect_ratio.num != 0 ? st->sample_aspect_ratio
		                                                           : st->codecpar->sample_aspect_ratio;
		os->sample_aspect_ratio = aspect;
		if (type == AVMEDIA_TYPE_VIDEO)
		{
			os->codecpar->sample_aspect_ratio = aspect;
		}
		*(int32_t*)df_array_at(&ctx->mapping, i) = os->index;

		/* Matroska's demuxer gives an attached image as a cover, which its muxer would write as a picture track one
		   frame long. It is written back as the attachment it was, under its own name. */
		if (is_attached_picture(st) && dd_string_eq(ctx->muxer, df_cs("matroska")) && !as_matroska_attachment(os, st))
		{
			remux_fail(ctx, "the cover art could not be copied");
			return;
		}

		if (is_attached_picture(st))
		{
			continue;
		}

		if (type == AVMEDIA_TYPE_VIDEO)
		{
			if (ctx->key_stream < 0)
			{
				ctx->key_stream = (int32_t)i;
			}
			if (df_av_edits_is_turned(ctx->edits) && turns_in_muxer(ctx->muxer) &&
			    !set_display_matrix(os, turned_display_matrix(st, ctx->edits->quarter_turns)))
			{
				remux_fail(ctx, "the turn could not be set");
				return;
			}
		}
		else if (type == AVMEDIA_TYPE_AUDIO && first_audio < 0)
		{
			first_audio = (int32_t)i;
		}
	}

	if (ctx->key_stream < 0)
	{
		ctx->key_stream = first_audio;
	}
	if (ctx->key_stream < 0)
	{
		remux_fail(ctx, "the file has no picture or sound the copy can keep");
		return;
	}

	/* The container's own tags. An ISO file's brands describe the file it came from, and the muxer
	   writes its own; QuickTime's metadata keys - where a phone keeps the place, the camera and a Live
	   Photo's pairing - are only kept by writing every tag as a key. */
	av_dict_copy(&oc->metadata, ic->metadata, 0);

	if (is_iso_media_muxer(ctx->muxer))
	{
		static const char* const iso_keys[3] = {"major_brand", "minor_version", "compatible_brands"};
		for (size_t ki = 0; ki < 3; ++ki)
		{
			av_dict_set(&oc->metadata, iso_keys[ki], NULL, 0);
		}

		if (writes_quicktime_keys(ctx->muxer, ic->metadata))
		{
			av_dict_set(&ctx->options, "movflags", "+use_metadata_tags", 0);
		}
	}
	else if (dd_string_eq(ctx->muxer, df_cs("mpegts")))
	{
		/* AVCHD and Blu-ray streams carry a timestamp before each packet; a plain .ts does not. */
		const dd_string ext = sys_path_extension(destination);
		if (is_extension_eq(ext, df_cs("m2ts")) || is_extension_eq(ext, df_cs("mts")))
		{
			av_dict_set(&ctx->options, "mpegts_m2ts_mode", "1", 0);
		}
	}
	else if (dd_string_eq(ctx->muxer, df_cs("mp3")))
	{
		/* The version Windows and most players read. */
		av_dict_set(&ctx->options, "id3v2_version", "3", 0);
	}
	else if (dd_string_eq(ctx->muxer, df_cs("wav")))
	{
		if (av_dict_get(oc->metadata, "time_reference", NULL, 0) != NULL ||
		    av_dict_get(oc->metadata, "originator", NULL, 0) != NULL)
		{
			av_dict_set(&ctx->options, "write_bext", "1", 0);
		}
	}

	/* Where the copy starts, on the source's timeline. */
	ctx->origin = presentation_origin(ic);
	const bool trims_start = ctx->edits->start > 0.0;
	ctx->start = ctx->origin + llround(ctx->edits->start * (double)AV_TIME_BASE);
	ctx->end = ctx->edits->end > 0.0 ? ctx->origin + llround(ctx->edits->end * (double)AV_TIME_BASE) : INT64_MAX;
	ctx->has_end = ctx->end != INT64_MAX;

	if (trims_start)
	{
		int64_t key_time = 0;

		if (!read_from_key_frame(ic, ctx->key_stream, ctx->start, &ctx->mapping, &ctx->in, &ctx->pending, &key_time))
		{
			if (remux_source_should_stop(&ctx->in))
			{
				ctx->result.status = DF_AV_REMUX_CANCELLED;
				return;
			}
			remux_fail(ctx, "no key frame was found before the start");
			return;
		}

		/* A demuxer that finds streams as it reads - a program stream's subtitles - may have added some while the
		   start was found. The copy keeps only the streams it mapped before; every pass below reads the mapping
		   for each stream there is now. */
		if (!remux_resize_stream_arrays(ctx, ic->nb_streams))
		{
			remux_fail(ctx, "out of memory");
			return;
		}

		/* An edit list starts playing at the start itself, on the frame shown there; any other container plays
		   what it holds, from the key frame. */
		ctx->cut = is_iso_media_muxer(ctx->muxer) ? nearest_frame_time(ic, ctx->key_stream, &ctx->pending, ctx->start)
		                                          : key_time;

		const double copied_from = (double)(ctx->cut - ctx->origin) / (double)AV_TIME_BASE;
		advance_timecode(&oc->metadata, ic->streams[ctx->key_stream]->avg_frame_rate, copied_from);

		for (uint32_t i = 0; i < ic->nb_streams; ++i)
		{
			const int32_t mapped = *(const int32_t*)df_array_at(&ctx->mapping, i);
			if (mapped < 0)
			{
				continue;
			}
			const AVStream* st = ic->streams[i];
			const AVRational rate = st->avg_frame_rate.num > 0 ? st->avg_frame_rate : st->r_frame_rate;
			advance_timecode(&oc->streams[mapped]->metadata, rate, copied_from);
		}
	}
	else if (converts)
	{
		/* A copy into another container starts where the source's timeline does. A transport or program stream
		   seldom starts at zero, and an MP4 would hold that long a gap before its first frame. */
		ctx->cut = ctx->origin;
	}

	/* Chapters inside what is kept, moved with it. */
	for (uint32_t i = 0; i < ic->nb_chapters; ++i)
	{
		const AVChapter* ch = ic->chapters[i];
		const int64_t ch_start = to_av_time(ch->start, ch->time_base);
		const int64_t ch_end = to_av_time(ch->end, ch->time_base);
		if (ch_end <= ctx->cut || ch_start >= ctx->end)
		{
			continue;
		}

		AVChapter* copy = (AVChapter*)av_mallocz(sizeof(AVChapter));
		if (copy == NULL)
		{
			remux_fail(ctx, "a chapter could not be copied");
			return;
		}

		copy->id = ch->id;
		copy->time_base = AV_TIME_BASE_Q;
		copy->start = (ch_start > ctx->cut ? ch_start : ctx->cut) - ctx->cut;
		copy->end = (ch_end < ctx->end ? ch_end : ctx->end) - ctx->cut;
		av_dict_copy(&copy->metadata, ch->metadata, 0);

		AVChapter** chapters = (AVChapter**)av_realloc_array(oc->chapters, oc->nb_chapters + 1, sizeof(*oc->chapters));
		if (chapters == NULL)
		{
			av_dict_free(&copy->metadata);
			av_free(copy);
			remux_fail(ctx, "a chapter could not be copied");
			return;
		}

		oc->chapters = chapters;
		oc->chapters[oc->nb_chapters++] = copy;
	}

	const int32_t hdr_res = avformat_write_header(oc, &ctx->options);
	if (hdr_res < 0)
	{
		char err[AV_ERROR_MAX_STRING_SIZE];
		char msg[DF_LINE_CAP];
		ffmpeg_error_text(hdr_res, err, sizeof err);
		snprintf(msg, sizeof msg, "the copy's header could not be written: %s", err);
		remux_fail(ctx, msg);
		return;
	}

	if (df_array_reserve(&ctx->last_dts, oc->nb_streams) != DD_OK)
	{
		remux_fail(ctx, "out of memory");
		return;
	}
	ctx->last_dts.count = oc->nb_streams;
	for (uint32_t i = 0; i < oc->nb_streams; ++i)
	{
		*(int64_t*)df_array_at(&ctx->last_dts, i) = AV_NOPTS_VALUE;
	}

	ctx->strict_dts = (oc->oformat->flags & AVFMT_TS_NONSTRICT) == 0;
	ctx->copied_to = AV_NOPTS_VALUE;

	/* Cover art is one packet, sent before the rest, as the formats that hold it read it first. An attachment's
	   bytes went with its stream. */
	for (uint32_t i = 0; i < ic->nb_streams; ++i)
	{
		const AVStream* st = ic->streams[i];
		const int32_t mapped = *(const int32_t*)df_array_at(&ctx->mapping, i);
		if (mapped < 0 || !is_attached_picture(st) || st->attached_pic.size <= 0)
		{
			continue;
		}
		if (oc->streams[mapped]->codecpar->codec_type == AVMEDIA_TYPE_ATTACHMENT)
		{
			continue;
		}

		AVPacket* pkt = av_packet_alloc();
		if (pkt == NULL || av_packet_ref(pkt, &st->attached_pic) < 0)
		{
			av_packet_free(&pkt);
			remux_fail(ctx, "the cover art could not be copied");
			return;
		}
		pkt->stream_index = (int)i;
		const int32_t r = remux_write_packet(ctx, pkt);
		av_packet_free(&pkt);
		if (r < 0)
		{
			char err[AV_ERROR_MAX_STRING_SIZE];
			char msg[DF_LINE_CAP];
			ffmpeg_error_text(r, err, sizeof err);
			snprintf(msg, sizeof msg, "the cover art could not be written: %s", err);
			remux_fail(ctx, msg);
			return;
		}
	}

	for (uint32_t i = 0; i < ic->nb_streams; ++i)
	{
		if (*(const int32_t*)df_array_at(&ctx->mapping, i) >= 0 && remux_is_timeline_stream(ic, i))
		{
			ctx->streams_left += 1;
		}
	}

	/* Another picture stream is decoded from key frames of its own. Where an edit list hides what comes before the
	   start, one that goes on past the cut keeps its frames from its own key frame, as the key stream does;
	   elsewhere, or where it ends before the cut, it starts at its first key frame from the cut on, rather than with
	   frames nothing decodes or that would play before the start. */
	if (trims_start)
	{
		for (size_t pi = 0; pi < ctx->pending.count; ++pi)
		{
			const AVPacket* pkt = *(const AVPacket* const*)df_array_at(&ctx->pending, pi);
			const int32_t index = pkt->stream_index;
			if (!is_other_picture(ic, &ctx->mapping, index, ctx->key_stream))
			{
				continue;
			}
			const AVStream* st = ic->streams[index];
			const int64_t t = packet_time(pkt, st->time_base);
			const int64_t dur_av = to_av_time(pkt->duration, st->time_base);
			const int64_t duration = dur_av > 0 ? dur_av : 0;
			if (t != AV_NOPTS_VALUE && (duration > 0 ? t + duration : t + 1) > ctx->cut)
			{
				*(uint8_t*)df_array_at(&ctx->goes_on, (size_t)index) = 1;
			}
		}

		for (uint32_t i = 0; i < ic->nb_streams; ++i)
		{
			const uint8_t on = *(const uint8_t*)df_array_at(&ctx->goes_on, i);
			const bool other = is_other_picture(ic, &ctx->mapping, (int32_t)i, ctx->key_stream);
			*(uint8_t*)df_array_at(&ctx->awaits_key, i) = (other && !(is_iso_media_muxer(ctx->muxer) && on != 0)) ? 1
			                                                                                                      : 0;
		}
	}

	/* What was read finding the start: the key stream from its key frame, another picture stream from its own,
	   everything else from the cut, and a subtitle that began before it shown from it. */
	for (size_t pi = 0; pi < ctx->pending.count; ++pi)
	{
		AVPacket* pkt = *(AVPacket**)df_array_at(&ctx->pending, pi);
		const int32_t index = pkt->stream_index;
		const AVStream* st = ic->streams[index];
		const int64_t t = packet_time(pkt, st->time_base);

		if (is_other_picture(ic, &ctx->mapping, index, ctx->key_stream))
		{
			if (remux_before_its_key(ctx, pkt))
			{
				continue;
			}
		}
		else if (index != ctx->key_stream && t != AV_NOPTS_VALUE)
		{
			const int64_t dur_av = to_av_time(pkt->duration, st->time_base);
			const int64_t duration = dur_av > 0 ? dur_av : 0;
			const int64_t ends = duration > 0 ? t + duration : t + 1;
			if (ends <= ctx->cut)
			{
				continue;
			}

			if (st->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE && t < ctx->cut)
			{
				pkt->pts = av_rescale_q(ctx->cut, AV_TIME_BASE_Q, st->time_base);
				pkt->dts = pkt->pts;
				pkt->duration = av_rescale_q(ends - ctx->cut, AV_TIME_BASE_Q, st->time_base);
			}
		}

		if (remux_past_end(ctx, pkt))
		{
			continue;
		}

		const int64_t pts = pkt->pts;
		const int64_t dts = pkt->dts;

		const int32_t r = remux_write_packet(ctx, pkt);
		if (r < 0 && !remux_leaves_out_refused(ctx))
		{
			char msg[DF_LINE_CAP];
			remux_format_refusal(ctx, remux_media_kind(st), pts, dts, r, msg, sizeof msg);
			remux_fail(ctx, msg);
			return;
		}
	}

	free_packet_array(&ctx->pending);

	/* Then the rest, to the end. A repairing copy reads on past a damaged part as far as the demuxer finds its way,
	   which costs a failed read for each packet lost; a run longer than seconds of them, with nothing read between, is
	   where the file can be read no further. */
	enum
	{
		MOST_FAILED_READS = 1000
	};
	int32_t failed_reads = 0;
	bool read_to_end = true;

	while (!ctx->has_end || ctx->streams_left > 0)
	{
		if (remux_source_should_stop(&ctx->in))
		{
			ctx->result.status = DF_AV_REMUX_CANCELLED;
			return;
		}

		AVPacket* pkt = av_packet_alloc();
		if (pkt == NULL)
		{
			remux_fail(ctx, "out of memory");
			return;
		}

		const int r = av_read_frame(ic, pkt);
		if (r == AVERROR_EOF)
		{
			av_packet_free(&pkt);
			/* Damage that ran to the end of the file. */
			if (failed_reads > 0)
			{
				read_to_end = false;
			}
			break;
		}

		if (r < 0)
		{
			av_packet_free(&pkt);
			if (remux_source_should_stop(&ctx->in))
			{
				ctx->result.status = DF_AV_REMUX_CANCELLED;
				return;
			}

			if (!ctx->edits->repair)
			{
				char err[AV_ERROR_MAX_STRING_SIZE];
				char msg[DF_LINE_CAP];
				ffmpeg_error_text(r, err, sizeof err);
				snprintf(msg, sizeof msg, "the file could not be read: %s", err);
				remux_fail(ctx, msg);
				return;
			}

			if (++failed_reads >= MOST_FAILED_READS)
			{
				read_to_end = false;
				break;
			}

			/* A failed read leaves the reader at its end; the demuxer moves on from the next part it can find. */
			remux_source_clear_error(&ctx->in);
			continue;
		}

		if (failed_reads > 0)
		{
			ctx->result.repairs.skipped += 1;
			failed_reads = 0;
		}

		const int32_t index = pkt->stream_index;
		if (index < 0 || (size_t)index >= ctx->mapping.count ||
		    *(const int32_t*)df_array_at(&ctx->mapping, (size_t)index) < 0)
		{
			av_packet_free(&pkt);
			continue;
		}

		const AVStream* st = ic->streams[index];
		if (is_attached_picture(st) || remux_past_end(ctx, pkt) || remux_before_its_key(ctx, pkt))
		{
			av_packet_free(&pkt);
			continue;
		}

		const int64_t pts = pkt->pts;
		const int64_t dts = pkt->dts;

		const int32_t w = remux_write_packet(ctx, pkt);
		av_packet_free(&pkt);
		if (w < 0 && !remux_leaves_out_refused(ctx))
		{
			char msg[DF_LINE_CAP];
			remux_format_refusal(ctx, remux_media_kind(st), pts, dts, w, msg, sizeof msg);
			remux_fail(ctx, msg);
			return;
		}
	}

	/* The demuxer takes a failed read for the end of the file, so what it wrote stops short of the source's. A
	   repairing copy says where it ends, unless that read was one it read on past. */
	if (ctx->in.failed)
	{
		if (!ctx->edits->repair)
		{
			remux_fail(ctx, "the file could not be read to its end");
			return;
		}
		if (ctx->result.repairs.skipped == 0)
		{
			read_to_end = false;
		}
	}

	if (ctx->edits->repair && ctx->packets_written == 0)
	{
		remux_fail(ctx, "nothing in the file could be read");
		return;
	}

	if (!read_to_end)
	{
		if (ctx->copied_to != AV_NOPTS_VALUE)
		{
			const double sec = (double)(ctx->copied_to - ctx->origin) / (double)AV_TIME_BASE;
			ctx->result.repairs.ended_at = sec > 0.0 ? sec : 0.0;
		}
		else
		{
			ctx->result.repairs.ended_at = 0.0;
		}
	}

	const int trailer_res = av_write_trailer(oc);
	if (trailer_res < 0)
	{
		char err[AV_ERROR_MAX_STRING_SIZE];
		char msg[DF_LINE_CAP];
		ffmpeg_error_text(trailer_res, err, sizeof err);
		snprintf(msg, sizeof msg, "the copy could not be finished: %s", err);
		remux_fail(ctx, msg);
		return;
	}

	if (!remux_destination_finish(&ctx->out))
	{
		remux_fail(ctx, "the copy could not be written to disk");
		return;
	}

	ctx->result.status = DF_AV_REMUX_DONE;
}

df_av_remux_result df_av_remux(dd_string source, dd_string destination, const df_av_edits* edits,
                               const df_cancel* cancel, uint32_t cancel_gen)
{
	remux_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.edits = edits;
	ctx.result.status = DF_AV_REMUX_FAILED;
	ctx.result.repairs.ended_at = -1.0;

	df_array_init(&ctx.mapping, sizeof(int32_t));
	df_array_init(&ctx.pending, sizeof(AVPacket*));
	df_array_init(&ctx.flac_samples, sizeof(int64_t));
	df_array_init(&ctx.last_dts, sizeof(int64_t));
	df_array_init(&ctx.finished, sizeof(uint8_t));
	df_array_init(&ctx.awaits_key, sizeof(uint8_t));
	df_array_init(&ctx.goes_on, sizeof(uint8_t));

	if (edits != NULL)
	{
		remux_run(&ctx, source, destination, cancel, cancel_gen);
	}
	else
	{
		remux_fail(&ctx, "invalid arguments");
	}

	free_packet_array(&ctx.pending);
	df_array_free(&ctx.pending);
	df_array_free(&ctx.mapping);
	df_array_free(&ctx.flac_samples);
	df_array_free(&ctx.last_dts);
	df_array_free(&ctx.finished);
	df_array_free(&ctx.awaits_key);
	df_array_free(&ctx.goes_on);
	av_dict_free(&ctx.options);
	remux_destination_close(&ctx.out);
	remux_source_close(&ctx.in);
	return ctx.result;
}

/* ---- ISO BMFF index-first (moov before mdat) ----------------------------------------------------------------- */

static uint32_t iso_box_type(const char name[4])
{
	return ((uint32_t)(uint8_t)name[0] << 24) | ((uint32_t)(uint8_t)name[1] << 16) | ((uint32_t)(uint8_t)name[2] << 8) |
	       (uint32_t)(uint8_t)name[3];
}

typedef struct iso_box
{
	uint32_t type;
	uint64_t start;
	uint64_t size;
	uint64_t header;
} iso_box;

static bool iso_read_box_file(const sys_file* f, uint64_t pos, uint64_t size, iso_box* out)
{
	uint8_t h[16];
	size_t got = 0;
	if (size - pos < 8 || sys_file_read_at(f, pos, dd_slice_u8_make(h, 8), &got, NULL) != DD_OK || got != 8)
	{
		return false;
	}

	iso_box b = {AV_RB32(h + 4), pos, AV_RB32(h), 8};
	if (b.size == 1)
	{
		if (size - pos < 16 || sys_file_read_at(f, pos + 8, dd_slice_u8_make(h + 8, 8), &got, NULL) != DD_OK ||
		    got != 8)
		{
			return false;
		}
		b.size = AV_RB64(h + 8);
		b.header = 16;
	}
	else if (b.size == 0)
	{
		b.size = size - pos;
	}

	if (b.size < b.header || b.size > size - pos)
	{
		return false;
	}
	*out = b;
	return true;
}

static bool iso_read_box_mem(dd_view_u8 data, uint64_t pos, iso_box* out)
{
	if (data.len - pos < 8)
	{
		return false;
	}
	const uint8_t* h = data.p + pos;
	iso_box b = {AV_RB32(h + 4), pos, AV_RB32(h), 8};

	if (b.size == 1)
	{
		if (data.len - pos < 16)
		{
			return false;
		}
		b.size = AV_RB64(h + 8);
		b.header = 16;
	}
	else if (b.size == 0)
	{
		b.size = data.len - pos;
	}

	if (b.size < b.header || b.size > data.len - pos)
	{
		return false;
	}
	*out = b;
	return true;
}

typedef struct iso_layout
{
	bool has_moov;
	bool has_mdat;
	iso_box moov;
	iso_box mdat;
} iso_layout;

static iso_layout read_iso_layout(const sys_file* f)
{
	iso_layout layout;
	memset(&layout, 0, sizeof layout);

	uint64_t size = 0;
	if (sys_file_size(f, &size, NULL) != DD_OK)
	{
		return layout;
	}

	const uint32_t moov_type = iso_box_type("moov");
	const uint32_t mdat_type = iso_box_type("mdat");

	for (uint64_t pos = 0; pos < size;)
	{
		iso_box b;
		if (!iso_read_box_file(f, pos, size, &b))
		{
			break;
		}

		if (b.type == moov_type && !layout.has_moov)
		{
			layout.has_moov = true;
			layout.moov = b;
		}
		if (b.type == mdat_type && !layout.has_mdat)
		{
			layout.has_mdat = true;
			layout.mdat = b;
		}
		pos += b.size;
	}

	return layout;
}

/* Moves on by `shift` each chunk offset in a movie box's sample tables - where every track's media lies - that
   points into [from, to). False when one would no longer fit its field, the boxes do not add up, or the tables
   hold offsets of a kind this does not move. */
static bool shift_chunk_offsets(dd_slice_u8 boxes, uint64_t from, uint64_t to, uint64_t shift, int32_t depth)
{
	if (depth > 8)
	{
		return false;
	}

	const uint32_t trak_type = iso_box_type("trak");
	const uint32_t mdia_type = iso_box_type("mdia");
	const uint32_t minf_type = iso_box_type("minf");
	const uint32_t stbl_type = iso_box_type("stbl");
	const uint32_t saio_type = iso_box_type("saio");
	const uint32_t co64_type = iso_box_type("co64");
	const uint32_t stco_type = iso_box_type("stco");

	for (uint64_t pos = 0; pos < boxes.len;)
	{
		iso_box b;
		if (!iso_read_box_mem(dd_view_u8_make(boxes.p, boxes.len), pos, &b))
		{
			return false;
		}

		dd_slice_u8 body = dd_slice_u8_make(boxes.p + (size_t)(b.start + b.header), (size_t)(b.size - b.header));
		pos += b.size;

		if (b.type == trak_type || b.type == mdia_type || b.type == minf_type || b.type == stbl_type)
		{
			if (!shift_chunk_offsets(body, from, to, shift, depth + 1))
			{
				return false;
			}
			continue;
		}

		/* Encryption's sample offsets point into the media too. */
		if (b.type == saio_type)
		{
			return false;
		}

		const bool wide = b.type == co64_type;
		if (!wide && b.type != stco_type)
		{
			continue;
		}

		/* A version and flags, the number of chunks, then each chunk's offset. */
		const uint64_t entry = wide ? 8 : 4;
		if (body.len < 8)
		{
			return false;
		}
		const uint64_t count = AV_RB32(body.p + 4);
		if ((body.len - 8) / entry < count)
		{
			return false;
		}

		for (uint64_t i = 0; i < count; ++i)
		{
			uint8_t* p = body.p + 8 + i * entry;
			const uint64_t offset = wide ? AV_RB64(p) : (uint64_t)AV_RB32(p);
			if (offset < from || offset >= to)
			{
				continue;
			}

			const uint64_t moved = offset + shift;
			if (!wide && moved > UINT32_MAX)
			{
				return false;
			}

			if (wide)
			{
				AV_WB64(p, moved);
			}
			else
			{
				AV_WB32(p, (uint32_t)moved);
			}
		}
	}

	return true;
}

bool df_av_index_first(dd_string path)
{
	if (!is_iso_media_muxer(df_av_edit_muxer(sys_path_extension(path))))
	{
		return false;
	}

	sys_file f;
	const sys_open_mode mode = {
		.access = SYS_ACCESS_READ,
		.disposition = SYS_OPEN_EXISTING,
		.share = SYS_SHARE_ALL,
		.sequential = false,
	};
	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return false;
	}

	const iso_layout layout = read_iso_layout(&f);
	sys_file_close(&f);
	return layout.has_moov && layout.has_mdat && layout.moov.start < layout.mdat.start;
}

static bool copy_file_range(const sys_file* in, uint64_t* out_pos, const sys_file* out, uint64_t from, uint64_t to,
                            dd_slice_u8 buffer, const df_cancel* cancel, uint32_t cancel_gen, bool* was_cancelled)
{
	while (from < to)
	{
		if (df_av_is_closing() || (cancel != NULL && df_cancelled(cancel, cancel_gen)))
		{
			*was_cancelled = true;
			return false;
		}

		const uint64_t rem = to - from;
		const size_t n = rem < buffer.len ? (size_t)rem : buffer.len;
		size_t got = 0;
		size_t written = 0;
		if (sys_file_read_at(in, from, dd_slice_u8_make(buffer.p, n), &got, NULL) != DD_OK || got != n)
		{
			return false;
		}
		if (sys_file_write_at(out, *out_pos, dd_view_u8_make(buffer.p, n), &written, NULL) != DD_OK || written != n)
		{
			return false;
		}
		from += n;
		*out_pos += n;
	}
	return true;
}

df_av_index_move df_av_move_index_first(dd_string path, dd_string moved, const df_cancel* cancel, uint32_t cancel_gen)
{
	if (!is_iso_media_muxer(df_av_edit_muxer(sys_path_extension(path))))
	{
		return DF_AV_INDEX_UNCHANGED;
	}

	sys_file in;
	const sys_open_mode in_mode = {
		.access = SYS_ACCESS_READ,
		.disposition = SYS_OPEN_EXISTING,
		.share = SYS_SHARE_ALL,
		.sequential = false,
	};
	if (sys_file_open(path, in_mode, &in, NULL) != DD_OK)
	{
		return DF_AV_INDEX_FAILED;
	}

	const iso_layout layout = read_iso_layout(&in);
	if (!layout.has_moov || !layout.has_mdat || layout.moov.start < layout.mdat.start)
	{
		sys_file_close(&in);
		return DF_AV_INDEX_UNCHANGED;
	}

	/* A movie box is the file's index, not its media: one past this is not one to hold in memory. */
	const uint64_t largest_index = UINT64_C(256) * 1024 * 1024;
	if (layout.moov.size > largest_index)
	{
		sys_file_close(&in);
		return DF_AV_INDEX_UNCHANGED;
	}

	uint64_t in_size = 0;
	if (sys_file_size(&in, &in_size, NULL) != DD_OK)
	{
		sys_file_close(&in);
		return DF_AV_INDEX_FAILED;
	}

	const dd_allocator* alloc = df_alloc();
	const size_t index_size = (size_t)layout.moov.size;
	uint8_t* index = (uint8_t*)dd_alloc(alloc, index_size);
	if (index == NULL)
	{
		sys_file_close(&in);
		return DF_AV_INDEX_FAILED;
	}

	size_t index_got = 0;
	if (sys_file_read_at(&in, layout.moov.start, dd_slice_u8_make(index, index_size), &index_got, NULL) != DD_OK ||
	    index_got != index_size)
	{
		dd_free(alloc, index, index_size);
		sys_file_close(&in);
		return DF_AV_INDEX_FAILED;
	}

	/* The index goes in before the first media box, which moves everything from there to where the index was on by
	   its size. Nothing after where it was moves. */
	const uint64_t insert_at = layout.mdat.start;
	dd_slice_u8 boxes = dd_slice_u8_make(index + (size_t)layout.moov.header, index_size - (size_t)layout.moov.header);
	if (!shift_chunk_offsets(boxes, insert_at, layout.moov.start, layout.moov.size, 0))
	{
		dd_free(alloc, index, index_size);
		sys_file_close(&in);
		return DF_AV_INDEX_UNCHANGED;
	}

	sys_file out;
	const sys_open_mode out_mode = {
		.access = SYS_ACCESS_WRITE,
		.disposition = SYS_CREATE_ALWAYS,
		.share = SYS_SHARE_READ,
		.sequential = false,
	};
	if (sys_file_open(moved, out_mode, &out, NULL) != DD_OK)
	{
		dd_free(alloc, index, index_size);
		sys_file_close(&in);
		return DF_AV_INDEX_FAILED;
	}

	const size_t buf_size = 256 * 1024 * 16;
	uint8_t* buffer = (uint8_t*)dd_alloc(alloc, buf_size);
	if (buffer == NULL)
	{
		sys_file_close(&out);
		dd_free(alloc, index, index_size);
		sys_file_close(&in);
		return DF_AV_INDEX_FAILED;
	}

	bool was_cancelled = false;
	uint64_t out_pos = 0;
	size_t idx_written = 0;
	const dd_slice_u8 buf_slice = dd_slice_u8_make(buffer, buf_size);

	const bool ok = copy_file_range(&in, &out_pos, &out, 0, insert_at, buf_slice, cancel, cancel_gen, &was_cancelled) &&
	                sys_file_write_at(&out, out_pos, dd_view_u8_make(index, index_size), &idx_written, NULL) == DD_OK &&
	                idx_written == index_size;

	bool written = false;
	if (ok)
	{
		out_pos += idx_written;
		written = copy_file_range(&in, &out_pos, &out, insert_at, layout.moov.start, buf_slice, cancel, cancel_gen,
		                          &was_cancelled) &&
		          copy_file_range(&in, &out_pos, &out, layout.moov.start + layout.moov.size, in_size, buf_slice, cancel,
		                          cancel_gen, &was_cancelled) &&
		          sys_file_flush(&out, NULL) == DD_OK;
	}

	dd_free(alloc, buffer, buf_size);
	sys_file_close(&out);
	dd_free(alloc, index, index_size);
	sys_file_close(&in);

	if (was_cancelled)
	{
		return DF_AV_INDEX_CANCELLED;
	}
	return written ? DF_AV_INDEX_MOVED : DF_AV_INDEX_FAILED;
}
