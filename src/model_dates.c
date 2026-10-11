// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The date pack implementation: grouping, merging, precedence resolution, and tag name lookup.

#include "model_dates.h"

_Static_assert(sizeof(df_date_pack) == 61, "df_date_pack size is a per-indexed-file memory cost");

const df_date_source_info df_date_sources[DF_DATE_SOURCE_COUNT] = {
	{UINT64_C(1) << 0, DF_DATE_CONCEPT_ORIGINAL, 1},  /* DF_DATE_SOURCE_EXIF_ORIGINAL */
	{UINT64_C(1) << 1, DF_DATE_CONCEPT_ORIGINAL, 2},  /* DF_DATE_SOURCE_XMP_EXIF_ORIGINAL */
	{UINT64_C(1) << 2, DF_DATE_CONCEPT_ORIGINAL, 3},  /* DF_DATE_SOURCE_IPTC_CREATED */
	{UINT64_C(1) << 3, DF_DATE_CONCEPT_ORIGINAL, 4},  /* DF_DATE_SOURCE_ID3_ORIGINAL_RELEASE */
	{UINT64_C(1) << 22, DF_DATE_CONCEPT_ORIGINAL, 5}, /* DF_DATE_SOURCE_MEDIA_MANAGER */
	{UINT64_C(1) << 21, DF_DATE_CONCEPT_ORIGINAL, 6}, /* DF_DATE_SOURCE_FILE_NAME */
	{UINT64_C(1) << 4, DF_DATE_CONCEPT_ORIGINAL, 7},  /* DF_DATE_SOURCE_PHOTOSHOP_CREATED */
	{UINT64_C(1) << 5, DF_DATE_CONCEPT_ORIGINAL, 8},  /* DF_DATE_SOURCE_SHELL_DATE_TAKEN */
	{UINT64_C(1) << 18, DF_DATE_CONCEPT_ORIGINAL, 9}, /* DF_DATE_SOURCE_LEGACY_ORIGINAL */

	{UINT64_C(1) << 6, DF_DATE_CONCEPT_CREATED, 1},  /* DF_DATE_SOURCE_EXIF_DIGITIZED */
	{UINT64_C(1) << 7, DF_DATE_CONCEPT_CREATED, 2},  /* DF_DATE_SOURCE_XMP_EXIF_DIGITIZED */
	{UINT64_C(1) << 8, DF_DATE_CONCEPT_CREATED, 3},  /* DF_DATE_SOURCE_IPTC_DIGITAL_CREATED */
	{UINT64_C(1) << 9, DF_DATE_CONCEPT_CREATED, 4},  /* DF_DATE_SOURCE_XMP_CREATE */
	{UINT64_C(1) << 10, DF_DATE_CONCEPT_CREATED, 5}, /* DF_DATE_SOURCE_CONTAINER_CREATED */
	{UINT64_C(1) << 11, DF_DATE_CONCEPT_CREATED, 6}, /* DF_DATE_SOURCE_EMBEDDED_CREATED */
	{UINT64_C(1) << 12, DF_DATE_CONCEPT_CREATED, 7}, /* DF_DATE_SOURCE_RIP_DATE */
	{UINT64_C(1) << 13, DF_DATE_CONCEPT_CREATED, 8}, /* DF_DATE_SOURCE_FILE_CREATED */
	{UINT64_C(1) << 19, DF_DATE_CONCEPT_CREATED, 9}, /* DF_DATE_SOURCE_LEGACY_CREATED */

	{UINT64_C(1) << 16, DF_DATE_CONCEPT_MODIFIED, 1}, /* DF_DATE_SOURCE_FILE_MODIFIED */
	{UINT64_C(1) << 14, DF_DATE_CONCEPT_MODIFIED, 2}, /* DF_DATE_SOURCE_EXIF_DATETIME */
	{UINT64_C(1) << 15, DF_DATE_CONCEPT_MODIFIED, 3}, /* DF_DATE_SOURCE_XMP_MODIFY */
	{UINT64_C(1) << 20, DF_DATE_CONCEPT_MODIFIED, 4}, /* DF_DATE_SOURCE_LEGACY_MODIFIED */

	{UINT64_C(1) << 17, DF_DATE_CONCEPT_REFERENCE, 1}, /* DF_DATE_SOURCE_GPS_STAMP */
};

bool df_date_is_valid(int64_t instant)
{
	if (instant <= 0)
	{
		return false;
	}
	const txt_date d = {(uint64_t)instant};
	return txt_date_is_valid(d, sys_utc_now());
}

static uint64_t whole_seconds(int64_t d)
{
	return d > 0 ? (uint64_t)d / TXT_DATE_INTERVALS_PER_SECOND : 0;
}

static bool is_second_aligned(int64_t d)
{
	return d >= 0 && ((uint64_t)d % TXT_DATE_INTERVALS_PER_SECOND) == 0;
}

static int64_t to_wall_clock(int64_t value, int16_t offset)
{
	if (offset == DF_DATE_PACK_UTC_INSTANT)
	{
		int64_t local = value;
		if (sys_utc_to_local(value, &local) == DD_OK)
		{
			return local;
		}
	}
	return value;
}

static bool compatible_representation(int16_t left, int16_t right)
{
	return (left == DF_DATE_PACK_UTC_INSTANT) == (right == DF_DATE_PACK_UTC_INSTANT);
}

int64_t df_date_pack_group_wall_clock(const df_date_pack* self, int32_t i)
{
	LD_CHECK(i >= 0 && i < (int32_t)self->count);
	return to_wall_clock(self->values[i], self->offsets[i]);
}

df_date_pack df_date_pack_without(const df_date_pack* self, df_date_source source)
{
	df_date_pack result;
	df_date_pack_clear(&result);

	for (uint8_t i = 0; i < self->count; ++i)
	{
		const uint32_t remaining = self->sources[i] & ~(uint32_t)source;
		if (remaining == 0)
		{
			continue;
		}

		result.values[result.count] = self->values[i];
		result.sources[result.count] = remaining;
		result.offsets[result.count] = self->offsets[i];
		++result.count;
	}

	result.overflow = self->overflow & ~(uint32_t)source;
	return result;
}

void df_date_pack_add(df_date_pack* self, df_date_source source, int64_t value, int16_t utc_offset_mins)
{
	if (source == DF_DATE_SOURCE_NONE || !df_date_is_valid(value))
	{
		return;
	}

	const int64_t wall_clock = to_wall_clock(value, utc_offset_mins);

	for (uint8_t i = 0; i < self->count; ++i)
	{
		if (whole_seconds(df_date_pack_group_wall_clock(self, (int32_t)i)) != whole_seconds(wall_clock))
		{
			continue;
		}
		if (!compatible_representation(self->offsets[i], utc_offset_mins))
		{
			continue;
		}

		self->sources[i] |= (uint32_t)source;

		/* The same instant arrives whole-second from EXIF and with milliseconds from XMP.
		   Keep the more precise reading; they are one date either way. */
		if (is_second_aligned(self->values[i]) && !is_second_aligned(value))
		{
			self->values[i] = value;
			self->offsets[i] = utc_offset_mins;
		}
		else if (self->offsets[i] == DF_DATE_PACK_NO_OFFSET && utc_offset_mins != DF_DATE_PACK_NO_OFFSET &&
		         utc_offset_mins != DF_DATE_PACK_UTC_INSTANT)
		{
			self->offsets[i] = utc_offset_mins;
		}

		return;
	}

	if (self->count == DF_DATE_PACK_MAX_GROUPS)
	{
		self->overflow |= (uint32_t)source;
		return;
	}

	uint8_t at = self->count;
	while (at > 0 && wall_clock < df_date_pack_group_wall_clock(self, (int32_t)(at - 1)))
	{
		self->values[at] = self->values[at - 1];
		self->sources[at] = self->sources[at - 1];
		self->offsets[at] = self->offsets[at - 1];
		--at;
	}

	self->values[at] = value;
	self->sources[at] = (uint32_t)source;
	self->offsets[at] = utc_offset_mins;
	++self->count;
}

int64_t df_date_pack_resolve(const df_date_pack* self, df_date_concept kind)
{
	for (size_t s = 0; s < DF_DATE_SOURCE_COUNT; ++s)
	{
		const df_date_source_info* info = &df_date_sources[s];
		if ((df_date_concept)info->kind != kind)
		{
			continue;
		}

		for (uint8_t i = 0; i < self->count; ++i)
		{
			if ((self->sources[i] & info->source) != 0)
			{
				return df_date_pack_group_wall_clock(self, (int32_t)i);
			}
		}
	}

	return 0;
}

df_date_source df_date_pack_resolved_source(const df_date_pack* self, df_date_concept kind)
{
	for (size_t s = 0; s < DF_DATE_SOURCE_COUNT; ++s)
	{
		const df_date_source_info* info = &df_date_sources[s];
		if ((df_date_concept)info->kind != kind)
		{
			continue;
		}

		for (uint8_t i = 0; i < self->count; ++i)
		{
			if ((self->sources[i] & info->source) != 0)
			{
				return info->source;
			}
		}
	}

	return DF_DATE_SOURCE_NONE;
}

int64_t df_date_pack_created_as_utc_instant(const df_date_pack* self)
{
	for (size_t s = 0; s < DF_DATE_SOURCE_COUNT; ++s)
	{
		const df_date_source_info* info = &df_date_sources[s];
		if ((df_date_concept)info->kind != DF_DATE_CONCEPT_CREATED)
		{
			continue;
		}

		for (uint8_t i = 0; i < self->count; ++i)
		{
			if ((self->sources[i] & info->source) != 0)
			{
				return self->offsets[i] == DF_DATE_PACK_UTC_INSTANT ? self->values[i] : 0;
			}
		}
	}

	return 0;
}

int64_t df_date_pack_best(const df_date_pack* self)
{
	int64_t d = df_date_pack_original(self);
	if (!df_date_is_valid(d))
	{
		d = df_date_pack_created(self);
	}
	if (!df_date_is_valid(d))
	{
		d = df_date_pack_modified(self);
	}
	return d;
}

bool df_date_pack_equal(const df_date_pack* lhs, const df_date_pack* rhs)
{
	if (lhs->count != rhs->count || lhs->overflow != rhs->overflow)
	{
		return false;
	}

	for (uint8_t i = 0; i < lhs->count; ++i)
	{
		if (lhs->values[i] != rhs->values[i] || lhs->sources[i] != rhs->sources[i] ||
		    lhs->offsets[i] != rhs->offsets[i])
		{
			return false;
		}
	}

	return true;
}

static bool is_two_digits(const uint8_t* p)
{
	return p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9';
}

static int32_t to_two_digits(const uint8_t* p)
{
	return (int32_t)(p[0] - '0') * 10 + (int32_t)(p[1] - '0');
}

int16_t df_parse_utc_offset(dd_string str)
{
	while (str.len > 0 && (str.p[str.len - 1] == '\0' || str.p[str.len - 1] == ' '))
	{
		--str.len;
	}

	if (str.len > 10 && (str.p[str.len - 1] == 'Z' || str.p[str.len - 1] == 'z'))
	{
		return DF_DATE_PACK_UTC_INSTANT;
	}

	if (str.len < 6)
	{
		return DF_DATE_PACK_NO_OFFSET;
	}

	const uint8_t* tail = str.p + str.len - 6;

	if ((tail[0] != '+' && tail[0] != '-') || tail[3] != ':')
	{
		return DF_DATE_PACK_NO_OFFSET;
	}
	if (!is_two_digits(tail + 1) || !is_two_digits(tail + 4))
	{
		return DF_DATE_PACK_NO_OFFSET;
	}

	const int32_t hours = to_two_digits(tail + 1);
	const int32_t mins = to_two_digits(tail + 4);

	if (hours > 14 || mins > 59)
	{
		return DF_DATE_PACK_NO_OFFSET;
	}

	const int32_t minutes = hours * 60 + mins;
	return (int16_t)(tail[0] == '-' ? -minutes : minutes);
}

uint64_t df_parse_sub_second_intervals(dd_string str)
{
	enum
	{
		DIGITS_PER_SECOND = 7
	};

	uint64_t result = 0;
	int32_t used = 0;

	for (size_t i = 0; i < str.len; ++i)
	{
		const uint8_t c = str.p[i];
		if (c < '0' || c > '9')
		{
			break;
		}
		if (used == DIGITS_PER_SECOND)
		{
			break;
		}

		result = result * 10 + (uint64_t)(c - '0');
		++used;
	}

	if (used == 0)
	{
		return 0;
	}

	for (int32_t i = used; i < DIGITS_PER_SECOND; ++i)
	{
		result *= 10;
	}

	return result;
}

dd_string df_date_source_name(df_date_source s)
{
	if (s == DF_DATE_SOURCE_EXIF_ORIGINAL) return df_cs("EXIF DateTimeOriginal");
	if (s == DF_DATE_SOURCE_XMP_EXIF_ORIGINAL) return df_cs("XMP exif:DateTimeOriginal");
	if (s == DF_DATE_SOURCE_IPTC_CREATED) return df_cs("IPTC DateCreated");
	if (s == DF_DATE_SOURCE_ID3_ORIGINAL_RELEASE) return df_cs("ID3 TDOR");
	if (s == DF_DATE_SOURCE_PHOTOSHOP_CREATED) return df_cs("XMP photoshop:DateCreated");
	if (s == DF_DATE_SOURCE_SHELL_DATE_TAKEN) return df_cs("Windows DateTaken");
	if (s == DF_DATE_SOURCE_EXIF_DIGITIZED) return df_cs("EXIF DateTimeDigitized");
	if (s == DF_DATE_SOURCE_XMP_EXIF_DIGITIZED) return df_cs("XMP exif:DateTimeDigitized");
	if (s == DF_DATE_SOURCE_IPTC_DIGITAL_CREATED) return df_cs("IPTC DigitalCreationDate");
	if (s == DF_DATE_SOURCE_XMP_CREATE) return df_cs("XMP xmp:CreateDate");
	if (s == DF_DATE_SOURCE_CONTAINER_CREATED) return df_cs("Container creation time");
	if (s == DF_DATE_SOURCE_EMBEDDED_CREATED) return df_cs("Embedded creation time");
	if (s == DF_DATE_SOURCE_RIP_DATE) return df_cs("Rip date");
	if (s == DF_DATE_SOURCE_FILE_CREATED) return df_cs("File created");
	if (s == DF_DATE_SOURCE_EXIF_DATETIME) return df_cs("EXIF DateTime");
	if (s == DF_DATE_SOURCE_XMP_MODIFY) return df_cs("XMP xmp:ModifyDate");
	if (s == DF_DATE_SOURCE_FILE_MODIFIED) return df_cs("File modified");
	if (s == DF_DATE_SOURCE_GPS_STAMP) return df_cs("EXIF GPSDateStamp");
	if (s == DF_DATE_SOURCE_LEGACY_ORIGINAL || s == DF_DATE_SOURCE_LEGACY_CREATED ||
	    s == DF_DATE_SOURCE_LEGACY_MODIFIED)
	{
		return df_cs("Indexed before rescan");
	}
	if (s == DF_DATE_SOURCE_FILE_NAME) return df_cs("File name");
	if (s == DF_DATE_SOURCE_MEDIA_MANAGER) return df_cs("Media manager .nfo");
	return df_cs("");
}

bool df_shows_own_file_stamp_row(const df_date_pack* dates, df_date_source stamp, int64_t stamp_value)
{
	static const df_date_concept kinds[3] = {
		DF_DATE_CONCEPT_ORIGINAL,
		DF_DATE_CONCEPT_CREATED,
		DF_DATE_CONCEPT_MODIFIED,
	};

	for (size_t i = 0; i < 3; ++i)
	{
		if (df_date_pack_resolved_source(dates, kinds[i]) == stamp)
		{
			return false;
		}
	}

	if (df_date_is_valid(stamp_value))
	{
		const uint64_t stamp_second = whole_seconds(stamp_value);

		for (size_t i = 0; i < 3; ++i)
		{
			const int64_t d = df_date_pack_resolve(dates, kinds[i]);
			if (df_date_is_valid(d) && whole_seconds(d) == stamp_second)
			{
				return false;
			}
		}
	}

	return true;
}
