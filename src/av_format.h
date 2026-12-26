// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: FFmpeg-based media format decoder. Handles video/audio stream parsing, codec management,
// frame extraction, seeking, and format conversion using libavformat and libavcodec, decodes the
// subtitles of a stream or of a sidecar file, and copies an audio or video file's packets into a new
// file of its own format, or an MP4, for Edit's lossless trims, sound removal, turns and repairs, with an MP4's
// index moved before its media when asked.

#ifndef DF_AV_FORMAT_H
#define DF_AV_FORMAT_H

#include "av_sound.h"
#include "av_subtitle.h"
#include "files.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/date.h"
#include "util_interfaces.h"

#include <libavcodec/codec_id.h>
#include <libavutil/pixfmt.h>
#include <libavutil/samplefmt.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct AVBufferRef;
struct AVCodecContext;
struct AVFormatContext;
struct AVFrame;
struct AVHWFramesContext;
struct AVPacket;
struct AVStream;
struct SwrContext;
struct SwsContext;
struct df_rendered_audio_stream;

/* What the caller will do with the container once it is open. This decides how much of the file the
   demuxer may read before it answers, so every caller states it rather than inheriting a default.
   Container metadata - including an XMP packet written at the end of the file - is read by the
   demuxer's own header pass and is unaffected by the choice. */
typedef enum df_media_intent
{
	/* Properties only, for the index. Never decodes a picture, seeks, or displays, so the stream
	   probe is held to a byte budget instead of decoding frames to characterise the codec. */
	DF_MEDIA_INTENT_METADATA = 0,
	/* One frame at a chosen position. */
	DF_MEDIA_INTENT_THUMBNAIL = 1,
	/* Continuous decode with seeking and timing. */
	DF_MEDIA_INTENT_PLAYBACK = 2
} df_media_intent;

/* Whether FFmpeg can hand this stream to the platform's hardware decoder at all. It offers hardware
   surfaces only for 4:2:0 -- 8-bit for H.264, MPEG-2 and VC-1, and 10-bit as well for HEVC, VP9 and
   AV1 -- so 10-bit or 4:2:2 H.264 and 4:2:2 HEVC from a camera decode in software from the start,
   with threads, instead of meeting a hardware decoder that has no surface to give them. A stream
   whose format the probe did not settle is left for the decoder to answer. */
static inline bool df_av_hw_decode_eligible(enum AVCodecID codec, enum AVPixelFormat format)
{
	const bool any = format == AV_PIX_FMT_NONE;
	const bool eight_bit_420 = format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P;

	switch ((int)codec)
	{
	case AV_CODEC_ID_H264:
	case AV_CODEC_ID_MPEG2VIDEO:
	case AV_CODEC_ID_VC1:
	case AV_CODEC_ID_WMV3: return any || eight_bit_420;
	case AV_CODEC_ID_HEVC:
	case AV_CODEC_ID_VP9:
	case AV_CODEC_ID_AV1: return any || eight_bit_420 || format == AV_PIX_FMT_YUV420P10LE;
	default: return false;
	}
}

/* Decoded pictures frame threading may hold beyond the read-ahead queue: each thread keeps one in
   flight, so the thread count is what bounds them. */
static const size_t DF_AV_FRAME_THREAD_BYTES = (size_t)192 * 1024 * 1024;

/* Threads for a software video decoder. Slice threading holds no extra pictures, so cores alone bound
   it -- MPEG-2, DV, ProRes and DNxHD thread only this way. Frame threading is bounded by cores and by
   what its pictures cost, so 1080p gets the full eight while 8K keeps two. */
static inline int32_t df_av_video_decode_threads(bool frame_threading, size_t frame_bytes, uint32_t cores)
{
	const int32_t by_cores = df_clamp_i32((int32_t)cores, 1, 8);
	if (!frame_threading || frame_bytes == 0)
	{
		return by_cores;
	}
	const size_t raw = DF_AV_FRAME_THREAD_BYTES / frame_bytes;
	const int32_t by_memory = (int32_t)df_min_size((size_t)8, df_max_size((size_t)2, raw));
	return df_min_i32(by_cores, by_memory);
}

/* ---- Tone-mapping LUT ---------------------------------------------------------------------------------------- */

/* Immutable 3D tone-mapping cube shared between decode and render threads. */
typedef struct df_tone_map_lut df_tone_map_lut;

const df_tone_map_lut* df_tone_map_lut_retain(const df_tone_map_lut* lut);
void df_tone_map_lut_release(const df_tone_map_lut* lut);
draw_tone_map df_tone_map_lut_view(const df_tone_map_lut* lut);

/* ---- Video picture & refcounted packet / frame --------------------------------------------------------------- */

typedef struct df_av_video_picture
{
	int32_t width;
	int32_t height;
	dd_orientation orientation;
	dd_yuv_matrix matrix;
	bool limited_range;
	dd_chroma_siting siting;
	const df_tone_map_lut* tone_map; /* borrowed while frame lives; retain if kept */
} df_av_video_picture;

typedef struct df_av_packet df_av_packet;
typedef struct df_av_frame df_av_frame;

/* Allocates a refcounted packet wrapper (refs = 1). Returns NULL on allocation failure. Any thread. */
df_av_packet* df_av_packet_create(void);
const df_av_packet* df_av_packet_retain(const df_av_packet* p);
void df_av_packet_release(const df_av_packet* p);
bool df_av_packet_is_empty(const df_av_packet* p);
int32_t df_av_packet_stream_index(const df_av_packet* p);
void df_av_packet_set_stream_index(df_av_packet* p, int32_t stream_index);
bool df_av_packet_is_eof(const df_av_packet* p);
void df_av_packet_set_eof(df_av_packet* p, bool eof);
int32_t df_av_packet_seek_ver(const df_av_packet* p);
void df_av_packet_set_seek_ver(df_av_packet* p, int32_t seek_ver);
size_t df_av_packet_queued_bytes(const df_av_packet* p);
struct AVPacket* df_av_packet_handle(df_av_packet* p);

/* Allocates a refcounted frame wrapper (refs = 1). Returns NULL on allocation failure. Any thread. */
df_av_frame* df_av_frame_create(void);
df_av_frame* df_av_frame_copy(const df_av_frame* other);
const df_av_frame* df_av_frame_retain(const df_av_frame* f);
void df_av_frame_release(const df_av_frame* f);
bool df_av_frame_is_empty(const df_av_frame* f);
double df_av_frame_time(const df_av_frame* f);
int32_t df_av_frame_seek_gen(const df_av_frame* f);
void df_av_frame_set_gen(df_av_frame* f, int32_t gen);
bool df_av_frame_is_eof(const df_av_frame* f);
void df_av_frame_set_eof(df_av_frame* f, bool eof);
double df_av_audio_frame_duration(const df_av_frame* f);
size_t df_av_frame_queued_bytes(const df_av_frame* f);

/* The picture the decode thread converted for upload, or NULL where it could not be made. Borrowed while f is
   retained. */
const df_image* df_av_frame_surface(const df_av_frame* f);

/* Returns the dd_image_view of f's prepared surface (valid while f is retained), with matrix and siting set. */
dd_image_view df_av_frame_image_view(const df_av_frame* f);

/* Fills picture with f's dimensions, colour space and tone map. */
df_av_video_picture df_av_frame_picture(const df_av_frame* f);

/* ---- Platform hardware decode hooks (implemented by platform_win_av.c) --------------------------------------- */

/* Whether this hardware device can decode this stream, answered by the platform from the driver's
   decoder profiles, output formats and configurations at this size. */
bool df_av_platform_hw_decode_supported(struct AVBufferRef* device, enum AVCodecID codec, int32_t bit_depth,
                                        int32_t width, int32_t height);

/* False once the driver has removed the device - a reset or an update - so a cached device is
   replaced rather than handed to the next session. */
bool df_av_platform_hw_device_usable(struct AVBufferRef* device);

/* Makes the hardware decode device: a device of its own on the renderer's GPU, never the render device. Returns
   NULL when no device can be made, and the stream then decodes in software. */
struct AVBufferRef* df_av_platform_create_hw_device(int32_t device_type);

/* Test hooks for platform_win_av.c: override the render device / adapter LUID seen by
   df_av_platform_create_hw_device, and look up a DXGI adapter by LUID (returns IDXGIAdapter1* as void*,
   which the caller releases). */
void df_av_platform_set_render_device_for_test(void* device);
void df_av_platform_set_render_adapter_for_test(uint32_t low_part, int32_t high_part);
void df_av_platform_clear_render_overrides_for_test(void);
void* df_av_platform_find_adapter_by_luid(uint32_t low_part, int32_t high_part);

/* A decoder's pictures on their way into memory, for a renderer that draws from memory: a ring of staging
   pictures the GPU copies them into, a picture ahead of the one read out, so neither the decode thread nor
   the device's lock waits while the GPU decodes. FFmpeg's own transfer queues its copy and waits on it at
   once, holding that lock. Zeroed to begin with; released with df_av_platform_download_release. */
enum
{
	DF_AV_HW_DOWNLOAD_RING = 2
};

typedef struct df_av_hw_download
{
	void* staging[DF_AV_HW_DOWNLOAD_RING];
	void* device; /* the staging pictures', which they keep alive */
	uint32_t format;
	uint32_t width;
	uint32_t height;
	int32_t next;
} df_av_hw_download;

/* Queues the GPU's copy of frame's picture and answers the slot it goes to, or -1 where the platform makes
   no such copy and frame is downloaded the ordinary way. */
int32_t df_av_platform_download_queue(df_av_hw_download* download, const struct AVFrame* frame);

/* Points view's planes at slot's copy of frame, waiting for it only if the GPU has not finished it, and
   gives view frame's size, software format and properties. View stays readable until the slot is unmapped. */
bool df_av_platform_download_map(df_av_hw_download* download, int32_t slot, const struct AVFrame* frame,
                                 struct AVFrame* view);
void df_av_platform_download_unmap(df_av_hw_download* download, int32_t slot, const struct AVFrame* frame);
void df_av_platform_download_release(df_av_hw_download* download);

/* The hardware decoder whose surfaces the renderer can present, answered by the platform layer. */
typedef struct df_av_hw_decode_target
{
	int32_t device_type;
	enum AVPixelFormat pix_fmt;
} df_av_hw_decode_target;

static inline bool df_av_hw_decode_target_is_available(df_av_hw_decode_target t)
{
	return t.device_type != 0 && t.pix_fmt != AV_PIX_FMT_NONE;
}

df_av_hw_decode_target df_av_platform_hw_decode_target(void);

/* ---- Key frame extraction & decoding ------------------------------------------------------------------------- */

/* One key frame of a video's picture stream, as the container holds it - its packet, and when it is shown
   on the timeline playback uses - read by one thread for another to decode. */
typedef struct df_av_key_frame
{
	const df_av_packet* packet; /* retained */
	double time;
	const df_av_packet* next; /* retained; NULL unless interlaced field pair */
} df_av_key_frame;

void df_av_key_frame_init(df_av_key_frame* kf);
void df_av_key_frame_free(df_av_key_frame* kf);
size_t df_av_key_frame_bytes(const df_av_key_frame* kf);

/* What decodes a stream's key frames: the stream's parameters, copied from the decoder that read them, shared
   by the threads that decode them. */
typedef struct df_av_key_frame_codec df_av_key_frame_codec;

const df_av_key_frame_codec* df_av_key_frame_codec_retain(const df_av_key_frame_codec* codec);
void df_av_key_frame_codec_release(const df_av_key_frame_codec* codec);

/* One key frame decoded alone: packed 32-bit, fitted within max_dim and never enlarged, carrying the orientation
   it is shown in, made whole where it is interlaced and tone mapped where it is HDR. Returns NULL where it does
   not decode. Caller owns 1 reference and must release with df_image_release. Any thread. */
df_image* df_av_decode_key_frame(const df_av_key_frame_codec* codec, const df_av_key_frame* frame, ld_size max_dim);

/* ---- Frame selection helpers --------------------------------------------------------------------------------- */

typedef struct df_av_nearest_frame_choice
{
	bool found;
	bool reached;
	double best_time;
	double best_dist;
} df_av_nearest_frame_choice;

static inline df_av_nearest_frame_choice df_av_nearest_frame_choice_make(void)
{
	df_av_nearest_frame_choice c;
	c.found = false;
	c.reached = false;
	c.best_time = 0.0;
	c.best_dist = DBL_MAX;
	return c;
}

bool df_av_nearest_frame_choice_consider(df_av_nearest_frame_choice* self, double time, double wanted_time,
                                         double tolerance);

static inline bool df_should_drain_delayed_video_frames_at_eof(const df_av_nearest_frame_choice* choice)
{
	return !choice->reached;
}

bool df_should_use_kept_sequential_frame(double kept_time, double decoded_time, double target_time);

/* ---- Global initialisation and codec docs -------------------------------------------------------------------- */

void df_av_initialise(void);

typedef enum df_av_codec_media_type
{
	DF_AV_CODEC_VIDEO = 0,
	DF_AV_CODEC_AUDIO = 1,
	DF_AV_CODEC_OTHER = 2
} df_av_codec_media_type;

typedef struct df_av_codec_doc
{
	dd_string name;      /* interned short codec name, e.g. "h264" */
	dd_string long_name; /* interned human readable name */
	df_av_codec_media_type media_type;
} df_av_codec_doc;

/* Enumerates the decoders compiled into the linked FFmpeg build into out (initialized with stride
   sizeof(df_av_codec_doc)). Strings are interned. */
dd_status df_av_supported_codecs(df_array* out);

/* Extracts the camcorder recording date/time embedded in a raw DV video frame (DVCAM / DV-in-AVI).
   Returns zero txt_date when no usable pack is present. */
txt_date df_dv_extract_rec_datetime(dd_view_u8 frame);

/* ---- Colour & siting ----------------------------------------------------------------------------------------- */

typedef struct df_av_matrix
{
	int32_t code;
	bool assumed;
} df_av_matrix;

df_av_matrix df_av_video_matrix(int32_t matrix, int32_t primaries, int32_t transfer, ld_size size);
void df_av_frame_color_space(const struct AVFrame* frame, dd_yuv_matrix* out_matrix, bool* out_limited_range);
dd_chroma_siting df_av_chroma_siting(int32_t chroma_location);

/* ---- Read-ahead budgets & queues ----------------------------------------------------------------------------- */

enum
{
	DF_AV_READ_AHEAD_MAX_FRAMES = 16,
	DF_AV_READ_AHEAD_BYTES = 24 * 1024 * 1024,
	DF_AV_READ_AHEAD_MIN_FRAMES = 3,
	DF_AV_QUEUE_HARD_MAX_QUEUED = 256,
	DF_AV_QUEUE_HARD_MAX_BYTES = 32 * 1024 * 1024
};

static inline size_t df_av_read_ahead_frames(size_t frame_bytes)
{
	if (frame_bytes == 0)
	{
		return DF_AV_READ_AHEAD_MAX_FRAMES;
	}
	const size_t raw = (size_t)DF_AV_READ_AHEAD_BYTES / frame_bytes;
	return df_min_size((size_t)DF_AV_READ_AHEAD_MAX_FRAMES, df_max_size((size_t)DF_AV_READ_AHEAD_MIN_FRAMES, raw));
}

/* Thread-safe queue of retained df_av_packet* or df_av_frame* items, bounded by count and payload bytes. */
typedef struct df_av_queue
{
	sys_mutex mutex;
	df_array items; /* const df_av_packet* or const df_av_frame* */
	size_t bytes;
	bool is_frame_queue;
} df_av_queue;

void df_av_packet_queue_init(df_av_queue* q);
void df_av_frame_queue_init(df_av_queue* q);
void df_av_queue_free(df_av_queue* q);
void df_av_queue_clear(df_av_queue* q);

/* Retains item and pushes it onto the back of q. Any thread. */
dd_status df_av_queue_push_packet(df_av_queue* q, const df_av_packet* packet);
dd_status df_av_queue_push_frame(df_av_queue* q, const df_av_frame* frame);

double df_av_queue_front_time(df_av_queue* q);
/* Pops the front item, transferring its retained reference to *out. Caller must release. Returns false if empty. */
bool df_av_queue_pop_packet(df_av_queue* q, const df_av_packet** out);
bool df_av_queue_pop_frame(df_av_queue* q, const df_av_frame** out);

bool df_av_queue_is_empty(df_av_queue* q);
bool df_av_queue_should_receive(df_av_queue* q);
bool df_av_queue_is_full(df_av_queue* q);

/* ---- Stream & media info ------------------------------------------------------------------------------------- */

typedef struct df_av_rational
{
	int32_t num;
	int32_t den;
} df_av_rational;

typedef struct df_video_info
{
	ld_size display_dimensions;
	ld_size render_dimensions;
	ld_size aspect_ratio;
	enum AVPixelFormat format;
	bool is_yuv;
} df_video_info;

typedef enum df_av_stream_type
{
	DF_AV_STREAM_VIDEO = 0,
	DF_AV_STREAM_AUDIO,
	DF_AV_STREAM_DATA,
	DF_AV_STREAM_SUBTITLE
} df_av_stream_type;

typedef enum df_av_scan
{
	DF_AV_SCAN_UNKNOWN = 0,
	DF_AV_SCAN_PROGRESSIVE,
	DF_AV_SCAN_INTERLACED,
	DF_AV_SCAN_TOP_FIELD_FIRST,
	DF_AV_SCAN_BOTTOM_FIELD_FIRST
} df_av_scan;

typedef struct df_av_stream_info
{
	int32_t index;
	bool is_playing;
	df_av_stream_type type;
	dd_string title;        /* interned */
	dd_string codec;        /* interned */
	dd_string fourcc;       /* interned */
	dd_string language;     /* interned */
	dd_string pixel_format; /* interned */
	dd_string profile;      /* interned */
	int32_t bit_depth;
	dd_string hdr_transfer; /* interned: "PQ", "HLG", or empty */
	int32_t color_primaries;
	int32_t color_transfer;
	int32_t color_matrix;
	bool has_full_range;
	bool full_range;
	ld_size coded_size;
	df_av_scan scan;
	int32_t audio_sample_rate;
	int32_t audio_channels;
	df_audio_sample_t audio_sample_type;
	bool is_commentary;
	bool is_audio_description;
	bool is_forced;
	bool is_attached_picture;
	int32_t rotation;
	df_metadata_kv_list metadata;
} df_av_stream_info;

void df_av_stream_info_init(df_av_stream_info* s);
void df_av_stream_info_free(df_av_stream_info* s);
dd_status df_av_stream_info_copy(df_av_stream_info* dst, const df_av_stream_info* src);

dd_string df_av_colour_text(const df_av_stream_info* stream, dd_slice_u8 out);
dd_string df_av_scan_text(const df_av_stream_info* stream);

typedef enum df_metadata_standard
{
	DF_METADATA_MEDIA = 0,
	DF_METADATA_EXIF,
	DF_METADATA_IPTC,
	DF_METADATA_XMP,
	DF_METADATA_RAW,
	DF_METADATA_FFMPEG,
	DF_METADATA_ICC,
	DF_METADATA_STRUCTURE
} df_metadata_standard;

typedef struct df_metadata_block
{
	df_metadata_standard standard;
	df_metadata_kv_list values;
	uint64_t bytes;
	bool parsed;
	const df_bytes* raw; /* retained raw packet bytes, or NULL */
} df_metadata_block;

void df_metadata_block_init(df_metadata_block* b, df_metadata_standard standard);
void df_metadata_block_free(df_metadata_block* b);
dd_status df_metadata_block_copy(df_metadata_block* dst, const df_metadata_block* src);

typedef struct df_av_media_info
{
	df_array streams;  /* df_av_stream_info */
	df_array metadata; /* df_metadata_block */
	df_windows_text windows;
	const df_image* cover_art; /* retained */
	dd_string pixel_format;    /* interned */
	dd_string video_codec;     /* interned */
	dd_string audio_codec;     /* interned */
	int32_t audio_sample_rate;
	int32_t audio_channels;
	int64_t bitrate;
	double start;
	double end;
	double video_frame_rate;
	ld_size display_dimensions;
	ld_size render_dimensions;
	dd_orientation display_orientation;
	df_audio_sample_t audio_sample_type;
	bool has_audio;
	bool has_video;
	bool has_multiple_audio_streams;
} df_av_media_info;

void df_av_media_info_init(df_av_media_info* info);
void df_av_media_info_free(df_av_media_info* info);

/* ---- PTS correction ------------------------------------------------------------------------------------------ */

typedef struct df_av_pts_correction
{
	int64_t last_output;
	int64_t frame_interval;
} df_av_pts_correction;

void df_av_pts_correction_init(df_av_pts_correction* self);
void df_av_pts_correction_clear(df_av_pts_correction* self);
int64_t df_av_pts_correction_guess(df_av_pts_correction* self, int64_t best_effort, int64_t pts, int64_t dts,
                                   int64_t duration);

/* ---- Audio resampler (implemented in av_format_convert.c) ---------------------------------------------------- */

typedef struct df_audio_resampler df_audio_resampler;

df_audio_resampler* df_audio_resampler_create(const df_audio_info* info);
void df_audio_resampler_destroy(df_audio_resampler* self);
void df_audio_resampler_flush(df_audio_resampler* self);
void df_audio_resampler_drain(df_audio_resampler* self, df_audio_buffer* audio_buffer, int32_t gen);
void df_audio_resampler_resample_frame(df_audio_resampler* self, const df_av_frame* frame,
                                       df_audio_buffer* audio_buffer);
void df_audio_resampler_resample(df_audio_resampler* self, const struct AVFrame* frame, df_audio_buffer* audio_buffer,
                                 double time, int32_t generation);
void df_audio_resampler_set_gain(df_audio_resampler* self, double gain);

/* ---- Video scaler (implemented in av_format_convert.c) ------------------------------------------------------- */

typedef struct df_av_scaler df_av_scaler;

df_av_scaler* df_av_scaler_create(void);
df_av_scaler* df_av_scaler_create_in(const dd_allocator* alloc);
void df_av_scaler_destroy(df_av_scaler* self);

/* A hardware frame's pixels in system memory, with properties copied across, or NULL. Caller frees with av_frame_free. */
struct AVFrame* df_av_scaler_download(df_av_scaler* self, const struct AVFrame* frame);

bool df_av_scaler_scale_surface(df_av_scaler* self, const df_image* surface_in, df_image** surface_out,
                                ld_size dimensions_out, bool high_quality);
bool df_av_scaler_convert_yuv_surface(df_av_scaler* self, const df_image* surface_in, const df_tone_map_lut* lut,
                                      dd_yuv_matrix matrix, dd_chroma_siting siting, df_image** surface_out);
bool df_av_scaler_scale_av_frame(df_av_scaler* self, const df_av_frame* frame, df_image** surface_out);
bool df_av_scaler_scale_frame(df_av_scaler* self, const struct AVFrame* frame, df_image** surface_out, ld_size max_dim,
                              double time, dd_orientation orientation, df_av_rational container_sar,
                              bool preserve_alpha, const struct AVFrame* previous, bool second_field);
df_image* df_av_scaler_presentable_surface(df_av_scaler* self, const struct AVFrame* frame, double time,
                                           dd_orientation orientation, dd_yuv_matrix* out_matrix,
                                           dd_chroma_siting* out_siting);

/* Decodes one still image from encoded bytes (GIF, BMP, TIFF, TGA, SGI, PPM, DPX). Returns NULL on failure.
   Caller owns 1 reference and must release with df_image_release. */
df_image* df_av_decode_still(dd_view_u8 data, ld_size max_dim, dd_string extension_hint,
                             struct df_load_diagnostic* diagnostic);

/* ---- Format decoder ------------------------------------------------------------------------------------------ */

typedef struct df_av_format_decoder df_av_format_decoder;

df_av_format_decoder* df_av_format_decoder_create(void);
void df_av_format_decoder_destroy(df_av_format_decoder* self);
void df_av_format_decoder_close(df_av_format_decoder* self);

bool df_av_format_decoder_open_path(df_av_format_decoder* self, dd_string path, df_media_intent intent);
/* Takes and clears an open file; the decoder owns it until close, including on an open failure. */
bool df_av_format_decoder_open_owned_file(df_av_format_decoder* self, sys_file* file, dd_string path,
                                          df_media_intent intent);
/* Opens a decoder over an existing dd_file_reader. If rendered_stream is non-NULL, the decoder takes ownership
   and destroys it on close. */
bool df_av_format_decoder_open_reader(df_av_format_decoder* self, dd_file_reader reader,
                                      struct df_rendered_audio_stream* rendered_stream, dd_string path,
                                      df_media_intent intent);

void df_av_format_decoder_init_streams(df_av_format_decoder* self, int32_t video_track, int32_t audio_track,
                                       bool can_use_hw, bool video_only, bool can_use_threads);

df_audio_resampler* df_av_format_decoder_make_audio_resampler(const df_av_format_decoder* self);
dd_string df_av_format_decoder_path(const df_av_format_decoder* self);

/* Returns a new packet for the caller to release, or NULL at the end of the stream, on a read error, or when out of memory.
   The end of the stream and a failure are told apart by df_av_format_decoder_read_failed. */
df_av_packet* df_av_format_decoder_read_packet(df_av_format_decoder* self);
/* True when the last audio extraction stopped because a read failed, rather than at the end of the stream. */
bool df_av_format_decoder_read_failed(const df_av_format_decoder* self);
bool df_av_format_decoder_seek(df_av_format_decoder* self, double wanted);
void df_av_format_decoder_extract_metadata(const df_av_format_decoder* self, struct df_file_scan_result* sr,
                                           bool with_tags);
int64_t df_av_format_decoder_bitrate(const df_av_format_decoder* self);
const df_image* df_av_format_decoder_cover_art(const df_av_format_decoder* self);

bool df_av_format_decoder_open_subtitle_stream(df_av_format_decoder* self, int32_t stream_index);
int32_t df_av_format_decoder_subtitle_stream_id(const df_av_format_decoder* self);
const df_subtitle_script* df_av_format_decoder_subtitle_script_info(const df_av_format_decoder* self);
/* Decodes one subtitle packet, appending df_subtitle_event items to out_events (stride sizeof(df_subtitle_event)). */
void df_av_format_decoder_decode_subtitle(df_av_format_decoder* self, const df_av_packet* packet, int32_t gen,
                                          df_array* out_events);
void df_av_format_decoder_flush_subtitles(df_av_format_decoder* self);

bool df_av_format_decoder_has_audio(const df_av_format_decoder* self);
bool df_av_format_decoder_has_video(const df_av_format_decoder* self);
int32_t df_av_format_decoder_video_stream_id(const df_av_format_decoder* self);
int32_t df_av_format_decoder_audio_stream_id(const df_av_format_decoder* self);
df_video_info df_av_format_decoder_video_information(const df_av_format_decoder* self);
dd_orientation df_av_format_decoder_orientation(const df_av_format_decoder* self);
double df_av_format_decoder_video_frame_rate(const df_av_format_decoder* self);
double df_av_format_decoder_video_average_frame_rate(const df_av_format_decoder* self);
df_audio_info df_av_format_decoder_audio_info(const df_av_format_decoder* self);

bool df_av_format_decoder_extract_seek_frame(df_av_format_decoder* self, df_image** dest_surface, ld_size max_dim,
                                             double pos_numerator, double pos_denominator, const df_cancel* abandon,
                                             uint32_t abandon_gen);
bool df_av_format_decoder_extract_thumbnail(df_av_format_decoder* self, df_image** dest_surface, ld_size max_dim,
                                            double pos_numerator, double pos_denominator, bool exact_frame,
                                            double tolerance_fraction, const df_cancel* abandon, uint32_t abandon_gen);
bool df_av_format_decoder_extract_frame_at(df_av_format_decoder* self, df_image** dest_surface, ld_size max_dim,
                                           double wanted_time, double tolerance_seconds, const df_cancel* abandon,
                                           uint32_t abandon_gen);

bool df_av_format_decoder_read_key_frame(df_av_format_decoder* self, double wanted, bool in_order,
                                         df_av_key_frame* out);
const df_av_key_frame_codec* df_av_format_decoder_key_frame_codec(const df_av_format_decoder* self);

/* Populates out_peaks (df_array of uint8_t) with peak amplitudes 0..255. */
void df_av_format_decoder_extract_audio_peaks(df_av_format_decoder* self, int32_t buckets, const df_cancel* abandon,
                                              uint32_t abandon_gen, df_array* out_peaks);
/* Populates out_pcm (df_array of int16_t) with interleaved 16-bit stereo samples. */
void df_av_format_decoder_extract_audio_pcm(df_av_format_decoder* self, int32_t sample_rate, double max_seconds,
                                            const df_cancel* abandon, uint32_t abandon_gen, df_array* out_pcm);
void df_av_format_decoder_extract_audio_pcm_range(df_av_format_decoder* self, int32_t sample_rate, double start_seconds,
                                                  double duration_seconds, const df_cancel* abandon,
                                                  uint32_t abandon_gen, df_array* out_pcm);

struct df_file_load_result df_av_format_decoder_render_frame(df_av_format_decoder* self, const df_av_frame* frame_in);
void df_av_format_decoder_receive_frames(df_av_format_decoder* self, df_av_queue* packets, df_av_queue* frames);

/* Behind the clock, the decoder still passes on a picture this often, in media time, so the picture keeps moving
   while it catches up; and skips pictures no other refers to while those it makes are this far behind. */
static const double DF_AV_CATCH_UP_MAX_GAP = 0.1;
static const double DF_AV_CATCH_UP_SKIP_LAG = 0.1;

/* The playing clock the video decode thread has to keep up with, for pictures of seek generation gen; NAN while
   there is none - paused, seeking or scrubbing. A picture whose time has already passed is let go as it leaves the
   decoder, before it is copied or converted, though one is kept each DF_AV_CATCH_UP_MAX_GAP so the picture still
   moves; and while the pictures come out DF_AV_CATCH_UP_SKIP_LAG behind, the decoder skips the ones no other
   refers to. Video decode thread only. */
void df_av_format_decoder_set_video_deadline(df_av_format_decoder* self, double clock, int32_t gen);
void df_av_format_decoder_info(const df_av_format_decoder* self, df_av_media_info* out);
double df_av_format_decoder_start_time(const df_av_format_decoder* self);
double df_av_format_decoder_end_time(const df_av_format_decoder* self);
double df_av_format_decoder_to_video_seconds(const df_av_format_decoder* self, int64_t vt);

/* ---- Subtitle files ------------------------------------------------------------------------------------------ */

typedef struct df_subtitle_file
{
	df_subtitle_script script;
	ld_size canvas;
	df_array events; /* df_subtitle_event */
} df_subtitle_file;

void df_subtitle_file_init(df_subtitle_file* sf);
void df_subtitle_file_free(df_subtitle_file* sf);
void df_decode_subtitle_file(dd_string path, df_subtitle_file* out);

/* Converts bytes to UTF-8 in arena (if already valid UTF-8 or has BOM, returns a view of bytes or copy in arena). */
dd_string df_subtitle_text_as_utf8(dd_string bytes, dd_arena* arena);

/* ---- Lossless edits & remuxing (implemented in av_format_convert.c) ------------------------------------------ */

typedef struct df_av_edits
{
	double start;
	double end;
	bool remove_audio;
	int32_t quarter_turns;
	bool index_first;
	bool repair;
} df_av_edits;

static inline bool df_av_edits_is_trimmed(const df_av_edits* e)
{
	return e->start > 0.0 || e->end > 0.0;
}

static inline bool df_av_edits_is_turned(const df_av_edits* e)
{
	return (e->quarter_turns % 4) != 0;
}

static inline bool df_av_edits_has_changes(const df_av_edits* e)
{
	return df_av_edits_is_trimmed(e) || e->remove_audio || df_av_edits_is_turned(e);
}

static inline bool df_av_edits_equal(const df_av_edits* a, const df_av_edits* b)
{
	return a->start == b->start && a->end == b->end && a->remove_audio == b->remove_audio &&
	       a->quarter_turns == b->quarter_turns && a->index_first == b->index_first && a->repair == b->repair;
}

typedef struct df_av_edit_plan
{
	bool readable;
	bool can_edit;
	bool has_video;
	bool has_audio;
	bool can_rotate;
	bool exact_start;
	bool can_index_first;
	double duration;
	df_array dropped; /* dd_string (interned) */
} df_av_edit_plan;

void df_av_edit_plan_init(df_av_edit_plan* plan);
void df_av_edit_plan_free(df_av_edit_plan* plan);

dd_string df_av_edit_muxer(dd_string extension);

typedef struct df_av_edit_format
{
	dd_string name;
	df_array extensions; /* dd_string */
} df_av_edit_format;

void df_av_edit_format_init(df_av_edit_format* fmt);
void df_av_edit_format_free(df_av_edit_format* fmt);
void df_av_edit_format_of(dd_string extension, df_av_edit_format* out);
void df_av_plan_edits(dd_string path, dd_string extension, df_av_edit_plan* out);

typedef enum df_av_remux_status
{
	DF_AV_REMUX_DONE = 0,
	DF_AV_REMUX_CANCELLED,
	DF_AV_REMUX_FAILED
} df_av_remux_status;

typedef struct df_av_remux_repairs
{
	int32_t skipped;
	double ended_at;
} df_av_remux_repairs;

static inline bool df_av_remux_repairs_any(const df_av_remux_repairs* r)
{
	return r->skipped > 0 || r->ended_at >= 0.0;
}

typedef struct df_av_remux_result
{
	df_av_remux_status status;
	char error[DF_LINE_CAP];
	df_av_remux_repairs repairs;
} df_av_remux_result;

df_av_remux_result df_av_remux(dd_string source, dd_string destination, const df_av_edits* edits,
                               const df_cancel* cancel, uint32_t cancel_gen);

bool df_av_index_first(dd_string path);

typedef enum df_av_index_move
{
	DF_AV_INDEX_UNCHANGED = 0,
	DF_AV_INDEX_MOVED,
	DF_AV_INDEX_CANCELLED,
	DF_AV_INDEX_FAILED
} df_av_index_move;

df_av_index_move df_av_move_index_first(dd_string path, dd_string moved, const df_cancel* cancel, uint32_t cancel_gen);

/* ---- Test seams ---------------------------------------------------------------------------------------------- */

typedef bool (*df_av_test_remux_read_fails_fn)(void* ctx, uint64_t position);
typedef int32_t (*df_av_test_audio_receive_status_fn)(void* ctx, int32_t status);
typedef int32_t (*df_av_test_read_frame_status_fn)(void* ctx, int32_t status);
typedef void (*df_av_test_audio_pcm_frame_fn)(void* ctx, struct AVFrame* frame);

void df_av_set_test_remux_read_fails(df_av_test_remux_read_fails_fn fn, void* ctx);
void df_av_set_test_audio_receive_status(df_av_test_audio_receive_status_fn fn, void* ctx);
void df_av_set_test_read_frame_status(df_av_test_read_frame_status_fn fn, void* ctx);
void df_av_set_test_audio_pcm_frame(df_av_test_audio_pcm_frame_fn fn, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
