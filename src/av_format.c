// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Media decoding through FFmpeg and the native tracker bridge. Provides metadata extraction
// for the files libfiles cannot describe, hardware acceleration support, subtitle stream and sidecar
// decoding, key-frame reading and decoding, and bounded audio peak/PCM extraction.

#include "av_format_internal.h"

#include "app.h"
#include "app_text.h"
#include "av_deinterlace.h"
#include "av_pcm.h"
#include "av_tracker.h"
#include "files.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/cpu.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libfiles/media.h"
#include "libfiles/types.h"
#include "metadata.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

enum
{
	DF_AV_IO_BUFFER_SIZE = 256 * 1024
};

/* ---- Test seams ---------------------------------------------------------------------------------------------- */

df_av_test_remux_read_fails_fn df_av_test_remux_read_fails = NULL;
void* df_av_test_remux_read_fails_ctx = NULL;

static df_av_test_audio_receive_status_fn g_test_audio_receive_status = NULL;
static void* g_test_audio_receive_status_ctx = NULL;

static df_av_test_read_frame_status_fn g_test_read_frame_status = NULL;
static void* g_test_read_frame_status_ctx = NULL;

static df_av_test_audio_pcm_frame_fn g_test_audio_pcm_frame = NULL;
static void* g_test_audio_pcm_frame_ctx = NULL;

void df_av_set_test_remux_read_fails(df_av_test_remux_read_fails_fn fn, void* ctx)
{
	df_av_test_remux_read_fails = fn;
	df_av_test_remux_read_fails_ctx = ctx;
}

void df_av_set_test_audio_receive_status(df_av_test_audio_receive_status_fn fn, void* ctx)
{
	g_test_audio_receive_status = fn;
	g_test_audio_receive_status_ctx = ctx;
}

void df_av_set_test_read_frame_status(df_av_test_read_frame_status_fn fn, void* ctx)
{
	g_test_read_frame_status = fn;
	g_test_read_frame_status_ctx = ctx;
}

void df_av_set_test_audio_pcm_frame(df_av_test_audio_pcm_frame_fn fn, void* ctx)
{
	g_test_audio_pcm_frame = fn;
	g_test_audio_pcm_frame_ctx = ctx;
}

bool df_av_is_closing(void)
{
	return df_app_is_closing();
}

/* ---- Logging & codec enumeration ----------------------------------------------------------------------------- */

static void av_log_cb(void* avcl, int level, const char* format, va_list arg_list)
{
	(void)avcl;
	(void)level;
	(void)format;
	(void)arg_list;
}

void df_av_initialise(void)
{
	av_log_set_level(AV_LOG_WARNING);
	av_log_set_callback(av_log_cb);
}

dd_status df_av_supported_codecs(df_array* out)
{
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	const AVCodec* codec = NULL;
	void* iter = NULL;

	while ((codec = av_codec_iterate(&iter)) != NULL)
	{
		if (!av_codec_is_decoder(codec))
		{
			continue;
		}

		df_av_codec_media_type media_type = DF_AV_CODEC_OTHER;
		switch ((int32_t)codec->type)
		{
		case AVMEDIA_TYPE_VIDEO: media_type = DF_AV_CODEC_VIDEO; break;
		case AVMEDIA_TYPE_AUDIO: media_type = DF_AV_CODEC_AUDIO; break;
		default: continue;
		}

		df_av_codec_doc* doc = (df_av_codec_doc*)df_array_push(out);
		if (doc == NULL)
		{
			return DD_NO_MEMORY;
		}
		doc->name = codec->name != NULL ? df_intern(df_cs(codec->name)) : df_string_empty();
		doc->long_name = codec->long_name != NULL ? df_intern(df_cs(codec->long_name)) : df_string_empty();
		doc->media_type = media_type;
	}

	return DD_OK;
}

/* ---- Time & string helpers ----------------------------------------------------------------------------------- */

double df_av_calc_duration_q(int64_t t, AVRational base, int64_t start)
{
	if (t == AV_NOPTS_VALUE)
	{
		t = 0;
	}
	if (start != AV_NOPTS_VALUE)
	{
		t -= start;
	}
	if (base.den == 0)
	{
		return 0.0;
	}
	/* Scale in double: a 64-bit timestamp times a large time-base numerator overflows. */
	return (double)t * (double)base.num / (double)base.den;
}

static double calc_duration_q(int64_t t, AVRational base, int64_t start)
{
	return df_av_calc_duration_q(t, base, start);
}

static double calc_duration_tb(int64_t t, int64_t start)
{
	if (t == AV_NOPTS_VALUE)
	{
		t = 0;
	}
	if (start != AV_NOPTS_VALUE)
	{
		t -= start;
	}
	return (double)t / (double)AV_TIME_BASE;
}

static int32_t hex_char_to_int(char byte)
{
	if (byte >= '0' && byte <= '9')
	{
		return byte - '0';
	}
	if (byte >= 'a' && byte <= 'f')
	{
		return byte - 'a' + 10;
	}
	if (byte >= 'A' && byte <= 'F')
	{
		return byte - 'A' + 10;
	}
	return 0;
}

static const df_bytes* unescape_xmp(const char* sz)
{
	if (sz == NULL)
	{
		return df_bytes_make(dd_view_u8_make(NULL, 0));
	}

	const size_t len = strlen(sz);
	df_array buf;
	df_array_init(&buf, 1);
	if (df_array_reserve(&buf, len) != DD_OK)
	{
		return NULL;
	}

	for (size_t i = 0; i < len; ++i)
	{
		uint8_t c = (uint8_t)sz[i];
		if (c == '\\' && i + 3 < len && sz[i + 1] == 'x')
		{
			c = (uint8_t)((hex_char_to_int(sz[i + 2]) << 4) | hex_char_to_int(sz[i + 3]));
			i += 3;
		}
		uint8_t* p = (uint8_t*)df_array_push(&buf);
		if (p == NULL)
		{
			df_array_free(&buf);
			return NULL;
		}
		*p = c;
	}

	const df_bytes* result = df_bytes_make(df_array_bytes(&buf));
	df_array_free(&buf);
	return result;
}

/* ---- Decode budgets & still-image probing -------------------------------------------------------------------- */

int64_t df_av_codec_working_bytes_per_pixel(enum AVCodecID codec_id)
{
	switch ((int32_t)codec_id)
	{
	case AV_CODEC_ID_MJPEG:
	case AV_CODEC_ID_MJPEGB:
	case AV_CODEC_ID_LJPEG:
		/* Progressive 4:4:4 JPEG/MJPEG can hold full sample planes plus coefficient and
		   non-zero-count arrays before the BGRA destination exists. Ten bytes per pixel is a
		   conservative admission bound for that finite working set. */
		return 10;
	default: return 4;
	}
}

int64_t df_av_codec_pixel_ceiling(enum AVCodecID codec_id)
{
	const int64_t max_bytes = df_render_max_decode_bytes();
	if (max_bytes <= 0)
	{
		return 0;
	}
	const int64_t px = max_bytes / df_av_codec_working_bytes_per_pixel(codec_id);
	return px > 1 ? px : 1;
}

static void set_probe_decode_ceiling(AVDictionary** opts, enum AVCodecID codec_id)
{
	const int64_t max_pixels = df_av_codec_pixel_ceiling(codec_id);
	if (max_pixels > 0)
	{
		av_dict_set_int(opts, "max_pixels", max_pixels, 0);
	}
}

AVDictionary** df_av_alloc_stream_probe_options(const AVFormatContext* fc)
{
	const int64_t max_bytes = df_render_max_decode_bytes();
	if (fc == NULL || fc->nb_streams == 0 || max_bytes <= 0)
	{
		return NULL;
	}

	AVDictionary** result = (AVDictionary**)av_calloc(fc->nb_streams, sizeof(AVDictionary*));
	if (result == NULL)
	{
		return NULL;
	}

	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		const AVStream* stream = fc->streams[i];
		if (stream != NULL && stream->codecpar != NULL)
		{
			set_probe_decode_ceiling(&result[i], stream->codecpar->codec_id);
		}
	}

	return result;
}

void df_av_free_stream_probe_options(AVDictionary*** opts, uint32_t count)
{
	if (opts == NULL || *opts == NULL)
	{
		return;
	}
	for (uint32_t i = 0; i < count; ++i)
	{
		av_dict_free(&(*opts)[i]);
	}
	av_freep((void*)opts);
}

bool df_av_reject_over_budget_codec_working(struct df_load_diagnostic* diagnostic, enum AVCodecID codec_id,
                                            ld_size source_dimensions, dd_string format)
{
	(void)format;
	const int64_t max_bytes = df_render_max_decode_bytes();
	const int64_t bytes = (int64_t)source_dimensions.width * (int64_t)source_dimensions.height *
	                      df_av_codec_working_bytes_per_pixel(codec_id);
	if (bytes <= max_bytes)
	{
		return false;
	}
	if (diagnostic != NULL)
	{
		/* Forwarded to df_reject_over_budget_source so diagnostic->source_dimensions / over_budget are set. */
		(void)df_reject_over_budget_source(diagnostic, source_dimensions, format, 4);
	}
	char msg[128];
	snprintf(msg, sizeof msg, "codec working storage %" PRId64 " bytes over %" PRId64 " budget", bytes, max_bytes);
	df_log(df_cs("av_format"), df_cs(msg));
	return true;
}

static bool frame_palette_uses_alpha(const AVFrame* frame)
{
	if (frame->data[0] == NULL || frame->data[1] == NULL || frame->width <= 0 || frame->height <= 0)
	{
		return false;
	}

	bool used[256];
	memset(used, 0, sizeof used);

	for (int32_t y = 0; y < frame->height; ++y)
	{
		const uint8_t* line = frame->data[0] + (ptrdiff_t)y * frame->linesize[0];
		for (int32_t x = 0; x < frame->width; ++x)
		{
			used[line[x]] = true;
		}
	}

	uint32_t palette[256];
	memcpy(palette, frame->data[1], sizeof palette);

	for (size_t index = 0; index < 256; ++index)
	{
		if (used[index] && ((palette[index] >> 24) & 0xffu) != 0xffu)
		{
			return true;
		}
	}

	return false;
}

static bool frame_packed_alpha_is_used(const AVFrame* frame, const AVPixFmtDescriptor* desc)
{
	if (desc->nb_components < 4 || frame->width <= 0 || frame->height <= 0)
	{
		return false;
	}

	const AVComponentDescriptor alpha = desc->comp[desc->nb_components - 1];
	if (alpha.depth != 8 || alpha.plane < 0 || alpha.plane >= 4 || frame->data[alpha.plane] == NULL)
	{
		return true;
	}

	bool all_zero = true;
	bool all_opaque = true;

	for (int32_t y = 0; y < frame->height; ++y)
	{
		const uint8_t* line = frame->data[alpha.plane] + (ptrdiff_t)y * frame->linesize[alpha.plane];
		for (int32_t x = 0; x < frame->width; ++x)
		{
			const uint8_t a = line[(size_t)x * (size_t)alpha.step + (size_t)alpha.offset];
			all_zero = all_zero && (a == 0);
			all_opaque = all_opaque && (a == 0xffu);
			if (!all_zero && !all_opaque)
			{
				return true;
			}
		}
	}

	return false;
}

bool df_av_frame_uses_alpha(const AVFrame* frame)
{
	const enum AVPixelFormat fmt = (enum AVPixelFormat)frame->format;
	const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(fmt);
	if (desc == NULL || (desc->flags & AV_PIX_FMT_FLAG_ALPHA) == 0)
	{
		return false;
	}
	if (fmt == AV_PIX_FMT_PAL8)
	{
		return frame_palette_uses_alpha(frame);
	}
	return frame_packed_alpha_is_used(frame, desc);
}

dd_string df_av_normalize_still_extension_hint(dd_string extension_hint, dd_slice_u8 out)
{
	if (extension_hint.len == 0 || extension_hint.p[0] == '.')
	{
		return df_text_copy(out, extension_hint);
	}
	dd_string dot = df_text_copy(out, df_cs("."));
	(void)dot;
	return df_text_append(out, extension_hint);
}

bool df_av_tga_declares_alpha(dd_view_u8 data, dd_string extension_hint)
{
	if (txt_icmp(extension_hint, df_cs(".tga")) != 0 || data.len < 18)
	{
		return true;
	}
	if (data.p[16] != 32)
	{
		return true;
	}
	return (data.p[17] & 0x0fu) != 0;
}

ld_size df_av_hinted_tga_dimensions(dd_view_u8 data, dd_string extension_hint)
{
	ld_size s = {0, 0};
	if (txt_icmp(extension_hint, df_cs(".tga")) != 0 || data.len < 18)
	{
		return s;
	}
	s.width = (int32_t)((uint32_t)data.p[12] | ((uint32_t)data.p[13] << 8));
	s.height = (int32_t)((uint32_t)data.p[14] | ((uint32_t)data.p[15] << 8));
	return s;
}

static ld_size hinted_bmp_dimensions(dd_view_u8 data, dd_string extension_hint)
{
	ld_size s = {0, 0};
	if (txt_icmp(extension_hint, df_cs(".bmp")) != 0 || data.len < 26 || data.p[0] != 'B' || data.p[1] != 'M')
	{
		return s;
	}
	const int32_t w = (int32_t)((uint32_t)data.p[18] | ((uint32_t)data.p[19] << 8) | ((uint32_t)data.p[20] << 16) |
	                            ((uint32_t)data.p[21] << 24));
	const int32_t h = (int32_t)((uint32_t)data.p[22] | ((uint32_t)data.p[23] << 8) | ((uint32_t)data.p[24] << 16) |
	                            ((uint32_t)data.p[25] << 24));
	s.width = w < 0 ? -w : w;
	s.height = h < 0 ? -h : h;
	return s;
}

bool df_av_reject_hinted_over_budget_still(struct df_load_diagnostic* diagnostic, dd_view_u8 data,
                                           dd_string extension_hint)
{
	const ld_size tga_dims = df_av_hinted_tga_dimensions(data, extension_hint);
	if (!ld_size_is_empty(tga_dims))
	{
		return df_reject_over_budget_source(diagnostic, tga_dims, df_cs("ffmpeg"), 4);
	}
	const ld_size bmp_dims = hinted_bmp_dimensions(data, extension_hint);
	if (!ld_size_is_empty(bmp_dims))
	{
		return df_reject_over_budget_source(diagnostic, bmp_dims, df_cs("ffmpeg"), 4);
	}
	return false;
}

/* ---- Display matrix & DV recording time -------------------------------------------------------------------- */

typedef struct df_display_turn
{
	double rotation;
	bool mirrored;
} df_display_turn;

static df_display_turn turn_from_display_matrix(const uint8_t* data, size_t size)
{
	df_display_turn result = {0.0, false};
	if (data == NULL || size < 9 * sizeof(int32_t))
	{
		return result;
	}

	int32_t matrix[9];
	memcpy(matrix, data, sizeof matrix);

	result.mirrored = ((double)matrix[0] * (double)matrix[4] - (double)matrix[1] * (double)matrix[3]) < 0.0;
	if (result.mirrored)
	{
		matrix[0] = matrix[0] == INT32_MIN ? INT32_MAX : -matrix[0];
		matrix[1] = matrix[1] == INT32_MIN ? INT32_MAX : -matrix[1];
	}

	const double theta = -av_display_rotation_get(matrix);
	result.rotation = theta - 360.0 * floor(theta / 360.0 + 0.9 / 360.0);
	return result;
}

static df_display_turn get_display_turn(const AVStream* st)
{
	const AVPacketSideData* side_data = av_packet_side_data_get(st->codecpar->coded_side_data,
	                                                            st->codecpar->nb_coded_side_data,
	                                                            AV_PKT_DATA_DISPLAYMATRIX);
	if (side_data != NULL)
	{
		return turn_from_display_matrix(side_data->data, side_data->size);
	}
	df_display_turn empty = {0.0, false};
	return empty;
}

static const uint8_t* dv_find_vaux_pack(const uint8_t* frame, size_t frame_size, uint8_t pack_id, int32_t off_a,
                                        int32_t off_b)
{
	enum
	{
		DIF_SEQUENCE_SIZE = 12000
	};
	static const int32_t vaux_blocks[3] = {80 * 3, 80 * 4, 80 * 5};
	const int32_t packs[2] = {off_a, off_b};

	for (int32_t seq = 0; seq < 12; ++seq)
	{
		const int32_t seq_base = seq * DIF_SEQUENCE_SIZE;
		if ((size_t)seq_base >= frame_size)
		{
			break;
		}
		for (size_t b = 0; b < 3; ++b)
		{
			for (size_t p = 0; p < 2; ++p)
			{
				const int32_t offs = seq_base + vaux_blocks[b] + packs[p];
				if (offs >= 0 && (size_t)offs + 5 <= frame_size && frame[offs] == pack_id)
				{
					return &frame[offs];
				}
			}
		}
	}
	return NULL;
}

txt_date df_dv_extract_rec_datetime(dd_view_u8 frame)
{
	txt_date empty = {0};
	if (frame.p == NULL || frame.len == 0)
	{
		return empty;
	}

	const uint8_t* date_pack = dv_find_vaux_pack(frame.p, frame.len, 0x62u, 13, 58);
	if (date_pack == NULL)
	{
		return empty;
	}

	const int32_t day = ((date_pack[2] >> 4) & 0x03) * 10 + (date_pack[2] & 0x0f);
	const int32_t month = ((date_pack[3] >> 4) & 0x01) * 10 + (date_pack[3] & 0x0f);
	const int32_t year2 = ((date_pack[4] >> 4) & 0x0f) * 10 + (date_pack[4] & 0x0f);

	if (day < 1 || day > 31 || month < 1 || month > 12 || year2 > 99)
	{
		return empty;
	}

	const int32_t year = year2 < 75 ? 2000 + year2 : 1900 + year2;
	int32_t hour = 0;
	int32_t minute = 0;
	int32_t second = 0;

	const uint8_t* time_pack = dv_find_vaux_pack(frame.p, frame.len, 0x63u, 18, 63);
	if (time_pack != NULL)
	{
		second = ((time_pack[2] >> 4) & 0x07) * 10 + (time_pack[2] & 0x0f);
		minute = ((time_pack[3] >> 4) & 0x07) * 10 + (time_pack[3] & 0x0f);
		hour = ((time_pack[4] >> 4) & 0x03) * 10 + (time_pack[4] & 0x0f);
		if (hour > 23 || minute > 59 || second > 59)
		{
			hour = 0;
			minute = 0;
			second = 0;
		}
	}

	txt_day d = {year, month, day, hour, minute, second};
	return txt_date_from_day(d);
}

/* ---- Cover art & metadata helpers ---------------------------------------------------------------------------- */

static int32_t attached_picture_type(const AVStream* stream)
{
	static const char* const types[] = {
		"Other",
		"32x32 pixels 'file icon'",
		"Other file icon",
		"Cover (front)",
		"Cover (back)",
		"Leaflet page",
		"Media (e.g. label side of CD)",
		"Lead artist/lead performer/soloist",
		"Artist/performer",
		"Conductor",
		"Band/Orchestra",
		"Composer",
		"Lyricist/text writer",
		"Recording Location",
		"During recording",
		"During performance",
		"Movie/video screen capture",
		"A bright coloured fish",
		"Illustration",
		"Band/artist logotype",
		"Publisher/Studio logotype",
	};

	const AVDictionaryEntry* comment = stream->metadata != NULL ? av_dict_get(stream->metadata, "comment", NULL, 0)
	                                                            : NULL;
	if (comment == NULL || comment->value == NULL)
	{
		return -1;
	}
	const dd_string cv = df_cs(comment->value);
	for (size_t i = 0; i < sizeof types / sizeof types[0]; ++i)
	{
		if (dd_string_eq(cv, df_cs(types[i])))
		{
			return (int32_t)i;
		}
	}
	return -1;
}

static void cover_art_streams(const AVFormatContext* fc, df_array* out_streams)
{
	df_array_clear(out_streams);
	if (fc == NULL)
	{
		return;
	}
	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		const AVStream* stream = fc->streams[i];
		if (stream == NULL || (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0)
		{
			continue;
		}
		const int32_t type = attached_picture_type(stream);
		if (type == DF_ID3_FRONT_COVER)
		{
			const AVStream** slot = (const AVStream**)df_array_insert(out_streams, 0);
			if (slot != NULL)
			{
				*slot = stream;
			}
		}
		else if (type < 0 || df_is_cover_art_picture_type(type))
		{
			const AVStream** slot = (const AVStream**)df_array_push(out_streams);
			if (slot != NULL)
			{
				*slot = stream;
			}
		}
	}
}

static const df_image* load_cover_art(const AVFormatContext* fc)
{
	df_array streams;
	df_array_init(&streams, sizeof(const AVStream*));
	cover_art_streams(fc, &streams);

	const df_image* result = NULL;
	for (size_t i = 0; i < streams.count; ++i)
	{
		const AVStream* stream = *(const AVStream**)df_array_at(&streams, i);
		const AVPacket packet = stream->attached_pic;
		if (packet.data != NULL && packet.size > 0)
		{
			result = df_load_image_file_bytes(dd_view_u8_make(packet.data, (size_t)packet.size));
			if (result != NULL)
			{
				break;
			}
		}
	}

	df_array_free(&streams);
	return result;
}

static const df_encoded_image* load_encoded_cover_art(const AVFormatContext* fc)
{
	df_array streams;
	df_array_init(&streams, sizeof(const AVStream*));
	cover_art_streams(fc, &streams);

	const df_encoded_image* result = NULL;
	for (size_t i = 0; i < streams.count; ++i)
	{
		const AVStream* stream = *(const AVStream**)df_array_at(&streams, i);
		const AVPacket packet = stream->attached_pic;
		if (packet.data != NULL && packet.size > 0)
		{
			result = df_load_image_file(dd_view_u8_make(packet.data, (size_t)packet.size));
			if (result != NULL)
			{
				break;
			}
		}
	}

	df_array_free(&streams);
	return result;
}

static txt_date read_dv_rec_datetime(AVFormatContext* fc, int32_t video_stream_index)
{
	txt_date result = {0};
	if (fc == NULL || video_stream_index < 0 || video_stream_index >= (int32_t)fc->nb_streams)
	{
		return result;
	}

	AVStream* stream = fc->streams[video_stream_index];
	const enum AVDiscard previous_discard = stream->discard;
	stream->discard = AVDISCARD_DEFAULT;

	av_seek_frame(fc, -1, 0, AVSEEK_FLAG_BACKWARD);

	AVPacket* pkt = av_packet_alloc();
	for (int32_t tries = 0; pkt != NULL && tries < 64 && av_read_frame(fc, pkt) >= 0; ++tries)
	{
		if (pkt->stream_index == video_stream_index && pkt->data != NULL && pkt->size >= 12000)
		{
			result = df_dv_extract_rec_datetime(dd_view_u8_make(pkt->data, (size_t)pkt->size));
			av_packet_unref(pkt);
			if (result.intervals != 0)
			{
				break;
			}
			continue;
		}
		av_packet_unref(pkt);
	}

	av_packet_free(&pkt);
	stream->discard = previous_discard;
	return result;
}

/* ---- Sample format & orientation conversion ------------------------------------------------------------------ */

enum AVSampleFormat df_av_to_sample_format(df_audio_sample_t sample_fmt)
{
	switch (sample_fmt)
	{
	case DF_AUDIO_SAMPLE_NONE: return AV_SAMPLE_FMT_NONE;
	case DF_AUDIO_SAMPLE_UNSIGNED_8BIT: return AV_SAMPLE_FMT_U8;
	case DF_AUDIO_SAMPLE_SIGNED_16BIT: return AV_SAMPLE_FMT_S16;
	case DF_AUDIO_SAMPLE_SIGNED_32BIT: return AV_SAMPLE_FMT_S32;
	case DF_AUDIO_SAMPLE_SIGNED_64BIT: return AV_SAMPLE_FMT_S64;
	case DF_AUDIO_SAMPLE_SIGNED_FLOAT: return AV_SAMPLE_FMT_FLT;
	case DF_AUDIO_SAMPLE_SIGNED_DOUBLE: return AV_SAMPLE_FMT_DBL;
	case DF_AUDIO_SAMPLE_UNSIGNED_PLANAR_8BIT: return AV_SAMPLE_FMT_U8P;
	case DF_AUDIO_SAMPLE_SIGNED_PLANAR_16BIT: return AV_SAMPLE_FMT_S16P;
	case DF_AUDIO_SAMPLE_SIGNED_PLANAR_32BIT: return AV_SAMPLE_FMT_S32P;
	case DF_AUDIO_SAMPLE_SIGNED_PLANAR_64BIT: return AV_SAMPLE_FMT_S64P;
	case DF_AUDIO_SAMPLE_PLANAR_FLOAT: return AV_SAMPLE_FMT_FLTP;
	case DF_AUDIO_SAMPLE_PLANAR_DOUBLE: return AV_SAMPLE_FMT_DBLP;
	case DF_AUDIO_SAMPLE_SIGNED_24BIT: break;
	}
	return AV_SAMPLE_FMT_NONE;
}

df_audio_sample_t df_av_from_sample_format(enum AVSampleFormat format)
{
	switch ((int32_t)format)
	{
	case AV_SAMPLE_FMT_U8: return DF_AUDIO_SAMPLE_UNSIGNED_8BIT;
	case AV_SAMPLE_FMT_S16: return DF_AUDIO_SAMPLE_SIGNED_16BIT;
	case AV_SAMPLE_FMT_S32: return DF_AUDIO_SAMPLE_SIGNED_32BIT;
	case AV_SAMPLE_FMT_FLT: return DF_AUDIO_SAMPLE_SIGNED_FLOAT;
	case AV_SAMPLE_FMT_DBL: return DF_AUDIO_SAMPLE_SIGNED_DOUBLE;
	case AV_SAMPLE_FMT_U8P: return DF_AUDIO_SAMPLE_UNSIGNED_PLANAR_8BIT;
	case AV_SAMPLE_FMT_S16P: return DF_AUDIO_SAMPLE_SIGNED_PLANAR_16BIT;
	case AV_SAMPLE_FMT_S32P: return DF_AUDIO_SAMPLE_SIGNED_PLANAR_32BIT;
	case AV_SAMPLE_FMT_FLTP: return DF_AUDIO_SAMPLE_PLANAR_FLOAT;
	case AV_SAMPLE_FMT_DBLP: return DF_AUDIO_SAMPLE_PLANAR_DOUBLE;
	case AV_SAMPLE_FMT_S64: return DF_AUDIO_SAMPLE_SIGNED_64BIT;
	case AV_SAMPLE_FMT_S64P: return DF_AUDIO_SAMPLE_SIGNED_PLANAR_64BIT;
	default: return DF_AUDIO_SAMPLE_NONE;
	}
}

static dd_orientation calc_orientation_impl(df_display_turn turn)
{
	const int32_t rr = (int32_t)llround(turn.rotation);
	const int32_t quarter = (rr == 90 || rr == 180 || rr == 270) ? rr : 0;
	return lf_orientation_from_turn(quarter, turn.mirrored);
}

static dd_string short_codec_name(const AVCodecParameters* codec)
{
	if (codec == NULL || codec->codec_id == AV_CODEC_ID_NONE)
	{
		return df_string_empty();
	}

	switch ((int32_t)codec->codec_id)
	{
	case AV_CODEC_ID_MPEG1VIDEO: return df_intern(df_cs("mpeg1"));
	case AV_CODEC_ID_MPEG2VIDEO: return df_intern(df_cs("mpeg2"));
	case AV_CODEC_ID_DVVIDEO: return df_intern(df_cs("dv"));
	case AV_CODEC_ID_PCM_ALAW: return df_intern(df_cs("alaw"));
	case AV_CODEC_ID_PCM_MULAW: return df_intern(df_cs("mulaw"));
	default: break;
	}

	const dd_string name = df_cs(avcodec_get_name(codec->codec_id));
	if (txt_str_starts(name, df_cs("pcm_")))
	{
		return df_intern(df_cs("pcm"));
	}
	return df_intern(name);
}

static dd_string own_pixel_format(int32_t format)
{
	const AVPixFmtDescriptor* desc = format == AV_PIX_FMT_NONE ? NULL : av_pix_fmt_desc_get((enum AVPixelFormat)format);
	if (desc == NULL)
	{
		return df_string_empty();
	}

	const bool alpha = (desc->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
	char buf[64];
	size_t used = 0;

	if ((desc->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BAYER)) != 0)
	{
		const int n = snprintf(buf, sizeof buf, "%s", alpha ? "rgba" : "rgb");
		used = n > 0 ? (size_t)n : 0;
	}
	else if (desc->nb_components <= 2)
	{
		const int n = snprintf(buf, sizeof buf, "%s", alpha ? "graya" : "gray");
		used = n > 0 ? (size_t)n : 0;
	}
	else
	{
		const int32_t w = desc->log2_chroma_w;
		const int32_t h = desc->log2_chroma_h;
		const char* chroma = NULL;
		if (w == 1 && h == 1)
		{
			chroma = "420";
		}
		else if (w == 1 && h == 0)
		{
			chroma = "422";
		}
		else if (w == 0 && h == 0)
		{
			chroma = "444";
		}
		else if (w == 2 && h == 0)
		{
			chroma = "411";
		}
		else if (w == 2 && h == 2)
		{
			chroma = "410";
		}
		else if (w == 0 && h == 1)
		{
			chroma = "440";
		}
		if (chroma == NULL)
		{
			return df_string_empty();
		}
		const int n = snprintf(buf, sizeof buf, "%s%s", alpha ? "yuva" : "yuv", chroma);
		used = n > 0 ? (size_t)n : 0;
	}

	if (desc->comp[0].depth > 8 && used < sizeof buf)
	{
		snprintf(buf + used, sizeof buf - used, " %dbit", desc->comp[0].depth);
	}

	return df_intern(df_cs(buf));
}

static df_audio_sample_t coded_sample_type(const AVCodecParameters* codec)
{
	const AVCodecDescriptor* desc = codec != NULL ? avcodec_descriptor_get(codec->codec_id) : NULL;
	if (desc == NULL || (desc->props & AV_CODEC_PROP_LOSSLESS) == 0 || (desc->props & AV_CODEC_PROP_LOSSY) != 0)
	{
		return DF_AUDIO_SAMPLE_NONE;
	}

	int32_t bits = codec->bits_per_raw_sample;
	if (bits <= 0)
	{
		bits = av_get_bits_per_sample(codec->codec_id);
	}
	if (bits <= 0)
	{
		bits = codec->bits_per_coded_sample;
	}

	const enum AVCodecID id = codec->codec_id;
	const bool is_float = id == AV_CODEC_ID_PCM_F16LE || id == AV_CODEC_ID_PCM_F24LE || id == AV_CODEC_ID_PCM_F32BE ||
	                      id == AV_CODEC_ID_PCM_F32LE || id == AV_CODEC_ID_PCM_F64BE || id == AV_CODEC_ID_PCM_F64LE;
	return df_coded_sample_type((uint32_t)(bits > 0 ? bits : 0), is_float);
}

/* ---- Refcounted channel layout, tone map, packet, frame ------------------------------------------------------- */

static void channel_layout_release_cb(df_shared* s)
{
	struct df_channel_layout* cl = (struct df_channel_layout*)s;
	av_channel_layout_uninit(&cl->layout);
}

static struct df_channel_layout* alloc_channel_layout(void)
{
	return (struct df_channel_layout*)df_shared_alloc(sizeof(struct df_channel_layout), DF_SHARED_CHANNEL_LAYOUT,
	                                                  channel_layout_release_cb);
}

const df_channel_layout* df_channel_layout_retain(const df_channel_layout* layout)
{
	return (const df_channel_layout*)df_shared_retain(layout != NULL ? &layout->shared : NULL);
}

void df_channel_layout_release(const df_channel_layout* layout)
{
	df_shared_release(layout != NULL ? &layout->shared : NULL);
}

const struct AVChannelLayout* df_channel_layout_handle(const df_channel_layout* layout)
{
	return layout != NULL ? &layout->layout : NULL;
}

const df_channel_layout* df_av_get_def_channel_layout(int32_t num_channels)
{
	struct df_channel_layout* dst = alloc_channel_layout();
	if (dst == NULL)
	{
		return NULL;
	}
	av_channel_layout_default(&dst->layout, num_channels);
	return dst;
}

static uint32_t popcount_u64(uint64_t x)
{
	uint32_t count = 0;
	while (x != 0)
	{
		x &= x - 1;
		++count;
	}
	return count;
}

static uint64_t highest_bit_u64(uint64_t x)
{
	uint64_t bit = UINT64_C(1) << 63;
	while (bit != 0 && (x & bit) == 0)
	{
		bit >>= 1;
	}
	return bit;
}

const df_channel_layout* df_av_get_channel_layout(uint64_t mask, int32_t channels)
{
	while (mask != 0 && (int32_t)popcount_u64(mask) > channels)
	{
		mask &= ~highest_bit_u64(mask);
	}

	struct df_channel_layout* dst = alloc_channel_layout();
	if (dst == NULL)
	{
		return NULL;
	}

	if (mask == 0 || (int32_t)popcount_u64(mask) != channels || av_channel_layout_from_mask(&dst->layout, mask) < 0)
	{
		av_channel_layout_default(&dst->layout, channels);
	}
	return dst;
}

const df_channel_layout* df_av_copy_channel_layout(const AVChannelLayout* src)
{
	if (src == NULL)
	{
		return NULL;
	}
	struct df_channel_layout* dst = alloc_channel_layout();
	if (dst == NULL)
	{
		return NULL;
	}
	if (av_channel_layout_copy(&dst->layout, src) < 0)
	{
		df_channel_layout_release(dst);
		return NULL;
	}
	return dst;
}

void df_audio_info_init(df_audio_info* info)
{
	memset(info, 0, sizeof *info);
}

void df_audio_info_free(df_audio_info* info)
{
	if (info == NULL)
	{
		return;
	}
	df_channel_layout_release(info->channel_layout);
	memset(info, 0, sizeof *info);
}

df_audio_info df_audio_info_copy(const df_audio_info* src)
{
	df_audio_info dst;
	df_audio_info_init(&dst);
	if (src != NULL)
	{
		dst.sample_rate = src->sample_rate;
		dst.sample_fmt = src->sample_fmt;
		dst.channel_layout = df_channel_layout_retain(src->channel_layout);
	}
	return dst;
}

bool df_audio_info_eq(const df_audio_info* lhs, const df_audio_info* rhs)
{
	if (lhs->sample_rate != rhs->sample_rate || lhs->sample_fmt != rhs->sample_fmt)
	{
		return false;
	}
	if (lhs->channel_layout == NULL && rhs->channel_layout == NULL)
	{
		return true;
	}
	if (lhs->channel_layout == NULL || rhs->channel_layout == NULL)
	{
		return false;
	}
	return av_channel_layout_compare(&lhs->channel_layout->layout, &rhs->channel_layout->layout) == 0;
}

uint32_t df_audio_info_channel_count(const df_audio_info* info)
{
	if (info == NULL || info->channel_layout == NULL)
	{
		return 0;
	}
	return (uint32_t)info->channel_layout->layout.nb_channels;
}

uint32_t df_audio_info_bytes_per_sample(const df_audio_info* info)
{
	if (info == NULL)
	{
		return 0;
	}
	const int32_t b = av_get_bytes_per_sample(df_av_to_sample_format(info->sample_fmt));
	return b > 0 ? (uint32_t)b : 0;
}

uint32_t df_audio_info_bytes_per_second(const df_audio_info* info)
{
	return df_audio_info_bytes_per_sample(info) * df_audio_info_channel_count(info) * info->sample_rate;
}

df_audio_info df_av_audio_info(pf_audio_format format)
{
	df_audio_info result;
	df_audio_info_init(&result);
	result.sample_rate = format.sample_rate;

	switch ((pf_sample_format)format.sample_format)
	{
	case PF_SAMPLE_F32: result.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_FLOAT; break;
	case PF_SAMPLE_S16: result.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT; break;
	case PF_SAMPLE_S32: result.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_32BIT; break;
	case PF_SAMPLE_NONE: result.sample_fmt = DF_AUDIO_SAMPLE_NONE; break;
	}

	result.channel_layout = df_av_get_channel_layout(format.channel_mask, (int32_t)format.channels);
	return result;
}

/* ---- Audio buffer -------------------------------------------------------------------------------------------- */

void df_audio_buffer_init_empty(df_audio_buffer* self)
{
	memset(self, 0, sizeof *self);
	self->gen = -1;
}

void df_audio_buffer_init(df_audio_buffer* self, const df_audio_info* format_in)
{
	df_audio_info_free(&self->format);
	self->format = df_audio_info_copy(format_in);
	const uint32_t wanted = 4u * df_audio_info_bytes_per_second(&self->format);

	if (self->raw_data != NULL)
	{
		dd_free(self->alloc, self->raw_data, self->raw_size);
		self->raw_data = NULL;
		self->raw_size = 0;
		self->data = NULL;
	}

	const size_t total = (size_t)wanted + (size_t)DF_AUDIO_BUFFER_PADDING + (size_t)DF_AUDIO_BUFFER_ALIGNMENT;
	const dd_allocator* alloc = df_alloc();
	uint8_t* mem = (uint8_t*)dd_alloc(alloc, total);
	if (mem != NULL)
	{
		self->raw_data = mem;
		self->raw_size = total;
		self->alloc = alloc;
		const uintptr_t addr = (uintptr_t)mem;
		const uintptr_t aligned = (addr + (DF_AUDIO_BUFFER_ALIGNMENT - 1u)) &
		                          ~(uintptr_t)(DF_AUDIO_BUFFER_ALIGNMENT - 1u);
		self->data = (uint8_t*)aligned;
		self->size = wanted;
	}
	else
	{
		self->size = 0;
	}

	self->start_pos = 0;
	self->end_pos = 0;
}

void df_audio_buffer_free(df_audio_buffer* self)
{
	if (self == NULL)
	{
		return;
	}
	if (self->raw_data != NULL)
	{
		dd_free(self->alloc, self->raw_data, self->raw_size);
	}
	df_audio_info_free(&self->format);
	memset(self, 0, sizeof *self);
	self->gen = -1;
}

bool df_audio_buffer_is_empty(const df_audio_buffer* self)
{
	return self->start_pos == self->end_pos;
}

uint32_t df_audio_buffer_used_bytes(const df_audio_buffer* self)
{
	return self->end_pos - self->start_pos;
}

bool df_audio_buffer_should_fill(const df_audio_buffer* self)
{
	return df_audio_buffer_used_bytes(self) <= df_audio_info_bytes_per_second(&self->format);
}

dd_view_u8 df_audio_buffer_cdata(const df_audio_buffer* self)
{
	return dd_view_u8_make(self->data != NULL ? self->data + self->start_pos : NULL, df_audio_buffer_used_bytes(self));
}

void df_audio_buffer_write_to(df_audio_buffer* self, pf_audio_output* device)
{
	const size_t taken = pf_audio_output_write(device, df_audio_buffer_cdata(self));
	df_audio_buffer_remove(self, (uint32_t)taken);
}

uint32_t df_audio_buffer_avail_bytes(const df_audio_buffer* self)
{
	return self->size - self->end_pos;
}

uint32_t df_audio_buffer_bytes_per_sample(const df_audio_buffer* self)
{
	return df_audio_info_bytes_per_sample(&self->format);
}

uint32_t df_audio_buffer_bytes_per_second(const df_audio_buffer* self)
{
	return df_audio_info_bytes_per_second(&self->format);
}

int32_t df_audio_buffer_generation(const df_audio_buffer* self)
{
	return self->gen;
}

void df_audio_buffer_clear(df_audio_buffer* self)
{
	self->start_pos = 0;
	self->end_pos = 0;
	self->time = 0.0;
	if (self->data != NULL && self->size > 0)
	{
		memset(self->data, 0, self->size);
	}
}

void df_audio_buffer_remove(df_audio_buffer* self, uint32_t bytes_to_remove)
{
	LD_CHECK(bytes_to_remove <= df_audio_buffer_used_bytes(self));
	self->start_pos += bytes_to_remove;
	const uint32_t bps = df_audio_info_bytes_per_second(&self->format);
	if (bps > 0)
	{
		self->time += (double)bytes_to_remove / (double)bps;
	}
	if (self->start_pos == self->end_pos)
	{
		self->start_pos = 0;
		self->end_pos = 0;
	}
}

void df_audio_buffer_append(df_audio_buffer* self, dd_view_u8 data_in, double time_in, int32_t generation_in)
{
	const uint32_t bytes_in = (uint32_t)data_in.len;
	if (generation_in != self->gen)
	{
		if (bytes_in <= self->size && self->data != NULL)
		{
			if (bytes_in > 0)
			{
				memcpy(self->data, data_in.p, bytes_in);
			}
			self->start_pos = 0;
			self->end_pos = bytes_in;
			self->time = time_in;
			self->gen = generation_in;
		}
	}
	else
	{
		const uint32_t original_used_bytes = df_audio_buffer_used_bytes(self);
		if (bytes_in > df_audio_buffer_avail_bytes(self) && self->start_pos > 0 && self->data != NULL)
		{
			if (original_used_bytes > 0)
			{
				memmove(self->data, self->data + self->start_pos, original_used_bytes);
			}
			self->start_pos = 0;
			self->end_pos = original_used_bytes;
		}
		if (bytes_in <= df_audio_buffer_avail_bytes(self) && self->data != NULL)
		{
			if (bytes_in > 0)
			{
				memcpy(self->data + self->end_pos, data_in.p, bytes_in);
			}
			self->end_pos += bytes_in;
			const uint32_t bps = df_audio_info_bytes_per_second(&self->format);
			self->time = bps > 0 ? time_in - (double)original_used_bytes / (double)bps : time_in;
		}
	}
}

void df_audio_buffer_append_blank_second(df_audio_buffer* self)
{
	const uint32_t blank_bytes = df_audio_info_bytes_per_second(&self->format);
	if (blank_bytes > df_audio_buffer_avail_bytes(self) && self->start_pos > 0 && self->data != NULL)
	{
		const uint32_t bytes = df_audio_buffer_used_bytes(self);
		if (bytes > 0)
		{
			memmove(self->data, self->data + self->start_pos, bytes);
		}
		self->start_pos = 0;
		self->end_pos = bytes;
	}
	if (blank_bytes <= df_audio_buffer_avail_bytes(self) && self->data != NULL)
	{
		memset(self->data + self->end_pos, 0, blank_bytes);
		self->end_pos += blank_bytes;
	}
}

static uint32_t audio_buffer_frame_bytes(const df_audio_buffer* self)
{
	return df_audio_info_channel_count(&self->format) * df_audio_info_bytes_per_sample(&self->format);
}

static uint32_t audio_buffer_ramp_frames(const df_audio_buffer* self, double seconds)
{
	const uint32_t bps = df_audio_info_bytes_per_second(&self->format);
	const uint32_t fb = audio_buffer_frame_bytes(self);
	if (bps == 0 || fb == 0 || seconds <= 0.0 || df_audio_buffer_is_empty(self))
	{
		return 0;
	}
	const uint32_t used = df_audio_buffer_used_bytes(self);
	const uint32_t wanted = (uint32_t)(seconds * (double)bps);
	return (used < wanted ? used : wanted) / fb;
}

static void audio_buffer_apply_ramp(const df_audio_buffer* self, uint8_t* p, uint32_t frames, float from, float to)
{
	const uint32_t channels = df_audio_info_channel_count(&self->format);
	const uint32_t fb = audio_buffer_frame_bytes(self);
	const float step = (to - from) / (float)frames;

	for (uint32_t f = 0; f < frames; ++f)
	{
		const float gain = from + step * (float)(f + 1);
		for (uint32_t ch = 0; ch < channels; ++ch)
		{
			if (self->format.sample_fmt == DF_AUDIO_SAMPLE_SIGNED_FLOAT)
			{
				float v;
				memcpy(&v, p + ch * sizeof(float), sizeof(float));
				v *= gain;
				memcpy(p + ch * sizeof(float), &v, sizeof(float));
			}
			else if (self->format.sample_fmt == DF_AUDIO_SAMPLE_SIGNED_16BIT)
			{
				int16_t v;
				memcpy(&v, p + ch * sizeof(int16_t), sizeof(int16_t));
				v = (int16_t)((float)v * gain);
				memcpy(p + ch * sizeof(int16_t), &v, sizeof(int16_t));
			}
			else if (self->format.sample_fmt == DF_AUDIO_SAMPLE_SIGNED_32BIT)
			{
				int32_t v;
				memcpy(&v, p + ch * sizeof(int32_t), sizeof(int32_t));
				v = (int32_t)((float)v * gain);
				memcpy(p + ch * sizeof(int32_t), &v, sizeof(int32_t));
			}
		}
		p += fb;
	}
}

void df_audio_buffer_apply_fade_out(df_audio_buffer* self, double seconds)
{
	const uint32_t frames = audio_buffer_ramp_frames(self, seconds);
	if (frames > 0 && self->data != NULL)
	{
		audio_buffer_apply_ramp(self, self->data + self->end_pos - frames * audio_buffer_frame_bytes(self), frames,
		                        1.0f, 0.0f);
	}
}

void df_audio_buffer_apply_fade_in(df_audio_buffer* self, double seconds)
{
	const uint32_t frames = audio_buffer_ramp_frames(self, seconds);
	if (frames > 0 && self->data != NULL)
	{
		audio_buffer_apply_ramp(self, self->data + self->start_pos, frames, 0.0f, 1.0f);
	}
}

double df_audio_buffer_end_time(const df_audio_buffer* self)
{
	const uint32_t bps = df_audio_info_bytes_per_second(&self->format);
	return bps > 0 ? self->time + (double)df_audio_buffer_used_bytes(self) / (double)bps : self->time;
}

double df_audio_buffer_start_time(const df_audio_buffer* self)
{
	return self->time;
}

double df_audio_buffer_seconds(const df_audio_buffer* self)
{
	const uint32_t bps = df_audio_info_bytes_per_second(&self->format);
	return bps > 0 ? (double)df_audio_buffer_used_bytes(self) / (double)bps : 0.0;
}

/* ---- Hardware decode crash guard & packet/frame wrappers ----------------------------------------------------- */

static uint32_t g_hw_decode_sessions = 0;

int32_t df_av_try_send_packet(AVCodecContext* avctx, const AVPacket* avpkt)
{
	return avcodec_send_packet(avctx, avpkt);
}

int32_t df_av_hw_surface_format(const AVFrame* frame)
{
	const AVHWFramesContext* frames = (frame != NULL && frame->hw_frames_ctx != NULL)
	                                      ? (const AVHWFramesContext*)frame->hw_frames_ctx->data
	                                      : NULL;
	return frames != NULL ? (int32_t)frames->sw_format : (int32_t)AV_PIX_FMT_NONE;
}

const df_tone_map_lut* df_tone_map_lut_retain(const df_tone_map_lut* lut)
{
	return (const df_tone_map_lut*)df_shared_retain(lut != NULL ? &lut->shared : NULL);
}

void df_tone_map_lut_release(const df_tone_map_lut* lut)
{
	df_shared_release(lut != NULL ? &lut->shared : NULL);
}

draw_tone_map df_tone_map_lut_view(const df_tone_map_lut* lut)
{
	draw_tone_map m;
	if (lut == NULL)
	{
		m.size = 0;
		m.samples = dd_view_u16_make(NULL, 0);
		return m;
	}
	m.size = lut->size;
	m.samples = dd_view_u16_make((const uint16_t*)lut->rgba.p, lut->rgba.count);
	return m;
}

static void av_packet_release_cb(df_shared* s)
{
	struct df_av_packet* p = (struct df_av_packet*)s;
	av_packet_free(&p->pkt);
}

df_av_packet* df_av_packet_create(void)
{
	struct df_av_packet* p = (struct df_av_packet*)df_shared_alloc(sizeof(struct df_av_packet), DF_SHARED_AV_PACKET,
	                                                               av_packet_release_cb);
	if (p == NULL)
	{
		return NULL;
	}
	p->pkt = av_packet_alloc();
	if (p->pkt == NULL)
	{
		df_shared_release(&p->shared);
		return NULL;
	}
	return p;
}

const df_av_packet* df_av_packet_retain(const df_av_packet* p)
{
	return (const df_av_packet*)df_shared_retain(p != NULL ? &p->shared : NULL);
}

void df_av_packet_release(const df_av_packet* p)
{
	df_shared_release(p != NULL ? &p->shared : NULL);
}

bool df_av_packet_is_empty(const df_av_packet* p)
{
	return p == NULL || p->pkt == NULL || p->pkt->data == NULL;
}

int32_t df_av_packet_stream_index(const df_av_packet* p)
{
	return (p != NULL && p->pkt != NULL) ? p->pkt->stream_index : -1;
}

void df_av_packet_set_stream_index(df_av_packet* p, int32_t stream_index)
{
	if (p != NULL && p->pkt != NULL)
	{
		p->pkt->stream_index = stream_index;
	}
}

bool df_av_packet_is_eof(const df_av_packet* p)
{
	return p != NULL ? p->eof : false;
}

void df_av_packet_set_eof(df_av_packet* p, bool eof)
{
	if (p != NULL)
	{
		p->eof = eof;
	}
}

int32_t df_av_packet_seek_ver(const df_av_packet* p)
{
	return p != NULL ? p->seek_ver : 0;
}

void df_av_packet_set_seek_ver(df_av_packet* p, int32_t seek_ver)
{
	if (p != NULL)
	{
		p->seek_ver = seek_ver;
	}
}

size_t df_av_packet_queued_bytes(const df_av_packet* p)
{
	return (p != NULL && p->pkt != NULL && p->pkt->size > 0) ? (size_t)p->pkt->size : 0;
}

struct AVPacket* df_av_packet_handle(df_av_packet* p)
{
	return p != NULL ? p->pkt : NULL;
}

static void av_frame_release_cb(df_shared* s)
{
	struct df_av_frame* f = (struct df_av_frame*)s;
	av_frame_free(&f->frm);
	df_image_release(f->surface);
	df_tone_map_lut_release(f->tone_map);
}

df_av_frame* df_av_frame_create(void)
{
	struct df_av_frame* f = (struct df_av_frame*)df_shared_alloc(sizeof(struct df_av_frame), DF_SHARED_AV_FRAME,
	                                                             av_frame_release_cb);
	if (f == NULL)
	{
		return NULL;
	}
	f->orientation = DD_ORIENTATION_TOP_LEFT;
	f->frm = av_frame_alloc();
	if (f->frm == NULL)
	{
		df_shared_release(&f->shared);
		return NULL;
	}
	return f;
}

df_av_frame* df_av_frame_copy(const df_av_frame* other)
{
	if (other == NULL)
	{
		return NULL;
	}
	df_av_frame* f = df_av_frame_create();
	if (f == NULL)
	{
		return NULL;
	}
	if (other->frm != NULL && av_frame_ref(f->frm, other->frm) < 0)
	{
		df_av_frame_release(f);
		return NULL;
	}
	f->gen = other->gen;
	f->time = other->time;
	f->orientation = other->orientation;
	f->eof = other->eof;
	f->surface = df_image_retain(other->surface);
	f->tone_map = df_tone_map_lut_retain(other->tone_map);
	f->matrix = other->matrix;
	f->siting = other->siting;
	return f;
}

const df_av_frame* df_av_frame_retain(const df_av_frame* f)
{
	return (const df_av_frame*)df_shared_retain(f != NULL ? &f->shared : NULL);
}

void df_av_frame_release(const df_av_frame* f)
{
	df_shared_release(f != NULL ? &f->shared : NULL);
}

bool df_av_frame_is_empty(const df_av_frame* f)
{
	if (f == NULL)
	{
		return false;
	}
	if (f->surface != NULL)
	{
		return f->surface->pixels.width <= 0 || f->surface->pixels.height <= 0;
	}
	return f->frm == NULL || f->frm->width == 0 || f->frm->height == 0 || f->frm->data[0] == NULL;
}

double df_av_frame_time(const df_av_frame* f)
{
	return f != NULL ? f->time : 0.0;
}

int32_t df_av_frame_seek_gen(const df_av_frame* f)
{
	return f != NULL ? f->gen : -1;
}

void df_av_frame_set_gen(df_av_frame* f, int32_t gen)
{
	if (f != NULL)
	{
		f->gen = gen;
	}
}

bool df_av_frame_is_eof(const df_av_frame* f)
{
	return f != NULL ? f->eof : false;
}

void df_av_frame_set_eof(df_av_frame* f, bool eof)
{
	if (f != NULL)
	{
		f->eof = eof;
	}
}

double df_av_audio_frame_duration(const df_av_frame* f)
{
	if (f == NULL || f->frm == NULL || f->frm->sample_rate <= 0)
	{
		return 0.0;
	}
	return (double)f->frm->nb_samples / (double)f->frm->sample_rate;
}

size_t df_av_frame_queued_bytes(const df_av_frame* f)
{
	if (f == NULL)
	{
		return 0;
	}
	if (f->surface != NULL)
	{
		size_t stride = 0;
		size_t size = 0;
		if (dd_image_layout(f->surface->pixels.format, f->surface->pixels.width, f->surface->pixels.height, &stride,
		                    &size))
		{
			return size;
		}
		return 0;
	}
	if (f->frm == NULL)
	{
		return 0;
	}

	const AVFrame* frm = f->frm;
	if (frm->hw_frames_ctx != NULL)
	{
		const AVHWFramesContext* ctx = (const AVHWFramesContext*)frm->hw_frames_ctx->data;
		const int32_t bytes = av_image_get_buffer_size(ctx->sw_format, ctx->width, ctx->height, 1);
		return bytes > 0 ? (size_t)bytes : 0;
	}

	size_t result = 0;
	for (size_t i = 0; i < AV_NUM_DATA_POINTERS; ++i)
	{
		if (frm->buf[i] != NULL)
		{
			result += frm->buf[i]->size;
		}
	}
	for (int32_t i = 0; i < frm->nb_extended_buf; ++i)
	{
		if (frm->extended_buf[i] != NULL)
		{
			result += frm->extended_buf[i]->size;
		}
	}
	return result;
}

const df_image* df_av_frame_surface(const df_av_frame* f)
{
	return f != NULL ? f->surface : NULL;
}

dd_image_view df_av_frame_image_view(const df_av_frame* f)
{
	dd_image_view v;
	memset(&v, 0, sizeof v);
	if (f == NULL || f->surface == NULL)
	{
		return v;
	}
	v = df_image_view(f->surface);
	v.matrix = f->matrix;
	v.siting = f->siting;
	return v;
}

df_av_video_picture df_av_frame_picture(const df_av_frame* f)
{
	df_av_video_picture result;
	memset(&result, 0, sizeof result);
	if (f == NULL || f->frm == NULL)
	{
		return result;
	}
	const AVFrame* frm = f->frm;
	result.width = frm->width;
	result.height = frm->height;
	result.orientation = f->orientation;
	df_av_frame_color_space(frm, &result.matrix, &result.limited_range);
	result.siting = df_av_chroma_siting(frm->chroma_location);
	result.tone_map = f->tone_map;

	if (frm->format == AV_PIX_FMT_D3D11 && frm->hw_frames_ctx != NULL)
	{
		result.texture = frm->data[0];
		result.index = (uintptr_t)frm->data[1];
		df_av_platform_decode_lock((const AVHWFramesContext*)frm->hw_frames_ctx->data, &result);
	}
	return result;
}

/* ---- CPU video format fallback latch ------------------------------------------------------------------------- */

static uint32_t g_cpu_video_formats[AV_PIX_FMT_NB + 1];

static uint32_t* cpu_video_format_slot(int32_t surface_format)
{
	const int32_t idx = (surface_format >= 0 && surface_format < AV_PIX_FMT_NB) ? surface_format : AV_PIX_FMT_NB;
	return &g_cpu_video_formats[idx];
}

bool df_av_is_cpu_video_format(int32_t surface_format)
{
	return sys_atomic_load_u32(cpu_video_format_slot(surface_format)) != 0u;
}

void df_av_request_cpu_video_frames(int32_t surface_format)
{
	if (sys_atomic_exchange_u32(cpu_video_format_slot(surface_format), 1u) == 0u)
	{
		const char* name = av_get_pix_fmt_name((enum AVPixelFormat)surface_format);
		char msg[128];
		snprintf(msg, sizeof msg, "%s hardware frames will be downloaded on the decode thread",
		         name != NULL ? name : "unnamed");
		df_log(df_cs("df_av_request_cpu_video_frames"), df_cs(msg));
	}
}

void df_av_frame_request_cpu_frames(const df_av_frame* f)
{
	if (f != NULL && f->frm != NULL)
	{
		df_av_request_cpu_video_frames(df_av_hw_surface_format(f->frm));
	}
}

/* ---- Queues -------------------------------------------------------------------------------------------------- */

void df_av_packet_queue_init(df_av_queue* q)
{
	memset(q, 0, sizeof *q);
	df_array_init(&q->items, sizeof(const df_av_packet*));
	q->is_frame_queue = false;
}

void df_av_frame_queue_init(df_av_queue* q)
{
	memset(q, 0, sizeof *q);
	df_array_init(&q->items, sizeof(const df_av_frame*));
	q->is_frame_queue = true;
}

void df_av_queue_clear(df_av_queue* q)
{
	sys_mutex_lock_exclusive(&q->mutex);
	for (size_t i = 0; i < q->items.count; ++i)
	{
		if (q->is_frame_queue)
		{
			const df_av_frame* f = *(const df_av_frame**)df_array_at(&q->items, i);
			df_av_frame_release(f);
		}
		else
		{
			const df_av_packet* p = *(const df_av_packet**)df_array_at(&q->items, i);
			df_av_packet_release(p);
		}
	}
	df_array_clear(&q->items);
	q->bytes = 0;
	sys_mutex_unlock_exclusive(&q->mutex);
}

void df_av_queue_free(df_av_queue* q)
{
	if (q == NULL)
	{
		return;
	}
	df_av_queue_clear(q);
	df_array_free(&q->items);
}

dd_status df_av_queue_push_packet(df_av_queue* q, const df_av_packet* packet)
{
	sys_mutex_lock_exclusive(&q->mutex);
	const df_av_packet** slot = (const df_av_packet**)df_array_push(&q->items);
	if (slot == NULL)
	{
		sys_mutex_unlock_exclusive(&q->mutex);
		return DD_NO_MEMORY;
	}
	*slot = df_av_packet_retain(packet);
	q->bytes += df_av_packet_queued_bytes(packet);
	sys_mutex_unlock_exclusive(&q->mutex);
	return DD_OK;
}

dd_status df_av_queue_push_frame(df_av_queue* q, const df_av_frame* frame)
{
	sys_mutex_lock_exclusive(&q->mutex);
	const df_av_frame** slot = (const df_av_frame**)df_array_push(&q->items);
	if (slot == NULL)
	{
		sys_mutex_unlock_exclusive(&q->mutex);
		return DD_NO_MEMORY;
	}
	*slot = df_av_frame_retain(frame);
	q->bytes += df_av_frame_queued_bytes(frame);
	sys_mutex_unlock_exclusive(&q->mutex);
	return DD_OK;
}

double df_av_queue_front_time(df_av_queue* q)
{
	sys_mutex_lock_shared(&q->mutex);
	double t = 0.0;
	if (q->is_frame_queue && q->items.count > 0)
	{
		const df_av_frame* f = *(const df_av_frame**)df_array_at(&q->items, 0);
		t = df_av_frame_time(f);
	}
	sys_mutex_unlock_shared(&q->mutex);
	return t;
}

bool df_av_queue_pop_packet(df_av_queue* q, const df_av_packet** out)
{
	sys_mutex_lock_exclusive(&q->mutex);
	if (q->items.count == 0)
	{
		sys_mutex_unlock_exclusive(&q->mutex);
		return false;
	}
	const df_av_packet* p = *(const df_av_packet**)df_array_at(&q->items, 0);
	df_array_remove(&q->items, 0);
	const size_t bytes = df_av_packet_queued_bytes(p);
	q->bytes -= bytes < q->bytes ? bytes : q->bytes;
	*out = p;
	sys_mutex_unlock_exclusive(&q->mutex);
	return true;
}

bool df_av_queue_pop_frame(df_av_queue* q, const df_av_frame** out)
{
	sys_mutex_lock_exclusive(&q->mutex);
	if (q->items.count == 0)
	{
		sys_mutex_unlock_exclusive(&q->mutex);
		return false;
	}
	const df_av_frame* f = *(const df_av_frame**)df_array_at(&q->items, 0);
	df_array_remove(&q->items, 0);
	const size_t bytes = df_av_frame_queued_bytes(f);
	q->bytes -= bytes < q->bytes ? bytes : q->bytes;
	*out = f;
	sys_mutex_unlock_exclusive(&q->mutex);
	return true;
}

bool df_av_queue_is_empty(df_av_queue* q)
{
	sys_mutex_lock_shared(&q->mutex);
	const bool empty = q->items.count == 0;
	sys_mutex_unlock_shared(&q->mutex);
	return empty;
}

bool df_av_queue_should_receive(df_av_queue* q)
{
	sys_mutex_lock_shared(&q->mutex);
	bool res = false;
	if (q->items.count < DF_AV_READ_AHEAD_MAX_FRAMES)
	{
		res = q->items.count < DF_AV_READ_AHEAD_MIN_FRAMES || q->bytes < (size_t)DF_AV_READ_AHEAD_BYTES;
	}
	sys_mutex_unlock_shared(&q->mutex);
	return res;
}

bool df_av_queue_is_full(df_av_queue* q)
{
	sys_mutex_lock_shared(&q->mutex);
	const bool full = q->items.count >= DF_AV_QUEUE_HARD_MAX_QUEUED || q->bytes >= (size_t)DF_AV_QUEUE_HARD_MAX_BYTES;
	sys_mutex_unlock_shared(&q->mutex);
	return full;
}

/* ---- PTS correction & frame choice --------------------------------------------------------------------------- */

void df_av_pts_correction_init(df_av_pts_correction* self)
{
	df_av_pts_correction_clear(self);
}

void df_av_pts_correction_clear(df_av_pts_correction* self)
{
	self->last_output = AV_NOPTS_VALUE;
	self->frame_interval = 0;
}

int64_t df_av_pts_correction_guess(df_av_pts_correction* self, int64_t best_effort, int64_t pts, int64_t dts,
                                   int64_t duration)
{
	int64_t result = best_effort;
	if (result == AV_NOPTS_VALUE)
	{
		result = pts;
	}
	if (result == AV_NOPTS_VALUE)
	{
		result = dts;
	}

	if (result != AV_NOPTS_VALUE && self->last_output != AV_NOPTS_VALUE && result > self->last_output)
	{
		const int64_t observed = result - self->last_output;
		self->frame_interval = (self->frame_interval > 0 && self->frame_interval < observed) ? self->frame_interval
		                                                                                     : observed;
	}

	const int64_t step = duration > 0 ? duration : (self->frame_interval > 0 ? self->frame_interval : 1);

	if (result == AV_NOPTS_VALUE)
	{
		result = self->last_output == AV_NOPTS_VALUE ? 0 : self->last_output + step;
	}
	else if (self->last_output != AV_NOPTS_VALUE && result <= self->last_output)
	{
		result = self->last_output + step;
	}

	self->last_output = result;
	return result;
}

bool df_av_nearest_frame_choice_consider(df_av_nearest_frame_choice* self, double time, double wanted_time,
                                         double tolerance)
{
	const double dist = fabs(time - wanted_time);
	const bool improved = dist < self->best_dist;

	if (improved)
	{
		self->best_dist = dist;
		self->best_time = time;
		self->found = true;
	}

	if (time >= wanted_time || (self->found && self->best_dist <= tolerance))
	{
		self->reached = true;
	}

	return improved;
}

bool df_should_use_kept_sequential_frame(double kept_time, double decoded_time, double target_time)
{
	return fabs(kept_time - decoded_time) > 1e-9 && fabs(kept_time - target_time) <= fabs(decoded_time - target_time);
}

/* ---- Colour & siting ----------------------------------------------------------------------------------------- */

df_av_matrix df_av_video_matrix(int32_t matrix, int32_t primaries, int32_t transfer, ld_size size)
{
	df_av_matrix result;
	if (matrix != AVCOL_SPC_UNSPECIFIED && matrix != AVCOL_SPC_RESERVED)
	{
		result.code = matrix;
		result.assumed = false;
		return result;
	}

	const bool bt2020 = primaries == AVCOL_PRI_BT2020 || transfer == AVCOL_TRC_SMPTE2084 ||
	                    transfer == AVCOL_TRC_ARIB_STD_B67 || transfer == AVCOL_TRC_BT2020_10 ||
	                    transfer == AVCOL_TRC_BT2020_12;

	if (bt2020)
	{
		result.code = AVCOL_SPC_BT2020_NCL;
		result.assumed = true;
		return result;
	}
	if (size.width >= 1280 || size.height > 576)
	{
		result.code = AVCOL_SPC_BT709;
		result.assumed = true;
		return result;
	}
	result.code = AVCOL_SPC_BT470BG;
	result.assumed = true;
	return result;
}

void df_av_frame_color_space(const AVFrame* frame, dd_yuv_matrix* out_matrix, bool* out_limited_range)
{
	const bool full_range = frame->color_range == AVCOL_RANGE_JPEG;
	if (out_limited_range != NULL)
	{
		*out_limited_range = !full_range;
	}
	if (out_matrix != NULL)
	{
		const ld_size sz = {frame->width, frame->height};
		switch (df_av_video_matrix(frame->colorspace, frame->color_primaries, frame->color_trc, sz).code)
		{
		case AVCOL_SPC_BT709: *out_matrix = DD_YUV_BT709; break;
		case AVCOL_SPC_BT2020_NCL:
		case AVCOL_SPC_BT2020_CL: *out_matrix = DD_YUV_BT2020; break;
		case AVCOL_SPC_BT470BG:
		case AVCOL_SPC_SMPTE170M:
		case AVCOL_SPC_SMPTE240M:
		default: *out_matrix = DD_YUV_BT601; break;
		}
	}
}

dd_chroma_siting df_av_chroma_siting(int32_t chroma_location)
{
	switch (chroma_location)
	{
	case AVCHROMA_LOC_CENTER: return DD_CHROMA_CENTRE;
	case AVCHROMA_LOC_TOPLEFT: return DD_CHROMA_TOP_LEFT;
	case AVCHROMA_LOC_TOP: return DD_CHROMA_TOP;
	case AVCHROMA_LOC_BOTTOMLEFT: return DD_CHROMA_BOTTOM_LEFT;
	case AVCHROMA_LOC_BOTTOM: return DD_CHROMA_BOTTOM;
	default: return DD_CHROMA_LEFT;
	}
}

static const char* matrix_name(int32_t code)
{
	switch (code)
	{
	case AVCOL_SPC_BT709: return "BT.709";
	case AVCOL_SPC_FCC: return "FCC";
	case AVCOL_SPC_BT470BG:
	case AVCOL_SPC_SMPTE170M: return "BT.601";
	case AVCOL_SPC_SMPTE240M: return "SMPTE 240M";
	case AVCOL_SPC_YCGCO: return "YCgCo";
	case AVCOL_SPC_BT2020_NCL: return "BT.2020";
	case AVCOL_SPC_BT2020_CL: return "BT.2020 constant luminance";
	case AVCOL_SPC_ICTCP: return "ICtCp";
	default: return NULL;
	}
}

dd_string df_av_colour_text(const df_av_stream_info* stream, dd_slice_u8 out)
{
	if (stream == NULL || stream->type != DF_AV_STREAM_VIDEO || stream->color_matrix == AVCOL_SPC_RGB)
	{
		return df_string_empty();
	}

	const df_av_matrix matrix = df_av_video_matrix(stream->color_matrix, stream->color_primaries,
	                                               stream->color_transfer, stream->coded_size);
	if (matrix.assumed && ld_size_is_empty(stream->coded_size))
	{
		return df_string_empty();
	}

	const char* name = matrix_name(matrix.code);
	char buf[128];
	if (name != NULL)
	{
		snprintf(buf, sizeof buf, "%s%s%s", name, (stream->has_full_range && stream->full_range) ? " full range" : "",
		         matrix.assumed ? " (assumed)" : "");
	}
	else
	{
		snprintf(buf, sizeof buf, "matrix %" PRId32 "%s%s", matrix.code,
		         (stream->has_full_range && stream->full_range) ? " full range" : "",
		         matrix.assumed ? " (assumed)" : "");
	}
	return df_text_copy(out, df_cs(buf));
}

dd_string df_av_scan_text(const df_av_stream_info* stream)
{
	if (stream == NULL)
	{
		return df_string_empty();
	}
	switch (stream->scan)
	{
	case DF_AV_SCAN_INTERLACED: return df_cs("interlaced");
	case DF_AV_SCAN_TOP_FIELD_FIRST: return df_cs("interlaced, top field first");
	case DF_AV_SCAN_BOTTOM_FIELD_FIRST: return df_cs("interlaced, bottom field first");
	case DF_AV_SCAN_UNKNOWN:
	case DF_AV_SCAN_PROGRESSIVE: return df_string_empty();
	}
	return df_string_empty();
}

/* ---- Stream & media info lifecycle --------------------------------------------------------------------------- */

void df_av_stream_info_init(df_av_stream_info* s)
{
	memset(s, 0, sizeof *s);
	s->type = DF_AV_STREAM_DATA;
	s->color_primaries = 2;
	s->color_transfer = 2;
	s->color_matrix = 2;
	df_metadata_kv_list_init(&s->metadata);
}

void df_av_stream_info_free(df_av_stream_info* s)
{
	if (s == NULL)
	{
		return;
	}
	df_metadata_kv_list_free(&s->metadata);
	memset(s, 0, sizeof *s);
}

dd_status df_av_stream_info_copy(df_av_stream_info* dst, const df_av_stream_info* src)
{
	df_av_stream_info_init(dst);
	*dst = *src;
	df_metadata_kv_list_init(&dst->metadata);
	for (size_t i = 0; i < src->metadata.items.count; ++i)
	{
		const df_metadata_kv* row = (const df_metadata_kv*)df_array_at(&src->metadata.items, i);
		const dd_status st = df_metadata_kv_list_add(&dst->metadata, row);
		if (st != DD_OK)
		{
			df_av_stream_info_free(dst);
			return st;
		}
	}
	return DD_OK;
}

void df_metadata_block_init(df_metadata_block* b, df_metadata_standard standard)
{
	memset(b, 0, sizeof *b);
	b->standard = standard;
	b->parsed = true;
	df_metadata_kv_list_init(&b->values);
}

void df_metadata_block_free(df_metadata_block* b)
{
	if (b == NULL)
	{
		return;
	}
	df_metadata_kv_list_free(&b->values);
	df_bytes_release(b->raw);
	memset(b, 0, sizeof *b);
}

dd_status df_metadata_block_copy(df_metadata_block* dst, const df_metadata_block* src)
{
	df_metadata_block_init(dst, src->standard);
	dst->bytes = src->bytes;
	dst->parsed = src->parsed;
	dst->raw = (const df_bytes*)df_shared_retain(src->raw != NULL ? &src->raw->shared : NULL);
	for (size_t i = 0; i < src->values.items.count; ++i)
	{
		const df_metadata_kv* row = (const df_metadata_kv*)df_array_at(&src->values.items, i);
		const dd_status st = df_metadata_kv_list_add(&dst->values, row);
		if (st != DD_OK)
		{
			df_metadata_block_free(dst);
			return st;
		}
	}
	return DD_OK;
}

void df_av_media_info_init(df_av_media_info* info)
{
	memset(info, 0, sizeof *info);
	df_array_init(&info->streams, sizeof(df_av_stream_info));
	df_array_init(&info->metadata, sizeof(df_metadata_block));
	info->display_orientation = DD_ORIENTATION_TOP_LEFT;
}

void df_av_media_info_free(df_av_media_info* info)
{
	if (info == NULL)
	{
		return;
	}
	for (size_t i = 0; i < info->streams.count; ++i)
	{
		df_av_stream_info_free((df_av_stream_info*)df_array_at(&info->streams, i));
	}
	df_array_free(&info->streams);
	for (size_t i = 0; i < info->metadata.count; ++i)
	{
		df_metadata_block_free((df_metadata_block*)df_array_at(&info->metadata, i));
	}
	df_array_free(&info->metadata);
	df_image_release(info->cover_art);
	memset(info, 0, sizeof *info);
}

/* ---- Format decoder ------------------------------------------------------------------------------------------ */

static bool decoder_io_should_stop(const df_av_format_decoder* self)
{
	return df_app_is_closing() || (self->io_abandon != NULL && df_cancelled(self->io_abandon, self->io_abandon_gen));
}

static int decoder_read_io(void* opaque, uint8_t* buf, int buf_size)
{
	LD_CHECK(buf_size > 0);
	df_av_format_decoder* decoder = (df_av_format_decoder*)opaque;
	if (decoder_io_should_stop(decoder) || decoder->reader.read_at == NULL)
	{
		return AVERROR_EXIT;
	}
	size_t got = 0;
	const dd_status st = decoder->reader.read_at(decoder->reader.ctx, decoder->reader_pos,
	                                             dd_slice_u8_make(buf, (size_t)buf_size), &got);
	if (st != DD_OK || got == 0)
	{
		return AVERROR_EOF;
	}
	decoder->reader_pos += got;
	return (int)got;
}

static int decoder_interrupt_io(void* opaque)
{
	return decoder_io_should_stop((const df_av_format_decoder*)opaque) ? 1 : 0;
}

static int64_t decoder_seek_io(void* opaque, int64_t offset, int whence)
{
	df_av_format_decoder* decoder = (df_av_format_decoder*)opaque;
	const int seek_whence = whence & ~AVSEEK_FORCE;
	const uint64_t size = decoder->reader.size != NULL ? decoder->reader.size(decoder->reader.ctx) : 0;

	if (seek_whence == AVSEEK_SIZE)
	{
		return (int64_t)size;
	}
	int64_t target = 0;
	if (seek_whence == SEEK_SET)
	{
		target = offset;
	}
	else if (seek_whence == SEEK_CUR)
	{
		target = (int64_t)decoder->reader_pos + offset;
	}
	else if (seek_whence == SEEK_END)
	{
		target = (int64_t)size + offset;
	}
	else
	{
		LD_CHECK(false);
	}

	if (target < 0)
	{
		return -1;
	}
	decoder->reader_pos = (uint64_t)target;
	return target;
}

static void clear_sequential_frame_bracket(df_av_format_decoder* self)
{
	self->sequential_time = -1.0;
	df_av_frame_release(self->sequential_prev);
	self->sequential_prev = NULL;
	df_av_frame_release(self->sequential_next);
	self->sequential_next = NULL;
}

static void close_format_context(AVFormatContext** fc_ptr)
{
	if (fc_ptr == NULL || *fc_ptr == NULL)
	{
		return;
	}
	AVFormatContext* fc = *fc_ptr;
	AVIOContext* pb = fc->pb;
	avformat_close_input(&fc);
	*fc_ptr = NULL;
	if (pb != NULL)
	{
		av_freep(&pb->buffer);
		avio_context_free(&pb);
	}
}

df_av_format_decoder* df_av_format_decoder_create(void)
{
	df_av_format_decoder* self = (df_av_format_decoder*)dd_alloc(df_alloc(), sizeof(df_av_format_decoder));
	if (self == NULL)
	{
		return NULL;
	}
	memset(self, 0, sizeof *self);
	df_av_pts_correction_init(&self->pts_vid);
	df_av_pts_correction_init(&self->pts_aud);
	df_subtitle_script_init(&self->subtitle_script);
	df_array_init(&self->streams, sizeof(df_av_stream_info));
	self->subtitle_stream_index = -1;
	self->video_stream_index = -1;
	self->audio_stream_index = -1;
	self->orientation = (uint32_t)DD_ORIENTATION_TOP_LEFT;
	self->sequential_time = -1.0;
	self->field_history_gen = -1;
	return self;
}

void df_av_format_decoder_close(df_av_format_decoder* self)
{
	if (self == NULL)
	{
		return;
	}

	avcodec_free_context(&self->video_context);
	avcodec_free_context(&self->audio_context);
	avcodec_free_context(&self->subtitle_context);
	self->subtitle_stream_index = -1;
	memset(&self->subtitle_base, 0, sizeof self->subtitle_base);
	df_subtitle_script_free(&self->subtitle_script);
	df_subtitle_script_init(&self->subtitle_script);
	memset(&self->subtitle_canvas, 0, sizeof self->subtitle_canvas);
	self->subtitle_forced = false;
	av_buffer_unref(&self->hw_device_ctx);

	if (self->hw_decode_guard_held)
	{
		self->hw_decode_guard_held = false;
		if (sys_atomic_add_u32(&g_hw_decode_sessions, UINT32_MAX) == 1u)
		{
			sys_guard_set(pf_settings(), SYS_GUARD_HW_VIDEO_DECODE, false);
		}
	}

	df_av_pts_correction_clear(&self->pts_vid);
	df_av_pts_correction_clear(&self->pts_aud);
	clear_sequential_frame_bracket(self);
	df_av_frame_release(self->field_history);
	self->field_history = NULL;
	self->field_history_gen = -1;

	close_format_context(&self->format_context);

	df_av_scaler_destroy(self->scaler);
	self->scaler = NULL;
	df_av_scaler_destroy(self->presentation_scaler);
	self->presentation_scaler = NULL;

	if (self->owned_rendered_stream != NULL)
	{
		df_rendered_audio_stream_destroy(self->owned_rendered_stream);
		self->owned_rendered_stream = NULL;
	}
	if (self->has_owned_file)
	{
		sys_file_close(&self->owned_file);
		self->has_owned_file = false;
	}
	memset(&self->reader, 0, sizeof self->reader);
	self->reader_pos = 0;

	if (self->media_scan != NULL)
	{
		dd_block_free(&self->media_scan->block, df_alloc());
		self->media_scan = NULL;
	}

	self->path = df_string_empty();
	self->eof = false;
	self->has_video = false;
	self->has_audio = false;
	self->has_multiple_audio_streams = false;
	self->video_stream_index = -1;
	self->audio_stream_index = -1;
	self->bitrate = 0;

	for (size_t i = 0; i < self->streams.count; ++i)
	{
		df_av_stream_info_free((df_av_stream_info*)df_array_at(&self->streams, i));
	}
	df_array_clear(&self->streams);

	df_image_release(self->cover_art);
	self->cover_art = NULL;

	self->start_time = 0.0;
	self->end_time = 0.0;
	sys_atomic_store_u32(&self->orientation, (uint32_t)DD_ORIENTATION_TOP_LEFT);
	memset(&self->video_base, 0, sizeof self->video_base);
	memset(&self->audio_base, 0, sizeof self->audio_base);
	memset(&self->video_stream_aspect_ratio, 0, sizeof self->video_stream_aspect_ratio);
	self->video_start_time = 0;
	self->audio_start_time = 0;
	self->time_origin = 0;
	self->io_abandon = NULL;
	self->io_abandon_gen = 0;
}

void df_av_format_decoder_destroy(df_av_format_decoder* self)
{
	if (self == NULL)
	{
		return;
	}
	df_av_format_decoder_close(self);
	df_subtitle_script_free(&self->subtitle_script);
	df_array_free(&self->streams);
	dd_free(df_alloc(), self, sizeof(df_av_format_decoder));
}

static bool has_header_codec_parameters(const AVFormatContext* fc)
{
	if (fc == NULL || fc->nb_streams == 0 || (fc->ctx_flags & AVFMTCTX_NOHEADER) != 0)
	{
		return false;
	}

	int32_t described_streams = 0;
	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		const AVStream* stream = fc->streams[i];
		if (stream == NULL || stream->codecpar == NULL)
		{
			return false;
		}
		const AVCodecParameters* codec = stream->codecpar;
		if (codec->codec_type == AVMEDIA_TYPE_VIDEO)
		{
			if (codec->codec_id == AV_CODEC_ID_NONE || codec->width <= 0 || codec->height <= 0)
			{
				return false;
			}
			++described_streams;
		}
		else if (codec->codec_type == AVMEDIA_TYPE_AUDIO)
		{
			if (codec->codec_id == AV_CODEC_ID_NONE || codec->sample_rate <= 0 || codec->ch_layout.nb_channels <= 0)
			{
				return false;
			}
			++described_streams;
		}
	}
	return described_streams > 0;
}

static bool has_presentable_stream(const AVFormatContext* fc)
{
	if (fc == NULL)
	{
		return false;
	}
	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		const AVStream* stream = fc->streams[i];
		if (stream == NULL || stream->codecpar == NULL || stream->codecpar->codec_id == AV_CODEC_ID_NONE)
		{
			continue;
		}
		const AVCodecParameters* codec = stream->codecpar;
		switch ((int32_t)codec->codec_type)
		{
		case AVMEDIA_TYPE_VIDEO:
			if (codec->width > 0 && codec->height > 0)
			{
				return true;
			}
			break;
		case AVMEDIA_TYPE_AUDIO:
			if (codec->sample_rate > 0 && codec->ch_layout.nb_channels > 0)
			{
				return true;
			}
			break;
		case AVMEDIA_TYPE_SUBTITLE: return true;
		default: break;
		}
	}
	return false;
}

bool df_av_format_decoder_open_path(df_av_format_decoder* self, dd_string path, df_media_intent intent)
{
	if (self == NULL || path.len == 0)
	{
		return false;
	}
	df_av_format_decoder_close(self);

	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;

	if (sys_file_open(path, mode, &self->owned_file, NULL) != DD_OK)
	{
		return false;
	}
	self->has_owned_file = true;
	const dd_file_reader reader = sys_file_reader(&self->owned_file);
	return df_av_format_decoder_open_reader(self, reader, NULL, path, intent);
}

bool df_av_format_decoder_open_owned_file(df_av_format_decoder* self, sys_file* file, dd_string path,
                                          df_media_intent intent)
{
	if (file == NULL || file->native == 0)
	{
		return false;
	}
	if (self == NULL)
	{
		sys_file_close(file);
		return false;
	}

	df_av_format_decoder_close(self);
	self->owned_file = *file;
	*file = (sys_file){0};
	self->has_owned_file = true;
	const dd_file_reader reader = sys_file_reader(&self->owned_file);
	const bool opened = df_av_format_decoder_open_reader(self, reader, NULL, path, intent);
	if (!opened && self->has_owned_file)
	{
		df_av_format_decoder_close(self);
	}
	return opened;
}

bool df_av_format_decoder_open_reader(df_av_format_decoder* self, dd_file_reader reader,
                                      struct df_rendered_audio_stream* rendered_stream, dd_string path,
                                      df_media_intent intent)
{
	if (self == NULL || reader.read_at == NULL)
	{
		if (rendered_stream != NULL)
		{
			df_rendered_audio_stream_destroy(rendered_stream);
		}
		return false;
	}

	/* Preserve owned_file if open_path called us; otherwise close any prior state. */
	if (!self->has_owned_file)
	{
		df_av_format_decoder_close(self);
	}
	else
	{
		/* Move owned_file aside across close? No: open_path closed before opening owned_file. */
	}

	const dd_string ext = sys_path_extension(path);
	if (!df_is_rendered_audio_stream(reader.ctx) && df_is_tracker_extension(ext))
	{
		df_tracker_tune_render* tr = df_tracker_tune_render_create(path, &reader);
		if (tr == NULL)
		{
			if (rendered_stream != NULL)
			{
				df_rendered_audio_stream_destroy(rendered_stream);
			}
			return false;
		}
		df_rendered_audio_stream* stream = df_open_tracker_audio_stream(tr);
		df_tracker_tune_render_release(tr);
		if (stream == NULL)
		{
			if (rendered_stream != NULL)
			{
				df_rendered_audio_stream_destroy(rendered_stream);
			}
			return false;
		}
		const dd_file_reader stream_reader = df_rendered_audio_stream_reader(stream);
		if (rendered_stream != NULL)
		{
			df_rendered_audio_stream_destroy(rendered_stream);
		}
		return df_av_format_decoder_open_reader(self, stream_reader, stream, path, intent);
	}

	self->owned_rendered_stream = rendered_stream;
	self->reader = reader;
	self->reader_pos = 0;

	if (!df_is_rendered_audio_stream(reader.ctx) && df_files_has_media_header_rule(ext))
	{
		uint8_t header[DF_MEDIA_HEADER_PROBE_BYTES];
		size_t header_read = 0;
		(void)reader.read_at(reader.ctx, 0, dd_slice_of(header, sizeof header), &header_read);
		if (!df_files_media_header_matches(ext, dd_view_u8_make(header, header_read)))
		{
			df_av_format_decoder_close(self);
			return false;
		}
	}

	if (intent == DF_MEDIA_INTENT_PLAYBACK && !df_is_rendered_audio_stream(reader.ctx))
	{
		const lf_media_scan_result* scan = df_scan_media_reader(reader, LF_SCAN_INTENT_INSPECT, false);
		if (scan != NULL && scan->success)
		{
			self->media_scan = scan;
		}
		else if (scan != NULL)
		{
			dd_block_free(&scan->block, df_alloc());
		}
	}

	uint8_t* io_buffer = (uint8_t*)av_mallocz(DF_AV_IO_BUFFER_SIZE + 16);
	AVFormatContext* fc = io_buffer != NULL ? avformat_alloc_context() : NULL;
	AVIOContext* pb = fc != NULL ? avio_alloc_context(io_buffer, DF_AV_IO_BUFFER_SIZE, 0, self, decoder_read_io, NULL,
	                                                  decoder_seek_io)
	                             : NULL;

	if (pb == NULL)
	{
		if (fc != NULL)
		{
			avformat_free_context(fc);
		}
		av_freep(&io_buffer);
		df_log(df_cs("df_av_format_decoder_open_reader"), df_cs("could not allocate the format context"));
		df_av_format_decoder_close(self);
		return false;
	}

	fc->pb = pb;
	fc->flags |= AVFMT_FLAG_GENPTS;
	fc->interrupt_callback.callback = decoder_interrupt_io;
	fc->interrupt_callback.opaque = self;

	AVDictionary* opts = NULL;
	av_dict_set_int(&opts, "export_xmp", 1, 0);
	if (df_is_rendered_audio_stream(reader.ctx))
	{
		av_dict_set_int(&opts, "max_size", DF_RENDERED_AUDIO_PACKET_BYTES, 0);
	}

	char path_z[DF_PATH_CAP];
	(void)df_path_copy(dd_slice_of(path_z, sizeof path_z), path);

	if (avformat_open_input(&fc, path_z, NULL, &opts) != 0)
	{
		av_dict_free(&opts);
		av_freep(&pb->buffer);
		avio_context_free(&pb);
		df_av_format_decoder_close(self);
		return false;
	}
	av_dict_free(&opts);

	self->format_context = fc;
	self->path = df_intern(path);

	const uint32_t opts_stream_count = fc->nb_streams;
	AVDictionary** stream_opts = df_av_alloc_stream_probe_options(fc);

	if (intent == DF_MEDIA_INTENT_METADATA)
	{
		if (stream_opts != NULL)
		{
			for (uint32_t i = 0; i < opts_stream_count; ++i)
			{
				const AVStream* stream = fc->streams[i];
				if (stream != NULL && stream->codecpar != NULL && stream->codecpar->codec_id == AV_CODEC_ID_H264)
				{
					av_dict_set(&stream_opts[i], "skip_frame", "nokey", 0);
				}
			}
		}
		if (has_header_codec_parameters(fc))
		{
			fc->probesize = DF_AV_IO_BUFFER_SIZE * 2;
			fc->max_analyze_duration = AV_TIME_BASE;
		}
	}

	avformat_find_stream_info(fc, stream_opts);
	df_av_free_stream_probe_options(&stream_opts, opts_stream_count);

	if (!has_presentable_stream(fc))
	{
		df_log(df_cs("df_av_format_decoder_open_reader"), df_cs("no media stream"));
		df_av_format_decoder_close(self);
		return false;
	}

	self->bitrate = fc->bit_rate;
	if (self->cover_art == NULL)
	{
		self->cover_art = load_cover_art(fc);
	}

	int32_t audio_stream_count = 0;
	for (int32_t i = 0; i < (int32_t)fc->nb_streams; ++i)
	{
		const AVStream* stream = fc->streams[i];
		if (stream == NULL)
		{
			continue;
		}
		df_av_stream_info* s = (df_av_stream_info*)df_array_push(&self->streams);
		if (s == NULL)
		{
			df_av_format_decoder_close(self);
			return false;
		}
		df_av_stream_info_init(s);
		s->index = i;

		const AVDictionaryEntry* tag = NULL;
		while (stream->metadata != NULL &&
		       (tag = av_dict_get(stream->metadata, "", tag, AV_DICT_IGNORE_SUFFIX)) != NULL)
		{
			const dd_string key = df_cs(tag->key);
			const dd_string val = df_intern(df_cs(tag->value));
			if (txt_icmp(key, df_cs("title")) == 0)
			{
				s->title = val;
			}
			if (txt_icmp(key, df_cs("codec")) == 0)
			{
				s->codec = val;
			}
			if (txt_icmp(key, df_cs("FourCC")) == 0)
			{
				s->fourcc = val;
			}
			if (txt_icmp(key, df_cs("language")) == 0)
			{
				s->language = val;
			}
			df_metadata_kv row;
			memset(&row, 0, sizeof row);
			row.key = key;
			row.value = val;
			(void)df_metadata_kv_list_add(&s->metadata, &row);
		}

		s->is_commentary = (stream->disposition & AV_DISPOSITION_COMMENT) != 0;
		s->is_audio_description = (stream->disposition & AV_DISPOSITION_VISUAL_IMPAIRED) != 0;
		s->is_forced = (stream->disposition & AV_DISPOSITION_FORCED) != 0;
		s->rotation = (int32_t)llround(get_display_turn(stream).rotation);

		const AVCodecParameters* codec = stream->codecpar;
		if (codec != NULL)
		{
			if (s->fourcc.len == 0 && codec->codec_tag != 0)
			{
				char name[AV_FOURCC_MAX_STRING_SIZE];
				s->fourcc = df_intern(df_cs(av_fourcc_make_string(name, codec->codec_tag)));
			}

			if (codec->codec_type == AVMEDIA_TYPE_VIDEO)
			{
				s->pixel_format = own_pixel_format(codec->format);
				const char* profile = avcodec_profile_name(codec->codec_id, codec->profile);
				if (profile != NULL)
				{
					s->profile = df_intern(df_cs(profile));
				}
				const AVPixFmtDescriptor* desc = codec->format == AV_PIX_FMT_NONE
				                                     ? NULL
				                                     : av_pix_fmt_desc_get((enum AVPixelFormat)codec->format);
				if (desc != NULL)
				{
					s->bit_depth = desc->comp[0].depth;
					if ((desc->flags & AV_PIX_FMT_FLAG_RGB) != 0 || desc->nb_components < 3)
					{
						s->color_matrix = AVCOL_SPC_RGB;
					}
				}
				if (codec->color_trc == AVCOL_TRC_SMPTE2084)
				{
					s->hdr_transfer = df_intern(df_cs("PQ"));
				}
				else if (codec->color_trc == AVCOL_TRC_ARIB_STD_B67)
				{
					s->hdr_transfer = df_intern(df_cs("HLG"));
				}
				s->color_primaries = codec->color_primaries;
				s->color_transfer = codec->color_trc;
				if (s->color_matrix != AVCOL_SPC_RGB)
				{
					s->color_matrix = codec->color_space;
				}
				if (codec->color_range != AVCOL_RANGE_UNSPECIFIED)
				{
					s->has_full_range = true;
					s->full_range = codec->color_range == AVCOL_RANGE_JPEG;
				}
				s->coded_size.width = codec->width;
				s->coded_size.height = codec->height;

				switch (codec->field_order)
				{
				case AV_FIELD_PROGRESSIVE: s->scan = DF_AV_SCAN_PROGRESSIVE; break;
				case AV_FIELD_TT:
				case AV_FIELD_BT: s->scan = DF_AV_SCAN_TOP_FIELD_FIRST; break;
				case AV_FIELD_BB:
				case AV_FIELD_TB: s->scan = DF_AV_SCAN_BOTTOM_FIELD_FIRST; break;
				case AV_FIELD_UNKNOWN:
				default: break;
				}
			}
			else if (codec->codec_type == AVMEDIA_TYPE_AUDIO)
			{
				s->audio_sample_rate = codec->sample_rate;
				s->audio_channels = codec->ch_layout.nb_channels;
				s->audio_sample_type = coded_sample_type(codec);
			}

			const dd_string codec_name = df_intern(df_cs(avcodec_get_name(codec->codec_id)));
			if (s->codec.len == 0)
			{
				s->codec = short_codec_name(codec);
			}
			df_metadata_kv crow;
			memset(&crow, 0, sizeof crow);
			crow.key = df_cs("codec");
			crow.value = codec_name;
			(void)df_metadata_kv_list_add(&s->metadata, &crow);

			if (codec->codec_tag != 0)
			{
				char name[AV_FOURCC_MAX_STRING_SIZE];
				df_metadata_kv frow;
				memset(&frow, 0, sizeof frow);
				frow.key = df_cs("fourcc");
				frow.value = df_cs(av_fourcc_make_string(name, codec->codec_tag));
				(void)df_metadata_kv_list_add(&s->metadata, &frow);
			}

			switch ((int32_t)codec->codec_type)
			{
			case AVMEDIA_TYPE_SUBTITLE: s->type = DF_AV_STREAM_SUBTITLE; break;
			case AVMEDIA_TYPE_VIDEO:
				s->type = DF_AV_STREAM_VIDEO;
				s->is_attached_picture = (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
				break;
			case AVMEDIA_TYPE_AUDIO:
				s->type = DF_AV_STREAM_AUDIO;
				audio_stream_count += 1;
				break;
			default: s->type = DF_AV_STREAM_DATA; break;
			}
		}
	}

	self->has_multiple_audio_streams = audio_stream_count > 1;
	return true;
}

/* ---- Hardware decode device & stream initialization ---------------------------------------------------------- */

static enum AVPixelFormat get_hw_format(AVCodecContext* ctx, const enum AVPixelFormat* pix_fmts)
{
	(void)ctx;
	const enum AVPixelFormat wanted = df_av_platform_hw_decode_target().pix_fmt;
	const enum AVPixelFormat* p = pix_fmts;

	for (; *p != AV_PIX_FMT_NONE; ++p)
	{
		if (*p == wanted)
		{
			return *p;
		}
	}

	const enum AVPixelFormat software = p > pix_fmts ? *(p - 1) : AV_PIX_FMT_NONE;
	const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(software);
	if (desc != NULL && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0)
	{
		char msg[128];
		snprintf(msg, sizeof msg, "hardware decode refused - decoding %s in software", desc->name);
		df_log(df_cs("get_hw_format"), df_cs(msg));
		return software;
	}

	df_log(df_cs("get_hw_format"), df_cs("Failed to get hardware surface format"));
	return AV_PIX_FMT_NONE;
}

static const AVCodecHWConfig* find_hw_config(const AVCodec* codec, df_av_hw_decode_target target)
{
	for (int32_t i = 0;; ++i)
	{
		const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
		if (config == NULL)
		{
			return NULL;
		}
		if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0 && config->pix_fmt == target.pix_fmt &&
		    (int32_t)config->device_type == target.device_type)
		{
			return config;
		}
	}
}

static AVBufferRef* acquire_hw_decode_device(int32_t device_type)
{
	static sys_mutex mutex;
	static AVBufferRef* shared = NULL;

	sys_mutex_lock_exclusive(&mutex);
	if (shared != NULL && !df_av_platform_hw_device_usable(shared))
	{
		df_log(df_cs("acquire_hw_decode_device"), df_cs("hardware decode device was removed - creating another"));
		av_buffer_unref(&shared);
	}
	if (shared == NULL)
	{
		shared = df_av_platform_create_hw_device(device_type);
	}
	AVBufferRef* result = shared != NULL ? av_buffer_ref(shared) : NULL;
	sys_mutex_unlock_exclusive(&mutex);
	return result;
}

typedef struct df_hw_decode_choice
{
	const AVCodec* codec;
	AVBufferRef* device;
} df_hw_decode_choice;

static df_hw_decode_choice choose_hw_decode(const AVCodecParameters* par, const AVCodec* software_codec)
{
	df_hw_decode_choice empty = {NULL, NULL};
	const df_av_hw_decode_target target = df_av_platform_hw_decode_target();
	if (par == NULL || !df_av_hw_decode_target_is_available(target))
	{
		return empty;
	}

	const enum AVPixelFormat format = (enum AVPixelFormat)par->format;
	if (!df_av_hw_decode_eligible(par->codec_id, format))
	{
		return empty;
	}

	const AVCodec* codec = par->codec_id == AV_CODEC_ID_AV1 ? avcodec_find_decoder_by_name("av1") : software_codec;
	if (codec == NULL || find_hw_config(codec, target) == NULL)
	{
		return empty;
	}

	AVBufferRef* device = acquire_hw_decode_device(target.device_type);
	if (device == NULL)
	{
		return empty;
	}

	const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
	const int32_t bit_depth = desc != NULL ? desc->comp[0].depth : 8;

	if (!df_av_platform_hw_decode_supported(device, par->codec_id, bit_depth, par->width, par->height))
	{
		char msg[160];
		snprintf(msg, sizeof msg,
		         "no %s %" PRId32 "-bit hardware decoder at %" PRId32 " x %" PRId32 " - decoding in software",
		         avcodec_get_name(par->codec_id), bit_depth, par->width, par->height);
		df_log(df_cs("choose_hw_decode"), df_cs(msg));
		av_buffer_unref(&device);
		return empty;
	}

	df_hw_decode_choice choice = {codec, device};
	return choice;
}

static size_t decoded_frame_bytes(const AVCodecParameters* par)
{
	if (par == NULL || par->width <= 0 || par->height <= 0)
	{
		return 0;
	}
	const enum AVPixelFormat format = (enum AVPixelFormat)par->format;
	const int32_t bytes = format == AV_PIX_FMT_NONE ? 0 : av_image_get_buffer_size(format, par->width, par->height, 1);
	if (bytes > 0)
	{
		return (size_t)bytes;
	}
	return (size_t)par->width * (size_t)par->height * 3 / 2;
}

enum
{
	DF_HW_FRAMES_HELD_OUTSIDE_QUEUE = 4
};

static size_t hw_surface_bytes(const AVCodecParameters* par)
{
	if (par == NULL || par->width <= 0 || par->height <= 0)
	{
		return 0;
	}
	const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get((enum AVPixelFormat)par->format);
	const size_t bytes_per_sample = (desc != NULL && desc->comp[0].depth > 8) ? 2 : 1;
	return (size_t)par->width * (size_t)par->height * 3 * bytes_per_sample / 2;
}

static int32_t get_stream_type(const AVFormatContext* ctx, int32_t stream_num)
{
	if (ctx != NULL && stream_num >= 0 && stream_num < (int32_t)ctx->nb_streams)
	{
		const AVStream* stream = ctx->streams[stream_num];
		if (stream != NULL && stream->codecpar != NULL)
		{
			return stream->codecpar->codec_type;
		}
	}
	return AVMEDIA_TYPE_UNKNOWN;
}

void df_av_format_decoder_init_streams(df_av_format_decoder* self, int32_t video_track, int32_t audio_track,
                                       bool can_use_hw, bool video_only, bool can_use_threads)
{
	if (self == NULL || self->format_context == NULL)
	{
		return;
	}
	AVFormatContext* fc = self->format_context;
	const AVStream* video_stream = NULL;
	const AVStream* audio_stream = NULL;

	if (get_stream_type(fc, video_track) != AVMEDIA_TYPE_VIDEO)
	{
		video_track = -1;
	}
	if (get_stream_type(fc, audio_track) != AVMEDIA_TYPE_AUDIO)
	{
		audio_track = -1;
	}

	const AVCodec* video_codec = NULL;
	int32_t video_stream_index = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, video_track, -1, &video_codec, 0);

	if (video_stream_index >= 0 && video_track < 0 &&
	    (fc->streams[video_stream_index]->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
	{
		df_array art;
		df_array_init(&art, sizeof(const AVStream*));
		cover_art_streams(fc, &art);
		if (art.count == 0)
		{
			video_stream_index = -1;
			video_codec = NULL;
		}
		else
		{
			const AVStream* front = *(const AVStream**)df_array_at(&art, 0);
			video_stream_index = front->index;
			video_codec = avcodec_find_decoder(front->codecpar->codec_id);
		}
		df_array_free(&art);
	}

	if (video_stream_index >= 0)
	{
		video_stream = fc->streams[video_stream_index];
		if (video_stream != NULL && video_stream->codecpar != NULL)
		{
			const ld_size vdims = {video_stream->codecpar->width, video_stream->codecpar->height};
			if (df_reject_over_budget_source(NULL, vdims, df_cs("ffmpeg video"), 4))
			{
				video_stream = NULL;
			}
		}

		if (video_stream != NULL && video_stream->codecpar != NULL && video_codec != NULL)
		{
			const AVCodecParameters* par = video_stream->codecpar;
			const bool is_cover_art = (video_stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
			df_hw_decode_choice hw = {NULL, NULL};
			if (can_use_hw && !is_cover_art)
			{
				hw = choose_hw_decode(par, video_codec);
			}
			if (hw.device != NULL)
			{
				video_codec = hw.codec;
			}

			AVCodecContext* vc = avcodec_alloc_context3(video_codec);
			if (vc == NULL)
			{
				av_buffer_unref(&hw.device);
			}
			else
			{
				avcodec_parameters_to_context(vc, par);
				vc->workaround_bugs = FF_BUG_AUTODETECT;

				if (hw.device != NULL)
				{
					self->hw_device_ctx = hw.device;
					vc->get_format = get_hw_format;
					vc->extra_hw_frames = (int32_t)(df_av_read_ahead_frames(hw_surface_bytes(par)) +
					                                DF_HW_FRAMES_HELD_OUTSIDE_QUEUE);
					vc->thread_count = 1;
					vc->hw_device_ctx = av_buffer_ref(self->hw_device_ctx);
				}
				else
				{
					const int32_t caps = video_codec->capabilities;
					const bool threads = (caps & (AV_CODEC_CAP_FRAME_THREADS | AV_CODEC_CAP_SLICE_THREADS |
					                              AV_CODEC_CAP_OTHER_THREADS)) != 0;
					vc->thread_count = (threads && can_use_threads && !is_cover_art)
					                       ? df_av_video_decode_threads((caps & AV_CODEC_CAP_FRAME_THREADS) != 0,
					                                                    decoded_frame_bytes(par), sys_cpu_count())
					                       : 1;
					vc->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
				}

				vc->pkt_timebase = video_stream->time_base;
				vc->framerate = av_guess_frame_rate(fc, fc->streams[video_stream_index], NULL);

				const int64_t max_pixels = df_av_codec_pixel_ceiling(video_codec->id);
				if (max_pixels > 0)
				{
					vc->max_pixels = max_pixels;
				}

				if (avcodec_open2(vc, video_codec, NULL) == 0)
				{
					self->has_video = true;
					self->video_base.num = video_stream->time_base.num;
					self->video_base.den = video_stream->time_base.den;
					self->video_stream_index = video_stream_index;
					self->video_context = vc;
					self->video_stream_aspect_ratio.num = video_stream->sample_aspect_ratio.num;
					self->video_stream_aspect_ratio.den = video_stream->sample_aspect_ratio.den;
					sys_atomic_store_u32(&self->orientation,
					                     (uint32_t)calc_orientation_impl(get_display_turn(video_stream)));
				}
				else
				{
					avcodec_free_context(&vc);
					video_stream = NULL;
				}

				if (self->has_video && self->hw_device_ctx != NULL && !self->hw_decode_guard_held)
				{
					self->hw_decode_guard_held = true;
					if (sys_atomic_add_u32(&g_hw_decode_sessions, 1u) == 0u)
					{
						sys_guard_set(pf_settings(), SYS_GUARD_HW_VIDEO_DECODE, true);
					}
					df_log(df_cs("df_av_format_decoder_init_streams"), df_cs("hardware video decode active"));
				}
			}
		}
	}

	if (!video_only)
	{
		const AVCodec* aud_decoder = NULL;
		const int32_t aud_stream = av_find_best_stream(fc, AVMEDIA_TYPE_AUDIO, audio_track, video_stream_index,
		                                               &aud_decoder, 0);

		if (aud_stream >= 0)
		{
			audio_stream = fc->streams[aud_stream];
			if (audio_stream != NULL && audio_stream->codecpar != NULL && aud_decoder != NULL)
			{
				AVCodecContext* ac = avcodec_alloc_context3(aud_decoder);
				if (ac != NULL)
				{
					avcodec_parameters_to_context(ac, audio_stream->codecpar);
					ac->workaround_bugs = FF_BUG_AUTODETECT;
					ac->request_sample_fmt = AV_SAMPLE_FMT_S16;
					ac->pkt_timebase = audio_stream->time_base;

					if (avcodec_open2(ac, aud_decoder, NULL) == 0)
					{
						self->has_audio = true;
						self->audio_base.num = audio_stream->time_base.num;
						self->audio_base.den = audio_stream->time_base.den;
						self->audio_stream_index = aud_stream;
						self->audio_context = ac;
					}
					else
					{
						avcodec_free_context(&ac);
						audio_stream = NULL;
					}
				}
			}
		}
	}

	for (size_t i = 0; i < self->streams.count; ++i)
	{
		df_av_stream_info* st = (df_av_stream_info*)df_array_at(&self->streams, i);
		st->is_playing = st->index == self->audio_stream_index || st->index == self->video_stream_index;
	}

	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		const int32_t index = (int32_t)i;
		if (fc->streams[i] != NULL && index != self->video_stream_index && index != self->audio_stream_index)
		{
			fc->streams[i]->discard = AVDISCARD_ALL;
		}
	}

	int64_t origin = INT64_MAX;
	if (video_stream != NULL && video_stream->start_time != AV_NOPTS_VALUE)
	{
		const int64_t t = av_rescale_q(video_stream->start_time, video_stream->time_base, AV_TIME_BASE_Q);
		if (t < origin)
		{
			origin = t;
		}
	}
	if (audio_stream != NULL && audio_stream->start_time != AV_NOPTS_VALUE)
	{
		const int64_t t = av_rescale_q(audio_stream->start_time, audio_stream->time_base, AV_TIME_BASE_Q);
		if (t < origin)
		{
			origin = t;
		}
	}
	if (origin == INT64_MAX)
	{
		origin = fc->start_time != AV_NOPTS_VALUE ? fc->start_time : 0;
	}
	if (origin < 0)
	{
		origin = 0;
	}

	self->time_origin = origin;
	self->video_start_time = video_stream != NULL ? av_rescale_q(origin, AV_TIME_BASE_Q, video_stream->time_base) : 0;
	self->audio_start_time = audio_stream != NULL ? av_rescale_q(origin, AV_TIME_BASE_Q, audio_stream->time_base) : 0;

	double end_time_context = 0.0;
	double end_time_video = 0.0;
	double end_time_audio = 0.0;
	if (fc->duration != AV_NOPTS_VALUE)
	{
		end_time_context = calc_duration_tb(fc->duration, AV_NOPTS_VALUE);
	}
	if (video_stream != NULL && video_stream->duration != AV_NOPTS_VALUE)
	{
		end_time_video = calc_duration_q(video_stream->duration, video_stream->time_base, AV_NOPTS_VALUE);
	}
	if (audio_stream != NULL && audio_stream->duration != AV_NOPTS_VALUE)
	{
		end_time_audio = calc_duration_q(audio_stream->duration, audio_stream->time_base, AV_NOPTS_VALUE);
	}

	double max_end = end_time_context > end_time_video ? end_time_context : end_time_video;
	if (end_time_audio > max_end)
	{
		max_end = end_time_audio;
	}
	self->start_time = 0.0;
	self->end_time = self->start_time + max_end;
}

df_audio_resampler* df_av_format_decoder_make_audio_resampler(const df_av_format_decoder* self)
{
	df_audio_info info = df_av_format_decoder_audio_info(self);
	df_audio_resampler* r = df_audio_resampler_create(&info);
	df_audio_info_free(&info);
	return r;
}

dd_string df_av_format_decoder_path(const df_av_format_decoder* self)
{
	return self != NULL ? self->path : df_string_empty();
}

bool df_av_format_decoder_seek(df_av_format_decoder* self, double wanted)
{
	if (self == NULL)
	{
		return false;
	}
	clear_sequential_frame_bracket(self);

	AVFormatContext* fc = self->format_context;
	if (fc == NULL)
	{
		return false;
	}

	const int64_t target = (int64_t)(wanted * (double)AV_TIME_BASE) + self->time_origin;
	const int64_t file_min = INT64_MIN;
	const int64_t end_ts = (int64_t)(self->end_time * (double)AV_TIME_BASE) + self->time_origin;
	const int64_t file_max = target > end_ts ? target : end_ts;

	int32_t ret = avformat_seek_file(fc, -1, file_min, target, target, 0);
	if (ret < 0)
	{
		ret = avformat_seek_file(fc, -1, file_min, target, file_max, 0);
	}

	self->eof = ret == AVERROR_EOF;
	return ret >= 0;
}

static int32_t read_frame_status(AVFormatContext* fc, AVPacket* pkt)
{
	const int32_t status = av_read_frame(fc, pkt);
	return g_test_read_frame_status != NULL ? g_test_read_frame_status(g_test_read_frame_status_ctx, status) : status;
}

df_av_packet* df_av_format_decoder_read_packet(df_av_format_decoder* self)
{
	if (self == NULL || self->format_context == NULL || self->eof)
	{
		return NULL;
	}

	df_av_packet* result = df_av_packet_create();
	if (result == NULL)
	{
		self->read_failed = true;
		df_log_once(df_cs("read_packet"), df_cs("Cannot allocate a packet: the rest of the stream is left out"));
		return NULL;
	}

	const int32_t ret = read_frame_status(self->format_context, result->pkt);
	if (ret == AVERROR_EOF)
	{
		self->eof = true;
		result->eof = true;
		return result;
	}
	if (ret != 0)
	{
		self->read_failed = true;
		df_log_once(df_cs("read_packet"), df_cs("Cannot read a packet: the rest of the stream is left out"));
		df_av_packet_release(result);
		return NULL;
	}
	return result;
}

bool df_av_format_decoder_read_failed(const df_av_format_decoder* self)
{
	return self != NULL && self->read_failed;
}

/* ---- Metadata extraction & info ------------------------------------------------------------------------------ */

static void populate_properties(const AVFormatContext* ctx, struct df_file_scan_result* result, bool with_tags)
{
	if (ctx == NULL)
	{
		return;
	}
	result->nb_streams = ctx->nb_streams;
	result->duration = (int32_t)llround(calc_duration_tb(ctx->duration, AV_NOPTS_VALUE));

	const bool is_mov = ctx->iformat != NULL && txt_str_starts(df_cs(ctx->iformat->name), df_cs("mov"));
	const AVDictionaryEntry* tag = NULL;

	while (with_tags && (tag = av_dict_get(ctx->metadata, "", tag, AV_DICT_IGNORE_SUFFIX)) != NULL)
	{
		const dd_string key = df_cs(tag->key);
		if (txt_icmp(key, df_cs("xmp")) == 0 || txt_icmp(key, df_cs("id3v2_priv.XMP")) == 0)
		{
			const df_bytes* packet = unescape_xmp(tag->value);
			if (packet != NULL)
			{
				df_array_clear(&result->xmp_packet);
				(void)df_array_append(&result->xmp_packet, df_bytes_view(packet));
				result->has_xmp_packet = true;
				df_bytes_release(packet);
			}
		}
		else if (is_mov && txt_icmp(key, df_cs("rating")) == 0)
		{
			df_metadata_kv row;
			memset(&row, 0, sizeof row);
			row.key = df_cs("itunes_advisory");
			row.value = df_cs(tag->value);
			(void)df_metadata_kv_list_add(&result->ffmpeg_metadata, &row);
		}
		else
		{
			df_metadata_kv row;
			memset(&row, 0, sizeof row);
			row.key = key;
			row.value = df_cs(tag->value);
			(void)df_metadata_kv_list_add(&result->ffmpeg_metadata, &row);
		}
	}
}

static void populate_audio_properties(const AVStream* s, struct df_file_scan_result* result)
{
	const AVCodecParameters* codec = s->codecpar;
	if (codec != NULL && codec->codec_type == AVMEDIA_TYPE_AUDIO)
	{
		const dd_string name = short_codec_name(codec);
		if (name.len != 0)
		{
			result->audio_codec = name;
		}
		result->audio_sample_rate = codec->sample_rate;
		result->audio_channels = (uint16_t)codec->ch_layout.nb_channels;
		result->audio_sample_type = coded_sample_type(codec);
	}
}

static void populate_video_properties(const AVStream* s, struct df_file_scan_result* result)
{
	const AVCodecParameters* codec = s->codecpar;
	if (codec != NULL && codec->codec_type == AVMEDIA_TYPE_VIDEO)
	{
		const dd_string name = short_codec_name(codec);
		if (name.len != 0)
		{
			result->video_codec = name;
		}
		result->width = (uint32_t)codec->width;
		result->height = (uint32_t)codec->height;

		AVRational sar = codec->sample_aspect_ratio;
		if (sar.num == 0 || sar.den == 0 || sar.num == sar.den)
		{
			sar = s->sample_aspect_ratio;
		}
		if (sar.num > 0 && sar.den > 0 && sar.num != sar.den && codec->width > 0 && codec->height > 0)
		{
			const int64_t w = (int64_t)codec->width;
			result->height = (uint32_t)df_mul_div(w, (int64_t)sar.den * (int64_t)codec->height, (int64_t)sar.num * w);
		}

		const dd_string pf = own_pixel_format(codec->format);
		if (pf.len != 0)
		{
			result->pixel_format = pf;
		}

		const AVPixFmtDescriptor* desc = codec->format == AV_PIX_FMT_NONE
		                                     ? NULL
		                                     : av_pix_fmt_desc_get((enum AVPixelFormat)codec->format);
		if (desc != NULL)
		{
			result->picture.bit_depth = (uint32_t)df_clamp_i32(desc->comp[0].depth, 0, 255);
			result->picture.alpha = (desc->flags & AV_PIX_FMT_FLAG_ALPHA) != 0 ? 1u : 0u;
		}

		if (codec->color_primaries > AVCOL_PRI_RESERVED0 && codec->color_primaries <= 0xFF)
		{
			result->colour_primaries = (uint8_t)codec->color_primaries;
		}
		if (codec->color_trc > AVCOL_TRC_RESERVED0 && codec->color_trc <= 0xFF)
		{
			result->colour_transfer = (uint8_t)codec->color_trc;
		}

		const AVRational rate = (s->avg_frame_rate.num > 0 && s->avg_frame_rate.den > 0) ? s->avg_frame_rate
		                                                                                 : s->r_frame_rate;
		if (rate.num > 0 && rate.den > 0)
		{
			result->frame_rate = (float)av_q2d(rate);
		}

		result->orientation = calc_orientation_impl(get_display_turn(s));
	}
}

void df_av_format_decoder_extract_metadata(const df_av_format_decoder* self, struct df_file_scan_result* sr,
                                           bool with_tags)
{
	if (self == NULL || sr == NULL)
	{
		return;
	}
	const AVFormatContext* fc = self->format_context;
	if (fc != NULL)
	{
		populate_properties(fc, sr, with_tags);
		const AVStream* audio_stream = NULL;
		const AVStream* video_stream = NULL;

		if (sr->cover_art == NULL)
		{
			sr->cover_art = load_encoded_cover_art(fc);
		}

		for (uint32_t i = 0; i < fc->nb_streams; ++i)
		{
			const AVStream* stream = fc->streams[i];
			if (stream == NULL || stream->codecpar == NULL)
			{
				continue;
			}
			const bool is_cover_art = (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
			const enum AVMediaType ct = stream->codecpar->codec_type;
			if (ct == AVMEDIA_TYPE_VIDEO && !is_cover_art && video_stream == NULL)
			{
				video_stream = stream;
			}
			if (ct == AVMEDIA_TYPE_AUDIO && audio_stream == NULL)
			{
				audio_stream = stream;
			}
		}

		if (audio_stream != NULL)
		{
			populate_audio_properties(audio_stream, sr);
		}
		if (video_stream != NULL)
		{
			populate_video_properties(video_stream, sr);
		}

		if (video_stream != NULL && video_stream->codecpar != NULL &&
		    video_stream->codecpar->codec_id == AV_CODEC_ID_DVVIDEO)
		{
			const txt_date dv_date = read_dv_rec_datetime(self->format_context, video_stream->index);
			if (dv_date.intervals != 0)
			{
				int64_t utc = 0;
				if (sys_local_to_utc((int64_t)dv_date.intervals, &utc) == DD_OK)
				{
					sr->created_utc = utc;
				}
			}
		}

		if (fc->bit_rate > 0)
		{
			char br_buf[64];
			sr->bitrate = df_intern(df_format_bit_rate(fc->bit_rate, dd_slice_of(br_buf, sizeof br_buf)));
		}

		if (fc->duration != AV_NOPTS_VALUE)
		{
			sr->duration = (int32_t)llround(calc_duration_tb(fc->duration, AV_NOPTS_VALUE));
		}

		if (self->video_context != NULL)
		{
			sr->orientation = df_av_format_decoder_orientation(self);
		}
	}

	if (df_is_rendered_audio_stream(self->reader.ctx))
	{
		df_av_media_info native;
		df_av_media_info_init(&native);
		df_av_format_decoder_info(self, &native);
		sr->audio_codec = native.audio_codec;
		sr->bitrate = df_string_empty();
		if (with_tags)
		{
			for (size_t i = 0; i < native.metadata.count; ++i)
			{
				const df_metadata_block* block = (const df_metadata_block*)df_array_at(&native.metadata, i);
				if (block->standard == DF_METADATA_FFMPEG || block->standard == DF_METADATA_MEDIA)
				{
					for (size_t j = 0; j < block->values.items.count; ++j)
					{
						const df_metadata_kv* row = (const df_metadata_kv*)df_array_at(&block->values.items, j);
						(void)df_metadata_kv_list_add(&sr->ffmpeg_metadata, row);
					}
				}
			}
		}
		df_av_media_info_free(&native);
	}
}

int64_t df_av_format_decoder_bitrate(const df_av_format_decoder* self)
{
	return (self != NULL && self->format_context != NULL) ? self->format_context->bit_rate : 0;
}

const df_image* df_av_format_decoder_cover_art(const df_av_format_decoder* self)
{
	return self != NULL ? self->cover_art : NULL;
}

void df_av_format_decoder_info(const df_av_format_decoder* self, df_av_media_info* out)
{
	if (out == NULL)
	{
		return;
	}
	df_av_media_info_init(out);
	if (self == NULL)
	{
		return;
	}

	const df_video_info vid_info = df_av_format_decoder_video_information(self);
	for (size_t i = 0; i < self->streams.count; ++i)
	{
		const df_av_stream_info* src = (const df_av_stream_info*)df_array_at(&self->streams, i);
		df_av_stream_info* dst = (df_av_stream_info*)df_array_push(&out->streams);
		if (dst != NULL)
		{
			(void)df_av_stream_info_copy(dst, src);
		}
	}

	out->has_multiple_audio_streams = self->has_multiple_audio_streams;
	out->has_audio = self->has_audio;
	out->has_video = self->has_video;
	out->bitrate = self->bitrate;
	out->start = self->start_time;
	out->end = self->end_time;
	out->cover_art = df_image_retain(self->cover_art);
	out->render_dimensions = vid_info.render_dimensions;
	out->display_dimensions = vid_info.display_dimensions;
	out->display_orientation = df_av_format_decoder_orientation(self);
	out->video_frame_rate = df_av_format_decoder_video_frame_rate(self);

	const AVFormatContext* ctx = self->format_context;
	if (ctx != NULL)
	{
		df_metadata_block ff_block;
		df_metadata_block_init(&ff_block, DF_METADATA_FFMPEG);
		const AVDictionaryEntry* tag = NULL;

		while ((tag = av_dict_get(ctx->metadata, "", tag, AV_DICT_IGNORE_SUFFIX)) != NULL)
		{
			const dd_string key = df_cs(tag->key);
			if (txt_icmp(key, df_cs("id3v2_priv.XMP")) == 0 || txt_icmp(key, df_cs("xmp")) == 0)
			{
				const df_bytes* packet = unescape_xmp(tag->value);
				if (packet != NULL)
				{
					df_metadata_block xmp_block;
					df_metadata_block_init(&xmp_block, DF_METADATA_XMP);
					xmp_block.bytes = packet->len;
					(void)df_metadata_xmp_to_info(df_bytes_view(packet), &xmp_block.values, &xmp_block.parsed, NULL);
					enum
					{
						MAX_RAW_XMP = 256 * 1024
					};
					const size_t raw_len = packet->len < MAX_RAW_XMP ? packet->len : MAX_RAW_XMP;
					xmp_block.raw = df_bytes_make(dd_view_u8_make(df_bytes_view(packet).p, raw_len));
					df_metadata_block* slot = (df_metadata_block*)df_array_push(&out->metadata);
					if (slot != NULL)
					{
						*slot = xmp_block;
					}
					else
					{
						df_metadata_block_free(&xmp_block);
					}
					df_bytes_release(packet);
				}
			}
			else
			{
				df_metadata_kv row;
				memset(&row, 0, sizeof row);
				row.key = key;
				row.value = df_cs(tag->value);
				(void)df_metadata_kv_list_add(&ff_block.values, &row);
			}
		}

		df_metadata_block* ff_slot = (df_metadata_block*)df_array_push(&out->metadata);
		if (ff_slot != NULL)
		{
			*ff_slot = ff_block;
		}
		else
		{
			df_metadata_block_free(&ff_block);
		}

		bool video_properties_set = false;
		for (uint32_t i = 0; i < ctx->nb_streams; ++i)
		{
			const AVStream* stream = ctx->streams[i];
			const AVCodecParameters* codec = stream->codecpar;
			if (codec == NULL)
			{
				continue;
			}
			if (codec->codec_type == AVMEDIA_TYPE_VIDEO && (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0 &&
			    !video_properties_set)
			{
				video_properties_set = true;
				const dd_string name = short_codec_name(codec);
				if (name.len != 0)
				{
					out->video_codec = name;
				}
				const dd_string fmt = own_pixel_format(codec->format);
				if (fmt.len != 0)
				{
					out->pixel_format = fmt;
				}
			}
			else if (codec->codec_type == AVMEDIA_TYPE_AUDIO)
			{
				const dd_string name = short_codec_name(codec);
				if (name.len != 0)
				{
					out->audio_codec = name;
				}
				out->audio_sample_rate = codec->sample_rate;
				out->audio_channels = codec->ch_layout.nb_channels;
				out->audio_sample_type = coded_sample_type(codec);
			}
		}

		if (self->media_scan != NULL)
		{
			df_array stream_ids;
			df_array_init(&stream_ids, sizeof(uint64_t));
			if (df_array_reserve(&stream_ids, out->streams.count) == DD_OK)
			{
				for (size_t i = 0; i < out->streams.count; ++i)
				{
					const df_av_stream_info* row = (const df_av_stream_info*)df_array_at(&out->streams, i);
					const AVStream* st = (row->index >= 0 && row->index < (int32_t)ctx->nb_streams)
					                         ? ctx->streams[row->index]
					                         : NULL;
					uint64_t* id_slot = (uint64_t*)df_array_push(&stream_ids);
					if (id_slot != NULL)
					{
						*id_slot = st != NULL ? (uint64_t)st->id : UINT64_MAX;
					}
				}
				const dd_view_u64 ids_view = dd_view_u64_make((const uint64_t*)stream_ids.p, stream_ids.count);
				df_overlay_media_scan(self->media_scan, out, ids_view);
			}
			df_array_free(&stream_ids);
		}
	}

	df_describe_rendered_audio_stream(self->reader.ctx, out);
}

/* ---- Subtitles ----------------------------------------------------------------------------------------------- */

static void script_of_codec(const AVCodecContext* c, df_subtitle_script* out)
{
	df_subtitle_script_free(out);
	df_subtitle_script_init(out);
	if (c != NULL && c->subtitle_header != NULL && c->subtitle_header_size > 0)
	{
		df_parse_ass_header(dd_string_make(c->subtitle_header, (size_t)c->subtitle_header_size), out);
	}
}

static AVCodecContext* open_subtitle_decoder(const AVStream* stream)
{
	if (stream == NULL || stream->codecpar == NULL || stream->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE)
	{
		return NULL;
	}
	const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
	if (codec == NULL)
	{
		return NULL;
	}
	AVCodecContext* c = avcodec_alloc_context3(codec);
	if (c == NULL)
	{
		return NULL;
	}
	if (avcodec_parameters_to_context(c, stream->codecpar) < 0)
	{
		avcodec_free_context(&c);
		return NULL;
	}
	c->pkt_timebase = stream->time_base;
	c->sub_charenc_mode = FF_SUB_CHARENC_MODE_IGNORE;
	if (avcodec_open2(c, codec, NULL) != 0)
	{
		avcodec_free_context(&c);
		return NULL;
	}
	return c;
}

dd_string df_subtitle_text_as_utf8(dd_string bytes, dd_arena* arena)
{
	const bool has_bom = (bytes.len >= 3 && bytes.p[0] == 0xEF && bytes.p[1] == 0xBB && bytes.p[2] == 0xBF) ||
	                     (bytes.len >= 2 && bytes.p[0] == 0xFF && bytes.p[1] == 0xFE) ||
	                     (bytes.len >= 2 && bytes.p[0] == 0xFE && bytes.p[1] == 0xFF);
	if (has_bom || txt_utf8_valid(bytes))
	{
		return bytes;
	}

	static const uint16_t high[32] = {
		0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
		0x2039, 0x0152, 0x8D,   0x017D, 0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
		0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178,
	};

	const size_t max_bytes = bytes.len * 3 + 1;
	dd_slice_u8 buf = dd_arena_bytes(arena, max_bytes);
	if (buf.p == NULL)
	{
		return bytes;
	}

	size_t out_len = 0;
	for (size_t i = 0; i < bytes.len; ++i)
	{
		const uint8_t c = bytes.p[i];
		const uint32_t cp = c < 0x80u ? c : (c < 0xA0u ? high[c - 0x80u] : c);
		const size_t n = txt_utf8_encode(cp, dd_slice_u8_make(buf.p + out_len, buf.len - out_len));
		out_len += n;
	}
	return dd_string_make(buf.p, out_len);
}

static void to_subtitle_events(const AVSubtitle* sub, int64_t packet_pts, double packet_duration, int64_t origin,
                               const df_subtitle_script* script, ld_size canvas, bool forced_stream, int32_t gen,
                               df_array* out_events)
{
	const int64_t pts = sub->pts != AV_NOPTS_VALUE ? sub->pts : packet_pts;
	if (pts == AV_NOPTS_VALUE)
	{
		return;
	}

	const double base = (double)(pts - origin) / (double)AV_TIME_BASE;
	const double start = base + (double)sub->start_display_time / 1000.0;
	double end = (sub->end_display_time != 0 && sub->end_display_time != UINT32_MAX)
	                 ? base + (double)sub->end_display_time / 1000.0
	                 : 0.0;
	if (end <= start && packet_duration > 0.0)
	{
		end = base + packet_duration;
	}

	if (sub->num_rects == 0)
	{
		df_subtitle_event* clear = (df_subtitle_event*)df_array_push(out_events);
		if (clear != NULL)
		{
			df_subtitle_event_init(clear);
			clear->start = start;
			clear->end = start;
			clear->gen = gen;
		}
		return;
	}

	df_subtitle_event pictures;
	df_subtitle_event_init(&pictures);

	dd_arena utf8_arena;
	dd_arena_init_growable(&utf8_arena, df_alloc(), 4096);

	for (uint32_t i = 0; i < sub->num_rects; ++i)
	{
		const AVSubtitleRect* rect = sub->rects[i];
		if (rect == NULL)
		{
			continue;
		}
		const bool forced = forced_stream || (rect->flags & AV_SUBTITLE_FLAG_FORCED) != 0;

		if (rect->type == SUBTITLE_BITMAP && rect->w > 0 && rect->h > 0 && rect->w <= 8192 && rect->h <= 8192 &&
		    rect->data[0] != NULL && rect->data[1] != NULL && rect->linesize[0] >= rect->w)
		{
			df_subtitle_image* image = (df_subtitle_image*)df_array_push(&pictures.images);
			if (image != NULL)
			{
				df_subtitle_image_init(image);
				image->rect.left = rect->x;
				image->rect.top = rect->y;
				image->rect.right = rect->x + rect->w;
				image->rect.bottom = rect->y + rect->h;

				const size_t total = (size_t)rect->w * (size_t)rect->h;
				if (df_array_reserve(&image->indices, total) == DD_OK)
				{
					image->indices.count = total;
					for (int32_t y = 0; y < rect->h; ++y)
					{
						memcpy(image->indices.p + (size_t)y * (size_t)rect->w,
						       rect->data[0] + (ptrdiff_t)y * rect->linesize[0], (size_t)rect->w);
					}
				}
				const int32_t ncolors = df_clamp_i32(rect->nb_colors, 0, 256);
				if (ncolors > 0 && df_array_reserve(&image->palette, (size_t)ncolors) == DD_OK)
				{
					image->palette.count = (size_t)ncolors;
					memcpy(image->palette.p, rect->data[1], (size_t)ncolors * sizeof(uint32_t));
				}
				pictures.forced = pictures.forced || forced;
			}
		}
		else if ((rect->type == SUBTITLE_ASS && rect->ass != NULL) ||
		         (rect->type == SUBTITLE_TEXT && rect->text != NULL))
		{
			df_subtitle_text text;
			df_subtitle_text_init(&text);

			if (rect->type == SUBTITLE_ASS)
			{
				const df_ass_event_fields fields = df_split_ass_event(df_cs(rect->ass));
				const df_subtitle_style st = df_subtitle_script_style(script, fields.style);
				df_parse_ass_dialogue(fields.text, &st, &text);
				if (fields.margin_l > 0)
				{
					text.margin_l = fields.margin_l;
				}
				if (fields.margin_r > 0)
				{
					text.margin_r = fields.margin_r;
				}
				if (fields.margin_v > 0)
				{
					text.margin_v = fields.margin_v;
				}
			}
			else
			{
				const df_subtitle_style st = df_subtitle_script_style(script, df_string_empty());
				df_parse_ass_dialogue(df_string_empty(), &st, &text);
				df_subtitle_run* run = (df_subtitle_run*)df_array_push(&text.runs);
				if (run != NULL)
				{
					memset(run, 0, sizeof *run);
					run->text = df_intern(df_cs(rect->text));
					run->color = st.primary;
					run->bold = st.bold;
					run->italic = st.italic;
				}
			}

			for (size_t r = 0; r < text.runs.count; ++r)
			{
				df_subtitle_run* run = (df_subtitle_run*)df_array_at(&text.runs, r);
				const dd_string u8 = df_subtitle_text_as_utf8(run->text, &utf8_arena);
				if (u8.p != run->text.p)
				{
					run->text = df_intern(u8);
				}
			}

			if (text.runs.count == 0)
			{
				df_subtitle_text_free(&text);
				continue;
			}

			df_subtitle_event* ev = (df_subtitle_event*)df_array_push(out_events);
			if (ev != NULL)
			{
				df_subtitle_event_init(ev);
				ev->start = start;
				ev->end = end > start ? end : start + 5.0;
				ev->gen = gen;
				ev->forced = forced;
				ev->has_text = true;
				ev->text = text;
			}
			else
			{
				df_subtitle_text_free(&text);
			}
		}
	}

	dd_arena_free(&utf8_arena);

	if (pictures.images.count > 0)
	{
		pictures.start = start;
		pictures.end = end > start ? end : start + 3600.0;
		pictures.gen = gen;
		pictures.canvas = canvas;
		df_subtitle_event* ev = (df_subtitle_event*)df_array_push(out_events);
		if (ev != NULL)
		{
			*ev = pictures;
		}
		else
		{
			df_subtitle_event_free(&pictures);
		}
	}
	else
	{
		df_subtitle_event_free(&pictures);
	}
}

bool df_av_format_decoder_open_subtitle_stream(df_av_format_decoder* self, int32_t stream_index)
{
	if (self == NULL)
	{
		return false;
	}
	avcodec_free_context(&self->subtitle_context);
	self->subtitle_stream_index = -1;

	AVFormatContext* fc = self->format_context;
	if (fc == NULL || stream_index < 0 || stream_index >= (int32_t)fc->nb_streams)
	{
		return false;
	}

	AVStream* stream = fc->streams[stream_index];
	self->subtitle_context = open_subtitle_decoder(stream);
	if (self->subtitle_context == NULL)
	{
		return false;
	}

	self->subtitle_stream_index = stream_index;
	self->subtitle_base.num = stream->time_base.num;
	self->subtitle_base.den = stream->time_base.den;
	script_of_codec(self->subtitle_context, &self->subtitle_script);
	self->subtitle_canvas.width = self->subtitle_context->width;
	self->subtitle_canvas.height = self->subtitle_context->height;
	self->subtitle_forced = (stream->disposition & AV_DISPOSITION_FORCED) != 0;
	stream->discard = AVDISCARD_DEFAULT;

	for (size_t i = 0; i < self->streams.count; ++i)
	{
		df_av_stream_info* st = (df_av_stream_info*)df_array_at(&self->streams, i);
		if (st->index == stream_index)
		{
			st->is_playing = true;
		}
	}
	return true;
}

int32_t df_av_format_decoder_subtitle_stream_id(const df_av_format_decoder* self)
{
	return self != NULL ? self->subtitle_stream_index : -1;
}

const df_subtitle_script* df_av_format_decoder_subtitle_script_info(const df_av_format_decoder* self)
{
	return self != NULL ? &self->subtitle_script : NULL;
}

void df_av_format_decoder_decode_subtitle(df_av_format_decoder* self, const df_av_packet* packet, int32_t gen,
                                          df_array* out_events)
{
	if (self == NULL || self->subtitle_context == NULL || packet == NULL || packet->pkt == NULL ||
	    packet->pkt->stream_index != self->subtitle_stream_index || out_events == NULL)
	{
		return;
	}

	AVSubtitle sub;
	memset(&sub, 0, sizeof sub);
	int got = 0;
	if (avcodec_decode_subtitle2(self->subtitle_context, &sub, &got, packet->pkt) < 0 || got == 0)
	{
		return;
	}

	if (self->subtitle_context->width > 0 && self->subtitle_context->height > 0)
	{
		self->subtitle_canvas.width = self->subtitle_context->width;
		self->subtitle_canvas.height = self->subtitle_context->height;
	}

	const AVRational time_base = {self->subtitle_base.num, self->subtitle_base.den};
	const int64_t pts = (packet->pkt->pts != AV_NOPTS_VALUE && time_base.den != 0)
	                        ? av_rescale_q(packet->pkt->pts, time_base, AV_TIME_BASE_Q)
	                        : AV_NOPTS_VALUE;
	const double duration = (packet->pkt->duration > 0 && time_base.den != 0)
	                            ? (double)packet->pkt->duration * av_q2d(time_base)
	                            : 0.0;

	to_subtitle_events(&sub, pts, duration, self->time_origin, &self->subtitle_script, self->subtitle_canvas,
	                   self->subtitle_forced, gen, out_events);
	avsubtitle_free(&sub);
}

void df_av_format_decoder_flush_subtitles(df_av_format_decoder* self)
{
	if (self != NULL && self->subtitle_context != NULL)
	{
		avcodec_flush_buffers(self->subtitle_context);
	}
}

void df_subtitle_file_init(df_subtitle_file* sf)
{
	memset(sf, 0, sizeof *sf);
	df_subtitle_script_init(&sf->script);
	df_array_init(&sf->events, sizeof(df_subtitle_event));
}

void df_subtitle_file_free(df_subtitle_file* sf)
{
	if (sf == NULL)
	{
		return;
	}
	df_subtitle_script_free(&sf->script);
	for (size_t i = 0; i < sf->events.count; ++i)
	{
		df_subtitle_event_free((df_subtitle_event*)df_array_at(&sf->events, i));
	}
	df_array_free(&sf->events);
	memset(sf, 0, sizeof *sf);
}

void df_decode_subtitle_file(dd_string path, df_subtitle_file* out)
{
	if (out == NULL)
	{
		return;
	}
	df_subtitle_file_init(out);

	static const uint64_t max_bytes = UINT64_C(128) * 1024 * 1024;
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;

	sys_file f;
	memset(&f, 0, sizeof f);
	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return;
	}
	uint64_t fsize = 0;
	const dd_status sz_st = sys_file_size(&f, &fsize, NULL);
	sys_file_close(&f);
	if (sz_st != DD_OK || fsize == 0 || fsize > max_bytes)
	{
		return;
	}

	char url[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of(url, sizeof url), path);

	AVFormatContext* fc = NULL;
	if (avformat_open_input(&fc, url, NULL, NULL) < 0)
	{
		return;
	}

	if (avformat_find_stream_info(fc, NULL) < 0)
	{
		avformat_close_input(&fc);
		return;
	}

	const int32_t index = av_find_best_stream(fc, AVMEDIA_TYPE_SUBTITLE, -1, -1, NULL, 0);
	if (index < 0)
	{
		avformat_close_input(&fc);
		return;
	}

	AVCodecContext* context = open_subtitle_decoder(fc->streams[index]);
	if (context == NULL)
	{
		avformat_close_input(&fc);
		return;
	}

	script_of_codec(context, &out->script);
	ld_size canvas = {context->width, context->height};
	const AVStream* stream = fc->streams[index];
	const bool forced = (stream->disposition & AV_DISPOSITION_FORCED) != 0;
	AVPacket* packet = av_packet_alloc();

	enum
	{
		MAX_SUBTITLE_EVENTS = 100000
	};

	while (packet != NULL && av_read_frame(fc, packet) >= 0 && out->events.count < MAX_SUBTITLE_EVENTS)
	{
		if (packet->stream_index == index)
		{
			AVSubtitle sub;
			memset(&sub, 0, sizeof sub);
			int got = 0;
			if (avcodec_decode_subtitle2(context, &sub, &got, packet) >= 0 && got != 0)
			{
				if (context->width > 0 && context->height > 0)
				{
					canvas.width = context->width;
					canvas.height = context->height;
				}
				const int64_t pts = packet->pts != AV_NOPTS_VALUE
				                        ? av_rescale_q(packet->pts, stream->time_base, AV_TIME_BASE_Q)
				                        : AV_NOPTS_VALUE;
				const double duration = packet->duration > 0 ? (double)packet->duration * av_q2d(stream->time_base)
				                                             : 0.0;
				to_subtitle_events(&sub, pts, duration, 0, &out->script, canvas, forced, 0, &out->events);
				avsubtitle_free(&sub);
			}
		}
		av_packet_unref(packet);
	}

	av_packet_free(&packet);
	avcodec_free_context(&context);
	avformat_close_input(&fc);

	df_end_replaced_pictures(&out->events);
	out->canvas = canvas;
}

/* ---- Video & audio stream queries ---------------------------------------------------------------------------- */

static bool is_yuv_format(enum AVPixelFormat f)
{
	return f == AV_PIX_FMT_YUV420P || f == AV_PIX_FMT_YUVJ420P;
}

bool df_av_format_decoder_has_audio(const df_av_format_decoder* self)
{
	return self != NULL ? self->has_audio : false;
}

bool df_av_format_decoder_has_video(const df_av_format_decoder* self)
{
	return self != NULL ? self->has_video : false;
}

int32_t df_av_format_decoder_video_stream_id(const df_av_format_decoder* self)
{
	return self != NULL ? self->video_stream_index : -1;
}

int32_t df_av_format_decoder_audio_stream_id(const df_av_format_decoder* self)
{
	return self != NULL ? self->audio_stream_index : -1;
}

df_video_info df_av_format_decoder_video_information(const df_av_format_decoder* self)
{
	df_video_info result;
	memset(&result, 0, sizeof result);
	result.format = AV_PIX_FMT_NONE;

	if (self != NULL && self->video_context != NULL)
	{
		AVRational ar = self->video_context->sample_aspect_ratio;
		if (ar.num == 0 || ar.den == 0 || ar.den == ar.num)
		{
			ar.num = self->video_stream_aspect_ratio.num;
			ar.den = self->video_stream_aspect_ratio.den;
		}
		if (ar.num != 0 && ar.den != 0)
		{
			result.aspect_ratio.width = ar.num;
			result.aspect_ratio.height = ar.den;
		}
		if (ar.num == 0 || ar.den == 0 || ar.den == ar.num)
		{
			result.display_dimensions.width = self->video_context->width;
			result.display_dimensions.height = self->video_context->height;
		}
		else
		{
			const int64_t width = (int64_t)self->video_context->width;
			const int64_t height = df_mul_div(width, (int64_t)ar.den * (int64_t)self->video_context->height,
			                                  (int64_t)ar.num * width);
			result.display_dimensions.width = (int32_t)width;
			result.display_dimensions.height = (int32_t)height;
		}
		result.render_dimensions.width = self->video_context->width;
		result.render_dimensions.height = self->video_context->height;
		result.format = self->video_context->pix_fmt;
		result.is_yuv = is_yuv_format(self->video_context->pix_fmt);
	}
	return result;
}

dd_orientation df_av_format_decoder_orientation(const df_av_format_decoder* self)
{
	if (self == NULL)
	{
		return DD_ORIENTATION_TOP_LEFT;
	}
	return (dd_orientation)sys_atomic_load_u32(&self->orientation);
}

double df_av_format_decoder_video_frame_rate(const df_av_format_decoder* self)
{
	if (self == NULL || self->format_context == NULL || self->video_stream_index < 0)
	{
		return 0.0;
	}
	const AVRational guessed = av_guess_frame_rate(self->format_context,
	                                               self->format_context->streams[self->video_stream_index], NULL);
	return (guessed.num > 0 && guessed.den > 0) ? av_q2d(guessed) : 0.0;
}

double df_av_format_decoder_video_average_frame_rate(const df_av_format_decoder* self)
{
	if (self == NULL || self->format_context == NULL || self->video_stream_index < 0)
	{
		return 0.0;
	}
	const AVRational average = self->format_context->streams[self->video_stream_index]->avg_frame_rate;
	return (average.num > 0 && average.den > 0) ? av_q2d(average) : 0.0;
}

df_audio_info df_av_format_decoder_audio_info(const df_av_format_decoder* self)
{
	df_audio_info result;
	df_audio_info_init(&result);
	if (self != NULL && self->audio_context != NULL)
	{
		result.channel_layout = df_av_copy_channel_layout(&self->audio_context->ch_layout);
		result.sample_rate = (uint32_t)self->audio_context->sample_rate;
		result.sample_fmt = df_av_from_sample_format(self->audio_context->sample_fmt);
	}
	return result;
}

double df_av_format_decoder_start_time(const df_av_format_decoder* self)
{
	return self != NULL ? self->start_time : 0.0;
}

double df_av_format_decoder_end_time(const df_av_format_decoder* self)
{
	return self != NULL ? self->end_time : 0.0;
}

double df_av_format_decoder_to_video_seconds(const df_av_format_decoder* self, int64_t vt)
{
	if (self == NULL)
	{
		return 0.0;
	}
	const AVRational base = {self->video_base.num, self->video_base.den};
	return calc_duration_q(vt, base, self->video_start_time);
}

/* ---- Frame extraction & orientation -------------------------------------------------------------------------- */

void df_av_decoder_update_orientation(df_av_format_decoder* self, const AVFrame* frame)
{
	if (frame == NULL)
	{
		return;
	}
	const AVFrameSideData* side_data = av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX);
	if (side_data != NULL)
	{
		sys_atomic_store_u32(&self->orientation, (uint32_t)calc_orientation_impl(
													 turn_from_display_matrix(side_data->data, side_data->size)));
	}
}

double df_av_decoder_field_period(const df_av_format_decoder* self, const AVFrame* frame, df_av_rational base)
{
	if (frame->duration > 0 && base.num > 0 && base.den > 0)
	{
		return (double)frame->duration * (double)base.num / (double)base.den / 2.0;
	}
	const double rate = df_av_format_decoder_video_average_frame_rate(self);
	if (rate > 0.0)
	{
		return 0.5 / rate;
	}
	return 0.5 / 25.0;
}

static double field_period(const df_av_format_decoder* self, const AVFrame* frame, df_av_rational base)
{
	return df_av_decoder_field_period(self, frame, base);
}

static bool scale_sequential_frame(df_av_format_decoder* self, df_image** dest_surface, ld_size max_dim,
                                   const df_av_frame* frame)
{
	if (self->scaler == NULL)
	{
		self->scaler = df_av_scaler_create();
		if (self->scaler == NULL)
		{
			return false;
		}
	}
	return df_av_scaler_scale_frame(self->scaler, frame->frm, dest_surface, max_dim, frame->time, frame->orientation,
	                                self->video_stream_aspect_ratio, false, NULL, false);
}

static bool decode_frame(df_av_format_decoder* self, df_image** dest_surface, AVCodecContext* ctx,
                         const AVPacket* packet, ld_size max_dim)
{
	if (df_av_try_send_packet(ctx, packet) != 0)
	{
		return false;
	}

	AVFrame* frame = av_frame_alloc();
	if (frame == NULL)
	{
		return false;
	}

	if (avcodec_receive_frame(ctx, frame) != 0)
	{
		av_frame_free(&frame);
		return false;
	}

	const int64_t pts = df_av_pts_correction_guess(&self->pts_vid, frame->best_effort_timestamp, frame->pts,
	                                               frame->pkt_dts, frame->duration);
	double time = df_av_format_decoder_to_video_seconds(self, pts);
	if (frame->repeat_pict != 0)
	{
		time += 1.0 / 25.0;
	}

	if (self->scaler == NULL)
	{
		self->scaler = df_av_scaler_create();
		if (self->scaler == NULL)
		{
			av_frame_free(&frame);
			return false;
		}
	}

	const bool ok = df_av_scaler_scale_frame(self->scaler, frame, dest_surface, max_dim, time,
	                                         df_av_format_decoder_orientation(self), self->video_stream_aspect_ratio,
	                                         false, NULL, false);
	av_frame_free(&frame);
	return ok;
}

static void accept_nearest_frame(df_av_format_decoder* self, df_av_frame* frame, double wanted_time, double tolerance,
                                 df_av_nearest_frame_choice* choice, df_av_frame* best, df_av_frame* best_previous,
                                 df_av_frame* last)
{
	const int64_t pts = df_av_pts_correction_guess(&self->pts_vid, frame->frm->best_effort_timestamp, frame->frm->pts,
	                                               frame->frm->pkt_dts, frame->frm->duration);
	const double time = df_av_format_decoder_to_video_seconds(self, pts);
	frame->time = time;
	frame->orientation = df_av_format_decoder_orientation(self);

	if (time <= wanted_time || self->sequential_prev == NULL)
	{
		df_av_frame_release(self->sequential_prev);
		self->sequential_prev = df_av_frame_copy(frame);
	}
	if (time >= wanted_time)
	{
		df_av_frame_release(self->sequential_next);
		self->sequential_next = df_av_frame_copy(frame);
	}

	if (df_av_nearest_frame_choice_consider(choice, time, wanted_time, tolerance))
	{
		av_frame_unref(best->frm);
		av_frame_ref(best->frm, frame->frm);
		av_frame_unref(best_previous->frm);
		if (last->frm->data[0] != NULL)
		{
			av_frame_ref(best_previous->frm, last->frm);
		}
	}

	av_frame_unref(last->frm);
	av_frame_ref(last->frm, frame->frm);
}

static bool decode_nearest_frame(df_av_format_decoder* self, df_image** dest_surface, ld_size max_dim,
                                 double wanted_time, double tolerance, const df_cancel* abandon, uint32_t abandon_gen)
{
	if (!self->has_video || self->video_context == NULL)
	{
		return false;
	}
	AVCodecContext* ctx = self->video_context;

	if (self->scaler == NULL)
	{
		self->scaler = df_av_scaler_create();
		if (self->scaler == NULL)
		{
			return false;
		}
	}

	df_av_frame* best = df_av_frame_create();
	df_av_frame* best_previous = df_av_frame_create();
	df_av_frame* last = df_av_frame_create();
	df_av_frame* frame = df_av_frame_create();
	if (best == NULL || best_previous == NULL || last == NULL || frame == NULL)
	{
		df_av_frame_release(best);
		df_av_frame_release(best_previous);
		df_av_frame_release(last);
		df_av_frame_release(frame);
		return false;
	}

	df_av_nearest_frame_choice choice = df_av_nearest_frame_choice_make();
	enum
	{
		MAX_PACKETS = 8192
	};

	for (int32_t i = 0; i < MAX_PACKETS && !choice.reached && !df_app_is_closing(); ++i)
	{
		const df_av_packet* packet = df_av_format_decoder_read_packet(self);
		if (packet == NULL || packet->eof)
		{
			if (packet != NULL && packet->eof && df_should_drain_delayed_video_frames_at_eof(&choice))
			{
				if (df_av_try_send_packet(ctx, NULL) == 0)
				{
					while (!choice.reached && avcodec_receive_frame(ctx, frame->frm) == 0)
					{
						accept_nearest_frame(self, frame, wanted_time, tolerance, &choice, best, best_previous, last);
						av_frame_unref(frame->frm);
					}
					avcodec_flush_buffers(ctx);
				}
			}
			df_av_packet_release(packet);
			break;
		}

		if (packet->pkt->stream_index != self->video_stream_index)
		{
			df_av_packet_release(packet);
			continue;
		}

		const int32_t sent = df_av_try_send_packet(ctx, packet->pkt);
		df_av_packet_release(packet);
		if (sent != 0)
		{
			continue;
		}

		while (!choice.reached && avcodec_receive_frame(ctx, frame->frm) == 0)
		{
			accept_nearest_frame(self, frame, wanted_time, tolerance, &choice, best, best_previous, last);
			av_frame_unref(frame->frm);
		}

		if (choice.found && abandon != NULL && df_cancelled(abandon, abandon_gen))
		{
			break;
		}
	}

	bool ok = false;
	if (choice.found)
	{
		const AVFrame* previous = best_previous->frm->data[0] != NULL ? best_previous->frm : NULL;
		const bool second_field = df_av_is_interlaced(best->frm) &&
		                          (wanted_time - choice.best_time) >=
		                              field_period(self, best->frm, self->video_base) / 2.0;

		ok = df_av_scaler_scale_frame(self->scaler, best->frm, dest_surface, max_dim, choice.best_time,
		                              df_av_format_decoder_orientation(self), self->video_stream_aspect_ratio, false,
		                              previous, second_field);
	}

	df_av_frame_release(best);
	df_av_frame_release(best_previous);
	df_av_frame_release(last);
	df_av_frame_release(frame);
	return ok;
}

bool df_av_format_decoder_extract_seek_frame(df_av_format_decoder* self, df_image** dest_surface, ld_size max_dim,
                                             double pos_numerator, double pos_denominator, const df_cancel* abandon,
                                             uint32_t abandon_gen)
{
	if (self == NULL || !self->has_video || self->video_context == NULL)
	{
		return false;
	}

	const double start = self->start_time;
	const double len = self->end_time - start;
	const double x = df_clamp_f64(pos_numerator, 0.0, pos_denominator);
	const double denom = pos_denominator > 1.0 ? pos_denominator : 1.0;
	const double wanted_time = start + floor(x * len / denom);

	df_av_format_decoder_seek(self, wanted_time);
	avcodec_flush_buffers(self->video_context);
	df_av_pts_correction_clear(&self->pts_vid);

	return decode_nearest_frame(self, dest_surface, max_dim, wanted_time, 0.0, abandon, abandon_gen);
}

bool df_av_format_decoder_extract_thumbnail(df_av_format_decoder* self, df_image** dest_surface, ld_size max_dim,
                                            double pos_numerator, double pos_denominator, bool exact_frame,
                                            double tolerance_fraction, const df_cancel* abandon, uint32_t abandon_gen)
{
	if (self == NULL || !self->has_video || self->video_context == NULL)
	{
		return false;
	}

	bool success = false;
	const double duration = self->end_time - self->start_time;
	const double time_wanted = duration * pos_numerator / pos_denominator;

	if (duration > 0.0)
	{
		bool seek_success = df_av_format_decoder_seek(self, time_wanted);
		if (seek_success)
		{
			avcodec_flush_buffers(self->video_context);
			df_av_pts_correction_clear(&self->pts_vid);
		}
		else
		{
			seek_success = time_wanted <= 2.0;
		}

		if (seek_success)
		{
			if (exact_frame)
			{
				const double tol = duration * (tolerance_fraction > 0.0 ? tolerance_fraction : 0.0);
				success = decode_nearest_frame(self, dest_surface, max_dim, time_wanted, tol, abandon, abandon_gen);
			}
			else
			{
				for (int32_t i = 0; i < 1024 && !success && !df_app_is_closing(); ++i)
				{
					const df_av_packet* packet = df_av_format_decoder_read_packet(self);
					if (packet == NULL || packet->eof)
					{
						if (packet != NULL && packet->eof)
						{
							success = decode_frame(self, dest_surface, self->video_context, NULL, max_dim);
							avcodec_flush_buffers(self->video_context);
						}
						df_av_packet_release(packet);
						break;
					}
					if (packet->pkt->stream_index == self->video_stream_index)
					{
						success = decode_frame(self, dest_surface, self->video_context, packet->pkt, max_dim);
					}
					df_av_packet_release(packet);
				}
			}
		}
	}

	return success;
}

bool df_av_format_decoder_extract_frame_at(df_av_format_decoder* self, df_image** dest_surface, ld_size max_dim,
                                           double wanted_time, double tolerance_seconds, const df_cancel* abandon,
                                           uint32_t abandon_gen)
{
	if (self == NULL || !self->has_video || self->video_context == NULL)
	{
		return false;
	}

	const double start = self->start_time;
	const double max_end = self->end_time > start ? self->end_time : start;
	const double target = df_clamp_f64(wanted_time, start, max_end);

	if (self->sequential_prev != NULL && fabs(self->sequential_prev->time - target) <= tolerance_seconds)
	{
		self->sequential_time = self->sequential_prev->time;
		return scale_sequential_frame(self, dest_surface, max_dim, self->sequential_prev);
	}

	if (self->sequential_next != NULL && fabs(self->sequential_next->time - target) <= tolerance_seconds)
	{
		self->sequential_time = self->sequential_next->time;
		return scale_sequential_frame(self, dest_surface, max_dim, self->sequential_next);
	}

	if (self->sequential_prev != NULL && self->sequential_next != NULL && self->sequential_prev->time <= target &&
	    target <= self->sequential_next->time)
	{
		const df_av_frame* nearest = fabs(self->sequential_prev->time - target) <=
		                                     fabs(self->sequential_next->time - target)
		                                 ? self->sequential_prev
		                                 : self->sequential_next;
		self->sequential_time = nearest->time;
		return scale_sequential_frame(self, dest_surface, max_dim, nearest);
	}

	if (self->sequential_prev != NULL && target < self->sequential_prev->time)
	{
		clear_sequential_frame_bracket(self);
	}
	else if (self->sequential_next != NULL && target > self->sequential_next->time)
	{
		df_av_frame_release(self->sequential_prev);
		self->sequential_prev = self->sequential_next;
		self->sequential_next = NULL;
		self->sequential_time = self->sequential_prev->time;
	}

	static const double max_forward_walk_seconds = 3.0;
	if (self->eof || self->sequential_time < 0.0 || target < self->sequential_time ||
	    target > self->sequential_time + max_forward_walk_seconds)
	{
		if (!df_av_format_decoder_seek(self, target) && target > start + 2.0)
		{
			return false;
		}
		avcodec_flush_buffers(self->video_context);
		df_av_pts_correction_clear(&self->pts_vid);
		clear_sequential_frame_bracket(self);
	}

	df_image* decoded = NULL;
	const double tol = tolerance_seconds > 0.0 ? tolerance_seconds : 0.0;
	if (!decode_nearest_frame(self, &decoded, max_dim, target, tol, abandon, abandon_gen))
	{
		if (self->eof && self->sequential_prev != NULL && self->sequential_prev->time <= target)
		{
			self->sequential_time = self->sequential_prev->time;
			return scale_sequential_frame(self, dest_surface, max_dim, self->sequential_prev);
		}
		self->sequential_time = -1.0;
		return false;
	}

	const double decoded_time = (double)decoded->timestamp / 1000000.0;
	if (self->sequential_prev != NULL &&
	    df_should_use_kept_sequential_frame(self->sequential_prev->time, decoded_time, target))
	{
		df_image_release(decoded);
		self->sequential_time = self->sequential_prev->time;
		return scale_sequential_frame(self, dest_surface, max_dim, self->sequential_prev);
	}

	self->sequential_time = decoded_time;
	df_image_release(*dest_surface);
	*dest_surface = decoded;
	return true;
}

/* ---- Key frames ---------------------------------------------------------------------------------------------- */

struct df_av_key_frame_codec
{
	df_shared shared; /* DF_SHARED_AV_KEY_FRAME_CODEC */
	AVCodecParameters* parameters;
	const AVCodec* decoder;
	AVRational time_base;
	df_av_rational sar;
	dd_orientation orientation;
	uint64_t id;
};

static void key_frame_codec_release_cb(df_shared* s)
{
	struct df_av_key_frame_codec* c = (struct df_av_key_frame_codec*)s;
	avcodec_parameters_free(&c->parameters);
}

const df_av_key_frame_codec* df_av_key_frame_codec_retain(const df_av_key_frame_codec* codec)
{
	return (const df_av_key_frame_codec*)df_shared_retain(codec != NULL ? &codec->shared : NULL);
}

void df_av_key_frame_codec_release(const df_av_key_frame_codec* codec)
{
	df_shared_release(codec != NULL ? &codec->shared : NULL);
}

void df_av_key_frame_init(df_av_key_frame* kf)
{
	memset(kf, 0, sizeof *kf);
}

void df_av_key_frame_free(df_av_key_frame* kf)
{
	if (kf == NULL)
	{
		return;
	}
	df_av_packet_release(kf->packet);
	df_av_packet_release(kf->next);
	memset(kf, 0, sizeof *kf);
}

size_t df_av_key_frame_bytes(const df_av_key_frame* kf)
{
	if (kf == NULL)
	{
		return 0;
	}
	return df_av_packet_queued_bytes(kf->packet) + df_av_packet_queued_bytes(kf->next);
}

bool df_av_format_decoder_read_key_frame(df_av_format_decoder* self, double wanted, bool in_order, df_av_key_frame* out)
{
	if (self == NULL || out == NULL)
	{
		return false;
	}
	df_av_key_frame_init(out);

	AVFormatContext* fc = self->format_context;
	if (fc == NULL || self->video_context == NULL || self->video_stream_index < 0)
	{
		return false;
	}
	AVStream* stream = fc->streams[self->video_stream_index];
	if ((stream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
	{
		return false;
	}

	if (!in_order)
	{
		clear_sequential_frame_bracket(self);
		const int64_t target = (int64_t)(wanted * (double)AV_TIME_BASE) + self->time_origin;
		if (avformat_seek_file(fc, -1, target, target, INT64_MAX, 0) < 0)
		{
			return false;
		}
		self->eof = false;
	}

	enum
	{
		MAX_PACKETS = 4096
	};
	static const int64_t max_bytes = INT64_C(256) * 1024 * 1024;
	static const double rounding = 0.001;
	int64_t read = 0;

	for (int32_t i = 0; i < MAX_PACKETS && read < max_bytes && !decoder_io_should_stop(self); ++i)
	{
		const df_av_packet* packet = df_av_format_decoder_read_packet(self);
		if (packet == NULL || packet->eof)
		{
			df_av_packet_release(packet);
			return false;
		}

		const AVPacket* pkt = packet->pkt;
		read += pkt->size;
		const bool is_picture = pkt->stream_index == self->video_stream_index &&
		                        (pkt->flags & AV_PKT_FLAG_DISCARD) == 0;
		if (!is_picture || (pkt->flags & AV_PKT_FLAG_KEY) == 0)
		{
			df_av_packet_release(packet);
			continue;
		}

		const int64_t ts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
		if (ts == AV_NOPTS_VALUE)
		{
			df_av_packet_release(packet);
			continue;
		}

		const double time = df_av_format_decoder_to_video_seconds(self, ts);
		if (time < wanted - rounding)
		{
			df_av_packet_release(packet);
			continue;
		}

		out->packet = packet;
		out->time = time;
		out->next = NULL;

		const AVCodecParserContext* parser = av_stream_get_parser(stream);
		if (parser != NULL && (parser->picture_structure == AV_PICTURE_STRUCTURE_TOP_FIELD ||
		                       parser->picture_structure == AV_PICTURE_STRUCTURE_BOTTOM_FIELD))
		{
			for (int32_t j = 0; j < MAX_PACKETS && !decoder_io_should_stop(self); ++j)
			{
				const df_av_packet* after = df_av_format_decoder_read_packet(self);
				if (after == NULL || after->eof)
				{
					df_av_packet_release(after);
					break;
				}
				const bool after_pic = after->pkt->stream_index == self->video_stream_index &&
				                       (after->pkt->flags & AV_PKT_FLAG_DISCARD) == 0;
				if (!after_pic)
				{
					df_av_packet_release(after);
					continue;
				}
				out->next = after;
				break;
			}
		}

		return true;
	}

	return false;
}

const df_av_key_frame_codec* df_av_format_decoder_key_frame_codec(const df_av_format_decoder* self)
{
	if (self == NULL || self->format_context == NULL || self->video_context == NULL || self->video_stream_index < 0)
	{
		return NULL;
	}

	const AVStream* stream = self->format_context->streams[self->video_stream_index];
	struct df_av_key_frame_codec* result = (struct df_av_key_frame_codec*)
		df_shared_alloc(sizeof(struct df_av_key_frame_codec), DF_SHARED_AV_KEY_FRAME_CODEC, key_frame_codec_release_cb);
	if (result == NULL)
	{
		return NULL;
	}

	result->parameters = avcodec_parameters_alloc();
	if (result->parameters == NULL || avcodec_parameters_copy(result->parameters, stream->codecpar) < 0)
	{
		df_av_key_frame_codec_release(result);
		return NULL;
	}

	static uint32_t g_key_codec_id = 0;
	result->decoder = self->video_context->codec;
	result->time_base = stream->time_base;
	result->sar = self->video_stream_aspect_ratio;
	result->orientation = df_av_format_decoder_orientation(self);
	result->id = (uint64_t)sys_atomic_add_u32(&g_key_codec_id, 1u) + 1u;
	return result;
}

typedef struct df_key_frame_worker_slot
{
	uint64_t thread_id;
	uint64_t codec_id;
	AVCodecContext* context;
	df_av_scaler* scaler;
	bool in_use;
} df_key_frame_worker_slot;

enum
{
	DF_KEY_FRAME_WORKER_SLOTS = 32
};

static sys_mutex g_key_frame_slots_mutex;
static df_key_frame_worker_slot g_key_frame_slots[DF_KEY_FRAME_WORKER_SLOTS];

df_image* df_av_decode_key_frame(const df_av_key_frame_codec* codec, const df_av_key_frame* frame, ld_size max_dim)
{
	if (codec == NULL || frame == NULL || frame->packet == NULL || codec->decoder == NULL || codec->parameters == NULL)
	{
		return NULL;
	}

	const uint64_t tid = sys_thread_id();
	df_key_frame_worker_slot local_slot;
	memset(&local_slot, 0, sizeof local_slot);
	size_t slot_idx = SIZE_MAX;

	sys_mutex_lock_exclusive(&g_key_frame_slots_mutex);
	for (size_t i = 0; i < DF_KEY_FRAME_WORKER_SLOTS; ++i)
	{
		if (!g_key_frame_slots[i].in_use && g_key_frame_slots[i].thread_id == tid)
		{
			slot_idx = i;
			break;
		}
	}
	if (slot_idx == SIZE_MAX)
	{
		for (size_t i = 0; i < DF_KEY_FRAME_WORKER_SLOTS; ++i)
		{
			if (!g_key_frame_slots[i].in_use && g_key_frame_slots[i].thread_id == 0)
			{
				slot_idx = i;
				break;
			}
		}
	}
	if (slot_idx != SIZE_MAX)
	{
		g_key_frame_slots[slot_idx].in_use = true;
		local_slot = g_key_frame_slots[slot_idx];
	}
	sys_mutex_unlock_exclusive(&g_key_frame_slots_mutex);

	if (local_slot.codec_id != codec->id || local_slot.context == NULL)
	{
		avcodec_free_context(&local_slot.context);
		local_slot.codec_id = 0;

		AVCodecContext* context = avcodec_alloc_context3(codec->decoder);
		if (context == NULL)
		{
			if (slot_idx != SIZE_MAX)
			{
				sys_mutex_lock_exclusive(&g_key_frame_slots_mutex);
				g_key_frame_slots[slot_idx] = local_slot;
				g_key_frame_slots[slot_idx].in_use = false;
				sys_mutex_unlock_exclusive(&g_key_frame_slots_mutex);
			}
			return NULL;
		}

		avcodec_parameters_to_context(context, codec->parameters);
		context->workaround_bugs = FF_BUG_AUTODETECT;
		context->thread_count = 1;
		context->flags2 |= AV_CODEC_FLAG2_SHOW_ALL;
		context->pkt_timebase = codec->time_base;
		const int64_t max_pixels = df_av_codec_pixel_ceiling(codec->decoder->id);
		if (max_pixels > 0)
		{
			context->max_pixels = max_pixels;
		}

		if (avcodec_open2(context, codec->decoder, NULL) != 0)
		{
			avcodec_free_context(&context);
			if (slot_idx != SIZE_MAX)
			{
				sys_mutex_lock_exclusive(&g_key_frame_slots_mutex);
				g_key_frame_slots[slot_idx] = local_slot;
				g_key_frame_slots[slot_idx].in_use = false;
				sys_mutex_unlock_exclusive(&g_key_frame_slots_mutex);
			}
			return NULL;
		}

		local_slot.context = context;
		local_slot.codec_id = codec->id;
		local_slot.thread_id = tid;
	}
	else
	{
		avcodec_flush_buffers(local_slot.context);
	}

	if (local_slot.scaler == NULL)
	{
		local_slot.scaler = df_av_scaler_create_in(df_alloc_process());
	}

	AVFrame* decoded = av_frame_alloc();
	AVFrame* candidate = av_frame_alloc();
	df_image* surface = NULL;

	if (decoded != NULL && candidate != NULL && local_slot.scaler != NULL)
	{
		const int64_t key_pts = frame->packet->pkt->pts;
		bool found = false;
		bool found_key = false;

		if (df_av_try_send_packet(local_slot.context, frame->packet->pkt) >= 0)
		{
			if (frame->next != NULL)
			{
				while (!found_key && avcodec_receive_frame(local_slot.context, candidate) == 0)
				{
					const bool is_key = key_pts == AV_NOPTS_VALUE || candidate->pts == key_pts;
					if (!found || is_key)
					{
						av_frame_unref(decoded);
						av_frame_move_ref(decoded, candidate);
						found = true;
						found_key = is_key;
					}
					else
					{
						av_frame_unref(candidate);
					}
				}
				if (!found_key && df_av_try_send_packet(local_slot.context, frame->next->pkt) == AVERROR(EAGAIN))
				{
					while (!found_key && avcodec_receive_frame(local_slot.context, candidate) == 0)
					{
						const bool is_key = key_pts == AV_NOPTS_VALUE || candidate->pts == key_pts;
						if (!found || is_key)
						{
							av_frame_unref(decoded);
							av_frame_move_ref(decoded, candidate);
							found = true;
							found_key = is_key;
						}
						else
						{
							av_frame_unref(candidate);
						}
					}
					(void)df_av_try_send_packet(local_slot.context, frame->next->pkt);
				}
			}

			avcodec_send_packet(local_slot.context, NULL);
			while (!found_key && avcodec_receive_frame(local_slot.context, candidate) == 0)
			{
				const bool is_key = key_pts == AV_NOPTS_VALUE || candidate->pts == key_pts;
				if (!found || is_key)
				{
					av_frame_unref(decoded);
					av_frame_move_ref(decoded, candidate);
					found = true;
					found_key = is_key;
				}
				else
				{
					av_frame_unref(candidate);
				}
			}

			if (found)
			{
				dd_orientation orientation = codec->orientation;
				const AVFrameSideData* side = av_frame_get_side_data(decoded, AV_FRAME_DATA_DISPLAYMATRIX);
				if (side != NULL)
				{
					orientation = calc_orientation_impl(turn_from_display_matrix(side->data, side->size));
				}

				const int32_t edge = decoded->width > decoded->height ? decoded->width : decoded->height;
				const ld_size bound = {
					max_dim.width < edge ? max_dim.width : edge,
					max_dim.height < edge ? max_dim.height : edge,
				};
				if (!df_av_scaler_scale_frame(local_slot.scaler, decoded, &surface, bound, frame->time, orientation,
				                              codec->sar, false, NULL, false))
				{
					df_image_release(surface);
					surface = NULL;
				}
			}
		}
	}

	av_frame_free(&decoded);
	av_frame_free(&candidate);

	if (slot_idx != SIZE_MAX)
	{
		sys_mutex_lock_exclusive(&g_key_frame_slots_mutex);
		g_key_frame_slots[slot_idx] = local_slot;
		g_key_frame_slots[slot_idx].in_use = false;
		sys_mutex_unlock_exclusive(&g_key_frame_slots_mutex);
	}
	else
	{
		avcodec_free_context(&local_slot.context);
		df_av_scaler_destroy(local_slot.scaler);
	}

	return surface;
}

/* ---- Audio peaks & PCM extraction ---------------------------------------------------------------------------- */

static double read_audio_sample(const uint8_t* base, enum AVSampleFormat packed, int32_t index)
{
	switch ((int32_t)packed)
	{
	case AV_SAMPLE_FMT_U8: return ((int32_t)base[index] - 128) / 128.0;
	case AV_SAMPLE_FMT_S16:
	{
		int16_t v;
		memcpy(&v, base + (size_t)index * sizeof(int16_t), sizeof v);
		return (double)v / 32768.0;
	}
	case AV_SAMPLE_FMT_S32:
	{
		int32_t v;
		memcpy(&v, base + (size_t)index * sizeof(int32_t), sizeof v);
		return (double)v / 2147483648.0;
	}
	case AV_SAMPLE_FMT_FLT:
	{
		float v;
		memcpy(&v, base + (size_t)index * sizeof(float), sizeof v);
		return (double)v;
	}
	case AV_SAMPLE_FMT_DBL:
	{
		double v;
		memcpy(&v, base + (size_t)index * sizeof(double), sizeof v);
		return v;
	}
	default: return 0.0;
	}
}

static int32_t receive_audio_frame(AVCodecContext* context, AVFrame* frame)
{
	const int32_t status = avcodec_receive_frame(context, frame);
	return g_test_audio_receive_status != NULL ? g_test_audio_receive_status(g_test_audio_receive_status_ctx, status)
	                                           : status;
}

df_audio_info df_av_frame_audio_info(const AVFrame* frame, const df_audio_info* fallback)
{
	df_audio_info result;
	df_audio_info_init(&result);
	result.channel_layout = av_channel_layout_check(&frame->ch_layout)
	                            ? df_av_copy_channel_layout(&frame->ch_layout)
	                            : df_channel_layout_retain(fallback->channel_layout);
	result.sample_fmt = frame->format < 0 ? fallback->sample_fmt
	                                      : df_av_from_sample_format((enum AVSampleFormat)frame->format);
	result.sample_rate = frame->sample_rate == 0 ? fallback->sample_rate : (uint32_t)frame->sample_rate;
	return result;
}

static void accumulate_audio_peaks(const AVFrame* frame, df_array* peaks, double samples_per_bucket,
                                   int64_t* sample_index)
{
	const int32_t samples = frame->nb_samples;
	if (samples <= 0 || peaks->count == 0 || samples_per_bucket <= 0.0)
	{
		return;
	}

	const enum AVSampleFormat fmt = (enum AVSampleFormat)frame->format;
	const enum AVSampleFormat packed = av_get_packed_sample_fmt(fmt);
	const int32_t channels = frame->ch_layout.nb_channels > 1 ? frame->ch_layout.nb_channels : 1;
	const uint8_t* base = frame->extended_data != NULL ? frame->extended_data[0] : frame->data[0];
	const int32_t stride = av_sample_fmt_is_planar(fmt) ? 1 : channels;

	if (base != NULL)
	{
		for (int32_t i = 0; i < samples; ++i)
		{
			const size_t bucket = (size_t)((double)(*sample_index + i) / samples_per_bucket);
			if (bucket >= peaks->count)
			{
				break;
			}
			const double level = df_clamp_f64(fabs(read_audio_sample(base, packed, i * stride)), 0.0, 1.0);
			const uint8_t val = (uint8_t)llround(level * 255.0);
			uint8_t* slot = (uint8_t*)df_array_at(peaks, bucket);
			if (val > *slot)
			{
				*slot = val;
			}
		}
	}

	*sample_index += samples;
}

void df_av_format_decoder_extract_audio_peaks(df_av_format_decoder* self, int32_t buckets, const df_cancel* abandon,
                                              uint32_t abandon_gen, df_array* out_peaks)
{
	if (out_peaks == NULL)
	{
		return;
	}
	df_array_clear(out_peaks);

	if (self == NULL || !self->has_audio || self->audio_context == NULL || buckets <= 0)
	{
		return;
	}

	const double duration = self->end_time - self->start_time;
	const int32_t sample_rate = self->audio_context->sample_rate;
	if (duration <= 0.0 || sample_rate <= 0)
	{
		return;
	}

	if (df_array_reserve(out_peaks, (size_t)buckets) != DD_OK)
	{
		return;
	}
	out_peaks->count = (size_t)buckets;
	memset(out_peaks->p, 0, (size_t)buckets);

	const double raw_spb = duration * (double)sample_rate / (double)buckets;
	const double samples_per_bucket = raw_spb > 1.0 ? raw_spb : 1.0;
	int64_t sample_index = 0;

	self->read_failed = false;
	self->io_abandon = abandon;
	self->io_abandon_gen = abandon_gen;

	AVStream* vid_stream = (self->format_context != NULL && self->video_stream_index >= 0)
	                           ? self->format_context->streams[self->video_stream_index]
	                           : NULL;
	const enum AVDiscard prev_discard = vid_stream != NULL ? vid_stream->discard : AVDISCARD_NONE;
	if (vid_stream != NULL)
	{
		vid_stream->discard = AVDISCARD_ALL;
	}

	AVFrame* frm = av_frame_alloc();
	if (frm != NULL)
	{
		for (;;)
		{
			if (df_app_is_closing() || (abandon != NULL && df_cancelled(abandon, abandon_gen)))
			{
				df_array_clear(out_peaks);
				break;
			}

			const df_av_packet* packet = df_av_format_decoder_read_packet(self);
			if (packet == NULL || packet->eof)
			{
				int32_t status = df_av_try_send_packet(self->audio_context, NULL);
				if (status == AVERROR(EAGAIN))
				{
					while ((status = receive_audio_frame(self->audio_context, frm)) == 0)
					{
						accumulate_audio_peaks(frm, out_peaks, samples_per_bucket, &sample_index);
						av_frame_unref(frm);
					}
					status = df_av_try_send_packet(self->audio_context, NULL);
				}
				if (status < 0 && status != AVERROR_EOF)
				{
					df_log_once(df_cs("extract_audio_peaks"), df_cs("Cannot drain waveform decoder"));
				}
				else
				{
					while ((status = receive_audio_frame(self->audio_context, frm)) == 0)
					{
						accumulate_audio_peaks(frm, out_peaks, samples_per_bucket, &sample_index);
						av_frame_unref(frm);
					}
					if (status != AVERROR(EAGAIN) && status != AVERROR_EOF)
					{
						df_log_once(df_cs("extract_audio_peaks"), df_cs("Cannot decode waveform samples"));
					}
				}
				df_av_packet_release(packet);
				break;
			}

			if (packet->pkt->stream_index != self->audio_stream_index)
			{
				df_av_packet_release(packet);
				continue;
			}

			int32_t status = df_av_try_send_packet(self->audio_context, packet->pkt);
			if (status == AVERROR(EAGAIN))
			{
				int32_t rstat = 0;
				while ((rstat = receive_audio_frame(self->audio_context, frm)) == 0)
				{
					accumulate_audio_peaks(frm, out_peaks, samples_per_bucket, &sample_index);
					av_frame_unref(frm);
				}
				status = df_av_try_send_packet(self->audio_context, packet->pkt);
			}
			df_av_packet_release(packet);

			if (status < 0)
			{
				df_log_once(df_cs("extract_audio_peaks"), df_cs("Cannot submit waveform packet"));
				continue;
			}

			int32_t rstat = 0;
			while ((rstat = receive_audio_frame(self->audio_context, frm)) == 0)
			{
				accumulate_audio_peaks(frm, out_peaks, samples_per_bucket, &sample_index);
				av_frame_unref(frm);
			}
			if (rstat != AVERROR(EAGAIN) && rstat != AVERROR_EOF)
			{
				df_log_once(df_cs("extract_audio_peaks"), df_cs("Cannot decode waveform samples"));
			}
		}
		av_frame_free(&frm);
	}

	if (vid_stream != NULL)
	{
		vid_stream->discard = prev_discard;
	}
	self->io_abandon = NULL;
	self->io_abandon_gen = 0;
}

void df_av_format_decoder_extract_audio_pcm(df_av_format_decoder* self, int32_t sample_rate, double max_seconds,
                                            const df_cancel* abandon, uint32_t abandon_gen, df_array* out_pcm)
{
	df_av_format_decoder_extract_audio_pcm_range(self, sample_rate, 0.0, max_seconds, abandon, abandon_gen, out_pcm);
}

typedef struct df_pcm_extract_ctx
{
	SwrContext* swr;
	df_audio_info stream_format;
	df_audio_info input_format;
	const df_channel_layout* out_layout;
	int32_t sample_rate;
	double wanted_start;
	size_t wanted_frames;
	df_array* result;
	df_array converted;
	bool finished;
	bool failed;
	bool has_next_dest;
	int64_t next_dest_frame;
} df_pcm_extract_ctx;

enum
{
	DF_PCM_CHANNELS = 2
};

static int32_t pcm_drain_frame(df_pcm_extract_ctx* ctx, const AVFrame* frame, double frame_time)
{
	if (ctx->swr == NULL)
	{
		return 0;
	}
	const int32_t capacity = swr_get_out_samples(ctx->swr, frame != NULL ? frame->nb_samples : 0);
	if (capacity < 0)
	{
		df_log(df_cs("extract_audio_pcm_range"), df_cs("Cannot size PCM resampling output"));
		ctx->failed = true;
		ctx->finished = true;
		return 0;
	}
	if (capacity == 0)
	{
		return 0;
	}

	const size_t needed = (size_t)capacity * DF_PCM_CHANNELS;
	if (df_array_reserve(&ctx->converted, needed) != DD_OK)
	{
		ctx->failed = true;
		ctx->finished = true;
		return 0;
	}
	ctx->converted.count = needed;

	uint8_t* out_ptr = ctx->converted.p;
	const uint8_t* const* in_ptr = frame != NULL ? (const uint8_t* const*)frame->extended_data : NULL;
	const double delayed_frames = frame != NULL
	                                  ? (double)swr_get_delay(ctx->swr, (int64_t)ctx->input_format.sample_rate *
	                                                                        ctx->sample_rate) /
	                                        (double)ctx->input_format.sample_rate
	                                  : 0.0;
	const int32_t produced = swr_convert(ctx->swr, &out_ptr, capacity, in_ptr, frame != NULL ? frame->nb_samples : 0);
	if (produced < 0)
	{
		df_log(df_cs("extract_audio_pcm_range"), df_cs("Cannot resample PCM frame"));
		ctx->failed = true;
		ctx->finished = true;
		return 0;
	}
	if (produced == 0)
	{
		return 0;
	}

	static const double placement_limit = 1.0e15;
	const int64_t source_frames = (int64_t)produced;
	const double offset_frames = (frame_time - ctx->wanted_start) * (double)ctx->sample_rate - delayed_frames;
	const int64_t timestamp_frame = isfinite(offset_frames)
	                                    ? (int64_t)llround(
											  df_clamp_f64(offset_frames, -placement_limit, placement_limit))
	                                    : 0;

	int64_t destination_frame = (ctx->has_next_dest && ctx->next_dest_frame > timestamp_frame) ? ctx->next_dest_frame
	                                                                                           : timestamp_frame;
	const int64_t output_end = destination_frame + source_frames;
	int64_t source_frame = 0;

	if (destination_frame < 0)
	{
		source_frame = source_frames < -destination_frame ? source_frames : -destination_frame;
		destination_frame = 0;
	}

	const int64_t room_raw = (int64_t)ctx->wanted_frames - destination_frame;
	const int64_t room = room_raw > 0 ? room_raw : 0;
	const int64_t avail = source_frames - source_frame;
	const int64_t take = avail < room ? avail : room;
	if (take > 0)
	{
		memcpy(ctx->result->p + (size_t)destination_frame * DF_PCM_CHANNELS * sizeof(int16_t),
		       ctx->converted.p + (size_t)source_frame * DF_PCM_CHANNELS * sizeof(int16_t),
		       (size_t)take * DF_PCM_CHANNELS * sizeof(int16_t));
	}

	ctx->has_next_dest = true;
	ctx->next_dest_frame = output_end;
	if (destination_frame >= (int64_t)ctx->wanted_frames || destination_frame + take >= (int64_t)ctx->wanted_frames)
	{
		ctx->finished = true;
	}
	return produced;
}

static void pcm_drain_tail(df_pcm_extract_ctx* ctx)
{
	while (!ctx->finished && ctx->swr != NULL)
	{
		const double next_time = ctx->wanted_start +
		                         (double)(ctx->has_next_dest ? ctx->next_dest_frame : 0) / (double)ctx->sample_rate;
		if (pcm_drain_frame(ctx, NULL, next_time) == 0)
		{
			break;
		}
	}
}

static void pcm_receive_frames(df_av_format_decoder* self, df_pcm_extract_ctx* ctx, AVFrame* frm)
{
	int32_t status = AVERROR(EAGAIN);
	while (!ctx->finished && (status = receive_audio_frame(self->audio_context, frm)) == 0)
	{
		if (g_test_audio_pcm_frame != NULL)
		{
			g_test_audio_pcm_frame(g_test_audio_pcm_frame_ctx, frm);
		}
		df_audio_info format = df_av_frame_audio_info(frm, &ctx->stream_format);
		if (ctx->swr == NULL || !df_audio_info_eq(&format, &ctx->input_format))
		{
			pcm_drain_tail(ctx);
			if (ctx->finished)
			{
				df_audio_info_free(&format);
				break;
			}
			swr_free(&ctx->swr);
			if (format.channel_layout == NULL || format.sample_rate == 0 ||
			    swr_alloc_set_opts2(&ctx->swr, df_channel_layout_handle(ctx->out_layout), AV_SAMPLE_FMT_S16,
			                        ctx->sample_rate, df_channel_layout_handle(format.channel_layout),
			                        df_av_to_sample_format(format.sample_fmt), (int32_t)format.sample_rate, 0,
			                        NULL) < 0 ||
			    ctx->swr == NULL || swr_init(ctx->swr) < 0)
			{
				df_log(df_cs("extract_audio_pcm_range"),
				       df_cs("Cannot configure PCM resampling for decoded frame format"));
				ctx->failed = true;
				ctx->finished = true;
				df_audio_info_free(&format);
				break;
			}
			df_audio_info_free(&ctx->input_format);
			ctx->input_format = format;
		}
		else
		{
			df_audio_info_free(&format);
		}

		const int64_t pts = df_av_pts_correction_guess(&self->pts_aud, frm->best_effort_timestamp, frm->pts,
		                                               frm->pkt_dts, frm->duration);
		const AVRational audio_tb = {self->audio_base.num, self->audio_base.den};
		const double frame_time = calc_duration_q(pts, audio_tb, self->audio_start_time);
		pcm_drain_frame(ctx, frm, frame_time);
		av_frame_unref(frm);
	}

	if (!ctx->finished && status != AVERROR(EAGAIN) && status != AVERROR_EOF)
	{
		df_log_once(df_cs("extract_audio_pcm_range"), df_cs("Cannot decode PCM samples"));
	}
}

void df_av_format_decoder_extract_audio_pcm_range(df_av_format_decoder* self, int32_t sample_rate, double start_seconds,
                                                  double duration_seconds, const df_cancel* abandon,
                                                  uint32_t abandon_gen, df_array* out_pcm)
{
	if (out_pcm == NULL)
	{
		return;
	}
	df_array_clear(out_pcm);

	static const double max_range_seconds = 60.0;
	enum
	{
		MAX_SAMPLE_RATE = 384000
	};
	const double max_timestamp_seconds = (double)INT64_MAX / (double)AV_TIME_BASE;

	if (self == NULL || !self->has_audio || self->audio_context == NULL || sample_rate <= 0 ||
	    sample_rate > MAX_SAMPLE_RATE || !isfinite(start_seconds) || !isfinite(duration_seconds) ||
	    start_seconds < 0.0 || duration_seconds <= 0.0 || duration_seconds > max_range_seconds ||
	    start_seconds > max_timestamp_seconds - duration_seconds)
	{
		return;
	}

	const df_channel_layout* layout = df_av_get_def_channel_layout(DF_PCM_CHANNELS);
	if (layout == NULL)
	{
		return;
	}

	const double wanted_start = start_seconds > 0.0 ? start_seconds : 0.0;
	const double wanted_frames_double = ceil(duration_seconds * (double)sample_rate);
	if (wanted_frames_double > (double)(SIZE_MAX / DF_PCM_CHANNELS))
	{
		df_channel_layout_release(layout);
		return;
	}

	const size_t wanted_frames = (size_t)wanted_frames_double;
	if (df_array_reserve(out_pcm, wanted_frames * DF_PCM_CHANNELS) != DD_OK)
	{
		df_channel_layout_release(layout);
		return;
	}
	out_pcm->count = wanted_frames * DF_PCM_CHANNELS;
	memset(out_pcm->p, 0, out_pcm->count * sizeof(int16_t));

	df_pcm_extract_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.stream_format = df_av_format_decoder_audio_info(self);
	df_audio_info_init(&ctx.input_format);
	ctx.out_layout = layout;
	ctx.sample_rate = sample_rate;
	ctx.wanted_start = wanted_start;
	ctx.wanted_frames = wanted_frames;
	ctx.result = out_pcm;
	df_array_init(&ctx.converted, sizeof(int16_t));

	self->read_failed = false;
	self->io_abandon = abandon;
	self->io_abandon_gen = abandon_gen;

	df_av_format_decoder_seek(self, wanted_start);
	avcodec_flush_buffers(self->audio_context);
	df_av_pts_correction_clear(&self->pts_aud);

	AVStream* vid_stream = (self->format_context != NULL && self->video_stream_index >= 0)
	                           ? self->format_context->streams[self->video_stream_index]
	                           : NULL;
	const enum AVDiscard prev_discard = vid_stream != NULL ? vid_stream->discard : AVDISCARD_NONE;
	if (vid_stream != NULL)
	{
		vid_stream->discard = AVDISCARD_ALL;
	}

	AVFrame* frm = av_frame_alloc();
	if (frm == NULL)
	{
		ctx.failed = true;
	}

	while (!ctx.finished && frm != NULL)
	{
		if (df_app_is_closing() || (abandon != NULL && df_cancelled(abandon, abandon_gen)))
		{
			ctx.failed = true;
			break;
		}

		const df_av_packet* packet = df_av_format_decoder_read_packet(self);
		if (packet == NULL || packet->eof)
		{
			df_av_packet_release(packet);
			break;
		}

		if (packet->pkt->stream_index != self->audio_stream_index)
		{
			df_av_packet_release(packet);
			continue;
		}

		int32_t status = df_av_try_send_packet(self->audio_context, packet->pkt);
		if (status == AVERROR(EAGAIN))
		{
			pcm_receive_frames(self, &ctx, frm);
			if (ctx.finished)
			{
				df_av_packet_release(packet);
				break;
			}
			status = df_av_try_send_packet(self->audio_context, packet->pkt);
		}
		df_av_packet_release(packet);

		if (status < 0)
		{
			df_log_once(df_cs("extract_audio_pcm_range"), df_cs("Cannot submit PCM packet"));
			continue;
		}

		pcm_receive_frames(self, &ctx, frm);
	}

	if (!ctx.finished && !ctx.failed && frm != NULL)
	{
		int32_t status = df_av_try_send_packet(self->audio_context, NULL);
		if (status == AVERROR(EAGAIN))
		{
			pcm_receive_frames(self, &ctx, frm);
			status = df_av_try_send_packet(self->audio_context, NULL);
		}
		if (status < 0 && status != AVERROR_EOF)
		{
			df_log_once(df_cs("extract_audio_pcm_range"), df_cs("Cannot drain PCM decoder"));
		}
		pcm_receive_frames(self, &ctx, frm);
		pcm_drain_tail(&ctx);
	}

	if (ctx.failed)
	{
		df_array_clear(out_pcm);
	}

	av_frame_free(&frm);
	if (vid_stream != NULL)
	{
		vid_stream->discard = prev_discard;
	}
	self->io_abandon = NULL;
	self->io_abandon_gen = 0;

	swr_free(&ctx.swr);
	df_array_free(&ctx.converted);
	df_audio_info_free(&ctx.stream_format);
	df_audio_info_free(&ctx.input_format);
	df_channel_layout_release(layout);
}

struct df_file_load_result df_av_format_decoder_render_frame(df_av_format_decoder* self, const df_av_frame* frame_in)
{
	struct df_file_load_result result;
	memset(&result, 0, sizeof result);

	if (self == NULL || self->video_context == NULL || frame_in == NULL)
	{
		return result;
	}

	if (self->scaler == NULL)
	{
		self->scaler = df_av_scaler_create();
		if (self->scaler == NULL)
		{
			return result;
		}
	}

	df_image* s = NULL;
	if (df_av_scaler_scale_av_frame(self->scaler, frame_in, &s) && s != NULL)
	{
		result.s = s;
		result.success = s->pixels.width > 0 && s->pixels.height > 0;
	}
	else
	{
		df_image_release(s);
	}
	return result;
}
