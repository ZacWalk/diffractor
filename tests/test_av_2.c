// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for audio/video decoding, resampling, tracker & SID playback, Commodore 64 emulation,
// subtitles, and lossless AV remuxing/editing (part 2 of test_av.cpp).

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include "app_command_line.h"
#include "app_settings.h"
#include "app_text.h"
#include "av_format.h"
#include "av_pcm.h"
#include "av_player.h"
#include "av_sid.h"
#include "av_sound.h"
#include "av_subtitle.h"
#include "av_tracker.h"
#include "df_base.h"
#include "files.h"
#include "metadata.h"
#include "model.h"
#include "model_display.h"
#include "model_property.h"
#include "model_tags.h"

#include "lib64/host/session.h"
#include "lib64/machine.h"
#include "lib64/roms.h"
#include "lib64/sid_analysis.h"
#include "lib64/sid_render.h"

#include "libdesktop/draw/surface.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/mathematics.h>

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Small path, file, and stream helpers -------------------------------------------------------------------- */

static dd_string av2_path_join(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static dd_string av2_test_file(dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	return av2_path_join(folder, name, out);
}

static dd_string av2_test_subfile(dd_string sub, dd_string name, dd_slice_u8 out)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t sub_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string sub_folder = av2_path_join(folder, sub, dd_slice_of(sub_buf, sizeof sub_buf));
	return av2_path_join(sub_folder, name, out);
}

static uint64_t av2_file_size(dd_string path)
{
	sys_file_info fi;
	if (sys_path_info(path, &fi, NULL) != DD_OK)
	{
		return 0;
	}
	return fi.size;
}

static bool av2_copy_file(dd_string src, dd_string dst)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 65536);
	sys_transfer_result tr = {0};
	const dd_status st = sys_copy_file(src, dst, NULL, &scratch, &tr, NULL);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

static void av2_no_wake(void* ctx)
{
	(void)ctx;
}

static dd_string av2_find_voiced_file(dd_slice_u8 out)
{
	static const char* const names[] = {"indy.mp4", "gizmo.mp4", "tagged.mkv", "tagged.webm", "anamorphic.mp4"};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		uint8_t cand_buf[DF_PATH_CAP];
		const dd_string candidate = av2_test_file(df_cs(names[i]), dd_slice_of(cand_buf, sizeof cand_buf));
		df_av_format_decoder* probe = df_av_format_decoder_create();
		if (probe == NULL)
		{
			continue;
		}
		if (df_av_format_decoder_open_path(probe, candidate, DF_MEDIA_INTENT_METADATA))
		{
			df_av_format_decoder_init_streams(probe, -1, -1, false, false, false);
			if (df_av_format_decoder_has_audio(probe))
			{
				df_av_format_decoder_destroy(probe);
				return df_text_copy(out, candidate);
			}
		}
		df_av_format_decoder_destroy(probe);
	}
	return df_string_empty();
}

static dd_status av2_read_whole_stream(dd_test* t, df_rendered_audio_stream* stream, df_array* out_bytes,
                                       uint64_t* largest_read)
{
	df_array_clear(out_bytes);
	*largest_read = 0;
	const size_t chunk_bytes = 65536;
	uint8_t* chunk = dd_alloc(t->alloc, chunk_bytes);
	if (chunk == NULL)
	{
		return DD_NO_MEMORY;
	}
	uint64_t offset = 0;
	dd_status status = DD_OK;
	for (;;)
	{
		const size_t n = df_rendered_audio_stream_read_at(stream, offset, dd_slice_of(chunk, chunk_bytes));
		if (n == 0)
		{
			break;
		}
		if ((uint64_t)n > *largest_read)
		{
			*largest_read = (uint64_t)n;
		}
		status = df_array_append(out_bytes, dd_view_u8_make(chunk, n));
		if (status != DD_OK)
		{
			break;
		}
		offset += (uint64_t)n;
	}
	dd_free(t->alloc, chunk, chunk_bytes);
	return status;
}

static int16_t av2_wav_sample(const df_array* wav, size_t i)
{
	const uint8_t* p = wav->p;
	const uint16_t lo = (uint16_t)p[44 + i * 2];
	const uint16_t hi = (uint16_t)p[45 + i * 2];
	return (int16_t)(lo | (uint16_t)(hi << 8));
}

static float av2_wav_float_sample(const df_array* wav, size_t i)
{
	const uint8_t* p = wav->p;
	const size_t at = 44 + i * sizeof(float);
	const uint32_t bits = (uint32_t)p[at] | ((uint32_t)p[at + 1] << 8) | ((uint32_t)p[at + 2] << 16) |
	                      ((uint32_t)p[at + 3] << 24);
	float v = 0.0f;
	memcpy(&v, &bits, sizeof v);
	return v;
}

static int32_t av2_peak_of(const df_array* wav, size_t first, size_t last)
{
	int32_t peak = 0;
	for (size_t i = first; i < last; ++i)
	{
		const int32_t s = (int32_t)av2_wav_sample(wav, i);
		const int32_t a = s < 0 ? -s : s;
		if (a > peak)
		{
			peak = a;
		}
	}
	return peak;
}

/* ---- Sequential frame extraction & audio range tests --------------------------------------------------------- */

// The Movie preview asks for a frame every fortieth of a second, each a few frames on from the
// last. Reopening the file and seeking for every one of those is what made the preview a blank
// rectangle - the playhead runs on the wall clock and never comes back to a position whose decode
// has finally landed. So the decoder walks forward from where it already sits, and seeks only when
// the request is behind it.
static void should_walk_video_frames_forward(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = av2_test_file(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, dec != NULL))
	{
		return;
	}
	if (!df_expect_bool_eq(t, true, df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "decoder opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, true, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(dec), "indy.mp4 has video", __FILE__, __LINE__);

	const double start = df_av_format_decoder_start_time(dec);
	df_expect_bool_eq(t, true, df_av_format_decoder_end_time(dec) - start > 1.0, "the clip is long enough to walk",
	                  __FILE__, __LINE__);

	double previous = -1.0;
	const ld_size max_dim = {256, 256};

	for (int step = 0; step < 8; ++step)
	{
		const double wanted = start + 0.2 + (double)step * 0.08;
		df_image* s = NULL;
		char msg[128];
		(void)snprintf(msg, sizeof msg, "frame decoded at %.2fs", wanted);
		if (!df_expect_bool_eq(t, true,
		                       df_av_format_decoder_extract_frame_at(dec, &s, max_dim, wanted, 0.02, &df_test_cancel,
		                                                             df_test_cancel_gen),
		                       msg, __FILE__, __LINE__))
		{
			df_image_release(s);
			df_av_format_decoder_destroy(dec);
			return;
		}
		df_expect_bool_eq(t, true, s != NULL, "frame surface", __FILE__, __LINE__);
		if (s != NULL)
		{
			const double stime = (double)s->timestamp / 1000000.0;
			(void)snprintf(msg, sizeof msg, "step lands near %.2fs (got %.2fs)", wanted, stime);
			df_expect_bool_eq(t, true, fabs(stime - wanted) < 0.5, msg, __FILE__, __LINE__);
			df_expect_bool_eq(t, true, stime >= previous, "a forward walk never goes backwards", __FILE__, __LINE__);
			if (step > 0)
			{
				(void)snprintf(msg, sizeof msg, "a forward walk advances timestamps (previous %.2f, got %.2f)",
				               previous, stime);
				df_expect_bool_eq(t, true, stime > previous + 0.01, msg, __FILE__, __LINE__);
			}
			previous = stime;
			df_image_release(s);
		}
	}

	// Backwards is the case a walk cannot answer. Without a seek the decoder is already past the
	// request, so every frame it reaches is late and it hands back the first one it sees.
	const double back_wanted = start + 0.2;
	df_image* back = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_frame_at(dec, &back, max_dim, back_wanted, 0.02, &df_test_cancel,
	                                                        df_test_cancel_gen),
	                  "frame decoded behind the walk", __FILE__, __LINE__);
	if (back != NULL)
	{
		const double btime = (double)back->timestamp / 1000000.0;
		char msg[128];
		(void)snprintf(msg, sizeof msg, "a request behind the decoder seeks (wanted %.2fs, got %.2fs)", back_wanted,
		               btime);
		df_expect_bool_eq(t, true, fabs(btime - back_wanted) < 0.5, msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "a backward request returns before the last forward frame (%.2fs, last %.2fs)",
		               btime, previous);
		df_expect_bool_eq(t, true, btime < previous, msg, __FILE__, __LINE__);
		df_image_release(back);
	}

	df_av_format_decoder_close(dec);
	df_av_format_decoder_destroy(dec);
}

// MEDIA-005 - the nearest frame may be the frame already decoded just before or just after the
// target. A sequential extractor must retain that bounded bracket rather than walking past it.
static void should_reuse_the_nearest_frame_from_the_sequential_bracket(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = av2_test_file(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, dec != NULL))
	{
		return;
	}
	if (!df_expect_bool_eq(t, true, df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "decoder opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, true, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(dec), "indy.mp4 has video", __FILE__, __LINE__);

	const double start = df_av_format_decoder_start_time(dec);
	const double target = start + 0.35;
	const ld_size max_dim = {256, 256};

	df_image* first = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_frame_at(dec, &first, max_dim, target, 0.0, &df_test_cancel,
	                                                        df_test_cancel_gen),
	                  "first frame decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, first != NULL, "first frame surface", __FILE__, __LINE__);
	if (first == NULL)
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	const double first_time = (double)first->timestamp / 1000000.0;

	df_image* repeated = NULL;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_frame_at(dec, &repeated, max_dim, first_time, 0.0, &df_test_cancel,
	                                                        df_test_cancel_gen),
	                  "exact repeated timestamp decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, repeated != NULL, "repeated frame surface", __FILE__, __LINE__);
	if (repeated != NULL)
	{
		const double rep_time = (double)repeated->timestamp / 1000000.0;
		char msg[128];
		(void)snprintf(msg, sizeof msg, "repeating %.3fs reuses that frame instead of walking to %.3fs", first_time,
		               rep_time);
		df_expect_bool_eq(t, true, df_av_equiv(rep_time, first_time), msg, __FILE__, __LINE__);
		df_image_release(repeated);
	}

	df_image* next = NULL;
	const double near_next = first_time + 0.02;
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_extract_frame_at(dec, &next, max_dim, near_next, 0.0, &df_test_cancel,
	                                                        df_test_cancel_gen),
	                  "nearby forward frame decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, next != NULL, "nearby frame surface", __FILE__, __LINE__);
	if (next != NULL)
	{
		const double next_time = (double)next->timestamp / 1000000.0;
		char msg[128];
		(void)snprintf(msg, sizeof msg, "nearby request stays on the retained bracket (first %.3fs, got %.3fs)",
		               first_time, next_time);
		df_expect_bool_eq(t, true, next_time >= first_time, msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "nearby request does not skip a retained neighbor (first %.3fs, got %.3fs)",
		               first_time, next_time);
		df_expect_bool_eq(t, true, next_time - first_time < 0.2, msg, __FILE__, __LINE__);
		df_image_release(next);
	}

	df_image_release(first);
	df_av_format_decoder_close(dec);
	df_av_format_decoder_destroy(dec);
}

// MEDIA-005 - when walking forward from a retained bracket, the newly decoded frame is not always
// nearest. For source frames 0, .04, .08, .12, a 60fps export request at .09 must reuse .08 rather
// than jump to .12.
static void should_choose_the_retained_frame_when_it_is_nearest_to_a_forward_request(dd_test* t)
{
	df_expect_bool_eq(t, true, df_should_use_kept_sequential_frame(0.08, 0.12, 0.09),
	                  "the retained previous frame is nearest to .09", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_use_kept_sequential_frame(0.08, 0.08, 0.08),
	                  "the just decoded frame is not substituted with itself", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_should_use_kept_sequential_frame(0.04, 0.08, 0.065),
	                  "the newly decoded next frame is nearest to .065", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_should_use_kept_sequential_frame(0.04, 0.08, 0.06),
	                  "ties keep the earlier retained frame", __FILE__, __LINE__);
}

// MEDIA-006 - Movie export keeps one frame-threaded decoder per source and asks it for sequential
// frames up to the source end. Once a request reaches EOF and drains delayed decoder output, the
// next forward request must seek rather than trying to walk from an already-drained decoder.
static void should_extract_threaded_video_frames_sequentially_to_eof(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = av2_test_file(df_cs("StPauls.MOV"), dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, dec != NULL))
	{
		return;
	}
	if (!df_expect_bool_eq(t, true, df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_THUMBNAIL),
	                       "decoder opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, true, true);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_video(dec), "StPauls.MOV has video", __FILE__, __LINE__);

	const double fps = df_clamp_f64(df_av_format_decoder_video_frame_rate(dec), 1.0, 120.0);
	const double step = 1.0 / fps;
	const double end = df_av_format_decoder_end_time(dec);
	const double dec_start = df_av_format_decoder_start_time(dec);
	const double start = dec_start > (end - step * 8.0) ? dec_start : (end - step * 8.0);
	df_expect_bool_eq(t, true, end > start + step * 3.0, "fixture has enough tail frames", __FILE__, __LINE__);

	int32_t decoded = 0;
	double previous_time = -1.0;
	const ld_size max_dim = {256, 256};

	for (double target = start; target < end; target += step)
	{
		df_image* frame = NULL;
		char msg[128];
		(void)snprintf(msg, sizeof msg, "threaded frame decoded at %.3fs", target);
		if (!df_expect_bool_eq(t, true,
		                       df_av_format_decoder_extract_frame_at(dec, &frame, max_dim, target, step / 2.0,
		                                                             &df_test_cancel, df_test_cancel_gen),
		                       msg, __FILE__, __LINE__))
		{
			df_image_release(frame);
			df_av_format_decoder_destroy(dec);
			return;
		}
		df_expect_bool_eq(t, true, frame != NULL, "threaded frame surface", __FILE__, __LINE__);
		if (frame != NULL)
		{
			const double ftime = (double)frame->timestamp / 1000.0;
			(void)snprintf(msg, sizeof msg, "frame at %.3fs reaches target %.3fs", ftime, target);
			df_expect_bool_eq(t, true, ftime + step >= target, msg, __FILE__, __LINE__);
			(void)snprintf(msg, sizeof msg, "threaded extraction remains ordered (%.3fs after %.3fs)", ftime,
			               previous_time);
			df_expect_bool_eq(t, true, ftime + 0.001 >= previous_time, msg, __FILE__, __LINE__);
			previous_time = ftime;
			df_image_release(frame);
		}
		decoded += 1;
	}

	df_expect_bool_eq(t, true, decoded >= 4, "decoded several tail frames", __FILE__, __LINE__);
	df_av_format_decoder_close(dec);
	df_av_format_decoder_destroy(dec);
}

// A container can run past its last picture -- sound a frame or two longer than video is common in
// camera files -- and Movie gives an untrimmed clip the container's end. The render walks a decoder
// frame by frame up to that end. A decoder that handed out the last frame without reading to the end
// of the stream walked off it on the next request and answered nothing, failing the render of any
// project holding such a clip. Past the last frame the last frame is the nearest there is, which is
// what a seek to the same time already answered.
static void should_answer_with_the_last_frame_past_the_end_of_the_picture(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = av2_test_subfile(df_cs("excluded1"), df_cs("h264-10bit.mp4"),
	                                        dd_slice_of(path_buf, sizeof path_buf));
	const ld_size max_dim = {256, 256};

	for (int pass = 0; pass < 2; ++pass)
	{
		const bool threads = pass == 1;
		df_av_format_decoder* dec = df_av_format_decoder_create();
		if (!DD_EXPECT(t, dec != NULL))
		{
			return;
		}
		if (!df_expect_bool_eq(t, true, df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_THUMBNAIL),
		                       "fixture opened", __FILE__, __LINE__))
		{
			df_av_format_decoder_destroy(dec);
			return;
		}
		df_av_format_decoder_init_streams(dec, -1, -1, false, true, threads);

		const double step = 1.0 / df_clamp_f64(df_av_format_decoder_video_frame_rate(dec), 1.0, 120.0);
		const double end = df_av_format_decoder_end_time(dec);
		double last = -1.0;

		for (double target = df_av_format_decoder_start_time(dec); target <= end; target += step)
		{
			df_image* frame = NULL;
			char msg[128];
			(void)snprintf(msg, sizeof msg, "a frame is answered at %.3fs of %.3fs, threads %d", target, end,
			               threads ? 1 : 0);
			df_expect_bool_eq(t, true,
			                  df_av_format_decoder_extract_frame_at(dec, &frame, max_dim, target, step / 2.0,
			                                                        &df_test_cancel, df_test_cancel_gen),
			                  msg, __FILE__, __LINE__);
			if (frame == NULL)
			{
				break;
			}
			last = (double)frame->timestamp / 1000.0;
			df_image_release(frame);
		}

		df_image* past = NULL;
		char msg[128];
		(void)snprintf(msg, sizeof msg, "the container's end is answered, threads %d", threads ? 1 : 0);
		df_expect_bool_eq(t, true,
		                  df_av_format_decoder_extract_frame_at(dec, &past, max_dim, end, step / 2.0, &df_test_cancel,
		                                                        df_test_cancel_gen),
		                  msg, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, past != NULL && df_av_equiv(last, (double)past->timestamp / 1000.0),
		                  "with the last frame there is", __FILE__, __LINE__);
		df_image_release(past);
		df_av_format_decoder_destroy(dec);
	}
}

// The Movie trim control draws where the sound is, because a trim is usually aimed at the start or
// the end of someone talking and that is invisible in a picture. Peaks are per bucket over the
// whole stream, so a stream with content must produce buckets that differ from one another - a
// measurement that answers the same number everywhere draws a flat line and says nothing.
static void should_measure_audio_peaks(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string voiced_path = av2_find_voiced_file(dd_slice_of(path_buf, sizeof path_buf));
	if (!df_expect_bool_eq(t, false, voiced_path.len == 0, "a test file with audio is available", __FILE__, __LINE__))
	{
		return;
	}

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, dec != NULL))
	{
		return;
	}
	if (!df_expect_bool_eq(t, true, df_av_format_decoder_open_path(dec, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
	                       "decoder opened", __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, false, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_audio(dec), "the test file has audio", __FILE__, __LINE__);

	const int32_t buckets = 64;
	df_array peaks;
	df_array_init(&peaks, sizeof(uint8_t));
	df_av_format_decoder_extract_audio_peaks(dec, buckets, &df_test_cancel, df_test_cancel_gen, &peaks);

	df_expect_size_eq(t, (size_t)buckets, peaks.count, "one level per bucket", __FILE__, __LINE__);

	if (peaks.count > 0)
	{
		uint8_t loudest = peaks.p[0];
		uint8_t quietest = peaks.p[0];
		for (size_t i = 1; i < peaks.count; ++i)
		{
			if (peaks.p[i] > loudest)
			{
				loudest = peaks.p[i];
			}
			if (peaks.p[i] < quietest)
			{
				quietest = peaks.p[i];
			}
		}
		df_expect_bool_eq(t, true, loudest > 0, "the stream registers a level somewhere", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, loudest > quietest, "the level varies across the stream rather than reading flat",
		                  __FILE__, __LINE__);
	}

	df_array_free(&peaks);
	df_av_format_decoder_close(dec);
	df_av_format_decoder_destroy(dec);

	// A file opened without its audio answers empty rather than a row of zeros, so the control can
	// tell silence it measured from a track that is not there.
	df_av_format_decoder* video_only = df_av_format_decoder_create();
	if (!DD_EXPECT(t, video_only != NULL))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(video_only, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
	                  "decoder reopened", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(video_only, -1, -1, false, true, false);
	df_array_init(&peaks, sizeof(uint8_t));
	df_av_format_decoder_extract_audio_peaks(video_only, buckets, &df_test_cancel, df_test_cancel_gen, &peaks);
	df_expect_bool_eq(t, true, peaks.count == 0, "no audio stream means no levels", __FILE__, __LINE__);
	df_array_free(&peaks);
	df_av_format_decoder_destroy(video_only);
}

// The Movie preview plays a clip from a buffer rather than by chasing packets against a clock, so
// the whole stream is decoded once into interleaved stereo at a known rate. The cap is what stops a
// long clip spending hundreds of megabytes on a preview.
static void should_decode_audio_into_a_buffer(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string voiced_path = av2_find_voiced_file(dd_slice_of(path_buf, sizeof path_buf));
	if (!df_expect_bool_eq(t, false, voiced_path.len == 0, "a test file with audio is available", __FILE__, __LINE__))
	{
		return;
	}

	const int32_t rate = 48000;
	const double cap_seconds = 0.5;

	df_av_format_decoder* capped_dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, capped_dec != NULL))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(capped_dec, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
	                  "decoder opened", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(capped_dec, -1, -1, false, false, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_audio(capped_dec), "the test file has audio", __FILE__,
	                  __LINE__);

	df_array capped;
	df_array_init(&capped, sizeof(int16_t));
	df_av_format_decoder_extract_audio_pcm(capped_dec, rate, cap_seconds, &df_test_cancel, df_test_cancel_gen, &capped);

	df_expect_bool_eq(t, false, capped.count == 0, "the stream decodes to samples", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, capped.count % 2 == 0, "interleaved stereo is a whole number of pairs", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, (size_t)(cap_seconds * (double)rate) * 2, capped.count,
	                  "and stops exactly at the cap rather than reading the whole file", __FILE__, __LINE__);
	df_array_free(&capped);
	df_av_format_decoder_destroy(capped_dec);

	// Silence would pass every check above, so the buffer has to be shown to carry signal. The cap
	// above is deliberately short, and the opening of a clip is often quiet, so this reads enough of
	// the stream to be sure.
	df_av_format_decoder* full_dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, full_dec != NULL))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(full_dec, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
	                  "decoder reopened for a longer read", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(full_dec, -1, -1, false, false, false);

	df_array samples;
	df_array_init(&samples, sizeof(int16_t));
	df_av_format_decoder_extract_audio_pcm(full_dec, rate, 60.0, &df_test_cancel, df_test_cancel_gen, &samples);
	df_expect_bool_eq(t, false, samples.count == 0, "a longer read also decodes", __FILE__, __LINE__);

	size_t loudest_idx = 0;
	int32_t loudest_abs = 0;
	const int16_t* sp = (const int16_t*)samples.p;
	for (size_t i = 0; i < samples.count; ++i)
	{
		const int32_t a = sp[i] < 0 ? -(int32_t)sp[i] : (int32_t)sp[i];
		if (a > loudest_abs)
		{
			loudest_abs = a;
			loudest_idx = i;
		}
	}
	df_expect_bool_eq(t, true, loudest_abs > 0, "the buffer carries signal rather than silence", __FILE__, __LINE__);

	df_av_format_decoder* range_dec = df_av_format_decoder_create();
	if (DD_EXPECT(t, range_dec != NULL))
	{
		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(range_dec, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
		                  "decoder reopened for a retained range", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(range_dec, -1, -1, false, false, false);
		const double loudest_at = (double)loudest_idx / 2.0 / (double)rate;
		const double range_start = loudest_at - 0.25 > 0.0 ? loudest_at - 0.25 : 0.0;

		df_array range;
		df_array_init(&range, sizeof(int16_t));
		df_av_format_decoder_extract_audio_pcm_range(range_dec, rate, range_start, 0.5, &df_test_cancel,
		                                             df_test_cancel_gen, &range);
		df_expect_size_eq(t, (size_t)(0.5 * (double)rate) * 2, range.count,
		                  "a retained range has its complete requested duration", __FILE__, __LINE__);
		int32_t range_loudest = 0;
		const int16_t* rp = (const int16_t*)range.p;
		for (size_t i = 0; i < range.count; ++i)
		{
			const int32_t a = rp[i] < 0 ? -(int32_t)rp[i] : (int32_t)rp[i];
			if (a > range_loudest)
			{
				range_loudest = a;
			}
		}
		df_expect_bool_eq(t, true, range_loudest > 0, "and carries decoded signal rather than padded silence", __FILE__,
		                  __LINE__);

		df_array_clear(&range);
		df_av_format_decoder_extract_audio_pcm_range(range_dec, rate, 0.0, 61.0, &df_test_cancel, df_test_cancel_gen,
		                                             &range);
		df_expect_bool_eq(t, true, range.count == 0, "one extraction cannot allocate an unbounded clip", __FILE__,
		                  __LINE__);
		df_array_free(&range);
		df_av_format_decoder_destroy(range_dec);
	}

	df_array_free(&samples);
	df_av_format_decoder_destroy(full_dec);

	df_av_format_decoder* video_only = df_av_format_decoder_create();
	if (DD_EXPECT(t, video_only != NULL))
	{
		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(video_only, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
		                  "decoder reopened", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(video_only, -1, -1, false, true, false);
		df_array v_pcm;
		df_array_init(&v_pcm, sizeof(int16_t));
		df_av_format_decoder_extract_audio_pcm(video_only, rate, cap_seconds, &df_test_cancel, df_test_cancel_gen,
		                                       &v_pcm);
		df_expect_bool_eq(t, true, v_pcm.count == 0, "no audio stream means no buffer", __FILE__, __LINE__);
		df_array_free(&v_pcm);
		df_av_format_decoder_destroy(video_only);
	}
}

static int32_t av2_damaged_packet_receive_status(void* ctx, int32_t status)
{
	int32_t* received = (int32_t*)ctx;
	if (status == 0)
	{
		*received += 1;
		if (*received == 1)
		{
			return AVERROR_INVALIDDATA;
		}
	}
	return status;
}

// A read that fails is not the end of the stream: the waveform keeps its buckets, and the decoder reports the failed
// read, where a clean end leaves that unset. The output is unchanged.
static int32_t av2_failing_read_frame_status(void* ctx, int32_t status)
{
	int32_t* reads = (int32_t*)ctx;
	*reads += 1;
	return *reads == 1 ? AVERROR(EIO) : status;
}

static void should_tell_a_failed_read_from_the_end_of_the_audio(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string voiced_path = av2_find_voiced_file(dd_slice_of(path_buf, sizeof path_buf));
	if (!df_expect_bool_eq(t, false, voiced_path.len == 0, "a test file with audio is available", __FILE__, __LINE__))
	{
		return;
	}

	const int32_t buckets = 16;
	df_av_format_decoder* failing = df_av_format_decoder_create();
	if (DD_EXPECT(t, failing != NULL))
	{
		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(failing, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
		                  "decoder opened", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(failing, -1, -1, false, false, false);
		int32_t reads = 0;
		df_av_set_test_read_frame_status(av2_failing_read_frame_status, &reads);
		df_array peaks;
		df_array_init(&peaks, sizeof(uint8_t));
		df_av_format_decoder_extract_audio_peaks(failing, buckets, &df_test_cancel, df_test_cancel_gen, &peaks);
		df_av_set_test_read_frame_status(NULL, NULL);
		df_expect_bool_eq(t, true, df_av_format_decoder_read_failed(failing), "a failed read is reported", __FILE__,
		                  __LINE__);
		df_expect_size_eq(t, (size_t)buckets, peaks.count, "and the waveform still has its buckets", __FILE__,
		                  __LINE__);
		df_array_free(&peaks);
		df_av_format_decoder_destroy(failing);
	}

	df_av_format_decoder* clean = df_av_format_decoder_create();
	if (DD_EXPECT(t, clean != NULL))
	{
		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(clean, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
		                  "decoder reopened", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(clean, -1, -1, false, false, false);
		df_array peaks;
		df_array_init(&peaks, sizeof(uint8_t));
		df_av_format_decoder_extract_audio_peaks(clean, buckets, &df_test_cancel, df_test_cancel_gen, &peaks);
		df_expect_bool_eq(t, false, df_av_format_decoder_read_failed(clean), "a clean end is not a failed read",
		                  __FILE__, __LINE__);
		df_array_free(&peaks);
		df_av_format_decoder_destroy(clean);
	}
}

// A damaged packet is a decode error for that packet alone, and FFmpeg goes on to decode the ones
// after it. One such error used to discard the whole waveform and the whole PCM range.
static void should_keep_audio_around_a_damaged_packet(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string voiced_path = av2_find_voiced_file(dd_slice_of(path_buf, sizeof path_buf));
	if (!df_expect_bool_eq(t, false, voiced_path.len == 0, "a test file with audio is available", __FILE__, __LINE__))
	{
		return;
	}

	int32_t received = 0;
	df_av_set_test_audio_receive_status(av2_damaged_packet_receive_status, &received);

	const int32_t buckets = 64;
	df_av_format_decoder* waveform = df_av_format_decoder_create();
	if (!DD_EXPECT(t, waveform != NULL))
	{
		df_av_set_test_audio_receive_status(NULL, NULL);
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(waveform, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
	                  "waveform decoder opened", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(waveform, -1, -1, false, false, false);

	df_array peaks;
	df_array_init(&peaks, sizeof(uint8_t));
	df_av_format_decoder_extract_audio_peaks(waveform, buckets, &df_test_cancel, df_test_cancel_gen, &peaks);
	df_expect_bool_eq(t, true, received > 1, "frames after the damaged packet are still decoded for the waveform",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, (size_t)buckets, peaks.count, "the waveform survives a damaged packet", __FILE__, __LINE__);
	uint8_t max_peak = 0;
	for (size_t i = 0; i < peaks.count; ++i)
	{
		if (peaks.p[i] > max_peak)
		{
			max_peak = peaks.p[i];
		}
	}
	df_expect_bool_eq(t, true, max_peak > 0, "and still measures the soundtrack", __FILE__, __LINE__);
	df_array_free(&peaks);
	df_av_format_decoder_destroy(waveform);

	// A frame of this stream can hold a second of audio, so the range spans several.
	received = 0;
	const int32_t rate = 48000;
	const double seconds = 20.0;
	df_av_format_decoder* clip = df_av_format_decoder_create();
	if (DD_EXPECT(t, clip != NULL))
	{
		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(clip, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
		                  "PCM decoder opened", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(clip, -1, -1, false, false, false);

		df_array samples;
		df_array_init(&samples, sizeof(int16_t));
		df_av_format_decoder_extract_audio_pcm_range(clip, rate, 0.0, seconds, &df_test_cancel, df_test_cancel_gen,
		                                             &samples);

		char msg[128];
		(void)snprintf(msg, sizeof msg,
		               "frames after the damaged packet are still decoded for the clip (%d frames, %zu samples)",
		               (int)received, samples.count);
		df_expect_bool_eq(t, true, received > 1, msg, __FILE__, __LINE__);
		df_expect_size_eq(t, (size_t)(seconds * (double)rate) * 2, samples.count,
		                  "the clip keeps its audio around a damaged packet", __FILE__, __LINE__);
		bool any_signal = false;
		const int16_t* sp = (const int16_t*)samples.p;
		for (size_t i = 0; i < samples.count; ++i)
		{
			if (sp[i] != 0)
			{
				any_signal = true;
				break;
			}
		}
		df_expect_bool_eq(t, true, any_signal, "and the rest of it still carries signal", __FILE__, __LINE__);
		df_array_free(&samples);
		df_av_format_decoder_destroy(clip);
	}

	df_av_set_test_audio_receive_status(NULL, NULL);
}

// The Movie preview reads a clip's sound in windows and the render in longer ones, and each window is
// its own seek. A window must hold what the stream holds at those instants. A decoder flushed by the
// seek starts without the frame its first frame overlaps, and a window that began on that frame
// opened on an attenuated stretch: a dip at every window boundary and at the start of every clip.
static void should_read_an_audio_range_as_the_stream_holds_it(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string voiced_path = av2_find_voiced_file(dd_slice_of(path_buf, sizeof path_buf));
	if (!df_expect_bool_eq(t, false, voiced_path.len == 0, "a test file with audio is available", __FILE__, __LINE__))
	{
		return;
	}

	const int32_t rate = 48000;
	// The opening of a clip is often quiet, so enough is read to be sure of finding signal.
	const double whole_seconds = 60.0;

	df_av_format_decoder* whole_dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, whole_dec != NULL))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(whole_dec, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
	                  "decoder opened", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(whole_dec, -1, -1, false, false, false);

	df_array whole;
	df_array_init(&whole, sizeof(int16_t));
	df_av_format_decoder_extract_audio_pcm_range(whole_dec, rate, 0.0, whole_seconds, &df_test_cancel,
	                                             df_test_cancel_gen, &whole);
	df_av_format_decoder_destroy(whole_dec);

	if (!df_expect_bool_eq(t, false, whole.count == 0, "the stream decodes from its start", __FILE__, __LINE__))
	{
		df_array_free(&whole);
		return;
	}

	// The boundary goes where the stream is loud, so an attenuated stretch cannot hide in silence.
	const size_t frames = whole.count / 2;
	const size_t lo = (size_t)(0.5 * (double)rate);
	const size_t hi = frames > (size_t)(0.6 * (double)rate) ? frames - (size_t)(0.6 * (double)rate) : lo;
	if (!df_expect_bool_eq(t, true, hi > lo, "the stream is long enough to put a boundary inside it", __FILE__,
	                       __LINE__))
	{
		df_array_free(&whole);
		return;
	}

	const int16_t* wp = (const int16_t*)whole.p;
	size_t loudest = lo;
	for (size_t f = lo; f < hi; ++f)
	{
		const int32_t af = wp[f * 2] < 0 ? -(int32_t)wp[f * 2] : (int32_t)wp[f * 2];
		const int32_t al = wp[loudest * 2] < 0 ? -(int32_t)wp[loudest * 2] : (int32_t)wp[loudest * 2];
		if (af > al)
		{
			loudest = f;
		}
	}

	const size_t boundary_frame = loudest - (size_t)(0.01 * (double)rate);
	const double boundary = (double)boundary_frame / (double)rate;

	df_av_format_decoder* window_dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, window_dec != NULL))
	{
		df_array_free(&whole);
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(window_dec, voiced_path, DF_MEDIA_INTENT_PLAYBACK),
	                  "decoder reopened for a window", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(window_dec, -1, -1, false, false, false);

	df_array window;
	df_array_init(&window, sizeof(int16_t));
	df_av_format_decoder_extract_audio_pcm_range(window_dec, rate, boundary, 0.5, &df_test_cancel, df_test_cancel_gen,
	                                             &window);
	df_av_format_decoder_destroy(window_dec);

	df_expect_size_eq(t, (size_t)(0.5 * (double)rate) * 2, window.count, "the window has its whole duration", __FILE__,
	                  __LINE__);

	// Energy rather than samples: the two reads may place a frame a sample apart, which a sample
	// comparison would read as a difference and an energy comparison does not.
	const size_t span = (size_t)(0.04 * (double)rate) * 2;
	const size_t first = boundary_frame * 2;
	double window_energy = 0.0;
	double whole_energy = 0.0;

	if (window.count >= span && whole.count >= first + span)
	{
		const int16_t* winp = (const int16_t*)window.p;
		for (size_t i = 0; i < span; ++i)
		{
			window_energy += (double)winp[i] * (double)winp[i];
			whole_energy += (double)wp[first + i] * (double)wp[first + i];
		}
	}

	df_expect_bool_eq(t, true, whole_energy > 0.0, "the stretch compared carries signal", __FILE__, __LINE__);
	if (whole_energy > 0.0)
	{
		const double ratio = sqrt(window_energy / whole_energy);
		char msg[128];
		(void)snprintf(msg, sizeof msg, "a window opens on the level the stream has there (ratio %.3f at %.3fs)", ratio,
		               boundary);
		df_expect_bool_eq(t, true, ratio > 0.9 && ratio < 1.1, msg, __FILE__, __LINE__);
	}

	df_array_free(&window);
	df_array_free(&whole);
}

static void av2_read_indy_range(dd_test* t, double at, double length, df_array* out_pcm)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = av2_test_file(df_cs("indy.mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!DD_EXPECT(t, decoder != NULL))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
	                  "indy.mp4 opens", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	df_av_format_decoder_extract_audio_pcm_range(decoder, 48000, at, length, &df_test_cancel, df_test_cancel_gen,
	                                             out_pcm);
	df_av_format_decoder_destroy(decoder);
}

// A range is decoded from the key frame its seek lands on, which can be seconds before it. Each frame decoded on the way
// keeps its own place before the range, so the range holds the sound from where it starts: a short read, and a longer
// one a second earlier that lands on the same key frame, hold the same samples where they overlap. indy.mp4's key frames
// are ten seconds apart, so both land five seconds and more before what they read.
static void should_read_an_audio_range_from_where_it_starts(dd_test* t)
{
	df_array later;
	df_array earlier;
	df_array_init(&later, sizeof(int16_t));
	df_array_init(&earlier, sizeof(int16_t));

	av2_read_indy_range(t, 25.0, 0.5, &later);
	av2_read_indy_range(t, 24.0, 2.0, &earlier);

	df_expect_bool_eq(t, true, later.count == 48000 && earlier.count == 192000, "both ranges are read whole", __FILE__,
	                  __LINE__);
	bool any_sound = false;
	const int16_t* lp = (const int16_t*)later.p;
	for (size_t i = 0; i < later.count; ++i)
	{
		if (lp[i] != 0)
		{
			any_sound = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, any_sound, "with sound in them", __FILE__, __LINE__);

	if (later.count == 48000 && earlier.count == 192000)
	{
		const int16_t* ep = (const int16_t*)earlier.p;
		df_expect_bool_eq(t, true, memcmp(lp, ep + 96000, 48000 * sizeof(int16_t)) == 0,
		                  "and the same sound where they overlap", __FILE__, __LINE__);
	}

	df_array_free(&earlier);
	df_array_free(&later);
}

static void av2_append_le(df_array* wave, uint32_t value, int bytes)
{
	for (int i = 0; i < bytes; ++i)
	{
		uint8_t* b = (uint8_t*)df_array_push(wave);
		if (b != NULL)
		{
			*b = (uint8_t)((value >> (i * 8)) & 0xffu);
		}
	}
}

static dd_string write_resampling_wave(int32_t input_rate, bool step, dd_slice_u8 out)
{
	const dd_string path = df_test_temps_next_path(df_cs(".wav"), out);
	df_array wave;
	df_array_init(&wave, sizeof(uint8_t));

	const uint32_t data_bytes = (uint32_t)(input_rate / 2) * 4u;
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)"RIFF", 4));
	av2_append_le(&wave, 36u + data_bytes, 4);
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)"WAVEfmt ", 8));
	av2_append_le(&wave, 16u, 4);
	av2_append_le(&wave, 1u, 2);
	av2_append_le(&wave, 2u, 2);
	av2_append_le(&wave, (uint32_t)input_rate, 4);
	av2_append_le(&wave, (uint32_t)input_rate * 4u, 4);
	av2_append_le(&wave, 4u, 2);
	av2_append_le(&wave, 16u, 2);
	(void)df_array_append(&wave, dd_view_u8_make((const uint8_t*)"data", 4));
	av2_append_le(&wave, data_bytes, 4);

	for (int32_t i = 0; i < input_rate / 2; ++i)
	{
		const int32_t sign = (step && i >= input_rate / 4) ? -1 : 1;
		const uint16_t l = (uint16_t)(int16_t)(sign * 10000);
		const uint16_t r = (uint16_t)(int16_t)(sign * -12000);
		av2_append_le(&wave, l, 2);
		av2_append_le(&wave, r, 2);
	}

	(void)df_test_write_file(path, df_array_bytes(&wave));
	df_array_free(&wave);
	return path;
}

static void should_reset_audio_resampling_after_a_seek(dd_test* t)
{
	df_audio_info source;
	df_audio_info_init(&source);
	source.channel_layout = df_av_get_def_channel_layout(2);
	source.sample_rate = 44100;
	source.sample_fmt = DF_AUDIO_SAMPLE_SIGNED_16BIT;

	df_audio_info output = df_audio_info_copy(&source);
	output.sample_rate = 48000;

	AVFrame* frame = av_frame_alloc();
	if (!df_expect_bool_eq(t, true, frame != NULL, "audio frame allocated", __FILE__, __LINE__))
	{
		df_audio_info_free(&output);
		df_audio_info_free(&source);
		return;
	}

	frame->format = AV_SAMPLE_FMT_S16;
	frame->sample_rate = (int)source.sample_rate;
	frame->nb_samples = 441;
	df_expect_i32_eq(t, 0, av_channel_layout_copy(&frame->ch_layout, df_channel_layout_handle(source.channel_layout)),
	                 "audio layout copied", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, av_frame_get_buffer(frame, 0), "audio frame samples allocated", __FILE__, __LINE__);

	int16_t* samples = (int16_t*)frame->data[0];
	for (int i = 0; i < frame->nb_samples * 2; ++i)
	{
		samples[i] = 20000;
	}

	df_audio_resampler* reused = df_audio_resampler_create(&source);
	df_audio_buffer discarded;
	df_audio_buffer_init_empty(&discarded);
	df_audio_buffer_init(&discarded, &output);
	df_audio_resampler_resample(reused, frame, &discarded, 0.0, 0);
	df_audio_resampler_flush(reused);
	df_audio_buffer_free(&discarded);

	for (int i = 0; i < frame->nb_samples * 2; ++i)
	{
		samples[i] = -10000;
	}

	df_audio_buffer after_seek;
	df_audio_buffer_init_empty(&after_seek);
	df_audio_buffer_init(&after_seek, &output);
	df_audio_resampler_resample(reused, frame, &after_seek, 1.0, 1);
	df_audio_resampler_drain(reused, &after_seek, 1);

	df_audio_resampler* fresh = df_audio_resampler_create(&source);
	df_audio_buffer expected;
	df_audio_buffer_init_empty(&expected);
	df_audio_buffer_init(&expected, &output);
	df_audio_resampler_resample(fresh, frame, &expected, 1.0, 1);
	df_audio_resampler_drain(fresh, &expected, 1);

	df_expect_bool_eq(t, true, df_audio_buffer_used_bytes(&expected) > 0, "fresh resampler produces audio", __FILE__,
	                  __LINE__);
	df_expect_u32_eq(t, df_audio_buffer_used_bytes(&expected), df_audio_buffer_used_bytes(&after_seek),
	                 "seek reset retains the complete resampled tail", __FILE__, __LINE__);
	const dd_view_u8 exp_bytes = df_audio_buffer_cdata(&expected);
	const dd_view_u8 got_bytes = df_audio_buffer_cdata(&after_seek);
	df_expect_bool_eq(t, true, dd_view_u8_eq(exp_bytes, got_bytes), "seek reset discards old filter history", __FILE__,
	                  __LINE__);

	df_audio_buffer_free(&expected);
	df_audio_resampler_destroy(fresh);
	df_audio_buffer_free(&after_seek);
	df_audio_resampler_destroy(reused);
	av_frame_free(&frame);
	df_audio_info_free(&output);
	df_audio_info_free(&source);
}

typedef struct av2_midstream_pcm_ctx
{
	dd_test* t;
	int32_t frames;
} av2_midstream_pcm_ctx;

static void av2_midstream_pcm_hook(void* ctx, AVFrame* frame)
{
	av2_midstream_pcm_ctx* c = (av2_midstream_pcm_ctx*)ctx;
	c->frames += 1;
	if (c->frames <= 2)
	{
		return;
	}
	df_expect_i32_eq(c->t, AV_SAMPLE_FMT_S16, frame->format, "fixture decoder produces packed signed PCM", __FILE__,
	                 __LINE__);
	const int count = frame->nb_samples;
	const int16_t* source = (const int16_t*)frame->data[0];
	AVFrame* replacement = av_frame_alloc();
	if (!df_expect_bool_eq(c->t, true, replacement != NULL, "replacement frame allocated", __FILE__, __LINE__))
	{
		return;
	}
	df_expect_i32_eq(c->t, 0, av_frame_copy_props(replacement, frame), "timestamps retained across rate change",
	                 __FILE__, __LINE__);
	replacement->format = AV_SAMPLE_FMT_S16P;
	replacement->sample_rate = frame->sample_rate * 2;
	replacement->nb_samples = count * 2;
	df_expect_i32_eq(c->t, 0, av_channel_layout_copy(&replacement->ch_layout, &frame->ch_layout),
	                 "channel layout retained", __FILE__, __LINE__);
	df_expect_i32_eq(c->t, 0, av_frame_get_buffer(replacement, 0), "higher-rate samples allocated", __FILE__, __LINE__);
	for (int i = 0; i < count; ++i)
	{
		for (int channel = 0; channel < 2; ++channel)
		{
			int16_t* destination = (int16_t*)replacement->extended_data[channel];
			destination[i * 2] = source[i * 2 + channel];
			destination[i * 2 + 1] = source[i * 2 + channel];
		}
	}
	av_frame_unref(frame);
	av_frame_move_ref(frame, replacement);
	av_frame_free(&replacement);
}

static void should_follow_midstream_pcm_sample_rate(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_resampling_wave(48000, true, dd_slice_of(path_buf, sizeof path_buf));

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!DD_EXPECT(t, decoder != NULL))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
	                  "changing-rate fixture opened", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);

	av2_midstream_pcm_ctx ctx = {t, 0};
	df_av_set_test_audio_pcm_frame(av2_midstream_pcm_hook, &ctx);

	df_array pcm;
	df_array_init(&pcm, sizeof(int16_t));
	df_av_format_decoder_extract_audio_pcm_range(decoder, 48000, 0.0, 0.5, &df_test_cancel, df_test_cancel_gen, &pcm);

	df_av_set_test_audio_pcm_frame(NULL, NULL);
	df_av_format_decoder_destroy(decoder);

	df_expect_bool_eq(t, true, ctx.frames > 2, "fixture crossed a real decoded-frame format boundary", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, (size_t)48000, pcm.count, "requested stereo duration is retained", __FILE__, __LINE__);
	if (pcm.count >= (size_t)19200 * 2)
	{
		const int16_t* p = (const int16_t*)pcm.p;
		for (size_t frame = 14400; frame < 19200; ++frame)
		{
			df_expect_i32_eq(t, -10000, p[frame * 2], "the signal transition stays at its source timestamp", __FILE__,
			                 __LINE__);
			df_expect_i32_eq(t, 12000, p[frame * 2 + 1], "both channels follow the new input rate", __FILE__, __LINE__);
		}
	}
	df_array_free(&pcm);
}

static void should_keep_resampled_audio_continuous(dd_test* t)
{
	const int32_t output_rate = 48000;
	const int16_t left = 10000;
	const int16_t right = -12000;
	static const int32_t input_rates[] = {44100, 96000};
	static const double starts[] = {0.0, 0.1, 0.0};
	static const double durations[] = {0.25, 0.25, 0.5};

	for (size_t r = 0; r < 2; ++r)
	{
		const int32_t input_rate = input_rates[r];
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = write_resampling_wave(input_rate, false, dd_slice_of(path_buf, sizeof path_buf));

		// Window starts align to both rates so seek rounding cannot masquerade as resampler delay.
		for (size_t w = 0; w < 3; ++w)
		{
			const double start = starts[w];
			const double duration = durations[w];

			df_av_format_decoder* decoder = df_av_format_decoder_create();
			if (!DD_EXPECT(t, decoder != NULL))
			{
				return;
			}
			df_expect_bool_eq(t, true, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
			                  "the PCM fixture opens", __FILE__, __LINE__);
			df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
			df_expect_bool_eq(t, true, df_av_format_decoder_has_audio(decoder), "the fixture carries audio", __FILE__,
			                  __LINE__);

			df_array pcm;
			df_array_init(&pcm, sizeof(int16_t));
			df_av_format_decoder_extract_audio_pcm_range(decoder, output_rate, start, duration, &df_test_cancel,
			                                             df_test_cancel_gen, &pcm);
			df_av_format_decoder_destroy(decoder);

			df_expect_size_eq(t, (size_t)(duration * (double)output_rate) * 2, pcm.count,
			                  "resampling keeps the exact requested stereo length", __FILE__, __LINE__);

			size_t incorrect = 0;
			const int16_t* p = (const int16_t*)pcm.p;
			for (size_t i = 0; i < pcm.count; ++i)
			{
				const int32_t expected = (i % 2 == 0) ? (int32_t)left : (int32_t)right;
				const int32_t diff = (int32_t)p[i] - expected;
				if (diff > 1 || diff < -1)
				{
					incorrect += 1;
				}
			}
			char msg[128];
			(void)snprintf(msg, sizeof msg, "%d Hz audio has no inserted silence at %.3fs or its drained tail",
			               (int)input_rate, start);
			df_expect_size_eq(t, 0, incorrect, msg, __FILE__, __LINE__);
			df_array_free(&pcm);
		}
	}
}

/* ---- Tracker & SID tune tests -------------------------------------------------------------------------------- */

static bool av2_float_fixture_load(void* ctx)
{
	(void)ctx;
	return true;
}

static df_rendered_audio_format av2_float_fixture_format(const void* ctx)
{
	(void)ctx;
	const df_rendered_audio_format f = {48000, 2};
	return f;
}

static uint64_t av2_float_fixture_sample_count(void* ctx)
{
	(void)ctx;
	return 2;
}

static size_t av2_float_fixture_read(void* ctx, uint64_t first, dd_slice_u8 out)
{
	(void)ctx;
	static const float samples[4] = {-1.5f, -0.5f, 0.5f, 1.5f};
	if (first >= 2)
	{
		return 0;
	}
	const size_t count = out.len / (2 * sizeof(float));
	const size_t avail = (size_t)(2 - first);
	const size_t n = count < avail ? count : avail;
	memcpy(out.p, samples + (size_t)first * 2, n * 2 * sizeof(float));
	return n;
}

static dd_string av2_float_fixture_path(const void* ctx)
{
	(void)ctx;
	return df_string_empty();
}

static void av2_float_fixture_describe(void* ctx, df_av_media_info* info)
{
	(void)ctx;
	info->audio_channels = 2;
	info->audio_sample_rate = 48000;
}

static void av2_float_fixture_release(void* ctx)
{
	(void)ctx;
}

static void should_preserve_floating_point_tracker_headroom(dd_test* t)
{
	static const df_pcm_render_ops ops = {
		av2_float_fixture_load, av2_float_fixture_format,   av2_float_fixture_sample_count, av2_float_fixture_read,
		av2_float_fixture_path, av2_float_fixture_describe, av2_float_fixture_release,
	};
	df_rendered_audio_stream* stream = df_rendered_audio_stream_create(&ops, NULL, DF_PCM_SAMPLE_F32);
	if (!DD_EXPECT(t, stream != NULL))
	{
		return;
	}

	df_array wav;
	df_array_init(&wav, sizeof(uint8_t));
	uint64_t largest = 0;
	(void)DD_EXPECT_OK(t, av2_read_whole_stream(t, stream, &wav, &largest));
	df_rendered_audio_stream_destroy(stream);

	df_expect_size_eq(t, 60, wav.count, "two stereo frames are stored as four full-width floats", __FILE__, __LINE__);
	if (wav.count >= 60)
	{
		df_expect_i32_eq(t, 3, (int32_t)wav.p[20], "the stream declares IEEE floating-point PCM", __FILE__, __LINE__);
		df_expect_i32_eq(t, 32, (int32_t)wav.p[34], "no integer quantisation precedes the player's gain", __FILE__,
		                 __LINE__);
		df_expect_f64_eq(t, -1.5, (double)av2_wav_float_sample(&wav, 0), "negative headroom is not clipped", __FILE__,
		                 __LINE__);
		df_expect_f64_eq(t, 1.5, (double)av2_wav_float_sample(&wav, 3), "positive headroom is not clipped", __FILE__,
		                 __LINE__);
	}
	df_array_free(&wav);
}

static dd_string write_test_tracker_module(dd_test* t, int32_t speed, dd_slice_u8 out)
{
	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	(void)df_make_test_tracker_module(speed, &bytes);
	const dd_string path = df_test_temps_next_path(df_cs(".mod"), out);
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&bytes)),
	                  "the generated tracker fixture is written", __FILE__, __LINE__);
	df_array_free(&bytes);
	return path;
}

static void should_play_tracker_modules_directly(dd_test* t)
{
	static const char* const tracker_exts[] = {".mod", "XM", ".s3m", "it", "mtm", "med"};
	for (size_t i = 0; i < sizeof tracker_exts / sizeof tracker_exts[0]; ++i)
	{
		char msg[128];
		(void)snprintf(msg, sizeof msg, "%s uses the native tracker renderer", tracker_exts[i]);
		df_expect_bool_eq(t, true, df_is_tracker_extension(df_cs(tracker_exts[i])), msg, __FILE__, __LINE__);
	}
	static const char* const other_exts[] = {".wav", ".mp3", ".sid", ".txt"};
	for (size_t i = 0; i < sizeof other_exts / sizeof other_exts[0]; ++i)
	{
		char msg[128];
		(void)snprintf(msg, sizeof msg, "%s keeps its existing renderer", other_exts[i]);
		df_expect_bool_eq(t, false, df_is_tracker_extension(df_cs(other_exts[i])), msg, __FILE__, __LINE__);
	}

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_test_tracker_module(t, 1, dd_slice_of(path_buf, sizeof path_buf));

	df_tracker_tune_render* render = df_tracker_tune_render_create(path, NULL);
	if (!DD_EXPECT(t, render != NULL))
	{
		return;
	}
	df_rendered_audio_stream* stream = df_open_tracker_audio_stream(render);
	if (!DD_EXPECT(t, stream != NULL))
	{
		df_tracker_tune_render_release(render);
		return;
	}

	df_expect_bool_eq(t, true, df_rendered_audio_stream_size(stream) > 44, "the native renderer supplies PCM", __FILE__,
	                  __LINE__);
	const df_tracker_tune_details* details = df_tracker_tune_render_details(render);
	df_expect_bool_eq(t, true, details != NULL, "module details are published whole", __FILE__, __LINE__);
	if (details != NULL)
	{
		df_expect_text_ieq(t, df_cs("Diffractor tracker"), details->title, "the module title is not a WAV title",
		                   __FILE__, __LINE__);
		df_expect_size_eq(t, 4, details->channels.count, "four tracker channels", __FILE__, __LINE__);
		df_expect_size_eq(t, 31, details->samples.count, "the module sample bank", __FILE__, __LINE__);
		if (details->samples.count > 0)
		{
			df_expect_text_ieq(t, df_cs("Triangle"), *(const dd_string*)df_array_at(&details->samples, 0),
			                   "the named sample", __FILE__, __LINE__);
		}
		df_expect_i32_eq(t, 1, details->patterns, "one pattern", __FILE__, __LINE__);
		df_expect_size_eq(t, 1, details->orders.count, "one order", __FILE__, __LINE__);
		df_expect_size_eq(t, 31, details->sample_use.count,
		                  "the patterns of a module without instruments name its samples", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, details->instrument_use.count == 0, "so there is no instrument use to read",
		                  __FILE__, __LINE__);
		if (details->sample_use.count == 31)
		{
			const df_tracker_bank_use* triangle = (const df_tracker_bank_use*)df_array_at(&details->sample_use, 0);
			df_expect_i32_eq(t, 2, triangle->notes, "the sample is played twice", __FILE__, __LINE__);
			df_expect_i32_eq(t, 4, triangle->highest - triangle->lowest, "from C to the E above it", __FILE__,
			                 __LINE__);
			df_expect_i32_eq(t, 1, triangle->channels, "on one channel", __FILE__, __LINE__);
			bool others_unused = true;
			for (size_t i = 1; i < details->sample_use.count; ++i)
			{
				const df_tracker_bank_use* u = (const df_tracker_bank_use*)df_array_at(&details->sample_use, i);
				if (u->notes != 0 || u->channels != 0)
				{
					others_unused = false;
					break;
				}
			}
			df_expect_bool_eq(t, true, others_unused, "and no other sample is played", __FILE__, __LINE__);
		}
	}

	df_array wav;
	df_array_init(&wav, sizeof(uint8_t));
	uint64_t largest = 0;
	if (!DD_EXPECT_OK(t, av2_read_whole_stream(t, stream, &wav, &largest)))
	{
		df_array_free(&wav);
		df_rendered_audio_stream_destroy(stream);
		df_tracker_tune_details_release(details);
		df_tracker_tune_render_release(render);
		return;
	}
	df_expect_bool_eq(t, true, largest <= 8192, "read-ahead stays short enough for channel controls", __FILE__,
	                  __LINE__);
	if (wav.count > 44)
	{
		df_expect_i32_eq(t, 2, (int32_t)wav.p[22], "the renderer supplies stereo PCM", __FILE__, __LINE__);
		df_expect_i32_eq(t, 32, (int32_t)wav.p[34], "tracker mixing retains floating-point headroom", __FILE__,
		                 __LINE__);
		float peak = 0.0f;
		const size_t nfloats = (wav.count - 44) / sizeof(float);
		for (size_t i = 0; i < nfloats; ++i)
		{
			const float s = fabsf(av2_wav_float_sample(&wav, i));
			if (s > peak)
			{
				peak = s;
			}
		}
		df_expect_bool_eq(t, true, peak > 0.01f, "the sample sounds", __FILE__, __LINE__);

		uint8_t again[4001];
		df_expect_u64_eq(t, 4001,
		                 (uint64_t)df_rendered_audio_stream_read_at(stream, 1001, dd_slice_of(again, sizeof again)),
		                 "stereo reads can start and end inside a frame", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, wav.count >= 1001u + sizeof again && memcmp(again, wav.p + 1001, sizeof again) == 0,
		                  "unaligned cached reads retain both channels", __FILE__, __LINE__);
	}
	df_array_free(&wav);
	df_rendered_audio_stream_destroy(stream);

	df_tracker_frame_state state;
	df_tracker_frame_state_init(&state);
	df_expect_bool_eq(t, true, df_tracker_tune_render_frame_at(render, 0.3, &state),
	                  "a rendered position has a monitor snapshot", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, state.order, "the playing order", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, state.row > 0 && state.row < 64, "the playhead advances through pattern rows", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 4, state.levels.count, "one meter per channel", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, state.pattern != NULL && state.pattern->rows == 64,
	                  "the pattern is available without calling the decoder on the UI", __FILE__, __LINE__);
	if (state.pattern != NULL && state.pattern->cells.count > 0)
	{
		const df_tracker_pattern_cell* c0 = (const df_tracker_pattern_cell*)df_array_at(&state.pattern->cells, 0);
		df_expect_i32_eq(t, 1, c0->instrument, "the first note plays sample one", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, txt_contains(c0->text, df_cs("01")),
		                  "formatted tracker notation includes its instrument", __FILE__, __LINE__);
	}
	df_tracker_frame_state_free(&state);

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (DD_EXPECT(t, decoder != NULL))
	{
		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
		                  "ordinary decoder callers also use the native bridge", __FILE__, __LINE__);
		df_av_media_info info;
		df_av_media_info_init(&info);
		df_av_format_decoder_info(decoder, &info);
		if (details != NULL)
		{
			df_expect_bool_eq(t, true, dd_string_eq(info.audio_codec, details->type),
			                  "media information describes the module, not PCM", __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, true, info.bitrate == 0, "the generated WAV bit rate is not presented as the module's",
		                  __FILE__, __LINE__);
		df_av_media_info_free(&info);

		df_file_scan_result scanned;
		df_file_scan_result_init(&scanned);
		df_av_format_decoder_extract_metadata(decoder, &scanned, true);
		df_item_metadata properties;
		df_file_scan_result_to_props(&scanned, &properties);
		df_expect_text_ieq(t, df_cs("Diffractor tracker"), df_interned_text(properties.title),
		                   "indexing sees the native module title", __FILE__, __LINE__);
		if (details != NULL)
		{
			df_expect_text_ieq(t, details->tracker, df_interned_text(df_item_details_of(&properties)->encoder),
			                   "the original tracker encoder tag is preserved", __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, true, df_interned_text(df_item_details_of(&properties)->comment).len == 0,
		                  "a module with no song message has no comment: its sample names are listed under the monitor",
		                  __FILE__, __LINE__);
		df_expect_u32_eq(t, 48000u, (uint32_t)df_item_details_of(&properties)->audio_sample_rate,
		                 "native playback preserves the established tracker sample rate", __FILE__, __LINE__);
		df_file_scan_result_free(&scanned);
		df_av_format_decoder_destroy(decoder);
	}

	df_tracker_tune_details_release(details);
	df_tracker_tune_render_release(render);
}

static void should_bound_tracker_history_and_seek_natively(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_test_tracker_module(t, 6, dd_slice_of(path_buf, sizeof path_buf));

	df_tracker_tune_render* render = df_tracker_tune_render_create(path, NULL);
	if (!DD_EXPECT(t, render != NULL))
	{
		return;
	}
	const uint64_t before_read = df_tracker_tune_render_revision(render);
	df_array pcm;
	df_array_init(&pcm, sizeof(float));
	(void)df_array_reserve(&pcm, (size_t)DF_TRACKER_SAMPLE_RATE * 5 * 2);
	pcm.count = (size_t)DF_TRACKER_SAMPLE_RATE * 5 * 2;

	df_expect_size_eq(t, (size_t)DF_TRACKER_SAMPLE_RATE * 5,
	                  df_tracker_tune_render_read(render, 0, dd_slice_f32_make((float*)pcm.p, pcm.count)),
	                  "five seconds render", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tracker_tune_render_revision(render) > before_read,
	                  "a paused monitor can observe newly published audio state", __FILE__, __LINE__);

	df_tracker_frame_state state;
	df_tracker_frame_state_init(&state);
	df_expect_bool_eq(t, false, df_tracker_tune_render_frame_at(render, 0.0, &state),
	                  "old snapshots leave the four-second playback cache", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tracker_tune_render_frame_at(render, 4.0, &state),
	                  "recent pattern state remains available", __FILE__, __LINE__);
	df_expect_size_eq(t, 1000, df_tracker_tune_render_read(render, 0, dd_slice_f32_make((float*)pcm.p, 2000)),
	                  "an earlier seek goes to the native renderer", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tracker_tune_render_frame_at(render, 0.0, &state),
	                  "the new seek publishes its own pattern state", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_tracker_tune_render_frame_at(render, 4.0, &state),
	                  "state from before the seek cannot masquerade as current", __FILE__, __LINE__);
	df_expect_size_eq(t, 1000, df_tracker_tune_render_read(render, 10000, dd_slice_f32_make((float*)pcm.p, 2000)),
	                  "a forward seek also renders natively", __FILE__, __LINE__);
	df_expect_size_eq(t, 1000, df_tracker_tune_render_read(render, 0, dd_slice_f32_make((float*)pcm.p, 2000)),
	                  "a seek never reads uninitialised ring-buffer space", __FILE__, __LINE__);

	df_tracker_frame_state_free(&state);
	df_array_free(&pcm);
	df_tracker_tune_render_release(render);
}

// The monitor scrolls its pattern smoothly through the bar the playing row passes, so the render says how far
// through its row a moment is, and which patterns play either side of the one playing.
static void should_say_where_a_tracker_is_within_its_row(dd_test* t)
{
	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	(void)df_make_test_tracker_module(6, &bytes);
	if (bytes.count > 950)
	{
		bytes.p[950] = 2; // its one pattern, played twice over
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mod"), dd_slice_of(path_buf, sizeof path_buf));
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&bytes)), "the module is written", __FILE__,
	                  __LINE__);
	df_array_free(&bytes);

	df_tracker_tune_render* render = df_tracker_tune_render_create(path, NULL);
	if (!DD_EXPECT(t, render != NULL))
	{
		return;
	}
	df_array pcm;
	df_array_init(&pcm, sizeof(float));
	(void)df_array_reserve(&pcm, (size_t)DF_TRACKER_SAMPLE_RATE * 2);
	pcm.count = (size_t)DF_TRACKER_SAMPLE_RATE * 2;

	for (uint64_t at = 0; at < (uint64_t)DF_TRACKER_SAMPLE_RATE * 9; at += (uint64_t)DF_TRACKER_SAMPLE_RATE)
	{
		df_expect_size_eq(t, (size_t)DF_TRACKER_SAMPLE_RATE,
		                  df_tracker_tune_render_read(render, at, dd_slice_f32_make((float*)pcm.p, pcm.count)),
		                  "a second renders", __FILE__, __LINE__);

		if (at == 0)
		{
			// Six ticks of 20 ms a row.
			int32_t row = -1;
			double progress = 0.0;
			int32_t rows = 0;

			for (double tt = 0.0; tt < 0.6; tt += 0.005)
			{
				df_tracker_frame_state s;
				df_tracker_frame_state_init(&s);
				df_expect_bool_eq(t, true, df_tracker_tune_render_frame_at(render, tt, &s),
				                  "a rendered moment has a snapshot", __FILE__, __LINE__);

				if (s.row == row)
				{
					df_expect_bool_eq(t, true, s.row_progress >= progress, "the moment moves on through its row",
					                  __FILE__, __LINE__);
				}
				else
				{
					if (row >= 0)
					{
						df_expect_bool_eq(t, true, progress > 0.8 && s.row_progress < 0.2,
						                  "and a row starts as the last ends", __FILE__, __LINE__);
					}
					rows += 1;
				}

				row = s.row;
				progress = s.row_progress;
				df_tracker_frame_state_free(&s);
			}

			df_expect_bool_eq(t, true, rows >= 4, "one row after another", __FILE__, __LINE__);

			df_tracker_frame_state first;
			df_tracker_frame_state_init(&first);
			(void)df_tracker_tune_render_frame_at(render, 0.1, &first);
			df_expect_bool_eq(t, true,
			                  first.previous_pattern == NULL && first.next_pattern != NULL &&
			                      first.next_pattern->index == 0,
			                  "the first order has nothing before it, and its pattern again after it", __FILE__,
			                  __LINE__);
			df_tracker_frame_state_free(&first);
		}
	}

	// A pattern of 64 rows lasts 7.68 seconds.
	df_tracker_frame_state second;
	df_tracker_frame_state_init(&second);
	df_expect_bool_eq(t, true, df_tracker_tune_render_frame_at(render, 8.5, &second) && second.order == 1,
	                  "the second order plays", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  second.previous_pattern != NULL && second.previous_row == 63 && second.next_pattern == NULL,
	                  "played on from the first, whose last row went before it, and nothing after it", __FILE__,
	                  __LINE__);
	df_tracker_frame_state_free(&second);

	// A seek lands on the moment it asks for, not on the start of the row the moment falls in.
	df_tracker_frame_state played;
	df_tracker_frame_state_init(&played);
	df_expect_bool_eq(t, true, df_tracker_tune_render_frame_at(render, 8.1, &played), "a moment played to", __FILE__,
	                  __LINE__);

	df_tracker_tune_render* sought = df_tracker_tune_render_create(path, NULL);
	if (DD_EXPECT(t, sought != NULL))
	{
		(void)df_tracker_tune_render_read(sought, (uint64_t)(7.98 * (double)DF_TRACKER_SAMPLE_RATE),
		                                  dd_slice_f32_make((float*)pcm.p, (size_t)DF_TRACKER_SAMPLE_RATE));
		df_tracker_frame_state found;
		df_tracker_frame_state_init(&found);
		df_expect_bool_eq(t, true, df_tracker_tune_render_frame_at(sought, 8.1, &found), "is there to seek to",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  found.order == played.order && found.row == played.row &&
		                      fabs(found.row_progress - played.row_progress) < 0.1,
		                  "and shows the row it played, as far through it", __FILE__, __LINE__);
		df_tracker_frame_state_free(&found);
		df_tracker_tune_render_release(sought);
	}

	df_tracker_frame_state_free(&played);
	df_array_free(&pcm);
	df_tracker_tune_render_release(render);
}

static float av2_tracker_peak(dd_test* t, dd_string path, const df_tracker_channel_mix* mix)
{
	df_tracker_tune_render* render = df_tracker_tune_render_create(path, NULL);
	if (!DD_EXPECT(t, render != NULL))
	{
		return 0.0f;
	}
	if (mix != NULL)
	{
		df_tracker_tune_render_mix(render, mix);
	}
	df_array pcm;
	df_array_init(&pcm, sizeof(float));
	(void)df_array_reserve(&pcm, (size_t)DF_TRACKER_SAMPLE_RATE);
	pcm.count = (size_t)DF_TRACKER_SAMPLE_RATE;
	const size_t got = df_tracker_tune_render_read(render, 0, dd_slice_f32_make((float*)pcm.p, pcm.count));
	df_expect_size_eq(t, pcm.count / 2, got, "the native channel mix renders", __FILE__, __LINE__);
	float result = 0.0f;
	const float* fp = (const float*)pcm.p;
	for (size_t i = 0; i < pcm.count; ++i)
	{
		const float s = fabsf(fp[i]);
		if (s > result)
		{
			result = s;
		}
	}
	df_array_free(&pcm);
	df_tracker_tune_render_release(render);
	return result;
}

static void should_mute_and_solo_tracker_channels(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_test_tracker_module(t, 1, dd_slice_of(path_buf, sizeof path_buf));

	df_expect_bool_eq(t, true, av2_tracker_peak(t, path, NULL) > 0.01f, "the first channel is audible", __FILE__,
	                  __LINE__);

	df_tracker_channel_mix muted;
	df_tracker_channel_mix_init(&muted);
	static const uint8_t mute_flags[4] = {1, 0, 0, 0};
	(void)df_array_append(&muted.muted, dd_view_u8_make(mute_flags, sizeof mute_flags));
	muted.solo = -1;

	df_expect_bool_eq(t, true, av2_tracker_peak(t, path, &muted) == 0.0f, "muting the sounding channel silences it",
	                  __FILE__, __LINE__);
	muted.solo = 0;
	df_expect_bool_eq(t, true, av2_tracker_peak(t, path, &muted) > 0.01f,
	                  "solo takes precedence over mute, as in the SID monitor", __FILE__, __LINE__);
	muted.solo = 1;
	df_expect_bool_eq(t, true, av2_tracker_peak(t, path, &muted) == 0.0f,
	                  "soloing an empty channel silences the other channels", __FILE__, __LINE__);

	// A change of mix applies to what is rendered after it. What was rendered before is still to be heard, and the
	// monitor still shows where it is.
	df_tracker_tune_render* render = df_tracker_tune_render_create(path, NULL);
	if (DD_EXPECT(t, render != NULL))
	{
		df_array pcm;
		df_array_init(&pcm, sizeof(float));
		(void)df_array_reserve(&pcm, (size_t)DF_TRACKER_SAMPLE_RATE);
		pcm.count = (size_t)DF_TRACKER_SAMPLE_RATE;
		(void)df_tracker_tune_render_read(render, 0, dd_slice_f32_make((float*)pcm.p, (size_t)DF_TRACKER_SAMPLE_RATE));
		df_tracker_tune_render_mix(render, &muted);
		(void)df_tracker_tune_render_read(render, (uint64_t)DF_TRACKER_SAMPLE_RATE / 2,
		                                  dd_slice_f32_make((float*)pcm.p, (size_t)DF_TRACKER_SAMPLE_RATE / 5));
		df_tracker_frame_state state;
		df_tracker_frame_state_init(&state);
		df_expect_bool_eq(t, true, df_tracker_tune_render_frame_at(render, 0.25, &state),
		                  "a mix change keeps what is still to be heard in view", __FILE__, __LINE__);
		df_tracker_frame_state_free(&state);
		df_array_free(&pcm);
		df_tracker_tune_render_release(render);
	}
	df_tracker_channel_mix_free(&muted);
}

static dd_string isolated_tracker_path;
static const char tracker_fixture_case[] = "Should play the requested tracker fixture";

int df_test_run_tracker_fixture(dd_string path)
{
	if (sys_path_folder(path).len == 0 || path.len >= DF_PATH_CAP ||
	    !df_is_tracker_extension(sys_path_extension(path)) || memchr(path.p, '*', path.len) != NULL ||
	    memchr(path.p, '?', path.len) != NULL)
	{
		(void)sys_console_write_text(
			SYS_STREAM_ERR, df_cs("Use -test-tracker-fixture:<path to one tracker file> as the only argument.\n"),
			NULL);
		return 2;
	}
	isolated_tracker_path = path;
	const int result = df_test_run_filter(df_cs(tracker_fixture_case));
	isolated_tracker_path = df_string_empty();
	return result;
}

static void expect_tracker_items_audio(dd_test* t, df_av_session* ses, df_tracker_tune_render* render,
                                       df_audio_buffer* pcm, df_audio_buffer* vis, double wanted)
{
	const int32_t generation = df_av_session_seek_generation(ses);
	for (int i = 0; i < 32 && (df_audio_buffer_generation(pcm) != generation ||
	                           df_audio_buffer_used_bytes(pcm) < DF_TRACKER_SAMPLE_RATE * sizeof(float));
	     ++i)
	{
		df_av_session_process_io(ses, NULL, NULL, NULL, NULL);
		df_av_session_process_audio(ses, pcm, vis, NULL, NULL);
	}

	const dd_view_u8 audio = df_audio_buffer_cdata(pcm);
	const double at = df_audio_buffer_start_time(pcm);
	df_expect_bool_eq(t, true, df_audio_buffer_generation(pcm) == generation && audio.len > 0,
	                  "Items decodes audio for the current seek", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabs(at - wanted) < 0.15, "Items decodes near the requested playback position", __FILE__,
	                  __LINE__);
	bool nonzero = false;
	bool finite = true;
	for (size_t i = 0; i + sizeof(float) <= audio.len; i += sizeof(float))
	{
		float s;
		memcpy(&s, audio.p + i, sizeof s);
		finite = finite && isfinite(s);
		nonzero = nonzero || s != 0.0f;
	}
	df_expect_bool_eq(t, true, finite && nonzero, "Items produces finite, audible PCM without an audio device",
	                  __FILE__, __LINE__);

	df_tracker_frame_state frame;
	df_tracker_frame_state_init(&frame);
	df_expect_bool_eq(t, true,
	                  df_tracker_tune_render_frame_at(render, at, &frame) && frame.pattern != NULL && frame.row >= 0 &&
	                      frame.row < frame.pattern->rows,
	                  "the display's tracker follows the decoded audio", __FILE__, __LINE__);
	df_tracker_frame_state_free(&frame);
}

static void play_tracker_in_items(dd_test* t, dd_string path, const df_tracker_tune_details* details)
{
	struct
	{
		df_view_state state;
		df_settings settings;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_av_player* player = df_make_test_player();
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (DD_EXPECT(t, player != NULL && folder != NULL))
	{
		folder->path = sys_path_folder(path);
		df_index_file* file = df_index_folder_files_to_fill(folder);
		file->name = df_interned_of(sys_path_file_name(path));
		file->ft = df_files_file_type_from_name(df_interned_text(file->name));

		df_item item;
		df_item_init_file(&item, folder, file);
		df_view_state_init(&storage->state, NULL, player);
		df_display_state* display = storage->state.display;
		if (DD_EXPECT(t, display != NULL && df_listing_add(&storage->state.listing, &item) != NULL))
		{
			memset(&storage->settings, 0, sizeof storage->settings);
			storage->settings.media_volume = 1000;
			df_settings_set_test_instance(&storage->settings);
			df_view_state_set_test_instance(&storage->state);
			display->item1_key = item.key;
			df_view_state_open_av_session(&storage->state, display, &item, false, -1, -1, false, NULL, false, 0.0);
			(void)df_av_player_run_queued_commands(player);
			df_av_session* ses = display->session;
			if (DD_EXPECT(t, ses != NULL && display->tracker != NULL))
			{
				df_expect_bool_eq(t, true,
				                  df_av_session_has_audio(ses) && !df_av_session_has_video(ses) &&
				                      dd_string_eq(display->player_media_info.audio_codec, details->type),
				                  "Items publishes an audio-only session with the tracker codec", __FILE__, __LINE__);
				df_expect_bool_eq(t, true, df_av_session_state(ses) == DF_AV_PLAY_PAUSED,
				                  "the manual open starts paused", __FILE__, __LINE__);

				df_audio_info fmt = {.sample_rate = DF_TRACKER_SAMPLE_RATE,
				                     .sample_fmt = DF_AUDIO_SAMPLE_SIGNED_FLOAT,
				                     .channel_layout = df_av_get_def_channel_layout(2)};
				df_audio_buffer pcm;
				df_audio_buffer vis;
				df_audio_buffer_init_empty(&pcm);
				df_audio_buffer_init_empty(&vis);
				df_audio_buffer_init(&pcm, &fmt);
				df_audio_buffer_init(&vis, &fmt);
				df_av_player_play(player, ses);
				(void)df_av_player_run_queued_commands(player);
				df_expect_bool_eq(t, true, df_av_session_is_playing(ses), "the queued play starts playback", __FILE__,
				                  __LINE__);
				expect_tracker_items_audio(t, ses, display->tracker, &pcm, &vis, 0.0);

				const int32_t initial_gen = df_av_session_seek_generation(ses);
				const double middle = details->duration * 0.5;
				df_av_player_seek(player, ses, middle, false);
				(void)df_av_player_run_queued_commands(player);
				df_expect_bool_eq(t, true, df_av_session_seek_generation(ses) != initial_gen,
				                  "the queued seek begins a new decode generation", __FILE__, __LINE__);
				expect_tracker_items_audio(t, ses, display->tracker, &pcm, &vis, middle);
				df_av_player_pause(player, ses);
				(void)df_av_player_run_queued_commands(player);
				df_expect_bool_eq(t, true, df_av_session_state(ses) == DF_AV_PLAY_PAUSED,
				                  "the queued pause stops playback", __FILE__, __LINE__);
				df_av_player_close(player, ses, NULL, NULL);
				(void)df_av_player_run_queued_commands(player);
				df_expect_bool_eq(t, true, df_av_session_state(ses) == DF_AV_PLAY_CLOSED,
				                  "the queued close closes the session", __FILE__, __LINE__);

				df_audio_buffer_free(&pcm);
				df_audio_buffer_free(&vis);
				df_audio_info_free(&fmt);
			}
			df_view_state_set_test_instance(NULL);
			df_settings_set_test_instance(NULL);
		}
		df_view_state_free(&storage->state);
	}
	df_av_player_destroy(player);
	df_index_folder_release(folder);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_play_the_requested_tracker_fixture(dd_test* t)
{
	struct
	{
		float pcm[DF_TRACKER_SAMPLE_RATE / 2];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const bool isolated = isolated_tracker_path.len != 0;
	const dd_string path = isolated ? isolated_tracker_path : df_cs(df_command_line_get()->selection);
	if (path.len == 0 || !df_is_tracker_extension(sys_path_extension(path)))
	{
		dd_test_skip(t, "no tracker fixture requested");
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	df_tracker_tune_render* render = df_tracker_tune_render_create(path, NULL);
	if (!DD_EXPECT(t, render != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_expect_bool_eq(t, true, df_tracker_tune_render_load(render), "the requested module loads directly", __FILE__,
	                  __LINE__);
	const df_tracker_tune_details* details = df_tracker_tune_render_details(render);
	const bool playable = details != NULL && isfinite(details->duration) && details->duration > 0.0 &&
	                      details->channels.count > 0;
	df_expect_bool_eq(t, true, playable, "the real module has a playable timeline", __FILE__, __LINE__);

	if (playable)
	{
		float peak = 0.0f;
		bool finite = true;
		static const double fractions[3] = {0.0, 0.5, 0.9};
		const uint64_t total_samples = df_tracker_tune_render_sample_count(render);

		for (size_t f = 0; f < 3; ++f)
		{
			const uint64_t first = (uint64_t)(details->duration * fractions[f] * (double)DF_TRACKER_SAMPLE_RATE);
			const size_t avail = total_samples > first ? (size_t)(total_samples - first) : 0;
			const size_t capacity = sizeof storage->pcm / sizeof storage->pcm[0] / 2;
			const size_t count = capacity < avail ? capacity : avail;
			const size_t got = df_tracker_tune_render_read(render, first, dd_slice_f32_make(storage->pcm, count * 2));
			df_expect_bool_eq(t, true, got > 0 && got <= count, "native start, middle and late seeks produce PCM",
			                  __FILE__, __LINE__);
			for (size_t i = 0; i < got * 2 && i < count * 2; ++i)
			{
				const float s = fabsf(storage->pcm[i]);
				finite = finite && isfinite(s);
				if (s > peak)
				{
					peak = s;
				}
			}
			df_tracker_frame_state frame;
			df_tracker_frame_state_init(&frame);
			df_expect_bool_eq(t, true,
			                  df_tracker_tune_render_frame_at(render,
			                                                  (double)(first + got / 2) /
			                                                      (double)DF_TRACKER_SAMPLE_RATE,
			                                                  &frame),
			                  "the pattern follows the audio after each seek", __FILE__, __LINE__);
			df_expect_size_eq(t, details->channels.count, frame.levels.count, "every real tracker channel has a meter",
			                  __FILE__, __LINE__);
			df_expect_bool_eq(t, true, frame.pattern != NULL && frame.row >= 0 && frame.row < frame.pattern->rows,
			                  "the native playhead names a real pattern row", __FILE__, __LINE__);
			if (frame.pattern != NULL)
			{
				df_expect_size_eq(t, (size_t)frame.pattern->rows * (size_t)frame.pattern->channels,
				                  frame.pattern->cells.count, "the published pattern contains every channel and row",
				                  __FILE__, __LINE__);
			}
			df_tracker_frame_state_free(&frame);
		}
		df_expect_bool_eq(t, true, finite && peak > 0.0f, "native seeks produce finite, non-silent PCM", __FILE__,
		                  __LINE__);

		df_av_format_decoder* decoder = df_av_format_decoder_create();
		if (DD_EXPECT(t, decoder != NULL))
		{
			df_expect_bool_eq(t, true, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
			                  "the ordinary player path opens the real module", __FILE__, __LINE__);
			df_av_media_info info;
			df_av_media_info_init(&info);
			df_av_format_decoder_info(decoder, &info);
			df_expect_bool_eq(t, true, dd_string_eq(info.audio_codec, details->type),
			                  "player information identifies the original tracker format", __FILE__, __LINE__);
			df_av_media_info_free(&info);
			df_av_format_decoder_destroy(decoder);
		}

		if (isolated)
		{
			play_tracker_in_items(t, path, details);
		}

		const dd_string name = sys_path_file_name(path);
		char note[256];
		(void)snprintf(note, sizeof note, "Tracker fixture: %.*s, %zu channels, %zu samples, %.2fs, peak %.3f",
		               (int)name.len, (const char*)name.p, details->channels.count, details->samples.count,
		               details->duration, (double)peak);
		dd_test_note(t, note);
	}
	df_tracker_tune_details_release(details);
	df_tracker_tune_render_release(render);
	dd_free(t->alloc, storage, sizeof *storage);
}

static dd_string write_test_sid_tune(dd_test* t, dd_view_u8 tune, dd_slice_u8 out)
{
	const dd_string path = df_test_temps_next_path(df_cs(".sid"), out);
	df_expect_bool_eq(t, true, df_test_write_file(path, tune), "the tune is written", __FILE__, __LINE__);
	return path;
}

static void should_play_a_sid_tune_through_its_wav_stream(dd_test* t)
{
	df_array tune;
	df_array_init(&tune, sizeof(uint8_t));
	(void)df_make_test_sid_tune(&tune);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_test_sid_tune(t, df_array_bytes(&tune), dd_slice_of(path_buf, sizeof path_buf));
	df_array_free(&tune);

	df_av_sid_render* render = df_own_sid_render(path, 0, 2.0);
	if (!DD_EXPECT(t, render != NULL))
	{
		return;
	}
	df_rendered_audio_stream* stream = df_open_sid_audio_stream(render);
	if (!DD_EXPECT(t, stream != NULL))
	{
		df_av_sid_render_release(render);
		return;
	}

	df_expect_bool_eq(t, true, df_is_rendered_audio_stream(stream), "the stream is natively rendered", __FILE__,
	                  __LINE__);
	const size_t samples = (size_t)2 * C64_SID_SAMPLE_RATE;
	const uint64_t expected_size = (uint64_t)(44 + samples * 2);
	df_expect_u64_eq(t, expected_size, df_rendered_audio_stream_size(stream),
	                 "the WAV holds the tune's span as 16-bit mono", __FILE__, __LINE__);

	const c64_sid_details details = c64_sid_render_details(df_av_sid_render_handle(render));
	df_expect_text_ieq(t, df_cs("Diffractor Test Tune"), df_cs(details.title), "the tune's title", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Test Author"), df_cs(details.author), "its author", __FILE__, __LINE__);
	df_expect_u32_eq(t, 2u, details.song, "the tune the file starts on plays", __FILE__, __LINE__);
	df_expect_u32_eq(t, 3u, details.songs, "the file's tunes", __FILE__, __LINE__);

	df_array wav;
	df_array_init(&wav, sizeof(uint8_t));
	uint64_t largest_read = 0;
	if (!DD_EXPECT_OK(t, av2_read_whole_stream(t, stream, &wav, &largest_read)) ||
	    !DD_EXPECT(t, (uint64_t)wav.count >= expected_size))
	{
		df_array_free(&wav);
		df_rendered_audio_stream_destroy(stream);
		df_av_sid_render_release(render);
		return;
	}
	df_expect_u64_eq(t, df_rendered_audio_stream_size(stream), (uint64_t)wav.count,
	                 "the stream reads to its declared size", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, largest_read <= 8192, "a read hands the demuxer only a moment of audio", __FILE__,
	                  __LINE__);
	if (wav.count >= 44)
	{
		df_expect_text_eq(t, df_cs("RIFF"), dd_string_make(wav.p, 4), "RIFF form", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("WAVE"), dd_string_make(wav.p + 8, 4), "WAVE form", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("data"), dd_string_make(wav.p + 36, 4), "data chunk", __FILE__, __LINE__);
	}

	const int32_t peak = av2_peak_of(&wav, C64_SID_SAMPLE_RATE / 2, C64_SID_SAMPLE_RATE);
	df_expect_bool_eq(t, true, peak > 1000, "the tune sounds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, av2_peak_of(&wav, samples - 100, samples) * 20 < peak, "the tune fades out at its end",
	                  __FILE__, __LINE__);

	// Going back is a copy of what was rendered, byte for byte, and another render of the same tune
	// renders the same sound.
	uint8_t again[4000];
	df_expect_u64_eq(t, 4000,
	                 (uint64_t)df_rendered_audio_stream_read_at(stream, 1001, dd_slice_of(again, sizeof again)),
	                 "a read after seeking back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, wav.count >= 5001 && memcmp(again, wav.p + 1001, sizeof again) == 0,
	                  "reads what was read before", __FILE__, __LINE__);

	df_av_sid_render* render2 = df_own_sid_render(path, 0, 2.0);
	df_rendered_audio_stream* stream2 = render2 != NULL ? df_open_sid_audio_stream(render2) : NULL;
	if (stream2 != NULL)
	{
		df_array second;
		df_array_init(&second, sizeof(uint8_t));
		uint64_t ignored = 0;
		(void)DD_EXPECT_OK(t, av2_read_whole_stream(t, stream2, &second, &ignored));
		df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&second), df_array_bytes(&wav)),
		                  "a tune renders the same every time", __FILE__, __LINE__);
		df_array_free(&second);
		df_rendered_audio_stream_destroy(stream2);
	}
	df_av_sid_render_release(render2);

	c64_sid_frame_state frame;
	df_expect_bool_eq(t, true, c64_sid_render_frame_at(df_av_sid_render_handle(render), 1.0, &frame),
	                  "a rendered frame has the chip's state", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0x0F, (int32_t)(frame.regs[0x18] & 0x0Fu), "the volume the tune set", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0x21, (int32_t)frame.regs[0x04], "voice 1 saws with its gate on", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, frame.writes[0] >= 1, "the play routine writes the frequency every frame", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, frame.envelope[0] > 0, "voice 1 is sounding", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, c64_sid_render_frame_at(df_av_sid_render_handle(render), 5.0, &frame),
	                  "nothing past the end", __FILE__, __LINE__);

	int16_t scope[512];
	df_expect_size_eq(t, 512,
	                  c64_sid_render_samples_before(df_av_sid_render_handle(render), 1.0,
	                                                dd_slice_i16_make(scope, 512)),
	                  "the samples behind a playback position", __FILE__, __LINE__);
	size_t matching = 0;
	for (size_t i = 0; i < 512; ++i)
	{
		if (scope[i] == av2_wav_sample(&wav, (size_t)C64_SID_SAMPLE_RATE - 512 + i))
		{
			matching += 1;
		}
	}
	df_expect_size_eq(t, 512, matching, "are the samples that play up to it", __FILE__, __LINE__);

	df_array_free(&wav);
	df_rendered_audio_stream_destroy(stream);
	df_av_sid_render_release(render);
}

static int32_t av2_sid_render_with(dd_test* t, dd_string path, c64_sid_voice_mix mix)
{
	df_av_sid_render* render = df_own_sid_render(path, 0, 1.0);
	if (!DD_EXPECT(t, render != NULL))
	{
		return 0;
	}
	c64_sid_render_mix(df_av_sid_render_handle(render), mix);
	df_rendered_audio_stream* stream = df_open_sid_audio_stream(render);
	df_array wav;
	df_array_init(&wav, sizeof(uint8_t));
	uint64_t ignored = 0;
	int32_t peak = 0;
	if (DD_EXPECT(t, stream != NULL))
	{
		if (DD_EXPECT_OK(t, av2_read_whole_stream(t, stream, &wav, &ignored)) &&
		    DD_EXPECT(t, wav.count >= 44u + (size_t)C64_SID_SAMPLE_RATE))
		{
			peak = av2_peak_of(&wav, C64_SID_SAMPLE_RATE / 4, C64_SID_SAMPLE_RATE / 2);
		}
		df_rendered_audio_stream_destroy(stream);
	}
	df_array_free(&wav);
	df_av_sid_render_release(render);
	return peak;
}

static void should_silence_a_muted_sid_voice(dd_test* t)
{
	df_array tune;
	df_array_init(&tune, sizeof(uint8_t));
	(void)df_make_test_sid_tune(&tune);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_test_sid_tune(t, df_array_bytes(&tune), dd_slice_of(path_buf, sizeof path_buf));
	df_array_free(&tune);

	const c64_sid_voice_mix base_mix = {{false, false, false}, -1};
	const int32_t sounding = av2_sid_render_with(t, path, base_mix);

	c64_sid_voice_mix muted = {{true, false, false}, -1};
	c64_sid_voice_mix solo_other = {{false, false, false}, 1};
	c64_sid_voice_mix solo_own = {{true, false, false}, 0};

	df_expect_bool_eq(t, true, sounding > 1000, "the tune's one voice sounds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, av2_sid_render_with(t, path, muted) * 20 < sounding, "muting the voice silences it",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, av2_sid_render_with(t, path, solo_other) * 20 < sounding,
	                  "a solo of another voice silences it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, av2_sid_render_with(t, path, solo_own) > sounding / 2,
	                  "a voice's own solo wins over its mute", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  !c64_sid_voice_is_silent(solo_own, 0) && c64_sid_voice_is_silent(solo_own, 1) &&
	                      c64_sid_voice_is_silent(solo_own, 2),
	                  "a solo silences the rest", __FILE__, __LINE__);
}

static c64_sid_length checked_sid_scan(dd_test* t, dd_view_u8 tune, double seconds)
{
	c64_sid_length length = {C64_SID_END_UNKNOWN, 0.0};
	const c64_roms roms = c64_roms_builtin();
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 1024 * 1024);
	const dd_status st = c64_sid_scan_length(tune, 0, seconds, &roms, NULL, &scratch, &length);
	dd_arena_free(&scratch);
	df_expect_bool_eq(t, true, st == DD_OK, "the in-memory tune scans", __FILE__, __LINE__);
	return length;
}

static void av2_check_sid_render_end(dd_test* t, dd_view_u8 tune, double expected_end, const char* what,
                                     df_av_sid_render** out_render, df_array* out_wav)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_test_sid_tune(t, tune, dd_slice_of(path_buf, sizeof path_buf));
	df_av_sid_render* render = df_own_sid_render(path, 0, (double)C64_SID_STREAM_SECONDS);
	if (!DD_EXPECT(t, render != NULL))
	{
		return;
	}
	char msg[128];
	(void)snprintf(msg, sizeof msg, "%s: the span every tune is given first", what);
	df_expect_f64_eq(t, (double)C64_SID_TUNE_SECONDS, c64_sid_render_end_seconds(df_av_sid_render_handle(render)), msg,
	                 __FILE__, __LINE__);
	(void)snprintf(msg, sizeof msg, "%s: the end is found", what);
	df_expect_bool_eq(t, true, df_finish_sid_length(render, &df_test_cancel, df_test_cancel_gen), msg, __FILE__,
	                  __LINE__);
	const double end_seconds = c64_sid_render_end_seconds(df_av_sid_render_handle(render));
	(void)snprintf(msg, sizeof msg, "%s: and kept", what);
	df_expect_bool_eq(t, true,
	                  c64_sid_render_end_found(df_av_sid_render_handle(render)) &&
	                      fabs(end_seconds - expected_end) < 0.25,
	                  msg, __FILE__, __LINE__);

	df_rendered_audio_stream* stream = df_open_sid_audio_stream(render);
	const size_t samples = (size_t)((expected_end + 1.0) * (double)C64_SID_SAMPLE_RATE);
	const size_t total = 44 + samples * 2;
	df_array wav;
	df_array_init(&wav, sizeof(uint8_t));
	(void)df_array_reserve(&wav, total);
	wav.count = total;
	size_t read = 0;
	while (stream != NULL && read < total)
	{
		const size_t n = df_rendered_audio_stream_read_at(stream, (uint64_t)read,
		                                                  dd_slice_of(wav.p + read, total - read));
		if (n == 0)
		{
			break;
		}
		read += n;
	}
	df_rendered_audio_stream_destroy(stream);

	(void)snprintf(msg, sizeof msg, "%s: the stream runs on past the end", what);
	df_expect_size_eq(t, total, read, msg, __FILE__, __LINE__);
	(void)snprintf(msg, sizeof msg, "%s: the tune sounds", what);
	df_expect_bool_eq(t, true, av2_peak_of(&wav, C64_SID_SAMPLE_RATE / 4, C64_SID_SAMPLE_RATE) > 1000, msg, __FILE__,
	                  __LINE__);
	const size_t end = (size_t)(end_seconds * (double)C64_SID_SAMPLE_RATE);
	(void)snprintf(msg, sizeof msg, "%s: and is silent after its end", what);
	df_expect_i32_eq(t, 0, av2_peak_of(&wav, end, samples), msg, __FILE__, __LINE__);
	c64_sid_frame_state after_end;
	(void)snprintf(msg, sizeof msg, "%s: without running the tune on past it", what);
	df_expect_bool_eq(t, false, c64_sid_render_frame_at(df_av_sid_render_handle(render), end_seconds + 0.5, &after_end),
	                  msg, __FILE__, __LINE__);

	if (out_render != NULL)
	{
		*out_render = render;
	}
	else
	{
		df_av_sid_render_release(render);
	}
	if (out_wav != NULL)
	{
		*out_wav = wav;
	}
	else
	{
		df_array_free(&wav);
	}
}

// Neither a .sid file nor its format says how long a tune lasts, so it is found by running the tune: to the moment its
// last note has died away, or to where it starts again - and the render ends there, the stream silent after it.
static void should_find_where_a_sid_tune_ends(dd_test* t)
{
	// Four notes of 25 frames each, round and round: the tune starts again every two seconds.
	static const uint8_t repeating_play[] = {
		0xE6, 0xFB, 0xA5, 0xFB, 0xC9, 0x19, 0xD0, 0x06, /* INC $FB, LDA $FB, CMP #25, BNE +6 */
		0xA9, 0x00, 0x85, 0xFB, 0xE6, 0xFC,             /* LDA #0, STA $FB, INC $FC */
		0xA5, 0xFC, 0x29, 0x03, 0xAA,                   /* LDA $FC, AND #3, TAX */
		0xBD, 0x3A, 0x10, 0x8D, 0x01, 0xD4, 0x60,       /* LDA $103A,X, STA $D401, RTS */
		0x10, 0x14, 0x18, 0x1C,                         /* the notes' frequency high bytes */
	};
	// One note, let go after a hundred frames with a release of three quarters of a second.
	static const uint8_t ending_play[] = {
		0xE6, 0xFB, 0xA5, 0xFB, 0xC9, 0x64, 0xD0, 0x0A, /* INC $FB, LDA $FB, CMP #100, BNE +10 */
		0xA9, 0xF9, 0x8D, 0x06, 0xD4,                   /* LDA #$F9, STA $D406: sustain 15, release 9 */
		0xA9, 0x20, 0x8D, 0x04, 0xD4, 0x60,             /* LDA #$20, STA $D404: sawtooth, gate off; RTS */
	};

	df_array repeating;
	df_array ending;
	df_array_init(&repeating, sizeof(uint8_t));
	df_array_init(&ending, sizeof(uint8_t));
	(void)df_make_test_sid_tune_playing(dd_view_u8_make(repeating_play, sizeof repeating_play), &repeating);
	(void)df_make_test_sid_tune_playing(dd_view_u8_make(ending_play, sizeof ending_play), &ending);

	const c64_sid_length repeats = checked_sid_scan(t, df_array_bytes(&repeating), (double)C64_SID_SCAN_SECONDS);
	df_expect_bool_eq(t, true, repeats.how == C64_SID_END_REPEAT, "a tune that goes round is found to repeat", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, repeats.seconds > 1.9 && repeats.seconds < 2.2, "from where it first starts again",
	                  __FILE__, __LINE__);

	const c64_sid_length silent = checked_sid_scan(t, df_array_bytes(&ending), (double)C64_SID_SCAN_SECONDS);
	df_expect_bool_eq(t, true, silent.how == C64_SID_END_SILENT, "a tune that stops is found to fall silent", __FILE__,
	                  __LINE__);
	char msg[128];
	(void)snprintf(msg, sizeof msg, "once its last note has rung out (%.2fs)", silent.seconds);
	df_expect_bool_eq(t, true, silent.seconds > 2.6 && silent.seconds < 2.9, msg, __FILE__, __LINE__);

	const c64_sid_length unscanned = checked_sid_scan(t, df_array_bytes(&repeating), 3.0);
	df_expect_bool_eq(t, true, unscanned.how == C64_SID_END_UNKNOWN, "a repeat not yet heard through is not one",
	                  __FILE__, __LINE__);

	av2_check_sid_render_end(t, df_array_bytes(&ending), silent.seconds, "falls silent", NULL, NULL);

	df_av_sid_render* looped = NULL;
	df_array looped_wav;
	df_array_init(&looped_wav, sizeof(uint8_t));
	av2_check_sid_render_end(t, df_array_bytes(&repeating), repeats.seconds + (double)C64_SID_FADE_SECONDS, "repeats",
	                         &looped, &looped_wav);
	if (looped != NULL)
	{
		const size_t looped_end = (size_t)(c64_sid_render_end_seconds(df_av_sid_render_handle(looped)) *
		                                   (double)C64_SID_SAMPLE_RATE);
		df_expect_bool_eq(t, true,
		                  av2_peak_of(&looped_wav, looped_end - 100, looped_end) * 20 <
		                      av2_peak_of(&looped_wav, C64_SID_SAMPLE_RATE / 4, C64_SID_SAMPLE_RATE),
		                  "a tune that repeats fades out as it starts again", __FILE__, __LINE__);
		df_av_sid_render_release(looped);
	}
	df_array_free(&looped_wav);
	df_array_free(&ending);
	df_array_free(&repeating);
}

// What a tune does on its way through is not its end: a pause it plays on from, a phrase it plays over and over before
// it moves on, or a note its play routine starts again within a frame, which leaves its gate set in every frame.
static void should_not_end_a_sid_tune_part_way(dd_test* t)
{
	// A note, three seconds' pause, another note, then nothing: the counter stops at 255 so the notes come once.
	static const uint8_t pausing_play[] = {
		0xA5, 0xFB, 0xC9, 0xFF, 0xF0, 0x1F,                   /* LDA $FB, CMP #$FF, BEQ to the RTS */
		0xE6, 0xFB, 0xA5, 0xFB,                               /* INC $FB, LDA $FB */
		0xC9, 0x32, 0xD0, 0x05, 0xA9, 0x20, 0x8D, 0x04, 0xD4, /* at 50, gate off */
		0xC9, 0xC8, 0xD0, 0x05, 0xA9, 0x21, 0x8D, 0x04, 0xD4, /* at 200, gate on */
		0xC9, 0xFA, 0xD0, 0x05, 0xA9, 0x20, 0x8D, 0x04, 0xD4, /* at 250, gate off */
		0x60,                                                 /* RTS */
	};
	// Twenty seconds of a two-second phrase, twenty of notes that each come once, round and round: steps of 25
	// frames counted in $FC, the first 40 playing the phrase from the table and the next 40 the step itself.
	static const uint8_t phrase_play[] = {
		0xE6, 0xFB, 0xA5, 0xFB, 0xC9, 0x19, 0xD0, 0x10, /* INC $FB, LDA $FB, CMP #25, BNE to play */
		0xA9, 0x00, 0x85, 0xFB, 0xE6, 0xFC,             /* LDA #0, STA $FB, INC $FC */
		0xA5, 0xFC, 0xC9, 0x50, 0xD0, 0x04,             /* LDA $FC, CMP #80, BNE to play */
		0xA9, 0x00, 0x85, 0xFC,                         /* LDA #0, STA $FC */
		0xA5, 0xFC, 0xC9, 0x28, 0xB0, 0x06,             /* play: LDA $FC, CMP #40, BCS to out */
		0x29, 0x03, 0xAA, 0xBD, 0x48, 0x10,             /* AND #3, TAX, LDA $1048,X */
		0x8D, 0x01, 0xD4, 0x60,                         /* out: STA $D401, RTS */
		0x10, 0x14, 0x18, 0x1C,                         /* the phrase's frequency high bytes */
	};
	// No sustain, so a note dies away in a third of a second unless it is started again, as it is every ten frames by
	// letting go of the gate and taking it again in one call; sixteen notes go round.
	static const uint8_t restarting_play[] = {
		0xA9, 0x08, 0x8D, 0x05, 0xD4,                               /* LDA #$08, STA $D405: attack 0, decay 8 */
		0xA9, 0x00, 0x8D, 0x06, 0xD4,                               /* LDA #$00, STA $D406: sustain 0, release 0 */
		0xE6, 0xFB, 0xA5, 0xFB, 0xC9, 0x0A, 0xD0, 0x19,             /* INC $FB, LDA $FB, CMP #10, BNE to RTS */
		0xA9, 0x00, 0x85, 0xFB,                                     /* LDA #0, STA $FB */
		0xA9, 0x20, 0x8D, 0x04, 0xD4, 0xA9, 0x21, 0x8D, 0x04, 0xD4, /* gate off, gate on */
		0xE6, 0xFC, 0xA5, 0xFC, 0x29, 0x0F, 0x09, 0x10, 0x8D, 0x01, 0xD4, /* the next of sixteen notes */
		0x60,                                                             /* RTS */
	};

	df_array pausing;
	df_array phrase;
	df_array restarting;
	df_array_init(&pausing, sizeof(uint8_t));
	df_array_init(&phrase, sizeof(uint8_t));
	df_array_init(&restarting, sizeof(uint8_t));
	(void)df_make_test_sid_tune_playing(dd_view_u8_make(pausing_play, sizeof pausing_play), &pausing);
	(void)df_make_test_sid_tune_playing(dd_view_u8_make(phrase_play, sizeof phrase_play), &phrase);
	(void)df_make_test_sid_tune_playing(dd_view_u8_make(restarting_play, sizeof restarting_play), &restarting);

	const c64_sid_length paused = checked_sid_scan(t, df_array_bytes(&pausing), (double)C64_SID_SCAN_SECONDS);
	char msg[128];
	(void)snprintf(msg, sizeof msg, "a tune ends after the note that follows its pause (%.2fs)", paused.seconds);
	df_expect_bool_eq(t, true, paused.how == C64_SID_END_SILENT && paused.seconds > 4.8 && paused.seconds < 5.2, msg,
	                  __FILE__, __LINE__);

	const c64_sid_length phrased = checked_sid_scan(t, df_array_bytes(&phrase), (double)C64_SID_SCAN_SECONDS);
	(void)snprintf(msg, sizeof msg, "a phrase played over and over is not the tune starting again (%.2fs)",
	               phrased.seconds);
	df_expect_bool_eq(t, true, phrased.how == C64_SID_END_REPEAT && phrased.seconds > 39.5 && phrased.seconds < 40.5,
	                  msg, __FILE__, __LINE__);

	const c64_sid_length restarted = checked_sid_scan(t, df_array_bytes(&restarting), (double)C64_SID_SCAN_SECONDS);
	(void)snprintf(msg, sizeof msg, "a note started again within a frame still sounds (%.2fs)", restarted.seconds);
	df_expect_bool_eq(t, true,
	                  restarted.how == C64_SID_END_REPEAT && restarted.seconds > 3.0 && restarted.seconds < 3.6, msg,
	                  __FILE__, __LINE__);

	df_array_free(&restarting);
	df_array_free(&phrase);
	df_array_free(&pausing);
}

static void av2_append_apic(df_array* out, uint8_t type, dd_string mime, dd_view_u8 image)
{
	df_array body;
	df_array_init(&body, sizeof(uint8_t));
	uint8_t zero = 0;
	(void)df_array_append(&body, dd_view_u8_make(&zero, 1));
	(void)df_array_append(&body, dd_view_u8_make(mime.p, mime.len));
	const uint8_t mid[3] = {0, type, 0};
	(void)df_array_append(&body, dd_view_u8_make(mid, 3));
	(void)df_array_append(&body, image);

	const uint8_t hdr[4] = {'A', 'P', 'I', 'C'};
	(void)df_array_append(out, dd_view_u8_make(hdr, 4));
	const uint32_t size = (uint32_t)body.count;
	const uint8_t be[6] = {(uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8), (uint8_t)size, 0, 0};
	(void)df_array_append(out, dd_view_u8_make(be, 6));
	(void)df_array_append(out, df_array_bytes(&body));
	df_array_free(&body);
}

static dd_string av2_write_id3_mp3(dd_test* t, dd_view_u8 audio_tail, dd_view_u8 tag_frames, dd_slice_u8 out)
{
	df_array file;
	df_array_init(&file, sizeof(uint8_t));
	const uint32_t size = (uint32_t)tag_frames.len;
	const uint8_t hdr[10] = {
		'I',
		'D',
		'3',
		3,
		0,
		0,
		(uint8_t)((size >> 21) & 0x7Fu),
		(uint8_t)((size >> 14) & 0x7Fu),
		(uint8_t)((size >> 7) & 0x7Fu),
		(uint8_t)(size & 0x7Fu),
	};
	(void)df_array_append(&file, dd_view_u8_make(hdr, 10));
	(void)df_array_append(&file, tag_frames);
	(void)df_array_append(&file, audio_tail);

	const dd_string path = df_test_temps_next_path(df_cs(".mp3"), out);
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&file)), "the tagged fixture is written",
	                  __FILE__, __LINE__);
	df_array_free(&file);
	return path;
}

static ld_size av2_decoder_video_dimensions(dd_test* t, dd_string path)
{
	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!DD_EXPECT(t, decoder != NULL))
	{
		return (ld_size){0, 0};
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
	                  "the tagged fixture opens", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	ld_size dims = {0, 0};
	if (df_av_format_decoder_has_video(decoder))
	{
		df_av_media_info info;
		df_av_media_info_init(&info);
		df_av_format_decoder_info(decoder, &info);
		dims = info.display_dimensions;
		df_av_media_info_free(&info);
	}
	df_av_format_decoder_destroy(decoder);
	return dims;
}

// A store's drawing of a track's waveform, which ID3 types as a bright coloured fish so that players do not take it
// for the cover, is never a file's cover art - not for its tile, and not for the panel playing it. A file with
// only that has none; a front cover beside it is the cover whichever comes first.
static void should_not_take_a_waveform_for_cover_art(dd_test* t)
{
	struct
	{
		uint8_t mp3_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t png_buf[DF_PATH_CAP];
	uint8_t jpg_buf[DF_PATH_CAP];
	const dd_string mp3_path = av2_test_file(df_cs("Games Without Frontiers.mp3"),
	                                         dd_slice_of(storage->mp3_buf, sizeof storage->mp3_buf));
	const dd_string png_path = av2_test_file(df_cs("Cube.png"), dd_slice_of(png_buf, sizeof png_buf));
	const dd_string jpg_path = av2_test_file(df_cs("Small.jpg"), dd_slice_of(jpg_buf, sizeof jpg_buf));

	df_array fixture;
	df_array png;
	df_array jpg;
	df_array_init(&fixture, sizeof(uint8_t));
	df_array_init(&png, sizeof(uint8_t));
	df_array_init(&jpg, sizeof(uint8_t));
	(void)df_test_read_file(mp3_path, &fixture);
	(void)df_test_read_file(png_path, &png);
	(void)df_test_read_file(jpg_path, &jpg);

	if (!df_expect_bool_eq(t, true, fixture.count > 10 && memcmp(fixture.p, "ID3", 3) == 0,
	                       "the fixture's own tag is there to replace", __FILE__, __LINE__))
	{
		df_array_free(&jpg);
		df_array_free(&png);
		df_array_free(&fixture);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	const size_t tag_size = ((size_t)fixture.p[6] << 21) | ((size_t)fixture.p[7] << 14) | ((size_t)fixture.p[8] << 7) |
	                        (size_t)fixture.p[9];
	const size_t audio_start = tag_size + 10 + ((fixture.p[5] & 0x10) != 0 ? 10 : 0);
	const dd_view_u8 audio_tail = dd_view_u8_make(fixture.p + audio_start, fixture.count - audio_start);

	df_files ff;
	(void)df_files_init(&ff);

	{
		df_array tag;
		df_array_init(&tag, sizeof(uint8_t));
		av2_append_apic(&tag, 17, df_cs("image/jpeg"), df_array_bytes(&jpg));
		uint8_t w_buf[DF_PATH_CAP];
		const dd_string waveform = av2_write_id3_mp3(t, audio_tail, df_array_bytes(&tag),
		                                             dd_slice_of(w_buf, sizeof w_buf));
		df_array_free(&tag);

		df_file_scan_result sr = df_ff_scan_file(&ff, waveform, df_string_empty());
		df_expect_bool_eq(t, true, sr.cover_art == NULL, "a waveform alone is no cover art", __FILE__, __LINE__);
		df_file_scan_result_free(&sr);
		const ld_size dims = av2_decoder_video_dimensions(t, waveform);
		df_expect_bool_eq(t, true, dims.width <= 0 || dims.height <= 0, "and the player shows no picture for it",
		                  __FILE__, __LINE__);
	}

	{
		df_array tag;
		df_array_init(&tag, sizeof(uint8_t));
		av2_append_apic(&tag, 17, df_cs("image/jpeg"), df_array_bytes(&jpg));
		av2_append_apic(&tag, 3, df_cs("image/png"), df_array_bytes(&png));
		uint8_t b_buf[DF_PATH_CAP];
		const dd_string both = av2_write_id3_mp3(t, audio_tail, df_array_bytes(&tag), dd_slice_of(b_buf, sizeof b_buf));
		df_array_free(&tag);

		df_file_scan_result sr = df_ff_scan_file(&ff, both, df_string_empty());
		df_expect_bool_eq(t, true,
		                  sr.cover_art != NULL && sr.cover_art->dimensions.width == 128 &&
		                      sr.cover_art->dimensions.height == 128,
		                  "the front cover is, though the waveform comes first", __FILE__, __LINE__);
		df_file_scan_result_free(&sr);
		const ld_size dims = av2_decoder_video_dimensions(t, both);
		df_expect_bool_eq(t, true, dims.width == 128 && dims.height == 128, "and the player shows it", __FILE__,
		                  __LINE__);
	}

	{
		df_array tag;
		df_array_init(&tag, sizeof(uint8_t));
		av2_append_apic(&tag, 0, df_cs("image/png"), df_array_bytes(&png));
		uint8_t o_buf[DF_PATH_CAP];
		const dd_string other = av2_write_id3_mp3(t, audio_tail, df_array_bytes(&tag),
		                                          dd_slice_of(o_buf, sizeof o_buf));
		df_array_free(&tag);

		df_file_scan_result sr = df_ff_scan_file(&ff, other, df_string_empty());
		const ld_size dims = av2_decoder_video_dimensions(t, other);
		df_expect_bool_eq(t, true, sr.cover_art != NULL && dims.width == 128 && dims.height == 128,
		                  "any other picture of the recording is cover art", __FILE__, __LINE__);
		df_file_scan_result_free(&sr);
	}

	df_files_free(&ff);
	df_array_free(&jpg);
	df_array_free(&png);
	df_array_free(&fixture);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool av2_info_has_metadata_value(const df_av_media_info* info, df_metadata_standard standard, dd_string value)
{
	for (size_t i = 0; i < info->metadata.count; ++i)
	{
		const df_metadata_block* block = (const df_metadata_block*)df_array_at(&info->metadata, i);
		if (block->standard == standard)
		{
			for (size_t j = 0; j < block->values.items.count; ++j)
			{
				const df_metadata_kv* kv = (const df_metadata_kv*)df_array_at(&block->values.items, j);
				if (dd_string_eq(kv->value, value))
				{
					return true;
				}
			}
		}
	}
	return false;
}

static void should_decode_a_sid_stream_with_ffmpeg(dd_test* t)
{
	df_array tune;
	df_array_init(&tune, sizeof(uint8_t));
	(void)df_make_test_sid_tune(&tune);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = write_test_sid_tune(t, df_array_bytes(&tune), dd_slice_of(path_buf, sizeof path_buf));
	df_array_free(&tune);

	df_av_sid_render* render = df_own_sid_render(path, 0, 1.5);
	if (!DD_EXPECT(t, render != NULL))
	{
		return;
	}
	df_rendered_audio_stream* stream = df_open_sid_audio_stream(render);
	df_av_sid_render_release(render);
	if (!DD_EXPECT(t, stream != NULL))
	{
		return;
	}

	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!DD_EXPECT(t, decoder != NULL))
	{
		df_rendered_audio_stream_destroy(stream);
		return;
	}
	df_expect_bool_eq(t, true,
	                  df_av_format_decoder_open_reader(decoder, df_rendered_audio_stream_reader(stream), stream, path,
	                                                   DF_MEDIA_INTENT_PLAYBACK),
	                  "FFmpeg opens the tune's stream", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	df_expect_bool_eq(t, true, df_av_format_decoder_has_audio(decoder), "as sound", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_format_decoder_has_video(decoder), "with no picture", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabs(df_av_format_decoder_end_time(decoder) - 1.5) < 0.05, "lasting the tune's span",
	                  __FILE__, __LINE__);

	// Native streams describe the tune at the decoder boundary, not only in the monitor.
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_format_decoder_info(decoder, &info);
	df_expect_bool_eq(t, true, info.bitrate == 0, "the native bridge hides the generated WAV bit rate", __FILE__,
	                  __LINE__);
	df_rendered_audio_stream_describe(stream, &info);
	df_expect_text_ieq(t, df_cs("MOS 6581"), info.audio_codec, "the codec is the chip", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)info.bitrate, "a tune has no bit rate", __FILE__, __LINE__);

	bool has_sid_stream = false;
	for (size_t i = 0; i < info.streams.count; ++i)
	{
		const df_av_stream_info* st = (const df_av_stream_info*)df_array_at(&info.streams, i);
		if (st->type == DF_AV_STREAM_AUDIO && dd_string_eq(st->codec, df_cs("MOS 6581")))
		{
			has_sid_stream = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, has_sid_stream, "nor does its stream play PCM", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, av2_info_has_metadata_value(&info, DF_METADATA_MEDIA, df_cs("Diffractor Test Tune")),
	                  "the tags are the tune's", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, av2_info_has_metadata_value(&info, DF_METADATA_STRUCTURE, df_cs("PSID version 2")),
	                  "and so is the layout", __FILE__, __LINE__);

	df_av_media_info_free(&info);
	df_av_format_decoder_destroy(decoder);
}

static void should_name_sid_notes_and_waveforms(dd_test* t)
{
	// The test tune's A4: the register advances a 24-bit accumulator each cycle of the PAL clock.
	df_expect_text_ieq(t, df_cs("A4"), df_cs(c64_sid_note_name(0x1D45, 985248).text), "A above middle C", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("C4"), df_cs(c64_sid_note_name(0x1167, 985248).text), "middle C", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(""), df_cs(c64_sid_note_name(0, 985248).text), "a stopped oscillator plays no note",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("TRI"), df_cs(c64_sid_waveform_name(0x11).text), "triangle", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("SAW+PULSE"), df_cs(c64_sid_waveform_name(0x61).text), "combined waveforms", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("NOISE"), df_cs(c64_sid_waveform_name(0x80).text), "noise", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("OFF"), df_cs(c64_sid_waveform_name(0x08).text), "test bit alone", __FILE__, __LINE__);
}

/* ---- Commodore 64 tests -------------------------------------------------------------------------------------- */

static c64_machine* av2_make_c64_machine(dd_test* t)
{
	c64_config config = {0};
	config.roms = c64_roms_builtin();
	c64_machine* machine = NULL;
	df_expect_bool_eq(t, true, c64_machine_create(&config, df_alloc(), &machine) == DD_OK, "a machine is made",
	                  __FILE__, __LINE__);
	return machine;
}

static bool av2_c64_screen_shows(const c64_machine* m, dd_string text)
{
	uint8_t screen[1000];
	for (size_t i = 0; i < sizeof screen; ++i)
	{
		screen[i] = c64_machine_peek(m, (uint16_t)(0x0400 + i));
	}
	if (text.len > sizeof screen)
	{
		return false;
	}
	for (size_t at = 0; at + text.len <= sizeof screen; ++at)
	{
		bool match = true;
		for (size_t j = 0; j < text.len; ++j)
		{
			const char c = (char)text.p[j];
			const uint8_t code = (uint8_t)(c >= 'A' && c <= 'Z' ? c - 'A' + 1 : c);
			if ((screen[at + j] & 0x7Fu) != code)
			{
				match = false;
				break;
			}
		}
		if (match)
		{
			return true;
		}
	}
	return false;
}

static bool av2_run_c64_until(c64_session* session, c64_machine* m, dd_string text, int32_t frames)
{
	int16_t pcm[C64_SESSION_FRAME_SAMPLES];
	for (int32_t i = 0; i < frames; ++i)
	{
		if (av2_c64_screen_shows(m, text))
		{
			return true;
		}
		size_t samples = 0;
		(void)c64_session_frame(session, m, dd_slice_i16_make(pcm, C64_SESSION_FRAME_SAMPLES), (i % 8) == 0, &samples);
	}
	return av2_c64_screen_shows(m, text);
}

static dd_string av2_write_c64_test_file(dd_test* t, dd_view_u8 bytes, dd_string extension, dd_slice_u8 out)
{
	const dd_string path = df_test_temps_next_path(extension, out);
	df_expect_bool_eq(t, true, df_test_write_file(path, bytes), "the fixture is written", __FILE__, __LINE__);
	return path;
}

static c64_session* av2_create_c64_session(dd_string path, dd_string entry)
{
	c64_session_config sc = {0};
	sc.path = path;
	sc.entry = dd_view_u8_make(entry.p, entry.len);
	sc.roms = c64_roms_builtin();
	sc.alloc = df_alloc();
	c64_session* session = NULL;
	if (c64_session_create(&sc, df_alloc(), &session) != DD_OK)
	{
		return NULL;
	}
	return session;
}

// A disk's row runs the file it names, typed in as a user would: LOAD"name",8,1 and RUN. The machine's
// pictures are published whole as it goes.
static void should_run_a_commodore_64_disks_program(dd_test* t)
{
	static const uint8_t notes_bytes[2] = {'N', 'O'};
	df_array hello_prg;
	df_array other_prg;
	df_array_init(&hello_prg, sizeof(uint8_t));
	df_array_init(&other_prg, sizeof(uint8_t));
	(void)df_make_test_c64_program(df_cs("HI FROM THE DISK"), &hello_prg);
	(void)df_make_test_c64_program(df_cs("THE WRONG ONE"), &other_prg);

	const df_test_c64_file disk_files[3] = {
		{DD_STR("NOTES"), 0x81, {notes_bytes, sizeof notes_bytes}},
		{DD_STR("HELLO"), 0x82, df_array_bytes(&hello_prg)},
		{DD_STR("OTHER"), 0x82, df_array_bytes(&other_prg)},
	};
	df_array d64;
	df_array_init(&d64, sizeof(uint8_t));
	(void)df_make_test_d64((df_test_c64_file_view){disk_files, 3}, &d64);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = av2_write_c64_test_file(t, df_array_bytes(&d64), df_cs(".d64"),
	                                               dd_slice_of(path_buf, sizeof path_buf));
	df_array_free(&d64);
	df_array_free(&other_prg);
	df_array_free(&hello_prg);

	c64_session* session = av2_create_c64_session(path, df_cs("HELLO"));
	c64_machine* machine = av2_make_c64_machine(t);
	if (session != NULL && machine != NULL)
	{
		df_expect_bool_eq(t, true, c64_session_boot(session, machine) == DD_OK, "the disk boots", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, av2_run_c64_until(session, machine, df_cs("HI FROM THE DISK"), 1000),
		                  "the program the row names runs", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, av2_c64_screen_shows(machine, df_cs("THE WRONG ONE")),
		                  "and not another the disk holds", __FILE__, __LINE__);

		df_image* picture = df_image_create(DD_PIXEL_BGRX8, C64_FRAME_WIDTH, C64_FRAME_HEIGHT);
		uint64_t number = 0;
		const dd_status pic_st = picture != NULL ? c64_session_read_picture(session, picture->pixels, &number)
		                                         : DD_NO_MEMORY;
		df_expect_bool_eq(t, true, pic_st == DD_OK && number > 0, "its pictures are published", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  picture != NULL && picture->pixels.width == C64_FRAME_WIDTH &&
		                      picture->pixels.height == C64_FRAME_HEIGHT,
		                  "each the whole of the screen and its border", __FILE__, __LINE__);
		df_image_release(picture);
	}
	c64_machine_destroy(machine, df_alloc());
	c64_session_destroy(session, df_alloc());

	c64_machine* untouched = av2_make_c64_machine(t);
	c64_session* gone = av2_create_c64_session(path, df_cs("GONE"));
	if (gone != NULL && untouched != NULL)
	{
		df_expect_bool_eq(t, false, c64_session_boot(gone, untouched) == DD_OK, "a name the disk does not hold",
		                  __FILE__, __LINE__);
	}
	c64_session_destroy(gone, df_alloc());

	uint8_t empty_buf[DF_PATH_CAP];
	const dd_string empty_path = df_test_temps_next_path(df_cs(".d64"), dd_slice_of(empty_buf, sizeof empty_buf));
	c64_session* empty_ses = av2_create_c64_session(empty_path, df_string_empty());
	if (empty_ses != NULL && untouched != NULL)
	{
		df_expect_bool_eq(t, false, c64_session_boot(empty_ses, untouched) == DD_OK, "an empty file", __FILE__,
		                  __LINE__);
	}
	c64_session_destroy(empty_ses, df_alloc());
	c64_machine_destroy(untouched, df_alloc());
}

// A program file, a P00's program and a tape's file run as a disk's do; a tape's file is found by the name
// it stores, byte for byte. Each is told apart as the listing tells it, so a P00 whose name says "tape", as
// a T64's description does, is still a P00.
static void should_run_a_commodore_64_program_file_and_tape(dd_test* t)
{
	{
		df_array prg;
		df_array_init(&prg, sizeof(uint8_t));
		(void)df_make_test_c64_program(df_cs("HI FROM THE FILE"), &prg);
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = av2_write_c64_test_file(t, df_array_bytes(&prg), df_cs(".prg"),
		                                               dd_slice_of(path_buf, sizeof path_buf));
		df_array_free(&prg);

		c64_session* session = av2_create_c64_session(path, df_string_empty());
		c64_machine* machine = av2_make_c64_machine(t);
		if (session != NULL && machine != NULL)
		{
			df_expect_bool_eq(t, true, c64_session_boot(session, machine) == DD_OK, "a program file boots", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, av2_run_c64_until(session, machine, df_cs("HI FROM THE FILE"), 1000), "and runs",
			                  __FILE__, __LINE__);
		}
		c64_machine_destroy(machine, df_alloc());
		c64_session_destroy(session, df_alloc());
	}

	{
		df_array p00;
		df_array_init(&p00, sizeof(uint8_t));
		(void)df_array_reserve(&p00, 26);
		p00.count = 26;
		memset(p00.p, 0, 26);
		memcpy(p00.p, "C64File", 7);
		memcpy(p00.p + 8, "my tape game", 12);

		df_array program;
		df_array_init(&program, sizeof(uint8_t));
		(void)df_make_test_c64_program(df_cs("HI FROM THE P00"), &program);
		(void)df_array_append(&p00, df_array_bytes(&program));
		df_array_free(&program);

		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = av2_write_c64_test_file(t, df_array_bytes(&p00), df_cs(".p00"),
		                                               dd_slice_of(path_buf, sizeof path_buf));
		df_array_free(&p00);

		c64_session* session = av2_create_c64_session(path, df_cs("my tape game"));
		c64_machine* machine = av2_make_c64_machine(t);
		if (session != NULL && machine != NULL)
		{
			df_expect_bool_eq(t, true, c64_session_boot(session, machine) == DD_OK, "a P00 boots", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, av2_run_c64_until(session, machine, df_cs("HI FROM THE P00"), 1000),
			                  "and runs the program it wraps", __FILE__, __LINE__);
		}
		c64_machine_destroy(machine, df_alloc());
		c64_session_destroy(session, df_alloc());
	}

	{
		df_array wrong_prg;
		df_array tape_prg;
		df_array_init(&wrong_prg, sizeof(uint8_t));
		df_array_init(&tape_prg, sizeof(uint8_t));
		(void)df_make_test_c64_program(df_cs("THE WRONG ONE"), &wrong_prg);
		(void)df_make_test_c64_program(df_cs("HI FROM THE TAPE"), &tape_prg);

		const df_test_c64_file files[2] = {
			{DD_STR("FIRST"), 0x82, df_array_bytes(&wrong_prg)},
			{DD_STR("Second"), 0x82, df_array_bytes(&tape_prg)},
		};

		df_array t64;
		df_array_init(&t64, sizeof(uint8_t));
		const size_t hdr_size = 64 + 32 * 2;
		(void)df_array_reserve(&t64, hdr_size);
		t64.count = hdr_size;
		memset(t64.p, 0, hdr_size);
		memcpy(t64.p, "C64S tape image file", 20);
		t64.p[34] = 2;
		t64.p[36] = 2;

		size_t offset = hdr_size;
		for (size_t i = 0; i < 2; ++i)
		{
			const df_test_c64_file* file = &files[i];
			const uint16_t start = (uint16_t)((uint16_t)file->bytes.p[0] | ((uint16_t)file->bytes.p[1] << 8));
			const uint16_t end = (uint16_t)(start + file->bytes.len - 2);
			uint8_t* entry = t64.p + 64 + i * 32;
			entry[0] = 1;
			entry[1] = file->type;
			entry[2] = (uint8_t)start;
			entry[3] = (uint8_t)(start >> 8);
			entry[4] = (uint8_t)end;
			entry[5] = (uint8_t)(end >> 8);
			entry[8] = (uint8_t)offset;
			entry[9] = (uint8_t)(offset >> 8);
			memset(entry + 16, ' ', 16);
			memcpy(entry + 16, file->name.p, file->name.len);
			offset += file->bytes.len - 2;
		}
		for (size_t i = 0; i < 2; ++i)
		{
			(void)df_array_append(&t64, dd_view_u8_make(files[i].bytes.p + 2, files[i].bytes.len - 2));
		}

		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = av2_write_c64_test_file(t, df_array_bytes(&t64), df_cs(".t64"),
		                                               dd_slice_of(path_buf, sizeof path_buf));
		df_array_free(&t64);
		df_array_free(&tape_prg);
		df_array_free(&wrong_prg);

		// Lower case in a stored name is PETSCII's graphics, which a typed name would fold away.
		c64_session* session = av2_create_c64_session(path, df_cs("Second"));
		c64_machine* machine = av2_make_c64_machine(t);
		if (session != NULL && machine != NULL)
		{
			df_expect_bool_eq(t, true, c64_session_boot(session, machine) == DD_OK, "a tape boots", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, av2_run_c64_until(session, machine, df_cs("HI FROM THE TAPE"), 1000),
			                  "and runs the file the row names", __FILE__, __LINE__);
			c64_session* folded = av2_create_c64_session(path, df_cs("SECOND"));
			if (folded != NULL)
			{
				df_expect_bool_eq(t, false, c64_session_boot(folded, machine) == DD_OK,
				                  "matched as stored, nothing folded", __FILE__, __LINE__);
				c64_session_destroy(folded, df_alloc());
			}
		}
		c64_machine_destroy(machine, df_alloc());
		c64_session_destroy(session, df_alloc());
	}
}

// The arrows and Space are the joystick, in the port chosen; the other keys the C64 has are pressed where it
// has them, and the rest are left to the application. Keys are let go once the keyboard reports them up.
static void should_drive_a_commodore_64_from_the_keyboard(dd_test* t)
{
	c64_key k = 0;
	df_expect_bool_eq(t, true, c64_host_key_for('A', &k) && k == C64_KEY_A, "a letter is the C64's", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, c64_host_key_for(PF_KEY_F1 + 1, &k) && k == C64_KEY_F2,
	                  "F2 is the C64's, not the letter its key code shares a value with", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, c64_host_key_for(PF_KEY_F12, &k), "F12 is not the C64's", __FILE__, __LINE__);

	df_array prg;
	df_array_init(&prg, sizeof(uint8_t));
	(void)df_make_test_c64_program(df_cs("READY"), &prg);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = av2_write_c64_test_file(t, df_array_bytes(&prg), df_cs(".prg"),
	                                               dd_slice_of(path_buf, sizeof path_buf));
	df_array_free(&prg);

	c64_session* session = av2_create_c64_session(path, df_string_empty());
	c64_machine* machine = av2_make_c64_machine(t);
	if (session == NULL || machine == NULL)
	{
		c64_machine_destroy(machine, df_alloc());
		c64_session_destroy(session, df_alloc());
		return;
	}
	df_expect_bool_eq(t, true, c64_session_boot(session, machine) == DD_OK, "the machine boots", __FILE__, __LINE__);

	int16_t pcm[C64_SESSION_FRAME_SAMPLES];
	size_t samples = 0;
	c64_host_keys keyboard = {0};

	df_expect_bool_eq(t, true, c64_host_keys_press(&keyboard, session, 'A', false), "the C64's keys are taken",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, c64_host_keys_press(&keyboard, session, PF_KEY_F12, false),
	                  "others are the application's", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, c64_host_keys_press(&keyboard, session, PF_KEY_UP, false), "the arrows are the joystick",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, c64_host_keys_press(&keyboard, session, PF_KEY_UP, true),
	                  "and their repeats are swallowed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, c64_host_keys_press(&keyboard, session, PF_KEY_F1 + 1, false),
	                  "a key the C64 types shifted is taken", __FILE__, __LINE__);

	(void)c64_session_frame(session, machine, dd_slice_i16_make(pcm, C64_SESSION_FRAME_SAMPLES), false, &samples);
	df_expect_bool_eq(t, true, c64_machine_key_held(machine, 1, 2), "A is held on the machine", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, c64_machine_key_held(machine, 1, 7) && c64_machine_key_held(machine, 0, 4),
	                  "F2 holds the left shift and F1", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (c64_machine_joystick(machine, 2) & C64_JOYSTICK_UP) != 0,
	                  "up is held on the joystick in port 2", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)c64_machine_joystick(machine, 1), "and nothing in port 1", __FILE__, __LINE__);

	// Nothing is held on the test's own keyboard, so every key reads as let go.
	c64_host_keys_sync(&keyboard, session);
	(void)c64_session_frame(session, machine, dd_slice_i16_make(pcm, C64_SESSION_FRAME_SAMPLES), false, &samples);
	df_expect_bool_eq(t, false, c64_machine_key_held(machine, 1, 2), "A is let go", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, c64_machine_key_held(machine, 1, 7) || c64_machine_key_held(machine, 0, 4),
	                  "and both of F2's", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)c64_machine_joystick(machine, 2), "and so is up", __FILE__, __LINE__);

	c64_session_set_joystick_port(session, 1);
	df_expect_bool_eq(t, true, c64_host_keys_press(&keyboard, session, PF_KEY_SPACE, false), "Space is fire", __FILE__,
	                  __LINE__);
	(void)c64_session_frame(session, machine, dd_slice_i16_make(pcm, C64_SESSION_FRAME_SAMPLES), false, &samples);
	df_expect_bool_eq(t, true, (c64_machine_joystick(machine, 1) & C64_JOYSTICK_FIRE) != 0,
	                  "fired in port 1 once it is chosen", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)c64_machine_joystick(machine, 2), "and not in port 2", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, c64_machine_key_held(machine, 7, 4),
	                  "and the C64's space bar, for a game that waits for SPACE", __FILE__, __LINE__);

	c64_host_keys_release_all(&keyboard, session);
	(void)c64_session_frame(session, machine, dd_slice_i16_make(pcm, C64_SESSION_FRAME_SAMPLES), false, &samples);
	df_expect_i32_eq(t, 0, (int32_t)c64_machine_joystick(machine, 1), "leaving lets every key go", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, c64_machine_key_held(machine, 7, 4), "the space bar too", __FILE__, __LINE__);

	c64_machine_destroy(machine, df_alloc());
	c64_session_destroy(session, df_alloc());
}

/* ---- Subtitle tests ------------------------------------------------------------------------------------------ */

static void should_read_ass_script_headers(dd_test* t)
{
	df_subtitle_script script;
	df_subtitle_script_init(&script);
	df_parse_ass_header(
		df_cs(
			"[Script Info]\nScriptType: v4.00+\nPlayResX: 1920\nPlayResY: 1080\n\n[V4+ Styles]\n"
			"Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, "
			"Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, "
			"MarginL, MarginR, MarginV, Encoding\n"
			"Style: Default,Verdana,60,&H0000FFFF,&H000000FF,&H00101010,&H00000000,-1,0,0,0,100,100,0,0,1,3,0,8,20,30,"
			"40,1\n"
			"Style: Sign,Arial,40,&H80FFFFFF,&H000000FF,&H00000000,&H00000000,0,-1,0,0,100,100,0,0,1,2,0,5,10,10,10,"
			"1\n"),
		&script);

	df_expect_i32_eq(t, 1920, script.play_res_x, "canvas width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1080, script.play_res_y, "canvas height", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, script.styles.count, "both styles", __FILE__, __LINE__);

	const df_subtitle_style d = df_subtitle_script_style(&script, df_cs("Default"));
	df_expect_text_ieq(t, df_cs("Verdana"), d.font, "font", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_equiv(60.0, d.size), "size", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0xFF00FFFFu, d.primary, "yellow, where ASS's alpha 00 is opaque", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0xFF101010u, d.outline_color, "outline colour", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, d.bold, "-1 is true", __FILE__, __LINE__);
	df_expect_i32_eq(t, 8, d.alignment, "top centre", __FILE__, __LINE__);
	df_expect_i32_eq(t, 20, d.margin_l, "left margin", __FILE__, __LINE__);
	df_expect_i32_eq(t, 30, d.margin_r, "right margin", __FILE__, __LINE__);
	df_expect_i32_eq(t, 40, d.margin_v, "vertical margin", __FILE__, __LINE__);

	const df_subtitle_style sign = df_subtitle_script_style(&script, df_cs("sign"));
	df_expect_u32_eq(t, 0x7FFFFFFFu, sign.primary, "half transparent", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sign.italic, "italic", __FILE__, __LINE__);
	df_expect_i32_eq(t, 5, sign.alignment, "middle centre", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Verdana"), df_subtitle_script_style(&script, df_cs("Missing")).font,
	                   "a missing style falls back to Default", __FILE__, __LINE__);
	df_subtitle_script_free(&script);

	df_subtitle_script legacy;
	df_subtitle_script_init(&legacy);
	df_parse_ass_header(df_cs("[V4 Styles]\nFormat: Name, Fontname, Fontsize, Alignment\n"
	                          "Style: Default,Arial,20,6\nStyle: Mid,Arial,20,10\n"),
	                    &legacy);
	df_expect_i32_eq(t, 8, df_subtitle_script_style(&legacy, df_cs("Default")).alignment, "SSA's 6 is the top centre",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 5, df_subtitle_script_style(&legacy, df_cs("Mid")).alignment, "SSA's 10 is the middle centre",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 384, legacy.play_res_x, "the default canvas", __FILE__, __LINE__);
	df_subtitle_script_free(&legacy);
}

static void should_style_ass_dialogue(dd_test* t)
{
	const df_subtitle_style style = df_subtitle_style_default();
	uint8_t plain_buf[512];

	df_subtitle_text text;
	df_subtitle_text_init(&text);
	df_parse_ass_dialogue(df_cs("{\\b1}Bold{\\b0} plain\\N{\\i1}italic{\\i0}{\\c&H0000FF&}red"), &style, &text);

	df_expect_size_eq(t, 4, text.runs.count, "four runs", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Bold plain\nitalicred"),
	                   df_subtitle_text_plain(&text, dd_slice_of(plain_buf, sizeof plain_buf)), "text and line break",
	                   __FILE__, __LINE__);
	if (text.runs.count == 4)
	{
		const df_subtitle_run* r = (const df_subtitle_run*)text.runs.p;
		df_expect_bool_eq(t, true, r[0].bold, "bold", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, r[1].bold, "bold ends", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, r[2].italic, "italic", __FILE__, __LINE__);
		df_expect_u32_eq(t, 0xFF0000FFu, r[3].color, "red, as 0xAABBGGRR", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, 2, text.alignment, "the style's alignment", __FILE__, __LINE__);
	df_subtitle_text_free(&text);

	df_subtitle_text sign;
	df_subtitle_text_init(&sign);
	df_parse_ass_dialogue(df_cs("{\\an8\\pos(320,40)\\fad(200,200)}Sign{\\alpha&H80&} faded"), &style, &sign);
	df_expect_i32_eq(t, 8, sign.alignment, "\\an", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  sign.has_position && df_av_equiv(sign.position.x, 320.0) && df_av_equiv(sign.position.y, 40.0),
	                  "\\pos", __FILE__, __LINE__);
	if (sign.runs.count > 0)
	{
		const df_subtitle_run* last = (const df_subtitle_run*)df_array_last(&sign.runs);
		df_expect_u32_eq(t, 0x7Fu, last->color >> 24, "\\alpha", __FILE__, __LINE__);
	}
	df_expect_text_ieq(t, df_cs("Sign faded"), df_subtitle_text_plain(&sign, dd_slice_of(plain_buf, sizeof plain_buf)),
	                   "overrides it does not draw are dropped", __FILE__, __LINE__);
	df_subtitle_text_free(&sign);

	df_subtitle_text tmp;
	df_subtitle_text_init(&tmp);
	df_parse_ass_dialogue(df_cs("{\\p1}m 0 0 l 100 0 100 100{\\p0}Text"), &style, &tmp);
	df_expect_text_ieq(t, df_cs("Text"), df_subtitle_text_plain(&tmp, dd_slice_of(plain_buf, sizeof plain_buf)),
	                   "drawing mode draws nothing", __FILE__, __LINE__);
	df_subtitle_text_free(&tmp);

	df_subtitle_text_init(&tmp);
	df_parse_ass_dialogue(df_cs("Line\\N"), &style, &tmp);
	df_expect_text_ieq(t, df_cs("Line"), df_subtitle_text_plain(&tmp, dd_slice_of(plain_buf, sizeof plain_buf)),
	                   "no empty line under the dialogue", __FILE__, __LINE__);
	df_subtitle_text_free(&tmp);

	df_subtitle_text_init(&tmp);
	df_parse_ass_dialogue(df_cs("a\\hb"), &style, &tmp);
	df_expect_text_ieq(t,
	                   df_cs("a\xC2\xA0"
	                         "b"),
	                   df_subtitle_text_plain(&tmp, dd_slice_of(plain_buf, sizeof plain_buf)), "a hard space", __FILE__,
	                   __LINE__);
	df_subtitle_text_free(&tmp);

	df_subtitle_text_init(&tmp);
	df_parse_ass_dialogue(df_cs("{\\a7}x"), &style, &tmp);
	df_expect_i32_eq(t, 9, tmp.alignment, "SSA's \\a7 is the top right", __FILE__, __LINE__);
	df_subtitle_text_free(&tmp);

	const df_ass_event_fields fields = df_split_ass_event(df_cs("3,0,Sign,,0010,0020,0030,,Hello, world"));
	df_expect_text_ieq(t, df_cs("Sign"), fields.style, "style", __FILE__, __LINE__);
	df_expect_i32_eq(t, 10, fields.margin_l, "left margin", __FILE__, __LINE__);
	df_expect_i32_eq(t, 20, fields.margin_r, "right margin", __FILE__, __LINE__);
	df_expect_i32_eq(t, 30, fields.margin_v, "vertical margin", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Hello, world"), fields.text, "the text keeps its commas", __FILE__, __LINE__);
}

static void av2_expect_rect_xy(dd_test* t, df_rectd r, double x, double y, const char* what, int line)
{
	char msg[128];
	(void)snprintf(msg, sizeof msg, "%s at %.1f,%.1f", what, r.x, r.y);
	df_expect_bool_eq(t, true, fabs(r.x - x) <= 0.01 && fabs(r.y - y) <= 0.01, msg, __FILE__, line);
}

static void should_place_subtitles_on_the_picture(dd_test* t)
{
	const ld_size video = {1920, 1080};
	const ld_size canvas = {384, 288};
	const df_sized block = {400.0, 100.0};
	const df_pointd zero_pt = {0.0, 0.0};

	av2_expect_rect_xy(t, df_place_subtitle(video, canvas, block, 2, 10, 10, 10, false, zero_pt), 760.0, 942.5,
	                   "bottom centre, margins scaled", __LINE__);
	av2_expect_rect_xy(t, df_place_subtitle(video, canvas, block, 7, 10, 10, 10, false, zero_pt), 50.0, 37.5,
	                   "top left", __LINE__);
	av2_expect_rect_xy(t, df_place_subtitle(video, canvas, block, 9, 10, 10, 10, false, zero_pt), 1470.0, 37.5,
	                   "top right", __LINE__);
	av2_expect_rect_xy(t, df_place_subtitle(video, canvas, block, 5, 10, 10, 10, false, zero_pt), 760.0, 490.0,
	                   "middle centre", __LINE__);
	av2_expect_rect_xy(t, df_place_subtitle(video, canvas, block, 5, 10, 10, 10, true, (df_pointd){192.0, 144.0}),
	                   760.0, 490.0, "a position names the block's centre for 5", __LINE__);
	av2_expect_rect_xy(t, df_place_subtitle(video, canvas, block, 2, 10, 10, 10, true, (df_pointd){192.0, 288.0}),
	                   760.0, 980.0, "and its bottom centre for 2", __LINE__);
	av2_expect_rect_xy(t, df_place_subtitle(video, canvas, (df_sized){2000.0, 100.0}, 2, 10, 10, 10, false, zero_pt),
	                   0.0, 942.5, "a block wider than the picture keeps its left edge", __LINE__);
	av2_expect_rect_xy(t, df_place_subtitle(video, canvas, block, 2, 10, 10, 10, true, (df_pointd){192.0, 400.0}),
	                   760.0, 980.0, "and one placed below it is kept on it", __LINE__);
}

static df_subtitle_event av2_make_bitmap_line(const df_image* surface, uint64_t id, df_rectd bounds)
{
	df_subtitle_event e;
	df_subtitle_event_init(&e);
	e.id = id;
	df_subtitle_bitmap* bm = (df_subtitle_bitmap*)df_array_push(&e.bitmaps);
	if (bm != NULL)
	{
		bm->surface = df_image_retain(surface);
		bm->bounds = bounds;
	}
	return e;
}

static int32_t av2_placed_top(const df_array* placed, size_t i)
{
	if (i >= placed->count)
	{
		return -1;
	}
	const df_subtitle_placement* p = (const df_subtitle_placement*)df_array_at(placed, i);
	return p->bounds.top;
}

static void should_lay_subtitles_out_on_the_picture(dd_test* t)
{
	df_image* surface = df_image_create(DD_PIXEL_BGRA8, 4, 4);
	if (!DD_EXPECT(t, surface != NULL))
	{
		return;
	}

	// The picture is the video at half size, 100 across and 50 down the view.
	const ld_size video = {1920, 1080};
	const ld_rect picture = {100, 50, 1060, 590};

	df_array bottom;
	df_array_init(&bottom, sizeof(df_subtitle_event));
	df_subtitle_event* b0 = (df_subtitle_event*)df_array_push(&bottom);
	*b0 = av2_make_bitmap_line(surface, 1, (df_rectd){760.0, 940.0, 400.0, 100.0});

	df_array placed;
	df_array_init(&placed, sizeof(df_subtitle_placement));
	df_place_subtitles_on_picture(&bottom, video, picture, 0, 0.0, 8, &placed);
	df_expect_size_eq(t, 1, placed.count, "one line", __FILE__, __LINE__);
	if (placed.count > 0)
	{
		const ld_rect b = ((const df_subtitle_placement*)placed.p)[0].bounds;
		df_expect_bool_eq(t, true, b.left == 480 && b.top == 520 && b.right == 680 && b.bottom == 570,
		                  "scaled onto the picture", __FILE__, __LINE__);
	}

	df_array two;
	df_array_init(&two, sizeof(df_subtitle_event));
	*(df_subtitle_event*)df_array_push(&two) = av2_make_bitmap_line(surface, 1, (df_rectd){760.0, 940.0, 400.0, 100.0});
	*(df_subtitle_event*)df_array_push(&two) = av2_make_bitmap_line(surface, 2, (df_rectd){760.0, 940.0, 400.0, 100.0});
	df_array_clear(&placed);
	df_place_subtitles_on_picture(&two, video, picture, 0, 0.0, 8, &placed);
	df_expect_i32_eq(t, 470, av2_placed_top(&placed, 1), "a second line at the bottom goes above the first", __FILE__,
	                 __LINE__);
	for (size_t i = 0; i < two.count; ++i)
	{
		df_subtitle_event_free((df_subtitle_event*)df_array_at(&two, i));
	}
	df_array_free(&two);

	df_array two_top;
	df_array_init(&two_top, sizeof(df_subtitle_event));
	*(df_subtitle_event*)df_array_push(&two_top) = av2_make_bitmap_line(surface, 1,
	                                                                    (df_rectd){760.0, 40.0, 400.0, 100.0});
	*(df_subtitle_event*)df_array_push(&two_top) = av2_make_bitmap_line(surface, 2,
	                                                                    (df_rectd){760.0, 40.0, 400.0, 100.0});
	df_array_clear(&placed);
	df_place_subtitles_on_picture(&two_top, video, picture, 0, 0.0, 8, &placed);
	df_expect_i32_eq(t, 120, av2_placed_top(&placed, 1), "and one at the top below it", __FILE__, __LINE__);
	for (size_t i = 0; i < two_top.count; ++i)
	{
		df_subtitle_event_free((df_subtitle_event*)df_array_at(&two_top, i));
	}
	df_array_free(&two_top);

	df_array_clear(&placed);
	df_place_subtitles_on_picture(&bottom, video, picture, 540, 1.0, 8, &placed);
	df_expect_i32_eq(t, 482, av2_placed_top(&placed, 0), "a line rises clear of the controls", __FILE__, __LINE__);

	df_array_clear(&placed);
	df_place_subtitles_on_picture(&bottom, video, picture, 540, 0.5, 8, &placed);
	df_expect_i32_eq(t, 501, av2_placed_top(&placed, 0), "halfway as they fade in", __FILE__, __LINE__);

	df_array_clear(&placed);
	df_place_subtitles_on_picture(&bottom, video, picture, 600, 1.0, 8, &placed);
	df_expect_i32_eq(t, 520, av2_placed_top(&placed, 0), "and not at all for controls below it", __FILE__, __LINE__);

	df_array top;
	df_array_init(&top, sizeof(df_subtitle_event));
	*(df_subtitle_event*)df_array_push(&top) = av2_make_bitmap_line(surface, 1, (df_rectd){760.0, 40.0, 400.0, 100.0});
	df_array_clear(&placed);
	df_place_subtitles_on_picture(&top, video, picture, 540, 1.0, 8, &placed);
	df_expect_i32_eq(t, 70, av2_placed_top(&placed, 0), "a line at the top stays put", __FILE__, __LINE__);
	for (size_t i = 0; i < top.count; ++i)
	{
		df_subtitle_event_free((df_subtitle_event*)df_array_at(&top, i));
	}
	df_array_free(&top);

	df_array_clear(&placed);
	df_place_subtitles_on_picture(&bottom, video, (ld_rect){0, 0, 0, 0}, 0, 0.0, 8, &placed);
	df_expect_bool_eq(t, true, placed.count == 0, "no picture, no lines", __FILE__, __LINE__);

	df_array_free(&placed);
	for (size_t i = 0; i < bottom.count; ++i)
	{
		df_subtitle_event_free((df_subtitle_event*)df_array_at(&bottom, i));
	}
	df_array_free(&bottom);
	df_image_release(surface);
}

static df_subtitle_event av2_test_image_event(double start, double end, int32_t gen)
{
	df_subtitle_image image;
	df_subtitle_image_init(&image);
	image.rect = (ld_rect){10, 20, 14, 22};
	static const uint8_t idx[8] = {0, 1, 1, 0, 1, 1, 1, 1};
	static const uint32_t pal[2] = {0x00000000u, 0xFFFF0000u}; // 0xAARRGGBB: clear, and opaque red.
	(void)df_array_append(&image.indices, dd_view_u8_make(idx, sizeof idx));
	(void)df_array_append(&image.palette, dd_view_u8_make((const uint8_t*)pal, sizeof pal));

	df_subtitle_event e;
	df_subtitle_event_init(&e);
	e.start = start;
	e.end = end;
	e.gen = gen;
	e.canvas = (ld_size){100, 50};
	*(df_subtitle_image*)df_array_push(&e.images) = image;
	return e;
}

static void av2_free_events_array(df_array* arr)
{
	for (size_t i = 0; i < arr->count; ++i)
	{
		df_subtitle_event_free((df_subtitle_event*)df_array_at(arr, i));
	}
	df_array_clear(arr);
}

static void should_keep_subtitle_events_by_playhead(dd_test* t)
{
	df_subtitle_event sample_ev = av2_test_image_event(0.0, 1.0, 1);
	df_image* surface = df_subtitle_image_surface((const df_subtitle_image*)sample_ev.images.p);
	df_subtitle_event_free(&sample_ev);

	df_expect_bool_eq(t, true, surface != NULL && surface->pixels.width == 4 && surface->pixels.height == 2,
	                  "a picture of 4x2", __FILE__, __LINE__);
	if (surface == NULL)
	{
		return;
	}
	const uint8_t* line0 = surface->pixels.pixels;
	const uint8_t* red = line0 + 4;
	df_expect_bool_eq(t, true, red[0] == 0 && red[1] == 0 && red[2] == 0xFF && red[3] == 0xFF, "red as BGRA", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)line0[3], "the clear index is transparent", __FILE__, __LINE__);
	df_image_release(surface);

	df_subtitle_events events;
	df_subtitle_events_init(&events);
	df_subtitle_events_reset(&events, NULL, (ld_size){200, 100});

	df_subtitle_event e1 = av2_test_image_event(1.0, 3.0, 1);
	df_subtitle_event e2 = av2_test_image_event(5.0, 7.0, 1);
	df_subtitle_event e3 = av2_test_image_event(1.0, 3.0, 1);
	df_subtitle_events_add(&events, &e1);
	df_subtitle_events_add(&events, &e2);
	df_subtitle_events_add(&events, &e3);
	df_expect_size_eq(t, 2, df_subtitle_events_size(&events), "a packet read twice is kept once", __FILE__, __LINE__);

	df_array shown;
	df_array_init(&shown, sizeof(df_subtitle_event));

	df_subtitle_events_at(&events, 2.0, 1, false, &shown);
	df_expect_size_eq(t, 0, shown.count, "nothing shows before it is rasterised", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_events_prepare(&events, 2.0);
	df_subtitle_events_at(&events, 2.0, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "the line on show", __FILE__, __LINE__);
	const size_t bm_count = shown.count > 0 ? ((const df_subtitle_event*)shown.p)[0].bitmaps.count : 0;
	df_expect_size_eq(t, 1, bm_count, "as one picture", __FILE__, __LINE__);
	if (bm_count > 0)
	{
		const df_rectd b = ((const df_subtitle_bitmap*)((const df_subtitle_event*)shown.p)[0].bitmaps.p)[0].bounds;
		df_expect_bool_eq(t, true,
		                  df_av_equiv(b.x, 20.0) && df_av_equiv(b.y, 40.0) && df_av_equiv(b.width, 8.0) &&
		                      df_av_equiv(b.height, 4.0),
		                  "scaled from its canvas to the video", __FILE__, __LINE__);
	}
	av2_free_events_array(&shown);

	df_subtitle_events_at(&events, 4.0, 1, false, &shown);
	df_expect_size_eq(t, 0, shown.count, "nothing between lines", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_events_at(&events, 6.0, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "the next line was rasterised ahead", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_events_at(&events, 2.0, 2, false, &shown);
	df_expect_size_eq(t, 0, shown.count, "a stream's line is not shown after a seek", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	const uint64_t key = df_subtitle_events_shown_key(&events, 2.0, 1, false);
	df_expect_bool_eq(t, true, key != 0, "a line on show has a key", __FILE__, __LINE__);
	df_subtitle_events_at(&events, 2.0, 1, false, &shown);
	df_expect_u64_eq(t, df_subtitle_shown_key(&shown), key, "the key names what at() gives", __FILE__, __LINE__);
	av2_free_events_array(&shown);
	df_expect_bool_eq(t, true, key != df_subtitle_events_shown_key(&events, 6.0, 1, false), "another line, another key",
	                  __FILE__, __LINE__);
	df_expect_u64_eq(t, 0, df_subtitle_events_shown_key(&events, 4.0, 1, false), "nothing on show", __FILE__, __LINE__);

	df_subtitle_events_drop_older_than(&events, 2);
	df_expect_size_eq(t, 0, df_subtitle_events_size(&events), "a seek drops the stream's earlier lines", __FILE__,
	                  __LINE__);

	df_array sidecar_batch;
	df_array_init(&sidecar_batch, sizeof(df_subtitle_event));
	*(df_subtitle_event*)df_array_push(&sidecar_batch) = av2_test_image_event(1.0, 3.0, 0);
	df_subtitle_events_add_all(&events, &sidecar_batch);
	df_array_free(&sidecar_batch);

	df_subtitle_events_drop_older_than(&events, 5);
	df_expect_size_eq(t, 1, df_subtitle_events_size(&events), "a sidecar's lines stay", __FILE__, __LINE__);
	df_subtitle_events_prepare(&events, 2.0);
	df_subtitle_events_at(&events, 2.0, 5, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "and show in any generation", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_events_prepare(&events, 100.0);
	df_subtitle_events_at(&events, 2.0, 5, false, &shown);
	df_expect_size_eq(t, 0, shown.count, "pictures are released once far behind", __FILE__, __LINE__);
	av2_free_events_array(&shown);
	df_expect_size_eq(t, 1, df_subtitle_events_size(&events), "but a sidecar's lines are kept", __FILE__, __LINE__);

	df_subtitle_events_reset(&events, NULL, (ld_size){200, 100});
	df_subtitle_event open_ev = av2_test_image_event(1.0, 3601.0, 1);
	df_subtitle_events_add(&events, &open_ev);
	df_subtitle_events_end_open(&events, 4.0);
	df_subtitle_events_prepare(&events, 5.0);
	df_subtitle_events_at(&events, 5.0, 1, false, &shown);
	df_expect_size_eq(t, 0, shown.count, "a clear ends the picture on show", __FILE__, __LINE__);
	av2_free_events_array(&shown);
	df_subtitle_events_at(&events, 3.5, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "which showed until then", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_event forced = av2_test_image_event(10.0, 12.0, 1);
	forced.forced = true;
	df_subtitle_events_add(&events, &forced);
	df_subtitle_events_prepare(&events, 11.0);
	df_subtitle_events_at(&events, 11.0, 1, true, &shown);
	df_expect_size_eq(t, 1, shown.count, "a forced line shows when only forced lines do", __FILE__, __LINE__);
	av2_free_events_array(&shown);
	df_subtitle_events_prepare(&events, 3.5);
	df_subtitle_events_at(&events, 3.5, 1, true, &shown);
	df_expect_size_eq(t, 0, shown.count, "and another does not", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_event past = av2_test_image_event(100.0, 101.0, 1);
	df_subtitle_events_add(&events, &past);
	df_subtitle_events_prepare(&events, 200.0);
	df_expect_size_eq(t, 0, df_subtitle_events_size(&events),
	                  "a stream's lines long past are dropped, not only their pictures", __FILE__, __LINE__);

	df_array_free(&shown);
	df_subtitle_events_free(&events);
}

// An image stream shows one picture at a time. PGS states no end for a picture, and DVB a timeout that outlasts
// the next page, so each picture ends the one before it, as a clear does, in whatever order the two are read.
static void should_show_one_picture_subtitle_at_a_time(dd_test* t)
{
	df_subtitle_events events;
	df_subtitle_events_init(&events);
	df_subtitle_events_reset(&events, NULL, (ld_size){200, 100});

	df_subtitle_event e1 = av2_test_image_event(1.0, 3601.0, 1);
	df_subtitle_event e2 = av2_test_image_event(2.0, 3602.0, 1);
	df_subtitle_events_add(&events, &e1);
	df_subtitle_events_add(&events, &e2);

	df_array shown;
	df_array_init(&shown, sizeof(df_subtitle_event));

	df_subtitle_events_prepare(&events, 2.5);
	df_subtitle_events_at(&events, 2.5, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "the next picture replaces the one on show", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_events_prepare(&events, 1.5);
	df_subtitle_events_at(&events, 1.5, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "which showed until then", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_event e5 = av2_test_image_event(5.0, 3605.0, 1);
	df_subtitle_event e4 = av2_test_image_event(4.0, 3604.0, 1);
	df_subtitle_events_add(&events, &e5);
	df_subtitle_events_add(&events, &e4);
	df_subtitle_events_prepare(&events, 4.5);
	df_subtitle_events_at(&events, 4.5, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "a picture read after the one that replaced it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, shown.count > 0 && df_av_equiv(((const df_subtitle_event*)shown.p)[0].end, 5.0),
	                  "ends where that one starts", __FILE__, __LINE__);
	av2_free_events_array(&shown);
	df_array_free(&shown);
	df_subtitle_events_free(&events);

	df_subtitle_event clear;
	df_subtitle_event_init(&clear);
	clear.start = 3.0;
	clear.end = 3.0;

	df_array file;
	df_array_init(&file, sizeof(df_subtitle_event));
	*(df_subtitle_event*)df_array_push(&file) = av2_test_image_event(2.0, 3602.0, 0);
	*(df_subtitle_event*)df_array_push(&file) = clear;
	*(df_subtitle_event*)df_array_push(&file) = av2_test_image_event(1.0, 3601.0, 0);
	*(df_subtitle_event*)df_array_push(&file) = av2_test_image_event(4.0, 6.0, 0);

	df_end_replaced_pictures(&file);
	df_expect_size_eq(t, 3, file.count, "a file's clears are dropped once they have ended a picture", __FILE__,
	                  __LINE__);
	if (file.count == 3)
	{
		const df_subtitle_event* fp = (const df_subtitle_event*)file.p;
		df_expect_bool_eq(t, true, df_av_equiv(fp[0].start, 1.0) && df_av_equiv(fp[0].end, 2.0),
		                  "the next picture ends the first", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_av_equiv(fp[1].end, 3.0), "the clear ends the second", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_av_equiv(fp[2].end, 6.0), "and the last keeps the end it states", __FILE__,
		                  __LINE__);
	}
	av2_free_events_array(&file);
	df_array_free(&file);
}

// A phone records its video turned, so the picture shown upright is the stored height wide. Lines are laid out
// for the picture as it is drawn, and laid out again when that changes, rather than squeezed into it.
static void should_lay_subtitles_out_for_the_picture_shape(dd_test* t)
{
	df_subtitle_events events;
	df_subtitle_events_init(&events);
	df_subtitle_events_reset(&events, NULL, (ld_size){200, 100});
	df_subtitle_event ev = av2_test_image_event(1.0, 3.0, 1);
	df_subtitle_events_add(&events, &ev);
	df_subtitle_events_prepare(&events, 2.0);

	df_array shown;
	df_array_init(&shown, sizeof(df_subtitle_event));
	df_subtitle_events_at(&events, 2.0, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "laid out for the stored shape", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_events_set_layout(&events, (ld_size){100, 200});
	const ld_size laid = df_subtitle_events_layout(&events);
	df_expect_bool_eq(t, true, laid.width == 100 && laid.height == 200, "the shape the picture is drawn in", __FILE__,
	                  __LINE__);
	df_subtitle_events_at(&events, 2.0, 1, false, &shown);
	df_expect_size_eq(t, 0, shown.count, "a new shape drops what was laid out for the old", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_subtitle_events_prepare(&events, 2.0);
	df_subtitle_events_at(&events, 2.0, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "and lays it out again", __FILE__, __LINE__);
	if (shown.count > 0 && ((const df_subtitle_event*)shown.p)[0].bitmaps.count > 0)
	{
		const df_rectd b = ((const df_subtitle_bitmap*)((const df_subtitle_event*)shown.p)[0].bitmaps.p)[0].bounds;
		df_expect_bool_eq(t, true,
		                  df_av_equiv(b.x, 10.0) && df_av_equiv(b.y, 80.0) && df_av_equiv(b.width, 4.0) &&
		                      df_av_equiv(b.height, 8.0),
		                  "on that shape", __FILE__, __LINE__);
	}
	av2_free_events_array(&shown);

	df_subtitle_events_set_layout(&events, (ld_size){100, 200});
	df_subtitle_events_at(&events, 2.0, 1, false, &shown);
	df_expect_size_eq(t, 1, shown.count, "the same shape keeps what is laid out", __FILE__, __LINE__);
	av2_free_events_array(&shown);

	df_array_free(&shown);
	df_subtitle_events_free(&events);
}

static df_subtitle_offer av2_make_offer(int32_t stream, dd_string language, bool forced)
{
	df_subtitle_offer o = {0};
	o.choice.stream = stream;
	o.language = df_intern(language);
	o.forced = forced;
	return o;
}

static void should_choose_subtitles_by_language_and_mode(dd_test* t)
{
	df_subtitle_offer german = {0};
	german.choice.stream = -1;
	german.choice.sidecar = df_intern(df_cs("C:\\films\\Movie.de.srt"));
	german.language = df_intern(df_cs("de"));

	df_array offers;
	df_array_init(&offers, sizeof(df_subtitle_offer));
	*(df_subtitle_offer*)df_array_push(&offers) = av2_make_offer(2, df_cs("eng"), false);
	*(df_subtitle_offer*)df_array_push(&offers) = av2_make_offer(3, df_cs("eng"), true);
	*(df_subtitle_offer*)df_array_push(&offers) = av2_make_offer(4, df_cs("fre"), false);
	*(df_subtitle_offer*)df_array_push(&offers) = german;

	df_expect_i32_eq(t, 2, df_choose_subtitles(&offers, DF_SUBTITLE_MODE_ALWAYS, df_cs("en"), df_cs("en")).stream,
	                 "always: the full track", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_choose_subtitles(&offers, DF_SUBTITLE_MODE_FOREIGN, df_cs("en"), df_cs("fre")).stream,
	                 "foreign speech: the full track", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_choose_subtitles(&offers, DF_SUBTITLE_MODE_FOREIGN, df_cs("en"), df_cs("eng")).stream,
	                 "speech the viewer understands: only what is forced", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_choose_subtitles(&offers, DF_SUBTITLE_MODE_OFF, df_cs("en"), df_cs("fre")).stream,
	                 "off still shows what is forced", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  dd_string_eq(df_choose_subtitles(&offers, DF_SUBTITLE_MODE_ALWAYS, df_cs("de"), df_cs("en"))
	                                   .sidecar,
	                               german.choice.sidecar),
	                  "a sidecar in the language", __FILE__, __LINE__);
	{
		const df_subtitle_choice es = df_choose_subtitles(&offers, DF_SUBTITLE_MODE_ALWAYS, df_cs("es"), df_cs("en"));
		df_expect_bool_eq(t, true, df_subtitle_choice_is_none(&es), "no Spanish to show", __FILE__, __LINE__);
	}
	df_expect_i32_eq(t, 3, df_choose_subtitles(&offers, DF_SUBTITLE_MODE_FOREIGN, df_cs("en"), df_cs("")).stream,
	                 "speech of no stated language is not taken as foreign", __FILE__, __LINE__);
	df_array_free(&offers);

	df_array one_full;
	df_array_init(&one_full, sizeof(df_subtitle_offer));
	*(df_subtitle_offer*)df_array_push(&one_full) = av2_make_offer(2, df_cs("eng"), false);
	{
		const df_subtitle_choice off_c = df_choose_subtitles(&one_full, DF_SUBTITLE_MODE_OFF, df_cs("en"),
		                                                     df_cs("fre"));
		df_expect_bool_eq(t, true, df_subtitle_choice_is_none(&off_c), "off shows nothing else", __FILE__, __LINE__);
	}
	df_array_free(&one_full);

	df_array one_unlabeled;
	df_array_init(&one_unlabeled, sizeof(df_subtitle_offer));
	*(df_subtitle_offer*)df_array_push(&one_unlabeled) = av2_make_offer(5, df_cs(""), false);
	df_expect_i32_eq(t, 5,
	                 df_choose_subtitles(&one_unlabeled, DF_SUBTITLE_MODE_ALWAYS, df_cs("en"), df_cs("en")).stream,
	                 "a lone track of no stated language", __FILE__, __LINE__);
	df_array_free(&one_unlabeled);

	df_expect_bool_eq(t, true,
	                  df_same_language(df_cs("en"), df_cs("eng")) &&
	                      df_same_language(df_cs("English"), df_cs("en-GB")) &&
	                      df_same_language(df_cs("pt-BR"), df_cs("por")),
	                  "codes and names of one language", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_same_language(df_cs("en"), df_cs("de")), "two languages", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_same_language(df_cs(""), df_cs("en")), "no language is none", __FILE__, __LINE__);

	const df_sidecar_subtitle_name read = df_read_sidecar_subtitle_name(df_cs("Movie.2019.en.forced.srt"),
	                                                                    df_cs("Movie.2019.mkv"));
	df_expect_text_ieq(t, df_cs("en"), read.language, "language after the video's name", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, read.forced, "forced", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("German"),
	                   df_read_sidecar_subtitle_name(df_cs("Movie German.srt"), df_cs("Movie.mkv")).language,
	                   "a language's name", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(""), df_read_sidecar_subtitle_name(df_cs("Movie.srt"), df_cs("Movie.mkv")).language,
	                   "no language", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("en"),
	                   df_read_sidecar_subtitle_name(df_cs("Movie.en.sdh.srt"), df_cs("Movie.mkv")).language,
	                   "the first language", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(""), df_read_sidecar_subtitle_name(df_cs("It.2017.srt"), df_cs("It.2017.mkv")).language,
	                   "the video's own title names none", __FILE__, __LINE__);
	df_expect_text_ieq(
		t, df_cs("en"),
		df_read_sidecar_subtitle_name(df_cs("The.French.Dispatch.en.srt"), df_cs("The.French.Dispatch.mkv")).language,
		"only the words after it count", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs(""), df_read_sidecar_subtitle_name(df_cs("English.srt"), df_cs("Movie.mkv")).language,
	                   "nor does a file of another name", __FILE__, __LINE__);

	const bool windows_paths = df_path_separator() == '\\';
	const dd_string video = windows_paths ? df_cs("C:\\films\\Movie.mkv") : df_cs("/films/Movie.mkv");
	const dd_string expected_sidecar = windows_paths ? df_cs("C:\\films\\Movie.en.srt") : df_cs("/films/Movie.en.srt");
	df_array sidecars;
	df_array_init(&sidecars, sizeof(df_subtitle_offer));
	df_sidecar_subtitle_offers(video,
	                           df_cs("Movie.en.srt Movie.nfo Movie.idx Movie.sub \"Movie.de forced.ass\" Other.sub"),
	                           &sidecars);
	df_expect_size_eq(t, 4, sidecars.count, "every subtitle but the .sub read through its .idx", __FILE__, __LINE__);
	if (sidecars.count == 4)
	{
		const df_subtitle_offer* sc = (const df_subtitle_offer*)sidecars.p;
		df_expect_bool_eq(t, true, dd_string_eq(sc[0].choice.sidecar, expected_sidecar), "beside the video", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs("en"), sc[0].language, "its language", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Movie.idx"), sc[1].title, "a VobSub by its .idx", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, sc[2].forced && dd_string_eq(sc[2].language, df_cs("de")), "a quoted name", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs("Other.sub"), sc[3].title, "a .sub that is no VobSub", __FILE__, __LINE__);
	}
	df_array_free(&sidecars);

	uint8_t fmt_buf[128];
	df_subtitle_offer named = {0};
	named.language = df_intern(df_cs("eng"));
	named.forced = true;
	df_expect_text_ieq(t, df_cs("English - forced"),
	                   df_format_subtitle_name(&named, 1, dd_slice_of(fmt_buf, sizeof fmt_buf)), "language and forced",
	                   __FILE__, __LINE__);
	df_subtitle_offer empty_offer = {0};
	df_expect_text_ieq(t, df_cs("Subtitles 2"),
	                   df_format_subtitle_name(&empty_offer, 2, dd_slice_of(fmt_buf, sizeof fmt_buf)),
	                   "numbered fallback", __FILE__, __LINE__);
}

// Issue #134 - the first 128 names keep their quote and VobSub pairing rules when more names follow.
static void should_limit_subtitle_offers_from_a_long_sidecar_list(dd_test* t)
{
	char text[2048];
	txt_str_out names = txt_str_out_make(dd_slice_of(text, sizeof text));
	txt_str_out_add(&names, df_cs("\"Movie.de forced.ass\" Movie.idx Movie.sub"));
	for (size_t i = 0; i < 125; ++i)
	{
		txt_str_out_add(&names, df_cs(" Other.nfo"));
	}
	txt_str_out_add(&names, df_cs(" Movie.en.srt"));

	df_array offers;
	df_array_init(&offers, sizeof(df_subtitle_offer));
	df_sidecar_subtitle_offers(df_cs("Movie.mkv"), txt_str_out_text(&names), &offers);
	if (df_expect_size_eq(t, 2, offers.count, "the .sub is paired and the last name is beyond the cap", __FILE__,
	                      __LINE__))
	{
		const df_subtitle_offer* sc = (const df_subtitle_offer*)offers.p;
		df_expect_text_eq(t, df_cs("Movie.de forced.ass"), sc[0].title, "quoted name remains whole", __FILE__,
		                  __LINE__);
		DD_EXPECT(t, sc[0].forced);
		df_expect_text_eq(t, df_cs("Movie.idx"), sc[1].title, "the .idx names the pair", __FILE__, __LINE__);
	}
	df_array_free(&offers);
}

static void should_read_subtitle_text_in_a_legacy_code_page(dd_test* t)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 1024);
	df_expect_text_eq(t, df_cs("caf\xC3\xA9"), df_subtitle_text_as_utf8(df_cs("caf\xE9"), &arena), "Windows-1252",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("\xE2\x82\xAC 5"), df_subtitle_text_as_utf8(df_cs("\x80 5"), &arena), "the euro sign",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("caf\xC3\xA9"), df_subtitle_text_as_utf8(df_cs("caf\xC3\xA9"), &arena),
	                  "UTF-8 is left alone", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("plain"), df_subtitle_text_as_utf8(df_cs("plain"), &arena), "and so is ASCII", __FILE__,
	                  __LINE__);
	dd_arena_free(&arena);
}

static void should_decode_subtitle_sidecars(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t srt_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string folder = df_test_temps_next_folder(df_cs("subtitles"),
	                                                   dd_slice_of(storage->folder_buf, sizeof storage->folder_buf));
	uint8_t plain_buf[512];

	const dd_string srt = av2_path_join(folder, df_cs("Movie.srt"),
	                                    dd_slice_of(storage->srt_buf, sizeof storage->srt_buf));
	const dd_string srt_body = df_cs("1\r\n00:00:01,000 --> 00:00:02,500\r\nHello <i>world</i>\r\n\r\n"
	                                 "2\r\n00:00:03,000 --> 00:00:04,000\r\nSecond line\r\ncaf\xE9\r\n\r\n");
	(void)df_test_write_file(srt, dd_view_u8_make(srt_body.p, srt_body.len));

	df_subtitle_file from_srt;
	df_subtitle_file_init(&from_srt);
	df_decode_subtitle_file(srt, &from_srt);
	df_expect_size_eq(t, 2, from_srt.events.count, "two SRT cues", __FILE__, __LINE__);
	if (from_srt.events.count == 2)
	{
		const df_subtitle_event* evs = (const df_subtitle_event*)from_srt.events.p;
		df_expect_bool_eq(t, true, fabs(evs[0].start - 1.0) <= 0.001 && fabs(evs[0].end - 2.5) <= 0.001, "timed",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, evs[0].has_text, "text", __FILE__, __LINE__);
		const dd_string p0 = evs[0].has_text
		                         ? df_subtitle_text_plain(&evs[0].text, dd_slice_of(plain_buf, sizeof plain_buf))
		                         : df_cs("");
		df_expect_text_ieq(t, df_cs("Hello world"), p0, "its tags read as styles", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  evs[0].has_text && evs[0].text.runs.count > 0 &&
		                      ((const df_subtitle_run*)df_array_last(&evs[0].text.runs))->italic,
		                  "italic", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, evs[0].gen, "a sidecar's lines belong to no seek", __FILE__, __LINE__);
		const dd_string p1 = evs[1].has_text
		                         ? df_subtitle_text_plain(&evs[1].text, dd_slice_of(plain_buf, sizeof plain_buf))
		                         : df_cs("");
		df_expect_text_eq(t, df_cs("Second line\ncaf\xC3\xA9"), p1, "two lines, in Windows-1252", __FILE__, __LINE__);
	}
	df_subtitle_file_free(&from_srt);

	uint8_t vtt_buf[DF_PATH_CAP];
	const dd_string vtt = av2_path_join(folder, df_cs("Movie.vtt"), dd_slice_of(vtt_buf, sizeof vtt_buf));
	const dd_string vtt_body = df_cs("WEBVTT\n\n00:00:01.000 --> 00:00:02.000\nHello from WebVTT\n\n");
	(void)df_test_write_file(vtt, dd_view_u8_make(vtt_body.p, vtt_body.len));
	df_subtitle_file from_vtt;
	df_subtitle_file_init(&from_vtt);
	df_decode_subtitle_file(vtt, &from_vtt);
	df_expect_size_eq(t, 1, from_vtt.events.count, "a WebVTT cue", __FILE__, __LINE__);
	if (from_vtt.events.count > 0)
	{
		const df_subtitle_event* ev0 = (const df_subtitle_event*)from_vtt.events.p;
		const dd_string pv = ev0->has_text
		                         ? df_subtitle_text_plain(&ev0->text, dd_slice_of(plain_buf, sizeof plain_buf))
		                         : df_cs("");
		df_expect_text_ieq(t, df_cs("Hello from WebVTT"), pv, "WebVTT text", __FILE__, __LINE__);
	}
	df_subtitle_file_free(&from_vtt);

	uint8_t ass_buf[DF_PATH_CAP];
	const dd_string ass = av2_path_join(folder, df_cs("Movie.ass"), dd_slice_of(ass_buf, sizeof ass_buf));
	const dd_string ass_body = df_cs(
		"[Script Info]\nScriptType: v4.00+\nPlayResX: 640\nPlayResY: 360\n\n[V4+ Styles]\n"
		"Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, "
		"Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, "
		"Alignment, MarginL, MarginR, MarginV, Encoding\n"
		"Style: Default,Arial,24,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,2,0,2,10,10,10,1\n"
		"Style: Top,Arial,24,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,2,0,8,10,10,10,1\n\n"
		"[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
		"Dialogue: 0,0:00:01.00,0:00:03.00,Top,,0,0,0,,{\\b1}Sign{\\b0} text\n");
	(void)df_test_write_file(ass, dd_view_u8_make(ass_body.p, ass_body.len));
	df_subtitle_file from_ass;
	df_subtitle_file_init(&from_ass);
	df_decode_subtitle_file(ass, &from_ass);
	df_expect_i32_eq(t, 640, from_ass.script.play_res_x, "the script's canvas", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, from_ass.events.count, "an ASS line", __FILE__, __LINE__);
	if (from_ass.events.count == 1 && ((const df_subtitle_event*)from_ass.events.p)[0].has_text)
	{
		const df_subtitle_event* ev0 = (const df_subtitle_event*)from_ass.events.p;
		df_expect_i32_eq(t, 8, ev0->text.alignment, "its style's alignment", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Sign text"),
		                   df_subtitle_text_plain(&ev0->text, dd_slice_of(plain_buf, sizeof plain_buf)), "its text",
		                   __FILE__, __LINE__);
		df_expect_bool_eq(t, true, ev0->text.runs.count > 0 && ((const df_subtitle_run*)ev0->text.runs.p)[0].bold,
		                  "and overrides", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(ev0->end - 3.0) <= 0.001, "its end", __FILE__, __LINE__);
	}
	df_subtitle_file_free(&from_ass);

	uint8_t missing_buf[DF_PATH_CAP];
	const dd_string missing = av2_path_join(folder, df_cs("missing.srt"), dd_slice_of(missing_buf, sizeof missing_buf));
	df_subtitle_file from_missing;
	df_subtitle_file_init(&from_missing);
	df_decode_subtitle_file(missing, &from_missing);
	df_expect_size_eq(t, 0, from_missing.events.count, "no file, no lines", __FILE__, __LINE__);
	df_subtitle_file_free(&from_missing);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void av2_append_be16(df_array* out, int32_t v)
{
	const uint8_t b[2] = {(uint8_t)((v >> 8) & 0xFF), (uint8_t)(v & 0xFF)};
	(void)df_array_append(out, dd_view_u8_make(b, 2));
}

static void av2_append_pgs_segment(df_array* out, uint32_t pts, uint8_t type, dd_view_u8 data)
{
	const uint8_t hdr[11] = {
		'P',
		'G',
		(uint8_t)((pts >> 24) & 0xFFu),
		(uint8_t)((pts >> 16) & 0xFFu),
		(uint8_t)((pts >> 8) & 0xFFu),
		(uint8_t)(pts & 0xFFu),
		0,
		0,
		0,
		0,
		type,
	};
	(void)df_array_append(out, dd_view_u8_make(hdr, sizeof hdr));
	av2_append_be16(out, (int32_t)data.len);
	(void)df_array_append(out, data);
}

static void av2_append_pgs_display_set(df_array* out, double seconds, int32_t composition, ld_size canvas, bool has_at,
                                       ld_point at)
{
	const uint32_t pts = (uint32_t)llround(seconds * 90000.0);

	df_array pcs;
	df_array_init(&pcs, sizeof(uint8_t));
	av2_append_be16(&pcs, canvas.width);
	av2_append_be16(&pcs, canvas.height);
	const uint8_t state_byte = 0x10;
	(void)df_array_append(&pcs, dd_view_u8_make(&state_byte, 1));
	av2_append_be16(&pcs, composition);
	const uint8_t flags[4] = {(uint8_t)(has_at ? 0x80 : 0x00), 0x00, 0x00, (uint8_t)(has_at ? 0x01 : 0x00)};
	(void)df_array_append(&pcs, dd_view_u8_make(flags, sizeof flags));
	if (has_at)
	{
		av2_append_be16(&pcs, 0);
		av2_append_be16(&pcs, 0);
		av2_append_be16(&pcs, at.x);
		av2_append_be16(&pcs, at.y);
	}
	av2_append_pgs_segment(out, pts, 0x16, df_array_bytes(&pcs));
	df_array_free(&pcs);

	if (has_at)
	{
		static const uint8_t pal[7] = {0x00, 0x00, 0x01, 0xEB, 0x80, 0x80, 0xFF};
		av2_append_pgs_segment(out, pts, 0x14, dd_view_u8_make(pal, sizeof pal));

		static const uint8_t rle[10] = {0x00, 0x84, 0x01, 0x00, 0x00, 0x00, 0x84, 0x01, 0x00, 0x00};
		const int32_t length = (int32_t)sizeof rle + 4;
		df_array ods;
		df_array_init(&ods, sizeof(uint8_t));
		av2_append_be16(&ods, 0);
		const uint8_t seq[3] = {0x00, 0xC0, (uint8_t)((length >> 16) & 0xFF)};
		(void)df_array_append(&ods, dd_view_u8_make(seq, sizeof seq));
		av2_append_be16(&ods, length & 0xFFFF);
		av2_append_be16(&ods, 4);
		av2_append_be16(&ods, 2);
		(void)df_array_append(&ods, dd_view_u8_make(rle, sizeof rle));
		av2_append_pgs_segment(out, pts, 0x15, df_array_bytes(&ods));
		df_array_free(&ods);
	}

	av2_append_pgs_segment(out, pts, 0x80, dd_view_u8_make(NULL, 0));
}

// A Blu-ray's subtitles as a .sup file: PGS pictures with no end of their own, each on the canvas its own
// presentation states - which a decoder knows only once the picture decodes, and which can change.
static void should_read_picture_subtitles_from_a_sup_file(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".sup"), dd_slice_of(path_buf, sizeof path_buf));

	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	av2_append_pgs_display_set(&bytes, 1.0, 0, (ld_size){720, 480}, true, (ld_point){100, 400});
	av2_append_pgs_display_set(&bytes, 2.0, 1, (ld_size){1920, 1080}, true, (ld_point){900, 1000});
	av2_append_pgs_display_set(&bytes, 3.0, 2, (ld_size){1920, 1080}, false, (ld_point){0, 0});
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&bytes)), "the file is written", __FILE__,
	                  __LINE__);
	df_array_free(&bytes);

	df_subtitle_file file;
	df_subtitle_file_init(&file);
	df_decode_subtitle_file(path, &file);
	df_expect_size_eq(t, 2, file.events.count, "two pictures, and a clear that ends the second", __FILE__, __LINE__);
	if (file.events.count == 2)
	{
		const df_subtitle_event* first = &((const df_subtitle_event*)file.events.p)[0];
		const df_subtitle_event* second = &((const df_subtitle_event*)file.events.p)[1];
		df_expect_bool_eq(t, true, fabs(first->start - 1.0) <= 0.001 && fabs(first->end - 2.0) <= 0.001,
		                  "the next picture ends the first", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(second->start - 2.0) <= 0.001 && fabs(second->end - 3.0) <= 0.001,
		                  "and the clear the second", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, first->canvas.width == 720 && first->canvas.height == 480,
		                  "each on the canvas its presentation states", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, second->canvas.width == 1920 && second->canvas.height == 1080, "which can change",
		                  __FILE__, __LINE__);
		const df_subtitle_image* img0 = first->images.count == 1 ? (const df_subtitle_image*)first->images.p : NULL;
		df_expect_bool_eq(t, true,
		                  img0 != NULL && img0->rect.left == 100 && img0->rect.top == 400 &&
		                      (img0->rect.right - img0->rect.left) == 4 && (img0->rect.bottom - img0->rect.top) == 2,
		                  "placed on it", __FILE__, __LINE__);
	}
	df_subtitle_file_free(&file);
}

static void av2_mkv_element(df_array* out, dd_view_u8 id, dd_view_u8 body)
{
	(void)df_array_append(out, id);
	const uint8_t marker = 0x01;
	(void)df_array_append(out, dd_view_u8_make(&marker, 1));
	const uint64_t size = (uint64_t)body.len;
	for (int shift = 48; shift >= 0; shift -= 8)
	{
		const uint8_t b = (uint8_t)((size >> shift) & 0xFFu);
		(void)df_array_append(out, dd_view_u8_make(&b, 1));
	}
	(void)df_array_append(out, body);
}

static void av2_mkv_uint(df_array* out, dd_view_u8 id, uint64_t value)
{
	uint8_t body[8];
	for (int i = 0; i < 8; ++i)
	{
		body[i] = (uint8_t)((value >> (56 - i * 8)) & 0xFFu);
	}
	av2_mkv_element(out, id, dd_view_u8_make(body, 8));
}

static void av2_mkv_text_block(df_array* out, int32_t time_ms, int32_t duration_ms, dd_string text)
{
	df_array block;
	df_array_init(&block, sizeof(uint8_t));
	const uint8_t hdr[4] = {0x81, (uint8_t)((time_ms >> 8) & 0xFF), (uint8_t)(time_ms & 0xFF), 0x00};
	(void)df_array_append(&block, dd_view_u8_make(hdr, sizeof hdr));
	(void)df_array_append(&block, dd_view_u8_make(text.p, text.len));

	df_array group;
	df_array_init(&group, sizeof(uint8_t));
	const uint8_t id_block[1] = {0xA1};
	const uint8_t id_dur[1] = {0x9B};
	const uint8_t id_group[1] = {0xA0};
	av2_mkv_element(&group, dd_view_u8_make(id_block, 1), df_array_bytes(&block));
	av2_mkv_uint(&group, dd_view_u8_make(id_dur, 1), (uint64_t)duration_ms);
	av2_mkv_element(out, dd_view_u8_make(id_group, 1), df_array_bytes(&group));

	df_array_free(&group);
	df_array_free(&block);
}

static void av2_make_subtitle_mkv(df_array* out)
{
	static const uint8_t id_ebml[4] = {0x1A, 0x45, 0xDF, 0xA3};
	static const uint8_t id_ver[2] = {0x42, 0x86};
	static const uint8_t id_rver[2] = {0x42, 0xF7};
	static const uint8_t id_idlen[2] = {0x42, 0xF2};
	static const uint8_t id_szlen[2] = {0x42, 0xF3};
	static const uint8_t id_doctype[2] = {0x42, 0x82};
	static const uint8_t id_dver[2] = {0x42, 0x87};
	static const uint8_t id_drver[2] = {0x42, 0x85};

	df_array hdr_body;
	df_array_init(&hdr_body, sizeof(uint8_t));
	av2_mkv_uint(&hdr_body, dd_view_u8_make(id_ver, 2), 1);
	av2_mkv_uint(&hdr_body, dd_view_u8_make(id_rver, 2), 1);
	av2_mkv_uint(&hdr_body, dd_view_u8_make(id_idlen, 2), 4);
	av2_mkv_uint(&hdr_body, dd_view_u8_make(id_szlen, 2), 8);
	av2_mkv_element(&hdr_body, dd_view_u8_make(id_doctype, 2), dd_view_u8_make((const uint8_t*)"matroska", 8));
	av2_mkv_uint(&hdr_body, dd_view_u8_make(id_dver, 2), 4);
	av2_mkv_uint(&hdr_body, dd_view_u8_make(id_drver, 2), 2);
	av2_mkv_element(out, dd_view_u8_make(id_ebml, 4), df_array_bytes(&hdr_body));
	df_array_free(&hdr_body);

	static const uint8_t id_info[4] = {0x15, 0x49, 0xA9, 0x66};
	static const uint8_t id_tc[3] = {0x2A, 0xD7, 0xB1};
	static const uint8_t id_mux[2] = {0x4D, 0x80};
	static const uint8_t id_wrt[2] = {0x57, 0x41};
	df_array info_body;
	df_array_init(&info_body, sizeof(uint8_t));
	av2_mkv_uint(&info_body, dd_view_u8_make(id_tc, 3), 1000000);
	av2_mkv_element(&info_body, dd_view_u8_make(id_mux, 2), dd_view_u8_make((const uint8_t*)"test", 4));
	av2_mkv_element(&info_body, dd_view_u8_make(id_wrt, 2), dd_view_u8_make((const uint8_t*)"test", 4));

	static const uint8_t id_tnum[1] = {0xD7};
	static const uint8_t id_tuid[2] = {0x73, 0xC5};
	static const uint8_t id_ttype[1] = {0x83};
	static const uint8_t id_cid[1] = {0x86};
	static const uint8_t id_lang[3] = {0x22, 0xB5, 0x9C};
	static const uint8_t id_forced[2] = {0x55, 0xAA};
	df_array track_body;
	df_array_init(&track_body, sizeof(uint8_t));
	av2_mkv_uint(&track_body, dd_view_u8_make(id_tnum, 1), 1);
	av2_mkv_uint(&track_body, dd_view_u8_make(id_tuid, 2), 1);
	av2_mkv_uint(&track_body, dd_view_u8_make(id_ttype, 1), 0x11);
	av2_mkv_element(&track_body, dd_view_u8_make(id_cid, 1), dd_view_u8_make((const uint8_t*)"S_TEXT/UTF8", 11));
	av2_mkv_element(&track_body, dd_view_u8_make(id_lang, 3), dd_view_u8_make((const uint8_t*)"eng", 3));
	av2_mkv_uint(&track_body, dd_view_u8_make(id_forced, 2), 1);

	static const uint8_t id_tracks[4] = {0x16, 0x54, 0xAE, 0x6B};
	static const uint8_t id_te[1] = {0xAE};
	df_array tracks_body;
	df_array_init(&tracks_body, sizeof(uint8_t));
	av2_mkv_element(&tracks_body, dd_view_u8_make(id_te, 1), df_array_bytes(&track_body));
	df_array_free(&track_body);

	static const uint8_t id_cluster[4] = {0x1F, 0x43, 0xB6, 0x75};
	static const uint8_t id_ctime[1] = {0xE7};
	df_array cluster_body;
	df_array_init(&cluster_body, sizeof(uint8_t));
	av2_mkv_uint(&cluster_body, dd_view_u8_make(id_ctime, 1), 0);
	av2_mkv_text_block(&cluster_body, 1000, 1500, df_cs("Hello <i>there</i>"));
	av2_mkv_text_block(&cluster_body, 3000, 1000, df_cs("Second line"));

	df_array seg_body;
	df_array_init(&seg_body, sizeof(uint8_t));
	av2_mkv_element(&seg_body, dd_view_u8_make(id_info, 4), df_array_bytes(&info_body));
	av2_mkv_element(&seg_body, dd_view_u8_make(id_tracks, 4), df_array_bytes(&tracks_body));
	av2_mkv_element(&seg_body, dd_view_u8_make(id_cluster, 4), df_array_bytes(&cluster_body));

	static const uint8_t id_seg[4] = {0x18, 0x53, 0x80, 0x67};
	av2_mkv_element(out, dd_view_u8_make(id_seg, 4), df_array_bytes(&seg_body));

	df_array_free(&seg_body);
	df_array_free(&cluster_body);
	df_array_free(&tracks_body);
	df_array_free(&info_body);
}

static void should_decode_an_embedded_subtitle_track(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mkv"), dd_slice_of(path_buf, sizeof path_buf));

	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	av2_make_subtitle_mkv(&bytes);
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&bytes)), "the file is written", __FILE__,
	                  __LINE__);
	df_array_free(&bytes);

	df_av_format_decoder* dec = df_av_format_decoder_create();
	if (!DD_EXPECT(t, dec != NULL))
	{
		return;
	}
	if (!df_expect_bool_eq(t, true, df_av_format_decoder_open_path(dec, path, DF_MEDIA_INTENT_PLAYBACK), "it opens",
	                       __FILE__, __LINE__))
	{
		df_av_format_decoder_destroy(dec);
		return;
	}
	df_av_format_decoder_init_streams(dec, -1, -1, false, false, false);

	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_format_decoder_info(dec, &info);
	const df_av_stream_info* stream = NULL;
	for (size_t i = 0; i < info.streams.count; ++i)
	{
		const df_av_stream_info* st = (const df_av_stream_info*)df_array_at(&info.streams, i);
		if (st->type == DF_AV_STREAM_SUBTITLE)
		{
			stream = st;
			break;
		}
	}
	if (!df_expect_bool_eq(t, true, stream != NULL, "it lists the subtitle stream", __FILE__, __LINE__))
	{
		df_av_media_info_free(&info);
		df_av_format_decoder_destroy(dec);
		return;
	}

	df_expect_bool_eq(t, true, stream->is_forced, "forced, as its track says", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_format_decoder_open_subtitle_stream(dec, stream->index), "the stream opens",
	                  __FILE__, __LINE__);
	df_av_media_info_free(&info);

	df_array events;
	df_array_init(&events, sizeof(df_subtitle_event));
	for (int i = 0; i < 100; ++i)
	{
		const df_av_packet* packet = df_av_format_decoder_read_packet(dec);
		if (packet == NULL || df_av_packet_is_eof(packet))
		{
			df_av_packet_release(packet);
			break;
		}
		df_av_format_decoder_decode_subtitle(dec, packet, 7, &events);
		df_av_packet_release(packet);
	}

	df_expect_size_eq(t, 2, events.count, "both lines", __FILE__, __LINE__);
	if (events.count == 2)
	{
		const df_subtitle_event* evs = (const df_subtitle_event*)events.p;
		uint8_t plain_buf[512];
		df_expect_bool_eq(t, true, fabs(evs[0].start - 1.0) <= 0.001, "the first starts at its block", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, fabs(evs[0].end - 2.5) <= 0.001, "and ends after its duration", __FILE__, __LINE__);
		const dd_string p0 = evs[0].has_text
		                         ? df_subtitle_text_plain(&evs[0].text, dd_slice_of(plain_buf, sizeof plain_buf))
		                         : df_cs("");
		df_expect_text_ieq(t, df_cs("Hello there"), p0, "its text", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  evs[0].has_text && evs[0].text.runs.count > 0 &&
		                      ((const df_subtitle_run*)df_array_last(&evs[0].text.runs))->italic,
		                  "its tags read as styles", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, evs[0].forced, "forced", __FILE__, __LINE__);
		df_expect_i32_eq(t, 7, evs[0].gen, "decoded in the session's seek generation", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(evs[1].start - 3.0) <= 0.001, "the second", __FILE__, __LINE__);
	}

	av2_free_events_array(&events);
	df_array_free(&events);
	df_av_format_decoder_destroy(dec);
}

static void should_open_a_video_with_its_sidecar_subtitles(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t video_buf[DF_PATH_CAP];
	uint8_t srt_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("sidecar-subtitles"),
	                                                   dd_slice_of(storage->folder_buf, sizeof storage->folder_buf));
	const dd_string video = av2_path_join(folder, df_cs("Clip.mp4"), dd_slice_of(video_buf, sizeof video_buf));
	const dd_string srt = av2_path_join(folder, df_cs("Clip.en.srt"), dd_slice_of(srt_buf, sizeof srt_buf));

	(void)av2_copy_file(av2_test_file(df_cs("gizmo.mp4"), dd_slice_of(src_buf, sizeof src_buf)), video);
	const dd_string srt_text = df_cs("1\n00:00:00,000 --> 00:00:30,000\nA line\n\n");
	(void)df_test_write_file(srt, dd_view_u8_make(srt_text.p, srt_text.len));

	df_subtitle_request request = {0};
	df_array_init(&request.sidecars, sizeof(df_subtitle_offer));
	df_sidecar_subtitle_offers(video, df_cs("Clip.en.srt Clip.xmp"), &request.sidecars);
	request.mode = DF_SUBTITLE_MODE_ALWAYS;
	request.language = df_intern(df_cs("en"));

	df_av_session* ses = df_make_test_session(NULL, NULL, av2_no_wake, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		df_array_free(&request.sidecars);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_expect_bool_eq(t, true,
	                  df_av_session_open(ses, video, df_files_file_type_from_name(video), 0.0, false, -1, -1, false,
	                                     false, false, false, NULL, NULL, &request),
	                  "the video opens", __FILE__, __LINE__);

	df_subtitle_state state;
	df_array_init(&state.offers, sizeof(df_subtitle_offer));
	state.choice = df_subtitle_choice_none();
	const bool has_state = df_av_session_subtitle_info(ses, &state);
	df_expect_bool_eq(t, true, has_state, "the session says what it offers", __FILE__, __LINE__);
	if (has_state)
	{
		df_expect_bool_eq(t, true, dd_string_eq(state.choice.sidecar, srt), "the English sidecar is shown", __FILE__,
		                  __LINE__);
		bool has_sidecar_offer = false;
		for (size_t i = 0; i < state.offers.count; ++i)
		{
			const df_subtitle_offer* o = (const df_subtitle_offer*)df_array_at(&state.offers, i);
			if (o->choice.sidecar.len != 0)
			{
				has_sidecar_offer = true;
				break;
			}
		}
		df_expect_bool_eq(t, true, has_sidecar_offer, "and offered", __FILE__, __LINE__);
	}
	df_array_free(&state.offers);

	df_av_session_process_io(ses, av2_no_wake, NULL, av2_no_wake, NULL);

	const double now = df_av_now();
	df_array shown;
	df_array_init(&shown, sizeof(df_subtitle_event));
	df_av_session_subtitles(ses, now, &shown);
	df_expect_size_eq(t, 1, shown.count, "the line is on show from the start", __FILE__, __LINE__);
	av2_free_events_array(&shown);
	df_array_free(&shown);
	df_expect_bool_eq(t, true, df_av_session_subtitles_key(ses, now) != 0, "with a key", __FILE__, __LINE__);

	df_av_session_close(ses, false);
	df_av_session_release(ses);

	df_subtitle_request none = request;
	none.has_chosen = true;
	none.chosen = df_subtitle_choice_none();
	df_av_session* off = df_make_test_session(NULL, NULL, av2_no_wake, NULL);
	if (DD_EXPECT(t, off != NULL))
	{
		df_expect_bool_eq(t, true,
		                  df_av_session_open(off, video, df_files_file_type_from_name(video), 0.0, false, -1, -1, false,
		                                     false, false, false, NULL, NULL, &none),
		                  "the video opens again", __FILE__, __LINE__);
		df_subtitle_state off_state;
		df_array_init(&off_state.offers, sizeof(df_subtitle_offer));
		off_state.choice = df_subtitle_choice_none();
		const bool off_has = df_av_session_subtitle_info(off, &off_state);
		df_expect_bool_eq(t, true, off_has && df_subtitle_choice_is_none(&off_state.choice),
		                  "with subtitles turned off", __FILE__, __LINE__);
		df_array_free(&off_state.offers);
		df_av_session_close(off, false);
		df_av_session_release(off);
	}

	df_array_free(&request.sidecars);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The lines on show are recorded into the scene, so a change to them is a rebuild rather than a replay: a
// replay presented the lines it was recorded with, and a new line waited for whatever next repainted the
// view. The rebuild is asked for once per change, since a view that does not draw the picture never records
// what was asked for and must not be repainted on every tick for it.
static void should_rebuild_the_scene_once_for_each_subtitle_change(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t video_buf[DF_PATH_CAP];
	uint8_t srt_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("subtitle-repaint"),
	                                                   dd_slice_of(storage->folder_buf, sizeof storage->folder_buf));
	const dd_string video = av2_path_join(folder, df_cs("Clip.mp4"), dd_slice_of(video_buf, sizeof video_buf));
	const dd_string srt = av2_path_join(folder, df_cs("Clip.en.srt"), dd_slice_of(srt_buf, sizeof srt_buf));

	(void)av2_copy_file(av2_test_file(df_cs("gizmo.mp4"), dd_slice_of(src_buf, sizeof src_buf)), video);
	const dd_string srt_text = df_cs("1\n00:00:00,000 --> 00:00:30,000\nA line\n\n");
	(void)df_test_write_file(srt, dd_view_u8_make(srt_text.p, srt_text.len));

	df_subtitle_request request = {0};
	df_array_init(&request.sidecars, sizeof(df_subtitle_offer));
	df_sidecar_subtitle_offers(video, df_cs("Clip.en.srt"), &request.sidecars);
	request.mode = DF_SUBTITLE_MODE_ALWAYS;
	request.language = df_intern(df_cs("en"));

	df_av_session* ses = df_make_test_session(NULL, NULL, av2_no_wake, NULL);
	if (!DD_EXPECT(t, ses != NULL))
	{
		df_array_free(&request.sidecars);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_expect_bool_eq(t, true,
	                  df_av_session_open(ses, video, df_files_file_type_from_name(video), 0.0, false, -1, -1, false,
	                                     false, false, false, NULL, NULL, &request),
	                  "the video opens", __FILE__, __LINE__);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	df_common_display_state common;
	df_common_display_state_init(&common);
	df_display_state* display = df_display_state_create(&common);
	if (fx != NULL && display != NULL)
	{
		df_display_state_update_av_session(display, &fx->state, ses);
		df_av_session_process_io(ses, av2_no_wake, NULL, av2_no_wake, NULL);

		const double now = df_av_now();
		df_expect_bool_eq(t, true, df_av_session_subtitles_key(ses, now) != 0, "a line is on show", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_display_state_update_for_present(display, &fx->state, now) == DF_RENDER_INVALID,
		                  "a line nothing has drawn yet rebuilds the scene", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_display_state_update_for_present(display, &fx->state, now) == DF_RENDER_VALID,
		                  "and asks once: a view that does not draw the picture is not repainted on every tick",
		                  __FILE__, __LINE__);
	}

	df_display_state_release(display);
	df_common_display_state_free(&common);
	df_test_fixture_destroy(fx);
	df_av_session_close(ses, false);
	df_av_session_release(ses);
	df_array_free(&request.sidecars);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* ---- Lossless edits tests ------------------------------------------------------------------------------------ */

static const char* av2_cstr(dd_string s, char buf[DF_PATH_CAP])
{
	const dd_string v = df_text_copy(dd_slice_of((uint8_t*)buf, DF_PATH_CAP), s);
	return (const char*)v.p;
}

// Edit's trims copy a video's own packets from the key frame at or before the start. indy.mp4's key frames
// are ten seconds apart, so a start between two lands within a group of pictures: the copy keeps the frames
// before it, and its edit list starts playback at the start itself. The first picture the copy shows is the
// very frame the source shows there - decoded from the same packets, so bit for bit the same.
static void should_trim_a_video_from_a_key_frame_without_reencoding(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];
	const dd_string source = av2_test_file(df_cs("indy.mp4"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(dst_buf, sizeof dst_buf));

	df_av_edits edits = {0};
	edits.start = 25.0;
	edits.end = 40.0;

	const df_av_remux_result result = df_av_remux(source, path, &edits, &df_test_cancel, df_test_cancel_gen);
	char msg[DF_LINE_CAP + 64];
	(void)snprintf(msg, sizeof msg, "the trim is written: %s", result.error);
	df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

	df_av_format_decoder* copy = df_av_format_decoder_create();
	df_av_format_decoder* original = df_av_format_decoder_create();
	if (copy != NULL && original != NULL)
	{
		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(copy, path, DF_MEDIA_INTENT_THUMBNAIL),
		                  "the copy opens", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(copy, -1, -1, false, false, false);
		const double length = df_av_format_decoder_end_time(copy) - df_av_format_decoder_start_time(copy);
		(void)snprintf(msg, sizeof msg, "the copy lasts what was kept, not %f", length);
		df_expect_bool_eq(t, true, fabs(length - 15.0) < 0.5, msg, __FILE__, __LINE__);

		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(original, source, DF_MEDIA_INTENT_THUMBNAIL),
		                  "the source opens", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(original, -1, -1, false, false, false);

		const ld_size max_dim = {320, 320};
		df_image* expected = NULL;
		df_image* actual = NULL;
		df_expect_bool_eq(t, true,
		                  df_av_format_decoder_extract_frame_at(original, &expected, max_dim, 25.0, 0.0,
		                                                        &df_test_cancel, df_test_cancel_gen),
		                  "the source's frame at the start", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  df_av_format_decoder_extract_frame_at(copy, &actual, max_dim, 0.0, 0.0, &df_test_cancel,
		                                                        df_test_cancel_gen),
		                  "the copy's first frame", __FILE__, __LINE__);
		if (expected != NULL && actual != NULL)
		{
			const dd_image_view va = df_image_view(actual);
			const dd_image_view ve = df_image_view(expected);
			(void)snprintf(msg, sizeof msg,
			               "the copy starts on the start's own frame (source frame at %f, copy's at %f)",
			               (double)expected->timestamp / 1000000.0, (double)actual->timestamp / 1000000.0);
			df_expect_bool_eq(t, true, draw_surface_pixel_difference(&va, &ve) == DRAW_DIFFERENCE_EQUAL, msg, __FILE__,
			                  __LINE__);
		}
		df_image_release(actual);
		df_image_release(expected);
	}
	df_av_format_decoder_destroy(original);
	df_av_format_decoder_destroy(copy);

	df_expect_bool_eq(t, true, av2_file_size(path) < av2_file_size(source) / 2,
	                  "the copy holds only what was kept, and the frames it is decoded from", __FILE__, __LINE__);
}

typedef struct av2_timed_entry
{
	uint64_t key;
	double time;
	int32_t count;
} av2_timed_entry;

typedef struct av2_timed_packets
{
	df_hash pic_map;
	df_array pic_entries; /* av2_timed_entry */
	df_hash snd_map;
	df_array snd_entries; /* av2_timed_entry */
} av2_timed_packets;

static void av2_timed_packets_init(av2_timed_packets* tp)
{
	df_hash_init(&tp->pic_map);
	df_array_init(&tp->pic_entries, sizeof(av2_timed_entry));
	df_hash_init(&tp->snd_map);
	df_array_init(&tp->snd_entries, sizeof(av2_timed_entry));
}

static void av2_timed_packets_free(av2_timed_packets* tp)
{
	df_array_free(&tp->snd_entries);
	df_hash_free(&tp->snd_map);
	df_array_free(&tp->pic_entries);
	df_hash_free(&tp->pic_map);
}

static void av2_timed_packets_record(df_hash* map, df_array* entries, uint64_t key, double time)
{
	uint64_t idx = 0;
	if (df_hash_get(map, key, &idx))
	{
		av2_timed_entry* e = (av2_timed_entry*)df_array_at(entries, (size_t)idx);
		e->time = time;
		e->count += 1;
	}
	else
	{
		const size_t new_idx = entries->count;
		av2_timed_entry* e = (av2_timed_entry*)df_array_push(entries);
		if (e != NULL)
		{
			e->key = key;
			e->time = time;
			e->count = 1;
			(void)df_hash_put(map, key, (uint64_t)new_idx);
		}
	}
}

static av2_timed_packets av2_timed_packets_of(dd_test* t, dd_string path, double from, double to)
{
	av2_timed_packets result;
	av2_timed_packets_init(&result);

	char cpath[DF_PATH_CAP];
	AVFormatContext* fc = NULL;
	df_expect_i32_eq(t, 0, avformat_open_input(&fc, av2_cstr(path, cpath), NULL, NULL), "the file opens", __FILE__,
	                 __LINE__);
	if (fc == NULL)
	{
		return result;
	}
	df_expect_bool_eq(t, true, avformat_find_stream_info(fc, NULL) >= 0, "the file is read", __FILE__, __LINE__);
	const int video = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
	const int audio = av_find_best_stream(fc, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
	df_expect_bool_eq(t, true, video >= 0 && audio >= 0, "the file has a picture and sound", __FILE__, __LINE__);

	AVPacket* pkt = av_packet_alloc();
	while (pkt != NULL && av_read_frame(fc, pkt) >= 0)
	{
		const int index = pkt->stream_index;
		if ((index == video || index == audio) && pkt->pts != AV_NOPTS_VALUE)
		{
			const double ts = (double)pkt->pts * av_q2d(fc->streams[index]->time_base);
			if (ts >= from && ts <= to)
			{
				const uint64_t key = df_hash_bytes(dd_view_u8_make(pkt->data, (size_t)pkt->size));
				if (index == video)
				{
					av2_timed_packets_record(&result.pic_map, &result.pic_entries, key, ts);
				}
				else
				{
					av2_timed_packets_record(&result.snd_map, &result.snd_entries, key, ts);
				}
			}
		}
		av_packet_unref(pkt);
	}
	av_packet_free(&pkt);
	avformat_close_input(&fc);
	return result;
}

static void av2_compare_earlier(const df_array* copied, const df_hash* orig_map, const df_array* orig_entries,
                                double* out_least, double* out_most, size_t* out_found)
{
	double least = DBL_MAX;
	double most = -DBL_MAX;
	size_t found = 0;

	for (size_t i = 0; i < copied->count; ++i)
	{
		const av2_timed_entry* ce = (const av2_timed_entry*)df_array_at(copied, i);
		if (ce->count != 1)
		{
			continue;
		}
		uint64_t oidx = 0;
		if (!df_hash_get(orig_map, ce->key, &oidx))
		{
			continue;
		}
		const av2_timed_entry* oe = (const av2_timed_entry*)df_array_at(orig_entries, (size_t)oidx);
		if (oe->count != 1)
		{
			continue;
		}
		const double delta = oe->time - ce->time;
		if (delta < least)
		{
			least = delta;
		}
		if (delta > most)
		{
			most = delta;
		}
		found += 1;
	}

	*out_least = least;
	*out_most = most;
	*out_found = found;
}

// A trim cuts the sound where it cuts the picture. Every packet the copy holds is one of the source's, shown that much
// earlier than the source shows it - for the sound as for the picture - so what the copy plays at any moment is what
// the source played together. Where an edit list holds the start, the copy is shown from the start itself; elsewhere
// from the key frame before it.
static void should_keep_the_sound_with_the_picture_in_a_trim(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string source = av2_test_file(df_cs("indy.mp4"), dd_slice_of(src_buf, sizeof src_buf));
	const double start = 25.0;
	av2_timed_packets original = av2_timed_packets_of(t, source, start - 15.0, start + 10.0);

	static const char* const exts[2] = {".mp4", ".mkv"};
	static const bool exacts[2] = {true, false};

	for (size_t i = 0; i < 2; ++i)
	{
		uint8_t dst_buf[DF_PATH_CAP];
		const dd_string path = df_test_temps_next_path(df_cs(exts[i]), dd_slice_of(dst_buf, sizeof dst_buf));

		df_av_edits edits = {0};
		edits.start = start;
		edits.end = start + 6.0;

		const df_av_remux_result result = df_av_remux(source, path, &edits, &df_test_cancel, df_test_cancel_gen);
		char msg[DF_LINE_CAP + 64];
		(void)snprintf(msg, sizeof msg, "%s: %s", exts[i], result.error);
		df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

		av2_timed_packets copy = av2_timed_packets_of(t, path, -1.0e9, 1.0e9);

		double picture_least = 0.0;
		double picture_most = 0.0;
		size_t pictures = 0;
		double sound_least = 0.0;
		double sound_most = 0.0;
		size_t sounds = 0;
		av2_compare_earlier(&copy.pic_entries, &original.pic_map, &original.pic_entries, &picture_least, &picture_most,
		                    &pictures);
		av2_compare_earlier(&copy.snd_entries, &original.snd_map, &original.snd_entries, &sound_least, &sound_most,
		                    &sounds);

		(void)snprintf(msg, sizeof msg, "%s: the copy's frames and sound are the source's (%zu and %zu)", exts[i],
		               pictures, sounds);
		df_expect_bool_eq(t, true, pictures > 50 && sounds > 50, msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "%s: each moved by one amount (picture %.4f to %.4f, sound %.4f to %.4f)",
		               exts[i], picture_least, picture_most, sound_least, sound_most);
		df_expect_bool_eq(t, true, picture_most - picture_least < 0.001 && sound_most - sound_least < 0.001, msg,
		                  __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "%s: the sound by the picture's (picture %.4f, sound %.4f)", exts[i],
		               picture_least, sound_least);
		df_expect_bool_eq(t, true, fabs(sound_least - picture_least) < 0.001, msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "%s: the copy shows the source from %.3fs", exts[i], picture_least);
		df_expect_bool_eq(t, true, exacts[i] ? fabs(picture_least - start) < 0.05 : picture_least < start - 1.0, msg,
		                  __FILE__, __LINE__);

		av2_timed_packets_free(&copy);
	}

	av2_timed_packets_free(&original);
}

typedef struct av2_two_picture_video
{
	char path_buf[DF_PATH_CAP];
	dd_string path;
	df_array key_times; /* double */
	double shift;
	double frame;
} av2_two_picture_video;

static int32_t av2_cmp_i64(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const int64_t va = *(const int64_t*)a;
	const int64_t vb = *(const int64_t*)b;
	return va < vb ? -1 : (va > vb ? 1 : 0);
}

static int32_t av2_cmp_f64(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const double va = *(const double*)a;
	const double vb = *(const double*)b;
	return va < vb ? -1 : (va > vb ? 1 : 0);
}

#if defined(__GNUC__) || defined(__clang__)
#define DF_TEST_NOINLINE __attribute__((noinline))
#else
#define DF_TEST_NOINLINE
#endif

DF_TEST_NOINLINE static av2_two_picture_video av2_make_two_picture_video(dd_test* t, const char* muxer,
                                                                         dd_string extension)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return (av2_two_picture_video){0};
	}

	av2_two_picture_video result = {0};
	df_array_init(&result.key_times, sizeof(double));
	result.path = df_test_temps_next_path(extension, dd_slice_of((uint8_t*)result.path_buf, sizeof result.path_buf));

	const dd_string source = av2_test_file(df_cs("indy.mp4"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	char csrc[DF_PATH_CAP];
	char cdst[DF_PATH_CAP];
	av2_cstr(source, csrc);
	av2_cstr(result.path, cdst);

	AVFormatContext* ic = NULL;
	df_expect_i32_eq(t, 0, avformat_open_input(&ic, csrc, NULL, NULL), "the video opens", __FILE__, __LINE__);
	if (ic == NULL)
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return result;
	}
	df_expect_bool_eq(t, true, avformat_find_stream_info(ic, NULL) >= 0, "the video is read", __FILE__, __LINE__);
	const int video_index = av_find_best_stream(ic, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
	df_expect_bool_eq(t, true, video_index >= 0, "the video has a picture", __FILE__, __LINE__);
	const AVStream* in = ic->streams[video_index];
	const double seconds = av_q2d(in->time_base);

	df_array packets; /* AVPacket* */
	df_array times;   /* int64_t */
	df_array_init(&packets, sizeof(AVPacket*));
	df_array_init(&times, sizeof(int64_t));

	for (AVPacket* pkt = av_packet_alloc(); pkt != NULL; pkt = av_packet_alloc())
	{
		if (av_read_frame(ic, pkt) < 0)
		{
			av_packet_free(&pkt);
			break;
		}
		if (pkt->stream_index != video_index || pkt->pts == AV_NOPTS_VALUE)
		{
			av_packet_free(&pkt);
			continue;
		}
		*(int64_t*)df_array_push(&times) = pkt->pts;
		*(AVPacket**)df_array_push(&packets) = pkt;
	}

	df_expect_bool_eq(t, true, packets.count > 2, "the picture's frames are timed", __FILE__, __LINE__);
	(void)df_array_sort(&times, av2_cmp_i64, NULL);
	const int64_t first = *(const int64_t*)df_array_at(&times, 0);
	const int64_t last = *(const int64_t*)df_array_last(&times);
	const double frame = (double)(last - first) / (double)(times.count - 1) * seconds;

	for (size_t i = 0; i < packets.count; ++i)
	{
		const AVPacket* p = *(AVPacket* const*)df_array_at(&packets, i);
		if ((p->flags & AV_PKT_FLAG_KEY) != 0)
		{
			*(double*)df_array_push(&result.key_times) = (double)(p->pts - first) * seconds;
		}
	}
	(void)df_array_sort(&result.key_times, av2_cmp_f64, NULL);
	df_expect_bool_eq(t, true, result.key_times.count >= 4, "indy.mp4 has key frames to fall between", __FILE__,
	                  __LINE__);

	const double* kt = (const double*)result.key_times.p;
	const double gap = kt[3] - kt[2];
	const size_t frames = 2 * (size_t)llround(gap / 4.0 / frame);
	const int64_t shift = *(const int64_t*)df_array_at(&times, frames) - first;
	result.shift = (double)shift * seconds;
	result.frame = frame;

	AVFormatContext* oc = NULL;
	df_expect_bool_eq(t, true, avformat_alloc_output_context2(&oc, NULL, muxer, cdst) >= 0 && oc != NULL,
	                  "a writer for the file", __FILE__, __LINE__);
	if (oc != NULL)
	{
		for (int i = 0; i < 2; ++i)
		{
			AVStream* os = avformat_new_stream(oc, NULL);
			df_expect_bool_eq(t, true, os != NULL && avcodec_parameters_copy(os->codecpar, in->codecpar) >= 0,
			                  "a picture of the file", __FILE__, __LINE__);
			if (os != NULL)
			{
				os->codecpar->codec_tag = 0;
				os->time_base = in->time_base;
			}
		}

		df_expect_bool_eq(t, true, avio_open(&oc->pb, cdst, AVIO_FLAG_WRITE) >= 0, "the file is created", __FILE__,
		                  __LINE__);
		char hmsg[128];
		(void)snprintf(hmsg, sizeof hmsg, "%s: its header is written", muxer);
		df_expect_bool_eq(t, true, avformat_write_header(oc, NULL) >= 0, hmsg, __FILE__, __LINE__);

		for (size_t i = 0; i < packets.count; ++i)
		{
			const AVPacket* p = *(AVPacket* const*)df_array_at(&packets, i);
			for (int s = 0; s < 2; ++s)
			{
				AVPacket* copy = av_packet_clone(p);
				df_expect_bool_eq(t, true, copy != NULL, "a frame is copied", __FILE__, __LINE__);
				if (copy != NULL)
				{
					if (s == 1 && copy->pts != AV_NOPTS_VALUE)
					{
						copy->pts += shift;
					}
					if (s == 1 && copy->dts != AV_NOPTS_VALUE)
					{
						copy->dts += shift;
					}
					av_packet_rescale_ts(copy, in->time_base, oc->streams[s]->time_base);
					copy->stream_index = s;
					copy->pos = -1;
					const int written = av_interleaved_write_frame(oc, copy);
					av_packet_free(&copy);
					df_expect_bool_eq(t, true, written >= 0, "a frame is written", __FILE__, __LINE__);
				}
			}
		}

		df_expect_bool_eq(t, true, av_write_trailer(oc) >= 0, "the file is finished", __FILE__, __LINE__);
		avio_closep(&oc->pb);
		avformat_free_context(oc);
	}

	for (size_t i = 0; i < packets.count; ++i)
	{
		AVPacket* p = *(AVPacket**)df_array_at(&packets, i);
		av_packet_free(&p);
	}
	df_array_free(&times);
	df_array_free(&packets);
	avformat_close_input(&ic);
	dd_free(t->alloc, storage, sizeof *storage);
	return result;
}

static bool av2_pictures_start_on_key_frames(dd_string path, size_t expected_count)
{
	char cpath[DF_PATH_CAP];
	AVFormatContext* fc = NULL;
	if (avformat_open_input(&fc, av2_cstr(path, cpath), NULL, NULL) != 0)
	{
		return false;
	}
	if (avformat_find_stream_info(fc, NULL) < 0)
	{
		avformat_close_input(&fc);
		return false;
	}

	df_array first;
	df_array_init(&first, sizeof(int32_t));
	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		*(int32_t*)df_array_push(&first) = -1;
	}

	AVPacket* pkt = av_packet_alloc();
	while (pkt != NULL && av_read_frame(fc, pkt) >= 0)
	{
		int32_t* f = (int32_t*)df_array_at(&first, (size_t)pkt->stream_index);
		if (*f < 0)
		{
			*f = (pkt->flags & AV_PKT_FLAG_KEY) != 0 ? 1 : 0;
		}
		av_packet_unref(pkt);
	}
	av_packet_free(&pkt);

	size_t count = 0;
	bool all_key = true;
	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		if (fc->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
		{
			if (*(const int32_t*)df_array_at(&first, i) != 1)
			{
				all_key = false;
			}
			count += 1;
		}
	}
	df_array_free(&first);
	avformat_close_input(&fc);
	return all_key && count == expected_count;
}

// A trim's copy holds every picture from a key frame of its own, as each is decoded from its own. The second picture
// here has its last key frame before the start earlier than the first's, and its next after the end. With an edit
// list the copy keeps that key frame and hides it, so the second picture too starts on the frame shown at the start;
// without one it starts at its first key frame from where the copy does, rather than with frames nothing decodes.
static void should_trim_every_picture_from_a_key_frame_of_its_own(dd_test* t)
{
	static const char* const muxers[2] = {"mp4", "matroska"};
	static const char* const exts[2] = {".mp4", ".mkv"};
	static const bool exacts[2] = {true, false};

	for (size_t i = 0; i < 2; ++i)
	{
		av2_two_picture_video video = av2_make_two_picture_video(t, muxers[i], df_cs(exts[i]));
		video.path = df_cs(video.path_buf);
		if (video.key_times.count < 4)
		{
			df_array_free(&video.key_times);
			continue;
		}
		const double* keys = (const double*)video.key_times.p;
		const double gap = keys[3] - keys[2];
		const double start = keys[2] + video.frame * round((video.shift + gap * 0.3) / video.frame);

		df_av_edits edits = {0};
		edits.start = start + video.frame / 4.0;
		edits.end = start + gap * 0.15;

		uint8_t dst_buf[DF_PATH_CAP];
		const dd_string path = df_test_temps_next_path(df_cs(exts[i]), dd_slice_of(dst_buf, sizeof dst_buf));
		const df_av_remux_result result = df_av_remux(video.path, path, &edits, &df_test_cancel, df_test_cancel_gen);
		char msg[DF_LINE_CAP + 64];
		(void)snprintf(msg, sizeof msg, "%s: %s", muxers[i], result.error);
		df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "%s: each picture starts on a key frame", muxers[i]);
		df_expect_bool_eq(t, true, av2_pictures_start_on_key_frames(path, 2), msg, __FILE__, __LINE__);

		if (exacts[i])
		{
			const ld_size max_dim = {320, 320};
			df_av_format_decoder* original = df_av_format_decoder_create();
			df_av_format_decoder* copy = df_av_format_decoder_create();
			if (original != NULL && copy != NULL)
			{
				df_expect_bool_eq(t, true,
				                  df_av_format_decoder_open_path(original, video.path, DF_MEDIA_INTENT_THUMBNAIL),
				                  "the two pictures open", __FILE__, __LINE__);
				df_av_format_decoder_init_streams(original, 1, -1, false, false, false);
				df_image* expected = NULL;
				df_expect_bool_eq(t, true,
				                  df_av_format_decoder_extract_frame_at(original, &expected, max_dim,
				                                                        start - video.shift + video.frame / 4.0, 0.0,
				                                                        &df_test_cancel, df_test_cancel_gen),
				                  "the second picture's frame at the start", __FILE__, __LINE__);

				df_expect_bool_eq(t, true, df_av_format_decoder_open_path(copy, path, DF_MEDIA_INTENT_THUMBNAIL),
				                  "the copy opens", __FILE__, __LINE__);
				df_av_format_decoder_init_streams(copy, 1, -1, false, false, false);
				df_image* actual = NULL;
				df_expect_bool_eq(t, true,
				                  df_av_format_decoder_extract_frame_at(copy, &actual, max_dim, video.frame / 4.0, 0.0,
				                                                        &df_test_cancel, df_test_cancel_gen),
				                  "the copy's second picture decodes", __FILE__, __LINE__);
				if (expected != NULL && actual != NULL)
				{
					const dd_image_view va = df_image_view(actual);
					const dd_image_view ve = df_image_view(expected);
					(void)snprintf(msg, sizeof msg,
					               "and starts on the frame shown at the start (source frame at %f, copy's at %f)",
					               (double)expected->timestamp / 1000000.0, (double)actual->timestamp / 1000000.0);
					df_expect_bool_eq(t, true, draw_surface_pixel_difference(&va, &ve) == DRAW_DIFFERENCE_EQUAL, msg,
					                  __FILE__, __LINE__);
				}
				df_image_release(actual);
				df_image_release(expected);
			}
			df_av_format_decoder_destroy(copy);
			df_av_format_decoder_destroy(original);
		}

		df_array_free(&video.key_times);
	}
}

static void should_copy_a_video_without_its_sound(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];
	const dd_string source = av2_test_file(df_cs("gizmo.mp4"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(dst_buf, sizeof dst_buf));

	df_av_edit_plan plan;
	df_av_edit_plan_init(&plan);
	df_av_plan_edits(source, df_string_empty(), &plan);
	df_expect_bool_eq(t, true, plan.has_video && plan.has_audio, "gizmo.mp4 has a picture and sound", __FILE__,
	                  __LINE__);
	df_av_edit_plan_free(&plan);

	df_av_edits edits = {0};
	edits.remove_audio = true;
	const df_av_remux_result result = df_av_remux(source, path, &edits, &df_test_cancel, df_test_cancel_gen);
	char msg[DF_LINE_CAP + 64];
	(void)snprintf(msg, sizeof msg, "the copy is written: %s", result.error);
	df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

	df_av_format_decoder* copy = df_av_format_decoder_create();
	if (DD_EXPECT(t, copy != NULL))
	{
		df_expect_bool_eq(t, true, df_av_format_decoder_open_path(copy, path, DF_MEDIA_INTENT_METADATA),
		                  "the copy opens", __FILE__, __LINE__);
		df_av_format_decoder_init_streams(copy, -1, -1, false, false, false);
		df_expect_bool_eq(t, true, df_av_format_decoder_has_video(copy), "the copy keeps the picture", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, false, df_av_format_decoder_has_audio(copy), "the copy has no sound", __FILE__, __LINE__);
		df_av_format_decoder_destroy(copy);
	}
}

// A pasp box's aspect reaches only the demuxed stream, and the MP4 muxer writes the box from the codec parameters, so
// a copy that carried the aspect on the stream alone lost the box: what reads it - the scan, and players that do -
// saw the stored shape. anamorphic-pasp.mp4 declares its 16:9 only there.
static void should_keep_the_pixel_aspect_of_a_copied_video(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];
	const dd_string source = av2_test_file(df_cs("anamorphic-pasp.mp4"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(dst_buf, sizeof dst_buf));

	const df_av_edits edits = {0};
	const df_av_remux_result result = df_av_remux(source, path, &edits, &df_test_cancel, df_test_cancel_gen);
	char msg[DF_LINE_CAP + 64];
	(void)snprintf(msg, sizeof msg, "the copy is written: %s", result.error);
	df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

	df_files ff;
	(void)df_files_init(&ff);
	df_file_scan_result sr = df_ff_scan_file(&ff, path, df_string_empty());
	df_item_metadata md;
	df_file_scan_result_to_props(&sr, &md);
	df_expect_i32_eq(t, 640, md.width, "the copy is as wide as it is shown", __FILE__, __LINE__);
	df_expect_i32_eq(t, 360, md.height, "and as high, not as it is stored", __FILE__, __LINE__);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
}

// A turn is the track's matrix, which the scan and the player both read: every quarter is added to the turn the
// file already declares, in MP4 and in QuickTime alike.
static void should_turn_a_copied_video_by_its_track_matrix(dd_test* t)
{
	struct
	{
		uint8_t s0[DF_PATH_CAP];
		uint8_t s1[DF_PATH_CAP];
		uint8_t s2[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t s3[DF_PATH_CAP];
	const dd_string sources[4] = {
		av2_test_file(df_cs("gizmo.mp4"), dd_slice_of(storage->s0, sizeof storage->s0)),
		av2_test_file(df_cs("ipod.mov"), dd_slice_of(storage->s1, sizeof storage->s1)),
		av2_test_subfile(df_cs("excluded1"), df_cs("rotated90.mp4"), dd_slice_of(storage->s2, sizeof storage->s2)),
		av2_test_subfile(df_cs("excluded1"), df_cs("rotated90.mp4"), dd_slice_of(s3, sizeof s3)),
	};
	static const int32_t quarters[4] = {1, 2, 3, 2};
	static const dd_orientation expected[4] = {
		DD_ORIENTATION_RIGHT_TOP,
		DD_ORIENTATION_BOTTOM_RIGHT,
		DD_ORIENTATION_TOP_LEFT,
		DD_ORIENTATION_LEFT_BOTTOM,
	};

	df_files ff;
	(void)df_files_init(&ff);

	for (size_t i = 0; i < 4; ++i)
	{
		const dd_string path = df_test_temps_next_path(sys_path_extension(sources[i]),
		                                               dd_slice_of(storage->dst_buf, sizeof storage->dst_buf));

		df_av_edits edits = {0};
		edits.quarter_turns = quarters[i];
		const df_av_remux_result result = df_av_remux(sources[i], path, &edits, &df_test_cancel, df_test_cancel_gen);

		const dd_string sname = sys_path_file_name(sources[i]);
		char name[256];
		(void)snprintf(name, sizeof name, "%.*s turned %d quarters", (int)sname.len, (const char*)sname.p,
		               (int)quarters[i]);
		char msg[DF_LINE_CAP + 300];
		(void)snprintf(msg, sizeof msg, "%s: %s", name, result.error);
		df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

		df_file_scan_result sr = df_ff_scan_file(&ff, path, df_string_empty());
		df_item_metadata md;
		df_file_scan_result_to_props(&sr, &md);
		(void)snprintf(msg, sizeof msg, "%s: the scan", name);
		df_expect_orientation_eq(t, expected[i], md.orientation, msg, __FILE__, __LINE__);
		df_file_scan_result_free(&sr);

		df_av_session* ses = df_make_test_session(NULL, NULL, av2_no_wake, NULL);
		if (DD_EXPECT(t, ses != NULL))
		{
			df_expect_bool_eq(t, true,
			                  df_av_session_open(ses, path, df_files_file_type_from_name(path), 0.0, true, -1, -1,
			                                     false, false, false, false, NULL, NULL, NULL),
			                  "session opened", __FILE__, __LINE__);
			df_av_media_info info;
			df_av_media_info_init(&info);
			df_av_session_info(ses, &info);
			(void)snprintf(msg, sizeof msg, "%s: the player", name);
			df_expect_orientation_eq(t, expected[i], info.display_orientation, msg, __FILE__, __LINE__);
			df_av_media_info_free(&info);
			df_av_session_close(ses, false);
			df_av_session_release(ses);
		}
	}

	df_files_free(&ff);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Every container Edit rewrites, trimmed to its middle half: the copy is written in the source's format, plays,
// and is no longer than the source. Where the container has no edit list the copy starts at the key frame
// before the start, so it may hold a little more than was asked for, but never less.
static void should_trim_each_container_edit_rewrites(dd_test* t)
{
	static const char* const names[] = {
		"gizmo.mp4", "ipod.mov", "StPauls.MOV", "Byzantium.avi",  "gen.asf",
		"gen.wmv",   "gen.flv",  "gen.wav",     "Colorblind.mp3", "This Year's Love.m4a",
	};

	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		const dd_string source = av2_test_file(df_cs(names[i]), dd_slice_of(src_buf, sizeof src_buf));
		df_av_edit_plan plan;
		df_av_edit_plan_init(&plan);
		df_av_plan_edits(source, df_string_empty(), &plan);

		char msg[DF_LINE_CAP + 128];
		(void)snprintf(msg, sizeof msg, "%s can be edited", names[i]);
		df_expect_bool_eq(t, true, plan.can_edit, msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "%s has a length", names[i]);
		df_expect_bool_eq(t, true, plan.duration > 0.5, msg, __FILE__, __LINE__);

		df_av_edits edits = {0};
		edits.start = plan.duration * 0.25;
		edits.end = plan.duration * 0.75;

		const dd_string path = df_test_temps_next_path(sys_path_extension(source),
		                                               dd_slice_of(dst_buf, sizeof dst_buf));
		const df_av_remux_result result = df_av_remux(source, path, &edits, &df_test_cancel, df_test_cancel_gen);
		(void)snprintf(msg, sizeof msg, "%s: %s", names[i], result.error);
		df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

		df_av_format_decoder* copy = df_av_format_decoder_create();
		if (DD_EXPECT(t, copy != NULL))
		{
			(void)snprintf(msg, sizeof msg, "%s: the copy opens", names[i]);
			df_expect_bool_eq(t, true, df_av_format_decoder_open_path(copy, path, DF_MEDIA_INTENT_METADATA), msg,
			                  __FILE__, __LINE__);
			df_av_format_decoder_init_streams(copy, -1, -1, false, false, false);
			const double length = df_av_format_decoder_end_time(copy) - df_av_format_decoder_start_time(copy);
			const double kept = edits.end - edits.start;
			(void)snprintf(msg, sizeof msg, "%s: the copy lasts %f for %f kept of %f", names[i], length, kept,
			               plan.duration);
			df_expect_bool_eq(t, true, length > kept - 0.3 && length < plan.duration + 0.1, msg, __FILE__, __LINE__);
			df_av_format_decoder_destroy(copy);
		}
		df_av_edit_plan_free(&plan);
	}
}

// A trimmed sound file keeps its tags, which FFmpeg's muxer writes back from what its demuxer read.
static void should_keep_the_tags_of_a_trimmed_sound_file(dd_test* t)
{
	static const char* const names[2] = {"Colorblind.mp3", "This Year's Love.m4a"};
	df_files ff;
	(void)df_files_init(&ff);

	for (size_t i = 0; i < 2; ++i)
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		const dd_string source = av2_test_file(df_cs(names[i]), dd_slice_of(src_buf, sizeof src_buf));
		df_file_scan_result sr_before = df_ff_scan_file(&ff, source, df_string_empty());
		df_item_metadata before;
		df_file_scan_result_to_props(&sr_before, &before);

		char msg[DF_LINE_CAP + 64];
		(void)snprintf(msg, sizeof msg, "%s has a title", names[i]);
		df_expect_bool_eq(t, true, df_interned_text(before.title).len != 0, msg, __FILE__, __LINE__);

		df_av_edits edits = {0};
		edits.start = 1.0;
		edits.end = 3.0;
		const dd_string path = df_test_temps_next_path(sys_path_extension(source),
		                                               dd_slice_of(dst_buf, sizeof dst_buf));
		const df_av_remux_result result = df_av_remux(source, path, &edits, &df_test_cancel, df_test_cancel_gen);
		(void)snprintf(msg, sizeof msg, "%s: %s", names[i], result.error);
		df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

		df_file_scan_result sr_after = df_ff_scan_file(&ff, path, df_string_empty());
		df_item_metadata after;
		df_file_scan_result_to_props(&sr_after, &after);
		(void)snprintf(msg, sizeof msg, "%s keeps its title", names[i]);
		df_expect_text_ieq(t, df_interned_text(before.title), df_interned_text(after.title), msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "%s keeps its artist", names[i]);
		df_expect_text_ieq(t, df_interned_text(df_item_details_of(&before)->artist),
		                   df_interned_text(df_item_details_of(&after)->artist), msg, __FILE__, __LINE__);

		df_file_scan_result_free(&sr_after);
		df_file_scan_result_free(&sr_before);
	}
	df_files_free(&ff);
}

static void should_plan_lossless_edits_by_format(dd_test* t)
{
	df_expect_text_ieq(t, df_cs("mpegts"), df_av_edit_muxer(df_cs(".MTS")), "an AVCHD stream is written back as one",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("ipod"), df_av_edit_muxer(df_cs(".m4a")),
	                   "an MPEG-4 audio file as the iPod muxer makes it", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("mov"), df_av_edit_muxer(df_cs("mov")), "with or without its dot", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_edit_muxer(df_cs(".mpg")).len == 0, "MPEG program streams are not rewritten",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_edit_muxer(df_cs(".jpg")).len == 0, "nor photos", __FILE__, __LINE__);

	uint8_t buf[DF_PATH_CAP];
	df_av_edit_plan video;
	df_av_edit_plan_init(&video);
	df_av_plan_edits(av2_test_file(df_cs("gizmo.mp4"), dd_slice_of(buf, sizeof buf)), df_string_empty(), &video);
	df_expect_bool_eq(t, true, video.can_edit && video.has_video, "an MP4 video", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, video.can_rotate, "turns in its track matrix", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, video.exact_start, "starts at the start through an edit list", __FILE__, __LINE__);
	df_av_edit_plan_free(&video);

	df_av_edit_plan avi;
	df_av_edit_plan_init(&avi);
	df_av_plan_edits(av2_test_file(df_cs("Byzantium.avi"), dd_slice_of(buf, sizeof buf)), df_string_empty(), &avi);
	df_expect_bool_eq(t, true, avi.can_edit && avi.has_video, "an AVI video", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, avi.can_rotate, "has no turn players honour", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, avi.exact_start, "starts at the key frame before the start", __FILE__, __LINE__);
	df_av_edit_plan_free(&avi);

	df_av_edit_plan sound;
	df_av_edit_plan_init(&sound);
	df_av_plan_edits(av2_test_file(df_cs("gen.wav"), dd_slice_of(buf, sizeof buf)), df_string_empty(), &sound);
	df_expect_bool_eq(t, true, sound.can_edit && sound.has_audio && !sound.has_video, "a sound file", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, sound.can_rotate, "has nothing to turn", __FILE__, __LINE__);
	df_av_edit_plan_free(&sound);

	df_av_edit_plan program;
	df_av_edit_plan_init(&program);
	df_av_plan_edits(av2_test_file(df_cs("gen.mpg"), dd_slice_of(buf, sizeof buf)), df_string_empty(), &program);
	df_expect_bool_eq(t, true, program.can_edit && program.exact_start && program.can_rotate,
	                  "a format with no muxer here is planned as the MP4 it is saved as", __FILE__, __LINE__);
	df_av_edit_plan_free(&program);
}

static void should_stop_a_cancelled_copy(dd_test* t)
{
	df_cancel cancel = {0};
	const uint32_t gen = df_cancel_begin(&cancel);
	(void)df_cancel_begin(&cancel);

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];
	const dd_string source = av2_test_file(df_cs("gizmo.mp4"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(dst_buf, sizeof dst_buf));

	df_av_edits edits = {0};
	edits.remove_audio = true;
	const df_av_remux_result result = df_av_remux(source, path, &edits, &cancel, gen);
	df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_CANCELLED, "a cancelled copy says so", __FILE__, __LINE__);
}

static void av2_cancel_on_publish(void* ctx, dd_string destination)
{
	(void)destination;
	df_cancel* c = (df_cancel*)ctx;
	(void)df_cancel_begin(c);
}

// A save is cancelled up to the moment its file is replaced. Cancelled after the copy is made, while its tags are
// written, the save says so and leaves the file it was to replace as it was.
static void should_leave_the_file_when_a_save_is_cancelled_after_its_copy(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_metadata_edits carried;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".mp3"),
	                                               dd_slice_of(storage->dst_buf, sizeof storage->dst_buf));
	(void)av2_copy_file(av2_test_file(df_cs("Colorblind.mp3"), dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                    path);

	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	(void)df_test_read_file(path, &bytes);

	df_cancel cancel = {0};
	const uint32_t gen = df_cancel_begin(&cancel);
	df_files_set_before_update_publish_hook(av2_cancel_on_publish, &cancel);

	df_av_edits edits = {0};
	edits.start = 1.0;
	df_metadata_edits_init(&storage->carried);

	df_files ff;
	(void)df_files_init(&ff);
	df_file_update_result saved = df_files_update_av(&ff, path, path, &edits, &storage->carried, false,
	                                                 df_string_empty(), df_string_empty(), NULL,
	                                                 &(df_file_update_publish){.cancel = &cancel, .cancel_gen = gen});
	df_files_set_before_update_publish_hook(NULL, NULL);

	df_expect_bool_eq(t, true, saved.op.code == DF_FILE_OP_CANCELLED, "the save says it was cancelled", __FILE__,
	                  __LINE__);

	df_array after;
	df_array_init(&after, sizeof(uint8_t));
	(void)df_test_read_file(path, &after);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&after), df_array_bytes(&bytes)),
	                  "and leaves the file as it was", __FILE__, __LINE__);

	df_array_free(&after);
	df_file_update_result_free(&saved);
	df_files_free(&ff);
	df_metadata_edits_free(&storage->carried);
	df_array_free(&bytes);
	dd_free(t->alloc, storage, sizeof *storage);
}

static dd_string av2_make_gizmo_in(dd_test* t, const char* muxer, dd_string extension, double offset, dd_slice_u8 out)
{
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string source = av2_test_file(df_cs("gizmo.mp4"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string path = df_test_temps_next_path(extension, out);
	char csrc[DF_PATH_CAP];
	char cdst[DF_PATH_CAP];
	av2_cstr(source, csrc);
	av2_cstr(path, cdst);

	AVFormatContext* ic = NULL;
	df_expect_i32_eq(t, 0, avformat_open_input(&ic, csrc, NULL, NULL), "gizmo.mp4 opens", __FILE__, __LINE__);
	if (ic == NULL)
	{
		return path;
	}
	df_expect_bool_eq(t, true, avformat_find_stream_info(ic, NULL) >= 0, "gizmo.mp4 is read", __FILE__, __LINE__);

	AVFormatContext* oc = NULL;
	df_expect_bool_eq(t, true, avformat_alloc_output_context2(&oc, NULL, muxer, cdst) >= 0 && oc != NULL,
	                  "a writer for the file", __FILE__, __LINE__);
	if (oc != NULL)
	{
		df_array mapping;
		df_array_init(&mapping, sizeof(int32_t));
		for (uint32_t i = 0; i < ic->nb_streams; ++i)
		{
			int32_t* m = (int32_t*)df_array_push(&mapping);
			*m = -1;
			const AVStream* st = ic->streams[i];
			const enum AVMediaType type = st->codecpar->codec_type;
			if ((type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_AUDIO) ||
			    (st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
			{
				continue;
			}
			AVStream* os = avformat_new_stream(oc, NULL);
			df_expect_bool_eq(t, true, os != NULL && avcodec_parameters_copy(os->codecpar, st->codecpar) >= 0,
			                  "a stream is copied", __FILE__, __LINE__);
			if (os != NULL)
			{
				os->codecpar->codec_tag = 0;
				os->time_base = st->time_base;
				*m = os->index;
			}
		}

		df_expect_bool_eq(t, true, avio_open(&oc->pb, cdst, AVIO_FLAG_WRITE) >= 0, "the file is created", __FILE__,
		                  __LINE__);
		char hmsg[128];
		(void)snprintf(hmsg, sizeof hmsg, "%s: its header is written", muxer);
		df_expect_bool_eq(t, true, avformat_write_header(oc, NULL) >= 0, hmsg, __FILE__, __LINE__);

		AVPacket* pkt = av_packet_alloc();
		while (pkt != NULL && av_read_frame(ic, pkt) >= 0)
		{
			const int32_t mapped = *(const int32_t*)df_array_at(&mapping, (size_t)pkt->stream_index);
			if (mapped >= 0)
			{
				const int64_t later = av_rescale_q(llround(offset * AV_TIME_BASE), AV_TIME_BASE_Q,
				                                   ic->streams[pkt->stream_index]->time_base);
				if (pkt->pts != AV_NOPTS_VALUE)
				{
					pkt->pts += later;
				}
				if (pkt->dts != AV_NOPTS_VALUE)
				{
					pkt->dts += later;
				}
				av_packet_rescale_ts(pkt, ic->streams[pkt->stream_index]->time_base, oc->streams[mapped]->time_base);
				pkt->stream_index = mapped;
				pkt->pos = -1;
				df_expect_bool_eq(t, true, av_interleaved_write_frame(oc, pkt) >= 0, "a packet is written", __FILE__,
				                  __LINE__);
			}
			av_packet_unref(pkt);
		}
		av_packet_free(&pkt);

		df_expect_bool_eq(t, true, av_write_trailer(oc) >= 0, "the file is finished", __FILE__, __LINE__);
		df_array_free(&mapping);
		avio_closep(&oc->pb);
		avformat_free_context(oc);
	}
	avformat_close_input(&ic);
	return path;
}

static double av2_container_start(dd_string path)
{
	char cpath[DF_PATH_CAP];
	AVFormatContext* fc = NULL;
	if (avformat_open_input(&fc, av2_cstr(path, cpath), NULL, NULL) != 0)
	{
		return -1.0;
	}
	const int found = avformat_find_stream_info(fc, NULL);
	const int64_t st = fc->start_time;
	avformat_close_input(&fc);
	if (found < 0 || st == AV_NOPTS_VALUE)
	{
		return -1.0;
	}
	return (double)st / (double)AV_TIME_BASE;
}

// Save As offers MP4 beside a file's own format, and a file in a format Edit does not write - an MPEG program stream -
// is saved as one. The copy holds the picture and the sound as they were, and starts where the source's timeline does,
// though a transport stream's starts well after zero and carries its sound framed as a transport stream frames it.
// Saved, the copy keeps in its own packet the rating the source kept beside it.
static void should_copy_a_video_into_an_mp4(dd_test* t)
{
	struct
	{
		uint8_t s0[DF_PATH_CAP];
		uint8_t s1[DF_PATH_CAP];
		uint8_t s2[DF_PATH_CAP];
		uint8_t s3[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_metadata_edits carried;
		uint8_t saved_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	static const char* const vnames[4] = {"Matroska", "MPEG-TS", "QuickTime", "MPEG program stream"};
	const dd_string sources[4] = {
		av2_make_gizmo_in(t, "matroska", df_cs(".mkv"), 0.0, dd_slice_of(storage->s0, sizeof storage->s0)),
		av2_make_gizmo_in(t, "mpegts", df_cs(".ts"), 10.0, dd_slice_of(storage->s1, sizeof storage->s1)),
		av2_test_file(df_cs("ipod.mov"), dd_slice_of(storage->s2, sizeof storage->s2)),
		av2_test_file(df_cs("gen.mpg"), dd_slice_of(storage->s3, sizeof storage->s3)),
	};

	df_expect_bool_eq(t, true, av2_container_start(sources[1]) > 5.0, "the transport stream starts after zero",
	                  __FILE__, __LINE__);

	for (size_t i = 0; i < 4; ++i)
	{
		df_av_edit_plan plan;
		df_av_edit_plan_init(&plan);
		df_av_plan_edits(sources[i], df_cs(".mp4"), &plan);

		char msg[DF_LINE_CAP + 128];
		(void)snprintf(msg, sizeof msg, "%s: an MP4 holds its picture", vnames[i]);
		df_expect_bool_eq(t, true, plan.can_edit && plan.has_video, msg, __FILE__, __LINE__);

		const dd_string path = df_test_temps_next_path(df_cs(".mp4"),
		                                               dd_slice_of(storage->dst_buf, sizeof storage->dst_buf));
		const df_av_edits edits = {0};
		const df_av_remux_result result = df_av_remux(sources[i], path, &edits, &df_test_cancel, df_test_cancel_gen);
		(void)snprintf(msg, sizeof msg, "%s: %s", vnames[i], result.error);
		df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

		df_av_edit_plan copy;
		df_av_edit_plan_init(&copy);
		df_av_plan_edits(path, df_string_empty(), &copy);
		(void)snprintf(msg, sizeof msg, "%s: the copy is an MP4 holding the same streams", vnames[i]);
		df_expect_bool_eq(t, true,
		                  copy.readable && copy.has_video == plan.has_video && copy.has_audio == plan.has_audio, msg,
		                  __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "%s: the copy lasts %f of %f", vnames[i], copy.duration, plan.duration);
		df_expect_bool_eq(t, true, fabs(copy.duration - plan.duration) < 0.25, msg, __FILE__, __LINE__);
		const double cstart = av2_container_start(path);
		(void)snprintf(msg, sizeof msg, "%s: and starts at %f, not where the source's timeline does", vnames[i],
		               cstart);
		df_expect_bool_eq(t, true, fabs(cstart) < 0.1, msg, __FILE__, __LINE__);

		df_av_edit_plan_free(&copy);
		df_av_edit_plan_free(&plan);
	}

	df_metadata_edits_init(&storage->carried);
	storage->carried.has_rating = true;
	storage->carried.rating = 4;

	df_files ff;
	(void)df_files_init(&ff);
	const dd_string saved = df_test_temps_next_path(df_cs(".mp4"),
	                                                dd_slice_of(storage->saved_buf, sizeof storage->saved_buf));
	const df_av_edits empty_edits = {0};
	df_file_update_result r = df_files_update_av(&ff, sources[0], saved, &empty_edits, &storage->carried, false,
	                                             df_string_empty(), df_string_empty(), NULL,
	                                             &(df_file_update_publish){.cancel = &df_test_cancel,
	                                                                       .cancel_gen = df_test_cancel_gen});
	df_expect_bool_eq(t, true, df_file_op_result_success(&r.op), "a Matroska file is saved as an MP4", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&r);

	df_file_scan_result sr = df_ff_scan_file(&ff, saved, df_string_empty());
	df_item_metadata md;
	df_file_scan_result_to_props(&sr, &md);
	df_expect_i32_eq(t, 4, md.rating, "keeping its rating in the MP4", __FILE__, __LINE__);
	df_file_scan_result_free(&sr);
	df_files_free(&ff);
	df_metadata_edits_free(&storage->carried);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Finding where a trim starts reads on a little past it, to reach every frame shown near the start. A trim
// shorter than that keeps only what was asked for: what was read past its end is left out like the rest.
static void should_keep_no_more_than_a_short_trim(dd_test* t)
{
	static const char* const names[2] = {"gizmo.mp4", "Colorblind.mp3"};
	static const double starts[2] = {1.0, 2.0};
	static const double ends[2] = {1.4, 2.3};

	for (size_t i = 0; i < 2; ++i)
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		const dd_string source = av2_test_file(df_cs(names[i]), dd_slice_of(src_buf, sizeof src_buf));
		df_av_edit_plan plan;
		df_av_edit_plan_init(&plan);
		df_av_plan_edits(source, df_string_empty(), &plan);

		char msg[DF_LINE_CAP + 128];
		(void)snprintf(msg, sizeof msg, "%s runs past the trim", names[i]);
		df_expect_bool_eq(t, true, plan.duration > ends[i] + 1.0, msg, __FILE__, __LINE__);
		df_av_edit_plan_free(&plan);

		df_av_edits edits = {0};
		edits.start = starts[i];
		edits.end = ends[i];
		const dd_string path = df_test_temps_next_path(sys_path_extension(source),
		                                               dd_slice_of(dst_buf, sizeof dst_buf));
		const df_av_remux_result result = df_av_remux(source, path, &edits, &df_test_cancel, df_test_cancel_gen);
		(void)snprintf(msg, sizeof msg, "%s: %s", names[i], result.error);
		df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

		df_av_format_decoder* copy = df_av_format_decoder_create();
		if (DD_EXPECT(t, copy != NULL))
		{
			(void)snprintf(msg, sizeof msg, "%s: the copy opens", names[i]);
			df_expect_bool_eq(t, true, df_av_format_decoder_open_path(copy, path, DF_MEDIA_INTENT_METADATA), msg,
			                  __FILE__, __LINE__);
			df_av_format_decoder_init_streams(copy, -1, -1, false, false, false);
			const double length = df_av_format_decoder_end_time(copy) - df_av_format_decoder_start_time(copy);
			const double kept = ends[i] - starts[i];
			(void)snprintf(msg, sizeof msg, "%s: the copy lasts %f for %f kept", names[i], length, kept);
			df_expect_bool_eq(t, true, length > kept - 0.15 && length < kept + 0.25, msg, __FILE__, __LINE__);
			df_av_format_decoder_destroy(copy);
		}
	}
}

static bool av2_damage_middle(void* ctx, uint64_t position)
{
	const uint64_t size = *(const uint64_t*)ctx;
	return position >= size * 2 / 5 && position < size * 3 / 5;
}

// The file layer tells a read that failed only by what it read, which the demuxer takes for the end of the file.
// A copy that cannot read its source to the end fails rather than saving the part before, and the file it was
// to replace is left as it was.
static void should_fail_a_copy_whose_source_cannot_be_read_to_its_end(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_metadata_edits carried;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string source = av2_test_file(df_cs("ipod.mov"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	uint64_t size = av2_file_size(source);

	df_av_set_test_remux_read_fails(av2_damage_middle, &size);
	df_av_edits edits = {0};
	edits.quarter_turns = 1;
	const df_av_remux_result result = df_av_remux(source,
	                                              df_test_temps_next_path(df_cs(".mov"),
	                                                                      dd_slice_of(storage->dst_buf,
	                                                                                  sizeof storage->dst_buf)),
	                                              &edits, &df_test_cancel, df_test_cancel_gen);
	df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_FAILED, "a copy missing the middle of its source fails",
	                  __FILE__, __LINE__);

	const dd_string path = df_test_temps_next_path(df_cs(".mov"),
	                                               dd_slice_of(storage->path_buf, sizeof storage->path_buf));
	(void)av2_copy_file(source, path);
	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	(void)df_test_read_file(path, &bytes);

	df_files ff;
	(void)df_files_init(&ff);
	df_metadata_edits_init(&storage->carried);
	df_file_update_result saved = df_files_update_av(&ff, path, path, &edits, &storage->carried, false,
	                                                 df_string_empty(), df_string_empty(), NULL,
	                                                 &(df_file_update_publish){.cancel = &df_test_cancel,
	                                                                           .cancel_gen = df_test_cancel_gen});
	df_av_set_test_remux_read_fails(NULL, NULL);

	df_expect_bool_eq(t, false, df_file_op_result_success(&saved.op), "so does its save", __FILE__, __LINE__);

	df_array after;
	df_array_init(&after, sizeof(uint8_t));
	(void)df_test_read_file(path, &after);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&after), df_array_bytes(&bytes)),
	                  "which leaves the file as it was", __FILE__, __LINE__);

	df_array_free(&after);
	df_file_update_result_free(&saved);
	df_metadata_edits_free(&storage->carried);
	df_files_free(&ff);
	df_array_free(&bytes);
	dd_free(t->alloc, storage, sizeof *storage);
}

static dd_string av2_make_sound_file_with_cover(dd_test* t, const char* muxer, dd_string extension, dd_slice_u8 out)
{
	struct
	{
		uint8_t snd_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return df_string_empty();
	}

	uint8_t cov_buf[DF_PATH_CAP];
	const dd_string sound = av2_test_file(df_cs("Colorblind.mp3"),
	                                      dd_slice_of(storage->snd_buf, sizeof storage->snd_buf));
	const dd_string cover_path = av2_test_file(df_cs("Small.jpg"), dd_slice_of(cov_buf, sizeof cov_buf));
	const dd_string path = df_test_temps_next_path(extension, out);
	const bool attachment = strcmp(muxer, "matroska") == 0;

	df_array cover;
	df_array_init(&cover, sizeof(uint8_t));
	(void)df_test_read_file(cover_path, &cover);

	char csnd[DF_PATH_CAP];
	char cdst[DF_PATH_CAP];
	av2_cstr(sound, csnd);
	av2_cstr(path, cdst);

	AVFormatContext* ic = NULL;
	df_expect_i32_eq(t, 0, avformat_open_input(&ic, csnd, NULL, NULL), "the sound opens", __FILE__, __LINE__);
	if (ic == NULL)
	{
		df_array_free(&cover);
		dd_free(t->alloc, storage, sizeof *storage);
		return path;
	}
	df_expect_bool_eq(t, true, avformat_find_stream_info(ic, NULL) >= 0, "the sound is read", __FILE__, __LINE__);
	const int audio_index = av_find_best_stream(ic, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
	df_expect_bool_eq(t, true, audio_index >= 0, "the sound has a stream", __FILE__, __LINE__);
	const AVStream* in = ic->streams[audio_index];

	AVFormatContext* oc = NULL;
	df_expect_bool_eq(t, true, avformat_alloc_output_context2(&oc, NULL, muxer, cdst) >= 0 && oc != NULL,
	                  "a writer for the file", __FILE__, __LINE__);
	if (oc != NULL)
	{
		AVStream* audio = avformat_new_stream(oc, NULL);
		df_expect_bool_eq(t, true, audio != NULL && avcodec_parameters_copy(audio->codecpar, in->codecpar) >= 0,
		                  "its sound", __FILE__, __LINE__);
		if (audio != NULL)
		{
			audio->codecpar->codec_tag = 0;
			audio->time_base = in->time_base;
		}

		AVStream* picture = avformat_new_stream(oc, NULL);
		df_expect_bool_eq(t, true, picture != NULL, "its cover", __FILE__, __LINE__);
		if (picture != NULL)
		{
			picture->codecpar->codec_id = AV_CODEC_ID_MJPEG;
			if (attachment)
			{
				AVCodecParameters* par = picture->codecpar;
				par->codec_type = AVMEDIA_TYPE_ATTACHMENT;
				par->extradata = (uint8_t*)av_mallocz(cover.count + AV_INPUT_BUFFER_PADDING_SIZE);
				df_expect_bool_eq(t, true, par->extradata != NULL, "the attachment's bytes", __FILE__, __LINE__);
				if (par->extradata != NULL)
				{
					memcpy(par->extradata, cover.p, cover.count);
					par->extradata_size = (int)cover.count;
				}
				av_dict_set(&picture->metadata, "filename", "cover.jpg", 0);
				av_dict_set(&picture->metadata, "mimetype", "image/jpeg", 0);
			}
			else
			{
				picture->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
				picture->codecpar->width = 1;
				picture->codecpar->height = 1;
				picture->disposition = AV_DISPOSITION_ATTACHED_PIC;
			}
		}

		df_expect_bool_eq(t, true, avio_open(&oc->pb, cdst, AVIO_FLAG_WRITE) >= 0, "the file is created", __FILE__,
		                  __LINE__);
		const int header = avformat_write_header(oc, NULL);
		char reason[AV_ERROR_MAX_STRING_SIZE] = {0};
		if (header < 0)
		{
			av_strerror(header, reason, sizeof reason);
		}
		char hmsg[128 + AV_ERROR_MAX_STRING_SIZE];
		(void)snprintf(hmsg, sizeof hmsg, "%s: its header is written (%s)", muxer, reason);
		df_expect_bool_eq(t, true, header >= 0, hmsg, __FILE__, __LINE__);

		AVPacket* pkt = av_packet_alloc();
		if (pkt != NULL && !attachment && picture != NULL)
		{
			df_expect_i32_eq(t, 0, av_new_packet(pkt, (int)cover.count), "the cover's packet", __FILE__, __LINE__);
			memcpy(pkt->data, cover.p, cover.count);
			pkt->stream_index = picture->index;
			pkt->flags |= AV_PKT_FLAG_KEY;
			df_expect_bool_eq(t, true, av_interleaved_write_frame(oc, pkt) >= 0, "the cover is written", __FILE__,
			                  __LINE__);
		}
		while (pkt != NULL && av_read_frame(ic, pkt) >= 0)
		{
			if (pkt->stream_index == audio_index && audio != NULL)
			{
				av_packet_rescale_ts(pkt, in->time_base, audio->time_base);
				pkt->stream_index = audio->index;
				pkt->pos = -1;
				df_expect_bool_eq(t, true, av_interleaved_write_frame(oc, pkt) >= 0, "the sound is written", __FILE__,
				                  __LINE__);
			}
			av_packet_unref(pkt);
		}
		av_packet_free(&pkt);
		df_expect_bool_eq(t, true, av_write_trailer(oc) >= 0, "the file is finished", __FILE__, __LINE__);
		avio_closep(&oc->pb);
		avformat_free_context(oc);
	}

	avformat_close_input(&ic);
	df_array_free(&cover);
	dd_free(t->alloc, storage, sizeof *storage);
	return path;
}

typedef struct av2_cover_streams
{
	int32_t covers;
	int32_t pictures;
	int32_t size;
	char filename[DF_NAME_CAP];
} av2_cover_streams;

static av2_cover_streams av2_find_cover_streams(dd_string path)
{
	av2_cover_streams result = {0};
	char cpath[DF_PATH_CAP];
	AVFormatContext* fc = NULL;
	if (avformat_open_input(&fc, av2_cstr(path, cpath), NULL, NULL) != 0)
	{
		return result;
	}
	avformat_find_stream_info(fc, NULL);
	for (uint32_t i = 0; i < fc->nb_streams; ++i)
	{
		const AVStream* st = fc->streams[i];
		if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
		{
			result.covers += 1;
			result.size = (int32_t)st->attached_pic.size;
			const AVDictionaryEntry* name = av_dict_get(st->metadata, "filename", NULL, 0);
			if (name != NULL)
			{
				(void)df_text_copy(dd_slice_of((uint8_t*)result.filename, sizeof result.filename), df_cs(name->value));
			}
		}
		else if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
		{
			result.pictures += 1;
		}
	}
	avformat_close_input(&fc);
	return result;
}

// A copy keeps a cover where it can write one back. Matroska's demuxer gives an attached image as a cover, which
// its muxer would write as a picture track one frame long, so the copy writes it back as the attachment it was.
// QuickTime's own tags have no place for one, so a .mov names its cover among what its copy leaves out.
static void should_keep_a_cover_where_the_copy_can_hold_one(dd_test* t)
{
	struct
	{
		uint8_t cov_buf[DF_PATH_CAP];
		uint8_t mka_buf[DF_PATH_CAP];
		uint8_t copy_buf[DF_PATH_CAP];
		uint8_t mp4_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const int32_t cover_size = (int32_t)av2_file_size(
		av2_test_file(df_cs("Small.jpg"), dd_slice_of(storage->cov_buf, sizeof storage->cov_buf)));

	const dd_string matroska = av2_make_sound_file_with_cover(t, "matroska", df_cs(".mka"),
	                                                          dd_slice_of(storage->mka_buf, sizeof storage->mka_buf));
	df_av_edit_plan plan;
	df_av_edit_plan_init(&plan);
	df_av_plan_edits(matroska, df_string_empty(), &plan);
	df_expect_bool_eq(t, true, plan.can_edit && plan.has_audio && !plan.has_video, "a Matroska sound file with a cover",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, plan.dropped.count == 0, "whose cover its copy keeps", __FILE__, __LINE__);
	df_av_edit_plan_free(&plan);

	df_av_edits edits = {0};
	edits.start = 1.0;
	edits.end = 3.0;
	const dd_string copy = df_test_temps_next_path(df_cs(".mka"),
	                                               dd_slice_of(storage->copy_buf, sizeof storage->copy_buf));
	const df_av_remux_result result = df_av_remux(matroska, copy, &edits, &df_test_cancel, df_test_cancel_gen);
	char msg[DF_LINE_CAP + 64];
	(void)snprintf(msg, sizeof msg, "the copy is written: %s", result.error);
	df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

	const av2_cover_streams kept = av2_find_cover_streams(copy);
	df_expect_i32_eq(t, 1, kept.covers, "the copy keeps its cover", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, kept.pictures, "as an attachment, not a picture track", __FILE__, __LINE__);
	df_expect_i32_eq(t, cover_size, kept.size, "every byte of it", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("cover.jpg"), df_cs(kept.filename), "under its own name", __FILE__, __LINE__);

	df_av_edit_plan copy_plan;
	df_av_edit_plan_init(&copy_plan);
	df_av_plan_edits(copy, df_string_empty(), &copy_plan);
	df_expect_bool_eq(t, false, copy_plan.has_video, "so the copy is still a sound file", __FILE__, __LINE__);
	df_av_edit_plan_free(&copy_plan);

	uint8_t mp4_copy_buf[DF_PATH_CAP];
	const dd_string mp4 = av2_make_sound_file_with_cover(t, "mp4", df_cs(".mp4"),
	                                                     dd_slice_of(storage->mp4_buf, sizeof storage->mp4_buf));
	df_av_edit_plan mp4_plan;
	df_av_edit_plan_init(&mp4_plan);
	df_av_plan_edits(mp4, df_string_empty(), &mp4_plan);
	df_expect_bool_eq(t, true, mp4_plan.dropped.count == 0, "an MP4's copy keeps its cover in its tags", __FILE__,
	                  __LINE__);
	df_av_edit_plan_free(&mp4_plan);
	const dd_string mp4_copy = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(mp4_copy_buf, sizeof mp4_copy_buf));
	df_expect_bool_eq(t, true,
	                  df_av_remux(mp4, mp4_copy, &edits, &df_test_cancel, df_test_cancel_gen).status ==
	                      DF_AV_REMUX_DONE,
	                  "an MP4 is copied", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, av2_find_cover_streams(mp4_copy).covers, "with its cover", __FILE__, __LINE__);

	uint8_t mov_buf[DF_PATH_CAP];
	const dd_string quicktime = av2_make_sound_file_with_cover(t, "mp4", df_cs(".mov"),
	                                                           dd_slice_of(mov_buf, sizeof mov_buf));
	df_av_edit_plan mov_plan;
	df_av_edit_plan_init(&mov_plan);
	df_av_plan_edits(quicktime, df_string_empty(), &mov_plan);
	bool names_cover = false;
	for (size_t i = 0; i < mov_plan.dropped.count; ++i)
	{
		const dd_string s = *(const dd_string*)df_array_at(&mov_plan.dropped, i);
		if (txt_str_starts(s, df_cs("cover art")))
		{
			names_cover = true;
			break;
		}
	}
	df_expect_bool_eq(t, true, names_cover, "a QuickTime copy names the cover it leaves out", __FILE__, __LINE__);
	df_av_edit_plan_free(&mov_plan);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct av2_packet_digest
{
	char text[128];
} av2_packet_digest;

static void av2_read_packet_digests(dd_string path, df_array* out)
{
	df_array_clear(out);
	char cpath[DF_PATH_CAP];
	AVFormatContext* fc = NULL;
	if (avformat_open_input(&fc, av2_cstr(path, cpath), NULL, NULL) != 0)
	{
		return;
	}
	if (avformat_find_stream_info(fc, NULL) < 0)
	{
		avformat_close_input(&fc);
		return;
	}
	AVPacket* pkt = av_packet_alloc();
	while (pkt != NULL && av_read_frame(fc, pkt) >= 0)
	{
		uint64_t hash = UINT64_C(14695981039346656037);
		for (int i = 0; i < pkt->size; ++i)
		{
			hash = (hash ^ (uint64_t)pkt->data[i]) * UINT64_C(1099511628211);
		}
		av2_packet_digest* d = (av2_packet_digest*)df_array_push(out);
		if (d != NULL)
		{
			(void)snprintf(d->text, sizeof d->text, "%d %" PRId64 " %" PRId64 " %d %" PRIx64, pkt->stream_index,
			               (int64_t)pkt->pts, (int64_t)pkt->dts, pkt->size, hash);
		}
		av_packet_unref(pkt);
	}
	av_packet_free(&pkt);
	avformat_close_input(&fc);
}

static bool av2_digests_equal(const df_array* a, const df_array* b)
{
	if (a->count != b->count)
	{
		return false;
	}
	for (size_t i = 0; i < a->count; ++i)
	{
		const av2_packet_digest* da = (const av2_packet_digest*)df_array_at(a, i);
		const av2_packet_digest* db = (const av2_packet_digest*)df_array_at(b, i);
		if (strcmp(da->text, db->text) != 0)
		{
			return false;
		}
	}
	return true;
}

// Issue #268 - an MP4 can be written with its index - the movie box - before its media, so it plays while it is still
// downloading. Every offset in the index moves with the media, which is read back packet for packet as it was.
static void should_move_an_mp4s_index_before_its_media(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t copy_buf[DF_PATH_CAP];
	uint8_t moved_buf[DF_PATH_CAP];
	uint8_t unused_buf[DF_PATH_CAP];
	const dd_string copy = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(copy_buf, sizeof copy_buf));
	const df_av_edits empty_edits = {0};
	df_expect_bool_eq(t, true,
	                  df_av_remux(av2_test_file(df_cs("gizmo.mp4"),
	                                            dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                              copy, &empty_edits, &df_test_cancel, df_test_cancel_gen)
	                          .status == DF_AV_REMUX_DONE,
	                  "the video is copied", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_av_index_first(copy), "FFmpeg writes the index after the media", __FILE__, __LINE__);

	const dd_string moved = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(moved_buf, sizeof moved_buf));
	df_expect_bool_eq(t, true,
	                  df_av_move_index_first(copy, moved, &df_test_cancel, df_test_cancel_gen) == DF_AV_INDEX_MOVED,
	                  "the index is moved", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_index_first(moved), "before the media", __FILE__, __LINE__);

	df_array packets;
	df_array moved_packets;
	df_array_init(&packets, sizeof(av2_packet_digest));
	df_array_init(&moved_packets, sizeof(av2_packet_digest));
	av2_read_packet_digests(copy, &packets);
	av2_read_packet_digests(moved, &moved_packets);
	df_expect_bool_eq(t, false, packets.count == 0, "the copy is read", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, av2_digests_equal(&moved_packets, &packets), "and the media is read back as it was",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_av_move_index_first(moved,
	                                         df_test_temps_next_path(df_cs(".mp4"),
	                                                                 dd_slice_of(unused_buf, sizeof unused_buf)),
	                                         &df_test_cancel, df_test_cancel_gen) == DF_AV_INDEX_UNCHANGED,
	                  "an index already first stays where it is", __FILE__, __LINE__);

	df_array_free(&moved_packets);
	df_array_free(&packets);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The index goes first last of all: the rating and tags a save writes grow the movie box, which a metadata update
// writes whole at the end of the file. A copy of a file that had its index first keeps it there unasked.
static void should_keep_an_mp4s_index_first_through_a_save(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t orig_buf[DF_PATH_CAP];
		uint8_t plain_buf[DF_PATH_CAP];
		uint8_t asked_buf[DF_PATH_CAP];
		uint8_t kept_buf[DF_PATH_CAP];
		df_metadata_edits carried;
		char msg[DF_MESSAGE_CAP + 64];
		df_file_update_result r_plain;
		df_file_update_result r_asked;
		df_file_update_result r_kept;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string source = df_test_temps_next_path(df_cs(".mp4"),
	                                                 dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	(void)av2_copy_file(av2_test_file(df_cs("gizmo.mp4"), dd_slice_of(storage->orig_buf, sizeof storage->orig_buf)),
	                    source);

	df_metadata_edits_init(&storage->carried);
	storage->carried.has_rating = true;
	storage->carried.rating = 4;
	(void)df_tag_set_parse(&storage->carried.add_tags, df_cs("holiday"));

	df_av_edits edits = {0};
	edits.start = 1.0;

	df_files ff;
	(void)df_files_init(&ff);

	const dd_string plain = df_test_temps_next_path(df_cs(".mp4"),
	                                                dd_slice_of(storage->plain_buf, sizeof storage->plain_buf));
	storage->r_plain = df_files_update_av(&ff, source, plain, &edits, &storage->carried, false, df_string_empty(),
	                                      df_string_empty(), NULL,
	                                      &(df_file_update_publish){.cancel = &df_test_cancel,
	                                                                .cancel_gen = df_test_cancel_gen});
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r_plain.op), "a trim is saved", __FILE__, __LINE__);
	df_file_update_result_free(&storage->r_plain);
	df_expect_bool_eq(t, false, df_av_index_first(plain), "with its index after its media, as its source had it",
	                  __FILE__, __LINE__);

	edits.index_first = true;
	const dd_string asked = df_test_temps_next_path(df_cs(".mp4"),
	                                                dd_slice_of(storage->asked_buf, sizeof storage->asked_buf));
	storage->r_asked = df_files_update_av(&ff, source, asked, &edits, &storage->carried, false, df_string_empty(),
	                                      df_string_empty(), NULL,
	                                      &(df_file_update_publish){.cancel = &df_test_cancel,
	                                                                .cancel_gen = df_test_cancel_gen});
	(void)snprintf(storage->msg, sizeof storage->msg, "a trim with its index first is saved: %s",
	               storage->r_asked.op.error_message);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r_asked.op), storage->msg, __FILE__, __LINE__);
	df_file_update_result_free(&storage->r_asked);
	df_expect_bool_eq(t, true, df_av_index_first(asked), "with its index first, after its tags were written", __FILE__,
	                  __LINE__);

	df_array asked_pkts;
	df_array plain_pkts;
	df_array_init(&asked_pkts, sizeof(av2_packet_digest));
	df_array_init(&plain_pkts, sizeof(av2_packet_digest));
	av2_read_packet_digests(asked, &asked_pkts);
	av2_read_packet_digests(plain, &plain_pkts);
	df_expect_bool_eq(t, true, av2_digests_equal(&asked_pkts, &plain_pkts), "holding the same media", __FILE__,
	                  __LINE__);
	df_array_free(&plain_pkts);
	df_array_free(&asked_pkts);

	edits.index_first = false;
	const dd_string kept = df_test_temps_next_path(df_cs(".mp4"),
	                                               dd_slice_of(storage->kept_buf, sizeof storage->kept_buf));
	storage->r_kept = df_files_update_av(&ff, asked, kept, &edits, &storage->carried, false, df_string_empty(),
	                                     df_string_empty(), NULL,
	                                     &(df_file_update_publish){.cancel = &df_test_cancel,
	                                                               .cancel_gen = df_test_cancel_gen});
	(void)snprintf(storage->msg, sizeof storage->msg, "a copy of that is saved: %s", storage->r_kept.op.error_message);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->r_kept.op), storage->msg, __FILE__, __LINE__);
	df_file_update_result_free(&storage->r_kept);
	df_expect_bool_eq(t, true, df_av_index_first(kept), "and keeps its index first unasked", __FILE__, __LINE__);

	df_files_free(&ff);
	df_metadata_edits_free(&storage->carried);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #268 - Save As repairs a damaged file when asked: the copy reads on past what cannot be read, and says what it
// left out. It replaces the file it was made from only where a backup keeps that file.
static void should_repair_a_copy_of_a_damaged_file(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t copy_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t other_buf[DF_PATH_CAP];
		df_metadata_edits carried;
		df_file_update_result in_place;
		df_file_update_result saved;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string source = av2_test_file(df_cs("ipod.mov"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	uint64_t size = av2_file_size(source);

	df_av_edits edits = {0};
	edits.repair = true;

	const dd_string copy = df_test_temps_next_path(df_cs(".mov"),
	                                               dd_slice_of(storage->copy_buf, sizeof storage->copy_buf));
	df_av_set_test_remux_read_fails(av2_damage_middle, &size);
	const df_av_remux_result result = df_av_remux(source, copy, &edits, &df_test_cancel, df_test_cancel_gen);
	df_av_set_test_remux_read_fails(NULL, NULL);

	char msg[DF_LINE_CAP + 64];
	(void)snprintf(msg, sizeof msg, "a copy of a damaged file is made: %s", result.error);
	df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_remux_repairs_any(&result.repairs), "saying it left something out", __FILE__,
	                  __LINE__);

	df_av_edit_plan plan;
	df_av_edit_plan_init(&plan);
	df_av_plan_edits(copy, df_string_empty(), &plan);
	df_expect_bool_eq(t, true, plan.readable && plan.has_video, "the copy reads", __FILE__, __LINE__);
	df_av_edit_plan_free(&plan);

	const dd_string path = df_test_temps_next_path(df_cs(".mov"),
	                                               dd_slice_of(storage->path_buf, sizeof storage->path_buf));
	(void)av2_copy_file(source, path);
	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	(void)df_test_read_file(path, &bytes);

	df_files ff;
	(void)df_files_init(&ff);
	df_metadata_edits_init(&storage->carried);

	df_av_set_test_remux_read_fails(av2_damage_middle, &size);
	storage->in_place = df_files_update_av(&ff, path, path, &edits, &storage->carried, false, df_string_empty(),
	                                       df_string_empty(), NULL,
	                                       &(df_file_update_publish){.cancel = &df_test_cancel,
	                                                                 .cancel_gen = df_test_cancel_gen});
	df_expect_bool_eq(t, true,
	                  !df_file_op_result_success(&storage->in_place.op) && storage->in_place.repair_needs_backup,
	                  "a repaired copy does not replace its file where no backup keeps it", __FILE__, __LINE__);
	df_file_update_result_free(&storage->in_place);

	// A previous recording's backup does not protect this one.
	const int backup_len = snprintf((char*)storage->other_buf, sizeof storage->other_buf, "%.*s.original.mov",
	                                (int)(path.len - 4), (const char*)path.p);
	const dd_string backup = dd_string_make(storage->other_buf, (size_t)backup_len);
	const dd_string old = df_cs("previous recording");
	(void)DD_EXPECT(t, df_test_write_file(backup, dd_string_bytes(old)));
	storage->in_place = df_files_update_av(&ff, path, path, &edits, &storage->carried, true, df_string_empty(),
	                                       df_string_empty(), NULL, NULL);
	(void)DD_EXPECT(t, df_file_op_result_failed(&storage->in_place.op) && av2_file_size(backup) == old.len);
	df_file_update_result_free(&storage->in_place);

	df_array after;
	df_array_init(&after, sizeof(uint8_t));
	(void)df_test_read_file(path, &after);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&after), df_array_bytes(&bytes)), "which is left as it was",
	                  __FILE__, __LINE__);
	df_array_free(&after);

	storage->saved = df_files_update_av(&ff, path,
	                                    df_test_temps_next_path(df_cs(".mov"), dd_slice_of(storage->other_buf,
	                                                                                       sizeof storage->other_buf)),
	                                    &edits, &storage->carried, false, df_string_empty(), df_string_empty(), NULL,
	                                    &(df_file_update_publish){.cancel = &df_test_cancel,
	                                                              .cancel_gen = df_test_cancel_gen});
	df_av_set_test_remux_read_fails(NULL, NULL);

	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->saved.op), "saved under another name, it is kept",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, storage->saved.repair_skipped > 0 || storage->saved.repair_ended_at >= 0.0,
	                  "and says what it left out", __FILE__, __LINE__);
	df_file_update_result_free(&storage->saved);

	df_metadata_edits_free(&storage->carried);
	df_files_free(&ff);
	df_array_free(&bytes);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A program or transport stream's timing can start again part way - a recording, clips joined end to end. A copy
// that moved each later packet on by one tick squeezed everything after the restart into a fraction of a second, said
// it was done, and a save then replaced the file with it. The copy is refused, and a save leaves the file as it was.
static void should_refuse_a_copy_whose_timing_starts_again(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t part_buf[DF_PATH_CAP];
		uint8_t joined_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_metadata_edits carried;
		df_file_update_result saved;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string part = df_test_temps_next_path(df_cs(".ts"),
	                                               dd_slice_of(storage->part_buf, sizeof storage->part_buf));
	const df_av_edits empty_edits = {0};
	const df_av_remux_result made = df_av_remux(av2_test_file(df_cs("gen.mpg"),
	                                                          dd_slice_of(storage->src_buf, sizeof storage->src_buf)),
	                                            part, &empty_edits, &df_test_cancel, df_test_cancel_gen);

	char msg[DF_LINE_CAP + 128];
	(void)snprintf(msg, sizeof msg, "a stream to join is made: %s", made.error);
	df_expect_bool_eq(t, true, made.status == DF_AV_REMUX_DONE, msg, __FILE__, __LINE__);

	df_array half;
	df_array_init(&half, sizeof(uint8_t));
	(void)df_test_read_file(part, &half);

	df_array doubled;
	df_array_init(&doubled, sizeof(uint8_t));
	(void)df_array_append(&doubled, df_array_bytes(&half));
	(void)df_array_append(&doubled, df_array_bytes(&half));
	df_array_free(&half);

	const dd_string joined = df_test_temps_next_path(df_cs(".ts"),
	                                                 dd_slice_of(storage->joined_buf, sizeof storage->joined_buf));
	(void)df_test_write_file(joined, df_array_bytes(&doubled));

	df_av_edit_plan plan;
	df_av_edit_plan_init(&plan);
	df_av_plan_edits(joined, df_string_empty(), &plan);
	df_expect_bool_eq(t, true, plan.can_edit, "the joined stream can be edited", __FILE__, __LINE__);

	df_av_edits edits = {0};
	edits.remove_audio = true;
	const df_av_remux_result result = df_av_remux(joined,
	                                              df_test_temps_next_path(df_cs(".ts"),
	                                                                      dd_slice_of(storage->dst_buf,
	                                                                                  sizeof storage->dst_buf)),
	                                              &edits, &df_test_cancel, df_test_cancel_gen);
	(void)snprintf(msg, sizeof msg, "the copy is refused (%f seconds of %s)", plan.duration, result.error);
	df_expect_bool_eq(t, true, result.status == DF_AV_REMUX_FAILED, msg, __FILE__, __LINE__);
	(void)snprintf(msg, sizeof msg, "saying why: %s", result.error);
	df_expect_bool_eq(t, true, txt_contains(df_cs(result.error), df_cs("starts again")), msg, __FILE__, __LINE__);
	df_av_edit_plan_free(&plan);

	// Where it says the timing starts again is where the first clip ends, not where the clock went back to.
	df_av_edit_plan first_plan;
	df_av_edit_plan_init(&first_plan);
	df_av_plan_edits(part, df_string_empty(), &first_plan);
	const double first = first_plan.duration;
	df_av_edit_plan_free(&first_plan);

	const char* said_at = strstr(result.error, "starts again at ");
	const double said = said_at == NULL ? -1.0 : strtod(said_at + 16, NULL);
	(void)snprintf(msg, sizeof msg, "and where: %f s, the first clip being %f s", said, first);
	df_expect_bool_eq(t, true, fabs(said - first) < 0.5, msg, __FILE__, __LINE__);

	df_files ff;
	(void)df_files_init(&ff);
	df_metadata_edits_init(&storage->carried);
	storage->saved = df_files_update_av(&ff, joined, joined, &edits, &storage->carried, false, df_string_empty(),
	                                    df_string_empty(), NULL,
	                                    &(df_file_update_publish){.cancel = &df_test_cancel,
	                                                              .cancel_gen = df_test_cancel_gen});
	df_expect_bool_eq(t, false, df_file_op_result_success(&storage->saved.op), "a save in place fails", __FILE__,
	                  __LINE__);
	df_file_update_result_free(&storage->saved);
	df_metadata_edits_free(&storage->carried);
	df_files_free(&ff);

	df_array after;
	df_array_init(&after, sizeof(uint8_t));
	(void)df_test_read_file(joined, &after);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&after), df_array_bytes(&doubled)),
	                  "and leaves the file as it was", __FILE__, __LINE__);
	df_array_free(&after);
	df_array_free(&doubled);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case av_2_cases[] = {
	{"Should trim a video from a key frame without re-encoding",
     should_trim_a_video_from_a_key_frame_without_reencoding},
	{"Should keep the sound with the picture in a trim", should_keep_the_sound_with_the_picture_in_a_trim},
	{"Should trim every picture from a key frame of its own", should_trim_every_picture_from_a_key_frame_of_its_own},
	{"Should copy a video without its sound", should_copy_a_video_without_its_sound},
	{"Should keep the pixel aspect of a copied video", should_keep_the_pixel_aspect_of_a_copied_video},
	{"Should turn a copied video by its track matrix", should_turn_a_copied_video_by_its_track_matrix},
	{"Should trim each container Edit rewrites", should_trim_each_container_edit_rewrites},
	{"Should keep the tags of a trimmed sound file", should_keep_the_tags_of_a_trimmed_sound_file},
	{"Should plan lossless edits by format", should_plan_lossless_edits_by_format},
	{"Should stop a cancelled copy", should_stop_a_cancelled_copy},
	{"Should leave the file when a save is cancelled after its copy",
     should_leave_the_file_when_a_save_is_cancelled_after_its_copy},
	{"Should copy a video into an MP4", should_copy_a_video_into_an_mp4},
	{"Should keep no more than a short trim", should_keep_no_more_than_a_short_trim},
	{"Should fail a copy whose source cannot be read to its end",
     should_fail_a_copy_whose_source_cannot_be_read_to_its_end},
	{"Should keep a cover where the copy can hold one", should_keep_a_cover_where_the_copy_can_hold_one},
	{"Should move an MP4's index before its media", should_move_an_mp4s_index_before_its_media},
	{"Should keep an MP4's index first through a save", should_keep_an_mp4s_index_first_through_a_save},
	{"Should repair a copy of a damaged file", should_repair_a_copy_of_a_damaged_file},
	{"Should refuse a copy whose timing starts again", should_refuse_a_copy_whose_timing_starts_again},
	{"Should reset audio resampling after a seek", should_reset_audio_resampling_after_a_seek},
	{"Should follow midstream PCM sample format and rate", should_follow_midstream_pcm_sample_rate},
	{"Should preserve floating point tracker headroom", should_preserve_floating_point_tracker_headroom},
	{"Should play tracker modules directly", should_play_tracker_modules_directly},
	{"Should bound tracker history and seek natively", should_bound_tracker_history_and_seek_natively},
	{"Should say where a tracker is within its row", should_say_where_a_tracker_is_within_its_row},
	{"Should mute and solo tracker channels", should_mute_and_solo_tracker_channels},
	{tracker_fixture_case, should_play_the_requested_tracker_fixture},
	{"Should play a SID tune through its WAV stream", should_play_a_sid_tune_through_its_wav_stream},
	{"Should silence a muted SID voice", should_silence_a_muted_sid_voice},
	{"Should find where a SID tune ends", should_find_where_a_sid_tune_ends},
	{"Should not end a SID tune part way", should_not_end_a_sid_tune_part_way},
	{"Should decode a SID stream with FFmpeg", should_decode_a_sid_stream_with_ffmpeg},
	{"Should not take a waveform for cover art", should_not_take_a_waveform_for_cover_art},
	{"Should name SID notes and waveforms", should_name_sid_notes_and_waveforms},
	{"Should run a Commodore 64 disk's program", should_run_a_commodore_64_disks_program},
	{"Should run a Commodore 64 program file and tape", should_run_a_commodore_64_program_file_and_tape},
	{"Should drive a Commodore 64 from the keyboard", should_drive_a_commodore_64_from_the_keyboard},
	{"Should read ASS script headers", should_read_ass_script_headers},
	{"Should style ASS dialogue", should_style_ass_dialogue},
	{"Should place subtitles on the picture", should_place_subtitles_on_the_picture},
	{"Should lay subtitles out on the picture", should_lay_subtitles_out_on_the_picture},
	{"Should keep subtitle events by playhead", should_keep_subtitle_events_by_playhead},
	{"Should show one picture subtitle at a time", should_show_one_picture_subtitle_at_a_time},
	{"Should lay subtitles out for the picture shape", should_lay_subtitles_out_for_the_picture_shape},
	{"Should choose subtitles by language and mode", should_choose_subtitles_by_language_and_mode},
	{"Should limit subtitle offers from a long sidecar list", should_limit_subtitle_offers_from_a_long_sidecar_list},
	{"Should read subtitle text in a legacy code page", should_read_subtitle_text_in_a_legacy_code_page},
	{"Should decode subtitle sidecars", should_decode_subtitle_sidecars},
	{"Should read picture subtitles from a sup file", should_read_picture_subtitles_from_a_sup_file},
	{"Should decode an embedded subtitle track", should_decode_an_embedded_subtitle_track},
	{"Should open a video with its sidecar subtitles", should_open_a_video_with_its_sidecar_subtitles},
	{"Should rebuild the scene once for each subtitle change", should_rebuild_the_scene_once_for_each_subtitle_change},
	{"Should walk video frames forward", should_walk_video_frames_forward},
	{"Should reuse the nearest frame from the sequential bracket",
     should_reuse_the_nearest_frame_from_the_sequential_bracket},
	{"Should choose the retained frame when it is nearest to a forward request",
     should_choose_the_retained_frame_when_it_is_nearest_to_a_forward_request},
	{"Should extract threaded video frames sequentially to EOF",
     should_extract_threaded_video_frames_sequentially_to_eof},
	{"Should answer with the last video frame past the end of the picture",
     should_answer_with_the_last_frame_past_the_end_of_the_picture},
	{"Should measure audio peaks", should_measure_audio_peaks},
	{"Should decode audio into a buffer", should_decode_audio_into_a_buffer},
	{"Should keep audio around a damaged packet", should_keep_audio_around_a_damaged_packet},
	{"Should tell a failed read from the end of the audio", should_tell_a_failed_read_from_the_end_of_the_audio},
	{"Should read an audio range as the stream holds it", should_read_an_audio_range_as_the_stream_holds_it},
	{"Should read an audio range from where it starts", should_read_an_audio_range_from_where_it_starts},
	{"Should keep resampled audio continuous", should_keep_resampled_audio_continuous},
};

const dd_test_suite df_test_av_2_suite = {
	"av_2",
	av_2_cases,
	sizeof av_2_cases / sizeof av_2_cases[0],
};
