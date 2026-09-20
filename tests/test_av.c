// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for the audio and video layer (av*) -- stream naming, audio buffering, resampling and
// visualization, container probing, seeking, and playback timing, and the hover preview decoder. The C++ case for a
// read-thread command that throws has no counterpart: the C player's commands are tagged values that cannot throw.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include "app.h"
#include "app_settings.h"
#include "app_text.h"
#include "av_deinterlace.h"
#include "av_format.h"
#include "av_player.h"
#include "av_sound.h"
#include "av_visualizer.h"
#include "files.h"
#include "model.h"
#include "model_display.h"
#include "model_faces.h"
#include "model_property.h"
#include "model_search.h"
#include "ui_music.h"

#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/audio.h"
#include "libdesktop/sys/cpu.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const double TEST_PI = 3.14159265358979323846;

/* ---- Shared helpers for test_av.c ---------------------------------------------------------------------------- */

static dd_string test_file_path(dd_string name, dd_slice_u8 out)
{
	uint8_t base_buf[DF_PATH_CAP];
	const dd_string base = df_test_files_folder(dd_slice_of(base_buf, sizeof base_buf));
	char combined[DF_PATH_CAP];
	const int n = snprintf(combined, sizeof combined, "%.*s/%.*s", (int)base.len, (const char*)base.p, (int)name.len,
	                       (const char*)name.p);
	if (n <= 0 || (size_t)n >= sizeof combined)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)combined, (size_t)n));
}

static dd_string test_excluded1_path(dd_string name, dd_slice_u8 out)
{
	uint8_t base_buf[DF_PATH_CAP];
	const dd_string base = df_test_files_folder(dd_slice_of(base_buf, sizeof base_buf));
	char combined[DF_PATH_CAP];
	const int n = snprintf(combined, sizeof combined, "%.*s/excluded1/%.*s", (int)base.len, (const char*)base.p,
	                       (int)name.len, (const char*)name.p);
	if (n <= 0 || (size_t)n >= sizeof combined)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)combined, (size_t)n));
}

static bool test_path_exists(dd_string path)
{
	sys_file_info fi;
	return sys_path_info(path, &fi, NULL) == DD_OK;
}

static double image_time(const df_image* img)
{
	return img != NULL ? (double)img->timestamp / 1000000.0 : 0.0;
}

static bool image_is_valid(const df_image* img)
{
	return img != NULL && img->pixels.width > 0 && img->pixels.height > 0 && img->pixels.pixels != NULL;
}

static uint32_t image_get_pixel(const df_image* img, int32_t x, int32_t y)
{
	const uint8_t* row = img->pixels.pixels + (size_t)y * (size_t)img->pixels.stride;
	uint32_t px = 0;
	memcpy(&px, row + (size_t)x * 4, 4);
	return px;
}

static void tally_lock_cb(void* ctx)
{
	sys_mutex_lock_exclusive((sys_mutex*)ctx);
}

static void tally_unlock_cb(void* ctx)
{
	sys_mutex_unlock_exclusive((sys_mutex*)ctx);
}

static void no_wake(void* ctx)
{
	(void)ctx;
}

static void prime_video_only_session(df_av_session* ses, int32_t passes)
{
	for (int32_t i = 0; i < passes; ++i)
	{
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
	}
}

/* ---- Audio tests --------------------------------------------------------------------------------------------- */

static void should_format_audio_stream_names(dd_test* t)
{
	uint8_t buf[DF_LINE_CAP];
	df_av_stream_info stream;
	df_av_stream_info_init(&stream);
	stream.type = DF_AV_STREAM_AUDIO;
	stream.language = df_intern(df_cs("eng"));
	stream.audio_channels = 2;
	df_expect_text_ieq(t, df_cs("English - stereo"),
	                   df_format_audio_stream_name(&stream, 1, dd_slice_of(buf, sizeof buf)), "language and channels",
	                   __FILE__, __LINE__);

	stream.language = df_string_empty();
	stream.title = df_intern(df_cs("Director"));
	stream.is_commentary = true;
	stream.audio_channels = 6;
	df_expect_text_ieq(t, df_cs("Director - commentary - 5.1 surround"),
	                   df_format_audio_stream_name(&stream, 1, dd_slice_of(buf, sizeof buf)),
	                   "title, role and channels", __FILE__, __LINE__);

	df_av_stream_info_free(&stream);
	df_av_stream_info_init(&stream);
	stream.type = DF_AV_STREAM_AUDIO;
	stream.audio_channels = 2;
	df_expect_text_ieq(t, df_cs("Audio track 2 - stereo"),
	                   df_format_audio_stream_name(&stream, 2, dd_slice_of(buf, sizeof buf)), "numbered fallback",
	                   __FILE__, __LINE__);

	stream.audio_channels = 0;
	stream.codec = df_intern(df_cs("aac"));
	df_expect_text_ieq(t, df_cs("Audio track 3 - aac"),
	                   df_format_audio_stream_name(&stream, 3, dd_slice_of(buf, sizeof buf)), "codec fallback",
	                   __FILE__, __LINE__);

	df_av_stream_info_free(&stream);
}

static void should_compact_consumed_audio_only_when_needed(dd_test* t)
{
	struct
	{
		int16_t samples[DF_AV_FFT_BUFFER_SIZE * 4];
		df_av_visualizer visualizer;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_audio_info format;
	df_audio_info_init(&format);
	format.channel_layout = df_av_get_def_channel_layout(2);
	format.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT;
	format.sample_rate = 10;

	df_audio_buffer buffer;
	df_audio_buffer_init_empty(&buffer);
	df_audio_buffer_init(&buffer, &format);

	uint8_t first[60];
	uint8_t second[40];
	memset(first, 0, sizeof first);
	memset(second, 0, sizeof second);
	df_audio_buffer_append(&buffer, dd_view_u8_make(first, sizeof first), 1.0, 1);
	df_audio_buffer_remove(&buffer, 40);
	df_audio_buffer_append(&buffer, dd_view_u8_make(second, sizeof second), 2.0, 1);

	df_expect_u32_eq(t, 60u, df_audio_buffer_used_bytes(&buffer), "audio bytes retained after cursor compaction",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.5, df_audio_buffer_seconds(&buffer), "audio duration retained after cursor compaction",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.5, df_audio_buffer_start_time(&buffer), "audio start time follows appended frame timing",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 3.0, df_audio_buffer_end_time(&buffer), "audio end time follows appended frame timing",
	                 __FILE__, __LINE__);

	df_audio_buffer_free(&buffer);
	df_audio_info_free(&format);

	df_audio_info visualizer_format;
	df_audio_info_init(&visualizer_format);
	visualizer_format.channel_layout = df_av_get_def_channel_layout(2);
	visualizer_format.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT;
	visualizer_format.sample_rate = 48000;

	df_audio_buffer visualizer_buffer;
	df_audio_buffer_init_empty(&visualizer_buffer);
	df_audio_buffer_init(&visualizer_buffer, &visualizer_format);

	memset(storage->samples, 0, sizeof storage->samples);
	for (size_t i = 0; i < DF_AV_FFT_BUFFER_SIZE * 2; ++i)
	{
		storage->samples[i] = 100;
	}
	for (size_t frame = 0; frame < DF_AV_FFT_BUFFER_SIZE; ++frame)
	{
		const int16_t sample =
			(int16_t)(12000.0 * sin(2.0 * TEST_PI * 16.0 * (double)frame / (double)DF_AV_FFT_BUFFER_SIZE));
		const size_t i = DF_AV_FFT_BUFFER_SIZE * 2 + frame * 2;
		storage->samples[i] = sample;
		storage->samples[i + 1] = sample;
	}
	df_audio_buffer_append(&visualizer_buffer,
	                       dd_view_u8_make((const uint8_t*)storage->samples, sizeof storage->samples), 0.0, 1);
	df_audio_buffer_remove(&visualizer_buffer, DF_AV_FFT_BUFFER_SIZE * 4);

	df_av_visualizer_init(&storage->visualizer);
	const dd_view_u8 remaining = df_audio_buffer_cdata(&visualizer_buffer);
	const dd_view_i16 stereo = {(const int16_t*)remaining.p, remaining.len / sizeof(int16_t)};
	df_av_visualizer_update(&storage->visualizer, stereo, (int32_t)visualizer_buffer.format.sample_rate,
	                        df_audio_buffer_start_time(&visualizer_buffer));
	df_expect_bool_eq(t, true, df_av_visualizer_step(&storage->visualizer, 1.0),
	                  "visualizer consumes the live audio window", __FILE__, __LINE__);
	const df_av_visualizer_frame current = df_av_visualizer_test_current_frame(&storage->visualizer);
	bool any_positive = false;
	for (size_t b = 0; b < DF_AV_VISUALIZER_BAR_COUNT; ++b)
	{
		if (current.data[0][b] > 0)
		{
			any_positive = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, any_positive, "visualizer ignores consumed samples before the cursor", __FILE__,
	                  __LINE__);

	df_audio_buffer_free(&visualizer_buffer);
	df_audio_info_free(&visualizer_format);
	dd_free(t->alloc, storage, sizeof *storage);
}

static df_audio_info make_layout_info(uint64_t mask, int32_t channels)
{
	df_audio_info format;
	df_audio_info_init(&format);
	format.channel_layout = df_av_get_channel_layout(mask, channels);
	return format;
}

static uint64_t layout_mask_of(const df_audio_info* format)
{
	const AVChannelLayout* h = df_channel_layout_handle(format->channel_layout);
	return (h != NULL && h->order == AV_CHANNEL_ORDER_NATIVE) ? h->u.mask : 0;
}

// An endpoint's frames hold its own count of channels, and its speaker mask only places them. A mask
// that disagrees once made a mono endpoint with a stereo mask take stereo frames - twice the bytes of
// the buffer it hands out for them.
static void should_lay_out_an_endpoint_by_its_channel_count(dd_test* t)
{
	df_audio_info quad = make_layout_info(AV_CH_LAYOUT_QUAD, 4);
	df_expect_u32_eq(t, 4u, df_audio_info_channel_count(&quad), "a mask naming every channel", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, layout_mask_of(&quad) == AV_CH_LAYOUT_QUAD, "places them on its speakers", __FILE__,
	                  __LINE__);
	df_audio_info_free(&quad);

	df_audio_info fewer = make_layout_info(AV_CH_LAYOUT_5POINT1_BACK, 4);
	df_expect_u32_eq(t, 4u, df_audio_info_channel_count(&fewer),
	                 "speakers named past the endpoint's channels are ignored", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, layout_mask_of(&fewer) == AV_CH_LAYOUT_3POINT1, "and its first four kept", __FILE__,
	                  __LINE__);
	df_audio_info_free(&fewer);

	df_audio_info mono = make_layout_info(AV_CH_LAYOUT_STEREO, 1);
	df_expect_u32_eq(t, 1u, df_audio_info_channel_count(&mono), "a mono endpoint with a stereo mask", __FILE__,
	                 __LINE__);
	df_audio_info_free(&mono);

	df_audio_info six_stereo = make_layout_info(AV_CH_LAYOUT_STEREO, 6);
	df_expect_u32_eq(t, 6u, df_audio_info_channel_count(&six_stereo), "channels beyond the speakers named count",
	                 __FILE__, __LINE__);
	df_audio_info_free(&six_stereo);

	df_audio_info six_unmasked = make_layout_info(0, 6);
	df_expect_u32_eq(t, 6u, df_audio_info_channel_count(&six_unmasked),
	                 "missing speaker mask uses endpoint channel count", __FILE__, __LINE__);
	df_audio_info_free(&six_unmasked);
}

// An endpoint with room for a set number of frames, keeping what it is handed.
typedef struct fake_audio_output
{
	pf_audio_format mix;
	size_t frame_bytes;
	size_t room_frames;
	df_array written; /* uint8_t */
} fake_audio_output;

static void fake_audio_output_write_from_buffer(fake_audio_output* endpoint, df_audio_buffer* buffer)
{
	const dd_view_u8 samples = df_audio_buffer_cdata(buffer);
	const size_t avail_frames = samples.len / endpoint->frame_bytes;
	const size_t frames = avail_frames < endpoint->room_frames ? avail_frames : endpoint->room_frames;
	const size_t bytes = frames * endpoint->frame_bytes;
	if (bytes > 0)
	{
		(void)df_array_append(&endpoint->written, dd_view_u8_make(samples.p, bytes));
		endpoint->room_frames -= frames;
		df_audio_buffer_remove(buffer, (uint32_t)bytes);
	}
}

// The playback and preview buffers are laid out by the format their endpoint describes, hand it what
// it has room for, and keep the rest queued, in order and on time, for the next write.
static void should_hand_an_endpoint_the_samples_it_has_room_for(dd_test* t)
{
	fake_audio_output endpoint;
	endpoint.mix = (pf_audio_format){10, 2, PF_SAMPLE_S16, AV_CH_LAYOUT_STEREO};
	endpoint.frame_bytes = 4;
	endpoint.room_frames = 0;
	df_array_init(&endpoint.written, 1);

	df_audio_info format = df_av_audio_info(endpoint.mix);
	df_expect_u32_eq(t, 10u, format.sample_rate, "the endpoint's rate", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, format.sample_fmt == DF_AUDIO_SAMPLE_SIGNED_16BIT, "its samples", __FILE__, __LINE__);
	df_expect_u32_eq(t, 2u, df_audio_info_channel_count(&format), "and its channels lay out the buffer", __FILE__,
	                 __LINE__);

	df_audio_buffer buffer;
	df_audio_buffer_init_empty(&buffer);
	df_audio_buffer_init(&buffer, &format);

	uint8_t second[40];
	for (size_t i = 0; i < sizeof second; ++i)
	{
		second[i] = (uint8_t)(i + 1);
	}
	df_audio_buffer_append(&buffer, dd_view_u8_make(second, sizeof second), 5.0, 1);

	endpoint.room_frames = 3;
	fake_audio_output_write_from_buffer(&endpoint, &buffer);
	df_expect_u32_eq(t, 12u, (uint32_t)endpoint.written.count, "the endpoint takes the frames it has room for",
	                 __FILE__, __LINE__);
	df_expect_u32_eq(t, 28u, df_audio_buffer_used_bytes(&buffer), "and the rest stays queued", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_equiv(df_audio_buffer_start_time(&buffer), 5.3),
	                  "from the time the endpoint reached", __FILE__, __LINE__);

	fake_audio_output_write_from_buffer(&endpoint, &buffer);
	df_expect_u32_eq(t, 28u, df_audio_buffer_used_bytes(&buffer), "a full endpoint takes nothing", __FILE__, __LINE__);

	endpoint.room_frames = 100;
	fake_audio_output_write_from_buffer(&endpoint, &buffer);
	df_expect_bool_eq(t, true, df_audio_buffer_is_empty(&buffer), "and one with room takes the rest", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(
		t, true, endpoint.written.count == sizeof second && memcmp(endpoint.written.p, second, sizeof second) == 0,
		"in order", __FILE__, __LINE__);

	df_audio_buffer_free(&buffer);
	df_audio_info_free(&format);
	df_array_free(&endpoint.written);

	df_audio_info surround = df_av_audio_info((pf_audio_format){48000, 6, PF_SAMPLE_F32, AV_CH_LAYOUT_5POINT1});
	df_expect_bool_eq(t, true, surround.sample_fmt == DF_AUDIO_SAMPLE_SIGNED_FLOAT, "float samples", __FILE__,
	                  __LINE__);
	df_expect_u32_eq(t, 6u, df_audio_info_channel_count(&surround), "on six channels", __FILE__, __LINE__);
	df_audio_info_free(&surround);

	df_audio_info int32_fmt = df_av_audio_info((pf_audio_format){48000, 2, PF_SAMPLE_S32, 0});
	df_expect_bool_eq(t, true, int32_fmt.sample_fmt == DF_AUDIO_SAMPLE_SIGNED_32BIT, "32-bit samples", __FILE__,
	                  __LINE__);
	df_audio_info_free(&int32_fmt);

	df_audio_info none_fmt = df_av_audio_info((pf_audio_format){48000, 2, PF_SAMPLE_NONE, 0});
	df_expect_bool_eq(t, true, none_fmt.sample_fmt == DF_AUDIO_SAMPLE_NONE, "and none the mixer does not speak",
	                  __FILE__, __LINE__);
	df_audio_info_free(&none_fmt);
}

static int16_t audio_ramp_sample(const df_audio_buffer* buffer, size_t i)
{
	return ((const int16_t*)(buffer->data + buffer->start_pos))[i];
}

static void should_ramp_audio_at_buffer_edges(dd_test* t)
{
	df_audio_info format;
	df_audio_info_init(&format);
	format.channel_layout = df_av_get_def_channel_layout(2);
	format.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT;
	format.sample_rate = 1000;

	df_audio_buffer buffer;
	df_audio_buffer_init_empty(&buffer);
	df_audio_buffer_init(&buffer, &format);

	int16_t samples[2000];
	for (size_t i = 0; i < 2000; ++i)
	{
		samples[i] = 1000;
	}
	df_audio_buffer_append(&buffer, dd_view_u8_make((const uint8_t*)samples, sizeof samples), 0.0, 1);

	df_audio_buffer_apply_fade_in(&buffer, 0.010);
	df_audio_buffer_apply_fade_out(&buffer, 0.010);

	// 1000 frames of stereo audio at 1kHz, so a 10ms ramp covers 10 frames = 20 samples.
	df_expect_bool_eq(t, true, audio_ramp_sample(&buffer, 0) < 200, "playback starts near silence", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1000, (int32_t)audio_ramp_sample(&buffer, 19), "the fade in reaches full level after 10ms",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 1000, (int32_t)audio_ramp_sample(&buffer, 1000), "audio between the ramps is untouched",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)audio_ramp_sample(&buffer, 1999), "playback ends at silence", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, audio_ramp_sample(&buffer, 1979) == 1000, "the fade out only covers the last 10ms",
	                  __FILE__, __LINE__);
	df_expect_u32_eq(t, 4000u, df_audio_buffer_used_bytes(&buffer), "ramping does not consume buffered audio", __FILE__,
	                 __LINE__);

	df_audio_buffer_free(&buffer);
	df_audio_info_free(&format);
}

static int32_t animate_visualizer_level(df_av_visualizer* visualizer, double frame_seconds)
{
	df_av_visualizer_init(visualizer);
	df_av_visualizer_frame peak;
	memset(&peak, 0, sizeof peak);
	peak.data[0][8] = 1000;
	df_av_visualizer_test_push_frame(visualizer, &peak);

	for (double time = 0.0; time <= 0.1; time += frame_seconds)
	{
		(void)df_av_visualizer_step(visualizer, time);
	}

	const df_av_visualizer_frame current = df_av_visualizer_test_current_frame(visualizer);
	return current.data[0][8];
}

static void should_time_visualizer_independently_of_refresh_rate(dd_test* t)
{
	struct
	{
		df_av_visualizer visualizer;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const int32_t level_30hz = animate_visualizer_level(&storage->visualizer, 1.0 / 30.0);
	const int32_t level_120hz = animate_visualizer_level(&storage->visualizer, 1.0 / 120.0);
	const int32_t diff = level_30hz >= level_120hz ? level_30hz - level_120hz : level_120hz - level_30hz;
	df_expect_bool_eq(t, true, diff < 30, "visualizer attack is independent of display refresh rate", __FILE__,
	                  __LINE__);

	df_av_visualizer_init(&storage->visualizer);
	df_av_visualizer_frame loud;
	memset(&loud, 0, sizeof loud);
	loud.time = 0.010;
	loud.data[0][8] = 1000;
	df_av_visualizer_frame quiet;
	memset(&quiet, 0, sizeof quiet);
	quiet.time = 0.020;
	df_av_visualizer_test_push_frame(&storage->visualizer, &loud);
	df_av_visualizer_test_push_frame(&storage->visualizer, &quiet);
	// A second screen must not spend the next beat or advance the smoothing twice.
	DD_EXPECT(t, !df_av_visualizer_step(&storage->visualizer, 0.0));
	DD_EXPECT(t, !df_av_visualizer_step(&storage->visualizer, 0.005));
	(void)df_av_visualizer_step(&storage->visualizer, 0.025);
	const df_av_visualizer_frame current = df_av_visualizer_test_current_frame(&storage->visualizer);
	df_expect_bool_eq(t, true, current.data[0][8] > 0,
	                  "visualizer preserves a transient between presentation frames", __FILE__, __LINE__);
	(void)df_av_visualizer_step(&storage->visualizer, 0.025);
	DD_EXPECT(t, storage->visualizer.current.data[0][8] == current.data[0][8]);
	for (int32_t i = 1; i <= 180; ++i)
	{
		(void)df_av_visualizer_step(&storage->visualizer, 0.025 + (double)i / 120.0);
	}
	DD_EXPECT(t, storage->visualizer.current.data[0][8] == 0);

	// The cached window and bit permutation must preserve each channel's pitch and Hann gain.
	int16_t samples[2 * DF_AV_FFT_BUFFER_SIZE];
	for (size_t i = 0; i < DF_AV_FFT_BUFFER_SIZE; ++i)
	{
		const double phase = 2.0 * TEST_PI * (double)i / (double)DF_AV_FFT_BUFFER_SIZE;
		samples[2 * i] = (int16_t)(16384.0 * sin(5.0 * phase));
		samples[2 * i + 1] = (int16_t)(8192.0 * sin(480.0 * phase));
	}
	df_av_visualizer_clear(&storage->visualizer);
	const dd_view_i16 stereo = {samples, 2 * DF_AV_FFT_BUFFER_SIZE};
	DD_EXPECT(t, df_av_visualizer_update(&storage->visualizer, stereo, 48000, 0.0) == DF_AV_FFT_BUFFER_SIZE);
	(void)df_av_visualizer_step(&storage->visualizer, 0.02);
	const df_av_visualizer_frame* target = &storage->visualizer.target;
	DD_EXPECT(t, target->data[0][4] == 250 && target->data[1][4] == 0);
	DD_EXPECT(t, target->data[1][31] == 125 && target->data[0][31] == 0);
	dd_free(t->alloc, storage, sizeof *storage);
}

// MP3 decoding fills a second ahead. At 120 Hz a paint must not spend one FFT window per refresh.
static void should_time_visualizer_to_mp3_playback(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("Colorblind.mp3"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	if (DD_EXPECT(t, df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false,
	                                   false, false, false, NULL, NULL, NULL)))
	{
		df_audio_info fmt;
		df_audio_info_init(&fmt);
		fmt.channel_layout = df_av_get_def_channel_layout(2);
		fmt.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT;
		fmt.sample_rate = 48000;
		df_audio_buffer playback;
		df_audio_buffer vis;
		df_audio_buffer_init_empty(&playback);
		df_audio_buffer_init_empty(&vis);
		df_audio_buffer_init(&playback, &fmt);
		df_audio_buffer_init(&vis, &fmt);
		for (int32_t i = 0; i < 200 && df_audio_buffer_seconds(&playback) < 0.9; ++i)
		{
			df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
			df_av_session_process_audio(ses, &playback, &vis, no_wake, NULL);
		}
		const dd_view_u8 pcm = df_audio_buffer_cdata(&vis);
		const dd_view_i16 stereo = {(const int16_t*)pcm.p, pcm.len / sizeof(int16_t)};
		df_av_visualizer* bars = dd_alloc(t->alloc, sizeof *bars);
		if (DD_EXPECT(t, bars != NULL))
		{
			df_av_visualizer_init(bars);
			const size_t used = df_av_visualizer_update(bars, stereo, 48000, df_audio_buffer_start_time(&vis));
			DD_EXPECT(t, used >= 40000u);
			const double base = df_audio_buffer_start_time(&playback);
			bool aligned = true;
			for (size_t played = 0; played < used; played += 400u)
			{
				(void)df_av_visualizer_step(bars, base + (double)played / 48000.0);
				const size_t due = (played + DF_AV_FFT_BUFFER_SIZE / 2u) / DF_AV_FFT_BUFFER_SIZE;
				aligned = aligned && bars->count == used / DF_AV_FFT_BUFFER_SIZE - due;
			}
			DD_EXPECT(t, aligned);
			dd_free(t->alloc, bars, sizeof *bars);
		}
		df_audio_buffer_free(&playback);
		df_audio_buffer_free(&vis);
		df_audio_info_free(&fmt);
		df_av_session_close(ses, false);
	}
	df_av_session_release(ses);
}

// A large preview used to stretch the spectrum edge to edge and tiny peaks filled half its height.
static void should_fit_visualizer_and_keep_quiet_sounds_low(dd_test* t)
{
	const ld_rect large = df_music_visualizer_band((ld_rect){10, 20, 1930, 1100});
	const ld_rect wide = df_music_visualizer_band((ld_rect){0, 0, 3840, 2160});
	const ld_rect small = df_music_visualizer_band((ld_rect){0, 0, 500, 300});
	DD_EXPECT(t, large.left + large.right == 1940 && large.top + large.bottom == 1120);
	DD_EXPECT(t, large.right - large.left == wide.right - wide.left && large.right - large.left < 960);
	DD_EXPECT(t, small.left > 0 && small.top > 0 && small.right < 500 && small.bottom < 300);
	DD_EXPECT(t, (large.right - large.left) == 2 * (small.right - small.left));
	DD_EXPECT(t, (large.bottom - large.top) == 2 * (small.bottom - small.top));
	DD_EXPECT(t, df_music_visualizer_level(0, 0) == 0.0f && df_music_visualizer_level(5, 31) < 0.1f);
	DD_EXPECT(t, df_music_visualizer_level(5, 0) > 0.0f && df_music_visualizer_level(250, 0) > 0.7f);

	// Fullscreen used to fill the entire canvas behind the centred spectrum.
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	draw_list list;
	draw_recorder rec = draw_list_begin(&list, &arena);
	const ui_paint_event paint = {.pixels = {10, 20, 1930, 1100}, .scale = 1.5f, .rec = &rec, .scratch = &arena};
	df_music_visualizer_state audio;
	df_music_visualizer_init(&audio, NULL, true, false);
	df_music_visualizer_paint(&audio, &paint);
	DD_EXPECT(t, draw_list_end(&rec) == DD_OK);
	const draw_cmd_view cmds = draw_list_commands(&list);
	if (DD_EXPECT(t, cmds.len > 0 && cmds.p[0].op == DRAW_OP_FILL_ROUNDED_RECT))
	{
		const ld_rect panel = cmds.p[0].p.rect.rect;
		DD_EXPECT(t, panel.left == large.left - 12 && panel.top == large.top - 12 &&
		                 panel.right == large.right + 12 && panel.bottom == large.bottom + 12);
	}
	dd_arena_free(&arena);

	// A beat seen on one monitor must still repaint the other, but a clock tick alone changes no pixels.
	df_display_state* display = dd_alloc(t->alloc, sizeof *display);
	if (DD_EXPECT(t, display != NULL))
	{
		memset(display, 0, sizeof *display);
		df_music_visualizer_state first;
		df_music_visualizer_state second;
		df_music_visualizer_init(&first, display, false, false);
		df_music_visualizer_init(&second, display, true, true);
		display->audio_vis_frame.data[0][4] = 250;
		display->other_audio_vis_frame = display->audio_vis_frame;
		DD_EXPECT(t, df_music_visualizer_step(&first, 1.0));
		DD_EXPECT(t, df_music_visualizer_step(&second, 1.0));
		display->audio_vis_frame.time = 1.1;
		DD_EXPECT(t, !df_music_visualizer_step(&first, 1.1));
		display->audio_vis_frame.data[0][4] = 0;
		DD_EXPECT(t, df_music_visualizer_step(&first, 1.2));
		DD_EXPECT(t, !df_music_visualizer_step(&first, 1.3));
		dd_free(t->alloc, display, sizeof *display);
	}
}

// MEDIA-007 - the frequency table is one immutable object. The old constructor rewrote the shared
// bins for every visualizer instance; this catches that deterministically without a race detector.
static void should_share_one_immutable_visualizer_frequency_table(dd_test* t)
{
	struct
	{
		df_av_visualizer visualizer;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const int32_t* first = df_av_visualizer_frequency_scale();
	int32_t first_contents[DF_AV_VISUALIZER_BAR_COUNT + 1];
	memcpy(first_contents, first, sizeof first_contents);
	const uint32_t init_count = df_av_visualizer_frequency_scale_init_count();

	for (int32_t i = 0; i < 64; ++i)
	{
		df_av_visualizer_init(&storage->visualizer);
	}

	const int32_t* second = df_av_visualizer_frequency_scale();
	df_expect_bool_eq(t, true, first == second, "visualizer instances share one frequency table object", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, memcmp(first_contents, second, sizeof first_contents) == 0,
	                  "constructing visualizers does not rewrite bins", __FILE__, __LINE__);
	df_expect_u32_eq(t, init_count, df_av_visualizer_frequency_scale_init_count(),
	                 "constructing visualizers does not reinitialize bins", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void fill_visualizer_sine_buffer(df_audio_buffer* buffer, double frequency)
{
	df_audio_buffer_clear(buffer);

	int16_t samples[DF_AV_FFT_BUFFER_SIZE * 2];
	for (size_t frame = 0; frame < DF_AV_FFT_BUFFER_SIZE; ++frame)
	{
		const int16_t sample =
			(int16_t)(14000.0 * sin(2.0 * TEST_PI * frequency * (double)frame / (double)DF_AV_FFT_BUFFER_SIZE));
		samples[frame * 2] = sample;
		samples[frame * 2 + 1] = sample;
	}

	df_audio_buffer_append(buffer, dd_view_u8_make((const uint8_t*)samples, sizeof samples), 0.0, 1);
}

typedef struct visualizer_worker_ctx
{
	df_audio_info format;
	df_av_visualizer* first;
	sys_mutex mutex;
	sys_event req_event;
	sys_event done_event;
	bool stop;
	int32_t updates_requested;
	int32_t updates_completed;
} visualizer_worker_ctx;

static void visualizer_worker_fn(void* raw)
{
	visualizer_worker_ctx* ctx = (visualizer_worker_ctx*)raw;
	df_audio_buffer buffer;
	df_audio_buffer_init_empty(&buffer);
	df_audio_buffer_init(&buffer, &ctx->format);

	for (;;)
	{
		bool should_stop = false;
		bool has_work = false;
		sys_mutex_lock_exclusive(&ctx->mutex);
		should_stop = ctx->stop;
		has_work = ctx->updates_completed < ctx->updates_requested;
		sys_mutex_unlock_exclusive(&ctx->mutex);

		if (should_stop)
		{
			break;
		}
		if (!has_work)
		{
			(void)sys_event_wait(&ctx->req_event, 5000);
			continue;
		}

		fill_visualizer_sine_buffer(&buffer, 12.0);
		const dd_view_u8 raw_bytes = df_audio_buffer_cdata(&buffer);
		const dd_view_i16 stereo = {(const int16_t*)raw_bytes.p, raw_bytes.len / sizeof(int16_t)};
		df_av_visualizer_update(ctx->first, stereo, (int32_t)buffer.format.sample_rate,
		                        df_audio_buffer_start_time(&buffer));

		sys_mutex_lock_exclusive(&ctx->mutex);
		ctx->updates_completed += 1;
		sys_mutex_unlock_exclusive(&ctx->mutex);
		sys_event_set(&ctx->done_event);
	}

	df_audio_buffer_free(&buffer);
}

// MEDIA-007 - constructing one visualizer must not rewrite the frequency bins another session's
// audio path is reading. This exercises the session-switch interleaving with independent inputs.
static void should_keep_visualizer_frequency_bins_stable_across_sessions(dd_test* t)
{
	struct
	{
		df_av_visualizer first;
		df_av_visualizer second;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	sys_mutex tally_mutex;
	memset(&tally_mutex, 0, sizeof tally_mutex);
	t->tally.lock = tally_lock_cb;
	t->tally.unlock = tally_unlock_cb;
	t->tally.lock_ctx = &tally_mutex;

	df_audio_info format;
	df_audio_info_init(&format);
	format.channel_layout = df_av_get_def_channel_layout(2);
	format.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT;
	format.sample_rate = 48000;

	df_av_visualizer_init(&storage->first);

	visualizer_worker_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.format = df_audio_info_copy(&format);
	ctx.first = &storage->first;
	(void)sys_event_init(&ctx.req_event, false, false, NULL);
	(void)sys_event_init(&ctx.done_event, false, false, NULL);

	sys_thread worker;
	memset(&worker, 0, sizeof worker);
	if (!DD_EXPECT_OK(t, sys_thread_start(&worker, visualizer_worker_fn, &ctx, NULL)))
	{
		sys_event_destroy(&ctx.req_event);
		sys_event_destroy(&ctx.done_event);
		df_audio_info_free(&ctx.format);
		df_audio_info_free(&format);
		t->tally.lock = NULL;
		t->tally.unlock = NULL;
		t->tally.lock_ctx = NULL;
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	(void)df_av_visualizer_frequency_scale();
	const uint32_t init_count = df_av_visualizer_frequency_scale_init_count();

	for (int32_t i = 0; i < 64; ++i)
	{
		df_audio_buffer buffer;
		df_audio_buffer_init_empty(&buffer);
		df_audio_buffer_init(&buffer, &format);
		fill_visualizer_sine_buffer(&buffer, 48.0);

		df_av_visualizer_init(&storage->second);
		const dd_view_u8 raw_bytes = df_audio_buffer_cdata(&buffer);
		const dd_view_i16 stereo = {(const int16_t*)raw_bytes.p, raw_bytes.len / sizeof(int16_t)};
		df_av_visualizer_update(&storage->second, stereo, (int32_t)buffer.format.sample_rate,
		                        df_audio_buffer_start_time(&buffer));
		df_expect_bool_eq(t, true, df_av_visualizer_step(&storage->second, 1.0), "new session visualizer has bins",
		                  __FILE__, __LINE__);
		df_audio_buffer_free(&buffer);

		sys_mutex_lock_exclusive(&ctx.mutex);
		ctx.updates_requested += 1;
		const int32_t target = ctx.updates_requested;
		sys_mutex_unlock_exclusive(&ctx.mutex);
		sys_event_set(&ctx.req_event);

		bool completed = false;
		for (int32_t wait_try = 0; wait_try < 50; ++wait_try)
		{
			sys_mutex_lock_exclusive(&ctx.mutex);
			completed = ctx.updates_completed >= target;
			sys_mutex_unlock_exclusive(&ctx.mutex);
			if (completed)
			{
				break;
			}
			(void)sys_event_wait(&ctx.done_event, 100);
		}
		df_expect_bool_eq(t, true, completed, "old session updated while new visualizers were constructed", __FILE__,
		                  __LINE__);
	}

	sys_mutex_lock_exclusive(&ctx.mutex);
	ctx.stop = true;
	sys_mutex_unlock_exclusive(&ctx.mutex);
	sys_event_set(&ctx.req_event);
	sys_thread_join(&worker);

	t->tally.lock = NULL;
	t->tally.unlock = NULL;
	t->tally.lock_ctx = NULL;

	df_audio_buffer first_buffer;
	df_audio_buffer_init_empty(&first_buffer);
	df_audio_buffer_init(&first_buffer, &format);
	fill_visualizer_sine_buffer(&first_buffer, 12.0);
	{
		const dd_view_u8 raw_bytes = df_audio_buffer_cdata(&first_buffer);
		const dd_view_i16 stereo = {(const int16_t*)raw_bytes.p, raw_bytes.len / sizeof(int16_t)};
		df_av_visualizer_update(&storage->first, stereo, (int32_t)first_buffer.format.sample_rate,
		                        df_audio_buffer_start_time(&first_buffer));
	}

	df_audio_buffer second_buffer;
	df_audio_buffer_init_empty(&second_buffer);
	df_audio_buffer_init(&second_buffer, &format);
	fill_visualizer_sine_buffer(&second_buffer, 48.0);
	df_av_visualizer_init(&storage->second);
	{
		const dd_view_u8 raw_bytes = df_audio_buffer_cdata(&second_buffer);
		const dd_view_i16 stereo = {(const int16_t*)raw_bytes.p, raw_bytes.len / sizeof(int16_t)};
		df_av_visualizer_update(&storage->second, stereo, (int32_t)second_buffer.format.sample_rate,
		                        df_audio_buffer_start_time(&second_buffer));
	}

	df_expect_i32_eq(t, 64, ctx.updates_completed, "old session updated once for each constructed visualizer", __FILE__,
	                 __LINE__);
	df_expect_u32_eq(t, init_count, df_av_visualizer_frequency_scale_init_count(),
	                 "constructing visualizers while another updates does not reinitialize bins", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_visualizer_step(&storage->first, 1.0), "old session visualizer still has bins",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_visualizer_step(&storage->second, 1.0), "new session visualizer still has bins",
	                  __FILE__, __LINE__);

	df_audio_buffer_free(&first_buffer);
	df_audio_buffer_free(&second_buffer);
	sys_event_destroy(&ctx.req_event);
	sys_event_destroy(&ctx.done_event);
	df_audio_info_free(&ctx.format);
	df_audio_info_free(&format);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* ---- Probe tests --------------------------------------------------------------------------------------------- */

static void should_extract_dv_datetime(dd_test* t)
{
	// Build a minimal raw DV frame (one DIF sequence) carrying the VAUX
	// recording-date (0x62) and recording-time (0x63) packs at the offsets the
	// DV format places them (VAUX DIF block 3 of the sequence).
	uint8_t frame[12000];
	memset(frame, 0, sizeof frame);

	uint8_t* date_pack = &frame[80 * 3 + 13];
	date_pack[0] = 0x62;                // VAUX recording date pack id
	date_pack[1] = 0xff;                // timezone unknown
	date_pack[2] = 0xc0 | (1 << 4) | 5; // day 15 (reserved bits set)
	date_pack[3] = (0 << 4) | 7;        // month 07
	date_pack[4] = (0 << 4) | 3;        // year 03 -> 2003

	uint8_t* time_pack = &frame[80 * 3 + 18];
	time_pack[0] = 0x63;         // VAUX recording time pack id
	time_pack[1] = 0xff;         // frames unknown
	time_pack[2] = (4 << 4) | 5; // 45 seconds
	time_pack[3] = (3 << 4) | 0; // 30 minutes
	time_pack[4] = (1 << 4) | 4; // 14 hours

	const txt_date actual = df_dv_extract_rec_datetime(dd_view_u8_make(frame, sizeof frame));
	const txt_date expected = txt_date_from_day((txt_day){2003, 7, 15, 14, 30, 45});
	df_expect_date_eq(t, (int64_t)expected.intervals, (int64_t)actual.intervals, "dv rec datetime", __FILE__, __LINE__);

	// A frame without recording packs must yield an invalid (absent) date.
	memset(frame, 0, sizeof frame);
	const txt_date empty_actual = df_dv_extract_rec_datetime(dd_view_u8_make(frame, sizeof frame));
	df_expect_bool_eq(t, false, empty_actual.intervals != 0, "dv no packs", __FILE__, __LINE__);
}

static void should_correct_pts(dd_test* t)
{
	// df_av_pts_correction takes FFmpeg's AVFrame::best_effort_timestamp (falling back to pts
	// then pkt_dts) and guarantees a strictly increasing result so the presenter can always
	// order frames. AV_NOPTS_VALUE is INT64_MIN.
	const int64_t nopts = INT64_MIN;

	// Clean, monotonic timestamps pass straight through.
	{
		df_av_pts_correction pc;
		df_av_pts_correction_init(&pc);
		df_expect_i32_eq(t, 0, (int32_t)df_av_pts_correction_guess(&pc, 0, 0, 0, 100), "monotonic 0", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, 100, (int32_t)df_av_pts_correction_guess(&pc, 100, 100, 100, 100), "monotonic 100",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 200, (int32_t)df_av_pts_correction_guess(&pc, 200, 200, 200, 100), "monotonic 200",
		                 __FILE__, __LINE__);
	}

	// best_effort_timestamp wins over pts and pkt_dts; those are only consulted when the
	// decoder had nothing to publish.
	{
		df_av_pts_correction pc;
		df_av_pts_correction_init(&pc);
		df_expect_i32_eq(t, 500, (int32_t)df_av_pts_correction_guess(&pc, 500, 700, 900, 100), "best effort preferred",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 700, (int32_t)df_av_pts_correction_guess(&pc, nopts, 700, 900, 100), "falls back to pts",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 900, (int32_t)df_av_pts_correction_guess(&pc, nopts, nopts, 900, 100), "falls back to dts",
		                 __FILE__, __LINE__);
	}

	// A duplicated timestamp must not be returned verbatim - that would make the
	// presenter treat the frame as "not newer" and stall - so it is advanced by
	// one frame duration instead.
	{
		df_av_pts_correction pc;
		df_av_pts_correction_init(&pc);
		df_expect_i32_eq(t, 0, (int32_t)df_av_pts_correction_guess(&pc, 0, nopts, nopts, 100), "dup first", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, 100, (int32_t)df_av_pts_correction_guess(&pc, 100, nopts, nopts, 100), "dup second",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 200, (int32_t)df_av_pts_correction_guess(&pc, 100, nopts, nopts, 100),
		                 "dup advanced by duration", __FILE__, __LINE__);
	}

	// With no timestamps at all (raw / MJPEG streams) and no reported duration,
	// the timeline still advances using the cadence learned from earlier frames.
	{
		df_av_pts_correction pc;
		df_av_pts_correction_init(&pc);
		df_expect_i32_eq(t, 0, (int32_t)df_av_pts_correction_guess(&pc, 0, nopts, nopts, 0), "nopts first", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, 40, (int32_t)df_av_pts_correction_guess(&pc, 40, nopts, nopts, 0), "nopts learn cadence",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 80, (int32_t)df_av_pts_correction_guess(&pc, nopts, nopts, nopts, 0), "nopts synth 1",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 120, (int32_t)df_av_pts_correction_guess(&pc, nopts, nopts, nopts, 0), "nopts synth 2",
		                 __FILE__, __LINE__);
	}

	// The learned cadence is the smallest step seen, not the most recent one: a gap in a
	// damaged stream must not become the synthetic step and run the timeline away.
	{
		df_av_pts_correction pc;
		df_av_pts_correction_init(&pc);
		df_expect_i32_eq(t, 0, (int32_t)df_av_pts_correction_guess(&pc, 0, nopts, nopts, 0), "gap first", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, 40, (int32_t)df_av_pts_correction_guess(&pc, 40, nopts, nopts, 0), "gap learn cadence",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 9000, (int32_t)df_av_pts_correction_guess(&pc, 9000, nopts, nopts, 0), "gap jump",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 9040, (int32_t)df_av_pts_correction_guess(&pc, nopts, nopts, nopts, 0),
		                 "synth uses smallest step", __FILE__, __LINE__);
	}

	// Invariant: however messy the timestamps (duplicates, backward jumps), the output is
	// always strictly increasing.
	{
		df_av_pts_correction pc;
		df_av_pts_correction_init(&pc);
		const int64_t messy[] = {0, 200, 100, 100, 400, 300, 500};
		int64_t prev = nopts;
		for (size_t i = 0; i < sizeof messy / sizeof messy[0]; ++i)
		{
			const int64_t val = df_av_pts_correction_guess(&pc, messy[i], nopts, nopts, 50);
			if (prev != nopts)
			{
				df_expect_bool_eq(t, true, val > prev, "strictly increasing", __FILE__, __LINE__);
			}
			prev = val;
		}
	}
}

// MEDIA-006 - EOF is not the end of frame output for codecs with delayed/reordered pictures. The
// delayed frames must pass through the same nearest-choice logic before extraction concludes.
static void should_drain_delayed_video_frames_for_nearest_eof_choice(dd_test* t)
{
	const double wanted = 1.19;
	df_av_nearest_frame_choice choice = df_av_nearest_frame_choice_make();

	df_expect_bool_eq(t, true, df_av_nearest_frame_choice_consider(&choice, 1.0, wanted, 0.0),
	                  "pre-EOF frame is the initial candidate", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_drain_delayed_video_frames_at_eof(&choice),
	                  "EOF drains delayed decoder output", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_av_nearest_frame_choice_consider(&choice, 1.16, wanted, 0.0),
	                  "first delayed frame improves the choice", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_nearest_frame_choice_consider(&choice, 1.20, wanted, 0.0),
	                  "final delayed frame is nearest", __FILE__, __LINE__);

	char msg[128];
	(void)snprintf(msg, sizeof msg, "delayed final frame wins nearest choice (got %.2f)", choice.best_time);
	df_expect_bool_eq(t, true, df_av_equiv(1.20, choice.best_time), msg, __FILE__, __LINE__);
}

// The index scan bounds FFmpeg's stream probe; the inspect scan does not. Every property the index
// records has to survive that bound, so the two intents are compared across the AV containers.
static void should_scan_av_metadata_with_a_bounded_probe(dd_test* t)
{
	int32_t fixtures_carrying_xmp = 0;
	static const char* const names[] = {"gizmo.mp4", "indy.mp4",    "anamorphic.mp4", "ipod.mov",
	                                    "StPauls.MOV", "tagged.mkv", "Byzantium.avi",  "Colorblind.mp3"};

	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		const char* name = names[i];
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = test_file_path(df_cs(name), dd_slice_of(path_buf, sizeof path_buf));
		const df_file_type_ref ft = df_files_file_type_from_name(path);

		df_files ff;
		(void)df_files_init(&ff);
		df_file_scan_result inspected = df_files_scan_file(&ff, path, false, ft, df_string_empty(), (ld_size){0, 0},
		                                                   LF_SCAN_INTENT_INSPECT, false);
		df_file_scan_result indexed = df_files_scan_file(&ff, path, false, ft, df_string_empty(), (ld_size){0, 0},
		                                                 LF_SCAN_INTENT_INDEX, false);

		// The player's summary comes from a playback open, which lays libfiles' reading of the container
		// over FFmpeg's streams.
		df_av_format_decoder* decoder = df_av_format_decoder_create();
		df_expect_bool_eq(t, true,
		                  decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
		                  name, __FILE__, __LINE__);
		if (decoder != NULL)
		{
			df_av_media_info displayed;
			df_av_media_info_init(&displayed);
			df_av_format_decoder_info(decoder, &displayed);
			df_expect_text_ieq(t, inspected.video_codec, displayed.video_codec, name, __FILE__, __LINE__);
			df_expect_text_ieq(t, inspected.pixel_format, displayed.pixel_format, name, __FILE__, __LINE__);
			df_av_media_info_free(&displayed);
			df_av_format_decoder_destroy(decoder);
		}

		df_expect_bool_eq(t, true, indexed.success, name, __FILE__, __LINE__);
		df_expect_u32_eq(t, inspected.width, indexed.width, name, __FILE__, __LINE__);
		df_expect_u32_eq(t, inspected.height, indexed.height, name, __FILE__, __LINE__);
		df_expect_f64_eq(t, inspected.duration, indexed.duration, name, __FILE__, __LINE__);
		df_expect_text_ieq(t, inspected.video_codec, indexed.video_codec, name, __FILE__, __LINE__);
		df_expect_text_ieq(t, inspected.pixel_format, indexed.pixel_format, name, __FILE__, __LINE__);
		df_expect_text_ieq(t, inspected.audio_codec, indexed.audio_codec, name, __FILE__, __LINE__);
		df_expect_i32_eq(t, inspected.audio_sample_rate, indexed.audio_sample_rate, name, __FILE__, __LINE__);
		df_expect_i32_eq(t, inspected.audio_channels, indexed.audio_channels, name, __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)inspected.audio_sample_type, (int32_t)indexed.audio_sample_type, name, __FILE__,
		                 __LINE__);
		df_expect_text_ieq(t, inspected.bitrate, indexed.bitrate, name, __FILE__, __LINE__);
		df_expect_orientation_eq(t, inspected.orientation, indexed.orientation, name, __FILE__, __LINE__);
		df_expect_date_eq(t, inspected.created_utc, indexed.created_utc, name, __FILE__, __LINE__);

		// gizmo.mp4, ipod.mov and Byzantium.avi carry their XMP packet in the last 1% of the file,
		// megabytes past the probe budget. It survives because container metadata is read by the
		// demuxer's read_header, inside avformat_open_input, which the bound is applied after.
		const dd_view_u8 ins_xmp = df_file_scan_result_xmp_bytes(&inspected);
		const dd_view_u8 idx_xmp = df_file_scan_result_xmp_bytes(&indexed);
		df_expect_size_eq(t, ins_xmp.len, idx_xmp.len, name, __FILE__, __LINE__);
		df_expect_bool_eq(
			t, true,
			ins_xmp.len == idx_xmp.len && (ins_xmp.len == 0 || memcmp(ins_xmp.p, idx_xmp.p, ins_xmp.len) == 0), name,
			__FILE__, __LINE__);

		if (ins_xmp.len > 0)
		{
			fixtures_carrying_xmp += 1;
		}

		df_file_scan_result_free(&inspected);
		df_file_scan_result_free(&indexed);
		df_files_free(&ff);
	}

	// Without this the XMP assertions above would pass on an empty packet and prove nothing.
	df_expect_i32_eq(t, 3, fixtures_carrying_xmp, "fixtures carrying a trailing xmp packet", __FILE__, __LINE__);
}

static dd_status make_tga(uint16_t width, uint16_t height, uint8_t bits_per_pixel, dd_view_u8 pixels,
                          uint8_t alpha_bits, df_array* out)
{
	df_array_clear(out);
	const dd_status s = df_array_reserve(out, 18 + pixels.len);
	if (s != DD_OK)
	{
		return s;
	}
	memset(out->p, 0, 18);
	out->count = 18;
	out->p[2] = 2; // uncompressed true-colour image
	out->p[12] = (uint8_t)(width & 0xff);
	out->p[13] = (uint8_t)(width >> 8);
	out->p[14] = (uint8_t)(height & 0xff);
	out->p[15] = (uint8_t)(height >> 8);
	out->p[16] = bits_per_pixel;
	out->p[17] = (uint8_t)(0x20 | (bits_per_pixel == 32 ? alpha_bits : 0)); // top-left origin
	return df_array_append(out, pixels);
}

static dd_status make_gif(bool transparent, df_array* out)
{
	// clang-format off
	static const uint8_t header[19] = {
		'G', 'I', 'F', '8', '9', 'a',
		1, 0, 1, 0,
		0x80, 0x00, 0x00,
		0xff, 0x00, 0x00,
		0x00, 0x00, 0xff
	};
	static const uint8_t transparency[8] = {0x21, 0xf9, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00};
	static const uint8_t image[16] = {
		0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0,
		0x02, 0x02, 0x44, 0x01, 0x00,
		0x3b
	};
	// clang-format on

	df_array_clear(out);
	dd_status s = df_array_append(out, dd_view_u8_make(header, sizeof header));
	if (s == DD_OK && transparent)
	{
		s = df_array_append(out, dd_view_u8_make(transparency, sizeof transparency));
	}
	if (s == DD_OK)
	{
		s = df_array_append(out, dd_view_u8_make(image, sizeof image));
	}
	return s;
}

static dd_status make_bmp(uint32_t width, uint32_t height, df_array* out)
{
	const uint32_t stride = (width * 3u + 3u) & ~3u;
	const uint32_t pixel_bytes = stride * height;
	const uint32_t file_bytes = 14u + 40u + pixel_bytes;

	df_array_clear(out);
	const dd_status s = df_array_reserve(out, file_bytes);
	if (s != DD_OK)
	{
		return s;
	}
	memset(out->p, 0, 54);
	memset(out->p + 54, 0x80, pixel_bytes);
	out->count = file_bytes;
	out->p[0] = 'B';
	out->p[1] = 'M';
	out->p[2] = (uint8_t)(file_bytes & 0xff);
	out->p[3] = (uint8_t)((file_bytes >> 8) & 0xff);
	out->p[4] = (uint8_t)((file_bytes >> 16) & 0xff);
	out->p[5] = (uint8_t)((file_bytes >> 24) & 0xff);
	out->p[10] = 14 + 40;
	out->p[14] = 40;
	out->p[18] = (uint8_t)(width & 0xff);
	out->p[19] = (uint8_t)((width >> 8) & 0xff);
	out->p[20] = (uint8_t)((width >> 16) & 0xff);
	out->p[21] = (uint8_t)((width >> 24) & 0xff);
	out->p[22] = (uint8_t)(height & 0xff);
	out->p[23] = (uint8_t)((height >> 8) & 0xff);
	out->p[24] = (uint8_t)((height >> 16) & 0xff);
	out->p[25] = (uint8_t)((height >> 24) & 0xff);
	out->p[26] = 1;
	out->p[28] = 24;
	out->p[34] = (uint8_t)(pixel_bytes & 0xff);
	out->p[35] = (uint8_t)((pixel_bytes >> 8) & 0xff);
	out->p[36] = (uint8_t)((pixel_bytes >> 16) & 0xff);
	out->p[37] = (uint8_t)((pixel_bytes >> 24) & 0xff);
	return DD_OK;
}

static uint8_t composite_over_green(const df_image* surface, int32_t x)
{
	const uint8_t* p = surface->pixels.pixels + (size_t)x * 4;
	const float alpha = surface->pixels.format == DD_PIXEL_BGRA8 ? (float)p[3] / 255.0f : 1.0f;
	const int32_t v = (int32_t)((float)p[1] * alpha + 255.0f * (1.0f - alpha) + 0.5f);
	return (uint8_t)df_clamp_i32(v, 0, 255);
}

// MEDIA-008 - still fallback conversion must retain alpha-capable source semantics.
static void should_preserve_alpha_when_decoding_ffmpeg_stills(dd_test* t)
{
	uint8_t bgra[8] = {0, 0, 255, 255, 255, 0, 0, 0};
	AVFrame frame;
	memset(&frame, 0, sizeof frame);
	frame.format = AV_PIX_FMT_BGRA;
	frame.width = 2;
	frame.height = 1;
	frame.data[0] = bgra;
	frame.linesize[0] = 8;

	df_av_scaler* scaler = df_av_scaler_create();
	if (!DD_EXPECT(t, scaler != NULL))
	{
		return;
	}

	const df_av_rational no_sar = {0, 1};
	df_image* with_alpha = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_scaler_scale_frame(scaler, &frame, &with_alpha, (ld_size){0, 0}, 0.0,
	                                           DD_ORIENTATION_TOP_LEFT, no_sar, true, NULL, false),
	                  "alpha frame converted", __FILE__, __LINE__);
	if (with_alpha != NULL)
	{
		df_expect_i32_eq(t, (int32_t)DD_PIXEL_BGRA8, (int32_t)with_alpha->pixels.format,
		                 "alpha frame keeps alpha-capable surface format", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, (int32_t)composite_over_green(with_alpha, 0), "opaque red covers green background",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 255, (int32_t)composite_over_green(with_alpha, 1),
		                 "transparent pixel reveals green background", __FILE__, __LINE__);
		df_image_release(with_alpha);
	}

	df_image* opaque = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_scaler_scale_frame(scaler, &frame, &opaque, (ld_size){0, 0}, 0.0, DD_ORIENTATION_TOP_LEFT,
	                                           no_sar, false, NULL, false),
	                  "opaque video frame converted", __FILE__, __LINE__);
	if (opaque != NULL)
	{
		df_expect_i32_eq(t, (int32_t)DD_PIXEL_BGRX8, (int32_t)opaque->pixels.format,
		                 "opaque video frames keep the opaque fast path", __FILE__, __LINE__);
		df_image_release(opaque);
	}

	uint8_t palette_indices[2] = {0, 1};
	uint32_t palette[256];
	memset(palette, 0, sizeof palette);
	palette[0] = 0xffff0000u;
	palette[1] = 0xff0000ffu;

	AVFrame palette_frame;
	memset(&palette_frame, 0, sizeof palette_frame);
	palette_frame.format = AV_PIX_FMT_PAL8;
	palette_frame.width = 2;
	palette_frame.height = 1;
	palette_frame.data[0] = palette_indices;
	palette_frame.linesize[0] = (int)sizeof palette_indices;
	palette_frame.data[1] = (uint8_t*)palette;

	df_image* opaque_palette = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_scaler_scale_frame(scaler, &palette_frame, &opaque_palette, (ld_size){0, 0}, 0.0,
	                                           DD_ORIENTATION_TOP_LEFT, no_sar, true, NULL, false),
	                  "opaque palette frame converted", __FILE__, __LINE__);
	if (opaque_palette != NULL)
	{
		df_expect_i32_eq(t, (int32_t)DD_PIXEL_BGRX8, (int32_t)opaque_palette->pixels.format,
		                 "opaque palette frames keep the opaque fast path", __FILE__, __LINE__);
		df_image_release(opaque_palette);
	}

	palette[1] = 0x000000ffu;
	df_image* transparent_palette = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_scaler_scale_frame(scaler, &palette_frame, &transparent_palette, (ld_size){0, 0}, 0.0,
	                                           DD_ORIENTATION_TOP_LEFT, no_sar, true, NULL, false),
	                  "transparent palette frame converted", __FILE__, __LINE__);
	if (transparent_palette != NULL)
	{
		df_expect_i32_eq(t, (int32_t)DD_PIXEL_BGRA8, (int32_t)transparent_palette->pixels.format,
		                 "transparent palette frames keep alpha", __FILE__, __LINE__);
		df_image_release(transparent_palette);
	}

	df_av_scaler_destroy(scaler);
}

// MEDIA-008 - a 32-bit TGA with zero alpha-bit count stores padding, not transparency.
static void should_decode_zero_alpha_tga_as_opaque(dd_test* t)
{
	const uint8_t px[4] = {0, 0, 255, 0};
	df_array tga;
	df_array_init(&tga, 1);
	(void)make_tga(1, 1, 32, dd_view_u8_make(px, sizeof px), 0, &tga);
	df_image* decoded = df_av_decode_still(df_array_bytes(&tga), (ld_size){0, 0}, df_cs("tga"), NULL);
	df_array_free(&tga);

	df_expect_bool_eq(t, true, image_is_valid(decoded), "zero-alpha tga decoded", __FILE__, __LINE__);
	if (decoded != NULL)
	{
		df_expect_i32_eq(t, (int32_t)DD_PIXEL_BGRX8, (int32_t)decoded->pixels.format, "zero-alpha tga remains opaque",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, (int32_t)composite_over_green(decoded, 0), "opaque red covers green background",
		                 __FILE__, __LINE__);
		df_image_release(decoded);
	}
}

// MEDIA-008 - GIF frames are alpha-capable, but opaque palettes do not need bgra8.
static void should_decode_opaque_gif_palette_as_rgb(dd_test* t)
{
	df_array gif;
	df_array_init(&gif, 1);
	(void)make_gif(false, &gif);
	df_image* opaque = df_av_decode_still(df_array_bytes(&gif), (ld_size){0, 0}, df_cs(".gif"), NULL);
	df_array_free(&gif);

	df_expect_bool_eq(t, true, image_is_valid(opaque), "opaque gif decoded", __FILE__, __LINE__);
	if (opaque != NULL)
	{
		df_expect_i32_eq(t, (int32_t)DD_PIXEL_BGRX8, (int32_t)opaque->pixels.format,
		                 "opaque palette gif remains bgrx8", __FILE__, __LINE__);
		df_image_release(opaque);
	}
}

// MEDIA-009 - the application pixel ceiling is supplied before FFmpeg's still-image probe decoder.
static void should_refuse_over_budget_stills_during_probe(dd_test* t)
{
	const uint16_t width = 16;
	const uint16_t height = 16;
	df_array bmp;
	df_array_init(&bmp, 1);
	(void)make_bmp(width, height, &bmp);

	const int64_t restore_budget = df_render_max_decode_bytes();
	df_render_set_max_decode_bytes((int64_t)width * height * 4 - 1);

	df_load_diagnostic diagnostic;
	memset(&diagnostic, 0, sizeof diagnostic);
	df_image* refused = df_av_decode_still(df_array_bytes(&bmp), (ld_size){0, 0}, df_cs(".bmp"), &diagnostic);
	df_render_set_max_decode_bytes(restore_budget);
	df_array_free(&bmp);

	df_expect_bool_eq(t, false, image_is_valid(refused), "over-budget still is refused", __FILE__, __LINE__);
	if (refused != NULL)
	{
		df_image_release(refused);
	}
	df_expect_bool_eq(t, true, diagnostic.over_budget, "probe refusal reports the budget reason", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)width, diagnostic.source_dimensions.width, "budget report width", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)height, diagnostic.source_dimensions.height, "budget report height", __FILE__,
	                 __LINE__);
}

// MEDIA-012 - MJPEG admission accounts for codec working storage, not only BGRA source pixels.
static void should_refuse_mjpeg_when_codec_working_storage_exceeds_budget(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("Test.jpg"), dd_slice_of(path_buf, sizeof path_buf));
	df_array data;
	df_array_init(&data, 1);
	if (!DD_EXPECT_OK(t, df_test_read_file(path, &data)))
	{
		df_array_free(&data);
		return;
	}

	df_image* control = df_av_decode_still(df_array_bytes(&data), (ld_size){0, 0}, df_cs(".jpg"), NULL);
	if (!df_expect_bool_eq(t, true, image_is_valid(control), "jpeg decodes through ffmpeg control path", __FILE__,
	                       __LINE__))
	{
		df_array_free(&data);
		return;
	}

	const int64_t source_bytes = (int64_t)control->pixels.width * control->pixels.height * 4;
	df_image_release(control);

	const int64_t restore_budget = df_render_max_decode_bytes();
	df_render_set_max_decode_bytes(source_bytes * 2);

	df_image* refused = df_av_decode_still(df_array_bytes(&data), (ld_size){0, 0}, df_cs(".jpg"), NULL);
	df_render_set_max_decode_bytes(restore_budget);
	df_array_free(&data);

	df_expect_bool_eq(t, false, image_is_valid(refused),
	                  "codec working storage is budgeted separately from source pixels", __FILE__, __LINE__);
	if (refused != NULL)
	{
		df_image_release(refused);
	}
}

// FFmpeg falls back to matching a demuxer on the file extension alone, so a TypeScript source file
// named index.ts is handed to the MPEG-TS demuxer, opens without any error and then describes no
// stream whatsoever. The scan must report that as a failure rather than publish an empty video.
static void should_reject_a_non_media_file(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_excluded1_path(df_cs("not-media.ts"), dd_slice_of(path_buf, sizeof path_buf));
	const df_file_type_ref ft = df_files_file_type_from_name(path);

	// The extension alone still says video; only the header settles it.
	df_expect_bool_eq(t, true, test_path_exists(path), "fixture is present", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_file_type_has_trait(ft, DF_FILE_TRAIT_AV), "ts is an av extension", __FILE__,
	                  __LINE__);

	uint8_t head[1024];
	size_t head_got = 0;
	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode read_mode = {.access = SYS_ACCESS_READ, .disposition = SYS_OPEN_EXISTING, .share = SYS_SHARE_ALL};
	if (sys_file_open(path, read_mode, &f, NULL) == DD_OK)
	{
		(void)sys_file_read_at(&f, 0, dd_slice_of(head, sizeof head), &head_got, NULL);
		sys_file_close(&f);
	}
	df_expect_bool_eq(t, false, df_files_media_header_matches(sys_path_extension(path), dd_view_u8_make(head, head_got)),
	                  "the header rule refuses it before the demuxer sees it", __FILE__, __LINE__);

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (decoder != NULL)
	{
		df_expect_bool_eq(t, false, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_METADATA),
		                  "decoder rejects the file", __FILE__, __LINE__);
		df_av_format_decoder_destroy(decoder);
	}

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result ins =
		df_files_scan_file(&ff, path, false, ft, df_string_empty(), (ld_size){0, 0}, LF_SCAN_INTENT_INSPECT, false);
	df_file_scan_result idx =
		df_files_scan_file(&ff, path, false, ft, df_string_empty(), (ld_size){0, 0}, LF_SCAN_INTENT_INDEX, false);
	df_expect_bool_eq(t, false, ins.success, "inspect scan fails", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, idx.success, "index scan fails", __FILE__, __LINE__);
	df_file_scan_result_free(&ins);
	df_file_scan_result_free(&idx);
	df_files_free(&ff);
}

// Issue #78 - Some videos ignore aspect ratio.
// anamorphic.mp4 is stored at 640x480 with a 4:3 pixel (sample) aspect ratio,
// i.e. a 16:9 display. The scanner must report the display dimensions (640x360)
// rather than the stored frame size (640x480).
static void should_apply_video_aspect_ratio(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("anamorphic.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result actual = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&actual, &md);

	df_expect_i32_eq(t, 640, (int32_t)md.width, "anamorphic display width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 360, (int32_t)md.height, "anamorphic display height", __FILE__, __LINE__);

	df_file_scan_result_free(&actual);
	df_files_free(&ff);
}

// Issue #78 - thumbnails and the scrubber preview ignored the aspect ratio long after playback
// respected it. An MP4 'pasp' box reaches AVStream::sample_aspect_ratio only: FFmpeg copies it
// neither onto the codec parameters nor onto a decoded AVFrame. A file whose H.264 VUI declares
// no aspect (or square pixels) therefore hands the frame scaler a 1:1 frame the container
// contradicts, and every decoded picture came out at the stored 4:3 shape instead of 16:9.
// anamorphic-pasp.mp4 is anamorphic.mp4 with its VUI aspect_ratio_idc rewritten to 1 (square),
// leaving the 4:3 pasp box as the only surviving declaration.
static void should_apply_container_aspect_ratio_to_decoded_frames(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("anamorphic-pasp.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result scanned = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&scanned, &md);
	df_expect_i32_eq(t, 640, (int32_t)md.width, "scanned display width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 360, (int32_t)md.height, "scanned display height", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned);
	df_files_free(&ff);

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true,
	                       decoder != NULL && df_av_format_decoder_open_path(decoder, load_path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "open anamorphic-pasp.mp4", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(decoder);
		return;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(decoder), "anamorphic-pasp.mp4 has video", __FILE__,
	                  __LINE__);

	const ld_size max_dim = {256, 256};

	// 640x480 stored, 16:9 displayed: bounded by 256 the thumbnail is 256x144, not 256x192.
	df_image* thumbnail = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_thumbnail(decoder, &thumbnail, max_dim, 1.0, 100.0, true, 0.0, NULL, 0),
	                  "thumbnail decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(thumbnail), "thumbnail valid", __FILE__, __LINE__);
	if (thumbnail != NULL)
	{
		df_expect_i32_eq(t, 256, thumbnail->pixels.width, "thumbnail width", __FILE__, __LINE__);
		df_expect_i32_eq(t, 144, thumbnail->pixels.height, "thumbnail height", __FILE__, __LINE__);
		df_image_release(thumbnail);
	}

	// The hover preview over the timeline decodes through a different entry point.
	df_image* preview = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_seek_frame(decoder, &preview, max_dim, 50.0, 100.0, NULL, 0),
	                  "seek frame decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(preview), "seek frame valid", __FILE__, __LINE__);
	if (preview != NULL)
	{
		df_expect_i32_eq(t, 256, preview->pixels.width, "seek frame width", __FILE__, __LINE__);
		df_expect_i32_eq(t, 144, preview->pixels.height, "seek frame height", __FILE__, __LINE__);
		df_image_release(preview);
	}

	df_av_format_decoder_destroy(decoder);
}

// Issue #78 - the file the reporter supplied after retesting 1.27.1 still showed square-pixel
// thumbnails. tvp.mp4 is broadcast-derived: 528x560 stored with a 249:176 pixel aspect, i.e. a
// 4:3 display. The scan reported 528x396 correctly from 1.27.0 onwards, which is why playback
// looked right while the thumbnail and the timeline hover preview stayed at the stored shape.
static void should_apply_aspect_ratio_to_broadcast_video_thumbnails(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("tvp.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result scanned = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&scanned, &md);
	df_expect_i32_eq(t, 528, (int32_t)md.width, "scanned display width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 396, (int32_t)md.height, "scanned display height", __FILE__, __LINE__);
	df_file_scan_result_free(&scanned);
	df_files_free(&ff);

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true,
	                       decoder != NULL && df_av_format_decoder_open_path(decoder, load_path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "open tvp.mp4", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(decoder);
		return;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(decoder), "tvp.mp4 has video", __FILE__, __LINE__);

	const ld_size max_dim = {256, 256};

	// 4:3 displayed, so bounded by 256 the thumbnail is 256x192, not the stored 241x256.
	df_image* thumbnail = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_thumbnail(decoder, &thumbnail, max_dim, 1.0, 100.0, true, 0.0, NULL, 0),
	                  "thumbnail decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(thumbnail), "thumbnail valid", __FILE__, __LINE__);
	if (thumbnail != NULL)
	{
		df_expect_i32_eq(t, 256, thumbnail->pixels.width, "thumbnail width", __FILE__, __LINE__);
		df_expect_i32_eq(t, 192, thumbnail->pixels.height, "thumbnail height", __FILE__, __LINE__);
		df_image_release(thumbnail);
	}

	df_image* preview = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_seek_frame(decoder, &preview, max_dim, 5.0, 10.0, NULL, 0),
	                  "seek frame decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(preview), "seek frame valid", __FILE__, __LINE__);
	if (preview != NULL)
	{
		df_expect_i32_eq(t, 256, preview->pixels.width, "seek frame width", __FILE__, __LINE__);
		df_expect_i32_eq(t, 192, preview->pixels.height, "seek frame height", __FILE__, __LINE__);
		df_image_release(preview);
	}

	df_av_format_decoder_destroy(decoder);
}

/* ---- Seeking tests ------------------------------------------------------------------------------------------- */

// A container-level seek does not flush the codec, so extract_thumbnail must flush
// the decoder after seeking - otherwise, when the decoder is reused across calls, a
// later-position thumbnail can be served from a frame that was buffered before the
// seek. This reuses one decoder for an early and a late thumbnail (the exact reuse
// scenario) and asserts the two frames differ.
static void should_flush_decoder_on_thumbnail_seek(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true,
	                       decoder != NULL && df_av_format_decoder_open_path(decoder, load_path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "open gizmo.mp4", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(decoder);
		return;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(decoder), "gizmo.mp4 has video", __FILE__, __LINE__);

	const ld_size max_dim = {256, 256};

	df_image* early = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_thumbnail(decoder, &early, max_dim, 1.0, 100.0, true, 0.0, NULL, 0),
	                  "early thumbnail decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(early), "early thumbnail valid", __FILE__, __LINE__);

	// Reuse the same decoder; the seek to 95% must flush the frames buffered by the
	// early extraction above rather than replaying one of them.
	df_image* late = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_thumbnail(decoder, &late, max_dim, 95.0, 100.0, true, 0.0, NULL, 0),
	                  "late thumbnail decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(late), "late thumbnail valid", __FILE__, __LINE__);

	const size_t early_bytes =
		image_is_valid(early) ? (size_t)early->pixels.stride * (size_t)early->pixels.height : 0;
	const size_t late_bytes =
		image_is_valid(late) ? (size_t)late->pixels.stride * (size_t)late->pixels.height : 0;
	const bool same_size = image_is_valid(early) && image_is_valid(late) && early_bytes == late_bytes;
	df_expect_bool_eq(t, true, same_size, "thumbnails allocated to the same size", __FILE__, __LINE__);

	const bool identical =
		same_size && memcmp(early->pixels.pixels, late->pixels.pixels, early_bytes) == 0;
	df_expect_bool_eq(t, false, identical, "late thumbnail differs from early (decoder flushed after seek)", __FILE__,
	                  __LINE__);

	if (early != NULL)
	{
		df_image_release(early);
	}
	if (late != NULL)
	{
		df_image_release(late);
	}
	df_av_format_decoder_destroy(decoder);
}

// Issue #78 - the aspect ratio a video plays at. should_apply_container_aspect_ratio_to_decoded_frames
// covers the thumbnail and scrubber-preview half of that report; this holds the player to the same
// answer, because the session's display dimensions are what the media view sizes its box from. The
// two have to agree or the same file is correct as a tile and wrong as a video.
static void should_report_container_aspect_ratio_to_the_player(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("anamorphic-pasp.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result scan = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata scanned = df_item_metadata_empty();
	df_file_scan_result_to_props(&scan, &scanned);
	df_file_scan_result_free(&scan);
	df_files_free(&ff);

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, load_path, df_files_file_type_from_name(load_path), 0.0, true, -1, -1, false, false, false,
	                       false, NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);

	// 640x480 stored, 4:3 pasp, so 16:9 displayed.
	df_expect_i32_eq(t, 640, info.display_dimensions.width, "player display width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 360, info.display_dimensions.height, "player display height", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)scanned.width, info.display_dimensions.width,
	                 "player agrees with the scan on width", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)scanned.height, info.display_dimensions.height,
	                 "player agrees with the scan on height", __FILE__, __LINE__);

	df_av_media_info_free(&info);
	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// Issue #252 - a rotated video. The scan reads the rotation from the container display matrix and
// the player reads it again once it decodes, so the two have to agree: a disagreement is what made
// a portrait video draw a portrait tile and then play back landscape, or the reverse.
static void should_report_container_rotation_to_the_player(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_excluded1_path(df_cs("rotated90.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result scan = df_ff_scan_file(&ff, load_path, df_string_empty());
	df_item_metadata scanned = df_item_metadata_empty();
	df_file_scan_result_to_props(&scan, &scanned);
	df_file_scan_result_free(&scan);
	df_files_free(&ff);
	df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, scanned.orientation, "scan reads the display matrix",
	                         __FILE__, __LINE__);

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, load_path, df_files_file_type_from_name(load_path), 0.0, true, -1, -1, false, false, false,
	                       false, NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);
	df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, info.display_orientation, "player agrees with the scan",
	                         __FILE__, __LINE__);

	df_av_media_info_free(&info);
	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

static uint32_t load_be32(const uint8_t* s, size_t at)
{
	return ((uint32_t)s[at] << 24) | ((uint32_t)s[at + 1] << 16) | ((uint32_t)s[at + 2] << 8) | (uint32_t)s[at + 3];
}

static void store_be32(uint8_t* s, size_t at, uint32_t value)
{
	for (int32_t i = 0; i < 4; ++i)
	{
		s[at + (size_t)i] = (uint8_t)((value >> (24 - 8 * i)) & 0xFF);
	}
}

// A mirrored video. A container's transform can mirror the picture as well as turn it, and the scan and
// the player both read the mirror from it, as they read the turn, so a mirrored file's tile and its
// playback agree. rotated90.mp4 is made mirrored here by its track's matrix alone. Before, the scan
// dropped the mirror and the player read a horizontal mirror as a half turn: these failed with the scan
// upright and the player turned 180 degrees, and with the scan turned a quarter (6) and the player
// three quarters (8).
static void should_report_a_mirrored_container_to_the_player(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string src_path = test_excluded1_path(df_cs("rotated90.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_array original;
	df_array_init(&original, 1);
	if (!DD_EXPECT_OK(t, df_test_read_file(src_path, &original)))
	{
		df_array_free(&original);
		return;
	}

	// The matrix's first four entries, 16.16 fixed point, of the track rotated90.mp4 turns a quarter.
	const uint32_t one = 0x00010000u;
	const uint32_t minus_one = 0xFFFF0000u;
	size_t matrix_at = 0;

	for (size_t at = 0; at + 8 <= original.count && matrix_at == 0; ++at)
	{
		if (memcmp(original.p + at, "tkhd", 4) == 0)
		{
			// After the type: version and flags, the times, track and duration - wider in version 1 - then
			// eight reserved bytes, layer, group, volume and two more reserved.
			const uint8_t version = original.p[at + 4];
			const size_t candidate = at + 4 + 4 + (version == 1 ? 32 : 20) + 8 + 8;

			if (candidate + 16 <= original.count && load_be32(original.p, candidate) == 0 &&
			    load_be32(original.p, candidate + 4) == one && load_be32(original.p, candidate + 8) == 0 &&
			    load_be32(original.p, candidate + 12) == minus_one)
			{
				matrix_at = candidate;
			}
		}
	}

	if (!df_expect_bool_eq(t, true, matrix_at != 0, "rotated90.mp4 has a track turned a quarter", __FILE__, __LINE__))
	{
		df_array_free(&original);
		return;
	}

	typedef struct matrix_variant
	{
		const char* name;
		uint32_t a;
		uint32_t b;
		uint32_t c;
		uint32_t d;
		dd_orientation expected;
	} matrix_variant;

	const matrix_variant variants[2] = {
		{"mirrored", minus_one, 0, 0, one, DD_ORIENTATION_TOP_RIGHT},
		{"mirrored, then turned a quarter", 0, minus_one, minus_one, 0, DD_ORIENTATION_RIGHT_BOTTOM},
	};

	for (size_t i = 0; i < 2; ++i)
	{
		const matrix_variant* v = &variants[i];
		df_array bytes;
		df_array_init(&bytes, 1);
		if (!DD_EXPECT_OK(t, df_array_copy(&bytes, &original)))
		{
			df_array_free(&bytes);
			continue;
		}

		store_be32(bytes.p, matrix_at, v->a);
		store_be32(bytes.p, matrix_at + 4, v->b);
		store_be32(bytes.p, matrix_at + 12, v->c);
		store_be32(bytes.p, matrix_at + 16, v->d);

		uint8_t temp_buf[DF_PATH_CAP];
		const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(temp_buf, sizeof temp_buf));
		(void)df_test_write_file(path, df_array_bytes(&bytes));
		df_array_free(&bytes);

		df_files ff;
		(void)df_files_init(&ff);
		df_file_scan_result scan = df_ff_scan_file(&ff, path, df_string_empty());
		df_item_metadata scanned = df_item_metadata_empty();
		df_file_scan_result_to_props(&scan, &scanned);
		df_file_scan_result_free(&scan);
		df_files_free(&ff);

		char msg[128];
		(void)snprintf(msg, sizeof msg, "scan reads a track %s", v->name);
		df_expect_orientation_eq(t, v->expected, scanned.orientation, msg, __FILE__, __LINE__);

		df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
		if (ses != NULL)
		{
			df_expect_bool_eq(
				t, true,
				df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, false,
			                       false, NULL, NULL, NULL),
				"session opened", __FILE__, __LINE__);
			df_av_media_info info;
			df_av_media_info_init(&info);
			df_av_session_info(ses, &info);
			(void)snprintf(msg, sizeof msg, "player agrees with the scan: %s", v->name);
			df_expect_orientation_eq(t, v->expected, info.display_orientation, msg, __FILE__, __LINE__);
			df_av_media_info_free(&info);
			df_av_session_close(ses, false);
			df_av_session_release(ses);
		}
	}

	df_array_free(&original);
}

// A media seek can only land on a key frame, so the caller has to say which side of the
// requested time it may land on. avformat_seek_file clears AVSEEK_FLAG_BACKWARD and instead
// derives the direction from the min/max window, so the window centred on the target that
// this used to pass always resolved to the key frame *after* the request. Nothing can decode
// backwards from there, so the scrubber preview - and playback resuming at a saved position -
// silently skipped up to a whole GOP of content. indy.mp4 has ~10s between key frames, which
// is far wider than the tolerance here.
static void should_seek_to_the_frame_at_the_requested_time(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true,
	                       decoder != NULL && df_av_format_decoder_open_path(decoder, load_path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "open indy.mp4", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(decoder);
		return;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(decoder), "indy.mp4 has video", __FILE__, __LINE__);

	const ld_size max_dim = {256, 256};
	const double start = df_av_format_decoder_start_time(decoder);
	const double len = df_av_format_decoder_end_time(decoder) - start;
	df_expect_bool_eq(t, true, len > 60.0, "indy.mp4 is long enough to span several key frames", __FILE__, __LINE__);

	const double numerator = 60.0;
	const double denominator = 100.0;
	const double wanted = start + floor(numerator * len / denominator);

	df_image* s = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_seek_frame(decoder, &s, max_dim, numerator, denominator, NULL, 0),
	                  "seek frame decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(s), "seek frame valid", __FILE__, __LINE__);
	if (s != NULL)
	{
		char msg[160];
		(void)snprintf(msg, sizeof msg, "decoded frame is at the requested time (wanted %.3f, got %.3f)", wanted,
		               image_time(s));
		df_expect_bool_eq(t, true, fabs(image_time(s) - wanted) < 1.0, msg, __FILE__, __LINE__);
		df_image_release(s);
	}

	df_av_format_decoder_destroy(decoder);
}

// The library thumbnail is the key frame at or before a tenth of the way in, decoded once rather
// than walked to. Skipping the seek for any position under two seconds - which is every clip
// shorter than twenty - silently thumbnailed those from frame zero instead of the tenth asked for.
static void should_seek_short_video_thumbnails(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("StPauls.MOV"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true, dec != NULL && df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "decoder opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, true, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(dec), "StPauls.MOV has video", __FILE__, __LINE__);

	const double duration = df_av_format_decoder_end_time(dec) - df_av_format_decoder_start_time(dec);
	df_expect_bool_eq(t, true, duration > 2.0 && duration < 20.0,
	                  "the clip is short enough to have skipped the seek", __FILE__, __LINE__);

	df_image* thumbnail = NULL;
	df_expect_bool_eq(
		t, true, df_av_format_decoder_extract_thumbnail(dec, &thumbnail, (ld_size){256, 256}, 10.0, 100.0, false, 0.0, NULL, 0),
		"thumbnail decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(thumbnail), "thumbnail surface", __FILE__, __LINE__);

	const double wanted = duration / 10.0;
	if (thumbnail != NULL)
	{
		const double thumb_t = image_time(thumbnail);
		char msg[160];
		(void)snprintf(msg, sizeof msg, "a short clip thumbnails from %.2fs, not frame zero", thumb_t);
		df_expect_bool_eq(t, true, thumb_t > 0.0, msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "the key frame is at or before %.2fs (got %.2fs)", wanted, thumb_t);
		df_expect_bool_eq(t, true, thumb_t <= wanted + 0.5, msg, __FILE__, __LINE__);
		df_image_release(thumbnail);
	}

	df_av_format_decoder_close(dec);
	df_av_format_decoder_destroy(dec);
}

/* ---- Playback tests ------------------------------------------------------------------------------------------ */

// A clip with no audio track has no device clock, so it is timed off the wall clock and the
// stream's own end is the only thing that separates "played out" from "decode fell behind". That
// end-of-stream marker carries no media timestamp, so leaving it at the head of the frame queue
// made front_time() report zero and every distance comparison refuse to look past it - the marker
// was never consumed and the clip could only end on the two-second hard fallback.
static void should_end_a_silent_clip_at_the_stream_end(dd_test* t)
{
	static const char* const candidates[] = {"anamorphic.mp4", "gizmo.mp4", "tagged.mkv", "tagged.webm"};
	uint8_t silent_buf[DF_PATH_CAP];
	dd_string silent_path = df_string_empty();

	for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; ++i)
	{
		uint8_t cand_buf[DF_PATH_CAP];
		const dd_string candidate = test_file_path(df_cs(candidates[i]), dd_slice_of(cand_buf, sizeof cand_buf));
		df_av_format_decoder* probe = df_av_format_decoder_create();
		if (probe == NULL)
		{
			continue;
		}
		if (!df_av_format_decoder_open_path(probe, candidate, DF_MEDIA_INTENT_PLAYBACK))
		{
			df_av_format_decoder_destroy(probe);
			continue;
		}
		df_av_format_decoder_init_streams(probe, -1, -1, false, false, false);
		const bool ok = df_av_format_decoder_has_video(probe) && !df_av_format_decoder_has_audio(probe);
		df_av_format_decoder_destroy(probe);
		if (ok)
		{
			silent_path = df_text_copy(dd_slice_of(silent_buf, sizeof silent_buf), candidate);
			break;
		}
	}

	if (!df_expect_bool_eq(t, false, silent_path.len == 0, "a video-only test file is available", __FILE__, __LINE__))
	{
		return;
	}

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, silent_path, df_files_file_type_from_name(silent_path), 0.0, true, -1, -1, false, false, false,
	                       false, NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_session_is_playing(ses), "session auto-plays", __FILE__, __LINE__);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);
	const double media_end = info.end;
	df_av_media_info_free(&info);
	df_expect_bool_eq(t, true, media_end > 0.0, "the test clip declares a duration", __FILE__, __LINE__);

	double now = df_av_now();
	df_expect_bool_eq(t, false, df_av_session_has_ended(ses, now), "a freshly opened clip has not ended", __FILE__,
	                  __LINE__);

	double ended_at = -1.0;

	// Drive the demux, decode and present work the player threads normally own.
	for (int32_t i = 0; i < 4000 && ended_at < 0.0; ++i)
	{
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
		now += 0.02;
		(void)df_av_session_update_for_present(ses, now, NULL);
		if (df_av_session_has_ended(ses, now))
		{
			ended_at = df_av_session_pos(ses, now);
		}
	}

	df_expect_bool_eq(t, true, ended_at >= 0.0, "the clip ends", __FILE__, __LINE__);
	char msg[160];
	(void)snprintf(msg, sizeof msg, "does not end before the stream end (end %.2f, ended at %.2f)", media_end, ended_at);
	df_expect_bool_eq(t, true, ended_at >= media_end - 0.25, msg, __FILE__, __LINE__);
	(void)snprintf(msg, sizeof msg, "ends on the stream end, not the 2s fallback (end %.2f, ended at %.2f)", media_end,
	               ended_at);
	df_expect_bool_eq(t, true, ended_at < media_end + 1.0, msg, __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

static void count_wake_cb(void* ctx)
{
	int32_t* wakes = (int32_t*)ctx;
	*wakes += 1;
}

// Taking a frame wakes the decode thread. Without it a silent stream waited out the decode thread's poll
// with its queue running dry: three 4K frames last 50 ms at 60 fps, as long as the poll itself.
static void should_wake_the_decoder_when_the_presenter_takes_a_frame(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	int32_t wakes = 0;
	df_av_session* ses = df_make_test_session(NULL, NULL, count_wake_cb, &wakes);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, true, true, NULL,
	                       NULL, NULL),
		"the video opens without its audio", __FILE__, __LINE__);

	prime_video_only_session(ses, 8);
	df_expect_i32_eq(t, 0, wakes, "decoding alone does not wake the decoder", __FILE__, __LINE__);

	double now = df_av_now();
	bool presented = false;

	for (int32_t i = 0; i < 50 && !presented; ++i)
	{
		now += 0.02;
		presented = df_av_session_update_for_present(ses, now, NULL);
	}

	df_expect_bool_eq(t, true, presented, "a frame is presented", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, wakes > 0, "and taking it wakes the decoder", __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// One pass decodes every packet already queued while the frame queue wants frames. Stopping after each
// packet left decoding waiting on the reader with a backlog queued, so a stalled read - a network share, a
// cloud file - throttled the picture to one packet per wake.
static void should_decode_queued_packets_without_waiting_on_the_reader(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, true, true, NULL,
	                       NULL, NULL),
		"the video opens without its audio", __FILE__, __LINE__);

	prime_video_only_session(ses, 1);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);
	const double interval = info.video_frame_rate > 0.0 ? 1.0 / info.video_frame_rate : 1.0 / 25.0;
	df_av_media_info_free(&info);

	// Nothing decodes from here: every frame presented below came from that single pass.
	double now = df_av_now();
	int32_t presented = 0;

	for (int32_t i = 0; i < 40; ++i)
	{
		now += interval;
		if (df_av_session_update_for_present(ses, now, NULL))
		{
			presented += 1;
		}
	}

	char msg[128];
	(void)snprintf(msg, sizeof msg, "one pass decodes the queued packets, not one of them (presented %d)", presented);
	df_expect_bool_eq(t, true, presented >= 3, msg, __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// The clock can pass more than one frame between presents - content faster than the tick, or a tick that
// came late - and the presenter takes every frame it has reached and shows the nearest. Taking one a tick
// left the picture behind its clock for good.
static void should_present_the_nearest_frame_when_the_clock_passes_several(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, true, true, NULL,
	                       NULL, NULL),
		"the video opens without its audio", __FILE__, __LINE__);

	prime_video_only_session(ses, 8);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);
	const double interval = info.video_frame_rate > 0.0 ? 1.0 / info.video_frame_rate : 1.0 / 25.0;
	df_av_media_info_free(&info);

	double now = df_av_now();
	bool presented = false;

	for (int32_t i = 0; i < 50 && !presented; ++i)
	{
		now += 0.001;
		presented = df_av_session_update_for_present(ses, now, NULL);
	}

	df_expect_bool_eq(t, true, presented, "the first frame is presented", __FILE__, __LINE__);

	// Step once more so the clock is anchored to a presented frame, then let it pass four frames at once.
	now += interval;
	(void)df_av_session_update_for_present(ses, now, NULL);
	const double before = df_av_session_time(ses);

	now += interval * 4.0;
	(void)df_av_session_update_for_present(ses, now, NULL);
	const double advanced = df_av_session_time(ses) - before;

	char msg[160];
	(void)snprintf(msg, sizeof msg, "the picture keeps up with its clock (advanced %.3fs for %.3fs)", advanced,
	               interval * 4.0);
	df_expect_bool_eq(t, true, advanced > interval * 3.0, msg, __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// Movie's preview wants frames from a session and supplies its own sound, so the session opens
// without its audio stream. That is not a saving: process_io stops reading when *either* packet
// queue fills, so a session whose audio nothing drains stalls its own video and delivers nothing.
static void should_open_a_session_without_its_audio(dd_test* t)
{
	static const char* const candidates[] = {"StPauls.MOV", "tvp.mp4", "gizmo.mp4", "indy.mp4"};
	uint8_t path_buf[DF_PATH_CAP];
	dd_string path = df_string_empty();

	// Short, so driving it to the end is a test rather than a wait, and with sound, because opening
	// it without that sound is the whole claim.
	for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; ++i)
	{
		uint8_t cand_buf[DF_PATH_CAP];
		const dd_string candidate = test_file_path(df_cs(candidates[i]), dd_slice_of(cand_buf, sizeof cand_buf));
		df_av_format_decoder* probe = df_av_format_decoder_create();
		if (probe == NULL)
		{
			continue;
		}
		if (!df_av_format_decoder_open_path(probe, candidate, DF_MEDIA_INTENT_METADATA))
		{
			df_av_format_decoder_destroy(probe);
			continue;
		}
		df_av_format_decoder_init_streams(probe, -1, -1, false, false, false);
		const double duration = df_av_format_decoder_end_time(probe) - df_av_format_decoder_start_time(probe);
		const bool ok = df_av_format_decoder_has_audio(probe) && df_av_format_decoder_has_video(probe) &&
		                duration > 0.0 && duration < 30.0;
		df_av_format_decoder_destroy(probe);
		if (ok)
		{
			path = df_text_copy(dd_slice_of(path_buf, sizeof path_buf), candidate);
			break;
		}
	}

	if (!df_expect_bool_eq(t, false, path.len == 0, "a short test clip with sound is available", __FILE__, __LINE__))
	{
		return;
	}

	const df_file_type_ref file_type = df_files_file_type_from_name(path);
	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}

	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, file_type, 0.0, true, -1, -1, false, false, true, true, NULL, NULL, NULL),
		"session opened video only", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_av_session_video_stream_id(ses) >= 0, "the video stream is open", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, df_av_session_audio_stream_id(ses), "and the audio stream is not", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_session_has_audio_clock(ses),
	                  "so the wall clock times it, as a silent clip is timed", __FILE__, __LINE__);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);
	const double media_end = info.end;
	df_av_media_info_free(&info);

	// Drive the demux, decode and present work the player threads normally own. Reaching the end of
	// the stream is the claim: an undrained audio queue stops the reader, so a stalled session runs
	// out of frames part way through and never gets there.
	double now = df_av_now();
	int32_t presented = 0;
	bool ended = false;
	double ended_at = -1.0;

	for (int32_t i = 0; i < 3000 && !ended; ++i)
	{
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
		now += 0.02;
		if (df_av_session_update_for_present(ses, now, NULL))
		{
			presented += 1;
		}
		ended = df_av_session_has_ended(ses, now);
		if (ended)
		{
			ended_at = df_av_session_pos(ses, now);
		}
	}

	char msg[160];
	(void)snprintf(msg, sizeof msg, "a video-only session keeps presenting frames (presented %d)", presented);
	df_expect_bool_eq(t, true, presented > 10, msg, __FILE__, __LINE__);
	df_expect_bool_eq(t, true, ended, "and reaches the end of the stream rather than stalling part way", __FILE__,
	                  __LINE__);
	(void)snprintf(msg, sizeof msg, "video-only playback reaches the stream end (end %.2f, ended at %.2f)", media_end,
	               ended_at);
	df_expect_bool_eq(t, true, ended_at >= media_end - 0.5, msg, __FILE__, __LINE__);
	(void)snprintf(msg, sizeof msg, "video-only playback does not finish on the timeout fallback (end %.2f, ended at %.2f)",
	               media_end, ended_at);
	df_expect_bool_eq(t, true, ended_at < media_end + 1.0, msg, __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// MEDIA-003 - an unavailable endpoint still selects the audio stream, so the selected audio queue
// has to be consumed or it back-pressures demux and the video queue eventually runs dry.
static void should_keep_video_moving_when_audio_output_is_unavailable(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, false, false,
	                       NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);
	df_expect_bool_eq(t, true, info.has_audio && info.has_video, "fixture has both streams", __FILE__, __LINE__);
	df_av_media_info_free(&info);

	df_av_session_mark_audio_output_unavailable(ses, df_av_now());
	df_expect_bool_eq(t, false, df_av_session_has_audio_clock(ses), "the session falls back to the wall clock", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_should_drain_audio_while_output_unavailable(true, false),
	                  "selected audio drains while output is unavailable", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_drain_audio_while_output_unavailable(true, true),
	                  "available output keeps audio for playback", __FILE__, __LINE__);

	double now = df_av_now();
	int32_t presented = 0;
	double last_presented = 0.0;

	for (int32_t i = 0; i < 1200 && last_presented < 4.0; ++i)
	{
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
		df_av_session_discard_audio_while_output_unavailable(ses, no_wake, NULL);
		now += 0.02;
		if (df_av_session_update_for_present(ses, now, NULL))
		{
			presented += 1;
			last_presented = df_av_session_time(ses);
		}
	}

	char msg[128];
	(void)snprintf(msg, sizeof msg, "video keeps presenting while audio is discarded (presented %d)", presented);
	df_expect_bool_eq(t, true, presented > 10, msg, __FILE__, __LINE__);
	(void)snprintf(msg, sizeof msg, "video advances through later timestamps (got %.2f)", last_presented);
	df_expect_bool_eq(t, true, last_presented >= 4.0, msg, __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// MEDIA-003 - failed endpoint retries happen repeatedly while the discard path keeps demux moving.
// Only the transition to unavailable may re-anchor the wall clock; repeated failures must not keep
// snapping playback back to the accepted seek position.
static void should_not_reanchor_playback_time_on_repeated_audio_output_failures(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, false, false,
	                       NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);

	const double start = df_av_now();
	df_av_session_mark_audio_output_unavailable(ses, start);
	df_expect_f64_eq(t, 1.0, df_av_session_pos(ses, start + 1.0), "first failure starts the wall clock", __FILE__,
	                 __LINE__);

	df_av_session_mark_audio_output_unavailable(ses, start + 1.0);
	df_expect_f64_eq(t, 2.0, df_av_session_pos(ses, start + 2.0), "repeated failure does not reset the wall clock",
	                 __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// MEDIA-003 - audio endpoint recovery runs on the audio thread, but FFmpeg seeks must be serialized
// with demux on the read thread. Recovery therefore queues a seek request that reading() applies
// before process_io, rather than seeking immediately from the audio path.
static void should_queue_audio_recovery_seek_for_the_read_thread(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, false, false,
	                       NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);

	const double now = df_av_now();
	df_expect_f64_eq(t, 0.0, df_av_session_pos(ses, now), "opened session is still at the accepted start", __FILE__,
	                 __LINE__);

	df_av_session_request_audio_recovery_seek(ses, now);
	df_expect_f64_eq(t, 0.0, df_av_session_pos(ses, now), "requesting recovery does not seek on the audio thread",
	                 __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_av_session_process_pending_forced_seek(ses), "read thread applies recovery seek",
	                  __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, df_av_session_pos(ses, now), "recovery seek is visible after read-thread processing",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_session_process_pending_forced_seek(ses), "recovery request is single-shot",
	                  __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// MEDIA-003 - a recovery request captures the seek generation observed by the audio thread. If a
// queued user seek runs before the read thread processes recovery, the stale request is ignored.
static void should_drop_stale_audio_recovery_seek(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, false, false,
	                       NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);

	const double now = df_av_now();
	df_av_session_request_audio_recovery_seek(ses, now);
	df_av_session_seek(ses, 4.0, false, false);

	df_expect_bool_eq(t, false, df_av_session_process_pending_forced_seek(ses),
	                  "stale recovery request is discarded", __FILE__, __LINE__);
	df_expect_f64_eq(t, 4.0, df_av_session_pos(ses, now), "newer user seek remains current", __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

typedef struct saved_position_record
{
	char path[DF_PATH_CAP];
	size_t path_len;
	int32_t save_count;
} saved_position_record;

static void record_saved_position(void* ctx, dd_string p, double pos)
{
	(void)pos;
	saved_position_record* rec = (saved_position_record*)ctx;
	const dd_string copied = df_text_copy(dd_slice_of((uint8_t*)rec->path, sizeof rec->path), p);
	rec->path_len = copied.len;
	rec->save_count += 1;
}

// Playing a clip to judge a trim is not the user watching that file. Saving a position for it would
// overwrite the resume point they set by actually watching it, silently and on every scrub.
static void should_not_save_a_position_for_borrowed_playback(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	const df_file_type_ref file_type = df_files_file_type_from_name(path);

	saved_position_record rec;
	memset(&rec, 0, sizeof rec);

	// The control: ordinary playback still records where it was left.
	df_av_session* watched = df_make_test_session(record_saved_position, &rec, NULL, NULL);
	if (watched != NULL)
	{
		df_expect_bool_eq(
			t, true,
			df_av_session_open(watched, path, file_type, 0.0, true, -1, -1, false, false, true, false, NULL, NULL, NULL),
			"session opened", __FILE__, __LINE__);
		df_av_session_close(watched, true);
		df_av_session_release(watched);
	}
	df_expect_i32_eq(t, 1, rec.save_count, "watching a file saves its position", __FILE__, __LINE__);
	df_expect_text_ieq(t, path, dd_string_make((const uint8_t*)rec.path, rec.path_len),
	                   "and saves it against that file", __FILE__, __LINE__);

	df_av_session* borrowed = df_make_test_session(record_saved_position, &rec, NULL, NULL);
	if (borrowed != NULL)
	{
		df_av_session_remembers_position(borrowed, false);
		df_expect_bool_eq(
			t, true,
			df_av_session_open(borrowed, path, file_type, 0.0, true, -1, -1, false, false, true, false, NULL, NULL, NULL),
			"session opened", __FILE__, __LINE__);
		df_av_session_close(borrowed, true);
		df_av_session_release(borrowed);
	}

	df_expect_i32_eq(t, 1, rec.save_count, "playback that stands for something else leaves the position alone",
	                 __FILE__, __LINE__);
}

// Read-ahead used to be counted in frames alone, so what it cost depended entirely on the
// resolution: sixteen queued 1920x816 frames measured 63 MB of process commit, and 4K is four
// times the frame. The budget is stated in bytes now, and this holds the queue to it.
static void should_bound_video_read_ahead_by_bytes(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true, dec != NULL && df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_PLAYBACK),
	                       "decoder opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, false, true);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(dec), "indy.mp4 has video", __FILE__, __LINE__);

	df_av_queue packets;
	df_av_queue decoded;
	df_av_queue video;
	df_av_packet_queue_init(&packets);
	df_av_frame_queue_init(&decoded);
	df_av_frame_queue_init(&video);
	bool at_end = false;

	for (int32_t i = 0; i < 3000 && !at_end && df_av_queue_should_receive(&video); ++i)
	{
		const df_av_packet* p = df_av_format_decoder_read_packet(dec);
		if (p == NULL)
		{
			break;
		}

		(void)df_av_queue_push_packet(&packets, p);
		df_av_packet_release(p);
		df_av_format_decoder_receive_frames(dec, &packets, &decoded);

		// The decoder queue carries both streams and the end-of-stream marker; only the video
		// frames are under test.
		const df_av_frame* f = NULL;
		while (df_av_queue_pop_frame(&decoded, &f))
		{
			if (df_av_frame_is_eof(f))
			{
				at_end = true;
			}
			else if (!df_av_frame_is_empty(f))
			{
				(void)df_av_queue_push_frame(&video, f);
			}
			df_av_frame_release(f);
		}
	}

	// Otherwise the queue stopped because the clip ran out, and the budget was never tested.
	df_expect_bool_eq(t, false, at_end, "the clip is long enough to fill the read-ahead budget", __FILE__, __LINE__);

	size_t count = 0;
	size_t bytes = 0;
	size_t frame_bytes = 0;

	const df_av_frame* f = NULL;
	while (df_av_queue_pop_frame(&video, &f))
	{
		frame_bytes = df_av_frame_queued_bytes(f);
		bytes += frame_bytes;
		count += 1;
		df_av_frame_release(f);
	}

	df_expect_bool_eq(t, true, frame_bytes > 0, "a decoded frame charges what its buffers cost", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, count >= DF_AV_READ_AHEAD_MIN_FRAMES,
	                  "read-ahead keeps enough frames to absorb decode jitter", __FILE__, __LINE__);

	char msg[160];
	(void)snprintf(msg, sizeof msg, "the byte budget is reached before the frame count cap (%zu frames)", count);
	df_expect_bool_eq(t, true, count < DF_AV_READ_AHEAD_MAX_FRAMES, msg, __FILE__, __LINE__);

	// The queue only stops asking once the budget is met, so it can overshoot by the frames the
	// packet in flight produced - but by no more than that.
	(void)snprintf(msg, sizeof msg, "read-ahead stays inside its budget (%zu frames, %zu bytes)", count, bytes);
	df_expect_bool_eq(t, true, bytes <= (size_t)DF_AV_READ_AHEAD_BYTES + frame_bytes, msg, __FILE__, __LINE__);

	df_av_queue_free(&packets);
	df_av_queue_free(&decoded);
	df_av_queue_free(&video);
	df_av_format_decoder_close(dec);
	df_av_format_decoder_destroy(dec);
}

enum
{
	CATCH_UP_TIMES_CAP = 256
};
static const double CATCH_UP_SPAN = 2.0;

/* The times of the pictures indy.mp4's first CATCH_UP_SPAN seconds yield with the decoder held to deadline for
   seek generation gen; -1 when it cannot be opened. */
static int32_t catch_up_picture_times(dd_test* t, double deadline, int32_t gen, double* times)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true, dec != NULL && df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_PLAYBACK),
	                       "decoder opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return -1;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, true, true);

	df_av_queue packets;
	df_av_queue decoded;
	df_av_packet_queue_init(&packets);
	df_av_frame_queue_init(&decoded);

	int32_t count = 0;
	bool done = false;
	for (int32_t i = 0; i < 3000 && !done; ++i)
	{
		const df_av_packet* p = df_av_format_decoder_read_packet(dec);
		if (p == NULL)
		{
			break;
		}
		(void)df_av_queue_push_packet(&packets, p);
		df_av_packet_release(p);

		df_av_format_decoder_set_video_deadline(dec, deadline, gen);
		df_av_format_decoder_receive_frames(dec, &packets, &decoded);

		const df_av_frame* f = NULL;
		while (df_av_queue_pop_frame(&decoded, &f))
		{
			if (df_av_frame_is_eof(f) || df_av_frame_time(f) > CATCH_UP_SPAN || count == CATCH_UP_TIMES_CAP)
			{
				done = true;
			}
			else if (!df_av_frame_is_empty(f))
			{
				times[count++] = df_av_frame_time(f);
			}
			df_av_frame_release(f);
		}
	}

	df_av_queue_free(&packets);
	df_av_queue_free(&decoded);
	df_av_format_decoder_close(dec);
	df_av_format_decoder_destroy(dec);
	return count;
}

// A decode slower than the clock used to hand every picture on late, so the video played in slow motion behind its
// sound. Pictures already late now leave the decoder before they are converted, one kept each
// DF_AV_CATCH_UP_MAX_GAP so the picture still moves; with no deadline, or one from another seek, all are kept.
static void should_let_late_pictures_go_while_catching_up(dd_test* t)
{
	double all[CATCH_UP_TIMES_CAP];
	double late[CATCH_UP_TIMES_CAP];
	double stale[CATCH_UP_TIMES_CAP];
	const int32_t all_n = catch_up_picture_times(t, (double)NAN, 0, all);
	const int32_t late_n = catch_up_picture_times(t, 1.0e6, 0, late);
	const int32_t stale_n = catch_up_picture_times(t, 1.0e6, 1, stale);
	if (all_n < 0 || late_n < 0 || stale_n < 0)
	{
		return;
	}

	df_expect_bool_eq(t, true, all_n > 2 * (int32_t)(CATCH_UP_SPAN / DF_AV_CATCH_UP_MAX_GAP),
	                  "without a deadline every picture of the span is kept", __FILE__, __LINE__);
	df_expect_i32_eq(t, all_n, stale_n, "a deadline from another seek drops nothing", __FILE__, __LINE__);

	char msg[160];
	(void)snprintf(msg, sizeof msg, "behind the clock, %d of %d pictures are kept", late_n, all_n);
	df_expect_bool_eq(t, true, late_n >= (int32_t)(CATCH_UP_SPAN / DF_AV_CATCH_UP_MAX_GAP) / 2 && late_n < all_n / 2,
	                  msg, __FILE__, __LINE__);

	bool spaced = true;
	for (int32_t i = 1; i < late_n; ++i)
	{
		spaced = spaced && late[i] - late[i - 1] >= DF_AV_CATCH_UP_MAX_GAP;
	}
	df_expect_bool_eq(t, true, spaced, "the pictures kept are a catch-up gap apart", __FILE__, __LINE__);
}

// Scrubbing sets the wall clock from the position the user asked for, then the audio device
// re-anchors it to the first sample it is handed. Those two have to agree: if the audio timeline
// lands somewhere other than the sought position, pos() jumps when the device starts and the view
// sits frozen until the clock catches back up to the frame already on screen.
// A seek can only land on a key sample. gizmo.mp4 carries a single video key frame, so seeking
// anywhere in it puts the demuxer back at the start. update_for_present settles the video forward
// onto the position asked for; audio has no such step, so without trimming it the buffer - and the
// device clock anchored to it - starts at the key sample and the view sits frozen on the settled
// frame until the clock catches back up. That freeze is what a scrub used to produce.
static void should_land_audio_and_video_on_the_sought_position(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, load_path, df_files_file_type_from_name(load_path), 0.0, true, -1, -1, false, false, false,
	                       false, NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);
	const double media_end = info.end;
	df_expect_bool_eq(t, true, info.has_audio && info.has_video, "gizmo.mp4 has both streams", __FILE__, __LINE__);
	df_av_media_info_free(&info);

	const double wanted = 3.0;
	df_expect_bool_eq(t, true, media_end > wanted + 1.0, "the clip is long enough to seek into", __FILE__, __LINE__);

	df_av_session_seek(ses, wanted, true, false);

	df_audio_info fmt;
	df_audio_info_init(&fmt);
	fmt.channel_layout = df_av_get_def_channel_layout(2);
	fmt.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT;
	fmt.sample_rate = 48000;

	df_audio_buffer playback_buffer;
	df_audio_buffer vis_buffer;
	df_audio_buffer_init_empty(&playback_buffer);
	df_audio_buffer_init_empty(&vis_buffer);
	df_audio_buffer_init(&playback_buffer, &fmt);
	df_audio_buffer_init(&vis_buffer, &fmt);

	double now = df_av_now();

	for (int32_t i = 0; i < 200; ++i)
	{
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
		df_av_session_process_audio(ses, &playback_buffer, &vis_buffer, no_wake, NULL);
		now += 0.02;
		(void)df_av_session_update_for_present(ses, now, NULL);
	}

	df_expect_bool_eq(t, false, df_audio_buffer_is_empty(&playback_buffer), "audio decoded after the seek", __FILE__,
	                  __LINE__);

	const double audio_at = df_audio_buffer_start_time(&playback_buffer);
	const double video_at = df_av_session_time(ses);

	char msg[160];
	(void)snprintf(msg, sizeof msg, "audio lands on the sought position (wanted %.2f, got %.2f)", wanted, audio_at);
	df_expect_bool_eq(t, true, fabs(audio_at - wanted) < 0.5, msg, __FILE__, __LINE__);
	(void)snprintf(msg, sizeof msg, "video lands on the sought position (wanted %.2f, got %.2f)", wanted, video_at);
	df_expect_bool_eq(t, true, fabs(video_at - wanted) < 0.5, msg, __FILE__, __LINE__);

	df_audio_buffer_free(&playback_buffer);
	df_audio_buffer_free(&vis_buffer);
	df_audio_info_free(&fmt);
	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

static void should_refresh_paused_media_time_after_seeking(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("gizmo.mp4"));
	if (!df_expect_bool_eq(t, true, item != NULL, "the video is visible", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_view_state_select_item(&fx->state, item->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_display_state* display = fx->state.display;
	if (!df_expect_bool_eq(t, true, display != NULL, "selection has a display", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_session* session = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, session != NULL))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(session, path, df_files_file_type_from_name(path), 0.0, false, -1, -1, false, false, false, false,
	                       NULL, NULL, NULL),
		"paused session opened", __FILE__, __LINE__);
	df_av_session_mark_audio_output_unavailable(session, df_av_now());
	df_display_state_update_av_session(display, &fx->state, session);

	draw_textures* textures = NULL;
	(void)draw_textures_create(&(draw_textures_config){4, df_alloc()}, df_alloc(), &textures);
	draw_texture_ref tex_ref = {0, 0};
	double now = df_av_now();

	const double targets[3] = {0.0, 3.0, 1.0};
	for (size_t ti = 0; ti < 3; ++ti)
	{
		const double target = targets[ti];
		df_av_session_seek(session, target, false, false);
		for (int32_t i = 0; i < 300 && fabs(df_av_session_last_frame_time(session) - target) > 0.2; ++i)
		{
			df_av_session_process_io(session, no_wake, NULL, no_wake, NULL);
			(void)df_av_session_process_video(session, no_wake, NULL, INT32_MAX);
			now += 0.02;
			(void)df_av_session_update_for_present(session, now, NULL);
			if (textures != NULL)
			{
				(void)df_av_session_update_texture(session, textures, &tex_ref);
			}
		}

		df_expect_bool_eq(t, true, fabs(df_av_session_last_frame_time(session) - target) <= 0.2,
		                  "seek presents the requested frame", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_av_session_is_playing(session), "seeking does not resume playback", __FILE__,
		                  __LINE__);
		if (target == 0.0)
		{
			df_display_state_update_scrubber(display, true);
		}
		df_view_state_tick(&fx->state, now);

		uint8_t fmt_buf[TXT_NUMBER_DOUBLE_TEXT_MAX + 32];
		size_t fmt_len = 0;
		const int32_t rounded = (int32_t)llround(df_av_session_last_frame_time(session));
		(void)txt_str_format_seconds(rounded, dd_slice_of(fmt_buf, sizeof fmt_buf), &fmt_len);
		df_expect_text_ieq(
			t, dd_string_make(fmt_buf, fmt_len), df_text_of(dd_view_u8_make((const uint8_t*)display->time, sizeof display->time)),
			"paused elapsed text follows the presented frame without a hover callback", __FILE__, __LINE__);
	}

	if (textures != NULL)
	{
		draw_textures_destroy(textures, df_alloc());
	}
	df_av_session_close(session, false);
	df_av_session_release(session);
	df_test_fixture_destroy(fx);
}

// Play and Pause are remembered as Autoplay, so the next file selected plays, or waits, as the user left this one.
static void should_remember_play_and_pause_as_autoplay(dd_test* t)
{
	const bool saved_autoplay = df_setting()->auto_play;

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		df_setting()->auto_play = saved_autoplay;
		return;
	}

	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		df_setting()->auto_play = saved_autoplay;
		return;
	}

	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("gizmo.mp4"));
	if (!df_expect_bool_eq(t, true, item != NULL, "the video is visible", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		df_setting()->auto_play = saved_autoplay;
		return;
	}
	df_view_state_select_item(&fx->state, item->key, false, false, false);
	df_view_state_update_selection(&fx->state);
	df_display_state* display = fx->state.display;
	if (!df_expect_bool_eq(t, true, display != NULL, "selection has a display", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		df_setting()->auto_play = saved_autoplay;
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_setting()->auto_play = true;
	df_av_session* playing = df_make_test_session(NULL, NULL, NULL, NULL);
	if (playing != NULL)
	{
		df_expect_bool_eq(
			t, true,
			df_av_session_open(playing, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false, false, false,
		                       false, NULL, NULL, NULL),
			"the session opens", __FILE__, __LINE__);
		df_av_session_mark_audio_output_unavailable(playing, df_av_now());
		df_display_state_update_av_session(display, &fx->state, playing);
		df_view_state_play(&fx->state);
		df_expect_bool_eq(t, false, df_setting()->auto_play, "pausing what plays turns Autoplay off", __FILE__,
		                  __LINE__);
		df_av_session_close(playing, false);
		df_av_session_release(playing);
	}

	df_av_session* paused = df_make_test_session(NULL, NULL, NULL, NULL);
	if (paused != NULL)
	{
		df_expect_bool_eq(
			t, true,
			df_av_session_open(paused, path, df_files_file_type_from_name(path), 0.0, false, -1, -1, false, false, false,
		                       false, NULL, NULL, NULL),
			"the session opens", __FILE__, __LINE__);
		df_av_session_mark_audio_output_unavailable(paused, df_av_now());
		df_display_state_update_av_session(display, &fx->state, paused);
		df_view_state_play(&fx->state);
		df_expect_bool_eq(t, true, df_setting()->auto_play, "and playing turns it on again", __FILE__, __LINE__);
		df_av_session_close(paused, false);
		df_av_session_release(paused);
	}

	df_test_fixture_destroy(fx);
	df_setting()->auto_play = saved_autoplay;
}

static void present_session_at_target(dd_test* t, df_av_session* session, draw_textures* textures,
                                      draw_texture_ref* tex_ref, double target, double* now)
{
	df_av_session_seek(session, target, false, false);

	for (int32_t i = 0; i < 300 && fabs(df_av_session_last_frame_time(session) - target) > 0.2; ++i)
	{
		df_av_session_process_io(session, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(session, no_wake, NULL, INT32_MAX);
		*now += 0.02;
		(void)df_av_session_update_for_present(session, *now, NULL);
		if (textures != NULL)
		{
			(void)df_av_session_update_texture(session, textures, tex_ref);
		}
	}

	df_expect_bool_eq(t, true, fabs(df_av_session_last_frame_time(session) - target) <= 0.2,
	                  "the sought frame is presented", __FILE__, __LINE__);
}

// A playing video hides its controls, which then draw at alpha 0. Repainting the whole view whenever the
// elapsed time or the bar moved changed no pixels, and cost a scene build and a present each time.
static void should_repaint_the_scrubber_only_while_the_controls_show(dd_test* t)
{
	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	if (!DD_EXPECT(t, display != NULL))
	{
		df_common_display_state_free(&common);
		return;
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_session* session = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, session != NULL))
	{
		df_display_state_release(display);
		df_common_display_state_free(&common);
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(session, path, df_files_file_type_from_name(path), 0.0, false, -1, -1, false, false, false, false,
	                       NULL, NULL, NULL),
		"paused session opened", __FILE__, __LINE__);
	df_av_session_mark_audio_output_unavailable(session, df_av_now());
	df_display_state_update_av_session(display, NULL, session);
	display->scrubber_width = 1000;

	draw_textures* textures = NULL;
	(void)draw_textures_create(&(draw_textures_config){4, df_alloc()}, df_alloc(), &textures);
	draw_texture_ref tex_ref = {0, 0};
	double now = df_av_now();

	uint8_t fmt_buf[64];
	size_t fmt_len = 0;

	present_session_at_target(t, session, textures, &tex_ref, 3.0, &now);
	(void)df_frame_take_invalid_view();
	df_display_state_update_scrubber(display, false);
	(void)txt_str_format_seconds((int32_t)llround(df_av_session_last_frame_time(session)),
	                             dd_slice_of(fmt_buf, sizeof fmt_buf), &fmt_len);
	df_expect_text_ieq(t, dd_string_make(fmt_buf, fmt_len),
	                   df_text_of(dd_view_u8_make((const uint8_t*)display->time, sizeof display->time)),
	                   "hidden controls still follow the presented frame", __FILE__, __LINE__);
	const uint32_t hidden_invalids = df_frame_take_invalid_view();
	df_expect_bool_eq(t, false, (hidden_invalids & DF_VIEW_INVALID_VIEW_REDRAW) != 0, "but do not repaint the view",
	                  __FILE__, __LINE__);

	present_session_at_target(t, session, textures, &tex_ref, 1.0, &now);
	(void)df_frame_take_invalid_view();
	df_display_state_update_scrubber(display, true);
	(void)txt_str_format_seconds((int32_t)llround(df_av_session_last_frame_time(session)),
	                             dd_slice_of(fmt_buf, sizeof fmt_buf), &fmt_len);
	df_expect_text_ieq(t, dd_string_make(fmt_buf, fmt_len),
	                   df_text_of(dd_view_u8_make((const uint8_t*)display->time, sizeof display->time)),
	                   "shown controls follow the presented frame", __FILE__, __LINE__);
	const uint32_t shown_invalids = df_frame_take_invalid_view();
	df_expect_bool_eq(t, true, (shown_invalids & DF_VIEW_INVALID_VIEW_REDRAW) != 0,
	                  "and repaint the view when they move", __FILE__, __LINE__);

	if (textures != NULL)
	{
		draw_textures_destroy(textures, df_alloc());
	}
	df_av_session_close(session, false);
	df_av_session_release(session);
	df_display_state_release(display);
	df_common_display_state_free(&common);
}

// MEDIA-004 - duplicate suppression is only for an outstanding request. Once playback has moved
// away from a settled target, asking for that target again is a real seek.
static void should_seek_to_the_same_position_after_playback_has_advanced(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string load_path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, load_path, df_files_file_type_from_name(load_path), 0.0, true, -1, -1, false, false, false,
	                       false, NULL, NULL, NULL),
		"session opened", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_session_has_video(ses), "fixture has video", __FILE__, __LINE__);
	df_av_session_mark_audio_output_unavailable(ses, df_av_now());

	const double wanted = 3.0;
	df_av_session_seek(ses, wanted, false, false);

	double now = df_av_now();

	for (int32_t i = 0; i < 300 && fabs(df_av_session_time(ses) - wanted) > 0.75; ++i)
	{
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
		now += 0.02;
		(void)df_av_session_update_for_present(ses, now, NULL);
	}

	char msg[160];
	(void)snprintf(msg, sizeof msg, "first seek settles at %.2f (got %.2f)", wanted, df_av_session_time(ses));
	df_expect_bool_eq(t, true, fabs(df_av_session_time(ses) - wanted) < 0.75, msg, __FILE__, __LINE__);
	const double first_settled = df_av_session_time(ses);

	for (int32_t i = 0; i < 300 && df_av_session_time(ses) < first_settled + 1.0; ++i)
	{
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
		now += 0.02;
		(void)df_av_session_update_for_present(ses, now, NULL);
	}

	(void)snprintf(msg, sizeof msg, "playback advanced away from the seek target (got %.2f)", df_av_session_time(ses));
	df_expect_bool_eq(t, true, df_av_session_time(ses) > first_settled + 0.5, msg, __FILE__, __LINE__);

	df_av_session_seek(ses, wanted, false, false);

	for (int32_t i = 0; i < 300 && fabs(df_av_session_time(ses) - first_settled) > 0.25; ++i)
	{
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
		now += 0.02;
		(void)df_av_session_update_for_present(ses, now, NULL);
	}

	(void)snprintf(msg, sizeof msg, "second identical seek returns to %.2f (got %.2f)", wanted, df_av_session_time(ses));
	df_expect_bool_eq(t, true, fabs(df_av_session_time(ses) - first_settled) < 0.25, msg, __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// FFmpeg offers hardware surfaces only for 4:2:0, and for H.264, MPEG-2 and VC-1 only at 8 bits. A
// stream outside that has to decode in software from the start: handed a hardware decoder, it had no
// surface to receive and playback showed no picture at all.
static void should_decide_which_streams_can_decode_in_hardware(dd_test* t)
{
	df_expect_bool_eq(t, true, df_av_hw_decode_eligible(AV_CODEC_ID_H264, AV_PIX_FMT_YUV420P), "8-bit 4:2:0 H.264",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_hw_decode_eligible(AV_CODEC_ID_H264, AV_PIX_FMT_YUV420P10LE), "not 10-bit H.264",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_hw_decode_eligible(AV_CODEC_ID_H264, AV_PIX_FMT_YUV422P), "not 4:2:2 H.264",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_hw_decode_eligible(AV_CODEC_ID_HEVC, AV_PIX_FMT_YUV420P10LE), "HEVC Main 10",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_hw_decode_eligible(AV_CODEC_ID_HEVC, AV_PIX_FMT_YUV422P10LE), "not 4:2:2 HEVC",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_hw_decode_eligible(AV_CODEC_ID_HEVC, AV_PIX_FMT_YUV444P), "not 4:4:4 HEVC",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_hw_decode_eligible(AV_CODEC_ID_AV1, AV_PIX_FMT_YUV420P10LE), "10-bit AV1",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_hw_decode_eligible(AV_CODEC_ID_VP9, AV_PIX_FMT_YUV420P), "VP9 profile 0",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_hw_decode_eligible(AV_CODEC_ID_MPEG2VIDEO, AV_PIX_FMT_YUV422P),
	                  "not 4:2:2 MPEG-2", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_hw_decode_eligible(AV_CODEC_ID_MPEG4, AV_PIX_FMT_YUV420P),
	                  "no hwaccel for MPEG-4 part 2", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_hw_decode_eligible(AV_CODEC_ID_H264, AV_PIX_FMT_NONE),
	                  "an undeclared format is left for the decoder to settle", __FILE__, __LINE__);
}

// Slice threading holds no extra pictures, so cores alone bound it; frame threading holds one per
// thread, so what a picture costs bounds it too.
static void should_bound_video_decode_threads(dd_test* t)
{
	const size_t hd = (size_t)1920 * 1080 * 3 / 2;
	const size_t uhd_422_10bit = (size_t)3840 * 2160 * 4;
	const size_t eight_k_10bit = (size_t)7680 * 4320 * 3;

	df_expect_i32_eq(t, 8, df_av_video_decode_threads(true, hd, 32), "1080p takes the full eight on a large machine",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, df_av_video_decode_threads(true, hd, 4), "and no more threads than cores", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 6, df_av_video_decode_threads(true, uhd_422_10bit, 32),
	                 "10-bit 4:2:2 4K is held by its picture budget", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_av_video_decode_threads(true, eight_k_10bit, 32), "8K keeps two", __FILE__, __LINE__);
	df_expect_i32_eq(t, 8, df_av_video_decode_threads(false, eight_k_10bit, 32), "slice threads hold no pictures",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_av_video_decode_threads(true, hd, 0), "an unknown core count still decodes", __FILE__,
	                 __LINE__);
}

// Hardware decode is on by default, so these are the streams a camera user actually meets: 10-bit
// H.264 and 4:2:2 HEVC. Before the eligibility check the session attached a hardware decoder FFmpeg
// could not use and never produced a picture -- on a machine with a GPU, which is where this fails.
// Neither stream reaches a hardware device now, so the test leaves the persisted crash guard alone.
static void should_play_streams_the_hardware_path_cannot_decode(dd_test* t)
{
	static const char* const names[2] = {"h264-10bit.mp4", "hevc-422-10bit.mp4"};

	for (size_t i = 0; i < 2; ++i)
	{
		const char* name = names[i];
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = test_excluded1_path(df_cs(name), dd_slice_of(path_buf, sizeof path_buf));

		df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
		if (!DD_EXPECT(t, ses != NULL))
		{
			continue;
		}
		char msg[128];
		(void)snprintf(msg, sizeof msg, "%s opened with hardware decode allowed", name);
		df_expect_bool_eq(
			t, true,
			df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, true, false, true, true,
		                       NULL, NULL, NULL),
			msg, __FILE__, __LINE__);

		bool presented = false;
		double now = df_av_now();

		for (int32_t step = 0; step < 200 && !presented; ++step)
		{
			df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
			(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
			now += 0.02;
			presented = df_av_session_update_for_present(ses, now, NULL);
		}

		(void)snprintf(msg, sizeof msg, "%s presents a picture", name);
		df_expect_bool_eq(t, true, presented, msg, __FILE__, __LINE__);
		draw_textures* textures = NULL;
		draw_texture_ref ref = {0};
		const df_image* picture = df_av_session_frame_surface(ses, NULL);
		if (DD_EXPECT(t, picture != NULL) &&
		    DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){1, df_alloc()}, df_alloc(), &textures)))
		{
			(void)df_av_session_update_texture(ses, textures, &ref);
			const dd_image_view* view = draw_textures_get(textures, ref);
			DD_EXPECT(t, view != NULL && view->pixels == picture->pixels.pixels);
		}
		df_image_release(picture);
		df_av_session_close(ses, false);
		df_av_session_release(ses);
		if (textures != NULL)
		{
			draw_textures_destroy(textures, df_alloc());
		}
	}
}

// The first picture a playback decoder hands the presenter, prepared for upload as playback prepares it.
static const df_av_frame* first_presented_picture(dd_string path)
{
	df_av_format_decoder* decoder = df_av_format_decoder_create();
	const df_av_frame* result = NULL;
	if (decoder == NULL)
	{
		return NULL;
	}

	if (!df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK))
	{
		df_av_format_decoder_destroy(decoder);
		return NULL;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);

	df_av_queue packets;
	df_av_queue frames;
	df_av_packet_queue_init(&packets);
	df_av_frame_queue_init(&frames);

	for (int32_t i = 0; i < 200 && result == NULL; ++i)
	{
		const df_av_packet* packet = df_av_format_decoder_read_packet(decoder);
		if (packet == NULL)
		{
			break;
		}
		if (df_av_packet_is_eof(packet))
		{
			df_av_packet_release(packet);
			break;
		}
		if (df_av_packet_stream_index(packet) != df_av_format_decoder_video_stream_id(decoder))
		{
			df_av_packet_release(packet);
			continue;
		}

		(void)df_av_queue_push_packet(&packets, packet);
		df_av_packet_release(packet);
		df_av_format_decoder_receive_frames(decoder, &packets, &frames);

		const df_av_frame* frame = NULL;
		if (df_av_queue_pop_frame(&frames, &frame))
		{
			if (!df_av_frame_is_eof(frame))
			{
				result = frame;
			}
			else
			{
				df_av_frame_release(frame);
			}
		}
	}

	df_av_queue_free(&packets);
	df_av_queue_free(&frames);
	df_av_format_decoder_close(decoder);
	df_av_format_decoder_destroy(decoder);
	return result;
}

// The decode thread writes each prepared picture over one the queue, the presenter and the renderer have let
// go, rather than allocating a frame's worth of fresh pages for every frame. One still held is never written
// over.
static void should_reuse_a_prepared_picture_once_it_is_let_go(dd_test* t)
{
	AVFrame* frame = av_frame_alloc();
	if (!df_expect_bool_eq(t, true, frame != NULL, "a frame", __FILE__, __LINE__))
	{
		return;
	}

	frame->format = AV_PIX_FMT_YUV420P;
	frame->width = 64;
	frame->height = 48;
	df_expect_bool_eq(t, true, av_frame_get_buffer(frame, 0) == 0, "with planes", __FILE__, __LINE__);

	for (int32_t plane = 0; plane < 3; ++plane)
	{
		const int32_t rows = plane == 0 ? frame->height : frame->height / 2;
		memset(frame->data[plane], 128, (size_t)frame->linesize[plane] * (size_t)rows);
	}

	df_av_scaler* scaler = df_av_scaler_create();
	if (!DD_EXPECT(t, scaler != NULL))
	{
		av_frame_free(&frame);
		return;
	}

	df_image* first = df_av_scaler_presentable_surface(scaler, frame, 1.0, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
	if (!df_expect_bool_eq(t, true, first != NULL, "a picture is prepared", __FILE__, __LINE__))
	{
		df_av_scaler_destroy(scaler);
		av_frame_free(&frame);
		return;
	}

	const df_image* const first_surface = first;
	const uint8_t* const first_pixels = first->pixels.pixels;

	df_image* held = df_av_scaler_presentable_surface(scaler, frame, 2.0, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
	df_expect_bool_eq(t, true, held != NULL && held != first, "one still held is not written over", __FILE__,
	                  __LINE__);

	df_image_release(first);
	first = NULL;

	df_image* again = df_av_scaler_presentable_surface(scaler, frame, 3.0, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
	df_expect_bool_eq(t, true, again == first_surface, "one let go is", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, again != NULL && again->pixels.pixels == first_pixels, "in the block it had", __FILE__,
	                  __LINE__);
	df_expect_f64_eq(t, 3.0, again != NULL ? image_time(again) : 0.0, "as the new picture", __FILE__, __LINE__);

	if (held != NULL)
	{
		df_image_release(held);
	}
	if (again != NULL)
	{
		df_image_release(again);
	}
	df_av_scaler_destroy(scaler);
	av_frame_free(&frame);
}

static bool pixel_close_to(uint32_t a, uint32_t b)
{
	for (int32_t shift = 0; shift < 24; shift += 8)
	{
		const int32_t ca = (int32_t)((a >> shift) & 0xff);
		const int32_t cb = (int32_t)((b >> shift) & 0xff);
		if (abs(ca - cb) > 12)
		{
			return false;
		}
	}
	return true;
}

static bool pixel_is_flat(const df_image* img, int32_t x, int32_t y)
{
	static const int32_t dx[4] = {-2, 2, 0, 0};
	static const int32_t dy[4] = {0, 0, -2, 2};
	const uint32_t center = image_get_pixel(img, x, y);
	for (size_t i = 0; i < 4; ++i)
	{
		if (!pixel_close_to(center, image_get_pixel(img, x + dx[i], y + dy[i])))
		{
			return false;
		}
	}
	return true;
}

// A decoded picture is converted on the decode thread, so presenting it is an upload. The planes have
// to be the ones the renderer samples, laid out as it reads them -- NV12 or P010 with the chroma
// interleaved U then V -- or BGRA for a renderer that samples no YUV. Converting the prepared planes
// back must give the picture a direct conversion gives, which a swapped or misplaced plane does not.
// A device can sample NV12 and refuse P010; a 10-bit picture handed to it as planes it cannot upload
// would never be shown, so it gets BGRA.
static void should_prepare_decoded_pictures_for_upload(dd_test* t)
{
	const bool yuv_before = df_setting()->use_yuv;
	const bool p010_before = df_render_p010_textures_enabled();

	typedef struct upload_case
	{
		const char* name;
		dd_pixel_format planar;
	} upload_case;

	const upload_case cases[2] = {
		{"anamorphic.mp4", DD_PIXEL_NV12},
		{"excluded1/h264-10bit.mp4", DD_PIXEL_P010},
	};

	for (size_t ci = 0; ci < 2; ++ci)
	{
		const char* name = cases[ci].name;
		const dd_pixel_format planar = cases[ci].planar;

		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = txt_str_starts(df_cs(name), df_cs("excluded1/"))
		                           ? test_excluded1_path(df_cs(name + 10), dd_slice_of(path_buf, sizeof path_buf))
		                           : test_file_path(df_cs(name), dd_slice_of(path_buf, sizeof path_buf));

		df_setting()->use_yuv = false;
		df_connect_yuv_latch();
		df_render_set_p010_textures_enabled(false);
		const df_av_frame* packed_frame = first_presented_picture(path);
		const df_image* packed = packed_frame != NULL ? df_av_frame_surface(packed_frame) : NULL;
		char msg[160];
		(void)snprintf(msg, sizeof msg, "%s is prepared as BGRA for a renderer without YUV", name);
		df_expect_bool_eq(t, true, packed != NULL && packed->pixels.format == DD_PIXEL_BGRX8, msg, __FILE__, __LINE__);

		df_setting()->use_yuv = true;
		df_connect_yuv_latch();
		const df_av_frame* nv12_only_frame = first_presented_picture(path);
		const df_image* nv12_only = nv12_only_frame != NULL ? df_av_frame_surface(nv12_only_frame) : NULL;
		const dd_pixel_format nv12_only_format = planar == DD_PIXEL_NV12 ? planar : DD_PIXEL_BGRX8;
		(void)snprintf(msg, sizeof msg, "%s is prepared for a device that samples NV12 but not P010", name);
		df_expect_bool_eq(t, true, nv12_only != NULL && nv12_only->pixels.format == nv12_only_format, msg, __FILE__,
		                  __LINE__);
		if (nv12_only_frame != NULL)
		{
			df_av_frame_release(nv12_only_frame);
		}

		df_render_set_p010_textures_enabled(true);
		const df_av_frame* planes_frame = first_presented_picture(path);
		const df_image* planes = planes_frame != NULL ? df_av_frame_surface(planes_frame) : NULL;
		(void)snprintf(msg, sizeof msg, "%s is prepared as planar YUV for a renderer that samples it", name);
		df_expect_bool_eq(t, true, planes != NULL && planes->pixels.format == planar, msg, __FILE__, __LINE__);

		if (packed != NULL && planes != NULL)
		{
			df_expect_bool_eq(
				t, true,
				packed->pixels.width == planes->pixels.width && packed->pixels.height == planes->pixels.height,
				"at the picture's own size", __FILE__, __LINE__);

			const df_av_video_picture pic = df_av_frame_picture(planes_frame);
			df_av_scaler* scaler = df_av_scaler_create();
			df_image* unpacked = NULL;
			if (scaler != NULL)
			{
				df_expect_bool_eq(
					t, true,
					df_av_scaler_convert_yuv_surface(scaler, planes, pic.tone_map, pic.matrix, pic.siting, &unpacked),
					"the planes convert back", __FILE__, __LINE__);
				df_av_scaler_destroy(scaler);
			}

			if (unpacked != NULL)
			{
				const int32_t w = packed->pixels.width;
				const int32_t h = packed->pixels.height;
				int32_t mismatches = 0;
				int32_t compared = 0;

				// Compared only where the picture is flat: the two conversions upsample chroma differently, so
				// they part at every edge, while a swapped or misplaced plane changes the colour of flat areas.
				for (int32_t y = 2; y < h - 2; y += 3)
				{
					for (int32_t x = 2; x < w - 2; x += 3)
					{
						if (!pixel_is_flat(packed, x, y))
						{
							continue;
						}
						compared += 1;
						if (!pixel_close_to(image_get_pixel(packed, x, y), image_get_pixel(unpacked, x, y)))
						{
							mismatches += 1;
						}
					}
				}

				(void)snprintf(msg, sizeof msg, "%s has flat areas to compare (%d)", name, compared);
				df_expect_bool_eq(t, true, compared > 50, msg, __FILE__, __LINE__);
				(void)snprintf(msg, sizeof msg, "%s planes hold the same picture", name);
				df_expect_i32_eq(t, 0, mismatches, msg, __FILE__, __LINE__);
				df_image_release(unpacked);
			}
		}

		if (packed_frame != NULL)
		{
			df_av_frame_release(packed_frame);
		}
		if (planes_frame != NULL)
		{
			df_av_frame_release(planes_frame);
		}
	}

	df_setting()->use_yuv = yuv_before;
	df_connect_yuv_latch();
	df_render_set_p010_textures_enabled(p010_before);
}

// FFmpeg's own AV1 decoder only drives a hardware accelerator, so before libdav1d was registered an
// AV1 file had no software decoder at all: no thumbnail, no hover preview, no Movie frame.
static void should_decode_av1_without_hardware(dd_test* t)
{
	const AVCodec* preferred = avcodec_find_decoder(AV_CODEC_ID_AV1);
	df_expect_bool_eq(t, true, preferred != NULL && strcmp(preferred->name, "libdav1d") == 0,
	                  "software AV1 decodes with libdav1d", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, avcodec_find_decoder_by_name("av1") != NULL,
	                  "and FFmpeg's own decoder stays registered for the hardware path", __FILE__, __LINE__);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_excluded1_path(df_cs("av1.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true,
	                       decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "AV1 file opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(decoder);
		return;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(decoder), "an AV1 decoder exists without the GPU",
	                  __FILE__, __LINE__);

	df_image* thumbnail = NULL;
	df_expect_bool_eq(
		t, true,
		df_av_format_decoder_extract_thumbnail(decoder, &thumbnail, (ld_size){64, 64}, 1.0, 100.0, true, 0.0, NULL, 0),
		"AV1 thumbnail decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(thumbnail), "with pixels", __FILE__, __LINE__);
	if (thumbnail != NULL)
	{
		df_image_release(thumbnail);
	}
	df_av_format_decoder_destroy(decoder);
}

// The Streams table names what a video stream holds beyond its codec: the profile, which decides what
// can play it, the bits a sample carries, and the HDR transfer the picture is graded for. FFmpeg built
// with --enable-small has no profile names at all, so a missing name is a build regression here.
static void should_describe_a_video_stream_profile_depth_and_transfer(dd_test* t)
{
	typedef struct expected_stream
	{
		const char* name;
		const char* profile;
		int32_t bit_depth;
		const char* hdr_transfer;
		bool excluded;
	} expected_stream;

	const expected_stream cases[3] = {
		{"gizmo.mp4", "Constrained Baseline", 8, "", false},
		{"hdr-pq.mp4", "Main 10", 10, "PQ", true},
		{"hdr-hlg.mp4", "Main 10", 10, "HLG", true},
	};

	for (size_t ci = 0; ci < 3; ++ci)
	{
		const expected_stream* e = &cases[ci];
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = e->excluded
		                           ? test_excluded1_path(df_cs(e->name), dd_slice_of(path_buf, sizeof path_buf))
		                           : test_file_path(df_cs(e->name), dd_slice_of(path_buf, sizeof path_buf));

		df_av_format_decoder* decoder = df_av_format_decoder_create();
		char msg[128];
		(void)snprintf(msg, sizeof msg, "%s opened", e->name);
		if (!df_expect_bool_eq(
				t, true, decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_THUMBNAIL),
				msg, __FILE__, __LINE__))
		{
			df_av_format_decoder_destroy(decoder);
			continue;
		}

		df_av_media_info info;
		df_av_media_info_init(&info);
		df_av_format_decoder_info(decoder, &info);

		const df_av_stream_info* video = NULL;
		for (size_t si = 0; si < info.streams.count; ++si)
		{
			const df_av_stream_info* s = (const df_av_stream_info*)df_array_at(&info.streams, si);
			if (s->type == DF_AV_STREAM_VIDEO)
			{
				video = s;
				break;
			}
		}

		(void)snprintf(msg, sizeof msg, "%s has a video stream", e->name);
		df_expect_bool_eq(t, true, video != NULL, msg, __FILE__, __LINE__);
		if (video != NULL)
		{
			(void)snprintf(msg, sizeof msg, "%s profile", e->name);
			df_expect_text_ieq(t, df_cs(e->profile), video->profile, msg, __FILE__, __LINE__);
			(void)snprintf(msg, sizeof msg, "%s bit depth", e->name);
			df_expect_i32_eq(t, e->bit_depth, video->bit_depth, msg, __FILE__, __LINE__);
			(void)snprintf(msg, sizeof msg, "%s HDR transfer", e->name);
			df_expect_text_ieq(t, df_cs(e->hdr_transfer), video->hdr_transfer, msg, __FILE__, __LINE__);
		}

		df_av_media_info_free(&info);
		df_av_format_decoder_destroy(decoder);
	}
}

// An untagged picture's matrix is guessed as players guess it. Untagged 4K is ordinary SDR video far more
// often than BT.2020, whose matrix would shift its reds and greens; a picture graded for BT.2020 says so in
// its transfer or primaries. A 1280 by 544 picture is HD cropped to a wide screen, not SD.
static void should_guess_the_matrix_of_an_untagged_picture(dd_test* t)
{
	typedef struct expected_matrix
	{
		int32_t width;
		int32_t height;
		enum AVColorTransferCharacteristic transfer;
		enum AVColorPrimaries primaries;
		enum AVColorSpace signalled;
		dd_yuv_matrix expected;
		const char* name;
	} expected_matrix;

	const expected_matrix cases[9] = {
		{3840, 2160, AVCOL_TRC_UNSPECIFIED, AVCOL_PRI_UNSPECIFIED, AVCOL_SPC_UNSPECIFIED, DD_YUV_BT709, "untagged 4K"},
		{2160, 3840, AVCOL_TRC_UNSPECIFIED, AVCOL_PRI_UNSPECIFIED, AVCOL_SPC_UNSPECIFIED, DD_YUV_BT709,
		 "untagged portrait 4K"},
		{3840, 2160, AVCOL_TRC_SMPTE2084, AVCOL_PRI_UNSPECIFIED, AVCOL_SPC_UNSPECIFIED, DD_YUV_BT2020, "PQ"},
		{1920, 1080, AVCOL_TRC_ARIB_STD_B67, AVCOL_PRI_UNSPECIFIED, AVCOL_SPC_UNSPECIFIED, DD_YUV_BT2020, "HLG"},
		{1920, 1080, AVCOL_TRC_UNSPECIFIED, AVCOL_PRI_BT2020, AVCOL_SPC_UNSPECIFIED, DD_YUV_BT2020,
		 "BT.2020 primaries"},
		{1280, 544, AVCOL_TRC_UNSPECIFIED, AVCOL_PRI_UNSPECIFIED, AVCOL_SPC_UNSPECIFIED, DD_YUV_BT709,
		 "wide-screen 720p"},
		{720, 576, AVCOL_TRC_UNSPECIFIED, AVCOL_PRI_UNSPECIFIED, AVCOL_SPC_UNSPECIFIED, DD_YUV_BT601, "PAL SD"},
		{720, 480, AVCOL_TRC_UNSPECIFIED, AVCOL_PRI_UNSPECIFIED, AVCOL_SPC_UNSPECIFIED, DD_YUV_BT601, "NTSC SD"},
		{3840, 2160, AVCOL_TRC_UNSPECIFIED, AVCOL_PRI_UNSPECIFIED, AVCOL_SPC_SMPTE170M, DD_YUV_BT601,
		 "a signalled matrix"},
	};

	for (size_t i = 0; i < 9; ++i)
	{
		const expected_matrix* e = &cases[i];
		AVFrame* frame = av_frame_alloc();
		if (!DD_EXPECT(t, frame != NULL))
		{
			continue;
		}
		frame->width = e->width;
		frame->height = e->height;
		frame->color_trc = e->transfer;
		frame->color_primaries = e->primaries;
		frame->colorspace = e->signalled;

		dd_yuv_matrix actual = DD_YUV_DEFAULT;
		bool limited_range = true;
		df_av_frame_color_space(frame, &actual, &limited_range);
		char msg[128];
		(void)snprintf(msg, sizeof msg, "%s decodes with the expected matrix", e->name);
		df_expect_i32_eq(t, (int32_t)e->expected, (int32_t)actual, msg, __FILE__, __LINE__);
		av_frame_free(&frame);
	}
}

// The planes the decode thread prepares say where their chroma lies, so the renderer reads it there: with
// every other luma column for MPEG-2, H.264, HEVC and a stream that does not say, centred for JPEG, and as
// any other stream states it.
static void should_carry_chroma_siting_to_the_renderer(dd_test* t)
{
	const bool yuv_before = df_setting()->use_yuv;
	df_setting()->use_yuv = true;
	df_connect_yuv_latch();

	typedef struct expected_siting
	{
		enum AVChromaLocation location;
		dd_chroma_siting siting;
		const char* name;
	} expected_siting;

	const expected_siting cases[4] = {
		{AVCHROMA_LOC_LEFT, DD_CHROMA_LEFT, "left-sited"},
		{AVCHROMA_LOC_UNSPECIFIED, DD_CHROMA_LEFT, "unsaid"},
		{AVCHROMA_LOC_CENTER, DD_CHROMA_CENTRE, "centred"},
		{AVCHROMA_LOC_TOPLEFT, DD_CHROMA_TOP_LEFT, "top-left"},
	};

	for (size_t i = 0; i < 4; ++i)
	{
		const expected_siting* e = &cases[i];
		AVFrame* frame = av_frame_alloc();
		if (!DD_EXPECT(t, frame != NULL))
		{
			continue;
		}
		frame->format = AV_PIX_FMT_YUV420P;
		frame->width = 16;
		frame->height = 16;
		frame->chroma_location = e->location;

		char msg[128];
		(void)snprintf(msg, sizeof msg, "%s frame allocated", e->name);
		df_expect_i32_eq(t, 0, av_frame_get_buffer(frame, 0), msg, __FILE__, __LINE__);

		for (int32_t plane = 0; plane < 3; ++plane)
		{
			memset(frame->data[plane], 128, (size_t)frame->linesize[plane] * (size_t)(plane != 0 ? 8 : 16));
		}

		df_av_scaler* scaler = df_av_scaler_create();
		dd_chroma_siting siting = DD_CHROMA_CENTRE;
		df_image* planes = scaler != NULL ? df_av_scaler_presentable_surface(scaler, frame, 0.0,
		                                                                     DD_ORIENTATION_TOP_LEFT, NULL, &siting)
		                                  : NULL;
		if (scaler != NULL)
		{
			df_av_scaler_destroy(scaler);
		}
		(void)snprintf(msg, sizeof msg, "%s planes prepared", e->name);
		df_expect_bool_eq(t, true, planes != NULL && planes->pixels.format == DD_PIXEL_NV12, msg, __FILE__, __LINE__);
		if (planes != NULL)
		{
			(void)snprintf(msg, sizeof msg, "%s chroma is drawn where the stream sites it", e->name);
			df_expect_i32_eq(t, (int32_t)e->siting, (int32_t)siting, msg, __FILE__, __LINE__);
			df_image_release(planes);
		}
		av_frame_free(&frame);
	}

	df_setting()->use_yuv = yuv_before;
	df_connect_yuv_latch();
}

typedef int32_t (*luma_fn)(int32_t x, int32_t y, int32_t arg);

static int32_t luma_stripes(int32_t x, int32_t y, int32_t arg)
{
	(void)x;
	(void)arg;
	return (y % 2) != 0 ? 50 : 200;
}

static int32_t luma_bar_const(int32_t x, int32_t y, int32_t from)
{
	(void)y;
	return x >= from && x < from + 4 ? 235 : 16;
}

static int32_t luma_bar_interlaced(int32_t x, int32_t y, int32_t arg)
{
	(void)arg;
	const int32_t from = (y % 2) != 0 ? 16 : 8;
	return x >= from && x < from + 4 ? 235 : 16;
}

// A planar 4:2:0 frame marked interlaced, top field first: luma(x, y) for each pixel, chroma neutral.
static AVFrame* make_interlaced_frame(int32_t width, int32_t height, enum AVPixelFormat format, luma_fn luma, int32_t arg)
{
	AVFrame* frame = av_frame_alloc();
	if (frame == NULL)
	{
		return NULL;
	}

	frame->format = format;
	frame->width = width;
	frame->height = height;
	frame->flags |= AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST;

	if (av_frame_get_buffer(frame, 0) < 0)
	{
		av_frame_free(&frame);
		return NULL;
	}

	const bool wide = format == AV_PIX_FMT_YUV420P10LE;

	for (int32_t y = 0; y < height; ++y)
	{
		uint8_t* row = frame->data[0] + (ptrdiff_t)frame->linesize[0] * y;
		for (int32_t x = 0; x < width; ++x)
		{
			if (wide)
			{
				((uint16_t*)row)[x] = (uint16_t)(luma(x, y, arg) * 4);
			}
			else
			{
				row[x] = (uint8_t)luma(x, y, arg);
			}
		}
	}

	for (int32_t plane = 1; plane < 3; ++plane)
	{
		for (int32_t y = 0; y < height / 2; ++y)
		{
			uint8_t* row = frame->data[plane] + (ptrdiff_t)frame->linesize[plane] * y;
			for (int32_t x = 0; x < width / 2; ++x)
			{
				if (wide)
				{
					((uint16_t*)row)[x] = 512;
				}
				else
				{
					row[x] = 128;
				}
			}
		}
	}

	return frame;
}

static int32_t luma_at(const AVFrame* frame, int32_t x, int32_t y)
{
	const uint8_t* row = frame->data[0] + (ptrdiff_t)frame->linesize[0] * y;
	return frame->format == AV_PIX_FMT_YUV420P10LE ? ((const uint16_t*)row)[x] / 4 : (int32_t)row[x];
}

// An interlaced frame holds two pictures, each in alternate lines, taken a field period apart. Each is made
// whole: where nothing moved, the other field's lines are kept and the picture keeps its full vertical detail,
// and where something did, the lines between are made from the field's own, so what moved is not combed with
// where it was a field period before - with the frame before to compare with, or without one.
static void should_make_each_field_of_an_interlaced_frame_whole(dd_test* t)
{
	df_expect_bool_eq(t, true,
	                  df_av_can_deinterlace(AV_PIX_FMT_YUV420P) && df_av_can_deinterlace(AV_PIX_FMT_NV12) &&
	                      df_av_can_deinterlace(AV_PIX_FMT_P010LE) && df_av_can_deinterlace(AV_PIX_FMT_YUV411P) &&
	                      df_av_can_deinterlace(AV_PIX_FMT_YUV422P10LE),
	                  "the layouts decoders give interlaced video in are read", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_av_can_deinterlace(AV_PIX_FMT_YUYV422) || df_av_can_deinterlace(AV_PIX_FMT_D3D11) ||
	                      df_av_can_deinterlace(AV_PIX_FMT_RGB24),
	                  "packed and hardware layouts are not", __FILE__, __LINE__);

	const int32_t width = 32;
	const int32_t height = 16;
	const enum AVPixelFormat formats[2] = {AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV420P10LE};

	for (size_t fi = 0; fi < 2; ++fi)
	{
		const enum AVPixelFormat format = formats[fi];
		const char* name = av_get_pix_fmt_name(format);
		AVFrame* picture = av_frame_alloc();
		AVFrame* still = make_interlaced_frame(width, height, format, luma_stripes, 0);
		AVFrame* still_before = make_interlaced_frame(width, height, format, luma_stripes, 0);

		for (int32_t sf = 0; sf < 2; ++sf)
		{
			const bool second_field = sf != 0;
			char msg[128];
			(void)snprintf(msg, sizeof msg, "%s: a still field is made whole", name);
			df_expect_bool_eq(t, true, df_av_deinterlace_field(still, still_before, second_field, picture), msg,
			                  __FILE__, __LINE__);
			(void)snprintf(msg, sizeof msg, "%s: and no longer interlaced", name);
			df_expect_bool_eq(t, false, df_av_is_interlaced(picture), msg, __FILE__, __LINE__);

			int32_t changed = 0;
			for (int32_t y = 0; y < height; ++y)
			{
				for (int32_t x = 0; x < width; ++x)
				{
					if (luma_at(picture, x, y) != luma_stripes(x, y, 0))
					{
						changed += 1;
					}
				}
			}

			(void)snprintf(msg, sizeof msg, "%s: where nothing moved every line is kept", name);
			df_expect_i32_eq(t, 0, changed, msg, __FILE__, __LINE__);
		}

		av_frame_free(&still);
		av_frame_free(&still_before);

		// Moving: a bar at columns 8 to 11 in the top field and 16 to 19 in the bottom, where the frame before
		// had it at 0 to 3.
		AVFrame* moving = make_interlaced_frame(width, height, format, luma_bar_interlaced, 0);
		AVFrame* moving_before = make_interlaced_frame(width, height, format, luma_bar_const, 0);
		const AVFrame* befores[2] = {moving_before, NULL};

		for (size_t bi = 0; bi < 2; ++bi)
		{
			const AVFrame* before = befores[bi];
			for (int32_t sf = 0; sf < 2; ++sf)
			{
				const bool second_field = sf != 0;
				char msg[160];
				(void)snprintf(msg, sizeof msg, "%s: a moving field is made whole", name);
				df_expect_bool_eq(t, true, df_av_deinterlace_field(moving, before, second_field, picture), msg,
				                  __FILE__, __LINE__);

				const int32_t at = second_field ? 17 : 9;
				const int32_t elsewhere = second_field ? 9 : 17;
				int32_t combed = 0;

				for (int32_t y = 0; y < height; ++y)
				{
					if (luma_at(picture, at, y) < 200 || luma_at(picture, elsewhere, y) > 50)
					{
						combed += 1;
					}
				}

				(void)snprintf(msg, sizeof msg, "%s: the %s field %s shows the bar on every line and nowhere else", name,
				               second_field ? "second" : "first", before != NULL ? "with the frame before" : "alone");
				df_expect_i32_eq(t, 0, combed, msg, __FILE__, __LINE__);
			}
		}

		av_frame_free(&moving);
		av_frame_free(&moving_before);
		av_frame_free(&picture);
	}
}

// A clip of interlaced raw video, top field first, at 25 frames a second: in each frame the top field has a bar
// four columns wide at 8n and the bottom field at 8n + 4, as a camera taking fields a fiftieth of a second apart
// sees a bar crossing the picture. The container may say another field order, and a matrix and range.
static bool write_interlaced_clip(dd_string path, int32_t width, int32_t height, int32_t frames,
                                  enum AVFieldOrder order, enum AVColorSpace matrix, enum AVColorRange range)
{
	char path_c[DF_PATH_CAP];
	(void)df_text_copy(dd_slice_of((uint8_t*)path_c, sizeof path_c), path);

	AVFormatContext* oc = NULL;
	if (avformat_alloc_output_context2(&oc, NULL, "matroska", path_c) < 0 || oc == NULL)
	{
		return false;
	}

	AVStream* stream = avformat_new_stream(oc, NULL);
	if (stream == NULL)
	{
		avformat_free_context(oc);
		return false;
	}

	const AVRational frame_rate = {25, 1};
	stream->time_base = av_inv_q(frame_rate);
	stream->avg_frame_rate = frame_rate;
	AVCodecParameters* par = stream->codecpar;
	par->codec_type = AVMEDIA_TYPE_VIDEO;
	par->codec_id = AV_CODEC_ID_RAWVIDEO;
	par->codec_tag = MKTAG('I', '4', '2', '0');
	par->format = AV_PIX_FMT_YUV420P;
	par->width = width;
	par->height = height;
	par->field_order = order;
	par->color_space = matrix;
	par->color_range = range;

	if (avio_open(&oc->pb, path_c, AVIO_FLAG_WRITE) < 0 || avformat_write_header(oc, NULL) < 0)
	{
		if (oc->pb != NULL)
		{
			avio_closep(&oc->pb);
		}
		avformat_free_context(oc);
		return false;
	}

	const int32_t luma_bytes = width * height;
	const int32_t chroma_bytes = (width / 2) * (height / 2);

	for (int32_t n = 0; n < frames; ++n)
	{
		AVPacket* packet = av_packet_alloc();
		if (packet == NULL || av_new_packet(packet, luma_bytes + chroma_bytes * 2) < 0)
		{
			av_packet_free(&packet);
			avio_closep(&oc->pb);
			avformat_free_context(oc);
			return false;
		}

		for (int32_t y = 0; y < height; ++y)
		{
			const int32_t from = 8 * n + ((y % 2) != 0 ? 4 : 0);
			for (int32_t x = 0; x < width; ++x)
			{
				packet->data[y * width + x] = (x >= from && x < from + 4) ? 235 : 16;
			}
		}

		memset(packet->data + luma_bytes, 128, (size_t)chroma_bytes * 2);
		packet->pts = av_rescale_q(n, av_inv_q(frame_rate), stream->time_base);
		packet->dts = packet->pts;
		packet->duration = av_rescale_q(1, av_inv_q(frame_rate), stream->time_base);
		packet->flags |= AV_PKT_FLAG_KEY;
		packet->stream_index = stream->index;
		const int write_res = av_interleaved_write_frame(oc, packet);
		av_packet_free(&packet);
		if (write_res < 0)
		{
			avio_closep(&oc->pb);
			avformat_free_context(oc);
			return false;
		}
	}

	const bool ok = av_write_trailer(oc) == 0;
	avio_closep(&oc->pb);
	avformat_free_context(oc);
	return ok;
}

// A busy collection's UI can leave the bounded frame queue full beyond the pictures' playback times.
static void should_decode_past_late_frames_while_the_presenter_is_busy(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mkv"), dd_slice_of(path_buf, sizeof path_buf));
	const bool written = write_interlaced_clip(path, 32, 24, 60, AV_FIELD_PROGRESSIVE, AVCOL_SPC_BT709,
	                                           AVCOL_RANGE_MPEG);
	if (!DD_EXPECT(t, written))
	{
		return;
	}
	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	const bool opened = df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1, false,
	                                       false, false, true, NULL, NULL, NULL);
	df_expect_bool_eq(t, true, opened, "the synthetic 25 fps clip opens", __FILE__, __LINE__);
	if (opened)
	{
		prime_video_only_session(ses, 8);
		(void)df_av_session_update_for_present(ses, df_av_now(), NULL);
		prime_video_only_session(ses, 8);
		sys_sleep_ms(800);
		prime_video_only_session(ses, 8);
		const double now = df_av_now();
		const double clock = df_av_session_pos(ses, now);
		(void)df_av_session_update_for_present(ses, now, NULL);
		const double shown = df_av_session_time(ses);
		df_expect_bool_eq(t, true, fabs(shown - clock) <= 0.04,
		                  "decoding catches the clock without waiting for a UI turn to release old frames", __FILE__,
		                  __LINE__);
		sys_sleep_ms(1100);
		prime_video_only_session(ses, 8);
		const double resumed_now = df_av_now();
		const double resumed_clock = df_av_session_pos(ses, resumed_now);
		(void)df_av_session_update_for_present(ses, resumed_now, NULL);
		df_expect_bool_eq(t, true, fabs(df_av_session_time(ses) - resumed_clock) <= 0.04,
		                  "a longer UI stall does not rewind the silent clock behind discarded pictures", __FILE__,
		                  __LINE__);
		const double paused_picture = df_av_session_time(ses);
		df_av_session_set_state(ses, DF_AV_PLAY_PAUSED);
		prime_video_only_session(ses, 8);
		(void)df_av_session_update_for_present(ses, df_av_now(), NULL);
		df_expect_bool_eq(t, true, fabs(paused_picture - df_av_session_time(ses)) < 0.000001,
		                  "pausing keeps the shown picture", __FILE__, __LINE__);
		df_av_session_seek(ses, 0.2, true, false);
		prime_video_only_session(ses, 8);
		(void)df_av_session_update_for_present(ses, df_av_now(), NULL);
		df_expect_bool_eq(t, true, fabs(df_av_session_time(ses) - 0.2) <= 0.04,
		                  "a paused scrub still lands on its requested picture", __FILE__, __LINE__);
	}
	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// Interlaced video plays each field as a picture of its own, in turn, a field period apart - fifty a second
// from 25 frames - as the camera took them, and none shows the comb of two instants woven together.
static void should_play_each_field_of_interlaced_video(dd_test* t)
{
	const bool yuv_before = df_setting()->use_yuv;
	df_setting()->use_yuv = false;
	df_connect_yuv_latch();

	const int32_t width = 32;
	const int32_t height = 16;
	const int32_t frame_count = 4;
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mkv"), dd_slice_of(path_buf, sizeof path_buf));
	df_expect_bool_eq(t, true,
	                  write_interlaced_clip(path, width, height, frame_count, AV_FIELD_TT, AVCOL_SPC_UNSPECIFIED,
	                                        AVCOL_RANGE_UNSPECIFIED),
	                  "an interlaced clip is written", __FILE__, __LINE__);

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true,
	                       decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
	                       "the clip opens", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(decoder);
		df_setting()->use_yuv = yuv_before;
		df_connect_yuv_latch();
		return;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);

	df_av_queue packets;
	df_av_queue frames;
	df_av_packet_queue_init(&packets);
	df_av_frame_queue_init(&frames);

	df_array pictures;
	df_array_init(&pictures, sizeof(const df_av_frame*));

	for (int32_t i = 0; i < 100; ++i)
	{
		const df_av_packet* packet = df_av_format_decoder_read_packet(decoder);
		if (packet == NULL)
		{
			break;
		}
		const bool eof = df_av_packet_is_eof(packet);
		if (!eof && df_av_packet_stream_index(packet) != df_av_format_decoder_video_stream_id(decoder))
		{
			df_av_packet_release(packet);
			continue;
		}

		(void)df_av_queue_push_packet(&packets, packet);
		df_av_packet_release(packet);
		df_av_format_decoder_receive_frames(decoder, &packets, &frames);

		const df_av_frame* frame = NULL;
		while (df_av_queue_pop_frame(&frames, &frame))
		{
			if (!df_av_frame_is_eof(frame))
			{
				const df_av_frame** slot = (const df_av_frame**)df_array_push(&pictures);
				if (slot != NULL)
				{
					*slot = frame;
				}
				else
				{
					df_av_frame_release(frame);
				}
			}
			else
			{
				df_av_frame_release(frame);
			}
		}

		if (eof)
		{
			break;
		}
	}

	df_expect_i32_eq(t, frame_count * 2, (int32_t)pictures.count, "each frame is two pictures", __FILE__, __LINE__);

	for (size_t k = 0; k < pictures.count; ++k)
	{
		const df_av_frame* pic = *(const df_av_frame**)df_array_at(&pictures, k);
		const double ft = df_av_frame_time(pic);
		char msg[160];
		(void)snprintf(msg, sizeof msg, "picture %zu is shown a field period after the one before (%f)", k, ft);
		df_expect_bool_eq(t, true, fabs(ft - (double)k * 0.02) < 0.001, msg, __FILE__, __LINE__);

		const df_image* surface = df_av_frame_surface(pic);
		(void)snprintf(msg, sizeof msg, "picture %zu is prepared", k);
		df_expect_bool_eq(t, true,
		                  surface != NULL && surface->pixels.width == width && surface->pixels.height == height, msg,
		                  __FILE__, __LINE__);
		if (surface == NULL)
		{
			continue;
		}

		int32_t combed = 0;
		for (int32_t y = 0; y < height; ++y)
		{
			const uint32_t on_bar = image_get_pixel(surface, 4 * (int32_t)k + 1, y) & 0xff;
			const uint32_t off_bar = image_get_pixel(surface, (4 * (int32_t)k + 9) % width, y) & 0xff;
			if (on_bar < 200 || off_bar > 50)
			{
				combed += 1;
			}
		}

		(void)snprintf(msg, sizeof msg, "picture %zu shows its field's bar on every line", k);
		df_expect_i32_eq(t, 0, combed, msg, __FILE__, __LINE__);
	}

	for (size_t k = 0; k < pictures.count; ++k)
	{
		const df_av_frame* pic = *(const df_av_frame**)df_array_at(&pictures, k);
		df_av_frame_release(pic);
	}
	df_array_free(&pictures);
	df_av_queue_free(&packets);
	df_av_queue_free(&frames);
	df_av_format_decoder_close(decoder);
	df_av_format_decoder_destroy(decoder);

	df_setting()->use_yuv = yuv_before;
	df_connect_yuv_latch();
}

// The stream table says what the renderer does with a video's colour and fields: the matrix it converts by, marked
// assumed where the stream states none, and whether it is interlaced - as FFmpeg finds it for a video it opens, and as
// libfiles reads the container where FFmpeg has not opened it, which knows no field order.
static void should_describe_a_videos_colour_and_fields(dd_test* t)
{
	uint8_t col_buf[128];
	df_av_stream_info stream;
	df_av_stream_info_init(&stream);
	stream.type = DF_AV_STREAM_VIDEO;
	df_expect_text_ieq(t, df_cs(""), df_av_colour_text(&stream, dd_slice_of(col_buf, sizeof col_buf)),
	                   "an untagged stream of no known size", __FILE__, __LINE__);
	stream.coded_size = (ld_size){1920, 1080};
	df_expect_text_ieq(t, df_cs("BT.709 (assumed)"), df_av_colour_text(&stream, dd_slice_of(col_buf, sizeof col_buf)),
	                   "untagged HD", __FILE__, __LINE__);
	stream.coded_size = (ld_size){720, 576};
	df_expect_text_ieq(t, df_cs("BT.601 (assumed)"), df_av_colour_text(&stream, dd_slice_of(col_buf, sizeof col_buf)),
	                   "untagged SD", __FILE__, __LINE__);
	stream.color_transfer = AVCOL_TRC_SMPTE2084;
	df_expect_text_ieq(t, df_cs("BT.2020 (assumed)"), df_av_colour_text(&stream, dd_slice_of(col_buf, sizeof col_buf)),
	                   "untagged PQ", __FILE__, __LINE__);
	stream.color_matrix = AVCOL_SPC_BT709;
	stream.has_full_range = true;
	stream.full_range = true;
	df_expect_text_ieq(t, df_cs("BT.709 full range"), df_av_colour_text(&stream, dd_slice_of(col_buf, sizeof col_buf)),
	                   "tagged", __FILE__, __LINE__);
	stream.color_matrix = AVCOL_SPC_RGB;
	df_expect_text_ieq(t, df_cs(""), df_av_colour_text(&stream, dd_slice_of(col_buf, sizeof col_buf)),
	                   "RGB, which no matrix converts", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(""), df_av_scan_text(&stream), "a stream that does not say how it is scanned",
	                   __FILE__, __LINE__);
	df_av_stream_info_free(&stream);

	typedef struct clip_case
	{
		enum AVFieldOrder order;
		enum AVColorSpace matrix;
		enum AVColorRange range;
		const char* colour;
		const char* opened;
		const char* scanned;
	} clip_case;

	const clip_case cases[3] = {
		{AV_FIELD_TT, AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED, "BT.601 (assumed)",
		 "interlaced, top field first", "interlaced"},
		{AV_FIELD_BB, AVCOL_SPC_BT709, AVCOL_RANGE_JPEG, "BT.709 full range", "interlaced, bottom field first",
		 "interlaced"},
		{AV_FIELD_PROGRESSIVE, AVCOL_SPC_BT709, AVCOL_RANGE_MPEG, "BT.709", "", ""},
	};

	for (size_t ci = 0; ci < 3; ++ci)
	{
		const clip_case* c = &cases[ci];
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = df_test_temps_next_path(df_cs(".mkv"), dd_slice_of(path_buf, sizeof path_buf));
		df_expect_bool_eq(t, true, write_interlaced_clip(path, 32, 16, 2, c->order, c->matrix, c->range), c->colour,
		                  __FILE__, __LINE__);

		df_av_format_decoder* decoder = df_av_format_decoder_create();
		df_expect_bool_eq(t, true,
		                  decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
		                  c->colour, __FILE__, __LINE__);
		if (decoder != NULL)
		{
			df_av_media_info opened;
			df_av_media_info_init(&opened);
			df_av_format_decoder_info(decoder, &opened);
			const df_av_stream_info* video = NULL;
			for (size_t si = 0; si < opened.streams.count; ++si)
			{
				const df_av_stream_info* s = (const df_av_stream_info*)df_array_at(&opened.streams, si);
				if (s->type == DF_AV_STREAM_VIDEO)
				{
					video = s;
					break;
				}
			}
			df_expect_bool_eq(t, true, video != NULL, c->colour, __FILE__, __LINE__);
			if (video != NULL)
			{
				df_expect_text_ieq(t, df_cs(c->colour), df_av_colour_text(video, dd_slice_of(col_buf, sizeof col_buf)),
				                   c->colour, __FILE__, __LINE__);
				df_expect_text_ieq(t, df_cs(c->opened), df_av_scan_text(video), c->colour, __FILE__, __LINE__);
			}
			df_av_media_info_free(&opened);
			df_av_format_decoder_destroy(decoder);
		}

		df_files ff;
		(void)df_files_init(&ff);
		df_file_scan_result sr = df_ff_scan_file(&ff, path, df_string_empty());
		df_av_media_info scanned;
		df_av_media_info_init(&scanned);
		df_file_scan_result_to_info(&sr, &scanned);
		const df_av_stream_info* row = NULL;
		for (size_t si = 0; si < scanned.streams.count; ++si)
		{
			const df_av_stream_info* s = (const df_av_stream_info*)df_array_at(&scanned.streams, si);
			if (s->type == DF_AV_STREAM_VIDEO)
			{
				row = s;
				break;
			}
		}
		df_expect_bool_eq(t, true, row != NULL, c->colour, __FILE__, __LINE__);
		if (row != NULL)
		{
			df_expect_text_ieq(t, df_cs(c->colour), df_av_colour_text(row, dd_slice_of(col_buf, sizeof col_buf)),
			                   c->colour, __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs(c->scanned), df_av_scan_text(row), c->colour, __FILE__, __LINE__);
		}
		df_av_media_info_free(&scanned);
		df_file_scan_result_free(&sr);
		df_files_free(&ff);
	}
}

static void image_centre_rgb(const df_image* s, int32_t out_rgb[3])
{
	const uint32_t px = image_get_pixel(s, s->pixels.width / 2, s->pixels.height / 2);
	out_rgb[0] = (int32_t)((px >> 16) & 0xff);
	out_rgb[1] = (int32_t)((px >> 8) & 0xff);
	out_rgb[2] = (int32_t)(px & 0xff);
}

static bool rgb_at_level(const int32_t rgb[3], int32_t lowest, int32_t highest)
{
	const int32_t mn = df_min_i32(rgb[0], df_min_i32(rgb[1], rgb[2]));
	const int32_t mx = df_max_i32(rgb[0], df_max_i32(rgb[1], rgb[2]));
	return mn >= lowest && mx <= highest;
}

// Each fixture is a flat field of HDR reference white, and each route a picture takes must show it at
// the level its transfer sets: the thumbnail, the BGRA a renderer without YUV draws, and the P010
// planes and cube a YUV renderer samples -- whose CPU arithmetic has to agree with the BGRA, so the
// two backends show the same picture.
static void should_tone_map_hdr_video_for_an_sdr_display(dd_test* t)
{
	const bool yuv_before = df_setting()->use_yuv;
	const bool p010_before = df_render_p010_textures_enabled();

	typedef struct expected_white
	{
		const char* name;
		int32_t lowest;
		int32_t highest;
		const char* shown;
	} expected_white;

	const expected_white cases[2] = {
		{"hdr-pq.mp4", 220, 255, "as white"},
		{"hdr-hlg.mp4", 139, 149, "at a quarter of white's light"},
	};

	for (size_t ci = 0; ci < 2; ++ci)
	{
		const expected_white* e = &cases[ci];
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = test_excluded1_path(df_cs(e->name), dd_slice_of(path_buf, sizeof path_buf));

		df_av_format_decoder* decoder = df_av_format_decoder_create();
		char msg[160];
		(void)snprintf(msg, sizeof msg, "%s opened", e->name);
		if (!df_expect_bool_eq(
				t, true, decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_THUMBNAIL),
				msg, __FILE__, __LINE__))
		{
			df_av_format_decoder_destroy(decoder);
			continue;
		}
		df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);

		df_image* thumbnail = NULL;
		const bool thumb_ok =
			df_av_format_decoder_extract_thumbnail(decoder, &thumbnail, (ld_size){64, 64}, 0.0, 100.0, false, 0.0, NULL,
		                                           0) &&
			image_is_valid(thumbnail);
		df_av_format_decoder_destroy(decoder);
		(void)snprintf(msg, sizeof msg, "%s thumbnail decoded", e->name);
		df_expect_bool_eq(t, true, thumb_ok, msg, __FILE__, __LINE__);
		if (!thumb_ok)
		{
			if (thumbnail != NULL)
			{
				df_image_release(thumbnail);
			}
			continue;
		}

		int32_t thumb_rgb[3];
		image_centre_rgb(thumbnail, thumb_rgb);
		df_image_release(thumbnail);
		(void)snprintf(msg, sizeof msg, "%s thumbnail shows reference white %s (%d, %d, %d)", e->name, e->shown,
		               thumb_rgb[0], thumb_rgb[1], thumb_rgb[2]);
		df_expect_bool_eq(t, true, rgb_at_level(thumb_rgb, e->lowest, e->highest), msg, __FILE__, __LINE__);

		df_setting()->use_yuv = false;
		df_connect_yuv_latch();
		df_render_set_p010_textures_enabled(false);
		const df_av_frame* packed_frame = first_presented_picture(path);
		const df_image* packed = packed_frame != NULL ? df_av_frame_surface(packed_frame) : NULL;
		(void)snprintf(msg, sizeof msg, "%s is prepared as BGRA for a renderer without YUV", e->name);
		df_expect_bool_eq(t, true, packed != NULL && packed->pixels.format == DD_PIXEL_BGRX8, msg, __FILE__, __LINE__);

		df_setting()->use_yuv = true;
		df_connect_yuv_latch();
		df_render_set_p010_textures_enabled(true);
		const df_av_frame* shown_frame = first_presented_picture(path);
		const dd_image_view shown =
			shown_frame != NULL ? df_av_frame_image_view(shown_frame) : (dd_image_view){0};
		(void)snprintf(msg, sizeof msg, "%s reaches the texture mapped, as BGRA, though YUV textures are allowed",
		               e->name);
		df_expect_bool_eq(t, true, shown.pixels != NULL && shown.format == DD_PIXEL_BGRX8, msg, __FILE__, __LINE__);

		if (packed != NULL)
		{
			int32_t packed_rgb[3];
			image_centre_rgb(packed, packed_rgb);
			(void)snprintf(msg, sizeof msg, "%s BGRA shows reference white %s (%d, %d, %d)", e->name, e->shown,
			               packed_rgb[0], packed_rgb[1], packed_rgb[2]);
			df_expect_bool_eq(t, true, rgb_at_level(packed_rgb, e->lowest, e->highest), msg, __FILE__, __LINE__);
		}
		if (shown.format == DD_PIXEL_BGRX8)
		{
			const df_image* shown_surface = df_av_frame_surface(shown_frame);
			int32_t shown_rgb[3];
			image_centre_rgb(shown_surface, shown_rgb);
			(void)snprintf(msg, sizeof msg, "%s texture shows reference white %s (%d, %d, %d)", e->name, e->shown,
			               shown_rgb[0], shown_rgb[1], shown_rgb[2]);
			df_expect_bool_eq(t, true, rgb_at_level(shown_rgb, e->lowest, e->highest), msg, __FILE__, __LINE__);
		}

		if (packed_frame != NULL)
		{
			df_av_frame_release(packed_frame);
		}
		if (shown_frame != NULL)
		{
			df_av_frame_release(shown_frame);
		}
	}

	df_setting()->use_yuv = yuv_before;
	df_connect_yuv_latch();
	df_render_set_p010_textures_enabled(p010_before);
}

// The index thumbnail takes the first picture the decoder gives. A decoder that reorders frames holds
// the only picture of a one-frame clip until it is drained, so stopping at the end of the stream
// left that clip with no thumbnail at all.
static void should_thumbnail_a_clip_whose_only_picture_comes_at_the_end(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_excluded1_path(df_cs("single-frame.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true,
	                       decoder != NULL && df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "one-picture clip opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(decoder);
		return;
	}
	df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);

	df_image* thumbnail = NULL;
	df_expect_bool_eq(
		t, true,
		df_av_format_decoder_extract_thumbnail(decoder, &thumbnail, (ld_size){64, 64}, 0.0, 100.0, false, 0.0, NULL, 0),
		"thumbnail decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(thumbnail), "with pixels", __FILE__, __LINE__);
	if (thumbnail != NULL)
	{
		df_image_release(thumbnail);
	}
	df_av_format_decoder_destroy(decoder);
}

static int32_t count_stream_packets(df_av_format_decoder* decoder, int32_t stream)
{
	int32_t count = 0;
	for (int32_t i = 0; i < 200; ++i)
	{
		const df_av_packet* packet = df_av_format_decoder_read_packet(decoder);
		if (packet == NULL)
		{
			break;
		}
		const bool eof = df_av_packet_is_eof(packet);
		if (!eof && df_av_packet_stream_index(packet) == stream)
		{
			count += 1;
		}
		df_av_packet_release(packet);
		if (eof)
		{
			break;
		}
	}
	return count;
}

// A stream nothing decodes is discarded, so the demuxer never hands its packets back: a picture-only
// decoder does not read the soundtrack, and an audio walk does not read the picture.
static void should_not_read_streams_nothing_decodes(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* video_only = df_av_format_decoder_create();
	if (!df_expect_bool_eq(
			t, true, video_only != NULL && df_av_format_decoder_open_path(video_only, path, DF_MEDIA_INTENT_THUMBNAIL),
			"fixture opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(video_only);
		return;
	}
	df_av_format_decoder_init_streams(video_only, -1, -1, false, true, false);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_format_decoder_info(video_only, &info);
	int32_t audio_stream_idx = -1;
	for (size_t i = 0; i < info.streams.count; ++i)
	{
		const df_av_stream_info* s = (const df_av_stream_info*)df_array_at(&info.streams, i);
		if (s->type == DF_AV_STREAM_AUDIO)
		{
			audio_stream_idx = s->index;
			break;
		}
	}
	df_expect_bool_eq(t, true, audio_stream_idx >= 0, "fixture carries a soundtrack", __FILE__, __LINE__);
	df_av_media_info_free(&info);
	df_av_format_decoder_destroy(video_only);

	df_av_format_decoder* with_sound = df_av_format_decoder_create();
	df_expect_bool_eq(
		t, true, with_sound != NULL && df_av_format_decoder_open_path(with_sound, path, DF_MEDIA_INTENT_PLAYBACK),
		"fixture opened with its soundtrack", __FILE__, __LINE__);
	int32_t audio_packets_decoded = 0;
	if (with_sound != NULL)
	{
		df_av_format_decoder_init_streams(with_sound, -1, -1, false, false, false);
		audio_packets_decoded = count_stream_packets(with_sound, audio_stream_idx);
		df_av_format_decoder_destroy(with_sound);
	}

	df_av_format_decoder* picture_only = df_av_format_decoder_create();
	df_expect_bool_eq(
		t, true, picture_only != NULL && df_av_format_decoder_open_path(picture_only, path, DF_MEDIA_INTENT_THUMBNAIL),
		"fixture reopened for its picture", __FILE__, __LINE__);
	if (picture_only != NULL)
	{
		df_av_format_decoder_init_streams(picture_only, -1, -1, false, true, false);
		df_expect_bool_eq(t, true, count_stream_packets(picture_only, df_av_format_decoder_video_stream_id(picture_only)) > 0,
		                  "the picture is read", __FILE__, __LINE__);
		df_av_format_decoder_destroy(picture_only);
	}

	df_av_format_decoder* picture_only_again = df_av_format_decoder_create();
	df_expect_bool_eq(
		t, true,
		picture_only_again != NULL &&
			df_av_format_decoder_open_path(picture_only_again, path, DF_MEDIA_INTENT_THUMBNAIL),
		"and opened once more", __FILE__, __LINE__);
	if (picture_only_again != NULL)
	{
		df_av_format_decoder_init_streams(picture_only_again, -1, -1, false, true, false);
		const int32_t audio_packets_discarded = count_stream_packets(picture_only_again, audio_stream_idx);
		char msg[160];
		(void)snprintf(msg, sizeof msg, "the soundtrack beside it is not (%d audio packets against %d)",
		               audio_packets_discarded, audio_packets_decoded);
		df_expect_bool_eq(t, true, audio_packets_discarded * 10 < audio_packets_decoded, msg, __FILE__, __LINE__);
		df_av_format_decoder_destroy(picture_only_again);
	}

	df_av_format_decoder* both = df_av_format_decoder_create();
	df_expect_bool_eq(t, true, both != NULL && df_av_format_decoder_open_path(both, path, DF_MEDIA_INTENT_PLAYBACK),
	                  "fixture reopened", __FILE__, __LINE__);
	if (both != NULL)
	{
		df_av_format_decoder_init_streams(both, -1, -1, false, false, false);
		df_expect_bool_eq(t, true,
		                  df_av_format_decoder_has_audio(both) && df_av_format_decoder_has_video(both),
		                  "both streams decoded", __FILE__, __LINE__);
		df_array peaks;
		df_array_init(&peaks, sizeof(uint8_t));
		df_av_format_decoder_extract_audio_peaks(both, 64, NULL, 0, &peaks);
		df_expect_bool_eq(t, false, peaks.count == 0, "an audio walk still measures the soundtrack", __FILE__,
		                  __LINE__);
		df_array_free(&peaks);

		df_expect_bool_eq(t, true, df_av_format_decoder_seek(both, 0.0), "rewound after the walk", __FILE__, __LINE__);

		bool picture_after_walk = false;
		const int32_t vid_id = df_av_format_decoder_video_stream_id(both);
		for (int32_t i = 0; i < 400 && !picture_after_walk; ++i)
		{
			const df_av_packet* packet = df_av_format_decoder_read_packet(both);
			if (packet == NULL)
			{
				break;
			}
			const bool eof = df_av_packet_is_eof(packet);
			if (!eof && df_av_packet_stream_index(packet) == vid_id)
			{
				picture_after_walk = true;
			}
			df_av_packet_release(packet);
			if (eof)
			{
				break;
			}
		}

		df_expect_bool_eq(t, true, picture_after_walk, "and leaves the picture readable once it is done", __FILE__,
		                  __LINE__);
		df_av_format_decoder_destroy(both);
	}
}

// A drag posts a seek for every step it lands on, and the read thread makes only the latest of those still
// waiting. Each costs a demuxer seek and a decoder flush, so on slow media working through the stale ones in
// turn left the picture trailing the pointer.
static void should_make_only_the_latest_of_the_waiting_seeks(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_player* player = df_make_test_player();
	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, player != NULL && ses != NULL))
	{
		if (ses != NULL)
		{
			df_av_session_release(ses);
		}
		if (player != NULL)
		{
			df_av_player_destroy(player);
		}
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, false, -1, -1, false, false, false, false,
	                       NULL, NULL, NULL),
		"the video opens", __FILE__, __LINE__);

	const int32_t before = df_av_session_seek_generation(ses);
	df_av_player_seek(player, ses, 1.0, false);
	df_av_player_seek(player, ses, 2.0, false);
	df_av_player_seek(player, ses, 3.0, false);
	df_expect_bool_eq(t, true, df_av_player_run_queued_commands(player), "the read thread's queue runs", __FILE__,
	                  __LINE__);

	df_expect_i32_eq(t, before + 1, df_av_session_seek_generation(ses), "one seek is made", __FILE__, __LINE__);
	df_expect_f64_eq(t, 3.0, df_av_session_pos(ses, df_av_now()), "to where the pointer stopped", __FILE__, __LINE__);

	df_av_player_seek(player, ses, 1.0, false);
	df_expect_bool_eq(t, true, df_av_player_run_queued_commands(player), "and a seek on its own", __FILE__, __LINE__);
	df_expect_i32_eq(t, before + 2, df_av_session_seek_generation(ses), "is made as before", __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
	df_av_player_destroy(player);
}

static void unreachable_ui_invalidate(void* ctx, uint32_t invalid)
{
	(void)ctx;
	(void)invalid;
}

/* Counts each reach for the UI thread, then delivers there as the host must. */
static void unreachable_ui_post(void* ctx, df_ui_parcel* parcel, df_ui_parcel_fn* fn)
{
	++*(int32_t*)ctx;
	fn(parcel);
}

static void count_close(void* ctx)
{
	++*(int32_t*)ctx;
}

// Before a rename, delete or save, the UI thread closes the video it shows and waits for the close, so the close
// cannot report back through the UI thread's mailbox: a close reporting there froze the window for the whole wait.
// It reports where it runs, and once, whether it runs or is dropped.
static void should_signal_a_close_without_the_ui_thread(dd_test* t)
{
	int32_t ui_reached = 0;
	df_av_host host;
	host.invalidate_view = unreachable_ui_invalidate;
	host.post_ui = unreachable_ui_post;
	host.ctx = &ui_reached;
	df_av_player* player = df_av_player_create(host, NULL, NULL);
	if (!DD_EXPECT(t, player != NULL))
	{
		return;
	}

	int32_t closed = 0;
	df_av_player_close(player, NULL, count_close, &closed);
	df_expect_bool_eq(t, true, df_av_player_run_queued_commands(player), "the read thread's queue runs", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1, closed, "the close reports once, where it runs", __FILE__, __LINE__);

	df_av_player_close(player, NULL, count_close, &closed);
	df_av_player_destroy(player);
	df_expect_i32_eq(t, 2, closed, "a close the player drops still reports", __FILE__, __LINE__);

	df_av_player_close(NULL, NULL, count_close, &closed);
	df_expect_i32_eq(t, 3, closed, "as does a close with no player", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, ui_reached, "and none reaches for the UI thread", __FILE__, __LINE__);
}

typedef struct heard_open
{
	int32_t calls;
	df_av_session* ses; /* retained, the last heard */
} heard_open;

static void hear_open(void* ctx, df_av_session* ses)
{
	heard_open* h = (heard_open*)ctx;
	++h->calls;
	if (h->ses != NULL)
	{
		df_av_session_release(h->ses);
	}
	(void)df_av_session_retain(ses);
	h->ses = ses;
}

typedef struct heard_capture
{
	int32_t calls;
	int32_t empty;
} heard_capture;

static void hear_capture(void* ctx, const df_file_load_result* lr)
{
	heard_capture* h = (heard_capture*)ctx;
	++h->calls;
	if (lr != NULL && df_file_load_result_is_empty(lr))
	{
		++h->empty;
	}
}

// The read thread hands an open's session and a capture's frame to the UI thread, and the callback waiting there is
// all that knows of them: the display waiting for its video, a clip waiting to be adopted, a context to free. When
// the UI thread's mailbox refused the post they were lost - the session and the context leaked, and the display
// waited for good. They wait instead, and arrive on the next turn of the UI thread.
static void should_bring_an_open_back_though_the_ui_mailbox_refuses_it(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_host host;
	host.invalidate_view = unreachable_ui_invalidate;
	host.post_ui = NULL; /* the application's: the UI thread's mailbox */
	host.ctx = NULL;
	df_av_player* player = df_av_player_create(host, NULL, NULL);
	if (!DD_EXPECT(t, player != NULL))
	{
		return;
	}

	heard_open opened = {0};
	heard_capture captured = {0};
	df_async_refuse_ui_for_tests(true);
	df_av_player_open_detached(player, path, df_files_file_type_from_name(path), 0.0, false, hear_open, &opened, NULL,
	                           NULL);
	df_av_player_capture(player, NULL, hear_capture, &captured);
	df_expect_bool_eq(t, true, df_av_player_run_queued_commands(player), "the read thread's queue runs", __FILE__,
	                  __LINE__);
	df_async_refuse_ui_for_tests(false);
	df_expect_i32_eq(t, 0, opened.calls + captured.calls, "the refused callbacks have not run", __FILE__, __LINE__);

	df_expect_i32_eq(t, 2, (int32_t)df_ui_deliver_parked(), "they wait for the UI thread", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, opened.calls, "where the open's runs once", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, opened.ses != NULL, "with the session the read thread opened", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, captured.calls, "and the capture's runs once", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, captured.empty, "with nothing captured, there being no session", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)df_ui_deliver_parked(), "and nothing is left waiting", __FILE__, __LINE__);

	if (opened.ses != NULL)
	{
		df_av_session_close(opened.ses, false);
		df_av_session_release(opened.ses);
	}
	df_av_player_destroy(player);
}

// A caller frees the context it gives an open or a capture in its callback, and a display waits for its open's to
// hear whether there is a video: an open or a capture with no player, an open on a slot the player does not have, and
// a capture the player dropped never called back, so the context leaked and the display waited for good.
static void should_answer_every_open_and_capture_once(dd_test* t)
{
	heard_open opened = {0};
	heard_capture captured = {0};

	df_av_player_open(NULL, NULL, false, -1, -1, false, false, hear_open, &opened, NULL, NULL, NULL, false, 0.0);
	df_av_player_open_detached(NULL, df_cs("x.mp4"), NULL, 0.0, false, hear_open, &opened, NULL, NULL);
	df_av_player_open_frames(NULL, 0, df_cs("x.mp4"), NULL, 0.0, hear_open, &opened);
	df_expect_i32_eq(t, 3, opened.calls, "each open with no player hears at once", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, opened.ses == NULL, "that it has no session", __FILE__, __LINE__);

	df_av_player_capture(NULL, NULL, hear_capture, &captured);
	df_expect_i32_eq(t, 1, captured.calls, "a capture with no player hears at once", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, captured.empty, "that nothing was captured", __FILE__, __LINE__);

	df_av_player* player = df_make_test_player();
	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (DD_EXPECT(t, player != NULL && ses != NULL))
	{
		df_av_player_open_frames(player, DF_AV_MAX_FRAME_SESSIONS, df_cs("x.mp4"), NULL, 0.0, hear_open, &opened);
		df_expect_i32_eq(t, 4, opened.calls, "an open on a slot the player lacks hears at once", __FILE__, __LINE__);

		df_av_player_capture(player, ses, hear_capture, &captured);
		df_av_player_open_detached(player, df_cs("x.mp4"), NULL, 0.0, false, hear_open, &opened, NULL, NULL);
		df_expect_i32_eq(t, 4 + 1, opened.calls + captured.calls, "queued, they wait for the read thread", __FILE__,
		                 __LINE__);
		df_av_player_destroy(player);
		player = NULL;
		df_expect_i32_eq(t, 5, opened.calls, "a dropped open hears", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, opened.ses == NULL, "that it has no session", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2, captured.calls, "and a dropped capture hears", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2, captured.empty, "that nothing was captured", __FILE__, __LINE__);
	}
	if (ses != NULL)
	{
		df_av_session_release(ses);
	}
	if (player != NULL)
	{
		df_av_player_destroy(player);
	}
}

// MEDIA-004 - a scrub drag can report the same whole-second target repeatedly after the previous
// seek has settled, and a trim handle moves its target a frame at a time. Near scrub targets merge
// into the request already made -- merging retargets the presenter rather than dropping the target --
// while the same target remains seekable after playback has resumed.
static void should_coalesce_repeated_scrub_seeks(dd_test* t)
{
	df_expect_bool_eq(t, true, df_should_coalesce_seek_request(3.0, 3.0, true, false, true, false),
	                  "pending duplicate seeks still coalesce", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_coalesce_seek_request(3.0, 3.0, true, false, true, true),
	                  "forced recovery seeks are not coalesced as pending duplicates", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_coalesce_seek_request(3.0, 3.0, false, true, true, false),
	                  "settled scrub-to-scrub duplicate seeks coalesce", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_coalesce_seek_request(3.0, 3.0, false, false, false, false),
	                  "completed playback seeks to the same historical target remain real seeks", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_coalesce_seek_request(3.0, 3.0 + 1.0 / 25.0, false, true, true, false),
	                  "a frame-granular scrub step retargets the presenter instead of restarting the decoder", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_should_coalesce_seek_request(3.0, 3.2, false, true, true, false),
	                  "different scrub targets remain real seeks", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_coalesce_seek_request(0.05, 0.0, true, true, true, false),
	                  "a target at the very start is always sought", __FILE__, __LINE__);
}

// Merging a scrub seek moves only the target, so a target behind the frame the presenter already
// reached needs one real seek -- and only one, or a target before the first key frame would re-seek
// on every present.
static void should_correct_a_settled_frame_only_when_it_is_past_the_target(dd_test* t)
{
	const double interval = 1.0 / 25.0;

	df_expect_bool_eq(t, true, df_should_correct_settled_seek(true, true, 3.0, 2.92, interval, -1.0),
	                  "a frame two frames past the target needs a real seek", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_correct_settled_seek(true, true, 3.0, 2.99, interval, -1.0),
	                  "a frame within half a frame of the target is the nearest one", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_correct_settled_seek(true, true, 2.80, 2.92, interval, -1.0),
	                  "a frame short of the target is still being walked forward", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_correct_settled_seek(true, true, 3.0, 2.92, interval, 2.92),
	                  "a target already corrected once is not sought again", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_correct_settled_seek(false, true, 3.0, 2.92, interval, -1.0),
	                  "playback keeps its own clock rather than restarting the decoder", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_correct_settled_seek(true, false, 3.0, 2.92, interval, -1.0),
	                  "nothing is judged before this generation has produced a frame", __FILE__, __LINE__);
}

static double settle_scrub_session(df_av_session* ses, double* now)
{
	double last = -1.0;
	int32_t stable = 0;

	for (int32_t i = 0; i < 400 && stable < 25; ++i)
	{
		(void)df_av_session_process_pending_forced_seek(ses);
		df_av_session_process_io(ses, no_wake, NULL, no_wake, NULL);
		(void)df_av_session_process_video(ses, no_wake, NULL, INT32_MAX);
		*now += 0.02;
		(void)df_av_session_update_for_present(ses, *now, NULL);

		const double cur = df_av_session_time(ses);
		stable = df_av_equiv(cur, last) ? stable + 1 : 0;
		last = cur;
	}

	return df_av_session_time(ses);
}

// A trim handle dragged with the movie stopped issues frame-sized scrub seeks, often while the
// previous one is still decoding. The last one must land on its own frame, whichever side of the
// earlier target it falls -- and a step forward must not restart the decoder to get there.
static void should_land_merged_scrub_seeks_on_their_own_frame(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("gizmo.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_session* ses = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		return;
	}
	df_expect_bool_eq(
		t, true,
		df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, false, -1, -1, false, false, false, true, NULL,
	                       NULL, NULL),
		"session opened video only, as a Movie preview is", __FILE__, __LINE__);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_session_info(ses, &info);
	const double rate = info.video_frame_rate;
	df_av_media_info_free(&info);
	df_expect_bool_eq(t, true, rate > 0.0, "fixture declares a frame rate", __FILE__, __LINE__);
	const double half_frame = 0.5 / rate;

	double now = df_av_now();

	const double first = 3.0;
	const double behind = first - 2.0 / rate;
	df_av_session_seek(ses, first, true, false);
	df_av_session_seek(ses, behind, true, false);

	char msg[160];
	const double merged_landing = settle_scrub_session(ses, &now);
	(void)snprintf(msg, sizeof msg, "a seek merged while the first decoded lands on its own frame (wanted %.3f, got %.3f)",
	               behind, merged_landing);
	df_expect_bool_eq(t, true, fabs(merged_landing - behind) <= half_frame, msg, __FILE__, __LINE__);

	const double ahead = behind + 2.0 / rate;
	const int32_t generation_before_step = df_av_session_seek_generation(ses);
	df_av_session_seek(ses, ahead, true, false);

	const double forward_landing = settle_scrub_session(ses, &now);
	(void)snprintf(msg, sizeof msg, "a settled step forward lands on its frame (wanted %.3f, got %.3f)", ahead,
	               forward_landing);
	df_expect_bool_eq(t, true, fabs(forward_landing - ahead) <= half_frame, msg, __FILE__, __LINE__);
	df_expect_i32_eq(t, generation_before_step, df_av_session_seek_generation(ses),
	                 "and takes it from frames already decoded, without restarting the decoder", __FILE__, __LINE__);

	const double back = ahead - 2.0 / rate;
	df_av_session_seek(ses, back, true, false);

	const double backward_landing = settle_scrub_session(ses, &now);
	(void)snprintf(msg, sizeof msg, "a settled step back lands on its frame (wanted %.3f, got %.3f)", back,
	               backward_landing);
	df_expect_bool_eq(t, true, fabs(backward_landing - back) <= half_frame, msg, __FILE__, __LINE__);
	df_expect_i32_eq(t, generation_before_step + 1, df_av_session_seek_generation(ses),
	                 "with exactly one decoder restart to reach frames already passed", __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);
}

// MEDIA-011 - stale generation frames can be nearer to a seek target than the current queued frame,
// but they belong to the position the user already left and cannot participate in settling.
static void should_reject_stale_video_generations_while_settling(dd_test* t)
{
	const int32_t current_generation = 4;
	const int32_t stale_generation = current_generation - 1;
	const double wanted = 3.0;
	const double current_displayed = 2.0;
	const double stale_front = 3.0;
	const double current_front = 3.2;

	df_expect_bool_eq(t, true, fabs(stale_front - wanted) < fabs(current_front - wanted),
	                  "the stale frame is the tempting nearest candidate", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_VIDEO_QUEUE_DISCARD,
	                 (int32_t)df_classify_video_queue_front(stale_generation, current_generation, false),
	                 "stale normal frames are discarded before front-time comparison", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_VIDEO_QUEUE_DISCARD,
	                 (int32_t)df_classify_video_queue_front(stale_generation, current_generation, true),
	                 "stale EOF markers do not settle the current seek", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_VIDEO_QUEUE_PRESENT,
	                 (int32_t)df_classify_video_queue_front(current_generation, current_generation, false),
	                 "current normal frames may settle the seek", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_VIDEO_QUEUE_MARK_EOF,
	                 (int32_t)df_classify_video_queue_front(current_generation, current_generation, true),
	                 "only current EOF marks the stream end", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabs(current_displayed - wanted) > fabs(current_front - wanted),
	                  "after discarding stale frames the current generation advances settling", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_finish_video_settle(false, false, 40.0, wanted, false),
	                  "stale displayed frames cannot finish a newer backward seek", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_finish_video_settle(true, false, current_front, wanted, false),
	                  "a current-generation candidate beyond the target can finish settling", __FILE__, __LINE__);
}

/* ---- Hover preview tests ------------------------------------------------------------------------------------- */

// The scrubber tooltip and the hovered item thumbnail both scrub through a video by asking the
// preview decoder - a second FFmpeg instance, separate from playback - for the frame nearest a
// position. Each position must answer with its own frame; a decoder that returns the same key
// frame everywhere looks exactly like a preview that has stopped working.
static void should_preview_video_frames_at_hover_positions(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_media_preview_state preview;
	df_media_preview_state_init(&preview);
	df_expect_bool_eq(t, true, df_media_preview_state_open1(&preview, path), "preview decoder opened", __FILE__,
	                  __LINE__);

	const double duration =
		df_av_format_decoder_end_time(preview.decoder1) - df_av_format_decoder_start_time(preview.decoder1);
	df_expect_bool_eq(t, true, duration > 1.0, "the clip is long enough to scrub", __FILE__, __LINE__);

	double previous_time = -1.0;
	const int32_t positions[3] = {10, 45, 80};

	for (size_t pi = 0; pi < 3; ++pi)
	{
		const int32_t pos = positions[pi];
		df_image* surface = NULL;
		char msg[160];
		(void)snprintf(msg, sizeof msg, "seek preview decoded at %d%%", pos);
		df_expect_bool_eq(t, true,
		                  df_av_format_decoder_extract_seek_frame(preview.decoder1, &surface, (ld_size){256, 256},
		                                                          (double)pos, 100.0, NULL, 0),
		                  msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "seek preview surface at %d%%", pos);
		df_expect_bool_eq(t, true, image_is_valid(surface), msg, __FILE__, __LINE__);

		if (surface != NULL)
		{
			const double st = image_time(surface);
			const double expected = duration * (double)pos / 100.0;
			(void)snprintf(msg, sizeof msg, "preview at %d%% lands near %.2fs, not %.2fs", pos, expected, st);
			df_expect_bool_eq(t, true, fabs(st - expected) < 2.0, msg, __FILE__, __LINE__);
			(void)snprintf(msg, sizeof msg, "preview at %d%% is later than the one before it", pos);
			df_expect_bool_eq(t, true, st > previous_time, msg, __FILE__, __LINE__);
			previous_time = st;
			df_image_release(surface);
		}
	}

	df_image* thumbnail = NULL;
	df_expect_bool_eq(
		t, true,
		df_av_format_decoder_extract_thumbnail(preview.decoder1, &thumbnail, (ld_size){256, 256}, 1.0, 100.0, true, 0.0,
	                                           NULL, 0),
		"hover thumbnail decoded from the reused decoder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(thumbnail), "hover thumbnail surface", __FILE__, __LINE__);
	if (thumbnail != NULL)
	{
		char msg[160];
		(void)snprintf(msg, sizeof msg, "a backward hover rewinds the reused decoder (%.2fs, was %.2fs)",
		               image_time(thumbnail), previous_time);
		df_expect_bool_eq(t, true, image_time(thumbnail) < previous_time, msg, __FILE__, __LINE__);
		df_image_release(thumbnail);
	}

	df_media_preview_state_close(&preview);
	df_media_preview_state_free(&preview);
}

// A hover queues a preview for every pixel the pointer moves, so the decoder behind them has to
// survive the sequence: reopening the container costs a probe that decodes frames of its own, far
// more than the preview itself. It is also what makes an abandoned walk safe to retry.
static void should_reuse_the_preview_decoder_across_hovers(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_media_preview_state preview;
	df_media_preview_state_init(&preview);
	df_expect_bool_eq(t, true, df_media_preview_state_open1(&preview, path), "preview decoder opened", __FILE__,
	                  __LINE__);

	const df_av_format_decoder* first = preview.decoder1;
	const int32_t positions[5] = {10, 20, 30, 20, 10};

	for (size_t pi = 0; pi < 5; ++pi)
	{
		const int32_t pos = positions[pi];
		char msg[160];
		(void)snprintf(msg, sizeof msg, "preview decoder available at %d%%", pos);
		df_expect_bool_eq(t, true, df_media_preview_state_open1(&preview, path), msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "hover at %d%% reused the open decoder rather than reopening", pos);
		df_expect_bool_eq(t, true, first == preview.decoder1, msg, __FILE__, __LINE__);

		df_image* surface = NULL;
		(void)snprintf(msg, sizeof msg, "preview decoded at %d%%", pos);
		df_expect_bool_eq(t, true,
		                  df_av_format_decoder_extract_seek_frame(preview.decoder1, &surface, (ld_size){256, 256},
		                                                          (double)pos, 100.0, NULL, 0),
		                  msg, __FILE__, __LINE__);
		if (surface != NULL)
		{
			df_image_release(surface);
		}
	}

	// A newer hover is already waiting, so the walk toward the exact frame stops at the nearest
	// frame it has reached instead of finishing a result nobody will see.
	df_cancel superseded = {1};
	preview.superseded = &superseded;
	preview.superseded_gen = 0;

	df_image* abandoned = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_seek_frame(preview.decoder1, &abandoned, (ld_size){256, 256}, 60.0,
	                                                          100.0, preview.superseded, preview.superseded_gen),
	                  "an abandoned walk still answers with the frame it reached", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, image_is_valid(abandoned), "abandoned preview surface", __FILE__, __LINE__);
	if (abandoned != NULL)
	{
		df_image_release(abandoned);
	}

	df_media_preview_state_close(&preview);
	df_media_preview_state_free(&preview);
}

// A hovered thumbnail says what the video contains, not where in it the pointer sits, so it accepts
// any frame within a fraction of the duration. That slack is the whole point: the key frame the
// seek already landed on qualifies, so the walk stops there instead of decoding the rest of the GOP.
static void should_allow_tolerance_for_hover_thumbnails(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true, dec != NULL && df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "decoder opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, true, true);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(dec), "indy.mp4 has video", __FILE__, __LINE__);

	const double duration = df_av_format_decoder_end_time(dec) - df_av_format_decoder_start_time(dec);
	const double pos = 10.0;
	const double wanted = duration * pos / 100.0;

	df_image* key_frame = NULL;
	df_expect_bool_eq(
		t, true,
		df_av_format_decoder_extract_thumbnail(dec, &key_frame, (ld_size){256, 256}, pos, 100.0, false, 0.0, NULL, 0),
		"key frame decoded", __FILE__, __LINE__);

	df_image* exact = NULL;
	df_expect_bool_eq(
		t, true,
		df_av_format_decoder_extract_thumbnail(dec, &exact, (ld_size){256, 256}, pos, 100.0, true, 0.0, NULL, 0),
		"exact frame decoded", __FILE__, __LINE__);

	df_image* toleranced = NULL;
	df_expect_bool_eq(
		t, true,
		df_av_format_decoder_extract_thumbnail(dec, &toleranced, (ld_size){256, 256}, pos, 100.0, true, 0.02, NULL, 0),
		"toleranced frame decoded", __FILE__, __LINE__);

	if (key_frame != NULL && exact != NULL && toleranced != NULL)
	{
		df_expect_bool_eq(t, true, image_time(exact) > image_time(key_frame),
		                  "the exact frame is a walk past the key frame", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(image_time(key_frame) - wanted) <= duration * 0.02,
		                  "the key frame is inside the tolerance this test asks for", __FILE__, __LINE__);

		char msg[160];
		(void)snprintf(msg, sizeof msg, "the walk stopped at the key frame (%.2fs, key %.2fs, exact %.2fs)",
		               image_time(toleranced), image_time(key_frame), image_time(exact));
		df_expect_bool_eq(t, true, df_av_equiv(image_time(toleranced), image_time(key_frame)), msg, __FILE__, __LINE__);
	}

	if (key_frame != NULL)
	{
		df_image_release(key_frame);
	}
	if (exact != NULL)
	{
		df_image_release(exact);
	}
	if (toleranced != NULL)
	{
		df_image_release(toleranced);
	}
	df_av_format_decoder_close(dec);
	df_av_format_decoder_destroy(dec);
}

typedef struct key_frame_read_ctx
{
	df_av_format_decoder* reader;
	df_array* frames; /* df_av_key_frame */
} key_frame_read_ctx;

static bool read_key_frame_slice_cb(void* raw, double from_seconds, double* out_time)
{
	key_frame_read_ctx* ctx = (key_frame_read_ctx*)raw;
	df_av_key_frame kf;
	df_av_key_frame_init(&kf);
	if (!df_av_format_decoder_read_key_frame(ctx->reader, from_seconds, true, &kf))
	{
		return false;
	}
	*out_time = kf.time;
	df_av_key_frame* slot = (df_av_key_frame*)df_array_push(ctx->frames);
	if (slot != NULL)
	{
		*slot = kf;
	}
	else
	{
		df_av_key_frame_free(&kf);
	}
	return true;
}

typedef struct key_frame_decode_ctx
{
	const df_av_key_frame_codec* codec;
	const df_array* frames;
	df_image** decoded;
} key_frame_decode_ctx;

static void decode_key_frames_worker(void* raw)
{
	key_frame_decode_ctx* ctx = (key_frame_decode_ctx*)raw;
	for (size_t i = ctx->frames->count; i-- > 0;)
	{
		const df_av_key_frame* kf = (const df_av_key_frame*)df_array_at(ctx->frames, i);
		ctx->decoded[i] = df_av_decode_key_frame(ctx->codec, kf, (ld_size){320, 320});
	}
}

// docs/faces.md#33-videos: face search reads a video's key frames on one thread and decodes each alone on another,
// and a key frame so decoded is the frame playback shows at its time.
static void should_read_and_decode_a_videos_key_frames_alone(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = test_file_path(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* reader = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true,
	                       reader != NULL && df_av_format_decoder_open_path(reader, path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "indy.mp4 opens", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(reader);
		return;
	}
	df_av_format_decoder_init_streams(reader, -1, -1, false, true, false);
	const df_av_key_frame_codec* codec = df_av_format_decoder_key_frame_codec(reader);
	df_expect_bool_eq(t, true, codec != NULL, "with a codec its key frames decode by", __FILE__, __LINE__);

	df_array frames;
	df_array_init(&frames, sizeof(df_av_key_frame));
	key_frame_read_ctx rctx = {reader, &frames};
	const int32_t read = df_faces_read_video_slices(
		df_av_format_decoder_end_time(reader) - df_av_format_decoder_start_time(reader), read_key_frame_slice_cb, &rctx,
		DF_FACES_VIDEO_SLICES);
	df_expect_i32_eq(t, 14, read, "fewer key frames than parts: every one is read", __FILE__, __LINE__);

	if (frames.count > 0 && codec != NULL)
	{
		const df_av_key_frame* first_kf = (const df_av_key_frame*)df_array_at(&frames, 0);
		bool rising = first_kf->time < 0.5;
		for (size_t i = 1; i < frames.count; ++i)
		{
			const df_av_key_frame* prev = (const df_av_key_frame*)df_array_at(&frames, i - 1);
			const df_av_key_frame* cur = (const df_av_key_frame*)df_array_at(&frames, i);
			rising = rising && cur->time > prev->time;
		}
		df_expect_bool_eq(t, true, rising, "from its start, in order", __FILE__, __LINE__);

		bool all_non_empty = true;
		for (size_t i = 0; i < frames.count; ++i)
		{
			const df_av_key_frame* cur = (const df_av_key_frame*)df_array_at(&frames, i);
			if (df_av_key_frame_bytes(cur) == 0)
			{
				all_non_empty = false;
				break;
			}
		}
		df_expect_bool_eq(t, true, all_non_empty, "each read whole", __FILE__, __LINE__);

		df_image** decoded = (df_image**)dd_alloc(df_alloc(), frames.count * sizeof(df_image*));
		if (decoded != NULL)
		{
			memset(decoded, 0, frames.count * sizeof(df_image*));

			sys_mutex tally_mutex;
			memset(&tally_mutex, 0, sizeof tally_mutex);
			t->tally.lock = tally_lock_cb;
			t->tally.unlock = tally_unlock_cb;
			t->tally.lock_ctx = &tally_mutex;

			key_frame_decode_ctx dctx = {codec, &frames, decoded};
			sys_thread worker;
			memset(&worker, 0, sizeof worker);
			if (sys_thread_start(&worker, decode_key_frames_worker, &dctx, NULL) == DD_OK)
			{
				sys_thread_join(&worker);
			}

			t->tally.lock = NULL;
			t->tally.unlock = NULL;
			t->tally.lock_ctx = NULL;

			bool fitted = true;
			for (size_t i = 0; i < frames.count; ++i)
			{
				const df_image* s = decoded[i];
				const df_av_key_frame* kf = (const df_av_key_frame*)df_array_at(&frames, i);
				fitted = fitted && image_is_valid(s) &&
				         df_max_i32(s->pixels.width, s->pixels.height) == 320 && df_av_equiv(image_time(s), kf->time);
			}
			df_expect_bool_eq(t, true, fitted, "every key frame decodes alone, fitted, at its time", __FILE__,
			                  __LINE__);

			const size_t mid = frames.count / 2;
			const df_av_key_frame* key = (const df_av_key_frame*)df_array_at(&frames, mid);
			const df_image* alone = decoded[mid];
			df_av_format_decoder* player = df_av_format_decoder_create();
			df_expect_bool_eq(
				t, true,
				player != NULL && df_av_format_decoder_open_path(player, path, DF_MEDIA_INTENT_THUMBNAIL),
				"opened again to play", __FILE__, __LINE__);
			if (player != NULL && alone != NULL)
			{
				df_av_format_decoder_init_streams(player, -1, -1, false, true, false);
				df_image* shown = NULL;
				df_expect_bool_eq(
					t, true,
					df_av_format_decoder_extract_frame_at(player, &shown, (ld_size){320, 320}, key->time, 0.0, NULL, 0),
					"playback shows the frame", __FILE__, __LINE__);
				if (shown != NULL)
				{
					df_expect_near(t, key->time, image_time(shown), 0.001, "at the key frame's time", __FILE__,
					               __LINE__);
					df_expect_bool_eq(
						t, true,
						shown->pixels.width == alone->pixels.width && shown->pixels.height == alone->pixels.height,
						"at the same size", __FILE__, __LINE__);

					double difference = 0.0;
					const int32_t w = alone->pixels.width;
					const int32_t h = alone->pixels.height;
					for (int32_t y = 0; y < h; ++y)
					{
						const uint8_t* a = alone->pixels.pixels + (size_t)alone->pixels.stride * (size_t)y;
						const uint8_t* b = shown->pixels.pixels + (size_t)shown->pixels.stride * (size_t)y;
						for (int32_t x = 0; x < w * 4; ++x)
						{
							if ((x % 4) != 3)
							{
								difference += (double)abs((int)a[x] - (int)b[x]);
							}
						}
					}
					difference /= (double)w * (double)h * 3.0;
					char msg[128];
					(void)snprintf(msg, sizeof msg, "the same picture, %.2f levels apart", difference);
					df_expect_bool_eq(t, true, difference < 1.0, msg, __FILE__, __LINE__);
					df_image_release(shown);
				}
			}
			if (player != NULL)
			{
				df_av_format_decoder_destroy(player);
			}

			for (size_t i = 0; i < frames.count; ++i)
			{
				if (decoded[i] != NULL)
				{
					df_image_release(decoded[i]);
				}
			}
			dd_free(df_alloc(), decoded, frames.count * sizeof(df_image*));
		}
	}

	if (codec != NULL)
	{
		df_av_key_frame_codec_release(codec);
	}
	for (size_t i = 0; i < frames.count; ++i)
	{
		df_av_key_frame_free((df_av_key_frame*)df_array_at(&frames, i));
	}
	df_array_free(&frames);
	df_av_format_decoder_destroy(reader);
}

/* ---- Session lifetime tests ---------------------------------------------------------------------------------- */

// A reopen queued by detach_file_handles lands on the UI thread long after the teardown that queued
// it. If a second teardown or a navigation has taken the display since, publishing would reopen the
// file the caller is renaming, replacing or deleting -- the handle the detach exists to release. The
// generation is what makes that visible to the callback, which then closes rather than publishes.
static void should_reject_superseded_av_session(dd_test* t)
{
	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* d = df_display_state_create(&common);
	if (!DD_EXPECT(t, d != NULL))
	{
		df_common_display_state_free(&common);
		return;
	}

	const uint32_t first = ++d->av_generation;
	df_av_session* opened = df_make_test_session(NULL, NULL, NULL, NULL);
	if (!DD_EXPECT(t, opened != NULL))
	{
		df_display_state_release(d);
		df_common_display_state_free(&common);
		return;
	}

	df_expect_bool_eq(t, true, df_display_state_publish_av_session(d, opened, first), "current generation publishes",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, d->session == opened, "session installed on the display", __FILE__, __LINE__);
	df_av_session_release(opened);

	// A teardown supersedes it and clears the display, exactly as detach_file_handles does.
	const uint32_t second = ++d->av_generation;
	if (d->session != NULL)
	{
		df_av_session_release(d->session);
		d->session = NULL;
	}

	df_av_session* late = df_make_test_session(NULL, NULL, NULL, NULL);
	if (late != NULL)
	{
		df_expect_bool_eq(t, false, df_display_state_publish_av_session(d, late, first),
		                  "superseded generation rejected", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, d->session == NULL, "display left detached, caller owns closing the session",
		                  __FILE__, __LINE__);

		df_expect_bool_eq(t, true, df_display_state_publish_av_session(d, late, second),
		                  "current generation publishes again", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, d->session == late, "newest session installed", __FILE__, __LINE__);
		df_av_session_release(late);
	}

	df_display_state_release(d);
	df_common_display_state_free(&common);
}

static void should_release_a_player_with_an_open_still_queued(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	if (!DD_EXPECT(t, df_test_fixture_browse(fx, df_string_empty())))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	const df_item* item = df_view_state_find_displayed_item_by_name(&fx->state, df_cs("gizmo.mp4"));
	if (df_expect_bool_eq(t, true, item != NULL, "the video is visible", __FILE__, __LINE__))
	{
		df_view_state_select_item(&fx->state, item->key, false, false, false);
		df_view_state_update_selection(&fx->state);
		const df_display_state* display = fx->state.display;
		df_expect_bool_eq(t, true, display != NULL && display->av_generation != 0 && display->session == NULL,
		                  "the display asked for media but the test has not run the read queue", __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
	df_expect_u64_eq(t, 0, t->tally.live_count, "the player's own queue does not keep it alive", __FILE__, __LINE__);
}

static void should_key_video_uploads_by_destination_texture(dd_test* t)
{
	df_av_texture_upload_state state = {0.0, {0, 0}};
	const draw_texture_ref first = {1, 1};
	const draw_texture_ref second = {2, 1};

	df_expect_bool_eq(t, true, df_should_upload_video_frame(&state, first, false, 4.0),
	                  "an empty destination needs the held frame", __FILE__, __LINE__);
	state.time = 4.0;
	state.destination = first;
	df_expect_bool_eq(t, false, df_should_upload_video_frame(&state, first, true, 4.0),
	                  "the same valid destination and frame does not upload twice", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_upload_video_frame(&state, second, false, 4.0),
	                  "a replacement destination needs the same held frame", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_upload_video_frame(&state, first, true, 4.04),
	                  "a newer frame still uploads to the same destination", __FILE__, __LINE__);
}

/* ---- Resume tests -------------------------------------------------------------------------------------------- */

// product.md fixes these three thresholds, and they are the difference between a helpful resume and
// a video that will not start from the beginning. Nothing else defends the numbers.
static void should_resume_only_in_the_middle_of_long_media(dd_test* t)
{
	// A clip at or under ten seconds never resumes, however far in the saved position is.
	df_expect_bool_eq(t, false, df_should_resume_at(0.0, 10.0, 5.0), "ten seconds is not long enough to resume",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_resume_at(0.0, 9.0, 5.0), "a short clip never resumes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_resume_at(0.0, 10.5, 5.0), "just over ten seconds can resume", __FILE__,
	                  __LINE__);

	// Barely started: inside two seconds of the start is a restart, not a resume.
	df_expect_bool_eq(t, false, df_should_resume_at(0.0, 60.0, 0.0), "a zero position is not a resume", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_should_resume_at(0.0, 60.0, 2.0), "exactly two seconds in is still the start",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_resume_at(0.0, 60.0, 2.5), "past two seconds is a resume", __FILE__,
	                  __LINE__);

	// Effectively finished: inside five seconds of the end would resume onto the credits.
	df_expect_bool_eq(t, false, df_should_resume_at(0.0, 60.0, 55.0), "exactly five seconds from the end is the end",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_resume_at(0.0, 60.0, 59.9), "a position at the end is not a resume",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_resume_at(0.0, 60.0, 54.5), "before the last five seconds is a resume",
	                  __FILE__, __LINE__);

	// The window is measured from the stream's own start, not from zero, so a container whose first
	// timestamp is not zero gets the same two-second grace.
	df_expect_bool_eq(t, false, df_should_resume_at(100.0, 160.0, 101.0), "the start grace follows the stream start",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_resume_at(100.0, 160.0, 103.0), "past the start grace on an offset stream",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_resume_at(100.0, 160.0, 156.0), "the end grace follows the stream end",
	                  __FILE__, __LINE__);

	// A saved position outside the media entirely cannot resume.
	df_expect_bool_eq(t, false, df_should_resume_at(0.0, 60.0, -5.0), "a negative position is refused", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_should_resume_at(0.0, 60.0, 120.0), "a position past the end is refused", __FILE__,
	                  __LINE__);
}

// product.md: closing while a seek or resume is still synchronizing must save the accepted target.
// Saving the presented time instead writes zero over the position the user just resumed to.
static void should_save_the_accepted_target_while_synchronizing(dd_test* t)
{
	df_expect_f64_eq(t, 42.0, df_position_to_save(false, 17.0, 42.0), "a settled session saves the presented time",
	                 __FILE__, __LINE__);

	// The frame time is still 0 because no resumed frame has arrived yet; saving it would lose the
	// position. This is the case the branch exists for.
	df_expect_f64_eq(t, 17.0, df_position_to_save(true, 17.0, 0.0), "a synchronizing session saves the seek target",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 17.0, df_position_to_save(true, 17.0, 42.0), "synchronizing wins over a stale presented time",
	                 __FILE__, __LINE__);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case av_cases[] = {
	//
	// Resume
	//
	{"Should resume only in the middle of long media", should_resume_only_in_the_middle_of_long_media},
	{"Should save the accepted target while synchronizing", should_save_the_accepted_target_while_synchronizing},

	//
	// Audio
	//
	{"Should format audio stream names", should_format_audio_stream_names},
	{"Should retain audio buffer timing across cursor compaction", should_compact_consumed_audio_only_when_needed},
	{"Should ramp audio at buffer edges", should_ramp_audio_at_buffer_edges},
	{"Should lay out an endpoint by its channel count", should_lay_out_an_endpoint_by_its_channel_count},
	{"Should hand an endpoint the samples it has room for", should_hand_an_endpoint_the_samples_it_has_room_for},
	{"Should time visualizer independently of refresh rate", should_time_visualizer_independently_of_refresh_rate},
	{"Should time visualizer to MP3 playback", should_time_visualizer_to_mp3_playback},
	{"Should fit visualizer and keep quiet sounds low", should_fit_visualizer_and_keep_quiet_sounds_low},
	{"Should share one immutable visualizer frequency table", should_share_one_immutable_visualizer_frequency_table},
	{"Should keep visualizer frequency bins stable across sessions",
	 should_keep_visualizer_frequency_bins_stable_across_sessions},

	//
	// Probe
	//
	{"Should extract dv datetime", should_extract_dv_datetime},
	{"Should correct pts", should_correct_pts},
	{"Should drain delayed video frames for nearest EOF choice", should_drain_delayed_video_frames_for_nearest_eof_choice},
	{"Should scan av metadata with a bounded probe", should_scan_av_metadata_with_a_bounded_probe},
	{"Should preserve alpha when decoding ffmpeg still frames", should_preserve_alpha_when_decoding_ffmpeg_stills},
	{"Should decode zero alpha tga as opaque", should_decode_zero_alpha_tga_as_opaque},
	{"Should decode opaque gif palette as rgb", should_decode_opaque_gif_palette_as_rgb},
	{"Should refuse over budget stills during probe", should_refuse_over_budget_stills_during_probe},
	{"Should refuse mjpeg frame when codec working storage exceeds budget",
	 should_refuse_mjpeg_when_codec_working_storage_exceeds_budget},
	{"Should reject a non media file", should_reject_a_non_media_file},
	{"Should apply video aspect ratio", should_apply_video_aspect_ratio},
	{"Should apply container aspect ratio to decoded frames", should_apply_container_aspect_ratio_to_decoded_frames},
	{"Should apply aspect ratio to broadcast video thumbnails", should_apply_aspect_ratio_to_broadcast_video_thumbnails},

	//
	// Seeking
	//
	{"Should flush decoder on thumbnail seek", should_flush_decoder_on_thumbnail_seek},
	{"Should report container aspect ratio to the player", should_report_container_aspect_ratio_to_the_player},
	{"Should report container rotation to the player", should_report_container_rotation_to_the_player},
	{"Should report a mirrored container to the player", should_report_a_mirrored_container_to_the_player},
	{"Should seek to the frame at the requested time", should_seek_to_the_frame_at_the_requested_time},
	{"Should seek short video thumbnails", should_seek_short_video_thumbnails},

	//
	// Playback
	//
	{"Should end a silent clip at the stream end", should_end_a_silent_clip_at_the_stream_end},
	{"Should open a session without its audio", should_open_a_session_without_its_audio},
	{"Should wake the decoder when the presenter takes a frame",
	 should_wake_the_decoder_when_the_presenter_takes_a_frame},
	{"Should decode past late frames while the presenter is busy",
	 should_decode_past_late_frames_while_the_presenter_is_busy},
	{"Should decode queued packets without waiting on the reader",
	 should_decode_queued_packets_without_waiting_on_the_reader},
	{"Should present the nearest frame when the clock passes several",
	 should_present_the_nearest_frame_when_the_clock_passes_several},
	{"Should keep video moving when audio output is unavailable",
	 should_keep_video_moving_when_audio_output_is_unavailable},
	{"Should not reanchor playback time on repeated audio output failures",
	 should_not_reanchor_playback_time_on_repeated_audio_output_failures},
	{"Should queue audio recovery seek for the read thread", should_queue_audio_recovery_seek_for_the_read_thread},
	{"Should drop stale audio recovery seek", should_drop_stale_audio_recovery_seek},
	{"Should not save a position for borrowed playback", should_not_save_a_position_for_borrowed_playback},
	{"Should bound video read ahead by bytes", should_bound_video_read_ahead_by_bytes},
	{"Should let late pictures go while catching up", should_let_late_pictures_go_while_catching_up},
	{"Should land audio and video on the sought position", should_land_audio_and_video_on_the_sought_position},
	{"Should seek to the same position after playback has advanced",
	 should_seek_to_the_same_position_after_playback_has_advanced},
	{"Should refresh paused media time after seeking", should_refresh_paused_media_time_after_seeking},
	{"Should remember Play and Pause as Autoplay", should_remember_play_and_pause_as_autoplay},
	{"Should repaint the scrubber only while the controls show",
	 should_repaint_the_scrubber_only_while_the_controls_show},
	{"Should make only the latest of the waiting seeks", should_make_only_the_latest_of_the_waiting_seeks},
	{"Should signal a close without the UI thread", should_signal_a_close_without_the_ui_thread},
	{"Should bring an open back though the UI mailbox refuses it",
     should_bring_an_open_back_though_the_ui_mailbox_refuses_it},
	{"Should answer every open and capture once", should_answer_every_open_and_capture_once},
	{"Should coalesce repeated scrub seeks", should_coalesce_repeated_scrub_seeks},
	{"Should decide which streams can decode in hardware", should_decide_which_streams_can_decode_in_hardware},
	{"Should bound video decode threads", should_bound_video_decode_threads},
	{"Should play streams the hardware path cannot decode", should_play_streams_the_hardware_path_cannot_decode},
	{"Should decode AV1 without hardware", should_decode_av1_without_hardware},
	{"Should tone map HDR video for an SDR display", should_tone_map_hdr_video_for_an_sdr_display},
	{"Should guess the matrix of an untagged picture", should_guess_the_matrix_of_an_untagged_picture},
	{"Should carry chroma siting to the renderer", should_carry_chroma_siting_to_the_renderer},
	{"Should make each field of an interlaced frame whole", should_make_each_field_of_an_interlaced_frame_whole},
	{"Should play each field of interlaced video", should_play_each_field_of_interlaced_video},
	{"Should describe a video's colour and fields", should_describe_a_videos_colour_and_fields},
	{"Should describe a video stream profile depth and transfer",
	 should_describe_a_video_stream_profile_depth_and_transfer},
	{"Should prepare decoded pictures for upload", should_prepare_decoded_pictures_for_upload},
	{"Should reuse a prepared picture once it is let go", should_reuse_a_prepared_picture_once_it_is_let_go},
	{"Should thumbnail a clip whose only picture comes at the end",
	 should_thumbnail_a_clip_whose_only_picture_comes_at_the_end},
	{"Should not read streams nothing decodes", should_not_read_streams_nothing_decodes},
	{"Should correct a settled frame only when it is past the target",
	 should_correct_a_settled_frame_only_when_it_is_past_the_target},
	{"Should land merged scrub seeks on their own frame", should_land_merged_scrub_seeks_on_their_own_frame},
	{"Should reject stale video generations while settling", should_reject_stale_video_generations_while_settling},

	//
	// Hover preview
	//
	{"Should preview video frames at hover positions", should_preview_video_frames_at_hover_positions},
	{"Should reuse the preview decoder across hovers", should_reuse_the_preview_decoder_across_hovers},
	{"Should allow tolerance for hover thumbnails", should_allow_tolerance_for_hover_thumbnails},
	{"Should read and decode a video's key frames alone", should_read_and_decode_a_videos_key_frames_alone},

	//
	// Session lifetime
	//
	{"Should reject superseded av session", should_reject_superseded_av_session},
	{"Should release a player with an open still queued", should_release_a_player_with_an_open_still_queued},
	{"Should key video uploads by destination texture", should_key_video_uploads_by_destination_texture},
};

const dd_test_suite df_test_av_suite = {
	"av",
	av_cases,
	sizeof av_cases / sizeof av_cases[0],
};
