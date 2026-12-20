// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Subtitles. What a subtitle track holds - text with the subset of ASS styling a player draws, or
// pictures on the video's canvas - which track a video shows, from its own streams and the sidecars beside
// it, and the events a playing session keeps. Events are rasterised off the UI thread into bitmaps laid out
// for the picture as it is drawn - turned, for a video shown turned - which the video control draws scaled
// to the picture. FFmpeg decodes them, in av_format.c; nothing here touches a file or the UI thread's
// drawing.

#ifndef DF_AV_SUBTITLE_H
#define DF_AV_SUBTITLE_H

#include "df_base.h"
#include "libdesktop/sys/sync.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* A style from an ASS script's [V4+ Styles], with the fields a player is asked to honour. Sizes and margins
   are in the script's own pixels; colours are 0xAABBGGRR with straight alpha. */
typedef struct df_subtitle_style
{
	dd_string name; /* interned */
	dd_string font; /* interned */
	double size;
	uint32_t primary;
	uint32_t outline_color;
	double outline;
	bool bold;
	bool italic;
	/* As a numeric keypad lays them out: 1 to 3 along the bottom, 4 to 6 the middle, 7 to 9 the top. */
	int32_t alignment;
	int32_t margin_l;
	int32_t margin_r;
	int32_t margin_v;
} df_subtitle_style;

df_subtitle_style df_subtitle_style_default(void);

/* An ASS script's header: the canvas its positions and sizes are in, and its styles. FFmpeg gives every text
   subtitle decoder one, so SRT and WebVTT read through the same styles as ASS does. */
typedef struct df_subtitle_script
{
	int32_t play_res_x;
	int32_t play_res_y;
	df_array styles; /* df_subtitle_style */
} df_subtitle_script;

void df_subtitle_script_init(df_subtitle_script* script);
void df_subtitle_script_free(df_subtitle_script* script);
dd_status df_subtitle_script_copy(df_subtitle_script* dst, const df_subtitle_script* src);

/* The named style, or the first, or a default one: a dialogue line naming a missing style still shows. */
df_subtitle_style df_subtitle_script_style(const df_subtitle_script* script, dd_string name);

void df_parse_ass_header(dd_string header, df_subtitle_script* out);

/* The fields FFmpeg gives an ASS rectangle: "ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text". */
typedef struct df_ass_event_fields
{
	dd_string style;
	dd_string text;
	int32_t margin_l;
	int32_t margin_r;
	int32_t margin_v;
} df_ass_event_fields;

df_ass_event_fields df_split_ass_event(dd_string ass);

typedef struct df_subtitle_run
{
	dd_string text; /* interned */
	uint32_t color;
	bool bold;
	bool italic;
} df_subtitle_run;

/* One line of dialogue, as runs styled by the overrides it carries and the style it names: bold, italic,
   colour, alignment and position. Other overrides are dropped, and so is drawing-mode text. */
typedef struct df_subtitle_text
{
	df_array runs;  /* df_subtitle_run */
	dd_string font; /* interned */
	double size;
	double outline;
	uint32_t outline_color;
	int32_t alignment;
	int32_t margin_l;
	int32_t margin_r;
	int32_t margin_v;
	bool has_position;
	df_pointd position; /* \pos(x,y), in the script's pixels */
} df_subtitle_text;

void df_subtitle_text_init(df_subtitle_text* text);
void df_subtitle_text_free(df_subtitle_text* text);
dd_status df_subtitle_text_copy(df_subtitle_text* dst, const df_subtitle_text* src);
dd_string df_subtitle_text_plain(const df_subtitle_text* text, dd_slice_u8 out);
void df_parse_ass_dialogue(dd_string text, const df_subtitle_style* style, df_subtitle_text* out);

/* A picture subtitle as decoded - Blu-ray PGS, DVD VobSub, DVB - kept as palette indices, a quarter of the
   size the bitmap it becomes takes, until it is near enough to be shown. */
typedef struct df_subtitle_image
{
	ld_rect rect;
	df_array indices; /* uint8_t */
	df_array palette; /* uint32_t, 0xAARRGGBB */
} df_subtitle_image;

void df_subtitle_image_init(df_subtitle_image* image);
void df_subtitle_image_free(df_subtitle_image* image);
dd_status df_subtitle_image_copy(df_subtitle_image* dst, const df_subtitle_image* src);

/* Converts image's palette-indexed pixels to a BGRA8 df_image (refs 1). Caller must release. */
df_image* df_subtitle_image_surface(const df_subtitle_image* image);

/* A rasterised subtitle, placed on the canvas: the video's pixels. */
typedef struct df_subtitle_bitmap
{
	const df_image* surface; /* retained */
	df_rectd bounds;
} df_subtitle_bitmap;

void df_subtitle_bitmap_free(df_subtitle_bitmap* bitmap);

/* One subtitle on the presentation timeline. */
typedef struct df_subtitle_event
{
	double start;
	double end;
	/* The seek generation an embedded event was decoded in; a seek drops the older ones, as it drops
	   frames. Zero for a sidecar's events, which are read whole and kept for the session. */
	int32_t gen;
	uint64_t id;
	/* A forced subtitle translates foreign speech in a film otherwise in the viewer's language, and shows
	   even when subtitles are off. */
	bool forced;
	/* The coordinate space its positions are in: the script's canvas for an image subtitle, the video's
	   pixels for everything once placed. */
	ld_size canvas;
	bool has_text;
	df_subtitle_text text;
	df_array images;  /* df_subtitle_image */
	df_array bitmaps; /* df_subtitle_bitmap */
} df_subtitle_event;

void df_subtitle_event_init(df_subtitle_event* event);
void df_subtitle_event_free(df_subtitle_event* event);

/* Rasterises a text event into one bitmap per block, placed as its alignment, margins and position say on a
   video of video pixels. out_bitmaps must be initialized with stride sizeof(df_subtitle_bitmap). */
void df_render_subtitle_text(const df_subtitle_text* text, const df_subtitle_script* script, ld_size video,
                             df_array* out_bitmaps);

/* Converts an image event's pictures from its own canvas to the video's pixels.
   images is a df_array of df_subtitle_image; out_bitmaps is a df_array of df_subtitle_bitmap. */
void df_render_subtitle_images(const df_array* images, ld_size canvas, ld_size video, df_array* out_bitmaps);

/* Where a block of width x height lands on the video for an alignment, margins and an optional position, in
   the script's pixels scaled to the video's. */
df_rectd df_place_subtitle(ld_size video, ld_size script_canvas, df_sized block, int32_t alignment, int32_t margin_l,
                           int32_t margin_r, int32_t margin_v, bool has_position, df_pointd position);

/* One bitmap on show and where it lands in the view. */
typedef struct df_subtitle_placement
{
	const df_subtitle_bitmap* bitmap;
	ld_rect bounds;
} df_subtitle_placement;

/* Where the bitmaps on show land in the view. shown is a df_array of df_subtitle_event; out_placements is a
   df_array of df_subtitle_placement. */
void df_place_subtitles_on_picture(const df_array* shown, ld_size video, ld_rect picture, int32_t clear_above,
                                   double raise, int32_t gap, df_array* out_placements);

/* Every subtitle event a session holds. Written by the read thread as packets decode, or all at once from a
   sidecar when the session opens; read by the UI thread, which takes only finished bitmaps. */
typedef struct df_subtitle_events
{
	sys_mutex mutex;
	df_array events; /* df_subtitle_event */
	df_subtitle_script script;
	ld_size video;
	uint64_t next_id;
} df_subtitle_events;

void df_subtitle_events_init(df_subtitle_events* se);
void df_subtitle_events_free(df_subtitle_events* se);
void df_subtitle_events_reset(df_subtitle_events* se, const df_subtitle_script* script, ld_size video);
/* Takes ownership of e's arrays/bitmaps (caller must not free e after). */
void df_subtitle_events_add(df_subtitle_events* se, df_subtitle_event* e);
/* Takes ownership of events' elements and clears events. */
void df_subtitle_events_add_all(df_subtitle_events* se, df_array* events);
void df_subtitle_events_set_layout(df_subtitle_events* se, ld_size video);
ld_size df_subtitle_events_layout(df_subtitle_events* se);
void df_subtitle_events_drop_older_than(df_subtitle_events* se, int32_t gen);
void df_subtitle_events_end_open(df_subtitle_events* se, double t);
void df_subtitle_events_prepare(df_subtitle_events* se, double pos);
/* Appends matching df_subtitle_event copies (with retained bitmap surfaces) into out_shown (df_array of
   df_subtitle_event). Caller must free each event in out_shown with df_subtitle_event_free. */
void df_subtitle_events_at(df_subtitle_events* se, double pos, int32_t gen, bool forced_only, df_array* out_shown);
uint64_t df_subtitle_events_shown_key(df_subtitle_events* se, double pos, int32_t gen, bool forced_only);
size_t df_subtitle_events_size(df_subtitle_events* se);

uint64_t df_subtitle_shown_key(const df_array* shown);
void df_end_replaced_pictures(df_array* events);

typedef enum df_subtitle_mode
{
	DF_SUBTITLE_MODE_OFF = 0,
	DF_SUBTITLE_MODE_ALWAYS = 1,
	DF_SUBTITLE_MODE_FOREIGN = 2
} df_subtitle_mode;

typedef struct df_subtitle_choice
{
	int32_t stream;    /* -1: none */
	dd_string sidecar; /* interned */
} df_subtitle_choice;

static inline df_subtitle_choice df_subtitle_choice_none(void)
{
	df_subtitle_choice c;
	c.stream = -1;
	c.sidecar = df_string_empty();
	return c;
}

static inline bool df_subtitle_choice_is_none(const df_subtitle_choice* c)
{
	return c == NULL || (c->stream < 0 && c->sidecar.len == 0);
}

static inline bool df_subtitle_choice_equal(const df_subtitle_choice* a, const df_subtitle_choice* b)
{
	return a->stream == b->stream && dd_string_eq(a->sidecar, b->sidecar);
}

typedef struct df_subtitle_offer
{
	df_subtitle_choice choice;
	dd_string language; /* interned */
	dd_string title;    /* interned */
	bool forced;
} df_subtitle_offer;

typedef struct df_sidecar_subtitle_name
{
	dd_string language; /* view into sidecar_name */
	bool forced;
} df_sidecar_subtitle_name;

df_sidecar_subtitle_name df_read_sidecar_subtitle_name(dd_string sidecar_name, dd_string video_name);
bool df_same_language(dd_string a, dd_string b);
bool df_is_language_word(dd_string word);

/* offers is a df_array of df_subtitle_offer. */
df_subtitle_choice df_choose_subtitles(const df_array* offers, df_subtitle_mode mode, dd_string preferred_language,
                                       dd_string audio_language);

typedef struct df_subtitle_request
{
	bool has_chosen;
	df_subtitle_choice chosen;
	df_array sidecars; /* df_subtitle_offer */
	df_subtitle_mode mode;
	dd_string language; /* interned */
} df_subtitle_request;

typedef struct df_subtitle_state
{
	df_array offers; /* df_subtitle_offer */
	df_subtitle_choice choice;
} df_subtitle_state;

/* Populates out_offers (df_array of df_subtitle_offer) from sidecar names separated by newlines/tabs. */
void df_sidecar_subtitle_offers(dd_string video_path, dd_string sidecars, df_array* out_offers);

/* Styled text specification for rasterising a subtitle line into a BGRA8 image. */
typedef struct df_styled_text_spec
{
	const df_subtitle_run* runs;
	size_t run_count;
	dd_string font_family;
	float font_px;
	float outline_px;
	uint32_t outline_color;
	int32_t alignment;
	int32_t wrap_width;
} df_styled_text_spec;

df_image* df_render_styled_text(const df_styled_text_spec* spec);

#ifdef __cplusplus
}
#endif

#endif
