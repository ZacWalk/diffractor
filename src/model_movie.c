// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements the Movie document -- timeline edits and undo, crossfade and duration arithmetic,
// when each caption shows, which file each item's sound comes from and how loud it plays, the derived
// output geometry, the decision entering Movie makes about the timeline it holds, and the .dfv project
// file. Pure: no I/O, no decoding, no UI. docs/movie.md owns the behaviour.

#include "model_movie.h"

#include "files.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"

#include <math.h>
#include <stdio.h>

static bool is_path_sep_char(uint8_t c)
{
	return c == '/' || c == '\\';
}

static bool is_ascii_alpha(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool is_qualified_path(dd_string s)
{
	if (s.len == 0)
	{
		return false;
	}
	if (s.p[0] == '/')
	{
		return true;
	}
	if (s.len >= 3 && s.p[0] == '\\' && s.p[1] == '\\')
	{
		return true;
	}
	if (s.len >= 3 && is_ascii_alpha(s.p[0]) && s.p[1] == ':' && is_path_sep_char(s.p[2]))
	{
		return true;
	}
	return false;
}

static uint8_t preferred_sep_for(dd_string folder)
{
	for (size_t i = 0; i < folder.len; ++i)
	{
		if (folder.p[i] == '\\')
		{
			return '\\';
		}
	}
	if (folder.len >= 2 && folder.p[1] == ':')
	{
		return '\\';
	}
	return '/';
}

/* ---- Text and sound ------------------------------------------------------------------------------------------ */

dd_string df_bound_movie_text(dd_string text)
{
	if (text.len <= DF_MOVIE_MAX_TEXT_BYTES)
	{
		return text;
	}

	/* Backed off to the start of a character, so a cut never leaves half of one. */
	size_t end = DF_MOVIE_MAX_TEXT_BYTES;
	while (end > 0 && txt_utf8_is_continuation(text.p[end]))
	{
		--end;
	}
	return dd_string_make(text.p, end);
}

double df_movie_caption_seconds(dd_string text)
{
	/* Characters, not bytes: a caption in Czech reads no slower for its accents. A line break is read as
	   the space it stands for. */
	size_t characters = 0;

	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t byte = text.p[i];
		if (!txt_utf8_is_continuation(byte) && (byte >= 0x20u || byte == '\n'))
		{
			++characters;
		}
	}

	return df_clamp_f64(DF_MOVIE_CAPTION_NOTICE_SECONDS + (double)characters / DF_MOVIE_CAPTION_CHARACTERS_PER_SECOND,
	                    DF_MOVIE_CAPTION_MIN_SECONDS, DF_MOVIE_CAPTION_MAX_SECONDS);
}

bool df_movie_sound_is_quiet(dd_view_i16 samples)
{
	if (samples.len == 0)
	{
		return true;
	}

	double sum = 0.0;
	for (size_t i = 0; i < samples.len; ++i)
	{
		const double level = (double)samples.p[i] / 32768.0;
		sum += level * level;
	}

	return sqrt(sum / (double)samples.len) <= DF_MOVIE_QUIET_LEVEL;
}

bool df_movie_clip_eq(const df_movie_clip* a, const df_movie_clip* b)
{
	if (a == b)
	{
		return true;
	}
	if (a == NULL || b == NULL)
	{
		return false;
	}
	return dd_string_eq(a->path, b->path) && a->is_text == b->is_text && a->is_photo == b->is_photo &&
	       a->is_audio == b->is_audio && a->stabilize == b->stabilize && a->is_missing == b->is_missing &&
	       a->is_probed == b->is_probed && a->source_duration == b->source_duration && a->start == b->start &&
	       a->end == b->end && a->extent.width == b->extent.width && a->extent.height == b->extent.height &&
	       a->frame_rate == b->frame_rate && a->song == b->song && a->songs == b->songs &&
	       dd_string_eq(a->text, b->text) && dd_string_eq(a->sound_file, b->sound_file) &&
	       a->sound_file_is_probed == b->sound_file_is_probed && a->sound_file_is_missing == b->sound_file_is_missing &&
	       a->sound_file_duration == b->sound_file_duration && a->sound_checked_at == b->sound_checked_at &&
	       a->sound_is_quiet == b->sound_is_quiet && a->loop_end == b->loop_end;
}

bool df_movie_output_eq(const df_movie_output* a, const df_movie_output* b)
{
	return a->extent.width == b->extent.width && a->extent.height == b->extent.height &&
	       a->frame_rate == b->frame_rate && a->video_bitrate == b->video_bitrate &&
	       a->audio_bitrate == b->audio_bitrate && a->sample_rate == b->sample_rate && a->channels == b->channels;
}

/* ---- Timing -------------------------------------------------------------------------------------------------- */

double df_movie_overlap(const df_movie_clip* left, const df_movie_clip* right)
{
	const double ld = df_movie_clip_duration(left) / 2.0;
	const double rd = df_movie_clip_duration(right) / 2.0;
	double m = DF_MOVIE_CROSSFADE_SECONDS;
	if (ld < m)
	{
		m = ld;
	}
	if (rd < m)
	{
		m = rd;
	}
	return m > 0.0 ? m : 0.0;
}

void df_movie_timing_init(df_movie_timing* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	df_array_init(&self->starts, sizeof(double));
	df_array_init(&self->captions, sizeof(df_movie_text_span));
	self->fades = true;
}

void df_movie_timing_free(df_movie_timing* self)
{
	LD_CHECK(self != NULL);
	df_array_free(&self->starts);
	df_array_free(&self->captions);
	self->duration = 0.0;
	self->fades = true;
	self->cut = false;
	self->whole = 0.0;
}

static int32_t compare_caption_start(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_movie_text_span* l = (const df_movie_text_span*)a;
	const df_movie_text_span* r = (const df_movie_text_span*)b;
	if (l->start < r->start)
	{
		return -1;
	}
	if (l->start > r->start)
	{
		return 1;
	}
	return 0;
}

dd_status df_calc_movie_timing(df_movie_clip_view clips, df_movie_kind kind, df_movie_timing* out)
{
	LD_CHECK(out != NULL);
	df_movie_timing_init(out);

	if (clips.len > 0)
	{
		const dd_status st = df_array_reserve(&out->starts, clips.len);
		if (st != DD_OK)
		{
			return st;
		}
	}

	double t = 0.0;

	for (size_t i = 0; i < clips.len; ++i)
	{
		double* slot = (double*)df_array_push(&out->starts);
		if (slot == NULL)
		{
			df_movie_timing_free(out);
			return DD_NO_MEMORY;
		}
		*slot = t;
		t += df_movie_clip_duration(&clips.p[i]);
		if (i + 1 < clips.len)
		{
			t -= df_movie_overlap(&clips.p[i], &clips.p[i + 1]);
		}
	}

	out->duration = t > 0.0 ? t : 0.0;
	out->whole = out->duration;

	/* A Short of one tune that repeats ends where it starts again, unfaded, so YouTube's loop joins it seamlessly;
	   any other ends by three minutes, fading out there as a movie fades out at its end. */
	if (df_movie_loops_seamlessly(clips, kind))
	{
		out->duration = clips.p[0].loop_end - clips.p[0].start;
		out->fades = false;
	}
	else if (kind == DF_MOVIE_KIND_YOUTUBE_SHORT && out->duration > DF_MOVIE_SHORT_MAX_SECONDS)
	{
		out->duration = DF_MOVIE_SHORT_MAX_SECONDS;
		out->cut = true;
	}

	if (clips.len == 0)
	{
		return DD_OK;
	}

	/* A caption goes no further than the next text screen, which is a page of its own; it may run on
	   over clips. Walked backwards, so each item knows where the next screen begins. */
	df_array next_screen;
	df_array_init(&next_screen, sizeof(double));
	if (df_array_reserve(&next_screen, clips.len) != DD_OK)
	{
		df_movie_timing_free(out);
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < clips.len; ++i)
	{
		double* slot = (double*)df_array_push(&next_screen);
		*slot = out->duration;
	}

	const double* starts = (const double*)out->starts.p;
	double* ns = (double*)next_screen.p;

	for (size_t i = clips.len; i-- > 1;)
	{
		ns[i - 1] = clips.p[i].is_text ? starts[i] : ns[i];
	}

	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* clip = &clips.p[i];
		if (clip->is_text || clip->text.len == 0)
		{
			continue;
		}

		/* Once the crossfade bringing its clip in has finished, so the words arrive with their picture
		   rather than over the one before it. */
		const double in = i > 0 ? df_movie_overlap(&clips.p[i - 1], clip) : 0.0;
		const double start = starts[i] + in < out->duration ? starts[i] + in : out->duration;
		double end = start + df_movie_caption_seconds(clip->text);
		if (ns[i] < end)
		{
			end = ns[i];
		}
		if (out->duration < end)
		{
			end = out->duration;
		}
		if (end > start)
		{
			df_movie_text_span* span = (df_movie_text_span*)df_array_push(&out->captions);
			if (span == NULL)
			{
				df_array_free(&next_screen);
				df_movie_timing_free(out);
				return DD_NO_MEMORY;
			}
			span->index = (int32_t)i;
			span->start = start;
			span->end = end;
		}
	}

	df_array_free(&next_screen);

	if (out->captions.count > 1)
	{
		const dd_status sort_st = df_array_sort(&out->captions, compare_caption_start, NULL);
		if (sort_st != DD_OK)
		{
			df_movie_timing_free(out);
			return sort_st;
		}
	}

	for (size_t k = 0; k + 1 < out->captions.count; ++k)
	{
		df_movie_text_span* cur = (df_movie_text_span*)df_array_at(&out->captions, k);
		const df_movie_text_span* nxt = (const df_movie_text_span*)df_array_at(&out->captions, k + 1);
		if (nxt->start < cur->end)
		{
			cur->end = nxt->start;
		}
	}

	for (size_t k = out->captions.count; k-- > 0;)
	{
		const df_movie_text_span* span = (const df_movie_text_span*)df_array_at(&out->captions, k);
		if (!df_movie_text_span_is_shown(span))
		{
			df_array_remove(&out->captions, k);
		}
	}

	return DD_OK;
}

bool df_movie_loops_seamlessly(df_movie_clip_view clips, df_movie_kind kind)
{
	if (kind != DF_MOVIE_KIND_YOUTUBE_SHORT || clips.len != 1)
	{
		return false;
	}

	/* From the tune's start to at least where it starts again, played as itself rather than under a sound file. */
	const df_movie_clip* c = &clips.p[0];
	return c->is_audio && !c->is_missing && !df_movie_clip_has_sound_file(c) && c->loop_end > 0.0 &&
	       c->loop_end <= DF_MOVIE_SHORT_MAX_SECONDS && c->start <= 0.0005 && c->end >= c->loop_end - 0.0005;
}

/* How far a caption has faded in at `at`: up over the start of its span and down over its end. */
static double text_opacity(const df_movie_text_span* span, double at)
{
	if (!df_movie_text_span_is_shown(span) || at < span->start || at >= span->end)
	{
		return 0.0;
	}

	const double third = (span->end - span->start) / 3.0;
	const double fade = DF_MOVIE_TEXT_FADE_SECONDS < third ? DF_MOVIE_TEXT_FADE_SECONDS : third;
	if (fade <= 0.0)
	{
		return 1.0;
	}
	const double a = at - span->start;
	const double b = span->end - at;
	return df_clamp_f64((a < b ? a : b) / fade, 0.0, 1.0);
}

static df_movie_frame empty_movie_frame(void)
{
	df_movie_frame f;
	memset(&f, 0, sizeof f);
	f.a.index = -1;
	f.b.index = -1;
	f.caption.index = -1;
	return f;
}

df_movie_frame df_calc_movie_frame(df_movie_clip_view clips, double time)
{
	df_movie_timing timing;
	if (df_calc_movie_timing(clips, DF_MOVIE_KIND_MOVIE, &timing) != DD_OK)
	{
		return empty_movie_frame();
	}
	const df_movie_frame result = df_calc_movie_frame_with_timing(clips, &timing, time);
	df_movie_timing_free(&timing);
	return result;
}

df_movie_frame df_calc_movie_frame_with_timing(df_movie_clip_view clips, const df_movie_timing* timing, double time)
{
	df_movie_frame result = empty_movie_frame();
	if (clips.len == 0 || timing == NULL || timing->starts.count != clips.len)
	{
		return result;
	}

	const double* starts = (const double*)timing->starts.p;
	const double at = df_clamp_f64(time, 0.0, timing->duration);

	for (size_t i = 0; i < clips.len && result.b.index < 0; ++i)
	{
		const double start = starts[i];
		const double dur = df_movie_clip_duration(&clips.p[i]);
		const double end = start + dur;

		/* The last item includes its end, so the final instant of the movie still draws something. */
		const bool ends_movie = (i + 1 == clips.len);
		const bool inside = at >= start && (at < end || (ends_movie && at <= end));
		if (!inside)
		{
			continue;
		}

		double weight = 1.0;
		if (result.a.index >= 0)
		{
			const double overlap = df_movie_overlap(&clips.p[i - 1], &clips.p[i]);
			if (overlap <= 0.0)
			{
				break;
			}
			const double progress = df_clamp_f64((at - start) / overlap, 0.0, 1.0);
			result.a.weight = 1.0 - progress;
			result.a.sound = result.a.weight;
			weight = progress;
		}

		const df_movie_clip* clip = &clips.p[i];
		df_movie_frame_source source;
		source.index = (int32_t)i;
		source.weight = weight;
		source.sound = weight;
		const double into = df_clamp_f64(at - starts[i], 0.0, dur);
		source.source_time = (clip->is_photo || clip->is_text) ? 0.0 : clip->start + into;
		source.sound_time = df_movie_clip_has_sound_file(clip) ? into : source.source_time;

		if (result.a.index < 0)
		{
			result.a = source;
		}
		else
		{
			result.b = source;
		}
	}

	/* A clip going out under an item with no sound of its own keeps its sound at full volume, so words
	   said as the crossfade begins are heard to the end of the clip, which lets go over its last moment
	   rather than stopping dead. */
	if (result.b.index >= 0 && df_movie_clip_has_no_sound(&clips.p[result.b.index]))
	{
		const double ends = starts[result.a.index] + df_movie_clip_duration(&clips.p[result.a.index]);
		result.a.sound = df_clamp_f64((ends - at) / DF_MOVIE_SOUND_RELEASE_SECONDS, 0.0, 1.0);
	}

	/* The movie fades in from black and out to black over the crossfade's length, picture and sound - unless it
	   is a Short that loops seamlessly, whose last frame leads straight back into its first. */
	const double half_dur = timing->duration / 2.0;
	const double fade = timing->fades ? (DF_MOVIE_CROSSFADE_SECONDS < half_dur ? DF_MOVIE_CROSSFADE_SECONDS : half_dur)
	                                  : 0.0;

	if (fade > 0.0)
	{
		if (at < fade)
		{
			result.fade_to_black = 1.0 - at / fade;
		}
		if (at > timing->duration - fade)
		{
			const double out_fade = 1.0 - (timing->duration - at) / fade;
			if (out_fade > result.fade_to_black)
			{
				result.fade_to_black = out_fade;
			}
		}
	}

	/* The caption showing now is the last to have begun, while it has not ended. */
	size_t lo = 0;
	size_t hi = timing->captions.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const df_movie_text_span* span = (const df_movie_text_span*)df_array_at(&timing->captions, mid);
		if (at < span->start)
		{
			hi = mid;
		}
		else
		{
			lo = mid + 1;
		}
	}

	if (lo > 0)
	{
		const df_movie_text_span* span = (const df_movie_text_span*)df_array_at(&timing->captions, lo - 1);
		const double opacity = text_opacity(span, at);
		if (opacity > 0.0)
		{
			result.caption.index = span->index;
			result.caption.opacity = opacity;
		}
	}

	return result;
}

double df_movie_sound_level(const df_movie_frame* frame, int32_t index)
{
	if (index < 0)
	{
		return 0.0;
	}

	const double level = frame->a.index == index ? frame->a.sound : (frame->b.index == index ? frame->b.sound : 0.0);
	return level * (1.0 - frame->fade_to_black);
}

df_movie_sound df_movie_clip_sound(const df_movie_clip* clip)
{
	df_movie_sound s;
	if (df_movie_clip_has_sound_file(clip))
	{
		s.path = clip->sound_file;
		s.song = 0;
		s.start = 0.0;
		s.end = df_movie_clip_duration(clip);
		return s;
	}
	if (clip->is_photo || clip->is_text)
	{
		memset(&s, 0, sizeof s);
		return s;
	}
	s.path = clip->path;
	s.song = clip->song;
	s.start = clip->start;
	s.end = clip->end;
	return s;
}

/* ---- Output geometry ----------------------------------------------------------------------------------------- */

static ld_size fit_within(ld_size extent, int32_t max_cx, int32_t max_cy)
{
	ld_size zero = {0, 0};
	if (extent.width <= 0 || extent.height <= 0)
	{
		return zero;
	}

	const double sx = (double)max_cx / (double)extent.width;
	const double sy = (double)max_cy / (double)extent.height;
	double scale = 1.0;
	if (sx < scale)
	{
		scale = sx;
	}
	if (sy < scale)
	{
		scale = sy;
	}

	const int32_t cx = df_max_i32(2, (int32_t)lround((double)extent.width * scale));
	const int32_t cy = df_max_i32(2, (int32_t)lround((double)extent.height * scale));

	/* Every encoder in reach refuses an odd dimension, so rounding down is the only safe direction. */
	ld_size r = {cx - (cx & 1), cy - (cy & 1)};
	return r;
}

static bool is_same_shape(ld_size l, ld_size r)
{
	const double ls = (double)l.width / (double)l.height;
	const double rs = (double)r.width / (double)r.height;
	const double m = ls > rs ? ls : rs;
	return fabs(ls - rs) <= 0.03 * m;
}

static int64_t area_of(ld_size extent)
{
	return (int64_t)extent.width * (int64_t)extent.height;
}

static double movie_rate_mismatch(double rate, int32_t movie_rate)
{
	const double drop_div = round(rate / (double)movie_rate);
	const double rep_div = round((double)movie_rate / rate);
	const double dropping = rate / (drop_div > 1.0 ? drop_div : 1.0);
	const double repeating = (double)movie_rate / (rep_div > 1.0 ? rep_div : 1.0);
	const double d_err = fabs(dropping - (double)movie_rate) / (double)movie_rate;
	const double r_err = fabs(repeating - rate) / rate;
	return d_err < r_err ? d_err : r_err;
}

static size_t best_movie_rate(double rate)
{
	size_t best = 0;
	for (size_t i = 1; i < DF_MOVIE_FRAME_RATE_COUNT; ++i)
	{
		if (movie_rate_mismatch(rate, DF_MOVIE_FRAME_RATES[i]) <
		    movie_rate_mismatch(rate, DF_MOVIE_FRAME_RATES[best]) - 1e-9)
		{
			best = i;
		}
	}
	return best;
}

static size_t best_short_rate(double rate)
{
	size_t best = 0;
	for (size_t i = 1; i < DF_MOVIE_SHORT_FRAME_RATE_COUNT; ++i)
	{
		const double mismatch = movie_rate_mismatch(rate, DF_MOVIE_SHORT_FRAME_RATES[i]);
		const double best_mismatch = movie_rate_mismatch(rate, DF_MOVIE_SHORT_FRAME_RATES[best]);
		const bool nearer = fabs((double)DF_MOVIE_SHORT_FRAME_RATES[i] - rate) <
		                    fabs((double)DF_MOVIE_SHORT_FRAME_RATES[best] - rate);

		if (mismatch < best_mismatch - 1e-9 || (fabs(mismatch - best_mismatch) <= 1e-9 && nearer))
		{
			best = i;
		}
	}
	return best;
}

static int32_t movie_video_bitrate(ld_size extent, int32_t frame_rate)
{
	const double bits = (double)((int64_t)extent.width * (int64_t)extent.height * (int64_t)frame_rate) *
	                    DF_MOVIE_BITS_PER_PIXEL;
	return (int32_t)df_clamp_f64(bits, (double)DF_MOVIE_MIN_BITRATE, (double)DF_MOVIE_MAX_BITRATE);
}

static df_movie_output default_movie_output(void)
{
	df_movie_output o;
	o.extent.width = 0;
	o.extent.height = 0;
	o.frame_rate = 30;
	o.video_bitrate = 0;
	o.audio_bitrate = 192000;
	o.sample_rate = 48000;
	o.channels = 2;
	return o;
}

static df_movie_output derive_short_output(df_movie_clip_view clips)
{
	df_movie_output result = default_movie_output();
	result.extent.width = DF_MOVIE_SHORT_EXTENT_CX;
	result.extent.height = DF_MOVIE_SHORT_EXTENT_CY;

	double rate_seconds[DF_MOVIE_SHORT_FRAME_RATE_COUNT] = {0};
	bool moving = false;

	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* c = &clips.p[i];
		if (c->is_text || c->is_photo || c->frame_rate <= 0.0)
		{
			continue;
		}
		rate_seconds[best_short_rate(c->frame_rate)] += df_movie_clip_duration(c);
		moving = true;
	}

	result.frame_rate = DF_MOVIE_SHORT_STILL_FRAME_RATE;
	if (moving)
	{
		size_t most = 0;
		for (size_t i = 1; i < DF_MOVIE_SHORT_FRAME_RATE_COUNT; ++i)
		{
			if (rate_seconds[i] > rate_seconds[most])
			{
				most = i;
			}
		}
		result.frame_rate = DF_MOVIE_SHORT_FRAME_RATES[most];
	}

	result.video_bitrate = movie_video_bitrate(result.extent, result.frame_rate);
	return result;
}

df_movie_output df_derive_movie_output(df_movie_clip_view clips, df_movie_kind kind)
{
	if (kind == DF_MOVIE_KIND_YOUTUBE_SHORT)
	{
		return derive_short_output(clips);
	}

	df_movie_output result = default_movie_output();

	bool have_video = false;
	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* c = &clips.p[i];
		if (!c->is_text && !c->is_photo && c->extent.width > 0 && c->extent.height > 0)
		{
			have_video = true;
			break;
		}
	}

	typedef struct shape_time
	{
		const df_movie_clip* largest;
		double seconds;
	} shape_time;

	df_array shapes;
	df_array_init(&shapes, sizeof(shape_time));
	double rate_seconds[DF_MOVIE_FRAME_RATE_COUNT] = {0};

	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* c = &clips.p[i];
		if (c->is_text || c->extent.width <= 0 || c->extent.height <= 0)
		{
			continue;
		}
		const double rate = c->is_audio ? (double)DF_MOVIE_AUDIO_FRAME_RATE : c->frame_rate;
		if (!c->is_photo && rate > 0.0)
		{
			rate_seconds[best_movie_rate(rate)] += df_movie_clip_duration(c);
		}
		if (have_video && c->is_photo)
		{
			continue;
		}

		shape_time* found = NULL;
		for (size_t k = 0; k < shapes.count; ++k)
		{
			shape_time* s = (shape_time*)df_array_at(&shapes, k);
			if (is_same_shape(s->largest->extent, c->extent))
			{
				found = s;
				break;
			}
		}

		if (found == NULL)
		{
			found = (shape_time*)df_array_push(&shapes);
			if (found == NULL)
			{
				df_array_free(&shapes);
				result.extent.width = 1920;
				result.extent.height = 1080;
				result.frame_rate = DF_MOVIE_FRAME_RATES[0];
				result.video_bitrate = movie_video_bitrate(result.extent, result.frame_rate);
				return result;
			}
			found->largest = c;
			found->seconds = 0.0;
		}

		if (area_of(c->extent) > area_of(found->largest->extent))
		{
			found->largest = c;
		}
		found->seconds += df_movie_clip_duration(c);
	}

	const df_movie_clip* largest = NULL;
	double most_seconds = -1.0;

	for (size_t k = 0; k < shapes.count; ++k)
	{
		const shape_time* s = (const shape_time*)df_array_at(&shapes, k);
		if (s->seconds > most_seconds)
		{
			largest = s->largest;
			most_seconds = s->seconds;
		}
	}

	df_array_free(&shapes);

	if (largest != NULL)
	{
		const bool portrait = largest->extent.height > largest->extent.width;
		result.extent = portrait ? fit_within(largest->extent, DF_MOVIE_MAX_SHORT_SIDE, DF_MOVIE_MAX_LONG_SIDE)
		                         : fit_within(largest->extent, DF_MOVIE_MAX_LONG_SIDE, DF_MOVIE_MAX_SHORT_SIDE);
	}

	if (result.extent.width <= 0 || result.extent.height <= 0)
	{
		result.extent.width = 1920;
		result.extent.height = 1080;
	}

	size_t most_filmed = 0;
	for (size_t i = 1; i < DF_MOVIE_FRAME_RATE_COUNT; ++i)
	{
		if (rate_seconds[i] > rate_seconds[most_filmed])
		{
			most_filmed = i;
		}
	}
	result.frame_rate = DF_MOVIE_FRAME_RATES[most_filmed];
	result.video_bitrate = movie_video_bitrate(result.extent, result.frame_rate);

	return result;
}

bool df_is_movie_source(const df_file_type* type)
{
	return type != NULL && (type->group == &df_file_group_photo || type->group == &df_file_group_video ||
	                        type->group == &df_file_group_audio);
}

double df_movie_source_frame_rate(double declared, double average)
{
	if (average > 0.0 && declared > average * 1.5)
	{
		return average;
	}
	return declared > 0.0 ? declared : (average > 0.0 ? average : 0.0);
}

df_movie_clip df_make_movie_clip(dd_string path)
{
	df_movie_clip result;
	memset(&result, 0, sizeof result);
	result.path = df_intern(path);
	result.is_missing = true;
	result.songs = 1;
	result.sound_file_is_missing = true;
	result.sound_checked_at = -1.0;

	const df_file_type* mt = df_files_file_type_from_name(result.path);
	result.is_photo = mt != NULL && mt->group == &df_file_group_photo;
	result.is_audio = mt != NULL && mt->group == &df_file_group_audio;
	if (result.is_photo)
	{
		result.end = DF_MOVIE_PHOTO_SECONDS;
	}

	return result;
}

static double bound_hold(double seconds, double fallback)
{
	return df_clamp_f64(isfinite(seconds) ? seconds : fallback, DF_MOVIE_MIN_HOLD_SECONDS, DF_MOVIE_MAX_HOLD_SECONDS);
}

df_movie_clip df_make_movie_text(dd_string text, double seconds)
{
	df_movie_clip result;
	memset(&result, 0, sizeof result);
	result.is_text = true;
	result.is_missing = false;
	result.is_probed = true;
	result.songs = 1;
	result.sound_file_is_missing = true;
	result.sound_checked_at = -1.0;
	result.text = df_bound_movie_text(text);
	result.end = bound_hold(seconds, DF_MOVIE_SCREEN_SECONDS);
	return result;
}

static bool paths_same_identity(dd_string a, dd_string b)
{
	if (a.len == 0 || b.len == 0)
	{
		return false;
	}
	uint8_t scratch_buf[DF_PATH_CAP * 2];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make(scratch_buf, sizeof scratch_buf));
	dd_string ka;
	dd_string kb;
	if (sys_path_key(a, &scratch, &ka) == DD_OK && sys_path_key(b, &scratch, &kb) == DD_OK)
	{
		return dd_string_eq(ka, kb);
	}
	return df_text_ieq(a, b);
}

bool df_movie_output_names_a_clip(df_movie_clip_view clips, dd_string output)
{
	if (output.len == 0)
	{
		return false;
	}

	for (size_t i = 0; i < clips.len; ++i)
	{
		if (paths_same_identity(clips.p[i].path, output) || paths_same_identity(clips.p[i].sound_file, output))
		{
			return true;
		}
	}
	return false;
}

/* ---- The project file (.dfv) --------------------------------------------------------------------------------- */

static bool is_dfv_space(uint8_t c)
{
	return c == ' ' || c == '\t';
}

typedef struct dfv_field
{
	dd_string text;
	bool quoted;
	bool sound;
} dfv_field;

static dd_status split_dfv_line(dd_string line, dd_arena* arena, df_array* out_fields)
{
	df_array_clear(out_fields);
	size_t i = 0;

	while (true)
	{
		while (i < line.len && is_dfv_space(line.p[i]))
		{
			++i;
		}
		if (i >= line.len)
		{
			break;
		}

		dfv_field field;
		memset(&field, 0, sizeof field);

		if (line.p[i] == '!' && i + 1 < line.len && (line.p[i + 1] == '"' || line.p[i + 1] == '\''))
		{
			field.sound = true;
			++i;
		}

		if (line.p[i] == '"')
		{
			size_t close = i + 1;
			while (close < line.len && line.p[close] != '"')
			{
				++close;
			}
			if (close >= line.len)
			{
				return DD_MALFORMED;
			}
			field.text = dd_string_make(line.p + i + 1, close - (i + 1));
			field.quoted = true;
			i = close + 1;
		}
		else if (line.p[i] == '\'')
		{
			field.quoted = true;
			bool closed = false;
			++i;

			df_array tmp;
			df_array_init(&tmp, sizeof(uint8_t));

			while (i < line.len)
			{
				const uint8_t c = line.p[i++];
				if (c == '\'')
				{
					closed = true;
					break;
				}
				if (c == '\\' && i < line.len)
				{
					const uint8_t escaped = line.p[i];
					if (escaped == 'n')
					{
						uint8_t* ch = (uint8_t*)df_array_push(&tmp);
						if (ch == NULL)
						{
							df_array_free(&tmp);
							return DD_NO_MEMORY;
						}
						*ch = '\n';
						++i;
						continue;
					}
					if (escaped == '\'' || escaped == '\\' || escaped == '"')
					{
						uint8_t* ch = (uint8_t*)df_array_push(&tmp);
						if (ch == NULL)
						{
							df_array_free(&tmp);
							return DD_NO_MEMORY;
						}
						*ch = escaped;
						++i;
						continue;
					}
				}
				uint8_t* ch = (uint8_t*)df_array_push(&tmp);
				if (ch == NULL)
				{
					df_array_free(&tmp);
					return DD_NO_MEMORY;
				}
				*ch = c;
			}

			if (!closed)
			{
				df_array_free(&tmp);
				return DD_MALFORMED;
			}

			field.text = dd_arena_string(arena, dd_string_make(tmp.p, tmp.count));
			df_array_free(&tmp);
			if (field.text.p == NULL)
			{
				return DD_NO_MEMORY;
			}
		}
		else
		{
			const size_t begin = i;
			while (i < line.len && !is_dfv_space(line.p[i]))
			{
				++i;
			}
			field.text = dd_string_make(line.p + begin, i - begin);
			if (field.text.len > 0 && field.text.p[0] == '!')
			{
				field.sound = true;
				field.text = dd_string_make(field.text.p + 1, field.text.len - 1);
			}
		}

		if (field.quoted && i < line.len && !is_dfv_space(line.p[i]))
		{
			return DD_MALFORMED;
		}

		dfv_field* slot = (dfv_field*)df_array_push(out_fields);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = field;
	}

	return DD_OK;
}

static dd_string dfv_field_text(const dfv_field* field, dd_arena* arena)
{
	if (!field->sound)
	{
		return field->text;
	}
	uint8_t* p = (uint8_t*)dd_arena_alloc(arena, field->text.len + 1, 1);
	if (p == NULL)
	{
		return field->text;
	}
	p[0] = '!';
	if (field->text.len > 0)
	{
		memcpy(p + 1, field->text.p, field->text.len);
	}
	return dd_string_make(p, field->text.len + 1);
}

static bool parse_dfv_decimal(dd_string text, double* out)
{
	int32_t digits = 0;
	int32_t dots = 0;

	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c == '.')
		{
			++dots;
		}
		else if (c >= '0' && c <= '9')
		{
			++digits;
		}
		else
		{
			return false;
		}
	}

	if (digits == 0 || dots > 1)
	{
		return false;
	}

	double int_part = 0.0;
	double frac_part = 0.0;
	double frac_scale = 1.0;
	bool seen_dot = false;

	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c == '.')
		{
			seen_dot = true;
		}
		else if (!seen_dot)
		{
			int_part = int_part * 10.0 + (double)(c - '0');
		}
		else
		{
			frac_scale *= 10.0;
			frac_part += (double)(c - '0') / frac_scale;
		}
	}

	const double value = int_part + frac_part;
	if (!isfinite(value))
	{
		return false;
	}
	*out = value;
	return true;
}

static bool parse_dfv_time(dd_string text, double* out)
{
	double total = 0.0;
	size_t parts = 0;
	size_t from = 0;

	while (true)
	{
		size_t colon = from;
		while (colon < text.len && text.p[colon] != ':')
		{
			++colon;
		}
		const bool last = (colon == text.len);
		const dd_string part = dd_string_make(text.p + from, colon - from);

		if (++parts > 3)
		{
			return false;
		}

		double value = 0.0;
		if (!parse_dfv_decimal(part, &value))
		{
			return false;
		}
		if (!last)
		{
			for (size_t k = 0; k < part.len; ++k)
			{
				if (part.p[k] == '.')
				{
					return false;
				}
			}
		}
		if (parts > 1 && value >= 60.0)
		{
			return false;
		}

		total = total * 60.0 + value;
		if (last)
		{
			break;
		}
		from = colon + 1;
	}

	*out = total;
	return true;
}

typedef struct dfv_segment
{
	bool has_from;
	double from;
	bool has_to;
	double to;
	int32_t track;
} dfv_segment;

static bool parse_dfv_segment(dd_string text, dfv_segment* out)
{
	memset(out, 0, sizeof *out);
	dd_string range = text;

	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '#')
		{
			range = dd_string_make(text.p, i);
			const dd_string track = dd_string_make(text.p + i + 1, text.len - (i + 1));
			if (track.len == 0 || track.len > 4)
			{
				return false;
			}
			int32_t tr = 0;
			for (size_t k = 0; k < track.len; ++k)
			{
				if (track.p[k] < '0' || track.p[k] > '9')
				{
					return false;
				}
				tr = tr * 10 + (int32_t)(track.p[k] - '0');
			}
			out->track = tr;
			if (range.len == 0)
			{
				return true;
			}
			break;
		}
	}

	size_t dash = SIZE_MAX;
	for (size_t i = 0; i < range.len; ++i)
	{
		if (range.p[i] == '-')
		{
			if (dash != SIZE_MAX)
			{
				return false;
			}
			dash = i;
		}
	}
	if (dash == SIZE_MAX)
	{
		return false;
	}

	const dd_string from = dd_string_make(range.p, dash);
	const dd_string to = dd_string_make(range.p + dash + 1, range.len - (dash + 1));

	if (from.len > 0)
	{
		if (!parse_dfv_time(from, &out->from))
		{
			return false;
		}
		out->has_from = true;
	}

	if (to.len > 0)
	{
		if (!parse_dfv_time(to, &out->to) || out->to <= 0.0)
		{
			return false;
		}
		out->has_to = true;
	}

	if (out->has_from && out->has_to && out->to <= out->from)
	{
		return false;
	}
	return true;
}

static dd_string resolve_in_project_folder(dd_string relative, dd_string project_folder, dd_slice_u8 out_buf)
{
	char joined[DF_PATH_CAP];
	if (project_folder.len + 1 + relative.len >= sizeof joined)
	{
		return dd_string_make(NULL, 0);
	}

	const uint8_t sep = preferred_sep_for(project_folder);
	size_t jlen = 0;
	memcpy(joined, project_folder.p, project_folder.len);
	jlen = project_folder.len;
	if (jlen > 0 && !is_path_sep_char((uint8_t)joined[jlen - 1]))
	{
		joined[jlen++] = (char)sep;
	}
	memcpy(joined + jlen, relative.p, relative.len);
	jlen += relative.len;

	/* Lexical normalization: split into root prefix and segments, resolving . and .. */
	size_t root_len = 0;
	if (jlen >= 3 && is_ascii_alpha((uint8_t)joined[0]) && joined[1] == ':' && is_path_sep_char((uint8_t)joined[2]))
	{
		root_len = 3;
	}
	else if (jlen >= 2 && is_path_sep_char((uint8_t)joined[0]) && is_path_sep_char((uint8_t)joined[1]))
	{
		root_len = 2;
	}
	else if (jlen >= 1 && is_path_sep_char((uint8_t)joined[0]))
	{
		root_len = 1;
	}

	typedef struct seg_span
	{
		size_t off;
		size_t len;
	} seg_span;
	seg_span segs[256];
	size_t seg_count = 0;

	size_t pos = root_len;
	while (pos < jlen)
	{
		while (pos < jlen && is_path_sep_char((uint8_t)joined[pos]))
		{
			++pos;
		}
		if (pos >= jlen)
		{
			break;
		}
		const size_t start = pos;
		while (pos < jlen && !is_path_sep_char((uint8_t)joined[pos]))
		{
			++pos;
		}
		const size_t len = pos - start;
		if (len == 1 && joined[start] == '.')
		{
			continue;
		}
		if (len == 2 && joined[start] == '.' && joined[start + 1] == '.')
		{
			if (seg_count > 0)
			{
				--seg_count;
			}
			continue;
		}
		if (seg_count < 256)
		{
			segs[seg_count].off = start;
			segs[seg_count].len = len;
			++seg_count;
		}
	}

	size_t out_len = 0;
	if (root_len > out_buf.len)
	{
		return dd_string_make(NULL, 0);
	}
	for (size_t k = 0; k < root_len; ++k)
	{
		out_buf.p[out_len++] = is_path_sep_char((uint8_t)joined[k]) ? sep : (uint8_t)joined[k];
	}
	for (size_t k = 0; k < seg_count; ++k)
	{
		if (k > 0)
		{
			if (out_len + 1 > out_buf.len)
			{
				return dd_string_make(NULL, 0);
			}
			out_buf.p[out_len++] = sep;
		}
		if (out_len + segs[k].len > out_buf.len)
		{
			return dd_string_make(NULL, 0);
		}
		memcpy(out_buf.p + out_len, joined + segs[k].off, segs[k].len);
		out_len += segs[k].len;
	}

	return df_intern(dd_string_make(out_buf.p, out_len));
}

static dd_string read_dfv_path(dd_string text, dd_string project_folder)
{
	if (text.len == 0 || text.len >= DF_PATH_CAP)
	{
		return dd_string_make(NULL, 0);
	}

	uint8_t native[DF_PATH_CAP];
	const uint8_t sep = project_folder.len > 0 ? preferred_sep_for(project_folder) : '\\';
	for (size_t i = 0; i < text.len; ++i)
	{
		native[i] = is_path_sep_char(text.p[i]) ? sep : text.p[i];
	}
	const dd_string native_sv = dd_string_make(native, text.len);

	if (is_qualified_path(native_sv))
	{
		return df_intern(native_sv);
	}
	if (project_folder.len == 0)
	{
		return dd_string_make(NULL, 0);
	}

	/* The resolver copies relative into its joined buffer before writing the result. */
	return resolve_in_project_folder(native_sv, project_folder, dd_slice_u8_make(native, sizeof native));
}

static void bound_clip(df_movie_clip* clip)
{
	clip->text = df_bound_movie_text(clip->text);

	if (clip->is_photo || clip->is_text)
	{
		clip->end = bound_hold(clip->end - clip->start, DF_MOVIE_PHOTO_SECONDS);
		clip->start = 0.0;
		return;
	}

	clip->start = df_clamp_f64(clip->start, 0.0, DF_MOVIE_MAX_CLIP_SECONDS);
	const double span = clip->end - clip->start;
	clip->end = clip->start + (span < DF_MOVIE_MAX_CLIP_SECONDS ? span : DF_MOVIE_MAX_CLIP_SECONDS);
}

static void add_load_problem(df_movie_load_result* result, int32_t line_number, dd_string reason)
{
	df_movie_load_problem* p = (df_movie_load_problem*)df_array_push(&result->problems);
	if (p != NULL)
	{
		p->line = line_number;
		p->reason = dd_arena_string(&result->arena, reason);
	}
}

void df_movie_load_result_init(df_movie_load_result* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	self->status = DF_MOVIE_LOAD_UNREADABLE;
	df_array_init(&self->clips, sizeof(df_movie_clip));
	df_array_init(&self->problems, sizeof(df_movie_load_problem));
	dd_arena_init_growable(&self->arena, df_alloc(), 16 * 1024);
}

void df_movie_load_result_free(df_movie_load_result* self)
{
	LD_CHECK(self != NULL);
	df_array_free(&self->clips);
	df_array_free(&self->problems);
	dd_arena_free(&self->arena);
	self->status = DF_MOVIE_LOAD_UNREADABLE;
	self->kind = DF_MOVIE_KIND_MOVIE;
}

static dd_status read_dfv_lines(dd_string body, dd_string project_folder, df_movie_load_result* out, df_array* fields)
{
	if (body.len >= 3 && body.p[0] == 0xEF && body.p[1] == 0xBB && body.p[2] == 0xBF)
	{
		body = dd_string_make(body.p + 3, body.len - 3);
	}

	int32_t line_number = 0;
	size_t from = 0;

	while (from <= body.len)
	{
		size_t newline = from;
		while (newline < body.len && body.p[newline] != '\n')
		{
			++newline;
		}
		dd_string line = dd_string_make(body.p + from, newline - from);
		from = newline < body.len ? newline + 1 : body.len + 1;
		++line_number;

		if (line.len > 0 && line.p[line.len - 1] == '\r')
		{
			line = dd_string_make(line.p, line.len - 1);
		}
		line = txt_str_trim(line);
		if (line.len == 0 || line.p[0] == '#')
		{
			continue;
		}

		const dd_status split = split_dfv_line(line, &out->arena, fields);
		if (split == DD_NO_MEMORY)
		{
			return split;
		}
		if (split != DD_OK || fields->count == 0)
		{
			add_load_problem(out, line_number, df_cs("a quote is not closed, or runs straight into the next field"));
			continue;
		}

		const dfv_field* f = (const dfv_field*)fields->p;
		const size_t fc = fields->count;

		bool is_short = false;
		bool is_t = false;
		bool is_c = false;
		bool is_s = false;
		if (!f[0].quoted && !f[0].sound)
		{
			if (txt_icmp(f[0].text, df_cs("short")) == 0)
			{
				is_short = true;
			}
			else if (txt_icmp(f[0].text, df_cs("t")) == 0)
			{
				is_t = true;
			}
			else if (txt_icmp(f[0].text, df_cs("c")) == 0)
			{
				is_c = true;
			}
			else if (txt_icmp(f[0].text, df_cs("s")) == 0)
			{
				is_s = true;
			}
		}

		bool names_sound = false;
		for (size_t k = 0; k < fc; ++k)
		{
			if (f[k].sound)
			{
				names_sound = true;
				break;
			}
		}

		if (is_short)
		{
			if (fc != 1)
			{
				add_load_problem(out, line_number, df_cs("a YouTube Short is the word short alone on its line"));
				continue;
			}
			out->kind = DF_MOVIE_KIND_YOUTUBE_SHORT;
		}
		else if (is_t)
		{
			double seconds = 0.0;
			const bool has_sec = fc >= 2 && parse_dfv_time(f[1].text, &seconds);
			if (names_sound)
			{
				add_load_problem(out, line_number,
				                 df_cs("a text screen plays no sound file: put the ! field on a clip"));
				continue;
			}
			if (fc < 2 || fc > 3 || !has_sec || seconds <= 0.0)
			{
				add_load_problem(out, line_number, df_cs("write a text screen as: t <seconds> '<text>'"));
				continue;
			}

			df_movie_clip clip = df_make_movie_text(fc > 2 ? f[2].text : dd_string_make(NULL, 0), seconds);
			clip.text = dd_arena_string(&out->arena, clip.text);
			if (clip.text.p == NULL)
			{
				return DD_NO_MEMORY;
			}
			df_movie_clip* slot = (df_movie_clip*)df_array_push(&out->clips);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = clip;
		}
		else if (is_c || is_s)
		{
			size_t sounds = 0;
			size_t captions = 0;
			const dfv_field* sound_f = NULL;
			const dfv_field* caption_f = NULL;
			for (size_t k = 3; k < fc; ++k)
			{
				if (f[k].sound)
				{
					++sounds;
					if (sound_f == NULL)
					{
						sound_f = &f[k];
					}
				}
				else
				{
					++captions;
					if (caption_f == NULL)
					{
						caption_f = &f[k];
					}
				}
			}

			if (fc < 3 || f[1].sound || f[2].sound || sounds > 1 || captions > 1)
			{
				add_load_problem(out, line_number,
				                 df_cs("write a clip as: c <from>-<to>[#track] <file> ['<caption>'] [!<sound file>]"));
				continue;
			}

			dfv_segment segment;
			if (f[1].quoted || !parse_dfv_segment(f[1].text, &segment))
			{
				char msg[DF_LINE_CAP];
				const int n = snprintf(msg, sizeof msg,
				                       "%.*s is not a part of a clip: write it as from-to, -to, from-, - or #track",
				                       (int)f[1].text.len, f[1].text.p != NULL ? (const char*)f[1].text.p : "");
				add_load_problem(out, line_number, dd_string_make((const uint8_t*)msg, n > 0 ? (size_t)n : 0));
				continue;
			}

			const dd_string path = read_dfv_path(f[2].text, project_folder);
			if (path.len == 0)
			{
				char msg[DF_LINE_CAP];
				const int n = snprintf(msg, sizeof msg, "%.*s is not a file this project can name", (int)f[2].text.len,
				                       f[2].text.p != NULL ? (const char*)f[2].text.p : "");
				add_load_problem(out, line_number, dd_string_make((const uint8_t*)msg, n > 0 ? (size_t)n : 0));
				continue;
			}

			dd_string sound_path = dd_string_make(NULL, 0);
			if (sound_f != NULL)
			{
				sound_path = read_dfv_path(sound_f->text, project_folder);
				if (sound_path.len == 0)
				{
					if (sound_f->text.len == 0)
					{
						add_load_problem(out, line_number, df_cs("a ! names no sound file: write it as !<file>"));
					}
					else
					{
						const dd_string ft = dfv_field_text(sound_f, &out->arena);
						char msg[DF_LINE_CAP];
						const int n = snprintf(msg, sizeof msg, "%.*s is not a file this project can name", (int)ft.len,
						                       ft.p != NULL ? (const char*)ft.p : "");
						add_load_problem(out, line_number, dd_string_make((const uint8_t*)msg, n > 0 ? (size_t)n : 0));
					}
					continue;
				}
			}

			df_movie_clip clip = df_make_movie_clip(path);
			clip.stabilize = is_s;
			clip.song = segment.track;
			clip.start = segment.has_from ? segment.from : 0.0;
			clip.sound_file = sound_path;

			if (clip.is_photo)
			{
				clip.end = segment.has_to ? segment.to : clip.start + DF_MOVIE_PHOTO_SECONDS;
			}
			else
			{
				clip.end = segment.has_to ? segment.to : 0.0;
			}

			if (caption_f != NULL)
			{
				clip.text = caption_f->text;
			}
			bound_clip(&clip);
			if (clip.text.len > 0)
			{
				clip.text = dd_arena_string(&out->arena, clip.text);
				if (clip.text.p == NULL)
				{
					return DD_NO_MEMORY;
				}
			}

			df_movie_clip* slot = (df_movie_clip*)df_array_push(&out->clips);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = clip;
		}
		else
		{
			const dd_string ft = dfv_field_text(&f[0], &out->arena);
			char msg[DF_LINE_CAP];
			const int n = snprintf(msg, sizeof msg,
			                       "%.*s is not an instruction: a line starts with t, c or s, or is short", (int)ft.len,
			                       ft.p != NULL ? (const char*)ft.p : "");
			add_load_problem(out, line_number, dd_string_make((const uint8_t*)msg, n > 0 ? (size_t)n : 0));
		}
	}

	/* A file every line of which was a problem is something else, not a project. */
	out->status = (out->clips.count == 0 && out->problems.count > 0) ? DF_MOVIE_LOAD_UNREADABLE : DF_MOVIE_LOAD_OK;
	return DD_OK;
}

dd_status df_read_dfv(dd_string text, dd_string project_folder, df_movie_load_result* out)
{
	LD_CHECK(out != NULL);
	df_movie_load_result_init(out);
	df_array fields;
	df_array_init(&fields, sizeof(dfv_field));
	const dd_status st = read_dfv_lines(text, project_folder, out, &fields);
	df_array_free(&fields);
	if (st != DD_OK)
	{
		df_movie_load_result_free(out);
	}
	return st;
}

static dd_string format_dfv_seconds(double seconds, dd_slice_u8 buf)
{
	const double val = (isfinite(seconds) && seconds > 0.0) ? seconds : 0.0;
	const int n = snprintf((char*)buf.p, buf.len, "%.3f", val);
	size_t len = n > 0 ? (size_t)n : 0;
	if (len >= buf.len)
	{
		len = buf.len - 1;
	}
	while (len > 0 && buf.p[len - 1] == '0')
	{
		--len;
	}
	if (len > 0 && buf.p[len - 1] == '.')
	{
		--len;
	}
	return dd_string_make(buf.p, len);
}

static dd_status append_dfv_quoted_text(df_array* out, dd_string text)
{
	uint8_t* open = (uint8_t*)df_array_push(out);
	if (open == NULL)
	{
		return DD_NO_MEMORY;
	}
	*open = '\'';

	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c == '\r')
		{
			continue;
		}
		if (c == '\\' || c == '\'' || c == '\n')
		{
			uint8_t pair[2];
			pair[0] = '\\';
			pair[1] = c == '\n' ? (uint8_t)'n' : c;
			const dd_status st = df_array_append(out, dd_view_u8_make(pair, 2));
			if (st != DD_OK)
			{
				return st;
			}
		}
		else
		{
			uint8_t* ch = (uint8_t*)df_array_push(out);
			if (ch == NULL)
			{
				return DD_NO_MEMORY;
			}
			*ch = c;
		}
	}

	uint8_t* close = (uint8_t*)df_array_push(out);
	if (close == NULL)
	{
		return DD_NO_MEMORY;
	}
	*close = '\'';
	return DD_OK;
}

static dd_string dfv_path_text(dd_string path, dd_string project_folder, dd_slice_u8 buf)
{
	if (project_folder.len > 0 && path.len > project_folder.len)
	{
		char base[DF_PATH_CAP];
		if (project_folder.len + 1 < sizeof base)
		{
			memcpy(base, project_folder.p, project_folder.len);
			size_t blen = project_folder.len;
			if (!is_path_sep_char((uint8_t)base[blen - 1]))
			{
				base[blen++] = (char)preferred_sep_for(project_folder);
			}

			if (path.len > blen &&
			    paths_same_identity(dd_string_make(path.p, blen), dd_string_make((const uint8_t*)base, blen)))
			{
				const size_t rel_len = path.len - blen;
				if (rel_len <= buf.len)
				{
					for (size_t i = 0; i < rel_len; ++i)
					{
						buf.p[i] = path.p[blen + i] == '\\' ? '/' : path.p[blen + i];
					}
					return dd_string_make(buf.p, rel_len);
				}
			}
		}
	}
	return path;
}

static dd_status append_dfv_quoted_path(df_array* out, dd_string text)
{
	bool plain = text.len > 0 && text.p[0] != '"' && text.p[0] != '\'' && text.p[0] != '!';
	bool has_dq = false;
	bool has_nl = false;

	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (is_dfv_space(c) || c == '\n' || c == '\r')
		{
			plain = false;
		}
		if (c == '"')
		{
			has_dq = true;
		}
		if (c == '\n')
		{
			has_nl = true;
		}
	}

	if (plain)
	{
		return df_array_append(out, dd_string_bytes(text));
	}
	if (!has_dq && !has_nl)
	{
		uint8_t* q1 = (uint8_t*)df_array_push(out);
		if (q1 == NULL)
		{
			return DD_NO_MEMORY;
		}
		*q1 = '"';
		const dd_status st = df_array_append(out, dd_string_bytes(text));
		if (st != DD_OK)
		{
			return st;
		}
		uint8_t* q2 = (uint8_t*)df_array_push(out);
		if (q2 == NULL)
		{
			return DD_NO_MEMORY;
		}
		*q2 = '"';
		return DD_OK;
	}
	return append_dfv_quoted_text(out, text);
}

static dd_status append_dfv_segment(df_array* out, const df_movie_clip* clip)
{
	uint8_t sec_buf[64];

	if (clip->is_photo)
	{
		uint8_t* dash = (uint8_t*)df_array_push(out);
		if (dash == NULL)
		{
			return DD_NO_MEMORY;
		}
		*dash = '-';
		const dd_string dur = format_dfv_seconds(df_movie_clip_duration(clip),
		                                         dd_slice_u8_make(sec_buf, sizeof sec_buf));
		const dd_status st = df_array_append(out, dd_string_bytes(dur));
		if (st != DD_OK)
		{
			return st;
		}
	}
	else
	{
		const dd_string from = format_dfv_seconds(clip->start, dd_slice_u8_make(sec_buf, sizeof sec_buf));
		if (!dd_string_eq(from, df_cs("0")))
		{
			const dd_status st = df_array_append(out, dd_string_bytes(from));
			if (st != DD_OK)
			{
				return st;
			}
		}

		uint8_t* dash = (uint8_t*)df_array_push(out);
		if (dash == NULL)
		{
			return DD_NO_MEMORY;
		}
		*dash = '-';

		const bool runs_to_end = clip->end <= 0.0 ||
		                         (clip->source_duration > 0.0 && clip->end >= clip->source_duration - 0.0005);
		if (!runs_to_end)
		{
			const dd_string to = format_dfv_seconds(clip->end, dd_slice_u8_make(sec_buf, sizeof sec_buf));
			const dd_status st = df_array_append(out, dd_string_bytes(to));
			if (st != DD_OK)
			{
				return st;
			}
		}
	}

	if (clip->song > 0)
	{
		char tr[32];
		const int n = snprintf(tr, sizeof tr, "#%d", (int)clip->song);
		if (n > 0)
		{
			return df_array_append(out, dd_view_u8_make((const uint8_t*)tr, (size_t)n));
		}
	}

	return DD_OK;
}

dd_status df_write_dfv(df_movie_clip_view clips, dd_string project_folder, df_movie_kind kind, dd_arena* arena,
                       dd_string* out)
{
	LD_CHECK(arena != NULL && out != NULL);

	static const char HEADER[] =
		"# Diffractor video: one item per line, played in order.\n"
		"#   t <seconds> '<text>'                                        text on black\n"
		"#   c <from>-<to>[#track] <file> ['<caption>'] [!<sound file>]  a clip; s instead of c marks one to stabilize\n"
		"#   A clip's !<sound file> plays in place of its own sound, from the clip's start.\n"
		"#   A line short makes the movie a YouTube Short: upright, and three minutes at most.\n";

	df_array buf;
	df_array_init(&buf, sizeof(uint8_t));

	if (df_array_append(&buf, dd_view_u8_make((const uint8_t*)HEADER, sizeof(HEADER) - 1)) != DD_OK)
	{
		df_array_free(&buf);
		return DD_NO_MEMORY;
	}

	if (kind == DF_MOVIE_KIND_YOUTUBE_SHORT)
	{
		if (df_array_append(&buf, dd_string_bytes(df_cs("short\n"))) != DD_OK)
		{
			df_array_free(&buf);
			return DD_NO_MEMORY;
		}
	}

	uint8_t path_buf[DF_PATH_CAP];
	uint8_t sec_buf[64];

	for (size_t i = 0; i < clips.len; ++i)
	{
		const df_movie_clip* clip = &clips.p[i];
		dd_status st = DD_OK;

		if (clip->is_text)
		{
			st = df_array_append(&buf, dd_string_bytes(df_cs("t ")));
			if (st == DD_OK)
			{
				const dd_string dur = format_dfv_seconds(df_movie_clip_duration(clip),
				                                         dd_slice_u8_make(sec_buf, sizeof sec_buf));
				st = df_array_append(&buf, dd_string_bytes(dur));
			}
			if (st == DD_OK)
			{
				st = df_array_append(&buf, dd_string_bytes(df_cs(" ")));
			}
			if (st == DD_OK)
			{
				st = append_dfv_quoted_text(&buf, clip->text);
			}
			if (st == DD_OK)
			{
				st = df_array_append(&buf, dd_string_bytes(df_cs("\n")));
			}
			if (st != DD_OK)
			{
				df_array_free(&buf);
				return st;
			}
			continue;
		}

		st = df_array_append(&buf, dd_string_bytes(clip->stabilize ? df_cs("s ") : df_cs("c ")));
		if (st == DD_OK)
		{
			st = append_dfv_segment(&buf, clip);
		}
		if (st == DD_OK)
		{
			st = df_array_append(&buf, dd_string_bytes(df_cs(" ")));
		}
		if (st == DD_OK)
		{
			const dd_string p = dfv_path_text(clip->path, project_folder, dd_slice_u8_make(path_buf, sizeof path_buf));
			st = append_dfv_quoted_path(&buf, p);
		}

		if (st == DD_OK && clip->text.len > 0)
		{
			st = df_array_append(&buf, dd_string_bytes(df_cs(" ")));
			if (st == DD_OK)
			{
				st = append_dfv_quoted_text(&buf, clip->text);
			}
		}

		if (st == DD_OK && df_movie_clip_has_sound_file(clip))
		{
			st = df_array_append(&buf, dd_string_bytes(df_cs(" !")));
			if (st == DD_OK)
			{
				const dd_string sp = dfv_path_text(clip->sound_file, project_folder,
				                                   dd_slice_u8_make(path_buf, sizeof path_buf));
				st = append_dfv_quoted_path(&buf, sp);
			}
		}

		if (st == DD_OK)
		{
			st = df_array_append(&buf, dd_string_bytes(df_cs("\n")));
		}
		if (st != DD_OK)
		{
			df_array_free(&buf);
			return st;
		}
	}

	const dd_string copied = dd_arena_string(arena, dd_string_make(buf.p, buf.count));
	df_array_free(&buf);
	if (copied.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	*out = copied;
	return DD_OK;
}

/* ---- The document (df_movie_project) ------------------------------------------------------------------------- */

typedef struct df_movie_undo_entry
{
	df_array clips;    /* df_movie_clip */
	df_array selected; /* size_t */
	size_t current;
	size_t anchor;
	df_movie_kind kind;
} df_movie_undo_entry;

struct df_movie_project
{
	const dd_allocator* alloc;
	dd_arena text_arena;
	df_array clips; /* df_movie_clip */
	df_array undo;  /* df_movie_undo_entry */
	dd_string path;
	df_movie_kind kind;
	df_array selected; /* size_t */
	size_t current;
	size_t anchor;
	bool modified;
	uint64_t revision;
	uint64_t edit_revision;
	bool has_clean_depth;
	size_t clean_depth;
	df_movie_edit_group open_group;
	size_t open_index;
};

static void undo_entry_free(df_movie_undo_entry* e)
{
	df_array_free(&e->clips);
	df_array_free(&e->selected);
}

static dd_status internalize_clip(df_movie_project* self, df_movie_clip* clip)
{
	clip->path = df_intern(clip->path);
	clip->sound_file = df_intern(clip->sound_file);
	const dd_string bounded = df_bound_movie_text(clip->text);
	if (bounded.len > 0)
	{
		const dd_string stored = dd_arena_string(&self->text_arena, bounded);
		if (stored.p == NULL)
		{
			return DD_NO_MEMORY;
		}
		clip->text = stored;
	}
	else
	{
		clip->text = dd_string_make(NULL, 0);
	}
	return DD_OK;
}

static dd_status push_undo(df_movie_project* self)
{
	self->open_group = DF_MOVIE_EDIT_NONE;

	if (self->has_clean_depth && self->undo.count < self->clean_depth)
	{
		self->has_clean_depth = false;
	}

	df_movie_undo_entry entry;
	df_array_init(&entry.clips, sizeof(df_movie_clip));
	df_array_init(&entry.selected, sizeof(size_t));
	entry.current = self->current;
	entry.anchor = self->anchor;
	entry.kind = self->kind;

	if (df_array_copy(&entry.clips, &self->clips) != DD_OK || df_array_copy(&entry.selected, &self->selected) != DD_OK)
	{
		undo_entry_free(&entry);
		return DD_NO_MEMORY;
	}

	df_movie_undo_entry* slot = (df_movie_undo_entry*)df_array_push(&self->undo);
	if (slot == NULL)
	{
		undo_entry_free(&entry);
		return DD_NO_MEMORY;
	}
	*slot = entry;

	if (self->undo.count > DF_MOVIE_MAX_UNDO)
	{
		df_movie_undo_entry* oldest = (df_movie_undo_entry*)df_array_at(&self->undo, 0);
		undo_entry_free(oldest);
		df_array_remove(&self->undo, 0);

		if (self->has_clean_depth)
		{
			if (self->clean_depth == 0)
			{
				self->has_clean_depth = false;
			}
			else
			{
				--self->clean_depth;
			}
		}
	}

	self->modified = true;
	++self->revision;
	++self->edit_revision;
	return DD_OK;
}

static dd_status begin_edit(df_movie_project* self, df_movie_edit_group group)
{
	if (group != DF_MOVIE_EDIT_NONE && group == self->open_group && self->undo.count > 0)
	{
		self->modified = true;
		++self->revision;
		++self->edit_revision;
		return DD_OK;
	}

	const dd_status st = push_undo(self);
	if (st != DD_OK)
	{
		return st;
	}
	self->open_group = group;
	return DD_OK;
}

static bool clips_equal(const df_array* a, const df_array* b)
{
	if (a->count != b->count)
	{
		return false;
	}
	for (size_t i = 0; i < a->count; ++i)
	{
		if (!df_movie_clip_eq((const df_movie_clip*)df_array_at(a, i), (const df_movie_clip*)df_array_at(b, i)))
		{
			return false;
		}
	}
	return true;
}

static void settle_edit(df_movie_project* self)
{
	if (self->open_group == DF_MOVIE_EDIT_NONE || self->undo.count == 0)
	{
		return;
	}
	df_movie_undo_entry* back = (df_movie_undo_entry*)df_array_last(&self->undo);
	if (!clips_equal(&back->clips, &self->clips) || back->kind != self->kind)
	{
		return;
	}

	undo_entry_free(back);
	df_array_remove(&self->undo, self->undo.count - 1);
	self->open_group = DF_MOVIE_EDIT_NONE;
	self->modified = !self->has_clean_depth || self->clean_depth != self->undo.count;
}

static void mark_clean(df_movie_project* self)
{
	self->has_clean_depth = true;
	self->clean_depth = self->undo.count;
	self->modified = false;
	self->open_group = DF_MOVIE_EDIT_NONE;
}

static void select_only(df_movie_project* self, size_t index)
{
	if (self->clips.count == 0)
	{
		df_array_clear(&self->selected);
		self->current = 0;
		self->anchor = 0;
		return;
	}

	self->current = df_min_size(index, self->clips.count - 1);
	self->anchor = self->current;
	df_array_clear(&self->selected);
	size_t* slot = (size_t*)df_array_push(&self->selected);
	if (slot != NULL)
	{
		*slot = self->current;
	}
}

static int32_t compare_size(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const size_t x = *(const size_t*)a;
	const size_t y = *(const size_t*)b;
	return x < y ? -1 : (x > y ? 1 : 0);
}

static void project_init(df_movie_project* self, const dd_allocator* alloc)
{
	memset(self, 0, sizeof *self);
	self->alloc = alloc;
	dd_arena_init_growable(&self->text_arena, alloc, 64 * 1024);
	df_array_init(&self->clips, sizeof(df_movie_clip));
	df_array_init(&self->undo, sizeof(df_movie_undo_entry));
	df_array_init(&self->selected, sizeof(size_t));
	mark_clean(self);
}

dd_status df_movie_project_create(df_movie_project** out)
{
	LD_CHECK(out != NULL);
	const dd_allocator* alloc = df_alloc();
	df_movie_project* self = (df_movie_project*)alloc->alloc(alloc->ctx, sizeof(df_movie_project));
	if (self == NULL)
	{
		return DD_NO_MEMORY;
	}
	project_init(self, alloc);
	*out = self;
	return DD_OK;
}

static void project_clear_storage(df_movie_project* self)
{
	for (size_t i = 0; i < self->undo.count; ++i)
	{
		undo_entry_free((df_movie_undo_entry*)df_array_at(&self->undo, i));
	}
	df_array_free(&self->undo);
	df_array_free(&self->clips);
	df_array_free(&self->selected);
	dd_arena_free(&self->text_arena);
}

void df_movie_project_destroy(df_movie_project* self)
{
	if (self == NULL)
	{
		return;
	}
	project_clear_storage(self);
	const dd_allocator* alloc = self->alloc;
	alloc->free(alloc->ctx, self, sizeof(df_movie_project));
}

df_movie_clip_view df_movie_project_clips(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	df_movie_clip_view v = {(const df_movie_clip*)self->clips.p, self->clips.count};
	return v;
}

dd_string df_movie_project_path(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->path;
}

bool df_movie_project_is_modified(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->modified;
}

uint64_t df_movie_project_revision(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->revision;
}

uint64_t df_movie_project_edit_revision(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->edit_revision;
}

size_t df_movie_project_size(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->clips.count;
}

bool df_movie_project_is_empty(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->clips.count == 0;
}

bool df_movie_project_is_ready_to_render(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	if (self->clips.count == 0)
	{
		return false;
	}
	for (size_t i = 0; i < self->clips.count; ++i)
	{
		const df_movie_clip* clip = (const df_movie_clip*)df_array_at(&self->clips, i);
		if (df_movie_clip_has_sound_file(clip) && (!clip->sound_file_is_probed || clip->sound_file_is_missing))
		{
			return false;
		}
		if (clip->is_text)
		{
			if (df_movie_clip_duration(clip) <= 0.0)
			{
				return false;
			}
		}
		else if (!clip->is_probed || clip->is_missing || df_movie_clip_duration(clip) <= 0.0 ||
		         clip->extent.width <= 0 || clip->extent.height <= 0)
		{
			return false;
		}
	}
	return true;
}

size_t df_movie_project_current(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->current;
}

void df_movie_project_set_current(df_movie_project* self, size_t i)
{
	LD_CHECK(self != NULL);
	select_only(self, i);
}

const df_movie_clip* df_movie_project_current_clip(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->current < self->clips.count ? (const df_movie_clip*)df_array_at(&self->clips, self->current) : NULL;
}

df_view_size df_movie_project_selected(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	df_view_size v = {(const size_t*)self->selected.p, self->selected.count};
	return v;
}

bool df_movie_project_is_selected(const df_movie_project* self, size_t i)
{
	LD_CHECK(self != NULL);
	for (size_t k = 0; k < self->selected.count; ++k)
	{
		if (*(const size_t*)df_array_at(&self->selected, k) == i)
		{
			return true;
		}
	}
	return false;
}

dd_status df_movie_project_select(df_movie_project* self, size_t index, bool extend, bool toggle)
{
	LD_CHECK(self != NULL);
	if (index >= self->clips.count)
	{
		return DD_OK;
	}

	if (extend)
	{
		if (!toggle)
		{
			df_array_clear(&self->selected);
		}
		const size_t lo = df_min_size(self->anchor, index);
		const size_t hi = df_max_size(self->anchor, index);
		for (size_t i = lo; i <= hi; ++i)
		{
			if (!df_movie_project_is_selected(self, i))
			{
				size_t* slot = (size_t*)df_array_push(&self->selected);
				if (slot == NULL)
				{
					return DD_NO_MEMORY;
				}
				*slot = i;
			}
		}
		if (self->selected.count > 1)
		{
			const dd_status st = df_array_sort(&self->selected, compare_size, NULL);
			if (st != DD_OK)
			{
				return st;
			}
		}
	}
	else if (toggle)
	{
		size_t found = SIZE_MAX;
		for (size_t k = 0; k < self->selected.count; ++k)
		{
			if (*(const size_t*)df_array_at(&self->selected, k) == index)
			{
				found = k;
				break;
			}
		}
		if (found != SIZE_MAX)
		{
			if (self->selected.count > 1)
			{
				df_array_remove(&self->selected, found);
			}
		}
		else
		{
			size_t* slot = (size_t*)df_array_push(&self->selected);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = index;
			if (self->selected.count > 1)
			{
				const dd_status st = df_array_sort(&self->selected, compare_size, NULL);
				if (st != DD_OK)
				{
					return st;
				}
			}
		}
		self->anchor = index;
	}
	else
	{
		df_array_clear(&self->selected);
		size_t* slot = (size_t*)df_array_push(&self->selected);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = index;
		self->anchor = index;
	}

	self->current = index;
	return DD_OK;
}

void df_movie_project_focus(df_movie_project* self, size_t index)
{
	LD_CHECK(self != NULL);
	if (index < self->clips.count)
	{
		self->current = index;
	}
}

dd_status df_movie_project_select_all(df_movie_project* self)
{
	LD_CHECK(self != NULL);
	df_array_clear(&self->selected);
	for (size_t i = 0; i < self->clips.count; ++i)
	{
		size_t* slot = (size_t*)df_array_push(&self->selected);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = i;
	}
	if (self->current >= self->clips.count)
	{
		self->current = self->clips.count == 0 ? 0 : self->clips.count - 1;
	}
	return DD_OK;
}

dd_status df_movie_project_append(df_movie_project* self, const df_movie_clip* clip)
{
	return df_movie_project_insert(self, self->clips.count, clip);
}

dd_status df_movie_project_insert(df_movie_project* self, size_t at, const df_movie_clip* clip)
{
	LD_CHECK(self != NULL && clip != NULL);
	return df_movie_project_insert_many(self, at, (df_movie_clip_view){clip, 1});
}

dd_status df_movie_project_insert_many(df_movie_project* self, size_t at, df_movie_clip_view clips)
{
	LD_CHECK(self != NULL);
	if (clips.len == 0)
	{
		return DD_OK;
	}

	size_t total = 0;
	if (!dd_add_size(self->clips.count, clips.len, &total))
	{
		return DD_TOO_LARGE;
	}

	// Prepare the whole batch before recording an edit. The input may point into the current timeline.
	df_array batch;
	df_array_init(&batch, sizeof(df_movie_clip));
	dd_status st = df_array_reserve(&batch, clips.len);
	for (size_t i = 0; st == DD_OK && i < clips.len; ++i)
	{
		df_movie_clip* copy = (df_movie_clip*)df_array_push(&batch);
		*copy = clips.p[i];
		st = internalize_clip(self, copy);
	}
	if (st == DD_OK)
	{
		st = df_array_reserve(&self->clips, total);
	}
	if (st == DD_OK)
	{
		st = df_array_reserve(&self->selected, 1);
	}
	if (st == DD_OK)
	{
		st = push_undo(self);
	}
	if (st != DD_OK)
	{
		df_array_free(&batch);
		return st;
	}
	const size_t index = df_min_size(at, self->clips.count);
	df_movie_clip* dest = (df_movie_clip*)self->clips.p + index;
	memmove(dest + batch.count, dest, (self->clips.count - index) * sizeof *dest);
	memcpy(dest, batch.p, batch.count * sizeof *dest);
	self->clips.count = total;
	df_array_free(&batch);
	select_only(self, index);
	return DD_OK;
}

dd_status df_movie_project_remove(df_movie_project* self, size_t at)
{
	LD_CHECK(self != NULL);
	if (at >= self->clips.count)
	{
		return DD_OK;
	}
	const dd_status st = push_undo(self);
	if (st != DD_OK)
	{
		return st;
	}
	df_array_remove(&self->clips, at);
	select_only(self, self->current > at ? self->current - 1 : self->current);
	return DD_OK;
}

dd_status df_movie_project_move(df_movie_project* self, size_t from, size_t to)
{
	LD_CHECK(self != NULL);
	if (from >= self->clips.count || from == to)
	{
		return DD_OK;
	}
	const dd_status st = push_undo(self);
	if (st != DD_OK)
	{
		return st;
	}
	const df_movie_clip clip = *(const df_movie_clip*)df_array_at(&self->clips, from);
	df_array_remove(&self->clips, from);
	const size_t index = df_min_size(to, self->clips.count);
	df_movie_clip* slot = (df_movie_clip*)df_array_insert(&self->clips, index);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = clip;
	select_only(self, index);
	return DD_OK;
}

dd_status df_movie_project_move_selection(df_movie_project* self, size_t to)
{
	LD_CHECK(self != NULL);
	if (self->selected.count == 0 || self->clips.count == 0)
	{
		return DD_OK;
	}

	df_array moved;
	df_array rest;
	df_array_init(&moved, sizeof(df_movie_clip));
	df_array_init(&rest, sizeof(df_movie_clip));

	size_t insert_at = 0;
	size_t focus_offset = 0;

	for (size_t i = 0; i < self->clips.count; ++i)
	{
		const df_movie_clip* c = (const df_movie_clip*)df_array_at(&self->clips, i);
		if (df_movie_project_is_selected(self, i))
		{
			if (i == self->current)
			{
				focus_offset = moved.count;
			}
			df_movie_clip* slot = (df_movie_clip*)df_array_push(&moved);
			if (slot == NULL)
			{
				df_array_free(&moved);
				df_array_free(&rest);
				return DD_NO_MEMORY;
			}
			*slot = *c;
		}
		else
		{
			if (i < to)
			{
				++insert_at;
			}
			df_movie_clip* slot = (df_movie_clip*)df_array_push(&rest);
			if (slot == NULL)
			{
				df_array_free(&moved);
				df_array_free(&rest);
				return DD_NO_MEMORY;
			}
			*slot = *c;
		}
	}

	if (moved.count == 0)
	{
		df_array_free(&moved);
		df_array_free(&rest);
		return DD_OK;
	}

	insert_at = df_min_size(insert_at, rest.count);

	const size_t sel_front = *(const size_t*)df_array_at(&self->selected, 0);
	const size_t sel_back = *(const size_t*)df_array_last(&self->selected);
	if (sel_front == insert_at && sel_back - sel_front + 1 == self->selected.count)
	{
		df_array_free(&moved);
		df_array_free(&rest);
		return DD_OK;
	}

	const dd_status st = push_undo(self);
	if (st != DD_OK)
	{
		df_array_free(&moved);
		df_array_free(&rest);
		return st;
	}

	for (size_t i = 0; i < moved.count; ++i)
	{
		df_movie_clip* slot = (df_movie_clip*)df_array_insert(&rest, insert_at + i);
		if (slot == NULL)
		{
			df_array_free(&moved);
			df_array_free(&rest);
			return DD_NO_MEMORY;
		}
		*slot = *(const df_movie_clip*)df_array_at(&moved, i);
	}

	const size_t moved_count = moved.count;
	df_array_free(&moved);
	df_array_free(&self->clips);
	self->clips = rest;

	df_array_clear(&self->selected);
	for (size_t i = 0; i < self->clips.count && i < moved_count; ++i)
	{
		size_t* slot = (size_t*)df_array_push(&self->selected);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = insert_at + i;
	}

	self->current = insert_at + focus_offset;
	self->anchor = self->current;
	return DD_OK;
}

dd_status df_movie_project_remove_selection(df_movie_project* self)
{
	LD_CHECK(self != NULL);
	if (self->selected.count == 0 || self->clips.count == 0)
	{
		return DD_OK;
	}

	const dd_status st = push_undo(self);
	if (st != DD_OK)
	{
		return st;
	}

	const size_t first = *(const size_t*)df_array_at(&self->selected, 0);
	for (size_t k = self->selected.count; k-- > 0;)
	{
		const size_t idx = *(const size_t*)df_array_at(&self->selected, k);
		if (idx < self->clips.count)
		{
			df_array_remove(&self->clips, idx);
		}
	}

	select_only(self, first);
	return DD_OK;
}

dd_status df_movie_project_replace(df_movie_project* self, size_t at, const df_movie_clip* clip)
{
	LD_CHECK(self != NULL && clip != NULL);
	if (at >= self->clips.count || df_movie_clip_eq((const df_movie_clip*)df_array_at(&self->clips, at), clip))
	{
		return DD_OK;
	}

	df_movie_clip copy = *clip;
	dd_status st = internalize_clip(self, &copy);
	if (st != DD_OK)
	{
		return st;
	}
	st = push_undo(self);
	if (st != DD_OK)
	{
		return st;
	}
	*(df_movie_clip*)df_array_at(&self->clips, at) = copy;
	return DD_OK;
}

dd_status df_movie_project_replace_many(df_movie_project* self, df_movie_replacement_view replacements)
{
	LD_CHECK(self != NULL);
	if (replacements.len == 0 || replacements.p == NULL)
	{
		return DD_OK;
	}

	bool any_change = false;
	for (size_t i = 0; i < replacements.len; ++i)
	{
		const size_t idx = replacements.p[i].index;
		if (idx < self->clips.count &&
		    !df_movie_clip_eq((const df_movie_clip*)df_array_at(&self->clips, idx), &replacements.p[i].clip))
		{
			any_change = true;
			break;
		}
	}
	if (!any_change)
	{
		return DD_OK;
	}

	const dd_status st = push_undo(self);
	if (st != DD_OK)
	{
		return st;
	}

	for (size_t i = 0; i < replacements.len; ++i)
	{
		const size_t idx = replacements.p[i].index;
		if (idx < self->clips.count)
		{
			df_movie_clip copy = replacements.p[i].clip;
			if (internalize_clip(self, &copy) != DD_OK)
			{
				return DD_NO_MEMORY;
			}
			*(df_movie_clip*)df_array_at(&self->clips, idx) = copy;
		}
	}
	return DD_OK;
}

dd_status df_movie_project_replace_quietly(df_movie_project* self, size_t at, const df_movie_clip* clip)
{
	LD_CHECK(self != NULL && clip != NULL);
	if (at >= self->clips.count)
	{
		return DD_OK;
	}
	df_movie_clip copy = *clip;
	const dd_status st = internalize_clip(self, &copy);
	if (st != DD_OK)
	{
		return st;
	}
	*(df_movie_clip*)df_array_at(&self->clips, at) = copy;
	++self->revision;
	return DD_OK;
}

dd_status df_movie_project_text(df_movie_project* self, size_t at, dd_string words, df_movie_edit_group group)
{
	LD_CHECK(self != NULL);
	if (at >= self->clips.count)
	{
		return DD_OK;
	}

	const dd_string bounded = df_bound_movie_text(words);
	df_movie_clip* target = (df_movie_clip*)df_array_at(&self->clips, at);
	if (dd_string_eq(bounded, target->text))
	{
		return DD_OK;
	}

	if (group != DF_MOVIE_EDIT_NONE && group == self->open_group && at != self->open_index)
	{
		df_movie_project_end_edit_group(self);
	}

	dd_string stored = dd_string_make(NULL, 0);
	if (bounded.len > 0)
	{
		stored = dd_arena_string(&self->text_arena, bounded);
		if (stored.p == NULL)
		{
			return DD_NO_MEMORY;
		}
	}

	const dd_status st = begin_edit(self, group);
	if (st != DD_OK)
	{
		return st;
	}
	self->open_index = at;
	target->text = stored;
	settle_edit(self);
	return DD_OK;
}

df_movie_kind df_movie_project_kind(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->kind;
}

dd_status df_movie_project_set_kind(df_movie_project* self, df_movie_kind kind)
{
	LD_CHECK(self != NULL);
	if (kind == self->kind)
	{
		return DD_OK;
	}
	const dd_status st = push_undo(self);
	if (st != DD_OK)
	{
		return st;
	}
	self->kind = kind;
	return DD_OK;
}

dd_status df_movie_project_trim(df_movie_project* self, size_t at, double start, double end, df_movie_edit_group group)
{
	LD_CHECK(self != NULL);
	if (at >= self->clips.count)
	{
		return DD_OK;
	}

	df_movie_clip* existing = (df_movie_clip*)df_array_at(&self->clips, at);
	df_movie_clip c = *existing;

	if (c.is_photo || c.is_text)
	{
		c.start = 0.0;
		c.end = bound_hold(end - start, df_movie_clip_duration(&c));
	}
	else
	{
		const double limit = c.source_duration > 0.0 ? c.source_duration : end;
		c.start = df_clamp_f64(start, 0.0, limit);
		c.end = df_clamp_f64(end, c.start, limit);
	}

	if (df_movie_clip_eq(&c, existing))
	{
		return DD_OK;
	}

	if (group != DF_MOVIE_EDIT_NONE && group == self->open_group && at != self->open_index)
	{
		df_movie_project_end_edit_group(self);
	}

	const dd_status st = begin_edit(self, group);
	if (st != DD_OK)
	{
		return st;
	}
	self->open_index = at;
	*existing = c;
	settle_edit(self);
	return DD_OK;
}

void df_movie_project_end_edit_group(df_movie_project* self)
{
	LD_CHECK(self != NULL);
	self->open_group = DF_MOVIE_EDIT_NONE;
}

dd_status df_movie_project_reset(df_movie_project* self, df_movie_clip_view clips, dd_string path, df_movie_kind kind)
{
	LD_CHECK(self != NULL);
	df_movie_project next;
	project_init(&next, self->alloc);
	dd_status st = df_array_reserve(&next.clips, clips.len);
	if (st == DD_OK && clips.len > 0)
	{
		st = df_array_reserve(&next.selected, 1);
	}
	for (size_t i = 0; st == DD_OK && i < clips.len; ++i)
	{
		df_movie_clip* slot = (df_movie_clip*)df_array_push(&next.clips);
		*slot = clips.p[i];
		st = internalize_clip(&next, slot);
	}
	if (st != DD_OK)
	{
		project_clear_storage(&next);
		return st;
	}
	next.path = df_intern(path);
	next.kind = kind;
	next.revision = self->revision + 1;
	next.edit_revision = self->edit_revision + 1;
	select_only(&next, 0);
	project_clear_storage(self);
	*self = next;
	return DD_OK;
}

void df_movie_project_mark_saved(df_movie_project* self, dd_string path, uint64_t edit_revision)
{
	LD_CHECK(self != NULL);
	self->path = df_intern(path);

	if (self->edit_revision == edit_revision)
	{
		mark_clean(self);
	}
	else
	{
		self->has_clean_depth = false;
		self->modified = true;
		self->open_group = DF_MOVIE_EDIT_NONE;
	}
}

void df_movie_project_mark_seeded(df_movie_project* self)
{
	LD_CHECK(self != NULL);
	for (size_t i = 0; i < self->undo.count; ++i)
	{
		undo_entry_free((df_movie_undo_entry*)df_array_at(&self->undo, i));
	}
	df_array_clear(&self->undo);
	mark_clean(self);
}

bool df_movie_project_can_undo(const df_movie_project* self)
{
	LD_CHECK(self != NULL);
	return self->undo.count > 0;
}

dd_status df_movie_project_undo(df_movie_project* self)
{
	LD_CHECK(self != NULL);
	if (self->undo.count == 0)
	{
		return DD_OK;
	}

	self->open_group = DF_MOVIE_EDIT_NONE;

	df_movie_undo_entry* back = (df_movie_undo_entry*)df_array_last(&self->undo);
	df_movie_undo_entry entry = *back;
	df_array_remove(&self->undo, self->undo.count - 1);

	df_array_free(&self->clips);
	df_array_free(&self->selected);
	self->clips = entry.clips;
	self->selected = entry.selected;
	self->current = entry.current;
	self->anchor = entry.anchor;
	self->kind = entry.kind;
	self->modified = !self->has_clean_depth || self->clean_depth != self->undo.count;
	++self->revision;
	++self->edit_revision;

	for (size_t k = self->selected.count; k-- > 0;)
	{
		const size_t idx = *(const size_t*)df_array_at(&self->selected, k);
		if (idx >= self->clips.count)
		{
			df_array_remove(&self->selected, k);
		}
	}

	if (self->selected.count == 0 && self->clips.count > 0)
	{
		select_only(self, df_min_size(self->current, self->clips.count - 1));
	}
	if (self->current >= self->clips.count)
	{
		self->current = self->clips.count == 0 ? 0 : self->clips.count - 1;
	}
	return DD_OK;
}

dd_status df_movie_project_timing(const df_movie_project* self, df_movie_timing* out)
{
	return df_calc_movie_timing(df_movie_project_clips(self), self->kind, out);
}

df_movie_frame df_movie_project_frame(const df_movie_project* self, double time)
{
	df_movie_timing timing;
	if (df_movie_project_timing(self, &timing) != DD_OK)
	{
		return empty_movie_frame();
	}
	const df_movie_frame f = df_calc_movie_frame_with_timing(df_movie_project_clips(self), &timing, time);
	df_movie_timing_free(&timing);
	return f;
}

df_movie_output df_movie_project_output(const df_movie_project* self)
{
	return df_derive_movie_output(df_movie_project_clips(self), self->kind);
}

df_movie_entry df_decide_movie_entry(const df_movie_project* project, dd_view_string selection,
                                     dd_view_string built_from)
{
	LD_CHECK(project != NULL);
	if (df_movie_project_is_empty(project) && !df_movie_project_is_modified(project) &&
	    df_movie_project_path(project).len == 0)
	{
		return DF_MOVIE_ENTRY_SEED;
	}

	bool same = (selection.len == built_from.len);
	if (same)
	{
		for (size_t i = 0; i < selection.len; ++i)
		{
			if (!dd_string_eq(selection.p[i], built_from.p[i]))
			{
				same = false;
				break;
			}
		}
	}

	if (selection.len == 0 || same)
	{
		return DF_MOVIE_ENTRY_RESUME;
	}

	if (df_movie_project_is_modified(project))
	{
		return DF_MOVIE_ENTRY_RESUME;
	}

	return DF_MOVIE_ENTRY_SEED;
}
