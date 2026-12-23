// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for the Movie document (model_movie) -- the derived output geometry, crossfade and duration
// arithmetic, when captions show and how loud each sound plays, timeline edits and undo, what entering Movie
// does with the timeline it holds, and the .dfv project file. docs/movie.md owns the behaviour.

#include "df_base.h"
#include "files.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "model.h"
#include "model_movie.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "view_movie.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static bool windows_path_semantics(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static bool case_insensitive_path_identity(void)
{
	const uint8_t fam = sys_environment_facts_now().family;
	return fam == SYS_FAMILY_WINDOWS || fam == SYS_FAMILY_MAC;
}

static dd_string movie_test_folder(void)
{
	return windows_path_semantics() ? df_cs("c:\\movie") : df_cs("/movie");
}

static dd_string combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	const char sep = windows_path_semantics() ? '\\' : '/';
	const bool has_sep = folder.len > 0 && (folder.p[folder.len - 1] == '\\' || folder.p[folder.len - 1] == '/');
	const int n = has_sep
		              ? snprintf((char*)out.p, out.len, "%.*s%.*s", (int)folder.len, (const char*)folder.p,
		                         (int)name.len, (const char*)name.p)
		              : snprintf((char*)out.p, out.len, "%.*s%c%.*s", (int)folder.len, (const char*)folder.p, sep,
		                         (int)name.len, (const char*)name.p);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return df_string_empty();
	}
	return dd_string_make(out.p, (size_t)n);
}

static dd_string intern_combine_path(dd_string folder, dd_string name)
{
	uint8_t buf[DF_PATH_CAP];
	return df_intern(combine_path(folder, name, dd_slice_of(buf, sizeof buf)));
}

static dd_string movie_test_path(dd_string name)
{
	return intern_combine_path(movie_test_folder(), name);
}

static df_movie_clip make_video(dd_string name, double duration, ld_size extent, double rate)
{
	df_movie_clip c = df_make_movie_clip(movie_test_path(name));
	c.is_photo = false;
	c.source_duration = duration;
	c.start = 0.0;
	c.end = duration;
	c.extent = extent;
	c.frame_rate = rate;
	return c;
}

static df_movie_clip make_photo(dd_string name, double hold, ld_size extent)
{
	df_movie_clip c = df_make_movie_clip(movie_test_path(name));
	c.is_photo = true;
	c.end = hold;
	c.extent = extent;
	return c;
}

static df_movie_clip make_hd(dd_string name, double duration)
{
	return make_video(name, duration, (ld_size){1920, 1080}, 30.0);
}

/* An audio clip as the probe measures one: its pictures moving at `rate`, and for a SID tune that repeats, where. */
static df_movie_clip make_audio(dd_string name, double heard, double rate, double loop_end)
{
	df_movie_clip c = df_make_movie_clip(movie_test_path(name));
	c.is_audio = true;
	c.is_missing = false;
	c.is_probed = true;
	c.source_duration = heard;
	c.end = heard;
	c.extent = (ld_size){DF_MOVIE_AUDIO_EXTENT_CX, DF_MOVIE_AUDIO_EXTENT_CY};
	c.frame_rate = rate;
	c.loop_end = loop_end;
	return c;
}

static bool size_eq(ld_size a, ld_size b)
{
	return a.width == b.width && a.height == b.height;
}

static bool str_starts(dd_string text, dd_string prefix)
{
	return text.len >= prefix.len && memcmp(text.p, prefix.p, prefix.len) == 0;
}

static bool str_contains(dd_string haystack, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	if (haystack.len < needle.len)
	{
		return false;
	}
	for (size_t i = 0; i <= haystack.len - needle.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static df_movie_clip_view clips_view(const df_movie_clip* p, size_t len)
{
	return (df_movie_clip_view){p, len};
}

static void project_clip_names(const df_movie_project* project, char* out, size_t out_cap)
{
	const df_movie_clip_view clips = df_movie_project_clips(project);
	size_t pos = 0;
	for (size_t i = 0; i < clips.len; ++i)
	{
		const dd_string fname = sys_path_file_name(clips.p[i].path);
		const dd_string ext = sys_path_extension(fname);
		const size_t stem_len = fname.len >= ext.len ? fname.len - ext.len : fname.len;
		for (size_t j = 0; j < stem_len && pos + 1 < out_cap; ++j)
		{
			out[pos++] = (char)fname.p[j];
		}
	}
	if (out_cap > 0)
	{
		out[pos] = '\0';
	}
}

//
// Output geometry
//

static void should_derive_movie_output(dd_test* t)
{
	const df_movie_output empty_out = df_derive_movie_output(clips_view(NULL, 0), DF_MOVIE_KIND_MOVIE);
	df_expect_i32_eq(t, 1920, empty_out.extent.width, "an empty timeline falls back to 1080p", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_MOVIE_DEFAULT_FRAME_RATE, empty_out.frame_rate, "and to the default rate", __FILE__,
	                 __LINE__);

	const df_movie_clip mixed_clips[] = {make_video(df_cs("a.mp4"), 10, (ld_size){1280, 720}, 60),
	                                     make_video(df_cs("b.mp4"), 10, (ld_size){1920, 1080}, 30)};
	const df_movie_output mixed = df_derive_movie_output(clips_view(mixed_clips, 2), DF_MOVIE_KIND_MOVIE);

	df_expect_i32_eq(t, 1920, mixed.extent.width, "the largest video decides the width", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1080, mixed.extent.height, "the largest video decides the height", __FILE__, __LINE__);
	df_expect_i32_eq(t, 30, mixed.frame_rate, "60 fps footage plays in a 30 fps movie", __FILE__, __LINE__);
	df_expect_i32_eq(t, 6220800, mixed.video_bitrate, "bitrate follows frame size and rate", __FILE__, __LINE__);

	// The rule that matters most: a 48-megapixel photo beside a 720p clip must not produce an
	// 8000-pixel movie. Removing the have_video test makes this line fail with 8000.
	const df_movie_clip with_photo_clips[] = {make_photo(df_cs("big.jpg"), 4, (ld_size){8000, 6000}),
	                                          make_video(df_cs("small.mp4"), 10, (ld_size){1280, 720}, 25)};
	const df_movie_output with_photo = df_derive_movie_output(clips_view(with_photo_clips, 2), DF_MOVIE_KIND_MOVIE);

	df_expect_i32_eq(t, 1280, with_photo.extent.width, "a photo never drives the frame size when a video is present",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 25, with_photo.frame_rate, "the only video decides the rate", __FILE__, __LINE__);

	const df_movie_clip photos_only_clips[] = {make_photo(df_cs("big.jpg"), 4, (ld_size){8000, 6000})};
	const df_movie_output photos_only = df_derive_movie_output(clips_view(photos_only_clips, 1), DF_MOVIE_KIND_MOVIE);

	df_expect_i32_eq(t, 1440, photos_only.extent.width, "a photo-only timeline is clamped inside HD", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 1080, photos_only.extent.height, "and keeps its aspect ratio while clamped", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, DF_MOVIE_DEFAULT_FRAME_RATE, photos_only.frame_rate,
	                 "with no video there is no source rate", __FILE__, __LINE__);

	// A movie is HD at most, so 4K clips among HD ones are scaled down rather than making every frame 4K.
	const df_movie_clip uhd_clips[] = {make_hd(df_cs("a.mp4"), 10),
	                                   make_video(df_cs("uhd.mp4"), 10, (ld_size){3840, 2160}, 60)};
	const df_movie_output uhd = df_derive_movie_output(clips_view(uhd_clips, 2), DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, size_eq(uhd.extent, (ld_size){1920, 1080}), "4K sources make an HD movie", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 6220800, uhd.video_bitrate, "at the bitrate HD takes", __FILE__, __LINE__);

	const df_movie_clip standing_clips[] = {make_video(df_cs("phone.mp4"), 10, (ld_size){2160, 3840}, 30)};
	const df_movie_output standing = df_derive_movie_output(clips_view(standing_clips, 1), DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, size_eq(standing.extent, (ld_size){1080, 1920}),
	                  "and a portrait one is HD standing up", __FILE__, __LINE__);

	// The frame takes the shape most of the movie is in, so one larger 4:3 clip does not put black bars
	// round every 16:9 one, nor one portrait clip at the start stand the whole movie up.
	const df_movie_clip mostly_wide_clips[] = {make_hd(df_cs("a.mp4"), 20),
	                                           make_video(df_cs("gopro.mp4"), 2, (ld_size){1920, 1440}, 60),
	                                           make_hd(df_cs("b.mp4"), 20)};
	const df_movie_output mostly_wide =
		df_derive_movie_output(clips_view(mostly_wide_clips, 3), DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, size_eq(mostly_wide.extent, (ld_size){1920, 1080}),
	                  "the shape most of the movie is in decides the frame", __FILE__, __LINE__);
	df_expect_i32_eq(t, 30, mostly_wide.frame_rate, "as most of it decides the rate", __FILE__, __LINE__);

	const df_movie_clip upright_first_clips[] = {make_video(df_cs("phone.mp4"), 3, (ld_size){1080, 1920}, 30),
	                                             make_hd(df_cs("a.mp4"), 10)};
	const df_movie_output upright_first =
		df_derive_movie_output(clips_view(upright_first_clips, 2), DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, size_eq(upright_first.extent, (ld_size){1920, 1080}),
	                  "a portrait clip first does not stand a movie up", __FILE__, __LINE__);

	const df_movie_clip upright_clips[] = {make_video(df_cs("phone.mp4"), 10, (ld_size){1080, 1920}, 30),
	                                       make_hd(df_cs("a.mp4"), 3)};
	const df_movie_output upright = df_derive_movie_output(clips_view(upright_clips, 2), DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, size_eq(upright.extent, (ld_size){1080, 1920}),
	                  "but a movie mostly upright stands", __FILE__, __LINE__);

	const df_movie_clip odd_clips[] = {make_video(df_cs("odd.mp4"), 10, (ld_size){1279, 719}, 30)};
	const df_movie_output odd = df_derive_movie_output(clips_view(odd_clips, 1), DF_MOVIE_KIND_MOVIE);

	df_expect_i32_eq(t, 1278, odd.extent.width, "an odd width is rounded down", __FILE__, __LINE__);
	df_expect_i32_eq(t, 718, odd.extent.height, "an odd height is rounded down", __FILE__, __LINE__);

	const df_movie_clip fast_clips[] = {make_video(df_cs("fast.mp4"), 10, (ld_size){1920, 1080}, 240)};
	const df_movie_output fast = df_derive_movie_output(clips_view(fast_clips, 1), DF_MOVIE_KIND_MOVIE);
	df_expect_i32_eq(t, DF_MOVIE_MAX_FRAME_RATE, fast.frame_rate,
	                 "an extreme source rate plays at a rate a movie is made at", __FILE__, __LINE__);

	// A movie is made at 24, 25 or 30 fps: whichever most of its video was filmed for, by how long each clip
	// shows, so a camera's 25 fps footage is not shown with a frame repeated five times a second.
	const df_movie_clip pal_clips[] = {make_hd(df_cs("phone.mp4"), 5),
	                                   make_video(df_cs("camera.mp4"), 20, (ld_size){1920, 1080}, 25)};
	const df_movie_output pal = df_derive_movie_output(clips_view(pal_clips, 2), DF_MOVIE_KIND_MOVIE);
	df_expect_i32_eq(t, 25, pal.frame_rate, "a movie filmed mostly at 25 fps is made at 25", __FILE__, __LINE__);

	const df_movie_clip pal50_clips[] = {make_video(df_cs("pal.mp4"), 10, (ld_size){1280, 720}, 50)};
	df_expect_i32_eq(t, 25, df_derive_movie_output(clips_view(pal50_clips, 1), DF_MOVIE_KIND_MOVIE).frame_rate,
	                 "and 50 fps footage plays at 25", __FILE__, __LINE__);

	const df_movie_clip film_clips[] = {make_video(df_cs("film.mp4"), 10, (ld_size){1920, 1080}, 23.976)};
	df_expect_i32_eq(t, 24, df_derive_movie_output(clips_view(film_clips, 1), DF_MOVIE_KIND_MOVIE).frame_rate,
	                 "film at 24", __FILE__, __LINE__);

	const df_movie_clip split_clips[] = {make_video(df_cs("ntsc.mp4"), 10, (ld_size){1920, 1080}, 29.97),
	                                     make_video(df_cs("pal.mp4"), 10, (ld_size){1920, 1080}, 25)};
	df_expect_i32_eq(t, 30, df_derive_movie_output(clips_view(split_clips, 2), DF_MOVIE_KIND_MOVIE).frame_rate,
	                 "and an even split at 30", __FILE__, __LINE__);

	// A phone's variable-rate video declares 120 while its frames come 30 a second. Counted at 120, one such
	// clip would have every frame of the movie made twice over.
	df_expect_f64_eq(t, 30.02, df_movie_source_frame_rate(120, 30.02),
	                 "a variable-rate video counts at the rate its frames come", __FILE__, __LINE__);
	df_expect_f64_eq(t, 59.94, df_movie_source_frame_rate(59.94, 60),
	                 "one as fast as it declares keeps its rate", __FILE__, __LINE__);
	df_expect_f64_eq(t, 25.0, df_movie_source_frame_rate(0, 25),
	                 "and one that declares none is taken at its average", __FILE__, __LINE__);

	const df_movie_clip paged_clips[] = {df_make_movie_text(df_cs("Trip"), DF_MOVIE_SCREEN_SECONDS),
	                                     make_video(df_cs("portrait.mp4"), 10, (ld_size){1080, 1920}, 30)};
	const df_movie_output paged = df_derive_movie_output(clips_view(paged_clips, 2), DF_MOVIE_KIND_MOVIE);
	df_expect_i32_eq(t, 1080, paged.extent.width,
	                 "a text screen has no size of its own: the clips make the frame", __FILE__, __LINE__);

	const df_movie_clip text_only_clips[] = {df_make_movie_text(df_cs("Trip"), DF_MOVIE_SCREEN_SECONDS)};
	df_expect_bool_eq(
		t, true,
		size_eq(df_derive_movie_output(clips_view(text_only_clips, 1), DF_MOVIE_KIND_MOVIE).extent,
		        (ld_size){1920, 1080}),
		"and a movie of text screens alone is drawn in 1080p", __FILE__, __LINE__);
}

//
// Timing
//

static void should_time_movie_crossfades(dd_test* t)
{
	const df_movie_clip clips[] = {make_hd(df_cs("a.mp4"), 10), make_hd(df_cs("b.mp4"), 10),
	                               make_hd(df_cs("c.mp4"), 10)};

	df_movie_timing timing;
	df_movie_timing_init(&timing);
	if (!DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(clips, 3), DF_MOVIE_KIND_MOVIE, &timing)) ||
	    !df_expect_size_eq(t, 3, timing.starts.count, "three start times", __FILE__, __LINE__))
	{
		df_movie_timing_free(&timing);
		return;
	}
	const double* starts = (const double*)timing.starts.p;
	df_expect_f64_eq(t, 28.0, timing.duration, "each crossfade shortens the movie by its length", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, starts[0], "the first clip starts at zero", __FILE__, __LINE__);
	df_expect_f64_eq(t, 9.0, starts[1], "the second clip starts a crossfade early", __FILE__, __LINE__);
	df_expect_f64_eq(t, 18.0, starts[2], "and the third two", __FILE__, __LINE__);
	df_movie_timing_free(&timing);

	// A crossfade longer than half the item it joins must shorten rather than consume it. Dropping the
	// half-item ceiling in movie_overlap makes this 19, and the middle clip disappears.
	const df_movie_clip short_middle[] = {make_hd(df_cs("a.mp4"), 10), make_hd(df_cs("b.mp4"), 1),
	                                      make_hd(df_cs("c.mp4"), 10)};

	df_movie_timing clamped;
	df_movie_timing_init(&clamped);
	if (!DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(short_middle, 3), DF_MOVIE_KIND_MOVIE, &clamped)) ||
	    !df_expect_size_eq(t, 3, clamped.starts.count, "clamped start count", __FILE__, __LINE__))
	{
		df_movie_timing_free(&clamped);
		return;
	}
	const double* clamped_starts = (const double*)clamped.starts.p;
	df_expect_f64_eq(t, 0.5, df_movie_overlap(&short_middle[0], &short_middle[1]),
	                 "the overlap is capped at half the shorter item", __FILE__, __LINE__);
	df_expect_f64_eq(t, 20.0, clamped.duration,
	                 "a one second clip survives the crossfades on both its sides", __FILE__, __LINE__);
	df_expect_f64_eq(t, 10.0, clamped_starts[2], "and still separates its neighbours", __FILE__, __LINE__);
	df_movie_timing_free(&clamped);

	// A text screen is an item like a clip: the clips beside it crossfade out of and into it.
	const df_movie_clip paged_clips[] = {df_make_movie_text(df_cs("Trip"), 5), make_hd(df_cs("a.mp4"), 10),
	                                     df_make_movie_text(df_cs("The End"), 4)};
	df_movie_timing paged;
	df_movie_timing_init(&paged);
	if (!DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(paged_clips, 3), DF_MOVIE_KIND_MOVIE, &paged)) ||
	    !df_expect_size_eq(t, 3, paged.starts.count, "paged start count", __FILE__, __LINE__))
	{
		df_movie_timing_free(&paged);
		return;
	}
	const double* paged_starts = (const double*)paged.starts.p;
	df_expect_f64_eq(t, 4.0, paged_starts[1], "a clip comes in out of the screen before it", __FILE__, __LINE__);
	df_expect_f64_eq(t, 13.0, paged_starts[2], "and goes out into the screen after it", __FILE__, __LINE__);
	df_expect_f64_eq(t, 17.0, paged.duration, "with each crossfade as long as any other", __FILE__, __LINE__);
	df_movie_timing_free(&paged);

	df_movie_timing empty_timing;
	df_movie_timing_init(&empty_timing);
	(void)df_calc_movie_timing(clips_view(NULL, 0), DF_MOVIE_KIND_MOVIE, &empty_timing);
	df_expect_f64_eq(t, 0.0, empty_timing.duration, "an empty timeline has no duration", __FILE__, __LINE__);
	df_movie_timing_free(&empty_timing);

	df_movie_timing one_timing;
	df_movie_timing_init(&one_timing);
	(void)df_calc_movie_timing(clips_view(&clips[0], 1), DF_MOVIE_KIND_MOVIE, &one_timing);
	df_expect_f64_eq(t, 10.0, one_timing.duration, "one item has nothing to crossfade with", __FILE__, __LINE__);
	df_movie_timing_free(&one_timing);
}

static void should_compose_a_movie_frame(dd_test* t)
{
	const df_movie_clip clips[] = {make_hd(df_cs("a.mp4"), 10), make_hd(df_cs("b.mp4"), 10)};

	// The movie is 19s: 0-9 is a alone, 9-10 is the crossfade, 10-19 is b alone.
	const df_movie_frame early = df_calc_movie_frame(clips_view(clips, 2), 4.0);
	df_expect_i32_eq(t, 0, early.a.index, "one clip carries the frame outside a crossfade", __FILE__, __LINE__);
	df_expect_f64_eq(t, 4.0, early.a.source_time, "at its own position in the source", __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.0, early.a.weight, "at full weight", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, early.b.index, "with nothing mixed into it", __FILE__, __LINE__);

	const df_movie_frame middle = df_calc_movie_frame(clips_view(clips, 2), 9.5);
	df_expect_i32_eq(t, 0, middle.a.index, "the outgoing clip is first", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, middle.b.index, "the incoming clip is second", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, middle.a.weight, "halfway through the crossfade they are equal", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, middle.b.weight, "on both sides", __FILE__, __LINE__);
	df_expect_f64_eq(t, 9.5, middle.a.source_time, "the outgoing clip is near its end", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, middle.b.source_time, "and the incoming one just past its start", __FILE__, __LINE__);

	const df_movie_frame late = df_calc_movie_frame(clips_view(clips, 2), 14.0);
	df_expect_i32_eq(t, 1, late.a.index, "after the crossfade only the incoming clip is left", __FILE__, __LINE__);
	df_expect_f64_eq(t, 5.0, late.a.source_time, "at its own position", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, late.b.index, "with nothing mixed into it", __FILE__, __LINE__);

	// The final instant must still draw. An exclusive end test here leaves the last frame empty,
	// which is one black frame at the end of every movie.
	df_expect_i32_eq(t, 1, df_calc_movie_frame(clips_view(clips, 2), 19.0).a.index,
	                 "the final instant still draws a clip", __FILE__, __LINE__);
	const df_movie_frame empty_frame = df_calc_movie_frame(clips_view(NULL, 0), 0.0);
	df_expect_bool_eq(t, true, df_movie_frame_is_empty(&empty_frame), "an empty timeline draws nothing", __FILE__,
	                  __LINE__);

	// A trimmed clip reports positions in its source, not on the timeline.
	df_movie_clip trimmed_clips[2] = {clips[0], clips[1]};
	trimmed_clips[0].start = 3.0;
	trimmed_clips[0].end = 9.0;
	df_expect_f64_eq(t, 5.0, df_calc_movie_frame(clips_view(trimmed_clips, 2), 2.0).a.source_time,
	                 "a trim offsets the position asked of the source", __FILE__, __LINE__);

	const df_movie_clip photo_clips[] = {make_photo(df_cs("p.jpg"), 5, (ld_size){4000, 3000})};
	df_expect_f64_eq(t, 0.0, df_calc_movie_frame(clips_view(photo_clips, 1), 3.0).a.source_time,
	                 "a photo has one frame however long it is held", __FILE__, __LINE__);

	const df_movie_clip screen_clips[] = {df_make_movie_text(df_cs("Trip"), 5), make_hd(df_cs("a.mp4"), 10)};
	const df_movie_frame out_of_screen = df_calc_movie_frame(clips_view(screen_clips, 2), 4.5);
	df_expect_i32_eq(t, 0, out_of_screen.a.index, "a text screen is a picture the next clip crossfades out of",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, out_of_screen.a.weight, "at the weight any outgoing item has", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, out_of_screen.a.source_time, "and, like a photo, one picture however long it shows",
	                 __FILE__, __LINE__);

	df_expect_f64_eq(t, 1.0, df_calc_movie_frame(clips_view(clips, 2), 0.0).fade_to_black, "the movie opens black",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, df_calc_movie_frame(clips_view(clips, 2), 0.5).fade_to_black,
	                 "and fades up over a crossfade's length", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, df_calc_movie_frame(clips_view(clips, 2), 5.0).fade_to_black,
	                 "and is clear in the middle", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, df_calc_movie_frame(clips_view(clips, 2), 18.5).fade_to_black, "then fades down",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.0, df_calc_movie_frame(clips_view(clips, 2), 19.0).fade_to_black, "and closes black",
	                 __FILE__, __LINE__);
}

// A caption shows for as long as it takes to read, once its clip has come in, and runs on over the clips
// after it if its own is short -- but never on to a text screen, and never under the next caption.
static void should_show_movie_captions_for_as_long_as_they_take_to_read(dd_test* t)
{
	df_expect_f64_eq(t, DF_MOVIE_CAPTION_MIN_SECONDS, df_movie_caption_seconds(df_cs("Lukla")),
	                 "a place's name shows for the least time", __FILE__, __LINE__);

	char x60[61];
	memset(x60, 'x', 60);
	x60[60] = '\0';
	df_expect_f64_eq(t, 6.0, df_movie_caption_seconds(df_cs(x60)),
	                 "a sentence for a moment more than it takes to read at fifteen characters a second", __FILE__,
	                 __LINE__);

	char x600[601];
	memset(x600, 'x', 600);
	x600[600] = '\0';
	df_expect_f64_eq(t, DF_MOVIE_CAPTION_MAX_SECONDS, df_movie_caption_seconds(df_cs(x600)),
	                 "and a paragraph for no longer than the most a caption shows", __FILE__, __LINE__);

	char accented[91];
	for (size_t i = 0; i < 45; ++i)
	{
		accented[i * 2] = '\xC5';
		accented[i * 2 + 1] = '\x88';
	}
	accented[90] = '\0';
	df_expect_f64_eq(t, 5.0, df_movie_caption_seconds(df_cs(accented)),
	                 "counting characters, not the bytes that spell them", __FILE__, __LINE__);

	df_movie_clip clips[] = {make_hd(df_cs("a.mp4"), 10), make_hd(df_cs("b.mp4"), 10)};
	clips[0].text = df_cs("Kathmandu");
	clips[1].text = df_cs("Lukla");

	df_movie_timing timing;
	df_movie_timing_init(&timing);
	if (!DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(clips, 2), DF_MOVIE_KIND_MOVIE, &timing)) ||
	    !df_expect_size_eq(t, 2, timing.captions.count, "each caption has a span", __FILE__, __LINE__))
	{
		df_movie_timing_free(&timing);
		return;
	}
	const df_movie_text_span* spans = (const df_movie_text_span*)timing.captions.p;
	df_expect_f64_eq(t, 0.0, spans[0].start, "the first clip's from the movie's start", __FILE__, __LINE__);
	df_expect_f64_eq(t, 3.0, spans[0].end, "for as long as it takes to read", __FILE__, __LINE__);
	df_expect_f64_eq(t, 10.0, spans[1].start, "a later one once its clip has crossfaded in", __FILE__, __LINE__);
	df_expect_f64_eq(t, 13.0, spans[1].end, "and for its own reading time", __FILE__, __LINE__);
	df_movie_timing_free(&timing);

	const df_movie_frame shown = df_calc_movie_frame(clips_view(clips, 2), 1.5);
	df_expect_i32_eq(t, 0, shown.caption.index, "the caption showing names its clip", __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.0, shown.caption.opacity, "and is shown in full once it has faded in", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, df_calc_movie_frame(clips_view(clips, 2), 0.25).caption.opacity,
	                 "having faded in over its first half second", __FILE__, __LINE__);
	const df_movie_frame after = df_calc_movie_frame(clips_view(clips, 2), 5.0);
	df_expect_bool_eq(t, false, df_movie_frame_text_is_shown(&after.caption), "and is gone once read", __FILE__,
	                  __LINE__);

	// A long caption on a short clip runs on over the clip after it, and gives way to a text screen.
	char x150[151];
	memset(x150, 'x', 150);
	x150[150] = '\0';
	df_movie_clip running[] = {make_hd(df_cs("a.mp4"), 2), make_hd(df_cs("b.mp4"), 10),
	                           df_make_movie_text(df_cs("The End"), 3)};
	running[0].text = df_cs(x150);

	df_movie_timing ran;
	df_movie_timing_init(&ran);
	if (!DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(running, 3), DF_MOVIE_KIND_MOVIE, &ran)) ||
	    !df_expect_size_eq(t, 1, ran.captions.count, "the screen's words are no caption", __FILE__, __LINE__))
	{
		df_movie_timing_free(&ran);
		return;
	}
	const df_movie_text_span* ran_spans = (const df_movie_text_span*)ran.captions.p;
	df_expect_f64_eq(t, 10.0, ran_spans[0].end,
	                 "a caption runs over the next clip and stops where a screen begins", __FILE__, __LINE__);
	df_movie_timing_free(&ran);

	running[1].text = df_cs("Lukla");
	df_movie_timing next_cap;
	df_movie_timing_init(&next_cap);
	if (DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(running, 3), DF_MOVIE_KIND_MOVIE, &next_cap)) &&
	    df_expect_size_eq(t, 2, next_cap.captions.count, "two captions", __FILE__, __LINE__))
	{
		const df_movie_text_span* next_spans = (const df_movie_text_span*)next_cap.captions.p;
		df_expect_f64_eq(t, 2.0, next_spans[0].end,
		                 "and gives way to the next caption once that one's clip has come in", __FILE__, __LINE__);
	}
	df_movie_timing_free(&next_cap);

	running[0].text = df_string_empty();
	df_movie_timing one_cap;
	df_movie_timing_init(&one_cap);
	(void)df_calc_movie_timing(clips_view(running, 3), DF_MOVIE_KIND_MOVIE, &one_cap);
	df_expect_size_eq(t, 1, one_cap.captions.count, "a clip with no words has no caption", __FILE__, __LINE__);
	df_movie_timing_free(&one_cap);
}

// Normally the sound going out fades as the picture does. A clip going out under an item with no sound
// of its own keeps its sound at full volume, so what someone was saying as the crossfade began is heard.
static void should_carry_a_clips_sound_over_an_item_with_none(dd_test* t)
{
	const df_movie_clip talking = make_hd(df_cs("talking.mp4"), 10);

	const df_movie_clip onto_photo[] = {talking, make_photo(df_cs("view.jpg"), 4, (ld_size){4000, 3000})};
	const df_movie_frame carried = df_calc_movie_frame(clips_view(onto_photo, 2), 9.5);
	df_expect_f64_eq(t, 0.5, carried.a.weight, "the picture crossfades into a photo as usual", __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.0, carried.a.sound, "while the sound going out stays up", __FILE__, __LINE__);
	df_expect_near(t, 0.4, df_calc_movie_frame(clips_view(onto_photo, 2), 9.98).a.sound, 1e-9,
	               "and lets go over the crossfade's last moment", __FILE__, __LINE__);

	const df_movie_clip onto_screen[] = {talking, df_make_movie_text(df_cs("The End"), 4)};
	df_expect_f64_eq(t, 1.0, df_calc_movie_frame(clips_view(onto_screen, 2), 9.5).a.sound,
	                 "it stays up under a text screen too", __FILE__, __LINE__);

	df_movie_clip gone = make_hd(df_cs("gone.mp4"), 10);
	gone.is_probed = true;
	const df_movie_clip onto_gone[] = {talking, gone};
	df_expect_f64_eq(t, 1.0, df_calc_movie_frame(clips_view(onto_gone, 2), 9.5).a.sound,
	                 "and over a source that is gone", __FILE__, __LINE__);

	df_movie_clip view = make_hd(df_cs("view.mp4"), 10);
	const df_movie_clip onto_unknown[] = {talking, view};
	df_expect_f64_eq(t, 0.5, df_calc_movie_frame(clips_view(onto_unknown, 2), 9.5).a.sound,
	                 "a clip coming in whose sound is not known crossfades with the one going out", __FILE__,
	                 __LINE__);

	view.sound_checked_at = view.start;
	view.sound_is_quiet = true;
	const df_movie_clip onto_quiet_clips[] = {talking, view};
	const df_movie_frame onto_quiet = df_calc_movie_frame(clips_view(onto_quiet_clips, 2), 9.5);
	df_expect_f64_eq(t, 1.0, onto_quiet.a.sound, "one nearly silent where it comes in counts as having no sound",
	                 __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, onto_quiet.b.sound, "and its own sound still fades up", __FILE__, __LINE__);

	view.start = 2.0;
	const df_movie_clip onto_shifted[] = {talking, view};
	df_expect_f64_eq(t, 0.5, df_calc_movie_frame(clips_view(onto_shifted, 2), 9.5).a.sound,
	                 "a measure made at another in point is no longer known", __FILE__, __LINE__);

	const df_movie_frame ending = df_calc_movie_frame(clips_view(&talking, 1), 9.5);
	df_expect_f64_eq(t, 0.5, df_movie_sound_level(&ending, 0),
	                 "the movie's own fade takes the sound down with the picture", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, df_movie_sound_level(&ending, 1), "and an item not playing makes none", __FILE__,
	                 __LINE__);

	df_expect_bool_eq(t, true, df_movie_sound_is_quiet((dd_view_i16){NULL, 0}), "no samples at all are silence",
	                  __FILE__, __LINE__);

	df_array hiss;
	df_array_init(&hiss, sizeof(int16_t));
	if (DD_EXPECT_OK(t, df_array_reserve(&hiss, 9600)))
	{
		int16_t* p = (int16_t*)hiss.p;
		for (size_t i = 0; i < 9600; ++i)
		{
			p[i] = 100;
		}
		df_expect_bool_eq(t, true, df_movie_sound_is_quiet((dd_view_i16){p, 9600}),
		                  "a camera's hiss is nearly silent", __FILE__, __LINE__);
		for (size_t i = 0; i < 9600; ++i)
		{
			p[i] = 3000;
		}
		df_expect_bool_eq(t, false, df_movie_sound_is_quiet((dd_view_i16){p, 9600}), "a voice is not", __FILE__,
		                  __LINE__);
	}
	df_array_free(&hiss);

	// Only the opening a crossfade would mix is heard: a clip silent for its first second is quiet,
	// whatever it says after.
	const size_t n_later = 48000u * 2u * 3u;
	df_array speaks_later;
	df_array_init(&speaks_later, sizeof(int16_t));
	if (DD_EXPECT_OK(t, df_array_reserve(&speaks_later, n_later)))
	{
		int16_t* p = (int16_t*)speaks_later.p;
		memset(p, 0, n_later * sizeof(int16_t));
		for (size_t i = 48000u * 2u; i < n_later; ++i)
		{
			p[i] = 3000;
		}
		df_expect_bool_eq(t, true, df_movie_opening_is_quiet((dd_view_i16){p, n_later}, 48000),
		                  "a clip that speaks a second in opens quiet", __FILE__, __LINE__);

		const size_t n_now = 48000u * 2u;
		for (size_t i = 0; i < n_now; ++i)
		{
			p[i] = 3000;
		}
		df_expect_bool_eq(t, false, df_movie_opening_is_quiet((dd_view_i16){p, n_now}, 48000),
		                  "and one that speaks at once does not", __FILE__, __LINE__);
	}
	df_array_free(&speaks_later);
}

//
// The timeline as a document
//

static void should_edit_the_movie_timeline(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}

	df_expect_bool_eq(t, true, df_movie_project_is_empty(project), "a new project holds nothing", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project), "and has nothing to undo", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "and is unmodified", __FILE__, __LINE__);

	const df_movie_clip c0 = make_hd(df_cs("a.mp4"), 10);
	const df_movie_clip c1 = make_hd(df_cs("b.mp4"), 10);
	const df_movie_clip c2 = make_photo(df_cs("c.jpg"), 4, (ld_size){4000, 3000});
	(void)df_movie_project_append(project, &c0);
	(void)df_movie_project_append(project, &c1);
	(void)df_movie_project_append(project, &c2);

	df_expect_i32_eq(t, 3, (int32_t)df_movie_project_size(project), "three clips were appended", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)df_movie_project_current(project), "the last append is current", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, df_movie_project_is_modified(project), "editing marks the project modified", __FILE__,
	                  __LINE__);

	// The same source twice is the case a set-based selector could not express, and the reason the
	// timeline is a document rather than a view of the selection.
	const df_movie_clip c3 = make_hd(df_cs("a.mp4"), 10);
	(void)df_movie_project_append(project, &c3);
	df_expect_i32_eq(t, 4, (int32_t)df_movie_project_size(project), "the same source can appear twice", __FILE__,
	                 __LINE__);
	df_expect_text_ieq(t, df_cs("a.mp4"), sys_path_file_name(df_movie_project_clips(project).p[3].path),
	                   "and it is the same source", __FILE__, __LINE__);

	const df_movie_clip first = make_hd(df_cs("first.mp4"), 5);
	(void)df_movie_project_insert(project, 0, &first);
	df_expect_text_ieq(t, df_cs("first.mp4"), sys_path_file_name(df_movie_project_clips(project).p[0].path),
	                   "insert places the clip at the index", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)df_movie_project_current(project), "and makes it current", __FILE__, __LINE__);

	(void)df_movie_project_move(project, 0, 2);
	df_expect_text_ieq(t, df_cs("first.mp4"), sys_path_file_name(df_movie_project_clips(project).p[2].path),
	                   "move relocates the clip", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("a.mp4"), sys_path_file_name(df_movie_project_clips(project).p[0].path),
	                   "and closes the gap behind it", __FILE__, __LINE__);

	(void)df_movie_project_undo(project);
	df_expect_text_ieq(t, df_cs("first.mp4"), sys_path_file_name(df_movie_project_clips(project).p[0].path),
	                   "undo restores the order", __FILE__, __LINE__);
	const uint64_t stale_revision = df_movie_project_edit_revision(project);
	(void)df_movie_project_trim(project, 0, 1.0, 4.0, DF_MOVIE_EDIT_NONE);
	(void)df_movie_project_undo(project);
	df_movie_project_mark_saved(project, movie_test_path(df_cs("movie.dfv")), stale_revision);
	df_expect_bool_eq(t, true, df_movie_project_is_modified(project),
	                  "a save started before undo cannot clear the changed document", __FILE__, __LINE__);

	df_movie_project_set_current(project, 1);
	(void)df_movie_project_remove(project, 1);
	df_expect_i32_eq(t, 4, (int32_t)df_movie_project_size(project), "remove takes one clip out", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_current(project), "and current stays in range", __FILE__,
	                 __LINE__);

	(void)df_movie_project_remove(project, 3);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_current(project),
	                 "removing after current leaves current alone", __FILE__, __LINE__);
	df_movie_project_set_current(project, 2);
	(void)df_movie_project_remove(project, 0);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_current(project),
	                 "removing before current shifts current back", __FILE__, __LINE__);

	(void)df_movie_project_remove(project, 99);
	df_expect_i32_eq(t, 2, (int32_t)df_movie_project_size(project), "an out of range remove does nothing", __FILE__,
	                 __LINE__);

	while (df_movie_project_can_undo(project))
	{
		(void)df_movie_project_undo(project);
	}
	df_expect_bool_eq(t, true, df_movie_project_is_empty(project), "undo unwinds every edit", __FILE__, __LINE__);

	df_movie_project_destroy(project);
}

static void should_render_only_a_resolved_movie(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	df_movie_clip clip = make_hd(df_cs("a.mp4"), 10);
	(void)df_movie_project_append(project, &clip);
	df_expect_bool_eq(t, false, df_movie_project_is_ready_to_render(project), "an unprobed clip cannot render",
	                  __FILE__, __LINE__);

	clip.is_probed = true;
	(void)df_movie_project_replace_quietly(project, 0, &clip);
	df_expect_bool_eq(t, false, df_movie_project_is_ready_to_render(project),
	                  "a clip the probe did not find cannot render", __FILE__, __LINE__);

	clip.is_missing = false;
	(void)df_movie_project_replace_quietly(project, 0, &clip);
	df_expect_bool_eq(t, true, df_movie_project_is_ready_to_render(project),
	                  "a resolved clip with dimensions and duration can render", __FILE__, __LINE__);

	clip.extent = (ld_size){0, 0};
	(void)df_movie_project_replace_quietly(project, 0, &clip);
	df_expect_bool_eq(t, false, df_movie_project_is_ready_to_render(project),
	                  "a source with no decodable dimensions cannot render", __FILE__, __LINE__);
	df_movie_project_destroy(project);

	df_movie_project* screens = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&screens)))
	{
		return;
	}
	const df_movie_clip scr = df_make_movie_text(df_cs("Trip"), DF_MOVIE_SCREEN_SECONDS);
	(void)df_movie_project_append(screens, &scr);
	df_expect_bool_eq(t, true, df_movie_project_is_ready_to_render(screens),
	                  "a text screen needs no source to render", __FILE__, __LINE__);
	df_movie_project_destroy(screens);

	df_movie_project* empty = NULL;
	if (DD_EXPECT_OK(t, df_movie_project_create(&empty)))
	{
		df_expect_bool_eq(t, false, df_movie_project_is_ready_to_render(empty),
		                  "and an empty timeline has nothing to render", __FILE__, __LINE__);
		df_movie_project_destroy(empty);
	}
}

static void should_trim_movie_clips(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	const df_movie_clip c = make_hd(df_cs("a.mp4"), 10);
	(void)df_movie_project_append(project, &c);

	(void)df_movie_project_trim(project, 0, 2.0, 8.0, DF_MOVIE_EDIT_NONE);
	df_expect_f64_eq(t, 2.0, df_movie_project_clips(project).p[0].start, "the in point is taken", __FILE__, __LINE__);
	df_expect_f64_eq(t, 8.0, df_movie_project_clips(project).p[0].end, "the out point is taken", __FILE__, __LINE__);
	df_expect_f64_eq(t, 6.0, df_movie_clip_duration(&df_movie_project_clips(project).p[0]), "and the clip is that long",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_clip_is_trimmed(&df_movie_project_clips(project).p[0]),
	                  "a trimmed clip says so", __FILE__, __LINE__);

	(void)df_movie_project_trim(project, 0, -5.0, 100.0, DF_MOVIE_EDIT_NONE);
	df_expect_f64_eq(t, 0.0, df_movie_project_clips(project).p[0].start, "a trim below zero is clamped", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 10.0, df_movie_project_clips(project).p[0].end, "a trim past the source is clamped", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, df_movie_clip_is_trimmed(&df_movie_project_clips(project).p[0]),
	                  "and a full-length clip is untrimmed", __FILE__, __LINE__);
	df_movie_project_destroy(project);

	df_movie_project* held = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&held)))
	{
		return;
	}
	const df_movie_clip p = make_photo(df_cs("a.jpg"), 4, (ld_size){4000, 3000});
	const df_movie_clip txt = df_make_movie_text(df_cs("Trip"), 5);
	(void)df_movie_project_append(held, &p);
	(void)df_movie_project_append(held, &txt);

	(void)df_movie_project_trim(held, 0, 0.0, 9.0, DF_MOVIE_EDIT_NONE);
	df_expect_f64_eq(t, 9.0, df_movie_project_clips(held).p[0].end, "a photo shows for the length it is given",
	                 __FILE__, __LINE__);
	(void)df_movie_project_trim(held, 1, 0.0, 2.5, DF_MOVIE_EDIT_NONE);
	df_expect_f64_eq(t, 2.5, df_movie_clip_duration(&df_movie_project_clips(held).p[1]), "and so does a text screen",
	                 __FILE__, __LINE__);
	(void)df_movie_project_trim(held, 1, 0.0, 1e9, DF_MOVIE_EDIT_NONE);
	df_expect_f64_eq(t, DF_MOVIE_MAX_HOLD_SECONDS, df_movie_clip_duration(&df_movie_project_clips(held).p[1]),
	                 "held to the most either may show for", __FILE__, __LINE__);
	(void)df_movie_project_trim(held, 0, 0.0, 0.0, DF_MOVIE_EDIT_NONE);
	df_expect_f64_eq(t, DF_MOVIE_MIN_HOLD_SECONDS, df_movie_clip_duration(&df_movie_project_clips(held).p[0]),
	                 "and to the least", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_clip_is_trimmed(&df_movie_project_clips(held).p[1]),
	                  "a screen has no source to be trimmed from", __FILE__, __LINE__);
	df_movie_project_destroy(held);
}

static void should_select_and_move_movie_clips(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}

	for (int32_t i = 0; i < 5; ++i)
	{
		char name[16];
		(void)snprintf(name, sizeof name, "%d.mp4", i);
		const df_movie_clip c = make_hd(df_cs(name), 10);
		(void)df_movie_project_append(project, &c);
	}

	char names[64];
	project_clip_names(project, names, sizeof names);
	df_expect_text_ieq(t, df_cs("01234"), df_cs(names), "five clips in the order they were added", __FILE__, __LINE__);

	(void)df_movie_project_select(project, 1, false, false);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_selected(project).len, "a plain click selects one", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_current(project), "and focuses it", __FILE__, __LINE__);

	(void)df_movie_project_select(project, 3, true, false);
	df_expect_i32_eq(t, 3, (int32_t)df_movie_project_selected(project).len, "shift runs from the anchor", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)df_movie_project_current(project), "and focus lands on the clicked clip", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, df_movie_project_is_selected(project, 2), "including everything between", __FILE__,
	                  __LINE__);

	(void)df_movie_project_select(project, 0, false, true);
	df_expect_i32_eq(t, 4, (int32_t)df_movie_project_selected(project).len, "ctrl adds one", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)df_movie_project_selected(project).p[0], "and the set stays sorted", __FILE__,
	                 __LINE__);

	(void)df_movie_project_select(project, 0, false, true);
	df_expect_i32_eq(t, 3, (int32_t)df_movie_project_selected(project).len, "ctrl on a selected clip removes it",
	                 __FILE__, __LINE__);

	// Ctrl with Shift adds the run from the anchor to what is selected, as it does in every list.
	(void)df_movie_project_select(project, 4, false, false);
	(void)df_movie_project_select(project, 1, false, true);
	(void)df_movie_project_select(project, 2, true, true);
	df_expect_i32_eq(t, 3, (int32_t)df_movie_project_selected(project).len,
	                 "ctrl with shift adds the run from the anchor", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_movie_project_is_selected(project, 4) && df_movie_project_is_selected(project, 1) &&
	                      df_movie_project_is_selected(project, 2),
	                  "keeping what was selected", __FILE__, __LINE__);
	const df_view_size sel_after = df_movie_project_selected(project);
	df_expect_i32_eq(t, 4, (int32_t)sel_after.p[sel_after.len - 1], "and the set stays sorted", __FILE__, __LINE__);

	// The last selected clip cannot be toggled away, or a command that acts on the selection would
	// have nothing to act on while the strip still shows a focused clip.
	(void)df_movie_project_select(project, 1, false, false);
	(void)df_movie_project_select(project, 1, false, true);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_selected(project).len, "the final selected clip is kept",
	                 __FILE__, __LINE__);

	// Moving a block keeps the clips in their own order and carries focus with them. Extending from
	// the anchor already leaves focus on the clip that was clicked last.
	(void)df_movie_project_select(project, 1, false, false);
	(void)df_movie_project_select(project, 2, true, false);
	df_expect_i32_eq(t, 2, (int32_t)df_movie_project_current(project), "focus is on the end of the extended range",
	                 __FILE__, __LINE__);
	df_movie_project_focus(project, 1);
	df_expect_i32_eq(t, 2, (int32_t)df_movie_project_selected(project).len,
	                 "moving focus keeps the selected block", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_current(project), "and focuses the pressed clip", __FILE__,
	                 __LINE__);
	(void)df_movie_project_move_selection(project, 5);

	project_clip_names(project, names, sizeof names);
	df_expect_text_ieq(t, df_cs("03412"), df_cs(names),
	                   "a selected block moves to the drop point in its own order", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)df_movie_project_selected(project).p[0], "and is selected where it landed",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)df_movie_project_current(project), "with focus still on the pressed clip",
	                 __FILE__, __LINE__);

	(void)df_movie_project_undo(project);
	project_clip_names(project, names, sizeof names);
	df_expect_text_ieq(t, df_cs("01234"), df_cs(names), "undo restores the order", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)df_movie_project_selected(project).len, "and the selection that made it",
	                 __FILE__, __LINE__);

	// Dropping a block back where it already is must not cost an undo step, or Ctrl+Z would appear
	// to do nothing after a mis-drag.
	const bool before = df_movie_project_can_undo(project);
	(void)df_movie_project_select(project, 0, false, false);
	(void)df_movie_project_move_selection(project, 0);
	df_expect_bool_eq(t, before, df_movie_project_can_undo(project),
	                  "a block dropped where it already is changes nothing", __FILE__, __LINE__);

	df_movie_project* no_history = NULL;
	if (DD_EXPECT_OK(t, df_movie_project_create(&no_history)))
	{
		const df_movie_clip nh[] = {make_hd(df_cs("a.mp4"), 10), make_hd(df_cs("b.mp4"), 10)};
		(void)df_movie_project_insert_many(no_history, 0, clips_view(nh, 2));
		df_movie_project_mark_seeded(no_history);
		(void)df_movie_project_select(no_history, 0, false, false);
		(void)df_movie_project_move_selection(no_history, 0);
		df_expect_bool_eq(t, false, df_movie_project_can_undo(no_history),
		                  "a no-op move consumes no undo step from an empty history", __FILE__, __LINE__);
		df_movie_project_destroy(no_history);
	}

	(void)df_movie_project_select(project, 1, false, false);
	(void)df_movie_project_select(project, 2, true, false);
	(void)df_movie_project_remove_selection(project);
	project_clip_names(project, names, sizeof names);
	df_expect_text_ieq(t, df_cs("034"), df_cs(names), "removing the selection takes every clip in it", __FILE__,
	                   __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_current(project), "and focus lands where the block was", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_selected(project).len, "with something selected again", __FILE__,
	                 __LINE__);

	(void)df_movie_project_select_all(project);
	df_expect_i32_eq(t, 3, (int32_t)df_movie_project_selected(project).len, "select all takes every clip", __FILE__,
	                 __LINE__);
	(void)df_movie_project_remove_selection(project);
	df_expect_bool_eq(t, true, df_movie_project_is_empty(project), "and removing them empties the timeline", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)df_movie_project_selected(project).len, "leaving nothing selected", __FILE__,
	                 __LINE__);

	df_movie_project_destroy(project);
}

static void should_tell_a_seeded_timeline_from_an_edited_one(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	const df_movie_clip seed[] = {make_hd(df_cs("a.mp4"), 10), make_hd(df_cs("b.mp4"), 10)};
	(void)df_movie_project_insert_many(project, 0, clips_view(seed, 2));
	df_movie_project_mark_seeded(project);

	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "seeding is not an edit the user made",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project),
	                  "and there is nothing before a seed to undo to", __FILE__, __LINE__);

	(void)df_movie_project_trim(project, 0, 1.0, 5.0, DF_MOVIE_EDIT_NONE);
	df_expect_bool_eq(t, true, df_movie_project_is_modified(project),
	                  "a trim is an edit, so the timeline now holds unsaved work", __FILE__, __LINE__);

	(void)df_movie_project_undo(project);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project),
	                  "undoing back to the seed leaves nothing to lose", __FILE__, __LINE__);

	const df_movie_clip opened[] = {make_hd(df_cs("c.mp4"), 10)};
	(void)df_movie_project_reset(project, clips_view(opened, 1), movie_test_path(df_cs("p.dfv")),
	                             DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "a freshly opened project is unmodified",
	                  __FILE__, __LINE__);

	df_movie_project_destroy(project);
}

// Re-entering Movie with five videos selected showed the timeline from the first visit, because an
// edited timeline was kept and never asked about until the application closed. Leaving now settles
// unsaved work, so the selection decides what entering shows.
static void should_decide_what_entering_movie_does(dd_test* t)
{
	const dd_string first_arr[] = {movie_test_path(df_cs("a.mp4")), movie_test_path(df_cs("b.mp4"))};
	const dd_string second_arr[] = {movie_test_path(df_cs("c.mp4")), movie_test_path(df_cs("d.mp4")),
	                                movie_test_path(df_cs("e.mp4"))};
	const dd_view_string first = {first_arr, 2};
	const dd_view_string second = {second_arr, 3};
	const dd_view_string none = {NULL, 0};

	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, first, none) == DF_MOVIE_ENTRY_SEED,
	                  "an empty timeline is built from the selection", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, none, first) == DF_MOVIE_ENTRY_SEED,
	                  "and stays empty when nothing is selected", __FILE__, __LINE__);

	const df_movie_clip seed[] = {make_hd(df_cs("a.mp4"), 10), make_hd(df_cs("b.mp4"), 10)};
	(void)df_movie_project_insert_many(project, 0, clips_view(seed, 2));
	df_movie_project_mark_seeded(project);

	df_expect_bool_eq(t, true, df_decide_movie_entry(project, first, first) == DF_MOVIE_ENTRY_RESUME,
	                  "the same selection returns to the timeline left behind", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, none, first) == DF_MOVIE_ENTRY_RESUME,
	                  "so does entering with no photo or video selected", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, second, first) == DF_MOVIE_ENTRY_SEED,
	                  "a different selection starts a new timeline", __FILE__, __LINE__);

	// A saved timeline is the work the user kept, so the selection that made it returns to it - and
	// it is on disk, so another selection can replace it without losing anything.
	(void)df_movie_project_trim(project, 0, 1.0, 5.0, DF_MOVIE_EDIT_NONE);
	df_movie_project_mark_saved(project, movie_test_path(df_cs("holiday.dfv")),
	                            df_movie_project_edit_revision(project));
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, first, first) == DF_MOVIE_ENTRY_RESUME,
	                  "the selection that made a saved timeline returns to it, trims and all", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, second, first) == DF_MOVIE_ENTRY_SEED,
	                  "and a different selection replaces it", __FILE__, __LINE__);

	// A project opened in Movie answers to the selection the timeline it replaced was built from.
	const df_movie_clip p_clips[] = {make_hd(df_cs("p.mp4"), 10)};
	(void)df_movie_project_reset(project, clips_view(p_clips, 1), movie_test_path(df_cs("p.dfv")),
	                             DF_MOVIE_KIND_MOVIE);
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, first, first) == DF_MOVIE_ENTRY_RESUME,
	                  "an opened project is returned to while the selection is unchanged", __FILE__, __LINE__);

	// Leaving asks about unsaved work, so a timeline still holding some got here another way and
	// replacing it would lose work nobody was asked about.
	(void)df_movie_project_trim(project, 0, 2.0, 5.0, DF_MOVIE_EDIT_NONE);
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, second, first) == DF_MOVIE_ENTRY_RESUME,
	                  "a timeline holding unsaved work is never replaced", __FILE__, __LINE__);

	(void)df_movie_project_select_all(project);
	(void)df_movie_project_remove_selection(project);
	df_expect_bool_eq(t, true, df_movie_project_is_empty(project),
	                  "removing every clip can leave an edited empty timeline", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_project_is_modified(project), "that empty timeline is still unsaved work",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_decide_movie_entry(project, second, first) == DF_MOVIE_ENTRY_RESUME,
	                  "so entering again must not reseed over it silently", __FILE__, __LINE__);
	df_movie_project_destroy(project);

	// An empty timeline that was opened or saved is a document like any other: the selection it answers
	// to, or none, returns to it, where it used to be rebuilt from the selection and lose its file.
	df_movie_project* saved_empty = NULL;
	if (DD_EXPECT_OK(t, df_movie_project_create(&saved_empty)))
	{
		(void)df_movie_project_reset(saved_empty, clips_view(NULL, 0), movie_test_path(df_cs("empty.dfv")),
		                             DF_MOVIE_KIND_MOVIE);
		df_expect_bool_eq(t, true, df_decide_movie_entry(saved_empty, none, first) == DF_MOVIE_ENTRY_RESUME,
		                  "an opened empty project is returned to when nothing is selected", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_decide_movie_entry(saved_empty, first, first) == DF_MOVIE_ENTRY_RESUME,
		                  "and when the selection is the one it answers to", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_decide_movie_entry(saved_empty, second, first) == DF_MOVIE_ENTRY_SEED,
		                  "while another selection builds a new timeline, as it would over any saved one", __FILE__,
		                  __LINE__);
		df_movie_project_destroy(saved_empty);
	}
}

// The panel's native controls report every notification they raise, including the echo of a value
// the view wrote, and a trim handle can be pressed and let go without moving. None of those is an
// edit: before this, any of them cost an undo step and made leaving ask about unsaved work.
static void should_not_count_a_no_op_as_an_edit(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	const df_movie_clip seed[] = {make_hd(df_cs("a.mp4"), 10), make_photo(df_cs("b.jpg"), 4, (ld_size){4000, 3000})};
	(void)df_movie_project_insert_many(project, 0, clips_view(seed, 2));
	df_movie_project_mark_seeded(project);

	(void)df_movie_project_trim(project, 0, 0.0, 10.0, DF_MOVIE_EDIT_NONE);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project),
	                  "a trim to the range already kept is not an edit", __FILE__, __LINE__);

	(void)df_movie_project_trim(project, 1, 0.0, 4.0, DF_MOVIE_EDIT_NONE);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project),
	                  "nor is a photo given the length it already shows for", __FILE__, __LINE__);

	(void)df_movie_project_text(project, 0, df_cs(""), DF_MOVIE_EDIT_NONE);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project),
	                  "nor is a caption set to the words it already has", __FILE__, __LINE__);

	(void)df_movie_project_replace(project, 1, &df_movie_project_clips(project).p[1]);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project), "replacing a clip with itself is not an edit",
	                  __FILE__, __LINE__);

	const df_movie_replacement reps[] = {{0, df_movie_project_clips(project).p[0]},
	                                     {1, df_movie_project_clips(project).p[1]}};
	(void)df_movie_project_replace_many(project, (df_movie_replacement_view){reps, 2});
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project),
	                  "nor is relinking every clip to where it already is", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "so the timeline holds nothing to save",
	                  __FILE__, __LINE__);

	(void)df_movie_project_text(project, 0, df_cs("Lukla"), DF_MOVIE_EDIT_NONE);
	(void)df_movie_project_text(project, 0, df_cs("Lukla"), DF_MOVIE_EDIT_NONE);
	(void)df_movie_project_undo(project);
	df_expect_bool_eq(t, true, df_movie_project_clips(project).p[0].text.len == 0,
	                  "words reported twice are one edit, so one undo takes them back", __FILE__, __LINE__);

	df_movie_project_destroy(project);
}

// Undo returns to the state last saved, seeded or opened, and from there leaving has nothing to ask.
// Past that point, or once the history that led back to it is gone, the timeline is a change again.
static void should_undo_back_to_an_unmodified_timeline(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	const df_movie_clip seed[] = {make_hd(df_cs("a.mp4"), 10), make_hd(df_cs("b.mp4"), 10)};
	(void)df_movie_project_insert_many(project, 0, clips_view(seed, 2));
	df_movie_project_mark_seeded(project);

	(void)df_movie_project_trim(project, 0, 1.0, 9.0, DF_MOVIE_EDIT_NONE);
	df_movie_project_mark_saved(project, movie_test_path(df_cs("movie.dfv")),
	                            df_movie_project_edit_revision(project));
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "a save settles the timeline", __FILE__,
	                  __LINE__);

	(void)df_movie_project_trim(project, 0, 2.0, 8.0, DF_MOVIE_EDIT_NONE);
	df_expect_bool_eq(t, true, df_movie_project_is_modified(project), "an edit after the save is unsaved work",
	                  __FILE__, __LINE__);
	(void)df_movie_project_undo(project);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "undoing it returns to what was saved",
	                  __FILE__, __LINE__);
	(void)df_movie_project_undo(project);
	df_expect_bool_eq(t, true, df_movie_project_is_modified(project),
	                  "undoing past the save is a change from what is on disk", __FILE__, __LINE__);

	// An edit made after undoing past the save replaces the history that led back to it, so the depth
	// the save stood at now holds something else.
	(void)df_movie_project_trim(project, 1, 3.0, 7.0, DF_MOVIE_EDIT_NONE);
	(void)df_movie_project_trim(project, 1, 4.0, 6.0, DF_MOVIE_EDIT_NONE);
	(void)df_movie_project_undo(project);
	df_expect_bool_eq(t, true, df_movie_project_is_modified(project),
	                  "the depth the save stood at no longer holds what was saved", __FILE__, __LINE__);
	df_movie_project_destroy(project);

	// A save overtaken by an edit wrote a state no undo depth stands for.
	df_movie_project* overtaken = NULL;
	if (DD_EXPECT_OK(t, df_movie_project_create(&overtaken)))
	{
		const df_movie_clip ov[] = {make_hd(df_cs("a.mp4"), 10)};
		(void)df_movie_project_insert_many(overtaken, 0, clips_view(ov, 1));
		df_movie_project_mark_seeded(overtaken);
		const uint64_t stale = df_movie_project_edit_revision(overtaken);
		(void)df_movie_project_trim(overtaken, 0, 1.0, 9.0, DF_MOVIE_EDIT_NONE);
		df_movie_project_mark_saved(overtaken, movie_test_path(df_cs("movie.dfv")), stale);
		(void)df_movie_project_undo(overtaken);
		df_expect_bool_eq(t, true, df_movie_project_is_modified(overtaken),
		                  "an overtaken save leaves the timeline needing another", __FILE__, __LINE__);
		df_movie_project_destroy(overtaken);
	}

	// An Undo that lands while a save runs can return to the earlier clean point, but the file on disk
	// then holds the state that was undone, so the timeline still differs from it.
	df_movie_project* undone = NULL;
	if (DD_EXPECT_OK(t, df_movie_project_create(&undone)))
	{
		const df_movie_clip un[] = {make_hd(df_cs("a.mp4"), 10)};
		(void)df_movie_project_insert_many(undone, 0, clips_view(un, 1));
		df_movie_project_mark_seeded(undone);
		(void)df_movie_project_trim(undone, 0, 1.0, 9.0, DF_MOVIE_EDIT_NONE);
		const uint64_t saving = df_movie_project_edit_revision(undone);
		(void)df_movie_project_undo(undone);
		df_expect_bool_eq(t, false, df_movie_project_is_modified(undone), "undo reaches the seeded state", __FILE__,
		                  __LINE__);
		df_movie_project_mark_saved(undone, movie_test_path(df_cs("movie.dfv")), saving);
		df_expect_bool_eq(t, true, df_movie_project_is_modified(undone),
		                  "a save overtaken by undo leaves the timeline unsaved", __FILE__, __LINE__);
		df_movie_project_destroy(undone);
	}

	// The bounded stack can drop the clean snapshot itself.
	df_movie_project* deep = NULL;
	if (DD_EXPECT_OK(t, df_movie_project_create(&deep)))
	{
		const df_movie_clip dp[] = {make_hd(df_cs("a.mp4"), 100)};
		(void)df_movie_project_insert_many(deep, 0, clips_view(dp, 1));
		df_movie_project_mark_seeded(deep);

		for (size_t i = 0; i <= DF_MOVIE_MAX_UNDO; ++i)
		{
			(void)df_movie_project_trim(deep, 0, (double)(i % 50) + 1.0, 99.0, DF_MOVIE_EDIT_NONE);
		}

		while (df_movie_project_can_undo(deep))
		{
			(void)df_movie_project_undo(deep);
		}
		df_expect_bool_eq(t, true, df_movie_project_is_modified(deep),
		                  "a clean state that fell off the stack is not claimed after undo", __FILE__, __LINE__);
		df_movie_project_destroy(deep);
	}
}

// The probe fills in what it measured through replace_quietly, which the user did not do. A save or
// an open that a probe result overtook used to treat it as an edit: the save left the timeline
// modified and Close -> Save asked again, and Open -> Discard asked a second time.
static void should_not_treat_a_probe_result_as_an_edit_during_save(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	df_movie_clip clip = make_hd(df_cs("a.mp4"), 10);
	(void)df_movie_project_insert_many(project, 0, clips_view(&clip, 1));
	df_movie_project_mark_seeded(project);
	(void)df_movie_project_trim(project, 0, 0.0, 5.0, DF_MOVIE_EDIT_NONE);
	df_expect_bool_eq(t, true, df_movie_project_is_modified(project), "the user edited the timeline", __FILE__,
	                  __LINE__);

	const uint64_t saving = df_movie_project_edit_revision(project);
	const uint64_t revision_before = df_movie_project_revision(project);

	clip = df_movie_project_clips(project).p[0];
	clip.is_probed = true;
	clip.is_missing = false;
	clip.extent = (ld_size){1920, 1080};
	(void)df_movie_project_replace_quietly(project, 0, &clip);

	df_expect_bool_eq(t, true, df_movie_project_revision(project) != revision_before, "the probe changes the document",
	                  __FILE__, __LINE__);
	df_expect_u64_eq(t, saving, df_movie_project_edit_revision(project), "but is not an edit the user made", __FILE__,
	                 __LINE__);

	df_movie_project_mark_saved(project, movie_test_path(df_cs("movie.dfv")), saving);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project),
	                  "a save the probe landed during still settles the timeline", __FILE__, __LINE__);

	const uint64_t opening = df_movie_project_edit_revision(project);
	(void)df_movie_project_trim(project, 0, 1.0, 4.0, DF_MOVIE_EDIT_NONE);
	df_expect_bool_eq(t, true, opening != df_movie_project_edit_revision(project),
	                  "a real edit during an open still counts", __FILE__, __LINE__);

	df_movie_project_destroy(project);
}

// One Add or one drop of several files is one action, so one undo takes all of it back.
static void should_add_several_clips_as_one_edit(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	const df_movie_clip a = make_hd(df_cs("a.mp4"), 10);
	(void)df_movie_project_append(project, &a);
	df_movie_project_mark_seeded(project);

	const df_movie_clip batch[] = {make_hd(df_cs("b.mp4"), 10), make_photo(df_cs("c.jpg"), 4, (ld_size){4000, 3000}),
	                               make_hd(df_cs("d.mp4"), 10)};
	(void)df_movie_project_insert_many(project, 1, clips_view(batch, 3));

	df_expect_i32_eq(t, 4, (int32_t)df_movie_project_size(project), "every clip was inserted", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("b.mp4"), sys_path_file_name(df_movie_project_clips(project).p[1].path),
	                   "at the drop point, in order", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("d.mp4"), sys_path_file_name(df_movie_project_clips(project).p[3].path),
	                   "with the last after the others", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_current(project), "focus lands on the first clip inserted",
	                 __FILE__, __LINE__);

	(void)df_movie_project_undo(project);
	df_expect_i32_eq(t, 1, (int32_t)df_movie_project_size(project), "one undo takes the whole insertion back",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project), "as one step", __FILE__, __LINE__);

	(void)df_movie_project_insert_many(project, 0, clips_view(NULL, 0));
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project), "inserting nothing is not an edit", __FILE__,
	                  __LINE__);

	df_movie_project_destroy(project);
}

// A clip nobody has looked for yet and a clip that has been looked for and is gone are one state in
// the document and the opposite thing to the user: only the second is marked on the strip, counted
// in the explainer, and offered a relink.
static void should_tell_an_unprobed_clip_from_a_lost_one(dd_test* t)
{
	df_movie_clip clip = make_hd(df_cs("a.mp4"), 10);

	df_expect_bool_eq(t, true, clip.is_missing, "a clip starts unresolved", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, clip.is_probed, "because nothing has looked for it yet", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_clip_is_lost(&clip), "so it is not a clip that is gone", __FILE__, __LINE__);

	clip.is_probed = true;
	df_expect_bool_eq(t, true, df_movie_clip_is_lost(&clip), "a probe that did not find it is what makes it gone",
	                  __FILE__, __LINE__);

	clip.is_missing = false;
	df_expect_bool_eq(t, false, df_movie_clip_is_lost(&clip), "and a clip that was found is not", __FILE__, __LINE__);

	const df_movie_clip txt = df_make_movie_text(df_cs("Trip"), DF_MOVIE_SCREEN_SECONDS);
	df_expect_bool_eq(t, false, df_movie_clip_is_lost(&txt), "a text screen has no source to lose", __FILE__,
	                  __LINE__);

	// Relinking replaces where the work was aimed and keeps the work: the stored trim survives, and
	// the clip goes back to unprobed so the new source is measured before the trim is clamped to it.
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	df_movie_clip trimmed = make_hd(df_cs("b.mp4"), 10);
	trimmed.is_probed = true;
	(void)df_movie_project_append(project, &trimmed);
	(void)df_movie_project_trim(project, 0, 2.0, 8.0, DF_MOVIE_EDIT_NONE);

	df_movie_clip relinked = df_movie_project_clips(project).p[0];
	relinked.path = movie_test_path(df_cs("b-moved.mp4"));
	relinked.is_probed = false;
	(void)df_movie_project_replace(project, 0, &relinked);

	df_expect_text_ieq(t, df_cs("b-moved.mp4"), sys_path_file_name(df_movie_project_clips(project).p[0].path),
	                   "the relink re-points the clip", __FILE__, __LINE__);
	df_expect_f64_eq(t, 2.0, df_movie_project_clips(project).p[0].start, "the in point survives it", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 8.0, df_movie_project_clips(project).p[0].end, "and so does the out point", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_clips(project).p[0].is_probed,
	                  "and the new source is measured before it is trusted", __FILE__, __LINE__);

	(void)df_movie_project_undo(project);
	df_expect_text_ieq(t, df_cs("b.mp4"), sys_path_file_name(df_movie_project_clips(project).p[0].path),
	                   "a relink is an edit, so it can be undone", __FILE__, __LINE__);

	df_movie_project_destroy(project);
}

// Dragging a slider reports every value it passes. Each was an undo step, so Undo walked a drag back one
// value at a time, a long drag pushed the saved state out of the history, and a drag that ended where it
// began still left the timeline asking to be saved.
static void should_merge_one_gesture_into_one_undo_step(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	const df_movie_clip seed[] = {make_hd(df_cs("a.mp4"), 10), make_photo(df_cs("b.jpg"), 4, (ld_size){4000, 3000}),
	                              df_make_movie_text(df_cs("Trip"), 5)};
	(void)df_movie_project_insert_many(project, 0, clips_view(seed, 3));
	df_movie_project_mark_seeded(project);

	for (int32_t tenths = 11; tenths <= 200; ++tenths)
	{
		(void)df_movie_project_trim(project, 1, 0.0, (double)tenths / 10.0, DF_MOVIE_EDIT_HOLD);
	}

	df_expect_bool_eq(t, true, df_movie_project_is_modified(project), "a drag is an edit", __FILE__, __LINE__);
	(void)df_movie_project_undo(project);
	df_expect_f64_eq(t, 4.0, df_movie_clip_duration(&df_movie_project_clips(project).p[1]),
	                 "one undo takes the whole drag back", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project), "in one step", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "to the state it started from", __FILE__,
	                  __LINE__);

	(void)df_movie_project_trim(project, 2, 0.0, 9.0, DF_MOVIE_EDIT_HOLD);
	(void)df_movie_project_trim(project, 2, 0.0, 5.0, DF_MOVIE_EDIT_HOLD);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "a drag that ends where it began is no edit",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project), "and costs no undo step", __FILE__, __LINE__);

	// A settled drag is a step of its own, and so is the next.
	(void)df_movie_project_trim(project, 2, 0.0, 6.0, DF_MOVIE_EDIT_HOLD);
	df_movie_project_end_edit_group(project);
	(void)df_movie_project_trim(project, 2, 0.0, 7.0, DF_MOVIE_EDIT_HOLD);
	(void)df_movie_project_undo(project);
	df_expect_f64_eq(t, 6.0, df_movie_clip_duration(&df_movie_project_clips(project).p[2]),
	                 "one settled drag is not merged into the next", __FILE__, __LINE__);

	// One slider serves whichever item has focus, so the same gesture on another item is another step.
	(void)df_movie_project_trim(project, 1, 0.0, 3.0, DF_MOVIE_EDIT_HOLD);
	(void)df_movie_project_trim(project, 2, 0.0, 3.0, DF_MOVIE_EDIT_HOLD);
	(void)df_movie_project_undo(project);
	df_expect_f64_eq(t, 6.0, df_movie_clip_duration(&df_movie_project_clips(project).p[2]),
	                 "undo takes back the drag on the second item", __FILE__, __LINE__);
	df_expect_f64_eq(t, 3.0, df_movie_clip_duration(&df_movie_project_clips(project).p[1]),
	                 "and leaves the first item's", __FILE__, __LINE__);

	// So does a save: what comes after it is a change from what is on disk.
	(void)df_movie_project_trim(project, 1, 0.0, 8.0, DF_MOVIE_EDIT_HOLD);
	df_movie_project_mark_saved(project, movie_test_path(df_cs("movie.dfv")),
	                            df_movie_project_edit_revision(project));
	(void)df_movie_project_trim(project, 1, 0.0, 5.0, DF_MOVIE_EDIT_HOLD);
	(void)df_movie_project_undo(project);
	df_expect_f64_eq(t, 8.0, df_movie_clip_duration(&df_movie_project_clips(project).p[1]),
	                 "undo returns to what was saved", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "which leaves nothing to save", __FILE__,
	                  __LINE__);

	df_movie_project_destroy(project);
}

// A text box reports every keystroke. Each was a step, so Undo took a caption back a letter at a time;
// and one box serves whichever item has focus, so typing after focus moved must not run on into the
// last item's step.
static void should_merge_typing_into_one_undo_step(dd_test* t)
{
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	const df_movie_clip seed[] = {make_hd(df_cs("a.mp4"), 10), df_make_movie_text(df_cs(""), 5)};
	(void)df_movie_project_insert_many(project, 0, clips_view(seed, 2));
	df_movie_project_mark_seeded(project);

	const char word[] = "Lukla";
	for (size_t i = 1; i <= 5; ++i)
	{
		(void)df_movie_project_text(project, 0, dd_string_make((const uint8_t*)word, i), DF_MOVIE_EDIT_TEXT);
	}

	df_expect_text_eq(t, df_cs("Lukla"), df_movie_project_clips(project).p[0].text, "every keystroke lands", __FILE__,
	                  __LINE__);

	(void)df_movie_project_text(project, 1, df_cs("T"), DF_MOVIE_EDIT_TEXT);
	(void)df_movie_project_text(project, 1, df_cs("The End"), DF_MOVIE_EDIT_TEXT);
	(void)df_movie_project_undo(project);
	df_expect_bool_eq(t, true, df_movie_project_clips(project).p[1].text.len == 0,
	                  "undo takes back the typing on the screen", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Lukla"), df_movie_project_clips(project).p[0].text, "and leaves the clip's caption",
	                  __FILE__, __LINE__);
	(void)df_movie_project_undo(project);
	df_expect_bool_eq(t, true, df_movie_project_clips(project).p[0].text.len == 0,
	                  "one undo takes back a whole run of typing", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project), "in one step", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project), "to where it began", __FILE__, __LINE__);

	(void)df_movie_project_text(project, 1, df_cs("T"), DF_MOVIE_EDIT_TEXT);
	(void)df_movie_project_text(project, 1, df_cs("Tr"), DF_MOVIE_EDIT_TEXT);
	(void)df_movie_project_text(project, 1, df_cs(""), DF_MOVIE_EDIT_TEXT);
	df_expect_bool_eq(t, false, df_movie_project_is_modified(project),
	                  "typing words and deleting them again is no edit", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_project_can_undo(project), "and costs no step", __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	uint8_t* x5000 = (uint8_t*)dd_arena_alloc(&arena, 5000, 1);
	if (DD_EXPECT(t, x5000 != NULL))
	{
		memset(x5000, 'x', 5000);
		(void)df_movie_project_text(project, 0, dd_string_make(x5000, 5000), DF_MOVIE_EDIT_NONE);
		df_expect_size_eq(t, DF_MOVIE_MAX_TEXT_BYTES, df_movie_project_clips(project).p[0].text.len,
		                  "text is held to what a document keeps", __FILE__, __LINE__);
	}
	dd_arena_free(&arena);

	df_movie_project_destroy(project);
}

// The panel binds to the focused item's values. Moving focus must show that item's, never the last one's:
// a caption carried from one clip to the next would be written into it at the next keystroke.
static void should_show_the_focused_movie_item_in_the_panel(dd_test* t)
{
	df_movie_view_state state;
	df_movie_view_state_init(&state);
	if (!DD_EXPECT(t, state.project != NULL))
	{
		df_movie_view_state_free(&state);
		return;
	}
	df_movie_clip captioned = make_hd(df_cs("a.mp4"), 10);
	captioned.text = df_cs("Lukla");
	df_movie_clip shaky = make_hd(df_cs("b.mp4"), 10);
	shaky.stabilize = true;
	const df_movie_clip clips[] = {captioned, df_make_movie_text(df_cs("Trip"), 7.25), shaky};
	(void)df_movie_project_reset(state.project, clips_view(clips, 3), df_string_empty(), DF_MOVIE_KIND_MOVIE);

	df_movie_view_state_read_from_project(&state);
	df_expect_text_eq(t, df_cs("Lukla"), df_cs(state.item_text), "a clip's caption is in the box", __FILE__, __LINE__);

	df_movie_project_set_current(state.project, 1);
	df_movie_view_state_read_from_project(&state);
	df_expect_text_eq(t, df_cs("Trip"), df_cs(state.item_text), "a text screen's words are", __FILE__, __LINE__);
	df_expect_i32_eq(t, 73, state.hold_tenths, "with how long it shows, in tenths", __FILE__, __LINE__);

	df_movie_project_set_current(state.project, 2);
	df_movie_view_state_read_from_project(&state);
	df_expect_bool_eq(t, true, state.item_text[0] == '\0', "a clip with no caption shows an empty box", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, state.stabilize, "and whether it is to be stabilized", __FILE__, __LINE__);

	df_movie_view_state_free(&state);
}

//
// The render's destination and its cancellation
//

static void should_refuse_an_output_that_names_a_clip(dd_test* t)
{
	const df_movie_clip clips[] = {make_video(df_cs("a.mp4"), 4, (ld_size){1920, 1080}, 30),
	                               make_photo(df_cs("b.jpg"), 3, (ld_size){4000, 3000}),
	                               df_make_movie_text(df_cs("Trip"), DF_MOVIE_SCREEN_SECONDS)};

	df_expect_bool_eq(t, true, df_movie_output_names_a_clip(clips_view(clips, 3), movie_test_path(df_cs("a.mp4"))),
	                  "an output naming a video clip is refused", __FILE__, __LINE__);
	// On Linux B.JPG and b.jpg are two files, and writing one leaves the other intact.
	df_expect_bool_eq(t, case_insensitive_path_identity(),
	                  df_movie_output_names_a_clip(clips_view(clips, 3), movie_test_path(df_cs("B.JPG"))),
	                  "the comparison folds case where the platform's paths do, as every other destination check does",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_output_names_a_clip(clips_view(clips, 3), movie_test_path(df_cs("movie.mp4"))),
	                  "an output naming nothing in the timeline is allowed", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_output_names_a_clip(clips_view(clips, 3), df_string_empty()),
	                  "an empty output names no clip", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_output_names_a_clip(clips_view(NULL, 0), movie_test_path(df_cs("a.mp4"))),
	                  "an empty timeline has no clip to name", __FILE__, __LINE__);
}

static void should_let_cancel_and_publication_decide_each_other(dd_test* t)
{
	// The defect this fixes: the render's cancel source doubled as its publication claim, and
	// core::cancel_token's version constructor increments what it is handed. The claim was already 1
	// before a frame was drawn, so Cancel's compare-exchange from 0 did nothing and publication's
	// compare-exchange from 0 failed - every completed render was deleted as cancelled.
	{
		df_movie_render_control control;
		df_movie_render_control_init(&control);
		df_expect_bool_eq(t, false, df_movie_render_control_is_cancelled(&control),
		                  "a fresh render is not already cancelled", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_movie_render_control_claim_publication(&control),
		                  "an uncancelled render publishes its output", __FILE__, __LINE__);
	}

	{
		df_movie_render_control control;
		df_movie_render_control_init(&control);
		df_movie_render_control_cancel(&control);
		df_expect_bool_eq(t, true, df_movie_render_control_is_cancelled(&control),
		                  "cancel reaches the worker's token", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_movie_render_control_claim_publication(&control),
		                  "a cancelled render does not publish", __FILE__, __LINE__);
	}

	{
		// Cancel pressed while the encoder was closing: publication got there first, so the movie the
		// user already has stays, and a second cancel cannot take it away afterwards.
		df_movie_render_control control;
		df_movie_render_control_init(&control);
		df_expect_bool_eq(t, true, df_movie_render_control_claim_publication(&control),
		                  "publication claims the render", __FILE__, __LINE__);
		df_movie_render_control_cancel(&control);
		df_expect_bool_eq(t, false, df_movie_render_control_claim_publication(&control), "the claim is one-shot",
		                  __FILE__, __LINE__);
	}
}

//
// The project file
//

static void should_round_trip_a_movie_project(dd_test* t)
{
	df_movie_clip video = make_hd(df_cs("a.mp4"), 12);
	video.start = 1.5;
	video.end = 8.25;
	video.text = df_cs("Alfie's \"first\" day\nC:\\path");

	df_movie_clip shaky = make_hd(df_cs("shaky.mp4"), 20);
	shaky.stabilize = true;

	const dd_string far_folder = windows_path_semantics() ? df_cs("d:\\other place") : df_cs("/other place");
	const dd_string far_path = intern_combine_path(far_folder, df_cs("far away.mp4"));
	df_movie_clip far = make_hd(df_cs("far.mp4"), 30);
	far.path = far_path;
	far.end = 10.0;

	const df_movie_clip clips[] = {df_make_movie_text(df_cs("Hiking to\nEverest"), 5), video,
	                               make_photo(df_cs("50% off.jpg"), 5, (ld_size){4000, 3000}), shaky, far};

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	dd_string text = df_string_empty();
	if (!DD_EXPECT_OK(t, df_write_dfv(clips_view(clips, 5), movie_test_folder(), DF_MOVIE_KIND_MOVIE, &arena, &text)))
	{
		dd_arena_free(&arena);
		return;
	}

	df_expect_bool_eq(t, true, str_starts(text, df_cs("# Diffractor video")),
	                  "the file says what it is, in a comment", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(text, df_cs("\nt 5 'Hiking to\\nEverest'\n")),
	                  "a text screen is its seconds and words", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  str_contains(text, df_cs("\nc 1.5-8.25 a.mp4 'Alfie\\'s \"first\" day\\nC:\\\\path'\n")),
	                  "a clip is the part it plays, its file beside the project, and its caption escaped", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, str_contains(text, df_cs("\nc -5 \"50% off.jpg\"\n")), "a photo is how long it shows",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(text, df_cs("\ns - shaky.mp4\n")),
	                  "a clip to stabilize is an s, and a whole clip -", __FILE__, __LINE__);
	char far_expected[DF_PATH_CAP + 32];
	const int fn = snprintf(far_expected, sizeof far_expected, "\nc -10 \"%.*s\"\n", (int)far_path.len,
	                        (const char*)far_path.p);
	df_expect_bool_eq(t, true, fn > 0 && str_contains(text, df_cs(far_expected)),
	                  "a source outside the project's folder is named whole", __FILE__, __LINE__);

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (!DD_EXPECT_OK(t, df_read_dfv(text, movie_test_folder(), &read)))
	{
		df_movie_load_result_free(&read);
		dd_arena_free(&arena);
		return;
	}
	df_expect_bool_eq(t, true, read.status == DF_MOVIE_LOAD_OK, "the project reads back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, read.problems.count == 0, "every line of it", __FILE__, __LINE__);
	if (!df_expect_size_eq(t, 5, read.clips.count, "with every item", __FILE__, __LINE__))
	{
		df_movie_load_result_free(&read);
		dd_arena_free(&arena);
		return;
	}

	const df_movie_clip* rc = (const df_movie_clip*)read.clips.p;
	df_expect_bool_eq(t, true, rc[0].is_text, "a screen is still a screen", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Hiking to\nEverest"), rc[0].text, "with its lines", __FILE__, __LINE__);
	df_expect_f64_eq(t, 5.0, df_movie_clip_duration(&rc[0]), "and its length", __FILE__, __LINE__);

	df_expect_text_eq(t, video.path, rc[1].path, "a relative path resolves back", __FILE__, __LINE__);
	df_expect_f64_eq(t, 1.5, rc[1].start, "the in point survives", __FILE__, __LINE__);
	df_expect_f64_eq(t, 8.25, rc[1].end, "the out point survives", __FILE__, __LINE__);
	df_expect_text_eq(t, video.text, rc[1].text, "and so does the caption, quotes and all", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, rc[2].is_photo, "a photo is still a photo", __FILE__, __LINE__);
	df_expect_f64_eq(t, 5.0, rc[2].end, "its hold survives", __FILE__, __LINE__);
	df_expect_text_eq(t, clips[2].path, rc[2].path, "and so does a name a URL would have escaped", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, rc[3].stabilize, "a clip to stabilize stays marked", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.0, rc[3].end, "and an untrimmed one runs to the end of its source, once measured",
	                 __FILE__, __LINE__);
	df_expect_text_eq(t, far_path, rc[4].path, "a distant source resolves without the project's folder", __FILE__,
	                  __LINE__);
	df_expect_f64_eq(t, 10.0, rc[4].end, "with its out point", __FILE__, __LINE__);
	df_movie_load_result_free(&read);

	dd_string empty_text = df_string_empty();
	(void)df_write_dfv(clips_view(NULL, 0), movie_test_folder(), DF_MOVIE_KIND_MOVIE, &arena, &empty_text);
	df_movie_load_result empty;
	df_movie_load_result_init(&empty);
	(void)df_read_dfv(empty_text, movie_test_folder(), &empty);
	df_expect_bool_eq(t, true,
	                  empty.status == DF_MOVIE_LOAD_OK && empty.clips.count == 0 && empty.problems.count == 0,
	                  "an empty project is a valid project", __FILE__, __LINE__);
	df_movie_load_result_free(&empty);
	dd_arena_free(&arena);
}

static dd_status read_movie_project_with_allocation_refusal(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)alloc; /* The test runner already installs this allocator for df_read_dfv. */
	(void)ctx;
	df_movie_load_result read;
	const dd_status st = df_read_dfv(df_cs("t 2 'A short title\\nSecond line'\nt 3 ''\n"), movie_test_folder(), &read);
	if (st != DD_OK)
	{
		dd_test_expect_status(t, DD_NO_MEMORY, st, "allocation refusal is not a broken project", __FILE__, __LINE__);
	}
	df_movie_load_result_free(&read);
	return st;
}

// Open must not lose the existing timeline if copying the new project's captions fails.
static dd_status replace_movie_with_allocation_refusal(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)alloc;
	(void)ctx;
	df_movie_project* project = NULL;
	dd_status st = df_movie_project_create(&project);
	if (st != DD_OK)
	{
		return st;
	}
	const df_movie_clip old = df_make_movie_text(df_cs("Original"), 2.0);
	const df_movie_clip next = df_make_movie_text(df_cs("Replacement"), 3.0);
	st = df_movie_project_reset(project, clips_view(&old, 1), df_string_empty(), DF_MOVIE_KIND_MOVIE);
	if (st == DD_OK)
	{
		st = df_movie_project_reset(project, clips_view(&next, 1), df_string_empty(), DF_MOVIE_KIND_YOUTUBE_SHORT);
		const df_movie_clip* current = df_movie_project_current_clip(project);
		df_expect_text_eq(t, st == DD_OK ? next.text : old.text, current ? current->text : df_string_empty(),
		                  "only a complete replacement takes the place of the original", __FILE__, __LINE__);
	}
	df_movie_project_destroy(project);
	return st;
}

// Dropping several items must not leave a partial insert or a phantom undo step.
static dd_status insert_movie_with_allocation_refusal(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)alloc;
	(void)ctx;
	df_movie_project* project = NULL;
	dd_status st = df_movie_project_create(&project);
	if (st == DD_OK)
	{
		const df_movie_clip batch[] = {df_make_movie_text(df_cs("First"), 2.0), df_make_movie_text(df_cs("Last"), 3.0)};
		st = df_movie_project_insert_many(project, 0, clips_view(batch, 2));
		DD_EXPECT(t, df_movie_project_size(project) == (st == DD_OK ? 2u : 0u));
		DD_EXPECT(t, df_movie_project_can_undo(project) == (st == DD_OK));
		DD_EXPECT(t, df_movie_project_selected(project).len == (st == DD_OK ? 1u : 0u));
		df_movie_project_destroy(project);
	}
	return st;
}

// Issue #71 - a refused copy of quoted Movie text must not turn it into empty text.
static void should_not_load_a_movie_project_when_an_allocation_is_refused(dd_test* t)
{
	dd_test_refuse_each(t, read_movie_project_with_allocation_refusal, NULL);
	dd_test_refuse_each(t, replace_movie_with_allocation_refusal, NULL);
	dd_test_refuse_each(t, insert_movie_with_allocation_refusal, NULL);
}

// The point of the format is that a person or an agent writes it. Everything the grammar allows reads,
// however it is spaced, whatever ends its lines, and whichever of the forms of a clip's part it uses.
static void should_read_a_movie_project_written_by_hand(dd_test* t)
{
	const dd_string text = df_cs("\xEF\xBB\xBF# A trip, written by hand\r\n"
	                             "\r\n"
	                             "T 4 'Our trip'\r\n"
	                             "c 2.5-3.3 clips/a.mp4 'Lukla'\r\n"
	                             "c -3.3 clips/b.mp4\r\n"
	                             "\tc   2.5-   ../c.mp4  \r\n"
	                             "c - \"with space.mp4\"\r\n"
	                             "c #4 tune.sid\r\n"
	                             "c 1:02.5-1:10#2 tune.sid\r\n"
	                             "s 0:00:01-0:00:04 shaky.mp4\r\n"
	                             "c -4 a.jpg\r\n"
	                             "c - b.jpg\r\n"
	                             "c 2-6 c.jpg\r\n"
	                             "t 3\r\n");

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (!DD_EXPECT_OK(t, df_read_dfv(text, movie_test_folder(), &read)))
	{
		df_movie_load_result_free(&read);
		return;
	}
	df_expect_bool_eq(t, true, read.status == DF_MOVIE_LOAD_OK, "a hand-written project reads", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, read.problems.count == 0, "every line of it", __FILE__, __LINE__);
	if (!df_expect_size_eq(t, 12, read.clips.count, "with an item for each instruction", __FILE__, __LINE__))
	{
		df_movie_load_result_free(&read);
		return;
	}

	const df_movie_clip* rc = (const df_movie_clip*)read.clips.p;
	df_expect_bool_eq(t, true,
	                  rc[0].is_text && dd_string_eq(rc[0].text, df_cs("Our trip")) &&
	                      df_movie_clip_duration(&rc[0]) == 4.0,
	                  "an instruction in capitals is the same instruction", __FILE__, __LINE__);

	const dd_string clips_a = intern_combine_path(intern_combine_path(movie_test_folder(), df_cs("clips")),
	                                              df_cs("a.mp4"));
	df_expect_text_eq(t, clips_a, rc[1].path, "a relative path is the project's folder's", __FILE__, __LINE__);
	df_expect_near(t, 2.5, rc[1].start, 1e-9, "from-to plays that part", __FILE__, __LINE__);
	df_expect_near(t, 3.3, rc[1].end, 1e-9, "of its source", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Lukla"), rc[1].text, "with its caption", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rc[2].start == 0.0 && rc[2].end == 3.3, "-to plays from the start", __FILE__, __LINE__);

	const dd_string parent_c = intern_combine_path(sys_path_folder(movie_test_folder()), df_cs("c.mp4"));
	df_expect_text_eq(t, parent_c, rc[3].path, "and may lead out of it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rc[3].start == 2.5 && rc[3].end == 0.0,
	                  "from- plays to the end, once measured", __FILE__, __LINE__);
	df_expect_text_eq(t, movie_test_path(df_cs("with space.mp4")), rc[4].path, "a quoted path keeps its space",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rc[5].is_audio && rc[5].song == 4 && rc[5].end == 0.0,
	                  "#track alone plays the whole of that tune", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rc[6].song == 2 && rc[6].start == 62.5 && rc[6].end == 70.0,
	                  "times may be minutes and seconds, with a tune", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rc[7].stabilize && rc[7].start == 1.0 && rc[7].end == 4.0,
	                  "s marks a clip to stabilize, and hours are allowed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rc[8].is_photo && df_movie_clip_duration(&rc[8]) == 4.0,
	                  "-4 shows a photo for 4 s", __FILE__, __LINE__);
	df_expect_f64_eq(t, DF_MOVIE_PHOTO_SECONDS, df_movie_clip_duration(&rc[9]),
	                 "- shows it for the default length", __FILE__, __LINE__);
	df_expect_f64_eq(t, 4.0, df_movie_clip_duration(&rc[10]), "and from-to for as long as the part spans", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, rc[11].is_text && rc[11].text.len == 0, "a screen may have no words: black", __FILE__,
	                  __LINE__);

	df_movie_load_result_free(&read);
}

// A line the reader cannot use is named, with its number and what is wrong, and the rest of the project
// still reads: the view opens what it can and the command line refuses to render it, so either way the
// writer is told.
static void should_report_movie_project_lines_it_cannot_read(dd_test* t)
{
	const dd_string text = df_cs("t 3 'Fine'\n"
	                             "x 2 'What'\n"
	                             "t 'no seconds'\n"
	                             "t 0 'zero'\n"
	                             "c 5 a.mp4\n"
	                             "c 3-2 a.mp4\n"
	                             "c -\n"
	                             "t 3 'not closed\n"
	                             "t 3 'run'into\n"
	                             "c - a.mp4 'cap' extra\n"
	                             "c 1:75-2:00 a.mp4\n"
	                             "c #x tune.sid\n"
	                             "c 1e3-2e3 a.mp4\n"
	                             "c -0 a.mp4\n"
	                             "c - b.mp4\n");

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (!DD_EXPECT_OK(t, df_read_dfv(text, movie_test_folder(), &read)))
	{
		df_movie_load_result_free(&read);
		return;
	}
	df_expect_bool_eq(t, true, read.status == DF_MOVIE_LOAD_OK, "a project with good lines still reads", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 2, read.clips.count, "taking every line it can", __FILE__, __LINE__);

	const int32_t expected_lines[13] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
	bool lines_match = read.problems.count == 13;
	bool all_have_reason = true;
	const df_movie_load_problem* probs = (const df_movie_load_problem*)read.problems.p;
	for (size_t i = 0; i < read.problems.count; ++i)
	{
		if (lines_match && probs[i].line != expected_lines[i])
		{
			lines_match = false;
		}
		if (probs[i].reason.len == 0)
		{
			all_have_reason = false;
		}
	}
	df_expect_bool_eq(t, true, lines_match, "and naming every line it cannot, as an editor numbers them", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, all_have_reason, "each with a reason", __FILE__, __LINE__);
	df_movie_load_result_free(&read);

	df_movie_load_result html;
	df_movie_load_result_init(&html);
	(void)df_read_dfv(df_cs("<html>not a project</html>\nnor this\n"), movie_test_folder(), &html);
	df_expect_bool_eq(t, false, html.status == DF_MOVIE_LOAD_OK,
	                  "a file every line of which is a problem is not a project", __FILE__, __LINE__);
	df_movie_load_result_free(&html);

	df_movie_load_result comments;
	df_movie_load_result_init(&comments);
	(void)df_read_dfv(df_cs("# only a comment\n\n"), movie_test_folder(), &comments);
	df_expect_bool_eq(t, true, comments.status == DF_MOVIE_LOAD_OK && comments.clips.count == 0,
	                  "while one of comments is an empty one", __FILE__, __LINE__);
	df_movie_load_result_free(&comments);
}

// A project file is untrusted input: a length reaches the frame count, which no integer can hold past a
// point, and text reaches a renderer that draws all of it.
static void should_bound_movie_project_durations(dd_test* t)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	const dd_string p1 = df_cs("t 99999 'long'\n"
	                           "c -99999 still.jpg\n"
	                           "c 99999999999- late.mp4\n"
	                           "c -");
	const dd_string p2 = df_cs(" huge.mp4\n"
	                           "t 5 '");
	const dd_string p3 = df_cs("'\n");
	const size_t total = p1.len + 400 + p2.len + 3000 + p3.len;
	uint8_t* buf = (uint8_t*)dd_arena_alloc(&arena, total, 1);
	if (!DD_EXPECT(t, buf != NULL))
	{
		dd_arena_free(&arena);
		return;
	}
	size_t pos = 0;
	memcpy(buf + pos, p1.p, p1.len);
	pos += p1.len;
	memset(buf + pos, '9', 400);
	pos += 400;
	memcpy(buf + pos, p2.p, p2.len);
	pos += p2.len;
	memset(buf + pos, 'x', 3000);
	pos += 3000;
	memcpy(buf + pos, p3.p, p3.len);
	pos += p3.len;

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (!DD_EXPECT_OK(t, df_read_dfv(dd_string_make(buf, pos), movie_test_folder(), &read)) ||
	    !df_expect_size_eq(t, 4, read.clips.count, "every bounded line reads", __FILE__, __LINE__))
	{
		df_movie_load_result_free(&read);
		dd_arena_free(&arena);
		return;
	}
	const df_movie_clip* rc = (const df_movie_clip*)read.clips.p;
	df_expect_f64_eq(t, DF_MOVIE_MAX_HOLD_SECONDS, df_movie_clip_duration(&rc[0]),
	                 "a screen shows for no more than a document allows", __FILE__, __LINE__);
	df_expect_f64_eq(t, DF_MOVIE_MAX_HOLD_SECONDS, df_movie_clip_duration(&rc[1]), "and nor does a photo", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, DF_MOVIE_MAX_CLIP_SECONDS, rc[2].start,
	                 "an in point no source can have is held to the longest movie", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, read.problems.count, "a number too large to read is a line that cannot be read", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, DF_MOVIE_MAX_TEXT_BYTES, rc[3].text.len, "and text is held to what a document keeps",
	                  __FILE__, __LINE__);

	df_movie_load_result_free(&read);
	dd_arena_free(&arena);
}

// A clip that runs to the end of its source is written "-", and given the rest of its source again by the
// probe when it is read: untrimmed stays untrimmed, and a clip saved before it was measured is kept.
static void should_keep_a_clip_running_to_its_sources_end_through_save(dd_test* t)
{
	const df_movie_clip camera = make_video(df_cs("camera.mov"), 12.3452, (ld_size){1920, 1080}, 30);
	df_movie_clip late_start = camera;
	late_start.start = 2.0;
	const df_movie_clip pending = make_video(df_cs("pending.mp4"), 0, (ld_size){0, 0}, 0);
	const df_movie_clip clips[] = {camera, late_start, pending};

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	dd_string text = df_string_empty();
	if (!DD_EXPECT_OK(t, df_write_dfv(clips_view(clips, 3), movie_test_folder(), DF_MOVIE_KIND_MOVIE, &arena, &text)))
	{
		dd_arena_free(&arena);
		return;
	}
	df_expect_bool_eq(t, true, str_contains(text, df_cs("\nc - camera.mov\n")), "an untrimmed clip is written whole",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(text, df_cs("\nc 2- camera.mov\n")),
	                  "one trimmed at its start only runs to its end", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(text, df_cs("\nc - pending.mp4\n")),
	                  "and one not yet measured is kept", __FILE__, __LINE__);

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (!DD_EXPECT_OK(t, df_read_dfv(text, movie_test_folder(), &read)) ||
	    !df_expect_size_eq(t, 3, read.clips.count, "three clips read", __FILE__, __LINE__))
	{
		df_movie_load_result_free(&read);
		dd_arena_free(&arena);
		return;
	}
	const df_movie_clip* rc = (const df_movie_clip*)read.clips.p;
	df_movie_probe_result probe = {0};
	probe.path = camera.path;
	probe.found = true;
	probe.duration = 12.3452;
	probe.extent = (ld_size){1920, 1080};

	const df_movie_clip measured = df_apply_movie_probe(rc[0], &probe);
	df_expect_bool_eq(t, false, df_movie_clip_is_trimmed(&measured), "an untrimmed clip is still untrimmed", __FILE__,
	                  __LINE__);
	df_expect_near(t, 12.3452, measured.end, 1e-9, "and runs to the end of its source", __FILE__, __LINE__);
	df_expect_f64_eq(t, 2.0, df_apply_movie_probe(rc[1], &probe).start, "a late start survives", __FILE__, __LINE__);

	probe.duration = 9.0;
	df_expect_f64_eq(t, 9.0, df_apply_movie_probe(rc[2], &probe).end,
	                 "and the probe gives an unmeasured clip its source", __FILE__, __LINE__);

	df_movie_load_result_free(&read);
	dd_arena_free(&arena);
}

// A name can hold a byte that is no UTF-8 character, which converting through the process code page
// refused. Save used to end the application over one; it must write it, and opening must still read the
// lines it can.
static void should_save_clip_paths_that_are_not_utf8(dd_test* t)
{
	df_movie_clip odd = make_hd(df_cs("x.mp4"), 4);
	odd.path = movie_test_path(df_cs("caf\xE9.mp4"));
	const df_movie_clip clips[] = {odd, make_hd(df_cs("plain.mp4"), 4)};

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	dd_string text = df_string_empty();
	if (!DD_EXPECT_OK(t, df_write_dfv(clips_view(clips, 2), movie_test_folder(), DF_MOVIE_KIND_MOVIE, &arena, &text)))
	{
		dd_arena_free(&arena);
		return;
	}

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (DD_EXPECT_OK(t, df_read_dfv(text, movie_test_folder(), &read)))
	{
		df_expect_bool_eq(t, true, read.status == DF_MOVIE_LOAD_OK,
		                  "a project naming such a file beside it still opens", __FILE__, __LINE__);
		if (df_expect_bool_eq(t, true, read.clips.count > 0, "at least one clip read", __FILE__, __LINE__))
		{
			const df_movie_clip* last = (const df_movie_clip*)df_array_last(&read.clips);
			df_expect_text_eq(t, movie_test_path(df_cs("plain.mp4")), last->path, "with the clips it can name",
			                  __FILE__, __LINE__);
		}
	}
	df_movie_load_result_free(&read);
	dd_arena_free(&arena);
}

// What Save writes always reads back, whatever the document holds: an in point no number can write, a
// length that is not a number, and words with every character the grammar quotes.
static void should_write_a_project_that_reads_back_whatever_it_holds(dd_test* t)
{
	df_movie_clip broken = make_hd(df_cs("broken.mp4"), 10);
	broken.start = (double)INFINITY;
	broken.source_duration = (double)NAN;
	broken.text = df_cs("it's \\ \"odd\"\r\nisn't it");

	const df_movie_clip clips[] = {broken, df_make_movie_text(df_cs("x\\'y #1 - 'z'"), 2)};

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	dd_string text = df_string_empty();
	if (!DD_EXPECT_OK(t, df_write_dfv(clips_view(clips, 2), movie_test_folder(), DF_MOVIE_KIND_MOVIE, &arena, &text)))
	{
		dd_arena_free(&arena);
		return;
	}

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (!DD_EXPECT_OK(t, df_read_dfv(text, movie_test_folder(), &read)))
	{
		df_movie_load_result_free(&read);
		dd_arena_free(&arena);
		return;
	}
	df_expect_bool_eq(t, true, read.status == DF_MOVIE_LOAD_OK && read.problems.count == 0, "it reads back", __FILE__,
	                  __LINE__);
	if (df_expect_size_eq(t, 2, read.clips.count, "every item of it", __FILE__, __LINE__))
	{
		const df_movie_clip* rc = (const df_movie_clip*)read.clips.p;
		df_expect_text_eq(t, df_cs("it's \\ \"odd\"\nisn't it"), rc[0].text,
		                  "a caption is what was typed, but for a carriage return", __FILE__, __LINE__);
		df_expect_text_eq(t, df_cs("x\\'y #1 - 'z'"), rc[1].text,
		                  "and a screen's words are exactly what they were", __FILE__, __LINE__);
	}

	df_movie_load_result_free(&read);
	dd_arena_free(&arena);
}

// An audio file has no picture of its own. Movie shows it as Diffractor plays it, on a landscape frame, so
// it counts as a video of that frame's size and rate; and a project says which of a SID file's tunes it
// plays.
static void should_take_audio_files_into_a_movie(dd_test* t)
{
	const char* audio_names[] = {"song.mp3", "tune.sid", "module.mod"};
	for (size_t i = 0; i < 3; ++i)
	{
		char msg[128];
		(void)snprintf(msg, sizeof msg, "%s can go into a movie", audio_names[i]);
		df_expect_bool_eq(t, true, df_is_movie_source(df_files_file_type_from_name(df_cs(audio_names[i]))), msg,
		                  __FILE__, __LINE__);
		const df_movie_clip clip = df_make_movie_clip(movie_test_path(df_cs(audio_names[i])));
		(void)snprintf(msg, sizeof msg, "%s becomes an audio clip", audio_names[i]);
		df_expect_bool_eq(t, true, clip.is_audio && !clip.is_photo, msg, __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, df_is_movie_source(df_files_file_type_from_name(df_cs("a.mp4"))), "a video can",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_movie_source(df_files_file_type_from_name(df_cs("a.jpg"))), "and a photo",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_is_movie_source(df_files_file_type_from_name(df_cs("a.txt"))),
	                  "but not a document", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_make_movie_clip(movie_test_path(df_cs("a.mp4"))).is_audio,
	                  "a video is no audio clip", __FILE__, __LINE__);

	df_movie_probe_result probe = {0};
	probe.path = movie_test_path(df_cs("song.mp3"));
	probe.found = true;
	probe.is_audio = true;
	probe.extent = (ld_size){DF_MOVIE_AUDIO_EXTENT_CX, DF_MOVIE_AUDIO_EXTENT_CY};
	probe.frame_rate = DF_MOVIE_AUDIO_FRAME_RATE;
	probe.duration = 200.0;
	const df_movie_clip song = df_apply_movie_probe(df_make_movie_clip(probe.path), &probe);
	df_expect_f64_eq(t, 200.0, df_movie_clip_duration(&song), "an audio clip plays the whole file", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, song.is_audio, "and stays an audio clip once measured", __FILE__, __LINE__);

	const df_movie_clip out_clips[] = {song, make_photo(df_cs("big.jpg"), 4, (ld_size){8000, 6000})};
	const df_movie_output output = df_derive_movie_output(clips_view(out_clips, 2), DF_MOVIE_KIND_MOVIE);
	df_expect_i32_eq(t, DF_MOVIE_AUDIO_EXTENT_CX, output.extent.width,
	                 "its landscape frame sizes the movie, as a video's does", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_MOVIE_AUDIO_EXTENT_CY, output.extent.height, "both ways", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_MOVIE_AUDIO_FRAME_RATE, output.frame_rate, "and its rate is the movie's", __FILE__,
	                 __LINE__);

	// A SID file holds several tunes and a clip plays one, named once the probe has found the file holds others.
	df_movie_probe_result tunes = probe;
	tunes.path = movie_test_path(df_cs("tune.sid"));
	tunes.songs = 3;
	tunes.first_song = 2;
	const df_movie_clip tune = df_apply_movie_probe(df_make_movie_clip(tunes.path), &tunes);
	df_expect_bool_eq(t, true, tune.song == 2 && tune.songs == 3,
	                  "a tune is the one its file starts on, of those it holds", __FILE__, __LINE__);

	df_movie_clip third = tune;
	third.song = 3;
	const df_movie_clip write_clips[] = {third, song};
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	dd_string text = df_string_empty();
	if (!DD_EXPECT_OK(t,
	                  df_write_dfv(clips_view(write_clips, 2), movie_test_folder(), DF_MOVIE_KIND_MOVIE, &arena, &text)))
	{
		dd_arena_free(&arena);
		return;
	}
	df_expect_bool_eq(t, true, str_contains(text, df_cs("\nc -#3 tune.sid\n")),
	                  "a project names the tune a clip plays", __FILE__, __LINE__);

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (DD_EXPECT_OK(t, df_read_dfv(text, movie_test_folder(), &read)))
	{
		const df_movie_clip* rc = (const df_movie_clip*)read.clips.p;
		df_expect_bool_eq(
			t, true, read.clips.count == 2 && rc[0].is_audio && rc[0].song == 3 && rc[1].song == 0,
			"and keeps it, beside a clip that plays the file's own", __FILE__, __LINE__);
	}
	df_movie_load_result_free(&read);
	dd_arena_free(&arena);
}

// docs/movie.md#youtube-shorts: a Short stands upright at 1080 x 1920 whatever its sources, moves as smoothly as they
// were made to, ends by three minutes, and a Short of one tune that repeats ends where it starts again, unfaded, so
// YouTube's loop of it is seamless. It is the project's to say, in a line of its own, and an edit like any other.
static void should_make_a_youtube_short(dd_test* t)
{
	const double pal = 985248.0 / (63.0 * 312.0);
	const double ntsc = 1022727.0 / (65.0 * 263.0);
	const df_movie_kind is_short = DF_MOVIE_KIND_YOUTUBE_SHORT;
	const ld_size short_extent = {DF_MOVIE_SHORT_EXTENT_CX, DF_MOVIE_SHORT_EXTENT_CY};
	const df_movie_clip tune = make_audio(df_cs("tune.sid"), 26, pal, 0.0);

	const df_movie_clip wide_clips[] = {make_hd(df_cs("wide.mp4"), 10)};
	df_expect_bool_eq(t, true, size_eq(df_derive_movie_output(clips_view(wide_clips, 1), is_short).extent, short_extent),
	                  "a Short is upright whatever its sources' shape", __FILE__, __LINE__);
	df_expect_i32_eq(t, 50, df_derive_movie_output(clips_view(&tune, 1), is_short).frame_rate,
	                 "a PAL tune's monitor moves at 50", __FILE__, __LINE__);

	const df_movie_clip ntsc_clips[] = {make_audio(df_cs("ntsc.sid"), 20, ntsc, 0.0)};
	df_expect_i32_eq(t, 60, df_derive_movie_output(clips_view(ntsc_clips, 1), is_short).frame_rate,
	                 "and an NTSC one's at 60", __FILE__, __LINE__);

	const df_movie_clip fast_clips[] = {make_video(df_cs("fast.mp4"), 10, (ld_size){1920, 1080}, 59.94)};
	df_expect_i32_eq(t, 60, df_derive_movie_output(clips_view(fast_clips, 1), is_short).frame_rate,
	                 "a video at its own rate, up to 60", __FILE__, __LINE__);

	const df_movie_clip hd_clips[] = {make_hd(df_cs("a.mp4"), 10)};
	df_expect_i32_eq(t, 30, df_derive_movie_output(clips_view(hd_clips, 1), is_short).frame_rate,
	                 "30 fps footage at 30, not each frame twice", __FILE__, __LINE__);

	const df_movie_clip photo_clips[] = {make_photo(df_cs("a.jpg"), 4, (ld_size){4000, 3000})};
	df_expect_i32_eq(t, 30, df_derive_movie_output(clips_view(photo_clips, 1), is_short).frame_rate,
	                 "photos alone at a steady 30", __FILE__, __LINE__);
	df_expect_i32_eq(t, DF_MOVIE_AUDIO_FRAME_RATE,
	                 df_derive_movie_output(clips_view(&tune, 1), DF_MOVIE_KIND_MOVIE).frame_rate,
	                 "while a movie counts every audio clip at its steady rate", __FILE__, __LINE__);

	// Longer than three minutes, a Short fades out at the end of them.
	const df_movie_clip long_one[] = {make_video(df_cs("long.mp4"), 240, (ld_size){1080, 1920}, 30)};
	df_movie_timing cut;
	df_movie_timing_init(&cut);
	if (DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(long_one, 1), is_short, &cut)))
	{
		df_expect_bool_eq(t, true,
		                  cut.cut && cut.duration == DF_MOVIE_SHORT_MAX_SECONDS && cut.whole == 240.0,
		                  "a Short longer than three minutes ends inside them", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  df_calc_movie_frame_with_timing(clips_view(long_one, 1), &cut,
		                                                  DF_MOVIE_SHORT_MAX_SECONDS - 0.1)
		                          .fade_to_black > 0.5,
		                  "fading out as it does", __FILE__, __LINE__);
	}
	df_movie_timing_free(&cut);

	df_movie_timing long_movie;
	df_movie_timing_init(&long_movie);
	(void)df_calc_movie_timing(clips_view(long_one, 1), DF_MOVIE_KIND_MOVIE, &long_movie);
	df_expect_bool_eq(t, false, long_movie.cut, "a movie is as long as its items", __FILE__, __LINE__);
	df_movie_timing_free(&long_movie);

	df_movie_clip captioned[2] = {make_video(df_cs("before.mp4"), 176, (ld_size){1080, 1920}, 30), long_one[0]};
	captioned[1].text = df_cs("A caption that would run past the end of a Short");
	df_movie_timing cap_timing;
	df_movie_timing_init(&cap_timing);
	if (DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(captioned, 2), is_short, &cap_timing)))
	{
		const df_movie_text_span* spans = (const df_movie_text_span*)cap_timing.captions.p;
		df_expect_bool_eq(t, true,
		                  cap_timing.captions.count == 1 && spans[0].start < DF_MOVIE_SHORT_MAX_SECONDS &&
		                      spans[0].end == DF_MOVIE_SHORT_MAX_SECONDS,
		                  "a caption ends with the Short", __FILE__, __LINE__);
	}
	df_movie_timing_free(&cap_timing);

	// One tune that repeats, from its start, loops seamlessly: no fade at either end.
	df_movie_clip looping = tune;
	looping.loop_end = 23.0;
	df_movie_timing seamless;
	df_movie_timing_init(&seamless);
	if (DD_EXPECT_OK(t, df_calc_movie_timing(clips_view(&looping, 1), is_short, &seamless)))
	{
		df_expect_bool_eq(t, true, df_movie_loops_seamlessly(clips_view(&looping, 1), is_short),
		                  "a Short of a tune that repeats loops seamlessly", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, seamless.duration == 23.0 && !seamless.fades,
		                  "ending where the tune starts again, unfaded", __FILE__, __LINE__);
		df_expect_f64_eq(t, 0.0, df_calc_movie_frame_with_timing(clips_view(&looping, 1), &seamless, 0.0).fade_to_black,
		                 "from its first frame", __FILE__, __LINE__);
		df_expect_f64_eq(t, 0.0,
		                 df_calc_movie_frame_with_timing(clips_view(&looping, 1), &seamless, 22.99).fade_to_black,
		                 "to its last", __FILE__, __LINE__);
	}
	df_movie_timing_free(&seamless);

	df_movie_clip trimmed = looping;
	trimmed.start = 2.0;
	df_movie_clip long_loop = looping;
	long_loop.loop_end = 200.0;
	long_loop.end = 203.0;
	long_loop.source_duration = 203.0;
	const df_movie_clip after_screen[] = {df_make_movie_text(df_cs("Title"), DF_MOVIE_SCREEN_SECONDS), looping};
	df_expect_bool_eq(t, false, df_movie_loops_seamlessly(clips_view(after_screen, 2), is_short),
	                  "but not after a screen, which the loop would show again", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_loops_seamlessly(clips_view(&trimmed, 1), is_short),
	                  "nor one that starts part way in", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_loops_seamlessly(clips_view(&long_loop, 1), is_short),
	                  "nor one longer than a Short", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_loops_seamlessly(clips_view(&looping, 1), DF_MOVIE_KIND_MOVIE),
	                  "nor in a movie", __FILE__, __LINE__);

	df_movie_timing movie_loop;
	df_movie_timing_init(&movie_loop);
	(void)df_calc_movie_timing(clips_view(&looping, 1), DF_MOVIE_KIND_MOVIE, &movie_loop);
	df_expect_bool_eq(t, true, movie_loop.fades && movie_loop.duration == 26.0,
	                  "which plays the tune through and fades as it starts again", __FILE__, __LINE__);
	df_movie_timing_free(&movie_loop);

	// A line of its own, which reads back in either case; a project without it is a movie.
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	dd_string text = df_string_empty();
	if (DD_EXPECT_OK(t, df_write_dfv(clips_view(&looping, 1), movie_test_folder(), is_short, &arena, &text)))
	{
		df_expect_bool_eq(t, true, str_contains(text, df_cs("\nshort\n")), "a Short's project says so", __FILE__,
		                  __LINE__);

		df_movie_load_result r1;
		df_movie_load_result_init(&r1);
		(void)df_read_dfv(text, movie_test_folder(), &r1);
		df_expect_bool_eq(t, true, r1.kind == is_short, "and reads back as one", __FILE__, __LINE__);
		df_movie_load_result_free(&r1);
	}
	dd_arena_free(&arena);

	df_movie_load_result r_upper;
	df_movie_load_result_init(&r_upper);
	(void)df_read_dfv(df_cs("SHORT\nc - a.mp4\n"), movie_test_folder(), &r_upper);
	df_expect_bool_eq(t, true, r_upper.kind == is_short, "in either case", __FILE__, __LINE__);
	df_movie_load_result_free(&r_upper);

	df_movie_load_result r_movie;
	df_movie_load_result_init(&r_movie);
	(void)df_read_dfv(df_cs("c - a.mp4\n"), movie_test_folder(), &r_movie);
	df_expect_bool_eq(t, true, r_movie.kind == DF_MOVIE_KIND_MOVIE, "a movie otherwise", __FILE__, __LINE__);
	df_movie_load_result_free(&r_movie);

	df_movie_load_result wordy;
	df_movie_load_result_init(&wordy);
	(void)df_read_dfv(df_cs("short now\nc - a.mp4\n"), movie_test_folder(), &wordy);
	df_expect_bool_eq(t, true, wordy.problems.count == 1 && wordy.kind == DF_MOVIE_KIND_MOVIE,
	                  "and a line that says more is one it cannot read", __FILE__, __LINE__);
	df_movie_load_result_free(&wordy);

	// Making a movie a Short is an edit, undone as any other.
	df_movie_project* project = NULL;
	if (DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		const df_movie_clip a = make_hd(df_cs("a.mp4"), 10);
		(void)df_movie_project_reset(project, clips_view(&a, 1), df_string_empty(), DF_MOVIE_KIND_MOVIE);
		(void)df_movie_project_set_kind(project, is_short);
		df_expect_bool_eq(
			t, true,
			df_movie_project_is_modified(project) && size_eq(df_movie_project_output(project).extent, short_extent),
			"a Short is a change to the movie", __FILE__, __LINE__);
		(void)df_movie_project_undo(project);
		df_expect_bool_eq(
			t, true,
			df_movie_project_kind(project) == DF_MOVIE_KIND_MOVIE && !df_movie_project_is_modified(project),
			"that Undo takes back", __FILE__, __LINE__);
		(void)df_movie_project_set_kind(project, DF_MOVIE_KIND_MOVIE);
		df_expect_bool_eq(t, false, df_movie_project_can_undo(project),
		                  "and choosing what it already is changes nothing", __FILE__, __LINE__);
		df_movie_project_destroy(project);
	}
}

// A clip may name a sound file, written after it with a !, which plays in place of its own sound. Quoted
// after the ! when its path has a space, and either before or after the caption.
static void should_read_and_write_a_clips_sound_file(dd_test* t)
{
	const dd_string text = df_cs("c - scene.mp4 'Find anything' !narration/scene.wav\n"
	                             "c 2-6 b.mp4 !\"voice over.wav\"\n"
	                             "c -3 card.png !'it\\'s.wav' 'Title'\n"
	                             "c - c.mp4 !../music/song.mp3\n"
	                             "c - \"!intro.mp4\"\n");

	df_movie_load_result read;
	df_movie_load_result_init(&read);
	if (!DD_EXPECT_OK(t, df_read_dfv(text, movie_test_folder(), &read)))
	{
		df_movie_load_result_free(&read);
		return;
	}
	df_expect_bool_eq(t, true, read.status == DF_MOVIE_LOAD_OK && read.problems.count == 0,
	                  "a project naming sound files reads", __FILE__, __LINE__);
	if (!df_expect_size_eq(t, 5, read.clips.count, "with an item for each line", __FILE__, __LINE__))
	{
		df_movie_load_result_free(&read);
		return;
	}

	const df_movie_clip* rc = (const df_movie_clip*)read.clips.p;
	const dd_string narration_scene =
		intern_combine_path(intern_combine_path(movie_test_folder(), df_cs("narration")), df_cs("scene.wav"));
	df_expect_text_eq(t, narration_scene, rc[0].sound_file,
	                  "a sound file is beside the project, as a clip's file is", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Find anything"), rc[0].text, "and the caption is still the caption", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, movie_test_path(df_cs("voice over.wav")), rc[1].sound_file,
	                  "a quoted sound file keeps its space", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, rc[1].start == 2.0 && rc[1].end == 6.0, "beside the part its clip plays", __FILE__,
	                  __LINE__);
	df_expect_text_eq(t, movie_test_path(df_cs("it's.wav")), rc[2].sound_file, "and may be single-quoted", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, rc[2].is_photo && dd_string_eq(rc[2].text, df_cs("Title")),
	                  "a photo may have one, before its caption", __FILE__, __LINE__);
	const dd_string music_song = intern_combine_path(
		intern_combine_path(sys_path_folder(movie_test_folder()), df_cs("music")), df_cs("song.mp3"));
	df_expect_text_eq(t, music_song, rc[3].sound_file, "and lead out of the project's folder", __FILE__, __LINE__);
	df_expect_text_eq(t, movie_test_path(df_cs("!intro.mp4")), rc[4].path, "a quoted ! is part of a name", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_movie_clip_has_sound_file(&rc[4]), "and names no sound", __FILE__, __LINE__);

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 0);
	dd_string written = df_string_empty();
	if (!DD_EXPECT_OK(t, df_write_dfv(clips_view(rc, read.clips.count), movie_test_folder(), DF_MOVIE_KIND_MOVIE,
	                                  &arena, &written)))
	{
		dd_arena_free(&arena);
		df_movie_load_result_free(&read);
		return;
	}
	df_expect_bool_eq(t, true, str_contains(written, df_cs("\nc - scene.mp4 'Find anything' !narration/scene.wav\n")),
	                  "a sound file is written after the caption, relative to the project", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(written, df_cs("\nc 2-6 b.mp4 !\"voice over.wav\"\n")),
	                  "and quoted when it has a space", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, str_contains(written, df_cs("\nc - \"!intro.mp4\"\n")),
	                  "a file whose name starts with ! is quoted", __FILE__, __LINE__);

	df_movie_load_result again;
	df_movie_load_result_init(&again);
	if (DD_EXPECT_OK(t, df_read_dfv(written, movie_test_folder(), &again)))
	{
		df_expect_bool_eq(t, true,
		                  again.status == DF_MOVIE_LOAD_OK && again.problems.count == 0 &&
		                      again.clips.count == read.clips.count,
		                  "what is written reads back", __FILE__, __LINE__);

		const df_movie_clip* ac = (const df_movie_clip*)again.clips.p;
		const size_t n = again.clips.count < read.clips.count ? again.clips.count : read.clips.count;
		for (size_t i = 0; i < n; ++i)
		{
			char msg[64];
			(void)snprintf(msg, sizeof msg, "item %zu keeps its sound file", i + 1);
			df_expect_text_eq(t, rc[i].sound_file, ac[i].sound_file, msg, __FILE__, __LINE__);
		}
	}
	df_movie_load_result_free(&again);
	dd_arena_free(&arena);
	df_movie_load_result_free(&read);

	df_movie_load_result mistakes;
	df_movie_load_result_init(&mistakes);
	(void)df_read_dfv(df_cs("t 3 'Title' !voice.wav\n"
	                        "c - a.mp4 !\n"
	                        "c - a.mp4 !one.wav !two.wav\n"
	                        "c !voice.wav a.mp4\n"
	                        "!c - a.mp4\n"
	                        "c - a.mp4 'one' 'two'\n"
	                        "c - a.mp4 !voice.wav\n"),
	                  movie_test_folder(), &mistakes);

	const int32_t expected_mistake_lines[6] = {1, 2, 3, 4, 5, 6};
	bool mistake_lines_ok = mistakes.problems.count == 6;
	const df_movie_load_problem* mprobs = (const df_movie_load_problem*)mistakes.problems.p;
	for (size_t i = 0; i < mistakes.problems.count && mistake_lines_ok; ++i)
	{
		if (mprobs[i].line != expected_mistake_lines[i])
		{
			mistake_lines_ok = false;
		}
	}
	df_expect_bool_eq(t, true, mistake_lines_ok,
	                  "a sound file on a text screen, a ! naming nothing, two sound files, one in place of the part "
	                  "or the instruction, and two captions are each a line that cannot be read",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 1, mistakes.clips.count, "while the good line still reads", __FILE__, __LINE__);
	df_movie_load_result_free(&mistakes);
}

// A clip's sound file plays in place of its own sound: from the file's start as the clip begins, whatever the
// clip's in point, and only while the clip shows. A photo with one has sound to cross into.
static void should_play_a_clips_sound_file_in_place_of_its_own(dd_test* t)
{
	df_movie_clip trimmed = make_hd(df_cs("scene.mp4"), 30);
	trimmed.start = 5.0;
	trimmed.end = 15.0;
	const df_movie_sound trimmed_sound = df_movie_clip_sound(&trimmed);
	df_expect_bool_eq(t, true, dd_string_eq(trimmed_sound.path, trimmed.path),
	                  "a clip with no sound file plays its own sound", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, trimmed_sound.start == 5.0 && trimmed_sound.end == 15.0, "over the part it plays",
	                  __FILE__, __LINE__);
	const df_movie_clip photo = make_photo(df_cs("p.jpg"), 4, (ld_size){4000, 3000});
	const df_movie_sound photo_sound = df_movie_clip_sound(&photo);
	df_expect_bool_eq(t, true, df_movie_sound_is_empty(&photo_sound), "a photo alone has none", __FILE__, __LINE__);
	const df_movie_clip scr = df_make_movie_text(df_cs("Title"), DF_MOVIE_SCREEN_SECONDS);
	const df_movie_sound scr_sound = df_movie_clip_sound(&scr);
	df_expect_bool_eq(t, true, df_movie_sound_is_empty(&scr_sound), "and nor does a text screen", __FILE__, __LINE__);

	df_movie_clip narrated = trimmed;
	narrated.sound_file = movie_test_path(df_cs("narration.wav"));
	const df_movie_sound sound = df_movie_clip_sound(&narrated);
	df_expect_text_eq(t, narrated.sound_file, sound.path, "a sound file is heard instead", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sound.start == 0.0 && sound.end == 10.0,
	                  "from its start, for as long as the clip shows", __FILE__, __LINE__);

	const df_movie_frame frame = df_calc_movie_frame(clips_view(&narrated, 1), 4.0);
	df_expect_f64_eq(t, 9.0, frame.a.source_time, "the picture comes from the clip's own part", __FILE__, __LINE__);
	df_expect_f64_eq(t, 4.0, frame.a.sound_time, "while its sound file is four seconds in", __FILE__, __LINE__);
	df_expect_f64_eq(t, 9.0, df_calc_movie_frame(clips_view(&trimmed, 1), 4.0).a.sound_time,
	                 "and a clip's own sound is where its picture is", __FILE__, __LINE__);

	const df_movie_clip talking = make_hd(df_cs("talking.mp4"), 10);
	df_movie_clip card = make_photo(df_cs("card.png"), 4, (ld_size){1920, 1080});
	const df_movie_clip silent_pair[] = {talking, card};
	df_expect_f64_eq(t, 1.0, df_calc_movie_frame(clips_view(silent_pair, 2), 9.5).a.sound,
	                 "a clip's sound stays up over a silent photo", __FILE__, __LINE__);

	card.sound_file = movie_test_path(df_cs("intro.wav"));
	const df_movie_clip sound_pair[] = {talking, card};
	df_expect_f64_eq(t, 0.5, df_calc_movie_frame(clips_view(sound_pair, 2), 9.5).a.sound,
	                 "but crossfades into a photo with a sound file", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.5, df_calc_movie_frame(clips_view(sound_pair, 2), 9.5).b.sound,
	                 "whose sound fades up as its picture does", __FILE__, __LINE__);

	card.sound_file_is_probed = true;
	df_expect_bool_eq(t, true, df_movie_clip_is_sound_file_lost(&card), "a sound file the probe did not find is lost",
	                  __FILE__, __LINE__);
	const df_movie_clip lost_pair[] = {talking, card};
	df_expect_f64_eq(t, 1.0, df_calc_movie_frame(clips_view(lost_pair, 2), 9.5).a.sound,
	                 "and leaves the clip before it its sound", __FILE__, __LINE__);

	df_movie_clip ready = make_hd(df_cs("ready.mp4"), 4);
	ready.is_probed = true;
	ready.is_missing = false;
	ready.sound_file = movie_test_path(df_cs("voice.wav"));
	df_movie_project* project = NULL;
	if (!DD_EXPECT_OK(t, df_movie_project_create(&project)))
	{
		return;
	}
	(void)df_movie_project_append(project, &ready);
	df_expect_bool_eq(t, false, df_movie_project_is_ready_to_render(project),
	                  "a clip whose sound file is not yet probed cannot render", __FILE__, __LINE__);

	df_movie_sound_probe heard = {0};
	heard.path = ready.sound_file;
	heard.found = true;
	heard.duration = 3.5;
	const df_movie_clip probed = df_apply_movie_sound_probe(ready, &heard);
	df_expect_bool_eq(
		t, true,
		probed.sound_file_is_probed && !probed.sound_file_is_missing && probed.sound_file_duration == 3.5,
		"a probe that found the sound file measures it", __FILE__, __LINE__);
	(void)df_movie_project_replace_quietly(project, 0, &probed);
	df_expect_bool_eq(t, true, df_movie_project_is_ready_to_render(project),
	                  "and a clip whose sound file was found can render", __FILE__, __LINE__);

	heard.found = false;
	const df_movie_clip unprobed = df_apply_movie_sound_probe(ready, &heard);
	(void)df_movie_project_replace_quietly(project, 0, &unprobed);
	df_expect_bool_eq(t, false, df_movie_project_is_ready_to_render(project), "one whose sound file is gone cannot",
	                  __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_movie_output_names_a_clip(clips_view(&ready, 1), ready.sound_file),
	                  "and a movie may not be written over a sound file it reads", __FILE__, __LINE__);

	df_movie_project_destroy(project);
}

static const dd_test_case movie_cases[] = {
	//
	// Output
	//
	{"Should derive movie output geometry", should_derive_movie_output},
	{"Should refuse a movie output that names a clip", should_refuse_an_output_that_names_a_clip},
	{"Should let movie cancel and publication decide each other", should_let_cancel_and_publication_decide_each_other},

	//
	// Timing
	//
	{"Should time movie crossfades", should_time_movie_crossfades},
	{"Should compose a movie frame", should_compose_a_movie_frame},
	{"Should show movie captions for as long as they take to read",
     should_show_movie_captions_for_as_long_as_they_take_to_read},
	{"Should carry a movie clip's sound over an item with none", should_carry_a_clips_sound_over_an_item_with_none},

	//
	// The timeline document
	//
	{"Should edit the movie timeline", should_edit_the_movie_timeline},
	{"Should render only a resolved movie", should_render_only_a_resolved_movie},
	// TEST-013 - a no-op movie move must not consume an undo step.
	{"Should select and move movie clips", should_select_and_move_movie_clips},
	{"Should trim movie clips", should_trim_movie_clips},
	{"Should tell a seeded movie timeline from an edited one", should_tell_a_seeded_timeline_from_an_edited_one},
	{"Should not count a movie no-op as an edit", should_not_count_a_no_op_as_an_edit},
	{"Should undo back to an unmodified movie timeline", should_undo_back_to_an_unmodified_timeline},
	{"Should not treat a movie probe result as an edit during save",
     should_not_treat_a_probe_result_as_an_edit_during_save},
	{"Should add several movie clips as one edit", should_add_several_clips_as_one_edit},
	{"Should tell an unprobed movie clip from a lost one", should_tell_an_unprobed_clip_from_a_lost_one},
	{"Should merge one movie gesture into one undo step", should_merge_one_gesture_into_one_undo_step},
	{"Should merge typing into one movie undo step", should_merge_typing_into_one_undo_step},
	{"Should show the focused movie item in the panel", should_show_the_focused_movie_item_in_the_panel},

	//
	// Entering Movie
	//
	// VIEW-015 - an edited empty Movie document is still unsaved work.
	{"Should decide what entering movie does", should_decide_what_entering_movie_does},

	//
	// The project file
	//
	// VIEW-015 - Save/Open support a valid empty Movie project.
	{"Should round trip a movie project", should_round_trip_a_movie_project},
	{"Should not load a movie project when an allocation is refused",
     should_not_load_a_movie_project_when_an_allocation_is_refused},
	{"Should read a movie project written by hand", should_read_a_movie_project_written_by_hand},
	{"Should report movie project lines it cannot read", should_report_movie_project_lines_it_cannot_read},
	{"Should bound movie project durations", should_bound_movie_project_durations},
	{"Should keep a movie clip running to its source's end through save",
     should_keep_a_clip_running_to_its_sources_end_through_save},
	{"Should save movie clip paths that are not UTF-8", should_save_clip_paths_that_are_not_utf8},
	{"Should write a movie project that reads back whatever it holds",
     should_write_a_project_that_reads_back_whatever_it_holds},
	{"Should take audio files into a movie", should_take_audio_files_into_a_movie},
	{"Should make a YouTube Short", should_make_a_youtube_short},
	{"Should read and write a movie clip's sound file", should_read_and_write_a_clips_sound_file},
	{"Should play a movie clip's sound file in place of its own", should_play_a_clips_sound_file_in_place_of_its_own},
};

const dd_test_suite df_test_movie_suite = {
	"movie",
	movie_cases,
	sizeof movie_cases / sizeof movie_cases[0],
};
