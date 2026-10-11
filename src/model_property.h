// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Property definitions and metadata formatting. Defines all item property types
// (dimensions, dates, camera info, etc.) and provides formatting functions for display.

#ifndef DF_MODEL_PROPERTY_H
#define DF_MODEL_PROPERTY_H

#include "app_icons.h"
#include "app_text.h"
#include "df_base.h"
#include "model_dates.h"
#include "model_location.h"
#include "model_property_ids.h"

#include <math.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct df_file_type;
struct df_file_group;
typedef const struct df_file_type* df_file_type_ref;
typedef const struct df_file_group* df_file_group_ref;

/* Compact category-presence mask used only to reject impossible search candidates. */
typedef uint32_t df_search_presence_mask;

enum
{
	DF_PRESENCE_DUPLICATES = 1u << 30,
	DF_PRESENCE_CRC32C = 1u << 29,

	DF_PRESENCE_ALBUM = 1u << 8,
	DF_PRESENCE_ARTIST = 1u << 9,
	DF_PRESENCE_CAMERA = 1u << 10,
	DF_PRESENCE_CAMERA_SETTINGS = 1u << 11,
	DF_PRESENCE_CODEC = 1u << 12,
	DF_PRESENCE_AUDIO_CODEC = 1u << 13,
	DF_PRESENCE_CREATED = 1u << 14,
	DF_PRESENCE_CREDIT = 1u << 15,
	DF_PRESENCE_DURATION = 1u << 16,
	DF_PRESENCE_GENERAL = 1u << 17,
	DF_PRESENCE_GENRE = 1u << 18,
	DF_PRESENCE_LOCATION = 1u << 19,
	DF_PRESENCE_RATING_LABEL = 1u << 20,
	DF_PRESENCE_GAME = 1u << 21,
	DF_PRESENCE_SEASON = 1u << 22,
	DF_PRESENCE_TAG = 1u << 23,
	DF_PRESENCE_TEXT = 1u << 24,
	DF_PRESENCE_YEAR = 1u << 25,
	DF_PRESENCE_DOC_ID = 1u << 26,
	DF_PRESENCE_PANORAMA = 1u << 27,
	DF_PRESENCE_PERSON = 1u << 28
};

static inline bool df_presence_contains_required(df_search_presence_mask has, df_search_presence_mask required)
{
	return (has & required) == required;
}

static const char DF_LABEL_SELECT_TEXT[] = "select";
static const char DF_LABEL_SECOND_TEXT[] = "second";
static const char DF_LABEL_APPROVED_TEXT[] = "approved";
static const char DF_LABEL_REVIEW_TEXT[] = "review";
static const char DF_LABEL_TO_DO_TEXT[] = "to do";

/* Database-only properties, deliberately absent from the public media-property registry. */
enum
{
	DF_CACHE_FACES = 0xfffe
};

/* The projection a file's own GPano metadata declares. Persisted in the index. */
typedef enum df_panorama_projection
{
	DF_PANORAMA_NONE = 0,
	DF_PANORAMA_EQUIRECTANGULAR = 1,
	DF_PANORAMA_CYLINDRICAL = 2,
	DF_PANORAMA_UNSPECIFIED = 3
} df_panorama_projection;

/* What makes a picture or a video HDR, as the file itself says. Persisted in the index. */
typedef enum df_hdr_kind
{
	DF_HDR_NONE = 0,
	DF_HDR_PQ = 1,
	DF_HDR_HLG = 2,
	DF_HDR_GAIN_MAP = 3
} df_hdr_kind;

/* What a picture holds beyond its pixels, as its file says. Persisted in the index as bits. */
enum
{
	DF_PICTURE_ANIMATED = 1u << 0,
	DF_PICTURE_ALPHA = 1u << 1,
	DF_PICTURE_GAIN_MAP = 1u << 2,
	DF_PICTURE_VIDEO = 1u << 3
};

/* Which patch of the sphere a file's pixels cover, in GPano's terms. */
typedef struct df_panorama_geometry
{
	int32_t full_width;
	int32_t full_height;
	int32_t cropped_left;
	int32_t cropped_top;
	int32_t cropped_width;
	int32_t cropped_height;
} df_panorama_geometry;

bool df_panorama_geometry_equal(const df_panorama_geometry* a, const df_panorama_geometry* b);
bool df_panorama_geometry_is_valid(const df_panorama_geometry* g);
df_panorama_geometry df_panorama_geometry_assumed(ld_size source);
df_panorama_geometry df_panorama_geometry_resolve(const df_panorama_geometry* declared, ld_size source);

typedef enum df_prop_data_type
{
	DF_PROP_TYPE_INT32 = 1,
	DF_PROP_TYPE_SIZE = 2,
	DF_PROP_TYPE_DATE = 3,
	DF_PROP_TYPE_FLOAT32 = 4,
	DF_PROP_TYPE_STRING = 5,
	DF_PROP_TYPE_INT_PAIR = 7,
	DF_PROP_TYPE_UINT32 = 8
} df_prop_data_type;

typedef enum df_audio_sample_t
{
	DF_AUDIO_SAMPLE_NONE = 0,
	DF_AUDIO_SAMPLE_UNSIGNED_8BIT = 8,
	DF_AUDIO_SAMPLE_SIGNED_16BIT = 16,
	DF_AUDIO_SAMPLE_SIGNED_24BIT = 24,
	DF_AUDIO_SAMPLE_SIGNED_32BIT = 32,
	DF_AUDIO_SAMPLE_SIGNED_64BIT = 64,
	DF_AUDIO_SAMPLE_SIGNED_FLOAT = 32 | 1,
	DF_AUDIO_SAMPLE_SIGNED_DOUBLE = 64 | 1,
	DF_AUDIO_SAMPLE_UNSIGNED_PLANAR_8BIT = 8 | 2,
	DF_AUDIO_SAMPLE_SIGNED_PLANAR_16BIT = 16 | 2,
	DF_AUDIO_SAMPLE_SIGNED_PLANAR_32BIT = 32 | 2,
	DF_AUDIO_SAMPLE_SIGNED_PLANAR_64BIT = 64 | 2,
	DF_AUDIO_SAMPLE_PLANAR_FLOAT = 32 | 1 | 2,
	DF_AUDIO_SAMPLE_PLANAR_DOUBLE = 64 | 1 | 2
} df_audio_sample_t;

enum
{
	DF_PROP_STYLE_NONE = 0,
	DF_PROP_STYLE_GROUPABLE = 1u << 1,
	DF_PROP_STYLE_SORTABLE = 1u << 2,
	DF_PROP_STYLE_MULTI_VALUE = 1u << 3,
	DF_PROP_STYLE_FUZZY_SEARCH = 1u << 4,
	DF_PROP_STYLE_AUTO_COMPLETE = 1u << 5
};

typedef struct df_prop_key
{
	df_prop_id id;
	df_icon icon;
	dd_string short_name;
	dd_string name;
	df_text_id text;
	df_prop_data_type data_type;
	uint32_t flags;
	uint32_t search_presence_bit;
} df_prop_key;

/* Returns the descriptor for id, or the DF_PROP_NONE descriptor if id is DF_PROP_NONE or unknown. Static. */
const df_prop_key* df_prop_key_of(df_prop_id id);

/* Returns the descriptor for a raw 16-bit id, or the DF_PROP_NONE descriptor if unknown. Static. */
const df_prop_key* df_prop_from_id(uint16_t id);

/* Returns the descriptor matching a search prefix/alias (case-insensitive), or the DF_PROP_NONE descriptor. Static. */
const df_prop_key* df_prop_from_prefix(dd_string scope);

/* Returns the localized display text for k (or its fallback name for internal keys). */
dd_string df_prop_key_text(const df_prop_key* k);

/* Number pairs (C++'s core::xy32 and core::xy8). */
typedef struct df_xy32
{
	int32_t x;
	int32_t y;
} df_xy32;

typedef struct df_xy16
{
	int16_t x;
	int16_t y;
} df_xy16;

static inline bool df_xy32_is_null(df_xy32 xy)
{
	return xy.x == 0 && xy.y == 0;
}

static inline bool df_xy16_is_null(df_xy16 xy)
{
	return xy.x == 0;
}

static inline df_xy16 df_number_pair(int32_t n, int32_t of)
{
	df_xy16 result;
	result.x = (int16_t)df_clamp_i32(n, 0, INT16_MAX);
	result.y = (int16_t)df_clamp_i32(of, 0, INT16_MAX);
	return result;
}

df_xy32 df_xy32_parse(dd_string r);
df_xy16 df_xy16_parse(dd_string r);
dd_string df_xy32_str(df_xy32 xy, dd_slice_u8 out);
dd_string df_xy16_str(df_xy16 xy, dd_slice_u8 out);

/* What an item is to a library of films and television. Derived on load and never stored. */
typedef enum df_media_kind
{
	DF_MEDIA_KIND_NONE = 0,
	DF_MEDIA_KIND_FILM,
	DF_MEDIA_KIND_EPISODE
} df_media_kind;

/* Started and not finished: past its first minute - or first twentieth - and short of its last twentieth. */
bool df_is_in_progress(double position, int32_t length_seconds);

/* What a collection folder holds, as its owner sets it in Options. */
typedef enum df_library_kind
{
	DF_LIBRARY_KIND_AUTOMATIC = 0,
	DF_LIBRARY_KIND_PERSONAL,
	DF_LIBRARY_KIND_FILMS_TV,
	DF_LIBRARY_KIND_MUSIC
} df_library_kind;

/* df_from_name bits: values read from the name, never stored. */
enum
{
	DF_FROM_NAME_SHOW = 1u << 0,
	DF_FROM_NAME_TITLE = 1u << 1,
	DF_FROM_NAME_YEAR = 1u << 2,
	DF_FROM_NAME_SEASON = 1u << 3,
	DF_FROM_NAME_EPISODE = 1u << 4
};

/* What few files have, or what many files have alike: audio, video, copyright, colour and book fields. A collection
   repeats each combination over and over, so the index keeps one copy of each in the interned strings and a file names
   its copy (df_item_metadata.details). Its bytes are its identity, so it has no padding. Zeroed is empty. */
typedef struct df_item_details
{
	df_interned album;
	df_interned album_artist;
	df_interned artist;
	df_interned audio_codec;
	df_interned bitrate;
	df_interned comment;
	df_interned composer;
	df_interned copyright_creator;
	df_interned copyright_credit;
	df_interned copyright_url;
	df_interned copyright_notice;
	df_interned copyright_source;
	df_interned encoder;
	df_interned genre;
	df_interned performer;
	df_interned pixel_format;
	df_interned publisher;
	df_interned show;
	df_interned synopsis;
	df_interned video_codec;
	df_interned raw_file_name;
	df_interned game;
	df_interned system;
	df_interned label;
	df_interned doc_id;
	df_interned color_profile;
	df_interned icc_profile;
	df_interned contents;

	df_xy16 disk;
	df_xy16 episode;
	df_xy16 track;
	uint32_t audio_sample_rate;
	float gps_speed;
	uint16_t audio_channels;
	uint16_t audio_sample_type;
	uint16_t season;
	uint8_t colour_primaries;
	uint8_t colour_transfer;
} df_item_details;

/* Plain fixed struct holding all item metadata; copied by value, owning nothing. The index holds one a file, and most
   of its text is empty, so text is held as df_interned: read with df_interned_text, written with df_interned_of. */
typedef struct df_item_metadata
{
	df_interned details; /* a df_item_details: df_item_details_of reads it */

	df_interned camera_manufacturer;
	df_interned camera_model;
	df_interned description;
	df_interned file_name;
	df_interned lens;
	df_interned location_place;
	df_interned location_country;
	df_interned location_state;
	df_interned title;
	df_interned tags;
	df_interned people;
	df_interned face_regions;

	df_gps coordinate;
	df_date_pack dates;

	float exposure_time;
	float f_number;
	float focal_length;
	float frame_rate;
	float altitude;

	uint16_t duration;
	uint16_t focal_length_35mm_equivalent;
	uint16_t height;
	uint16_t iso_speed;
	int16_t rating;
	uint16_t width;
	uint16_t year;
	uint8_t panorama; /* df_panorama_projection */
	uint8_t bit_depth;
	uint8_t picture_flags;
	uint8_t hdr;         /* df_hdr_kind */
	uint8_t orientation; /* dd_orientation */

	uint8_t from_name;
	uint8_t kind; /* df_media_kind */
	bool is_special;

	double media_position;

	df_interned sidecars;
	df_interned xmp;
} df_item_metadata;

/* The details of md (NULL has none), never null: read-only, and good for the rest of the run. Any thread, without a lock. */
const df_item_details* df_item_details_of(const df_item_metadata* md);

/* Gives md these details. Each new combination stays in memory for the rest of the run, so change a copy and set it once
   rather than a field at a time. */
void df_item_metadata_set_details(df_item_metadata* md, const df_item_details* details);

/* Returns an initialized empty df_item_metadata (coordinate = df_gps_empty(), orientation = TOP_LEFT). */
df_item_metadata df_item_metadata_empty(void);

static inline ld_size df_item_metadata_dimensions(const df_item_metadata* md)
{
	ld_size s = {(int32_t)md->width, (int32_t)md->height};
	return s;
}

static inline int64_t df_item_metadata_created(const df_item_metadata* md)
{
	return df_date_pack_best(&md->dates);
}

df_search_presence_mask df_item_metadata_calc_search_presence(const df_item_metadata* md);

static inline bool df_item_metadata_is_panorama(const df_item_metadata* md)
{
	return md->panorama != DF_PANORAMA_NONE;
}

bool df_item_metadata_displays_as_panorama(const df_item_metadata* md);

static inline bool df_item_metadata_has_gps(const df_item_metadata* md)
{
	return df_gps_is_valid(md->coordinate);
}

static inline bool df_item_metadata_is_hdr(const df_item_metadata* md)
{
	return md->hdr != DF_HDR_NONE;
}

static inline bool df_item_metadata_is_animated(const df_item_metadata* md)
{
	return (md->picture_flags & DF_PICTURE_ANIMATED) != 0;
}

static inline bool df_item_metadata_has_alpha(const df_item_metadata* md)
{
	return (md->picture_flags & DF_PICTURE_ALPHA) != 0;
}

static inline bool df_item_metadata_has_stated_colour(const df_item_metadata* md, const df_item_details* d)
{
	return !df_interned_is_empty(d->icc_profile) || d->colour_primaries != 0 || d->colour_transfer != 0 ||
	       (md->picture_flags & DF_PICTURE_GAIN_MAP) != 0;
}

/* Works out md's hdr and the details' color_profile from the stated colour. The details are the caller's copy, which it
   sets afterwards. */
void df_item_metadata_read_colour(df_item_metadata* md, df_item_details* details);

static inline ld_size df_item_metadata_displayed_dimensions(const df_item_metadata* md)
{
	if (dd_orientation_swaps_axes(md->orientation))
	{
		ld_size s = {(int32_t)md->height, (int32_t)md->width};
		return s;
	}
	ld_size s = {(int32_t)md->width, (int32_t)md->height};
	return s;
}

static inline bool df_item_metadata_is_in_progress(const df_item_metadata* md)
{
	return df_is_in_progress(md->media_position, (int32_t)md->duration);
}

/* Returns the interned string field named by name (case-insensitive), or empty. */
dd_string df_item_metadata_format(const df_item_metadata* md, dd_string name);

/* One populated prose field, in the order the description panel presents them. */
typedef struct df_text_field
{
	dd_string id;
	dd_string name;
	dd_string text;
	bool duplicate;
} df_text_field;

typedef struct df_text_field_slice
{
	df_text_field* p;
	size_t len;
} df_text_field_slice;

/* Fills out (up to out.len, at most 3) with populated descriptive fields; returns count written. */
size_t df_descriptive_fields(const df_item_metadata* md, df_text_field_slice out);

typedef struct df_windows_text
{
	dd_string title;
	dd_string comment;
	dd_string subject;
} df_windows_text;

typedef struct df_windows_difference
{
	dd_string id;
	dd_string name;
	dd_string text;
} df_windows_difference;

typedef struct df_windows_difference_slice
{
	df_windows_difference* p;
	size_t len;
} df_windows_difference_slice;

/* Fills out (up to out.len, at most 3) with Windows values differing from md; returns count written. */
size_t df_windows_differences(const df_item_metadata* md, const df_windows_text* windows,
                              df_windows_difference_slice out);

typedef struct df_prop_scope
{
	dd_string scope;
	const df_prop_key* type;
} df_prop_scope;

typedef struct df_prop_scope_slice
{
	df_prop_scope* p;
	size_t len;
} df_prop_scope_slice;

/* Fills out (up to out.len, at most DF_PROP_KEY_COUNT + 1) with sorted search scopes; returns count written. */
size_t df_search_scopes(df_prop_scope_slice out);

/* Fills out (up to out.len, at most DF_PROP_KEY_COUNT) with sorted key scopes; returns count written. */
size_t df_key_scopes(df_prop_scope_slice out);

int64_t df_size_bucket(int64_t n);
double df_closest_fstop(double fs);
int64_t df_exp_round(double d);

static inline double df_aperture_to_fstop(double d)
{
	return exp(log(2.0) * d / 2.0);
}

/* Formatting functions: write into out and return a view of out. */
dd_string df_format_f_num(double d, dd_slice_u8 out);
dd_string df_format_date(int64_t instant, dd_slice_u8 out);
dd_string df_format_duration(int32_t seconds, dd_slice_u8 out);
dd_string df_format_exposure(double d, dd_slice_u8 out);
dd_string df_format_focal_length(double d, int32_t film_equivalent, dd_slice_u8 out);
dd_string df_format_gps(double d, dd_slice_u8 out);
dd_string df_format_gps_pair(double lat, double lon, dd_slice_u8 out);
dd_string df_format_iso(int32_t i, dd_slice_u8 out);
dd_string df_format_audio_sample_rate(uint32_t v, dd_slice_u8 out);
dd_string df_format_audio_sample_type(df_audio_sample_t v);
dd_string df_format_audio_channels(int32_t v, dd_slice_u8 out);
dd_string df_format_magnitude(uint64_t bytes);
dd_string df_format_streams(int32_t s, dd_slice_u8 out);
dd_string df_format_rating(int32_t i, dd_slice_u8 out);
dd_string df_format_label(dd_string label);
dd_string df_format_bit_rate(int64_t br, dd_slice_u8 out);
dd_string df_format_dimensions(ld_size v, dd_slice_u8 out);
/* "7", or "1:7" on a disc; empty without a track. */
dd_string df_format_track(int32_t disk, int32_t track, dd_slice_u8 out);
dd_string df_format_pixels(ld_size v, df_file_type_ref ft, dd_slice_u8 out);
dd_string df_format_video_resolution(ld_size v);
dd_string df_format_hdr(df_hdr_kind v);
dd_string df_format_bit_depth(int32_t v, dd_slice_u8 out);
dd_string df_format_frame_rate(double v, dd_slice_u8 out);

dd_string df_replace_tokens(dd_string name_template, const df_item_metadata* md, dd_string name, int64_t created,
                            dd_slice_u8 out);

/* Returns interned episode label ("S01E02", "S03E00", "E426", "2 / 6", or "YYYY-MM-DD") or empty. */
dd_string df_episode_label(const df_item_metadata* md);

/* Returns interned library caption ("S01E02 · Pilot", "Dont Look Up (2021)", or md->title). */
dd_string df_library_caption(const df_item_metadata* md);

#ifdef __cplusplus
}
#endif

#endif
