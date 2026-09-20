// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: FFmpeg's movie writer, keeping the movie_writer contract where the system has no encoder to ask.
// Frames are converted to 4:2:0 BT.709 limited range on the caller's thread and encoded as AV1 by libaom's real-time
// encoder, itself threaded, on a worker of the writer's own, so the next frame is composed while the last is encoded;
// sound is converted to the planar floats FFmpeg's AAC encoder takes and cut into its frames. Both go into an MP4
// with its index in front, written under the path the request names and left there only once close has finished it.

#include "av_movie_writer.h"

#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/tasks.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/cpu.h>
#include <libavutil/dict.h>
#include <libavutil/frame.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char* const DF_VIDEO_ENCODER_NAME = "libaom-av1";
static const char* const DF_AUDIO_ENCODER_NAME = "aac";
static const char* const DF_CONTAINER_NAME = "mp4";

static const double DF_DEFAULT_BITS_PER_PIXEL = 0.10;
static const double DF_MIN_BITRATE = 1000000.0;
static const double DF_MAX_BITRATE = 60000000.0;
static const double DF_KEY_FRAME_SECONDS = 2.0;
static const double DF_LONGEST_GAP_SECONDS = 60.0;

enum
{
	DF_MOST_ENCODER_THREADS = 16,
	DF_PICTURES_IN_FLIGHT = 4,
	DF_MOVIE_WORKER_QUEUE_CAP = 256,
	DF_MOVIE_MAX_CHANNELS = 16
};

typedef struct df_av_movie_writer df_av_movie_writer;

typedef struct df_movie_picture
{
	AVFrame* frame;
	uint32_t refs;
	df_av_movie_writer* owner;
} df_movie_picture;

typedef struct df_encode_job_payload
{
	df_av_movie_writer* writer;
	df_movie_picture* picture;
	int64_t slot;
} df_encode_job_payload;

struct df_av_movie_writer
{
	df_movie_writer base;
	const dd_allocator* alloc;
	df_movie_writer_request request;
	char path_buf[DF_PATH_CAP];
	dd_string path;

	AVFormatContext* format;
	AVCodecContext* video;
	AVCodecContext* audio;
	AVFrame* audio_frame;
	AVPacket* video_packet;
	AVPacket* audio_packet;
	struct SwsContext* scaler;
	struct SwrContext* resampler;
	AVAudioFifo* fifo;
	AVStream* video_stream;
	AVStream* audio_stream;

	df_array planes_buf; /* float */

	sys_mutex pool_lock;
	sys_event pool_returned;
	bool pool_event_init;
	df_movie_picture pictures[DF_PICTURES_IN_FLIGHT];
	df_movie_picture* idle[DF_PICTURES_IN_FLIGHT];
	size_t idle_count;
	df_movie_picture* last;

	sys_mutex error_lock;
	char error_buf[DF_MESSAGE_CAP];
	size_t error_len;

	sys_mutex file_lock;
	uint32_t failed;
	uint32_t quitting;

	int64_t next_slot;
	int64_t frames;
	double convert_seconds;
	double wait_seconds;
	double encode_seconds;
	int64_t audio_next;
	int64_t audio_pts;
	bool created_file;
	bool writing;

	sys_tasks* worker_tasks;
	sys_task* worker_ring;
	sys_queue worker_queue;
	sys_queue* worker_queue_list[1]; /* the strand's list of queues, which must outlive it */
	sys_strand worker_strand;
	bool worker_started;
};

static int32_t encoder_speed(ld_size extent, int32_t frame_rate)
{
	const double pixels_a_second = (double)extent.width * (double)extent.height * (double)frame_rate;
	if (pixels_a_second <= 30e6)
	{
		return 7;
	}
	if (pixels_a_second <= 70e6)
	{
		return 8;
	}
	if (pixels_a_second <= 200e6)
	{
		return 9;
	}
	return 10;
}

static int32_t tile_columns_log2(int32_t width, int32_t threads)
{
	const int32_t most = width >= 2560 ? 3 : 2;
	int32_t log2 = 0;
	while (log2 < most && (2 << log2) <= threads && (width >> (log2 + 1)) >= 256)
	{
		++log2;
	}
	return log2;
}

static void record_error(df_av_movie_writer* w, const char* what, int code, bool mark_failed)
{
	char msg[DF_MESSAGE_CAP];
	if (code < 0)
	{
		char ff_err[AV_ERROR_MAX_STRING_SIZE];
		memset(ff_err, 0, sizeof(ff_err));
		av_strerror(code, ff_err, sizeof(ff_err));
		(void)snprintf(msg, sizeof(msg), "%s: %s", what, ff_err);
	}
	else
	{
		(void)snprintf(msg, sizeof(msg), "%s", what);
	}

	df_log(df_cs("df_av_movie_writer"), df_cs(msg));

	sys_mutex_lock_exclusive(&w->error_lock);
	if (sys_atomic_load_u32(&w->failed) == 0)
	{
		const size_t len = strlen(msg);
		const size_t copy_len = len < sizeof(w->error_buf) - 1u ? len : sizeof(w->error_buf) - 1u;
		memcpy(w->error_buf, msg, copy_len);
		w->error_buf[copy_len] = '\0';
		w->error_len = copy_len;
		if (mark_failed)
		{
			sys_atomic_store_u32(&w->failed, 1u);
		}
	}
	sys_mutex_unlock_exclusive(&w->error_lock);

	if (mark_failed && w->pool_event_init)
	{
		sys_event_set(&w->pool_returned);
	}
}

static bool fail_writer(df_av_movie_writer* w, const char* what, int code)
{
	record_error(w, what, code, true);
	return false;
}

static bool refuse_writer(df_av_movie_writer* w, const char* what)
{
	record_error(w, what, 0, false);
	return false;
}

static df_movie_picture* movie_picture_retain(df_movie_picture* pic)
{
	if (pic != NULL)
	{
		(void)sys_atomic_add_u32(&pic->refs, 1u);
	}
	return pic;
}

static void movie_picture_release(df_movie_picture* pic)
{
	if (pic == NULL)
	{
		return;
	}
	if (sys_atomic_add_u32(&pic->refs, UINT32_MAX) == 1u)
	{
		df_av_movie_writer* w = pic->owner;
		sys_mutex_lock_exclusive(&w->pool_lock);
		w->idle[w->idle_count++] = pic;
		sys_mutex_unlock_exclusive(&w->pool_lock);
		if (w->pool_event_init)
		{
			sys_event_set(&w->pool_returned);
		}
	}
}

static df_movie_picture* take_picture(df_av_movie_writer* w)
{
	for (;;)
	{
		sys_mutex_lock_exclusive(&w->pool_lock);
		if (sys_atomic_load_u32(&w->failed) != 0)
		{
			sys_mutex_unlock_exclusive(&w->pool_lock);
			return NULL;
		}
		if (w->idle_count > 0)
		{
			df_movie_picture* pic = w->idle[--w->idle_count];
			sys_atomic_store_u32(&pic->refs, 1u);
			sys_mutex_unlock_exclusive(&w->pool_lock);
			return pic;
		}
		sys_mutex_unlock_exclusive(&w->pool_lock);
		(void)sys_event_wait(&w->pool_returned, SYS_WAIT_INFINITE);
	}
}

static void stop_worker(df_av_movie_writer* w)
{
	if (w->worker_started)
	{
		sys_strand_stop(&w->worker_strand);
		sys_queue_close(&w->worker_queue);
		w->worker_started = false;
	}
	if (w->worker_tasks != NULL)
	{
		sys_tasks_destroy(w->worker_tasks, w->alloc);
		w->worker_tasks = NULL;
	}
	if (w->worker_ring != NULL)
	{
		w->alloc->free(w->alloc->ctx, w->worker_ring, sizeof(sys_task) * DF_MOVIE_WORKER_QUEUE_CAP);
		w->worker_ring = NULL;
	}
}

static void release_writer_resources(df_av_movie_writer* w)
{
	if (w->last != NULL)
	{
		movie_picture_release(w->last);
		w->last = NULL;
	}
	for (size_t i = 0; i < DF_PICTURES_IN_FLIGHT; ++i)
	{
		if (w->pictures[i].frame != NULL)
		{
			av_frame_free(&w->pictures[i].frame);
		}
		w->idle[i] = NULL;
	}
	w->idle_count = 0;
	if (w->pool_event_init)
	{
		sys_event_destroy(&w->pool_returned);
		w->pool_event_init = false;
	}
	if (w->fifo != NULL)
	{
		av_audio_fifo_free(w->fifo);
		w->fifo = NULL;
	}
	if (w->audio_frame != NULL)
	{
		av_frame_free(&w->audio_frame);
	}
	if (w->resampler != NULL)
	{
		swr_free(&w->resampler);
	}
	if (w->scaler != NULL)
	{
		sws_freeContext(w->scaler);
		w->scaler = NULL;
	}
	if (w->video_packet != NULL)
	{
		av_packet_free(&w->video_packet);
	}
	if (w->audio_packet != NULL)
	{
		av_packet_free(&w->audio_packet);
	}
	if (w->video != NULL)
	{
		avcodec_free_context(&w->video);
	}
	if (w->audio != NULL)
	{
		avcodec_free_context(&w->audio);
	}
	w->video_stream = NULL;
	w->audio_stream = NULL;
	if (w->format != NULL)
	{
		if (w->format->pb != NULL)
		{
			(void)avio_closep(&w->format->pb);
		}
		avformat_free_context(w->format);
		w->format = NULL;
	}
	df_array_free(&w->planes_buf);
}

static bool send_and_drain(df_av_movie_writer* w, AVCodecContext* encoder, const AVFrame* frame, AVStream* stream,
                           AVPacket* packet)
{
	const int sent = avcodec_send_frame(encoder, frame);
	if (sent < 0 && sent != AVERROR_EOF)
	{
		return fail_writer(w, "an encoder refused a frame", sent);
	}

	for (;;)
	{
		const int received = avcodec_receive_packet(encoder, packet);
		if (received == AVERROR(EAGAIN) || received == AVERROR_EOF)
		{
			return true;
		}
		if (received < 0)
		{
			return fail_writer(w, "an encoder failed", received);
		}

		av_packet_rescale_ts(packet, encoder->time_base, stream->time_base);
		packet->stream_index = stream->index;

		sys_mutex_lock_exclusive(&w->file_lock);
		const int written = av_interleaved_write_frame(w->format, packet);
		sys_mutex_unlock_exclusive(&w->file_lock);

		if (written < 0)
		{
			return fail_writer(w, "cannot write to the file", written);
		}
	}
}

static void encode_picture_task(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	if (payload.len != sizeof(df_encode_job_payload))
	{
		return;
	}
	df_encode_job_payload job;
	memcpy(&job, payload.p, sizeof(job));
	df_av_movie_writer* w = job.writer;

	if (sys_atomic_load_u32(&w->failed) == 0 && sys_atomic_load_u32(&w->quitting) == 0)
	{
		const uint64_t began = sys_monotonic_ns();
		job.picture->frame->pts = job.slot;
		(void)send_and_drain(w, w->video, job.picture->frame, w->video_stream, w->video_packet);
		w->encode_seconds += (double)(sys_monotonic_ns() - began) / 1e9;
	}

	movie_picture_release(job.picture);
}

static void discard_encode_picture(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_encode_job_payload job;
	memcpy(&job, payload.p, sizeof job);
	movie_picture_release(job.picture);
}

static bool post_picture(df_av_movie_writer* w, df_movie_picture* picture, int64_t slot)
{
	if (picture == NULL)
	{
		return fail_writer(w, "there is no picture to repeat", 0);
	}

	df_encode_job_payload job;
	job.writer = w;
	job.picture = movie_picture_retain(picture);
	job.slot = slot;

	const dd_status st = sys_queue_post_owned(&w->worker_queue, encode_picture_task, NULL,
	                                          dd_view_of((const uint8_t*)&job, sizeof(job)), discard_encode_picture);
	if (st != DD_OK)
	{
		movie_picture_release(job.picture);
		return fail_writer(w, "the worker that encodes the pictures has stopped", 0);
	}
	return true;
}

static bool open_scaler(df_av_movie_writer* w)
{
	const ld_size extent = w->request.extent;
	w->scaler = sws_alloc_context();
	if (w->scaler == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}

	w->scaler->src_w = w->scaler->dst_w = extent.width;
	w->scaler->src_h = w->scaler->dst_h = extent.height;
	w->scaler->src_format = AV_PIX_FMT_BGR0;
	w->scaler->dst_format = AV_PIX_FMT_YUV420P;
	w->scaler->flags = SWS_BICUBIC | SWS_ACCURATE_RND;

	const int initialised = sws_init_context(w->scaler, NULL, NULL);
	if (initialised < 0)
	{
		return fail_writer(w, "cannot convert pixels to YUV", initialised);
	}

	const int* const bt709 = sws_getCoefficients(SWS_CS_ITU709);
	if (sws_setColorspaceDetails(w->scaler, bt709, 1, bt709, 0, 0, 1 << 16, 1 << 16) < 0)
	{
		return fail_writer(w, "cannot set the colour matrix of the conversion", 0);
	}

	return true;
}

static bool open_video(df_av_movie_writer* w, const AVCodec* codec)
{
	w->video = avcodec_alloc_context3(codec);
	if (w->video == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}

	AVCodecContext* const encoder = w->video;
	const ld_size extent = w->request.extent;
	const int32_t fps = w->request.frame_rate;
	const int32_t threads = df_clamp_i32(av_cpu_count(), 1, DF_MOST_ENCODER_THREADS);
	const int32_t speed = encoder_speed(extent, fps);

	encoder->width = extent.width;
	encoder->height = extent.height;
	encoder->pix_fmt = AV_PIX_FMT_YUV420P;
	encoder->time_base.num = 1;
	encoder->time_base.den = fps;
	encoder->framerate.num = fps;
	encoder->framerate.den = 1;
	encoder->sample_aspect_ratio.num = 1;
	encoder->sample_aspect_ratio.den = 1;
	const int32_t gop = (int32_t)llround(DF_KEY_FRAME_SECONDS * (double)fps);
	encoder->gop_size = df_max_i32(1, gop);
	encoder->max_b_frames = 0;
	encoder->thread_count = threads;
	encoder->bit_rate = w->request.video_bitrate > 0 ? w->request.video_bitrate
	                                                 : df_av_default_movie_bitrate(extent, fps);

	encoder->color_primaries = AVCOL_PRI_BT709;
	encoder->color_trc = AVCOL_TRC_BT709;
	encoder->colorspace = AVCOL_SPC_BT709;
	encoder->color_range = AVCOL_RANGE_MPEG;
	encoder->chroma_sample_location = AVCHROMA_LOC_LEFT;

	if ((w->format->oformat->flags & AVFMT_GLOBALHEADER) != 0)
	{
		encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	}

	AVDictionary* options = NULL;
	(void)av_dict_set(&options, "usage", "realtime", 0);
	(void)av_dict_set_int(&options, "cpu-used", df_min_i32(speed, 8), 0);
	(void)av_dict_set_int(&options, "row-mt", 1, 0);
	(void)av_dict_set_int(&options, "tile-columns", tile_columns_log2(extent.width, threads), 0);
	(void)av_dict_set_int(&options, "lag-in-frames", 0, 0);
	if (speed > 8)
	{
		char aom_buf[32];
		(void)snprintf(aom_buf, sizeof(aom_buf), "cpu-used=%" PRId32, speed);
		(void)av_dict_set(&options, "aom-params", aom_buf, 0);
	}

	const int opened = avcodec_open2(encoder, codec, &options);
	if (opened >= 0 && av_dict_count(options) > 0)
	{
		char warn_buf[128];
		(void)snprintf(warn_buf, sizeof(warn_buf), "the AV1 encoder ignored %d option(s)", av_dict_count(options));
		df_log(df_cs("df_av_movie_writer"), df_cs(warn_buf));
	}
	av_dict_free(&options);
	if (opened < 0)
	{
		return fail_writer(w, "the AV1 encoder would not open", opened);
	}

	w->video_stream = avformat_new_stream(w->format, NULL);
	if (w->video_stream == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}

	const int described = avcodec_parameters_from_context(w->video_stream->codecpar, encoder);
	if (described < 0)
	{
		return fail_writer(w, "cannot describe the video", described);
	}

	w->video_stream->time_base = encoder->time_base;
	w->video_stream->avg_frame_rate = encoder->framerate;
	w->video_stream->sample_aspect_ratio = encoder->sample_aspect_ratio;

	if (sys_event_init(&w->pool_returned, false, false, NULL) != DD_OK)
	{
		return fail_writer(w, "out of memory", 0);
	}
	w->pool_event_init = true;

	for (size_t i = 0; i < DF_PICTURES_IN_FLIGHT; ++i)
	{
		AVFrame* picture = av_frame_alloc();
		if (picture == NULL)
		{
			return fail_writer(w, "out of memory", 0);
		}
		picture->format = encoder->pix_fmt;
		picture->width = extent.width;
		picture->height = extent.height;
		picture->color_primaries = encoder->color_primaries;
		picture->color_trc = encoder->color_trc;
		picture->colorspace = encoder->colorspace;
		picture->color_range = encoder->color_range;
		picture->chroma_location = encoder->chroma_sample_location;
		picture->duration = 1;

		const int buffered = av_frame_get_buffer(picture, 0);
		if (buffered < 0)
		{
			av_frame_free(&picture);
			return fail_writer(w, "cannot make a picture to convert into", buffered);
		}

		w->pictures[i].frame = picture;
		w->pictures[i].refs = 0;
		w->pictures[i].owner = w;
		w->idle[w->idle_count++] = &w->pictures[i];
	}

	return open_scaler(w);
}

static bool open_audio(df_av_movie_writer* w, const AVCodec* codec)
{
	w->audio = avcodec_alloc_context3(codec);
	if (w->audio == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}

	AVCodecContext* const encoder = w->audio;
	const int32_t channels = df_clamp_i32(w->request.channels, 1, DF_MOVIE_MAX_CHANNELS);
	const int32_t rate = df_max_i32(8000, w->request.sample_rate);

	encoder->sample_fmt = AV_SAMPLE_FMT_FLTP;
	encoder->sample_rate = rate;
	encoder->time_base.num = 1;
	encoder->time_base.den = rate;
	encoder->bit_rate = df_max_i32(1, w->request.audio_bitrate);
	av_channel_layout_default(&encoder->ch_layout, channels);
	if ((w->format->oformat->flags & AVFMT_GLOBALHEADER) != 0)
	{
		encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	}

	const int opened = avcodec_open2(encoder, codec, NULL);
	if (opened < 0)
	{
		return fail_writer(w, "the AAC encoder would not open", opened);
	}

	w->audio_stream = avformat_new_stream(w->format, NULL);
	if (w->audio_stream == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}

	const int described = avcodec_parameters_from_context(w->audio_stream->codecpar, encoder);
	if (described < 0)
	{
		return fail_writer(w, "cannot describe the sound", described);
	}
	w->audio_stream->time_base = encoder->time_base;

	struct SwrContext* resampler = NULL;
	const int made = swr_alloc_set_opts2(&resampler, &encoder->ch_layout, AV_SAMPLE_FMT_FLTP, rate, &encoder->ch_layout,
	                                     AV_SAMPLE_FMT_S16, rate, 0, NULL);
	if (made < 0)
	{
		return fail_writer(w, "cannot convert sound for the encoder", made);
	}
	w->resampler = resampler;
	const int ready = swr_init(resampler);
	if (ready < 0)
	{
		return fail_writer(w, "cannot convert sound for the encoder", ready);
	}

	const int32_t frame_size = df_max_i32(1, encoder->frame_size);
	w->fifo = av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, channels, frame_size * 4);
	if (w->fifo == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}

	w->audio_frame = av_frame_alloc();
	if (w->audio_frame == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}
	w->audio_frame->format = encoder->sample_fmt;
	w->audio_frame->sample_rate = rate;
	w->audio_frame->nb_samples = frame_size;

	const int copied = av_channel_layout_copy(&w->audio_frame->ch_layout, &encoder->ch_layout);
	if (copied < 0)
	{
		return fail_writer(w, "out of memory", copied);
	}

	const int buffered = av_frame_get_buffer(w->audio_frame, 0);
	if (buffered < 0)
	{
		return fail_writer(w, "cannot make a frame of sound", buffered);
	}

	return true;
}

static bool encode_audio(df_av_movie_writer* w, bool flush)
{
	const int32_t frame_size = df_max_i32(1, w->audio->frame_size);

	while (av_audio_fifo_size(w->fifo) >= frame_size || (flush && av_audio_fifo_size(w->fifo) > 0))
	{
		const int32_t fifo_sz = av_audio_fifo_size(w->fifo);
		const int32_t count = fifo_sz < frame_size ? fifo_sz : frame_size;

		const int writable = av_frame_make_writable(w->audio_frame);
		if (writable < 0)
		{
			return fail_writer(w, "cannot make a frame of sound", writable);
		}

		w->audio_frame->nb_samples = count;
		if (av_audio_fifo_read(w->fifo, (void* const*)w->audio_frame->extended_data, count) != count)
		{
			return fail_writer(w, "cannot read the sound waiting to be encoded", 0);
		}

		w->audio_frame->pts = w->audio_pts;
		w->audio_pts += count;
		if (!send_and_drain(w, w->audio, w->audio_frame, w->audio_stream, w->audio_packet))
		{
			return false;
		}
	}

	return true;
}

static bool append_samples(df_av_movie_writer* w, const int16_t* samples, int32_t frames)
{
	const int32_t channels = w->audio->ch_layout.nb_channels;
	if (channels <= 0 || channels > DF_MOVIE_MAX_CHANNELS || frames <= 0)
	{
		return false;
	}

	const size_t needed = (size_t)channels * (size_t)frames;
	if (df_array_reserve(&w->planes_buf, needed) != DD_OK)
	{
		return fail_writer(w, "out of memory", 0);
	}
	w->planes_buf.count = needed;

	float* base = (float*)(void*)w->planes_buf.p;
	uint8_t* plane_ptrs[DF_MOVIE_MAX_CHANNELS];
	for (int32_t c = 0; c < channels; ++c)
	{
		plane_ptrs[c] = (uint8_t*)(void*)(base + (size_t)c * (size_t)frames);
	}

	const uint8_t* input = (const uint8_t*)(const void*)samples;
	const int converted = swr_convert(w->resampler, plane_ptrs, frames, &input, frames);
	if (converted < 0)
	{
		return fail_writer(w, "cannot convert sound for the encoder", converted);
	}

	if (av_audio_fifo_write(w->fifo, (void* const*)plane_ptrs, converted) != converted)
	{
		return fail_writer(w, "cannot queue sound for the encoder", 0);
	}

	w->audio_next += converted;
	return true;
}

static bool append_silence(df_av_movie_writer* w, int64_t frames)
{
	const size_t channels = (size_t)w->audio->ch_layout.nb_channels;
	const int64_t most = 8192;
	static const int16_t quiet[8192 * 2] = {0};
	const size_t cap_frames = sizeof(quiet) / (sizeof(int16_t) * channels);
	const int64_t chunk_max = (int64_t)cap_frames < most ? (int64_t)cap_frames : most;

	for (int64_t left = frames; left > 0;)
	{
		const int32_t chunk = (int32_t)(left < chunk_max ? left : chunk_max);
		if (!append_samples(w, quiet, chunk))
		{
			return false;
		}
		left -= chunk;
	}
	return true;
}

static bool open_writer(df_av_movie_writer* w)
{
	const ld_size extent = w->request.extent;
	if (extent.width <= 0 || extent.height <= 0 || w->request.frame_rate <= 0)
	{
		return fail_writer(w, "invalid movie geometry", 0);
	}

	const AVCodec* const video = avcodec_find_encoder_by_name(DF_VIDEO_ENCODER_NAME);
	if (video == NULL)
	{
		return fail_writer(w, "this FFmpeg has no AV1 encoder", 0);
	}

	const AVCodec* audio = NULL;
	if (w->request.with_audio)
	{
		audio = avcodec_find_encoder_by_name(DF_AUDIO_ENCODER_NAME);
		if (audio == NULL)
		{
			return fail_writer(w, "this FFmpeg has no AAC encoder", 0);
		}
	}

	AVFormatContext* format = NULL;
	const int made = avformat_alloc_output_context2(&format, NULL, DF_CONTAINER_NAME, w->path_buf);
	if (made < 0 || format == NULL)
	{
		return fail_writer(w, "cannot make an MP4 writer", made);
	}
	w->format = format;

	w->video_packet = av_packet_alloc();
	w->audio_packet = av_packet_alloc();
	if (w->video_packet == NULL || w->audio_packet == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}

	if (!open_video(w, video) || (audio != NULL && !open_audio(w, audio)))
	{
		return false;
	}

	const int created = avio_open2(&w->format->pb, w->path_buf, AVIO_FLAG_WRITE, NULL, NULL);
	if (created < 0)
	{
		return fail_writer(w, "cannot create the file", created);
	}
	w->created_file = true;

	AVDictionary* options = NULL;
	(void)av_dict_set(&options, "movflags", "+faststart", 0);
	const int started = avformat_write_header(w->format, &options);
	av_dict_free(&options);
	if (started < 0)
	{
		return fail_writer(w, "cannot write the MP4's header", started);
	}

	sys_tasks_config tcfg;
	tcfg.threads = 1u;
	tcfg.max_strands = 1u;
	if (sys_tasks_create(&tcfg, w->alloc, &w->worker_tasks, NULL) != DD_OK)
	{
		return fail_writer(w, "cannot start the worker that encodes the pictures", 0);
	}

	w->worker_ring = (sys_task*)w->alloc->alloc(w->alloc->ctx, sizeof(sys_task) * DF_MOVIE_WORKER_QUEUE_CAP);
	if (w->worker_ring == NULL)
	{
		return fail_writer(w, "out of memory", 0);
	}
	sys_queue_init(&w->worker_queue, w->worker_tasks,
	               (sys_task_slice){.p = w->worker_ring, .len = DF_MOVIE_WORKER_QUEUE_CAP});

	w->worker_queue_list[0] = &w->worker_queue;
	sys_strand_options sopts;
	memset(&sopts, 0, sizeof(sopts));
	sopts.priority = SYS_PRIORITY_NORMAL;
	sopts.max_concurrency = 1u;

	if (sys_strand_start(w->worker_tasks, (sys_queue_list){.p = w->worker_queue_list, .len = 1u}, &sopts,
	                     &w->worker_strand) != DD_OK)
	{
		return fail_writer(w, "cannot start the worker that encodes the pictures", 0);
	}
	w->worker_started = true;
	w->writing = true;
	return true;
}

static void av_movie_writer_destroy(df_movie_writer* base);
static bool av_movie_writer_write_frame(df_movie_writer* base, const df_image* image, double time);
static bool av_movie_writer_write_audio(df_movie_writer* base, dd_view_i16 samples, double time);
static bool av_movie_writer_close(df_movie_writer* base);
static void av_movie_writer_abandon(df_movie_writer* base);
static dd_string av_movie_writer_last_error(df_movie_writer* base, dd_slice_u8 out);

static const df_movie_writer_ops av_movie_writer_ops = {
	.destroy = av_movie_writer_destroy,
	.write_frame = av_movie_writer_write_frame,
	.write_audio = av_movie_writer_write_audio,
	.close = av_movie_writer_close,
	.abandon = av_movie_writer_abandon,
	.last_error = av_movie_writer_last_error,
};

void df_movie_writer_destroy(df_movie_writer* writer)
{
	if (writer != NULL)
	{
		writer->ops->destroy(writer);
	}
}

bool df_movie_writer_write_frame(df_movie_writer* writer, const df_image* image, double time)
{
	if (writer == NULL)
	{
		return false;
	}
	return writer->ops->write_frame(writer, image, time);
}

bool df_movie_writer_write_audio(df_movie_writer* writer, dd_view_i16 samples, double time)
{
	if (writer == NULL)
	{
		return false;
	}
	return writer->ops->write_audio(writer, samples, time);
}

bool df_movie_writer_close(df_movie_writer* writer)
{
	if (writer == NULL)
	{
		return false;
	}
	return writer->ops->close(writer);
}

void df_movie_writer_abandon(df_movie_writer* writer)
{
	if (writer != NULL)
	{
		writer->ops->abandon(writer);
	}
}

dd_string df_movie_writer_last_error(df_movie_writer* writer, dd_slice_u8 out)
{
	if (writer == NULL || out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	return writer->ops->last_error(writer, out);
}

df_movie_writer* df_av_create_movie_writer(const df_movie_writer_request* request)
{
	if (request == NULL)
	{
		return NULL;
	}

	const dd_allocator* alloc = df_alloc();
	df_av_movie_writer* w = (df_av_movie_writer*)alloc->alloc(alloc->ctx, sizeof(*w));
	if (w == NULL)
	{
		return NULL;
	}

	memset(w, 0, sizeof(*w));
	w->base.ops = &av_movie_writer_ops;
	w->alloc = alloc;
	w->request = *request;
	w->path = df_path_copy(dd_slice_of((uint8_t*)w->path_buf, sizeof(w->path_buf)), request->path);
	w->request.path = w->path;
	w->next_slot = -1;
	w->audio_next = -1;
	df_array_init(&w->planes_buf, sizeof(float));

	if (!open_writer(w))
	{
		char msg[DF_MESSAGE_CAP];
		const dd_slice_u8 msg_out = dd_slice_of(msg, sizeof msg);
		(void)df_text_copy(msg_out, df_cs("cannot write: "));
		df_log(df_cs("df_av_create_movie_writer"), df_text_append(msg_out, df_cs(w->error_buf)));
		av_movie_writer_abandon(&w->base);
		alloc->free(alloc->ctx, w, sizeof(*w));
		return NULL;
	}

	return &w->base;
}

static void av_movie_writer_destroy(df_movie_writer* base)
{
	if (base == NULL)
	{
		return;
	}
	df_av_movie_writer* writer = (df_av_movie_writer*)(void*)base;
	av_movie_writer_abandon(base);
	const dd_allocator* alloc = writer->alloc;
	alloc->free(alloc->ctx, writer, sizeof(*writer));
}

static bool av_movie_writer_write_frame(df_movie_writer* base, const df_image* image, double time)
{
	df_av_movie_writer* writer = (df_av_movie_writer*)(void*)base;
	if (writer == NULL || !writer->writing || sys_atomic_load_u32(&writer->failed) != 0 || image == NULL ||
	    image->pixels.pixels == NULL)
	{
		return false;
	}

	const int32_t w = image->pixels.width;
	const int32_t h = image->pixels.height;
	if (w != writer->request.extent.width || h != writer->request.extent.height)
	{
		return refuse_writer(writer, "frame does not match the movie geometry");
	}
	if (!draw_pixel_is_packed(image->pixels.format))
	{
		return refuse_writer(writer, "frame is not packed 32-bit pixels");
	}
	if (!isfinite(time) || time < 0.0)
	{
		return refuse_writer(writer, "a frame's time is not a time in the movie");
	}

	const int64_t slot = llround(time * (double)writer->request.frame_rate);
	if (writer->next_slot < 0)
	{
		writer->next_slot = slot;
	}
	else if (slot < writer->next_slot)
	{
		return refuse_writer(writer, "a frame is not after the one before it");
	}
	else if (slot - writer->next_slot > (int64_t)(DF_LONGEST_GAP_SECONDS * (double)writer->request.frame_rate))
	{
		return refuse_writer(writer, "a frame is too far after the one before it");
	}

	while (writer->next_slot < slot)
	{
		if (!post_picture(writer, writer->last, writer->next_slot++))
		{
			return false;
		}
	}

	const uint64_t waited = sys_monotonic_ns();
	df_movie_picture* picture = take_picture(writer);
	if (picture == NULL)
	{
		return false;
	}

	const uint64_t converting = sys_monotonic_ns();
	writer->wait_seconds += (double)(converting - waited) / 1e9;

	const int writable = av_frame_make_writable(picture->frame);
	if (writable < 0)
	{
		movie_picture_release(picture);
		return fail_writer(writer, "cannot make a picture to convert into", writable);
	}

	const uint8_t* const source[4] = {image->pixels.pixels, NULL, NULL, NULL};
	const int stride[4] = {(int)image->pixels.stride, 0, 0, 0};

	if (sws_scale(writer->scaler, source, stride, 0, h, picture->frame->data, picture->frame->linesize) != h)
	{
		movie_picture_release(picture);
		return fail_writer(writer, "cannot convert a frame to YUV", 0);
	}

	writer->convert_seconds += (double)(sys_monotonic_ns() - converting) / 1e9;

	if (writer->last != NULL)
	{
		movie_picture_release(writer->last);
	}
	writer->last = movie_picture_retain(picture);
	++writer->frames;

	const bool posted = post_picture(writer, picture, writer->next_slot++);
	movie_picture_release(picture);
	return posted;
}

static bool av_movie_writer_write_audio(df_movie_writer* base, dd_view_i16 samples, double time)
{
	df_av_movie_writer* writer = (df_av_movie_writer*)(void*)base;
	if (writer == NULL || !writer->writing || sys_atomic_load_u32(&writer->failed) != 0 || writer->audio == NULL ||
	    samples.p == NULL || samples.len == 0)
	{
		return false;
	}

	const int32_t channels = writer->audio->ch_layout.nb_channels;
	int64_t frames = (int64_t)(samples.len / (size_t)channels);
	if (frames == 0)
	{
		return true;
	}

	if (!isfinite(time) || time < 0.0)
	{
		return refuse_writer(writer, "a sound's time is not a time in the movie");
	}

	const double rate = (double)writer->audio->sample_rate;
	const int64_t start = llround(time * rate);
	const int16_t* ptr = samples.p;

	if (writer->audio_next < 0)
	{
		writer->audio_next = writer->audio_pts = start;
	}
	else if (start > writer->audio_next)
	{
		const int64_t gap = start - writer->audio_next;
		if (gap > (int64_t)(DF_LONGEST_GAP_SECONDS * rate))
		{
			return refuse_writer(writer, "a sound is too far after the one before it");
		}
		if (!append_silence(writer, gap))
		{
			return false;
		}
	}
	else if (start < writer->audio_next)
	{
		const int64_t diff = writer->audio_next - start;
		const int64_t overlap = frames < diff ? frames : diff;
		ptr += overlap * channels;
		frames -= overlap;
		if (frames == 0)
		{
			return true;
		}
	}

	if (!append_samples(writer, ptr, (int32_t)frames))
	{
		return false;
	}
	return encode_audio(writer, false);
}

static bool av_movie_writer_close(df_movie_writer* base)
{
	df_av_movie_writer* writer = (df_av_movie_writer*)(void*)base;
	if (writer == NULL || writer->format == NULL || !writer->writing)
	{
		return false;
	}

	writer->writing = false;
	while (writer->worker_started && sys_queue_size(&writer->worker_queue) > 0)
	{
		sys_sleep_ms(1);
	}
	stop_worker(writer);

	bool ok = (sys_atomic_load_u32(&writer->failed) == 0) &&
	          send_and_drain(writer, writer->video, NULL, writer->video_stream, writer->video_packet);

	if (ok && writer->audio != NULL)
	{
		ok = encode_audio(writer, true) &&
		     send_and_drain(writer, writer->audio, NULL, writer->audio_stream, writer->audio_packet);
	}

	if (ok)
	{
		const int trailer = av_write_trailer(writer->format);
		if (trailer < 0)
		{
			ok = fail_writer(writer, "cannot finish the MP4", trailer);
		}
	}

	const int closed = avio_closep(&writer->format->pb);
	if (ok && closed < 0)
	{
		ok = fail_writer(writer, "cannot close the file", closed);
	}

	if (ok)
	{
		const double denom = writer->frames > 0 ? (double)writer->frames : 1.0;
		const double conv_ms = writer->frames > 0 ? writer->convert_seconds * 1000.0 / denom : 0.0;
		const double enc_ms = writer->frames > 0 ? writer->encode_seconds * 1000.0 / denom : 0.0;
		const double wait_ms = writer->frames > 0 ? writer->wait_seconds * 1000.0 / denom : 0.0;
		const dd_string name = sys_path_file_name(writer->path);

		char log_buf[DF_MESSAGE_CAP];
		(void)snprintf(log_buf, sizeof(log_buf),
		               "Wrote %.*s: %" PRId32 "x%" PRId32 " at %" PRId32 " fps, %" PRId64 " frames, %" PRId64
		               " kbit/s, speed %" PRId32
		               "; a frame took %.1f ms to convert and %.1f ms in the encoder, and waited %.1f ms for it",
		               (int)name.len, (const char*)name.p, writer->request.extent.width, writer->request.extent.height,
		               writer->request.frame_rate, writer->frames, writer->video->bit_rate / 1000,
		               encoder_speed(writer->request.extent, writer->request.frame_rate), conv_ms, enc_ms, wait_ms);
		df_log(df_cs("df_av_movie_writer_close"), df_cs(log_buf));
		writer->created_file = false;
	}

	release_writer_resources(writer);
	return ok;
}

static void av_movie_writer_abandon(df_movie_writer* base)
{
	df_av_movie_writer* writer = (df_av_movie_writer*)(void*)base;
	if (writer == NULL)
	{
		return;
	}
	writer->writing = false;
	sys_atomic_store_u32(&writer->quitting, 1u);
	stop_worker(writer);
	release_writer_resources(writer);

	if (writer->created_file)
	{
		writer->created_file = false;
		(void)sys_path_delete(writer->path, NULL);
	}
}

static dd_string av_movie_writer_last_error(df_movie_writer* base, dd_slice_u8 out)
{
	df_av_movie_writer* writer = (df_av_movie_writer*)(void*)base;
	if (writer == NULL || out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	sys_mutex_lock_shared(&writer->error_lock);
	const dd_string err = df_text_copy(out, dd_string_make((const uint8_t*)writer->error_buf, writer->error_len));
	sys_mutex_unlock_shared(&writer->error_lock);
	return err;
}

int32_t df_av_default_movie_bitrate(ld_size extent, int32_t frame_rate)
{
	const double bits = (double)extent.width * (double)extent.height * (double)df_max_i32(1, frame_rate) *
	                    DF_DEFAULT_BITS_PER_PIXEL;
	return (int32_t)df_clamp_f64(bits, DF_MIN_BITRATE, DF_MAX_BITRATE);
}

bool df_av_can_write_movies(void)
{
	static sys_mutex probe_mutex;
	static uint32_t probed = 0;
	static bool answer = false;

	if (sys_atomic_load_u32(&probed) != 0)
	{
		return answer;
	}

	sys_mutex_lock_exclusive(&probe_mutex);
	if (probed == 0)
	{
		const bool has_video = avcodec_find_encoder_by_name(DF_VIDEO_ENCODER_NAME) != NULL;
		const bool has_audio = avcodec_find_encoder_by_name(DF_AUDIO_ENCODER_NAME) != NULL;

		AVFormatContext* format = NULL;
		const bool has_container = avformat_alloc_output_context2(&format, NULL, DF_CONTAINER_NAME, NULL) >= 0 &&
		                           format != NULL;
		if (format != NULL)
		{
			avformat_free_context(format);
		}

		if (!has_video || !has_audio || !has_container)
		{
			char msg[128];
			(void)snprintf(msg, sizeof(msg), "required movie encoders unavailable (AV1: %d, AAC: %d, MP4: %d)",
			               (int)has_video, (int)has_audio, (int)has_container);
			df_log(df_cs("df_av_can_write_movies"), df_cs(msg));
		}

		answer = has_video && has_audio && has_container;
		sys_atomic_store_u32(&probed, 1u);
	}
	sys_mutex_unlock_exclusive(&probe_mutex);
	return answer;
}
