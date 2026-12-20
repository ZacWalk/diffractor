// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Movie document. An ordered list of items - clips of photos, videos and audio files shown as
// Diffractor plays them, and text screens on black - the captions and sound files clips carry, when each
// item, caption and sound plays, the derived output geometry, the .dfv project file it is saved as, and
// what entering Movie does with the timeline it holds. docs/movie.md owns the behaviour; nothing here
// decodes, encodes, draws or touches the UI.

#ifndef DF_MODEL_MOVIE_H
#define DF_MODEL_MOVIE_H

#include "df_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct df_file_type df_file_type;

/* Every pair of neighbouring items crossfades for this long, and the movie fades in from black and out
   to black over the same. One length for all of it, so a movie has no transition settings to learn. */
static const double DF_MOVIE_CROSSFADE_SECONDS = 1.0;

/* How long a photo is held when it is added, and how long a new text screen shows. */
static const double DF_MOVIE_PHOTO_SECONDS = 4.0;
static const double DF_MOVIE_SCREEN_SECONDS = 5.0;

/* The bounds any document holds a photo's or a text screen's length to: the panel cannot set one
   outside them, and a project file is untrusted input. */
static const double DF_MOVIE_MIN_HOLD_SECONDS = 0.1;
static const double DF_MOVIE_MAX_HOLD_SECONDS = 60.0;

enum
{
	/* A text screen or a caption is a few words, not a document. Longer text from a file is cut here, at a
	   character's start. */
	DF_MOVIE_MAX_TEXT_BYTES = 2000,

	/* Ceilings the derivation clamps to. A movie is HD at most: 1920 x 1080, or 1080 x 1920 standing up. */
	DF_MOVIE_MAX_LONG_SIDE = 1920,
	DF_MOVIE_MAX_SHORT_SIDE = 1080,

	DF_MOVIE_MAX_FRAME_RATE = 30,
	DF_MOVIE_DEFAULT_FRAME_RATE = 30,

	DF_MOVIE_AUDIO_EXTENT_CX = 1920,
	DF_MOVIE_AUDIO_EXTENT_CY = 1080,
	DF_MOVIE_AUDIO_FRAME_RATE = 30,

	DF_MOVIE_SHORT_EXTENT_CX = 1080,
	DF_MOVIE_SHORT_EXTENT_CY = 1920,
	DF_MOVIE_SHORT_STILL_FRAME_RATE = 30,

	DF_MOVIE_MIN_BITRATE = 1000000,
	DF_MOVIE_MAX_BITRATE = 60000000,

	DF_MOVIE_FRAME_RATE_COUNT = 3,
	DF_MOVIE_SHORT_FRAME_RATE_COUNT = 5,

	/* Deep enough that an accidental multi-select delete is recoverable, bounded because each entry
	   is a copy of the whole item list. */
	DF_MOVIE_MAX_UNDO = 64
};

/* How long a caption takes to appear and to go. A shorter caption fades over a third of its length. */
static const double DF_MOVIE_TEXT_FADE_SECONDS = 0.5;

/* A caption shows for as long as it takes to read: a moment to notice it, then fifteen characters a
   second, never less than three seconds nor more than twelve. */
static const double DF_MOVIE_CAPTION_NOTICE_SECONDS = 2.0;
static const double DF_MOVIE_CAPTION_CHARACTERS_PER_SECOND = 15.0;
static const double DF_MOVIE_CAPTION_MIN_SECONDS = 3.0;
static const double DF_MOVIE_CAPTION_MAX_SECONDS = 12.0;

/* A clip's sound at or under this level, as the root mean square of full scale, where a crossfade brings
   it in is nearly silent: about -40 dBFS, below a quiet room on most cameras. */
static const double DF_MOVIE_QUIET_LEVEL = 0.01;
/* A sound carried through a crossfade lets go over this last moment rather than stopping dead, which clicks. */
static const double DF_MOVIE_SOUND_RELEASE_SECONDS = 0.05;

/* YouTube takes a vertical video of three minutes or less as a Short. A Short ends this far inside that, so the
   encoder's rounding of the last frame and its sound's priming cannot carry it over. */
static const double DF_MOVIE_SHORT_MAX_SECONDS = 179.5;
static const double DF_MOVIE_SHORT_BOTTOM_RESERVE = 0.2;
static const double DF_MOVIE_SHORT_SIDE_RESERVE = 0.12;

static const double DF_MOVIE_BITS_PER_PIXEL = 0.10;

/* A day of video at the highest rate the output can take. */
static const int64_t DF_MOVIE_MAX_FRAMES = INT64_C(24) * 60 * 60 * DF_MOVIE_MAX_FRAME_RATE;
static const double DF_MOVIE_MAX_CLIP_SECONDS = (double)(INT64_C(24) * 60 * 60 * DF_MOVIE_MAX_FRAME_RATE) /
                                                DF_MOVIE_MAX_FRAME_RATE;

static const int32_t DF_MOVIE_FRAME_RATES[DF_MOVIE_FRAME_RATE_COUNT] = {30, 25, 24};
static const int32_t DF_MOVIE_SHORT_FRAME_RATES[DF_MOVIE_SHORT_FRAME_RATE_COUNT] = {60, 50, 30, 25, 24};

double df_movie_caption_seconds(dd_string text);

/* Returns a prefix of text held to DF_MOVIE_MAX_TEXT_BYTES, cut at a UTF-8 character boundary. View into text. */
dd_string df_bound_movie_text(dd_string text);

/* Whether interleaved 16-bit samples are nearly silent. No samples at all are: a video with no sound
   track decodes to none. */
bool df_movie_sound_is_quiet(dd_view_i16 samples);

/* One item in the timeline. Plain fixed record: path and sound_file are interned; text is a view into
   the owning project's or load result's arena (or the caller's buffer before insertion). */
typedef struct df_movie_clip
{
	dd_string path;
	bool is_text;
	bool is_photo;
	bool is_audio;
	bool stabilize;
	bool is_missing;
	bool is_probed;
	double source_duration;
	double start;
	double end;
	ld_size extent;
	double frame_rate;
	int32_t song;
	int32_t songs;
	dd_string text;
	dd_string sound_file;
	bool sound_file_is_probed;
	bool sound_file_is_missing;
	double sound_file_duration;
	double sound_checked_at;
	bool sound_is_quiet;
	double loop_end;
} df_movie_clip;

typedef struct df_movie_clip_view
{
	const df_movie_clip* p;
	size_t len;
} df_movie_clip_view;

static inline double df_movie_clip_duration(const df_movie_clip* clip)
{
	const double d = clip->end - clip->start;
	return d > 0.0 ? d : 0.0;
}

static inline bool df_movie_clip_is_lost(const df_movie_clip* clip)
{
	return clip->is_probed && clip->is_missing;
}

static inline bool df_movie_clip_is_trimmed(const df_movie_clip* clip)
{
	return !clip->is_photo && !clip->is_text &&
	       (clip->start > 0.0001 || (clip->source_duration > 0.0 && clip->end < clip->source_duration - 0.0001));
}

static inline bool df_movie_clip_has_sound_file(const df_movie_clip* clip)
{
	return clip->sound_file.len > 0;
}

static inline bool df_movie_clip_is_sound_file_lost(const df_movie_clip* clip)
{
	return df_movie_clip_has_sound_file(clip) && clip->sound_file_is_probed && clip->sound_file_is_missing;
}

static inline bool df_movie_clip_has_no_sound(const df_movie_clip* clip)
{
	if (df_movie_clip_is_lost(clip) || df_movie_clip_is_sound_file_lost(clip) ||
	    (clip->sound_is_quiet && clip->sound_checked_at == clip->start))
	{
		return true;
	}
	return !df_movie_clip_has_sound_file(clip) && (clip->is_text || clip->is_photo);
}

bool df_movie_clip_eq(const df_movie_clip* a, const df_movie_clip* b);

/* Where an item's sound comes from, and the part of that file heard while the item shows. */
typedef struct df_movie_sound
{
	dd_string path;
	int32_t song;
	double start;
	double end;
} df_movie_sound;

static inline bool df_movie_sound_is_empty(const df_movie_sound* s)
{
	return s->path.len == 0 || s->end <= s->start;
}

df_movie_sound df_movie_clip_sound(const df_movie_clip* clip);

/* Everything the render is told, all of it derived. */
typedef struct df_movie_output
{
	ld_size extent;
	int32_t frame_rate;
	int32_t video_bitrate;
	int32_t audio_bitrate;
	int32_t sample_rate;
	int32_t channels;
} df_movie_output;

bool df_movie_output_eq(const df_movie_output* a, const df_movie_output* b);

typedef enum df_movie_kind
{
	DF_MOVIE_KIND_MOVIE = 0,
	DF_MOVIE_KIND_YOUTUBE_SHORT = 1,
} df_movie_kind;

double df_movie_source_frame_rate(double declared, double average);
bool df_is_movie_source(const df_file_type* type);

df_movie_output df_derive_movie_output(df_movie_clip_view clips, df_movie_kind kind);

double df_movie_overlap(const df_movie_clip* left, const df_movie_clip* right);

typedef struct df_movie_text_span
{
	int32_t index;
	double start;
	double end;
} df_movie_text_span;

static inline bool df_movie_text_span_is_shown(const df_movie_text_span* span)
{
	return span->end > span->start;
}

typedef struct df_movie_timing
{
	df_array starts; /* double */
	double duration;
	df_array captions; /* df_movie_text_span */
	bool fades;
	bool cut;
	double whole;
} df_movie_timing;

void df_movie_timing_init(df_movie_timing* self);
void df_movie_timing_free(df_movie_timing* self);

dd_status df_calc_movie_timing(df_movie_clip_view clips, df_movie_kind kind, df_movie_timing* out);
bool df_movie_loops_seamlessly(df_movie_clip_view clips, df_movie_kind kind);

typedef struct df_movie_frame_source
{
	int32_t index;
	double source_time;
	double sound_time;
	double weight;
	double sound;
} df_movie_frame_source;

typedef enum df_movie_text_kind
{
	DF_MOVIE_TEXT_NONE = 0,
	DF_MOVIE_TEXT_SCREEN = 1,
	DF_MOVIE_TEXT_CAPTION = 2,
} df_movie_text_kind;

typedef struct df_movie_frame_text
{
	int32_t index;
	double opacity;
} df_movie_frame_text;

static inline bool df_movie_frame_text_is_shown(const df_movie_frame_text* t)
{
	return t->index >= 0 && t->opacity > 0.0;
}

typedef struct df_movie_frame
{
	df_movie_frame_source a;
	df_movie_frame_source b;
	df_movie_frame_text caption;
	double fade_to_black;
} df_movie_frame;

static inline bool df_movie_frame_is_empty(const df_movie_frame* f)
{
	return f->a.index < 0;
}

df_movie_frame df_calc_movie_frame(df_movie_clip_view clips, double time);
df_movie_frame df_calc_movie_frame_with_timing(df_movie_clip_view clips, const df_movie_timing* timing, double time);
double df_movie_sound_level(const df_movie_frame* frame, int32_t index);

df_movie_clip df_make_movie_clip(dd_string path);
df_movie_clip df_make_movie_text(dd_string text, double seconds);

bool df_movie_output_names_a_clip(df_movie_clip_view clips, dd_string output);

/* ---- The project file (.dfv) --------------------------------------------------------------------------------- */

typedef enum df_movie_load_status
{
	DF_MOVIE_LOAD_OK = 0,
	DF_MOVIE_LOAD_UNREADABLE = 1,
} df_movie_load_status;

typedef struct df_movie_load_problem
{
	int32_t line;
	dd_string reason; /* in df_movie_load_result.arena */
} df_movie_load_problem;

typedef struct df_movie_load_result
{
	df_movie_load_status status;
	df_array clips;    /* df_movie_clip */
	df_array problems; /* df_movie_load_problem */
	df_movie_kind kind;
	dd_arena arena; /* owns problem reasons and clip text */
} df_movie_load_result;

void df_movie_load_result_init(df_movie_load_result* self);
void df_movie_load_result_free(df_movie_load_result* self);

/* Writes .dfv text into arena and sets *out to a view of it. */
dd_status df_write_dfv(df_movie_clip_view clips, dd_string project_folder, df_movie_kind kind, dd_arena* arena,
                       dd_string* out);

/* Reads .dfv text into *out. Caller frees *out with df_movie_load_result_free. */
dd_status df_read_dfv(dd_string text, dd_string project_folder, df_movie_load_result* out);

/* ---- The document (df_movie_project) ------------------------------------------------------------------------- */

typedef enum df_movie_edit_group
{
	DF_MOVIE_EDIT_NONE = 0,
	DF_MOVIE_EDIT_HOLD = 1,
	DF_MOVIE_EDIT_TEXT = 2,
} df_movie_edit_group;

typedef struct df_movie_replacement
{
	size_t index;
	df_movie_clip clip;
} df_movie_replacement;

typedef struct df_movie_replacement_view
{
	const df_movie_replacement* p;
	size_t len;
} df_movie_replacement_view;

/* UI-thread-owned timeline document. Clips live in a df_array of fixed records and text lives in an
   arena it owns; freed whole by df_movie_project_destroy. */
typedef struct df_movie_project df_movie_project;

dd_status df_movie_project_create(df_movie_project** out);
void df_movie_project_destroy(df_movie_project* self);

df_movie_clip_view df_movie_project_clips(const df_movie_project* self);
dd_string df_movie_project_path(const df_movie_project* self);
bool df_movie_project_is_modified(const df_movie_project* self);
uint64_t df_movie_project_revision(const df_movie_project* self);
uint64_t df_movie_project_edit_revision(const df_movie_project* self);
size_t df_movie_project_size(const df_movie_project* self);
bool df_movie_project_is_empty(const df_movie_project* self);
bool df_movie_project_is_ready_to_render(const df_movie_project* self);

size_t df_movie_project_current(const df_movie_project* self);
void df_movie_project_set_current(df_movie_project* self, size_t i);
const df_movie_clip* df_movie_project_current_clip(const df_movie_project* self);

df_view_size df_movie_project_selected(const df_movie_project* self);
bool df_movie_project_is_selected(const df_movie_project* self, size_t i);
dd_status df_movie_project_select(df_movie_project* self, size_t index, bool extend, bool toggle);
void df_movie_project_focus(df_movie_project* self, size_t index);
dd_status df_movie_project_select_all(df_movie_project* self);

dd_status df_movie_project_append(df_movie_project* self, const df_movie_clip* clip);
dd_status df_movie_project_insert(df_movie_project* self, size_t at, const df_movie_clip* clip);
dd_status df_movie_project_insert_many(df_movie_project* self, size_t at, df_movie_clip_view clips);
dd_status df_movie_project_remove(df_movie_project* self, size_t at);
dd_status df_movie_project_move(df_movie_project* self, size_t from, size_t to);
dd_status df_movie_project_move_selection(df_movie_project* self, size_t to);
dd_status df_movie_project_remove_selection(df_movie_project* self);
dd_status df_movie_project_replace(df_movie_project* self, size_t at, const df_movie_clip* clip);
dd_status df_movie_project_replace_many(df_movie_project* self, df_movie_replacement_view replacements);
dd_status df_movie_project_replace_quietly(df_movie_project* self, size_t at, const df_movie_clip* clip);

dd_status df_movie_project_text(df_movie_project* self, size_t at, dd_string words, df_movie_edit_group group);
df_movie_kind df_movie_project_kind(const df_movie_project* self);
dd_status df_movie_project_set_kind(df_movie_project* self, df_movie_kind kind);
dd_status df_movie_project_trim(df_movie_project* self, size_t at, double start, double end, df_movie_edit_group group);
void df_movie_project_end_edit_group(df_movie_project* self);

dd_status df_movie_project_reset(df_movie_project* self, df_movie_clip_view clips, dd_string path, df_movie_kind kind);
void df_movie_project_mark_saved(df_movie_project* self, dd_string path, uint64_t edit_revision);
void df_movie_project_mark_seeded(df_movie_project* self);

bool df_movie_project_can_undo(const df_movie_project* self);
dd_status df_movie_project_undo(df_movie_project* self);

dd_status df_movie_project_timing(const df_movie_project* self, df_movie_timing* out);
df_movie_frame df_movie_project_frame(const df_movie_project* self, double time);
df_movie_output df_movie_project_output(const df_movie_project* self);

typedef enum df_movie_entry
{
	DF_MOVIE_ENTRY_RESUME = 0,
	DF_MOVIE_ENTRY_SEED = 1,
} df_movie_entry;

df_movie_entry df_decide_movie_entry(const df_movie_project* project, dd_view_string selection,
                                     dd_view_string built_from);

#ifdef __cplusplus
}
#endif

#endif
