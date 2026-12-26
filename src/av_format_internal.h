// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Internal shared definitions between av_format.c (demuxer, decoder, key frames, audio extraction)
// and av_format_convert.c (audio resampler, video scaler, HDR tone mapping, still decode, lossless remuxing).

#ifndef DF_AV_FORMAT_INTERNAL_H
#define DF_AV_FORMAT_INTERNAL_H

#include "av_format.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/settings.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/timecode.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct df_channel_layout
{
	df_shared shared; /* DF_SHARED_CHANNEL_LAYOUT */
	AVChannelLayout layout;
};

struct df_tone_map_lut
{
	df_shared shared; /* DF_SHARED_TONE_MAP_LUT */
	int32_t size;
	df_array rgba; /* uint16_t */
};

struct df_av_packet
{
	df_shared shared; /* DF_SHARED_AV_PACKET */
	AVPacket* pkt;
	int32_t seek_ver;
	bool eof;
};

struct df_av_frame
{
	df_shared shared; /* DF_SHARED_AV_FRAME */
	double time;
	int32_t gen;
	dd_orientation orientation;
	bool eof;
	AVFrame* frm;
	const df_image* surface;         /* retained */
	const df_tone_map_lut* tone_map; /* retained */
	dd_yuv_matrix matrix;
	dd_chroma_siting siting;
};

struct df_av_format_decoder
{
	AVFormatContext* format_context;
	dd_string path; /* interned */
	bool eof;
	bool read_failed; /* the last extraction's read ended early on an error, not at the end of the file */

	df_av_pts_correction pts_vid;
	df_av_pts_correction pts_aud;

	sys_file owned_file;
	bool has_owned_file;
	dd_file_reader reader;
	uint64_t reader_pos;
	struct df_rendered_audio_stream* owned_rendered_stream;
	const lf_media_scan_result* media_scan;

	AVCodecContext* subtitle_context;
	int32_t subtitle_stream_index;
	df_av_rational subtitle_base;
	df_subtitle_script subtitle_script;
	ld_size subtitle_canvas;
	bool subtitle_forced;

	df_av_scaler* scaler;
	df_av_scaler* presentation_scaler;
	bool allow_gpu_conversion;
	bool gpu_presentation; /* render device available when the UI requested playback */

	AVCodecContext* video_context;
	AVCodecContext* audio_context;
	AVBufferRef* hw_device_ctx;
	bool hw_decode_guard_held;

	bool has_video;
	bool has_audio;
	bool has_multiple_audio_streams;

	int32_t video_stream_index;
	int32_t audio_stream_index;
	int64_t bitrate;

	df_array streams; /* df_av_stream_info */
	const df_image* cover_art;

	double start_time;
	double end_time;
	uint32_t orientation; /* dd_orientation, accessed atomically via sys_atomic_*_u32 */

	double sequential_time;
	const df_av_frame* sequential_prev;
	const df_av_frame* sequential_next;

	const df_av_frame* field_history;
	int32_t field_history_gen;

	/* A hardware picture comes into memory a picture behind its copy: the one pending here was queued
	   into download's ring and is read out when the next is queued, or once there are no more packets. */
	df_av_hw_download download;
	df_av_frame* download_pending;
	int32_t download_slot;
	AVFrame* download_view;

	/* The clock the video decode keeps up with (df_av_format_decoder_set_video_deadline), and the time of the
	   last picture passed on, of that generation. */
	double video_deadline;
	int32_t video_deadline_gen;
	double video_kept_time;

	df_av_rational video_base;
	df_av_rational audio_base;
	df_av_rational video_stream_aspect_ratio;

	int64_t video_start_time;
	int64_t audio_start_time;
	int64_t time_origin;

	const df_cancel* io_abandon;
	uint32_t io_abandon_gen;
};

enum AVSampleFormat df_av_to_sample_format(df_audio_sample_t sample_fmt);
df_audio_sample_t df_av_from_sample_format(enum AVSampleFormat format);
const df_channel_layout* df_av_copy_channel_layout(const AVChannelLayout* src);
df_audio_info df_av_frame_audio_info(const AVFrame* frame, const df_audio_info* fallback);

int32_t df_av_try_send_packet(AVCodecContext* avctx, const AVPacket* avpkt);
bool df_av_is_closing(void);
double df_av_calc_duration_q(int64_t t, AVRational base, int64_t start);
void df_av_decoder_update_orientation(df_av_format_decoder* self, const AVFrame* frame);
double df_av_decoder_field_period(const df_av_format_decoder* self, const AVFrame* frame, df_av_rational base);

int64_t df_av_codec_working_bytes_per_pixel(enum AVCodecID codec_id);
int64_t df_av_codec_pixel_ceiling(enum AVCodecID codec_id);
AVDictionary** df_av_alloc_stream_probe_options(const AVFormatContext* fc);
void df_av_free_stream_probe_options(AVDictionary*** opts, uint32_t count);
bool df_av_reject_over_budget_codec_working(struct df_load_diagnostic* diagnostic, enum AVCodecID codec_id,
                                            ld_size source_dimensions, dd_string format);

bool df_av_frame_uses_alpha(const AVFrame* frame);
dd_string df_av_normalize_still_extension_hint(dd_string extension_hint, dd_slice_u8 out);
bool df_av_tga_declares_alpha(dd_view_u8 data, dd_string extension_hint);
ld_size df_av_hinted_tga_dimensions(dd_view_u8 data, dd_string extension_hint);
bool df_av_reject_hinted_over_budget_still(struct df_load_diagnostic* diagnostic, dd_view_u8 data,
                                           dd_string extension_hint);
void df_av_decoder_drop_download(df_av_format_decoder* self);

/* Test seam hooks (defined in av_format.c, also read by av_format_convert.c). */
extern df_av_test_remux_read_fails_fn df_av_test_remux_read_fails;
extern void* df_av_test_remux_read_fails_ctx;

#ifdef __cplusplus
}
#endif

#endif
