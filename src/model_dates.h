// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The date pack. Holds every date a media file carries, grouped by value with the tags
// each was read from, and resolves those to the three dates a user sees. docs/metadata.md#dates
// owns which tag feeds which date and where each ranks.

#ifndef DF_MODEL_DATES_H
#define DF_MODEL_DATES_H

#include "df_base.h"

#include "libdesktop/sys/time.h"
#include "libdesktop/text/date.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* One bit per tag a date can be read from. These values are persisted inside the date pack, so
   a bit's meaning is fixed once assigned: retire a source by leaving its bit unused, never by
   giving it to something else. 64 bits rather than 32 because widening it later would change the
   stored layout, and changing the stored layout costs every user a re-index. */
typedef uint64_t df_date_source;

static const df_date_source DF_DATE_SOURCE_NONE = 0;

static const df_date_source DF_DATE_SOURCE_EXIF_ORIGINAL = UINT64_C(1) << 0;
static const df_date_source DF_DATE_SOURCE_XMP_EXIF_ORIGINAL = UINT64_C(1) << 1;
static const df_date_source DF_DATE_SOURCE_IPTC_CREATED = UINT64_C(1) << 2;
static const df_date_source DF_DATE_SOURCE_ID3_ORIGINAL_RELEASE = UINT64_C(1) << 3;
static const df_date_source DF_DATE_SOURCE_PHOTOSHOP_CREATED = UINT64_C(1) << 4;
static const df_date_source DF_DATE_SOURCE_SHELL_DATE_TAKEN = UINT64_C(1) << 5;

static const df_date_source DF_DATE_SOURCE_EXIF_DIGITIZED = UINT64_C(1) << 6;
static const df_date_source DF_DATE_SOURCE_XMP_EXIF_DIGITIZED = UINT64_C(1) << 7;
static const df_date_source DF_DATE_SOURCE_IPTC_DIGITAL_CREATED = UINT64_C(1) << 8;
static const df_date_source DF_DATE_SOURCE_XMP_CREATE = UINT64_C(1) << 9;
static const df_date_source DF_DATE_SOURCE_CONTAINER_CREATED = UINT64_C(1) << 10;
static const df_date_source DF_DATE_SOURCE_EMBEDDED_CREATED = UINT64_C(1) << 11;
static const df_date_source DF_DATE_SOURCE_RIP_DATE = UINT64_C(1) << 12;
static const df_date_source DF_DATE_SOURCE_FILE_CREATED = UINT64_C(1) << 13;

static const df_date_source DF_DATE_SOURCE_EXIF_DATETIME = UINT64_C(1) << 14;
static const df_date_source DF_DATE_SOURCE_XMP_MODIFY = UINT64_C(1) << 15;
static const df_date_source DF_DATE_SOURCE_FILE_MODIFIED = UINT64_C(1) << 16;

static const df_date_source DF_DATE_SOURCE_GPS_STAMP = UINT64_C(1) << 17;

/* Synthesised from a database row written before the date pack existed. Ranked below every
   real source of the same date so the background re-scan always replaces it. */
static const df_date_source DF_DATE_SOURCE_LEGACY_ORIGINAL = UINT64_C(1) << 18;
static const df_date_source DF_DATE_SOURCE_LEGACY_CREATED = UINT64_C(1) << 19;
static const df_date_source DF_DATE_SOURCE_LEGACY_MODIFIED = UINT64_C(1) << 20;

/* A film's release year or an episode's air date, read from its name. Derived whenever the item loads,
   like every value read from a name, so it is never stored: the pack written to the index leaves it out. */
static const df_date_source DF_DATE_SOURCE_FILE_NAME = UINT64_C(1) << 21;

/* A film's premiere or an episode's air date, as the .nfo a media manager - Kodi, Jellyfin, Emby - keeps
   beside it records them. Read from a file, so stored like any other. */
static const df_date_source DF_DATE_SOURCE_MEDIA_MANAGER = UINT64_C(1) << 22;

/* The three dates a user holds, plus the one kind of tag that answers none of them. A reference
   source is read to calibrate another date and is never displayed or resolved. */
typedef enum df_date_concept
{
	DF_DATE_CONCEPT_ORIGINAL = 0,
	DF_DATE_CONCEPT_CREATED,
	DF_DATE_CONCEPT_MODIFIED,
	DF_DATE_CONCEPT_REFERENCE
} df_date_concept;

typedef struct df_date_source_info
{
	df_date_source source;
	uint8_t kind;      /* df_date_concept */
	uint8_t authority; /* 1 is highest */
} df_date_source_info;

enum
{
	DF_DATE_SOURCE_COUNT = 23,
	DF_DATE_PACK_MAX_GROUPS = 4,
	/* A naive reading: EXIF states 18:11:56 with no zone, so it is already the wall clock. */
	DF_DATE_PACK_NO_OFFSET = INT16_MIN,
	/* A UTC instant: a container creation time or a filesystem stamp, converted when the pack
	   resolves rather than when it is filled. */
	DF_DATE_PACK_UTC_INSTANT = INT16_MIN + 1
};

/* Ordered by kind, then by authority within it. df_date_pack_resolve walks this in order and takes
   the first source the file supplied, so the order here is the precedence rule. */
extern const df_date_source_info df_date_sources[DF_DATE_SOURCE_COUNT];

#pragma pack(push, 1)

/* Every date read from one file, grouped by value: sources that agree cost one stored value and
   a bit each. Each value is an int64_t in sys's 100 ns unit since 1601-01-01 (0 = none), either a
   naive reading or a UTC instant, and which it is travels with it, so the pack resolves to a wall
   clock without the scanning machine's timezone ever being written into the index. Groups are held
   in ascending order so an unchanged file always produces an identical pack. */
typedef struct df_date_pack
{
	int64_t values[DF_DATE_PACK_MAX_GROUPS];
	uint32_t sources[DF_DATE_PACK_MAX_GROUPS]; /* every df_date_source is below bit 32 */
	int16_t offsets[DF_DATE_PACK_MAX_GROUPS];
	uint32_t overflow;
	uint8_t count;
} df_date_pack;

#pragma pack(pop)

/* Whether instant (100 ns since 1601-01-01) is a valid document date. */
bool df_date_is_valid(int64_t instant);

/* Resets the pack to empty. Writes self. */
static inline void df_date_pack_clear(df_date_pack* self)
{
	memset(self, 0, sizeof *self);
}

/* Whether the pack holds no groups. Reads self. */
static inline bool df_date_pack_is_empty(const df_date_pack* self)
{
	return self->count == 0;
}

/* Number of distinct date groups stored (0 to DF_DATE_PACK_MAX_GROUPS). Reads self. */
static inline int32_t df_date_pack_group_count(const df_date_pack* self)
{
	return (int32_t)self->count;
}

/* The raw stored instant (100 ns since 1601-01-01) of group i. Reads self. */
static inline int64_t df_date_pack_group_value(const df_date_pack* self, int32_t i)
{
	LD_CHECK(i >= 0 && i < (int32_t)self->count);
	return self->values[i];
}

/* What group i reads as on a wall clock (100 ns since 1601-01-01). Reads self. */
int64_t df_date_pack_group_wall_clock(const df_date_pack* self, int32_t i);

/* Source bitmask for group i. Reads self. */
static inline df_date_source df_date_pack_group_sources(const df_date_pack* self, int32_t i)
{
	LD_CHECK(i >= 0 && i < (int32_t)self->count);
	return self->sources[i];
}

/* UTC offset in minutes, DF_DATE_PACK_NO_OFFSET, or DF_DATE_PACK_UTC_INSTANT for group i. Reads self. */
static inline int16_t df_date_pack_group_offset(const df_date_pack* self, int32_t i)
{
	LD_CHECK(i >= 0 && i < (int32_t)self->count);
	return self->offsets[i];
}

/* Sources present in the file whose distinct value did not fit. Reads self. */
static inline df_date_source df_date_pack_overflow(const df_date_pack* self)
{
	return self->overflow;
}

/* Only for restoring a stored pack. Writes self. */
static inline void df_date_pack_restore_overflow(df_date_pack* self, df_date_source s)
{
	self->overflow |= (uint32_t)s;
}

/* All source bits recorded in groups and overflow. Reads self. */
static inline df_date_source df_date_pack_all_sources(const df_date_pack* self)
{
	df_date_source result = self->overflow;
	for (uint8_t i = 0; i < self->count; ++i)
	{
		result |= self->sources[i];
	}
	return result;
}

/* Whether any bit of s is recorded in self. Reads self. */
static inline bool df_date_pack_has_source(const df_date_pack* self, df_date_source s)
{
	return (df_date_pack_all_sources(self) & s) != 0;
}

/* Returns a copy of self without source. Reads self. */
df_date_pack df_date_pack_without(const df_date_pack* self, df_date_source source);

/* Adds a reading (100 ns since 1601-01-01) from source with utc_offset_mins (or DF_DATE_PACK_NO_OFFSET /
   DF_DATE_PACK_UTC_INSTANT). Invalid dates and DF_DATE_SOURCE_NONE are ignored. Writes self. */
void df_date_pack_add(df_date_pack* self, df_date_source source, int64_t value, int16_t utc_offset_mins);

/* Adds a UTC instant (100 ns since 1601-01-01) from source. Writes self. */
static inline void df_date_pack_add_utc(df_date_pack* self, df_date_source source, int64_t instant)
{
	df_date_pack_add(self, source, instant, DF_DATE_PACK_UTC_INSTANT);
}

/* Resolves kind to a wall-clock instant (100 ns since 1601-01-01), or 0 if none. Reads self. */
int64_t df_date_pack_resolve(const df_date_pack* self, df_date_concept kind);

/* Which tag answered kind, or DF_DATE_SOURCE_NONE if none. Reads self. */
df_date_source df_date_pack_resolved_source(const df_date_pack* self, df_date_concept kind);

static inline int64_t df_date_pack_original(const df_date_pack* self)
{
	return df_date_pack_resolve(self, DF_DATE_CONCEPT_ORIGINAL);
}

static inline int64_t df_date_pack_created(const df_date_pack* self)
{
	return df_date_pack_resolve(self, DF_DATE_CONCEPT_CREATED);
}

static inline int64_t df_date_pack_modified(const df_date_pack* self)
{
	return df_date_pack_resolve(self, DF_DATE_CONCEPT_MODIFIED);
}

/* The Created reading only when stored as a UTC instant, or 0 otherwise. Reads self. */
int64_t df_date_pack_created_as_utc_instant(const df_date_pack* self);

/* The single date shown where there is room for one: Original, else Created, else Modified (0 if none). Reads self. */
int64_t df_date_pack_best(const df_date_pack* self);

/* Exact equality of two packs. Reads lhs and rhs. */
bool df_date_pack_equal(const df_date_pack* lhs, const df_date_pack* rhs);

/* Parses a bare EXIF offset (+02:00) or ISO timestamp tail (Z or +hh:mm). Returns DF_DATE_PACK_NO_OFFSET on failure. */
int16_t df_parse_utc_offset(dd_string str);

/* Parses EXIF sub-second digits into 100 ns intervals. */
uint64_t df_parse_sub_second_intervals(dd_string str);

/* The unlocalized standard tag name for s, or empty. Static storage. */
dd_string df_date_source_name(df_date_source s);

/* Whether the properties panel should show a separate row for filesystem stamp. Reads dates. */
bool df_shows_own_file_stamp_row(const df_date_pack* dates, df_date_source stamp, int64_t stamp_value);

#ifdef __cplusplus
}
#endif

#endif
