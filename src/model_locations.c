// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Gazetteer index and reverse geocoding implementation. Loads and indexes the place,
// state and country files, reads records back by offset, and implements bounded coordinate
// attribution, name and id lookup, auto-complete and bounds queries over the KD-tree.

#include "model_locations.h"

#include "app_text.h"
#include "df_async.h"
#include "model_property.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/mapping.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/text/wildcard.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	MAX_LOCATION_COLS = 64
};

static const dd_string countries_file_name = DD_STR("location-countries.txt");
static const dd_string states_file_name = DD_STR("location-states.txt");
static const dd_string places_file_name = DD_STR("location-places.txt");

/* Issue #119: location display-language table. Each entry's array index is its stable bit
   position in a place record's language bitmap (the langmask column). The generator
   (tools/generate_locations.py, LANGUAGE_BITS) writes one localized name per set bit,
   ordered by bit index, immediately after the default name column. NEVER reorder or remove
   entries - bit positions are baked into location-places.txt. Codes are geonames isolanguage
   values (ISO-639-1), which match Diffractor's .po language codes for the shipped UI languages. */
static const dd_string location_language_codes[] = {
	DD_STR("en"), DD_STR("es"), DD_STR("de"), DD_STR("fr"), DD_STR("it"), DD_STR("pt"), DD_STR("nl"), DD_STR("ru"),
	DD_STR("uk"), DD_STR("pl"), DD_STR("cs"), DD_STR("tr"), DD_STR("ja"), DD_STR("ko"), DD_STR("zh"), DD_STR("ar"),
	DD_STR("he"), DD_STR("hi"), DD_STR("th"), DD_STR("vi"), DD_STR("id"), DD_STR("sv"), DD_STR("no"), DD_STR("da"),
	DD_STR("fi"), DD_STR("el"), DD_STR("hu"), DD_STR("ro"), DD_STR("bg"), DD_STR("sr"), DD_STR("hr"), DD_STR("ca"),
};

_Static_assert(sizeof(location_language_codes) / sizeof(location_language_codes[0]) <= 32, "language bitmap is 32-bit");

/* docs/locations.md#place-data: the flags column is fixed width and sits immediately BEFORE the name
   column, because the name is followed by a variable-length run of localized names. Mirrors
   the layout written by tools/generate_locations.py (CityRecord.__str__). */
enum col_index
{
	DF_COL_ID = 0,
	DF_COL_LATITUDE,
	DF_COL_LONGITUDE,
	DF_COL_STATE_CODE,
	DF_COL_COUNTRY_CODE,
	DF_COL_POPULATION,
	DF_COL_LANGMASK,
	DF_COL_FLAGS,
	DF_COL_NAME,
	DF_COL_LEGACY_NAME = DF_COL_FLAGS
};

_Static_assert((int32_t)DF_COL_NAME == DF_LOCATION_CACHE_DEFAULT_NAME_COL,
               "df_location_cache::place_name_col default must match the current layout");

_Static_assert(sizeof(df_location_ngram) == 4, "ngram must be 4 bytes");
_Static_assert(sizeof(df_location_ngram_run) == 8, "ngram_run must be 8 bytes");
_Static_assert(sizeof(df_kd_coordinates) == 24, "kd_coordinates must be 24 bytes");
_Static_assert(sizeof(df_kd_point) == 8, "kd_point must be 8 bytes");
_Static_assert(sizeof(df_kd_payload) == 16, "kd_payload must be 16 bytes");

/* ---- Small helpers ------------------------------------------------------------------------------------------- */

static inline int32_t popcount_u32(uint32_t x)
{
	x = x - ((x >> 1) & 0x55555555u);
	x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
	x = (x + (x >> 4)) & 0x0F0F0F0Fu;
	return (int32_t)((x * 0x01010101u) >> 24);
}

static inline uint32_t code2_lit(char a, char b)
{
	return ((uint32_t)(uint8_t)a << 8) | (uint32_t)(uint8_t)b;
}

static inline uint64_t state_key(uint32_t country_code, uint32_t state_code)
{
	return ((uint64_t)country_code << 32) | (uint64_t)state_code | (UINT64_C(1) << 63);
}

/* ---- CSV entry helpers --------------------------------------------------------------------------------------- */

typedef struct csv_entry
{
	dd_string s;
} csv_entry;

static inline bool csv_is_empty(csv_entry e)
{
	return e.s.len == 0;
}

static inline dd_string csv_interned(csv_entry e)
{
	const dd_string trimmed = txt_str_trim(e.s);
	if (trimmed.len == 0)
	{
		return df_string_empty();
	}
	return df_intern(trimmed);
}

static inline int32_t csv_to_int(csv_entry e)
{
	return txt_to_int(e.s);
}

static inline uint32_t csv_to_code2(csv_entry e)
{
	return df_to_code2(e.s);
}

static inline double csv_to_double(csv_entry e)
{
	return txt_to_double(e.s);
}

static inline float csv_to_float(csv_entry e)
{
	return (float)txt_to_double(e.s);
}

static inline uint32_t csv_to_uint32(csv_entry e)
{
	uint32_t v = 0;
	for (size_t i = 0; i < e.s.len; ++i)
	{
		const uint8_t c = e.s.p[i];
		if (c < '0' || c > '9')
		{
			break;
		}
		v = v * 10u + (uint32_t)(c - '0');
	}
	return v;
}

static int32_t scan_entries(dd_string line, csv_entry entries[MAX_LOCATION_COLS])
{
	memset(entries, 0, sizeof(csv_entry) * MAX_LOCATION_COLS);

	int32_t col_count = 0;
	size_t begin = 0;
	size_t i = 0;

	while (i < line.len)
	{
		if (line.p[i] == '\t' && col_count < MAX_LOCATION_COLS)
		{
			entries[col_count].s = dd_string_make(line.p + begin, i - begin);
			++col_count;
			begin = i + 1;
		}
		++i;
	}

	if (col_count < MAX_LOCATION_COLS)
	{
		entries[col_count].s = dd_string_make(line.p + begin, i - begin);
		++col_count;
	}

	return col_count;
}

/* ---- model_location.h functions implemented here ------------------------------------------------------------- */

int32_t df_location_localized_name_offset(uint32_t langmask, int32_t lang_bit)
{
	if (lang_bit < 0 || lang_bit >= 32)
	{
		return 0;
	}

	const uint32_t bit = UINT32_C(1) << (uint32_t)lang_bit;
	if ((langmask & bit) == 0)
	{
		return 0;
	}

	return 1 + popcount_u32(langmask & (bit - 1u));
}

void df_location_clear(df_location* loc)
{
	LD_CHECK(loc != NULL);
	loc->id = 0;
	loc->place = df_string_empty();
	loc->state = df_string_empty();
	loc->country = df_string_empty();
	df_gps_clear(&loc->position);
	loc->population = 0.0;
	loc->flags = 0;
}

dd_string df_format_distance_km(double km, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	char buf[64];
	int len = 0;

	/* SI symbols, not words, so the string reads the same as the `loc:"London, 10km"` a user types. */
	if (km < 1.0)
	{
		len = snprintf(buf, sizeof buf, "%" PRId64 " m", txt_number_round64(km * 1000.0));
	}
	else if (km < 10.0 && fabs(km - round(km)) > 0.05)
	{
		len = snprintf(buf, sizeof buf, "%.1f km", km);
	}
	else
	{
		len = snprintf(buf, sizeof buf, "%" PRId64 " km", txt_number_round64(km));
	}

	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_qualified_name(const df_location* loc, dd_slice_u8 out)
{
	LD_CHECK(loc != NULL);
	LD_CHECK(out.p != NULL && out.len > 0);

	const df_location_qualification level = df_location_qualification_of(loc);
	dd_string parts[3] = {df_string_empty(), df_string_empty(), df_string_empty()};
	size_t count = 0;

	parts[count++] = loc->place;
	if (level == DF_LOCATION_QUAL_NAME_REGION_COUNTRY)
	{
		parts[count++] = loc->state;
	}
	if (level != DF_LOCATION_QUAL_NAME)
	{
		parts[count++] = loc->country;
	}

	const dd_slice_u8 body = dd_slice_u8_make(out.p, out.len - 1);
	txt_str_out builder = txt_str_out_make(body);
	const dd_string sep = df_cs(", ");

	for (size_t i = 0; i < count; ++i)
	{
		if (parts[i].len == 0)
		{
			continue;
		}

		/* A city-state, or a place whose name equals its region, must not repeat itself. */
		bool repeated = false;
		for (size_t j = 0; j < i && !repeated; ++j)
		{
			repeated = df_text_ieq(parts[j], parts[i]);
		}
		if (repeated)
		{
			continue;
		}

		txt_str_join(&builder, parts[i], sep, false);
	}

	/* A record with no place name -- a country or region hit -- still needs a label. */
	if (builder.len == 0)
	{
		txt_str_join(&builder, loc->state, sep, false);
		txt_str_join(&builder, loc->country, sep, false);
	}

	return df_text_copy(out, txt_str_out_text(&builder));
}

dd_string df_location_str(const df_location* loc, dd_slice_u8 out)
{
	return df_qualified_name(loc, out);
}

dd_string df_gps_str(df_gps g, dd_slice_u8 out)
{
	return df_format_gps_pair(g.latitude, g.longitude, out);
}

void df_gps_decimal_to_dms(double coord, uint32_t* deg, uint32_t* min, uint32_t* sec)
{
	LD_CHECK(deg != NULL && min != NULL && sec != NULL);
	int32_t total_sec = txt_number_round32(coord * 3600.0);
	if (total_sec < 0)
	{
		total_sec = -total_sec;
	}
	*deg = (uint32_t)(total_sec / 3600);
	*min = (uint32_t)((total_sec / 60) % 60);
	*sec = (uint32_t)(total_sec % 60);
}

void df_gps_decimal_to_dms_arr(double coord, uint32_t u[3])
{
	df_gps_decimal_to_dms(coord, &u[0], &u[1], &u[2]);
}

double df_gps_dms_to_decimal(int32_t deg, int32_t min, int32_t sec)
{
	return (double)deg + (double)min / 60.0 + (double)sec / 3600.0;
}

double df_gps_dms_to_decimal_f(double deg, double min, double sec)
{
	return deg + min / 60.0 + sec / 3600.0;
}

double df_location_bearing_degrees(df_gps from, df_gps to)
{
	const double lat1 = df_deg2rad(from.latitude);
	const double lat2 = df_deg2rad(to.latitude);
	const double delta_lon = df_deg2rad(to.longitude - from.longitude);

	const double y = sin(delta_lon) * cos(lat2);
	const double x = cos(lat1) * sin(lat2) - sin(lat1) * cos(lat2) * cos(delta_lon);

	return df_rad2deg(atan2(y, x));
}

dd_string df_bearing_descriptor(const df_located_place* lp, dd_slice_u8 out)
{
	LD_CHECK(lp != NULL);
	LD_CHECK(out.p != NULL && out.len > 0);

	/* docs/locations.md#item-locations: only an item Near a place or Remote gets a bearing. An item that is `at` a
	   place is already answered by the place name, and a bearing there would only add noise. */
	if (lp->attribution == DF_LOCATION_ATTR_NONE || lp->attribution == DF_LOCATION_ATTR_AT)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}

	uint8_t place_buf[DF_NAME_CAP];
	const dd_string place = df_qualified_name(&lp->nearest, dd_slice_of(place_buf, sizeof place_buf));
	if (place.len == 0 || lp->nearest_km <= 0.0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}

	/* tt.compass_points holds the eight abbreviations, north first and clockwise, comma separated.
	   Translators space them out after the comma, so each one has to be trimmed. */
	const int32_t index = df_clamp_i32((int32_t)lp->nearest_bearing, 0, 7);
	dd_string remaining = df_tt(DF_T_COMPASS_POINTS);
	dd_string compass = remaining;

	for (int32_t i = 0; i <= index; ++i)
	{
		const uint8_t* comma = (const uint8_t*)memchr(remaining.p, ',', remaining.len);
		if (comma == NULL)
		{
			compass = remaining;
			break;
		}
		const size_t comma_pos = (size_t)(comma - remaining.p);
		compass = dd_string_make(remaining.p, comma_pos);
		remaining = dd_string_make(remaining.p + comma_pos + 1u, remaining.len - comma_pos - 1u);
	}

	compass = txt_str_trim(compass);

	uint8_t dist_buf[64];
	const dd_string dist_str = df_format_distance_km(lp->nearest_km, dd_slice_of(dist_buf, sizeof dist_buf));

	const df_fmt_arg args_arr[3] = {
		df_arg_text(dist_str),
		df_arg_text(compass),
		df_arg_text(place),
	};
	const df_fmt_args args = {args_arr, 3};
	return df_format(df_tt(DF_T_BEARING_FMT), args, out);
}

dd_string df_attributed_name(const df_located_place* lp, dd_slice_u8 out)
{
	LD_CHECK(lp != NULL);
	LD_CHECK(out.p != NULL && out.len > 0);

	if (!df_located_place_is_located(lp))
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}

	/* `Near` is display honesty: the item still carries that place's identity, so it groups and searches as that
	   place. */
	uint8_t qual_buf[DF_NAME_CAP];
	dd_string result = df_qualified_name(&lp->place, dd_slice_of(qual_buf, sizeof qual_buf));

	if (lp->attribution == DF_LOCATION_ATTR_NEAR)
	{
		result = df_format1(df_tt(DF_T_LOCATION_NEAR_FMT), result, out);
	}
	else
	{
		result = df_text_copy(out, result);
	}

	if (result.len == 0)
	{
		result = df_text_copy(out, df_tt(DF_T_LOCATION_REMOTE));
	}

	return result;
}

/* A sign then a digit or a point: how each number of an ISO 6709 location begins. */
static bool starts_signed_number(dd_string text)
{
	return text.len >= 2 && (text.p[0] == '+' || text.p[0] == '-') &&
	       ((text.p[1] >= '0' && text.p[1] <= '9') || text.p[1] == '.');
}

df_split_location_result df_split_location(dd_string text)
{
	df_split_location_result result;
	memset(&result, 0, sizeof result);

	/* Signed numbers from the start, as ISO 6709 writes them - "+47.6-122.3+56/" - and a coordinate
	   search is typed. A place with two hyphens in its name, Stratford-upon-Avon, is not one: read as
	   numbers, its words made a coordinate of 0, 0. */
	const dd_string trimmed = txt_str_trim(text);
	if (!starts_signed_number(trimmed))
	{
		return result;
	}

	size_t c2 = trimmed.len;
	for (size_t i = 1; i < trimmed.len; ++i)
	{
		if (trimmed.p[i] == '+' || trimmed.p[i] == '-')
		{
			c2 = i;
			break;
		}
	}

	if (c2 < trimmed.len)
	{
		size_t c3 = trimmed.len;
		for (size_t i = c2 + 1; i < trimmed.len; ++i)
		{
			if (trimmed.p[i] == '+' || trimmed.p[i] == '-')
			{
				c3 = i;
				break;
			}
		}

		const dd_string lat = dd_string_make(trimmed.p, c2);
		const dd_string lng = dd_string_make(trimmed.p + c2, c3 - c2);
		const dd_string alt = c3 < trimmed.len ? dd_string_make(trimmed.p + c3, trimmed.len - c3) : df_string_empty();

		bool lat_is_number = true;
		for (size_t i = 1; i < lat.len; ++i)
		{
			const uint8_t c = lat.p[i];
			if (!((c >= '0' && c <= '9') || c == '.'))
			{
				lat_is_number = false;
				break;
			}
		}

		if (lat_is_number && starts_signed_number(lng) && (alt.len == 0 || starts_signed_number(alt)))
		{
			result.x = txt_to_double(lat);
			result.y = txt_to_double(lng);
			result.z = txt_to_double(alt);
			result.success = true;
		}
	}

	return result;
}

/* ---- Mapped line reader & record counter --------------------------------------------------------------------- */

enum
{
	MAPPED_DEFAULT_WINDOW = 4u * 1024u * 1024u,
	MAPPED_MAX_WINDOW = 64u * 1024u * 1024u
};

typedef struct mapped_line_reader
{
	sys_file file;
	sys_mapping window;
	uint64_t window_start;
	uint64_t next;
	uint64_t size;
	uint64_t window_len;
	bool open;
	bool failed;
} mapped_line_reader;

static bool mapped_line_reader_fill(mapped_line_reader* r)
{
	sys_unmap(&r->window);

	const uint64_t rem = r->next < r->size ? (r->size - r->next) : 0;
	const size_t want = rem < r->window_len ? (size_t)rem : (size_t)r->window_len;
	r->window_start = r->next;

	if (want == 0 || sys_map_file(&r->file, r->next, want, &r->window, NULL) != DD_OK || r->window.view.len == 0)
	{
		r->failed = true;
		return false;
	}
	return true;
}

static void mapped_line_reader_open(mapped_line_reader* r, dd_string path)
{
	memset(r, 0, sizeof *r);
	r->window_len = MAPPED_DEFAULT_WINDOW;

	if (path.len == 0)
	{
		return;
	}

	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_READ | SYS_SHARE_DELETE;
	mode.sequential = true;

	if (sys_file_open(path, mode, &r->file, NULL) != DD_OK)
	{
		return;
	}

	if (sys_file_size(&r->file, &r->size, NULL) != DD_OK)
	{
		sys_file_close(&r->file);
		return;
	}

	r->open = true;

	/* A UTF-8 BOM is data to every byte-oriented reader, so it has to be stepped over
	   before the first record rather than trimmed out of the first field later. */
	if (r->size >= 3)
	{
		sys_mapping head;
		memset(&head, 0, sizeof head);
		if (sys_map_file(&r->file, 0, 3, &head, NULL) == DD_OK && head.view.len == 3 && head.view.p[0] == 0xEF &&
		    head.view.p[1] == 0xBB && head.view.p[2] == 0xBF)
		{
			r->next = 3;
		}
		sys_unmap(&head);
	}
}

static void mapped_line_reader_close(mapped_line_reader* r)
{
	sys_unmap(&r->window);
	sys_file_close(&r->file);
	r->open = false;
}

static bool mapped_line_reader_next(mapped_line_reader* r, dd_string* line, uint64_t* offset)
{
	while (r->open && !r->failed && r->next < r->size)
	{
		if (r->window.view.len == 0 || r->next < r->window_start || r->next >= r->window_start + r->window.view.len)
		{
			if (!mapped_line_reader_fill(r))
			{
				break;
			}
		}

		const size_t rel = (size_t)(r->next - r->window_start);
		const uint8_t* const begin = r->window.view.p + rel;
		const size_t remaining = r->window.view.len - rel;
		const uint8_t* const nl = (const uint8_t*)memchr(begin, '\n', remaining);
		const bool at_eof = r->window_start + r->window.view.len >= r->size;

		if (nl == NULL && !at_eof)
		{
			/* The line straddles the window. Re-window from the line start, growing first if a
			   whole window was not enough to hold one line, so this cannot spin. */
			if (r->next == r->window_start)
			{
				if (r->window_len >= MAPPED_MAX_WINDOW)
				{
					r->failed = true;
					break;
				}
				r->window_len *= 2;
			}

			if (!mapped_line_reader_fill(r))
			{
				break;
			}
			continue;
		}

		const uint8_t* const end = nl != NULL ? nl : (begin + remaining);
		*offset = r->next;
		/* Tolerate CRLF even though the shipped files are LF, so a hand-edited file still reads. */
		const size_t len = (size_t)(end - begin);
		const size_t trimmed = (len > 0 && begin[len - 1] == '\r') ? (len - 1) : len;
		*line = dd_string_make(begin, trimmed);
		r->next += (uint64_t)len + (nl != NULL ? 1u : 0u);
		return true;
	}

	return false;
}

/* Counts the records a file holds so the per-record vectors can be sized exactly. */
static size_t count_records(dd_string path)
{
	if (path.len == 0)
	{
		return 0;
	}

	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_READ | SYS_SHARE_DELETE;
	mode.sequential = true;

	sys_file file;
	memset(&file, 0, sizeof file);
	if (sys_file_open(path, mode, &file, NULL) != DD_OK)
	{
		return 0;
	}

	uint64_t size = 0;
	if (sys_file_size(&file, &size, NULL) != DD_OK)
	{
		sys_file_close(&file);
		return 0;
	}

	size_t count = 0;
	bool trailing_bytes = false;

	for (uint64_t at = 0; at < size;)
	{
		const uint64_t rem = size - at;
		const size_t want = rem < MAPPED_DEFAULT_WINDOW ? (size_t)rem : (size_t)MAPPED_DEFAULT_WINDOW;
		sys_mapping span;
		memset(&span, 0, sizeof span);

		if (sys_map_file(&file, at, want, &span, NULL) != DD_OK || span.view.len == 0)
		{
			sys_unmap(&span);
			break;
		}

		const uint8_t* p = span.view.p;
		const uint8_t* const end = span.view.p + span.view.len;

		while (p < end)
		{
			const uint8_t* const nl = (const uint8_t*)memchr(p, '\n', (size_t)(end - p));
			if (nl == NULL)
			{
				break;
			}
			++count;
			p = nl + 1;
		}

		trailing_bytes = p < end;
		at += (uint64_t)span.view.len;
		sys_unmap(&span);
	}

	sys_file_close(&file);
	return count + (trailing_bytes ? 1u : 0u);
}

/* ---- Process-wide country normalization tables --------------------------------------------------------------- */

typedef struct county_norm_entry
{
	dd_string key;   /* interned */
	dd_string value; /* interned */
} county_norm_entry;

static sys_mutex normalize_mutex;
static df_hash county_abbreviations_hash;
static df_array county_abbreviations;
static df_hash county_names_hash;
static df_array county_names;
static bool normalize_initialized;

static void ensure_normalize_init_locked(void)
{
	if (!normalize_initialized)
	{
		df_hash_init(&county_abbreviations_hash);
		df_array_init(&county_abbreviations, sizeof(county_norm_entry));
		df_hash_init(&county_names_hash);
		df_array_init(&county_names, sizeof(county_norm_entry));
		county_abbreviations_hash.alloc = df_alloc_process();
		county_abbreviations.alloc = df_alloc_process();
		county_names_hash.alloc = df_alloc_process();
		county_names.alloc = df_alloc_process();
		normalize_initialized = true;
	}
}

static void norm_map_put(df_hash* h, df_array* a, dd_string key, dd_string value)
{
	if (key.len == 0)
	{
		return;
	}
	const uint64_t k = df_hash_string_nocase(key);
	uint64_t idx = 0;
	if (df_hash_get(h, k, &idx))
	{
		county_norm_entry* e = (county_norm_entry*)df_array_at(a, (size_t)idx);
		e->value = value;
		return;
	}
	const size_t new_idx = a->count;
	county_norm_entry* e = (county_norm_entry*)df_array_push(a);
	if (e == NULL)
	{
		return;
	}
	e->key = key;
	e->value = value;
	/* Best-effort process cache: if OOM, leave unindexed rather than crashing. */
	(void)df_hash_put(h, k, (uint64_t)new_idx);
}

static dd_string norm_map_get(const df_hash* h, const df_array* a, dd_string key)
{
	if (key.len == 0 || h->capacity == 0)
	{
		return key;
	}
	uint64_t idx = 0;
	if (df_hash_get(h, df_hash_string_nocase(key), &idx) && (size_t)idx < a->count)
	{
		const county_norm_entry* e = (const county_norm_entry*)df_array_at(a, (size_t)idx);
		return e->value;
	}
	return key;
}

dd_string df_normalize_county_abbreviation(dd_string country)
{
	sys_mutex_lock_exclusive(&normalize_mutex);
	const dd_string res = norm_map_get(&county_abbreviations_hash, &county_abbreviations, country);
	sys_mutex_unlock_exclusive(&normalize_mutex);
	return res;
}

dd_string df_normalize_county_name(dd_string country)
{
	sys_mutex_lock_exclusive(&normalize_mutex);
	const dd_string res = norm_map_get(&county_names_hash, &county_names, country);
	sys_mutex_unlock_exclusive(&normalize_mutex);
	return res;
}

void df_location_cache_shutdown(void)
{
	sys_mutex_lock_exclusive(&normalize_mutex);
	if (normalize_initialized)
	{
		df_hash_free(&county_abbreviations_hash);
		df_array_free(&county_abbreviations);
		df_hash_free(&county_names_hash);
		df_array_free(&county_names);
		normalize_initialized = false;
	}
	sys_mutex_unlock_exclusive(&normalize_mutex);
}

/* ---- Country codes ------------------------------------------------------------------------------------------- */

/* ISO 3166-1 alpha-2 codes, plus common alpha-3 codes and the UK/USA/UAE aliases. Codes that
   are also ordinary English words (CAN, PER, NOR, FIN, MAR, KEN) are deliberately omitted so
   that unquoted search text is not mistaken for a country. */
static const dd_string country_codes[] = {
	/* clang-format off */
	DD_STR("AD"), DD_STR("AE"), DD_STR("AF"), DD_STR("AG"), DD_STR("AI"), DD_STR("AL"), DD_STR("AM"), DD_STR("AO"),
	DD_STR("AQ"), DD_STR("AR"), DD_STR("AS"), DD_STR("AT"), DD_STR("AU"), DD_STR("AW"), DD_STR("AX"), DD_STR("AZ"),
	DD_STR("BA"), DD_STR("BB"), DD_STR("BD"), DD_STR("BE"), DD_STR("BF"), DD_STR("BG"), DD_STR("BH"), DD_STR("BI"),
	DD_STR("BJ"), DD_STR("BL"), DD_STR("BM"), DD_STR("BN"), DD_STR("BO"), DD_STR("BQ"), DD_STR("BR"), DD_STR("BS"),
	DD_STR("BT"), DD_STR("BV"), DD_STR("BW"), DD_STR("BY"), DD_STR("BZ"),
	DD_STR("CA"), DD_STR("CC"), DD_STR("CD"), DD_STR("CF"), DD_STR("CG"), DD_STR("CH"), DD_STR("CI"), DD_STR("CK"),
	DD_STR("CL"), DD_STR("CM"), DD_STR("CN"), DD_STR("CO"), DD_STR("CR"), DD_STR("CU"), DD_STR("CV"), DD_STR("CW"),
	DD_STR("CX"), DD_STR("CY"), DD_STR("CZ"),
	DD_STR("DE"), DD_STR("DJ"), DD_STR("DK"), DD_STR("DM"), DD_STR("DO"), DD_STR("DZ"),
	DD_STR("EC"), DD_STR("EE"), DD_STR("EG"), DD_STR("EH"), DD_STR("ER"), DD_STR("ES"), DD_STR("ET"),
	DD_STR("FI"), DD_STR("FJ"), DD_STR("FK"), DD_STR("FM"), DD_STR("FO"), DD_STR("FR"),
	DD_STR("GA"), DD_STR("GB"), DD_STR("GD"), DD_STR("GE"), DD_STR("GF"), DD_STR("GG"), DD_STR("GH"), DD_STR("GI"),
	DD_STR("GL"), DD_STR("GM"), DD_STR("GN"), DD_STR("GP"), DD_STR("GQ"), DD_STR("GR"), DD_STR("GS"), DD_STR("GT"),
	DD_STR("GU"), DD_STR("GW"), DD_STR("GY"),
	DD_STR("HK"), DD_STR("HM"), DD_STR("HN"), DD_STR("HR"), DD_STR("HT"), DD_STR("HU"),
	DD_STR("ID"), DD_STR("IE"), DD_STR("IL"), DD_STR("IM"), DD_STR("IN"), DD_STR("IO"), DD_STR("IQ"), DD_STR("IR"),
	DD_STR("IS"), DD_STR("IT"),
	DD_STR("JE"), DD_STR("JM"), DD_STR("JO"), DD_STR("JP"),
	DD_STR("KE"), DD_STR("KG"), DD_STR("KH"), DD_STR("KI"), DD_STR("KM"), DD_STR("KN"), DD_STR("KP"), DD_STR("KR"),
	DD_STR("KW"), DD_STR("KY"), DD_STR("KZ"),
	DD_STR("LA"), DD_STR("LB"), DD_STR("LC"), DD_STR("LI"), DD_STR("LK"), DD_STR("LR"), DD_STR("LS"), DD_STR("LT"),
	DD_STR("LU"), DD_STR("LV"), DD_STR("LY"),
	DD_STR("MA"), DD_STR("MC"), DD_STR("MD"), DD_STR("ME"), DD_STR("MF"), DD_STR("MG"), DD_STR("MH"), DD_STR("MK"),
	DD_STR("ML"), DD_STR("MM"), DD_STR("MN"), DD_STR("MO"), DD_STR("MP"), DD_STR("MQ"), DD_STR("MR"), DD_STR("MS"),
	DD_STR("MT"), DD_STR("MU"), DD_STR("MV"), DD_STR("MW"), DD_STR("MX"), DD_STR("MY"), DD_STR("MZ"),
	DD_STR("NA"), DD_STR("NC"), DD_STR("NE"), DD_STR("NF"), DD_STR("NG"), DD_STR("NI"), DD_STR("NL"), DD_STR("NO"),
	DD_STR("NP"), DD_STR("NR"), DD_STR("NU"), DD_STR("NZ"),
	DD_STR("OM"),
	DD_STR("PA"), DD_STR("PE"), DD_STR("PF"), DD_STR("PG"), DD_STR("PH"), DD_STR("PK"), DD_STR("PL"), DD_STR("PM"),
	DD_STR("PN"), DD_STR("PR"), DD_STR("PS"), DD_STR("PT"), DD_STR("PW"), DD_STR("PY"),
	DD_STR("QA"),
	DD_STR("RE"), DD_STR("RO"), DD_STR("RS"), DD_STR("RU"), DD_STR("RW"),
	DD_STR("SA"), DD_STR("SB"), DD_STR("SC"), DD_STR("SD"), DD_STR("SE"), DD_STR("SG"), DD_STR("SH"), DD_STR("SI"),
	DD_STR("SJ"), DD_STR("SK"), DD_STR("SL"), DD_STR("SM"), DD_STR("SN"), DD_STR("SO"), DD_STR("SR"), DD_STR("SS"),
	DD_STR("ST"), DD_STR("SV"), DD_STR("SX"), DD_STR("SY"), DD_STR("SZ"),
	DD_STR("TC"), DD_STR("TD"), DD_STR("TF"), DD_STR("TG"), DD_STR("TH"), DD_STR("TJ"), DD_STR("TK"), DD_STR("TL"),
	DD_STR("TM"), DD_STR("TN"), DD_STR("TO"), DD_STR("TR"), DD_STR("TT"), DD_STR("TV"), DD_STR("TW"), DD_STR("TZ"),
	DD_STR("UA"), DD_STR("UG"), DD_STR("UM"), DD_STR("US"), DD_STR("UY"), DD_STR("UZ"),
	DD_STR("VA"), DD_STR("VC"), DD_STR("VE"), DD_STR("VG"), DD_STR("VI"), DD_STR("VN"), DD_STR("VU"),
	DD_STR("WF"), DD_STR("WS"),
	DD_STR("YE"), DD_STR("YT"),
	DD_STR("ZA"), DD_STR("ZM"), DD_STR("ZW"),
	DD_STR("UK"), DD_STR("USA"), DD_STR("UAE"),
	DD_STR("ARG"), DD_STR("AUS"), DD_STR("AUT"), DD_STR("BEL"), DD_STR("BGD"), DD_STR("BRA"), DD_STR("CHE"),
	DD_STR("CHL"), DD_STR("CHN"), DD_STR("COL"), DD_STR("CUB"), DD_STR("CYP"), DD_STR("CZE"), DD_STR("DEU"),
	DD_STR("DNK"), DD_STR("DZA"), DD_STR("EGY"), DD_STR("ESP"), DD_STR("ETH"), DD_STR("FRA"), DD_STR("GBR"),
	DD_STR("GHA"), DD_STR("GRC"), DD_STR("HKG"), DD_STR("HRV"), DD_STR("HUN"), DD_STR("IDN"), DD_STR("IND"),
	DD_STR("IRL"), DD_STR("IRN"), DD_STR("IRQ"), DD_STR("ISL"), DD_STR("ISR"), DD_STR("ITA"), DD_STR("JOR"),
	DD_STR("JPN"), DD_STR("KOR"), DD_STR("KWT"), DD_STR("LBN"), DD_STR("LKA"), DD_STR("LUX"), DD_STR("MEX"),
	DD_STR("MLT"), DD_STR("MYS"), DD_STR("NGA"), DD_STR("NLD"), DD_STR("NPL"), DD_STR("NZL"), DD_STR("PAK"),
	DD_STR("PHL"), DD_STR("POL"), DD_STR("PRT"), DD_STR("QAT"), DD_STR("ROU"), DD_STR("RUS"), DD_STR("SAU"),
	DD_STR("SGP"), DD_STR("SRB"), DD_STR("SWE"), DD_STR("THA"), DD_STR("TUN"), DD_STR("TUR"), DD_STR("TWN"),
	DD_STR("TZA"), DD_STR("UGA"), DD_STR("UKR"), DD_STR("VEN"), DD_STR("VNM"), DD_STR("ZAF"),
	/* clang-format on */
};

bool df_is_country_code(dd_string token)
{
	if (token.len < 2 || token.len > 3)
	{
		return false;
	}

	const uint32_t code = df_to_code2(token);
	const size_t count = sizeof(country_codes) / sizeof(country_codes[0]);
	for (size_t i = 0; i < count; ++i)
	{
		if (df_to_code2(country_codes[i]) == code)
		{
			return true;
		}
	}
	return false;
}

/* ---- Ngram helpers ------------------------------------------------------------------------------------------- */

static df_location_ngram ngram_from_string(dd_string r)
{
	df_location_ngram n;
	memset(&n, 0, sizeof n);

	size_t out_i = 0;
	size_t in_pos = 0;

	while (out_i < DF_LOCATION_NGRAM_DEPTH && in_pos < r.len)
	{
		const uint32_t cp = txt_utf8_pop(r, &in_pos);
		n.text[out_i++] = (uint8_t)txt_normalize_for_compare(cp);
	}

	return n;
}

static inline bool ngram_is_possible_match(df_location_ngram self, df_location_ngram other)
{
	return other.text[0] == self.text[0] && (other.text[1] == 0 || other.text[1] == self.text[1]) &&
	       (other.text[2] == 0 || other.text[2] == self.text[2]) &&
	       (other.text[3] == 0 || other.text[3] == self.text[3]);
}

static inline int32_t ngram_cmp(df_location_ngram a, df_location_ngram b)
{
	const int r = memcmp(a.text, b.text, DF_LOCATION_NGRAM_DEPTH);
	return r < 0 ? -1 : (r > 0 ? 1 : 0);
}

static int32_t cmp_place_id(void* ctx, const void* a, const void* b)
{
	const df_kd_payload* payloads = (const df_kd_payload*)ctx;
	const uint32_t ia = payloads[*(const uint32_t*)a].id;
	const uint32_t ib = payloads[*(const uint32_t*)b].id;
	return ia != ib ? (ia < ib ? -1 : 1) : 0;
}

/* One name's n-gram and its place while the place file is read; build_ngram_runs then groups them. */
typedef struct ngram_and_offset
{
	df_location_ngram ngram;
	uint32_t offset;
} ngram_and_offset;

static int32_t cmp_ngram_and_offset(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const ngram_and_offset* na = (const ngram_and_offset*)a;
	const ngram_and_offset* nb = (const ngram_and_offset*)b;
	const int32_t order = ngram_cmp(na->ngram, nb->ngram);
	return order != 0 ? order : (na->offset != nb->offset ? (na->offset < nb->offset ? -1 : 1) : 0);
}

static int32_t cmp_u32(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint32_t ua = *(const uint32_t*)a;
	const uint32_t ub = *(const uint32_t*)b;
	if (ua != ub)
	{
		return ua < ub ? -1 : 1;
	}
	return 0;
}

static void sort_and_unique_u32(df_array* arr)
{
	if (arr->count <= 1)
	{
		return;
	}
	if (df_array_sort(arr, cmp_u32, NULL) != DD_OK)
	{
		return;
	}
	uint32_t* p = (uint32_t*)arr->p;
	size_t write = 1;
	for (size_t i = 1; i < arr->count; ++i)
	{
		if (p[i] != p[write - 1])
		{
			p[write++] = p[i];
		}
	}
	arr->count = write;
}

/* ---- Country and state loading ------------------------------------------------------------------------------- */

typedef struct country_centroid_def
{
	uint8_t a;
	uint8_t b;
	double lat;
	double lon;
} country_centroid_def;

static const country_centroid_def country_centroids[] = {
	{'A', 'W', 12.52088038, -69.98267711},  {'A', 'F', 33.83523073, 66.00473366},
	{'A', 'O', -12.29336054, 17.53736768},  {'A', 'I', 18.2239595, -63.06498927},
	{'A', 'L', 41.14244989, 20.04983396},   {'A', 'X', 60.21488688, 19.95328768},
	{'A', 'D', 42.54229102, 1.56054378},    {'A', 'E', 23.90528188, 54.3001671},
	{'A', 'R', -35.3813488, -65.17980692},  {'A', 'M', 40.28952569, 44.92993276},
	{'A', 'S', -14.30445997, -170.7180258}, {'A', 'Q', -80.50857913, 19.92108951},
	{'T', 'F', -49.24895485, 69.22666758},  {'A', 'G', 17.2774996, -61.79469343},
	{'A', 'U', -25.73288704, 134.4910001},  {'A', 'T', 47.58549439, 14.1264761},
	{'A', 'Z', 40.28827235, 47.54599879},   {'B', 'I', -3.35939666, 29.87512156},
	{'B', 'E', 50.63981576, 4.64065114},    {'B', 'J', 9.6417597, 2.32785254},
	{'B', 'F', 12.26953846, -1.75456601},   {'B', 'D', 23.86731158, 90.23812743},
	{'B', 'G', 42.76890318, 25.21552909},   {'B', 'H', 26.04205135, 50.54196932},
	{'C', 'A', 61.36206324, -98.30777028},  {'B', 'S', 24.29036702, -76.62843038},
	{'B', 'A', 44.17450125, 17.76876733},   {'B', 'L', 17.89880451, -62.84067779},
	{'B', 'Y', 53.53131377, 28.03209307},   {'B', 'Z', 17.20027509, -88.71010486},
	{'B', 'M', 32.31367802, -64.7545589},   {'B', 'O', -16.70814787, -64.68538645},
	{'B', 'R', -10.78777702, -53.09783113}, {'B', 'B', 13.18145428, -59.559797},
	{'B', 'N', 4.51968958, 114.7220304},    {'B', 'T', 27.41106589, 90.40188155},
	{'B', 'W', -22.18403213, 23.79853368},  {'C', 'F', 6.56823297, 20.46826831},
	{'C', 'H', 46.79785878, 8.20867471},    {'C', 'L', -37.73070989, -71.38256213},
	{'C', 'N', 36.56176546, 103.8190735},   {'C', 'I', 7.6284262, -5.5692157},
	{'C', 'M', 5.69109849, 12.73964156},    {'C', 'D', -2.87746289, 23.64396107},
	{'C', 'G', -0.83787463, 15.21965762},   {'C', 'K', -21.21927288, -159.7872422},
	{'C', 'O', 3.91383431, -73.08114582},   {'K', 'M', -11.87783444, 43.68253968},
	{'C', 'V', 15.95523324, -23.9598882},   {'C', 'R', 9.97634464, -84.19208768},
	{'C', 'U', 21.62289528, -79.01605384},  {'C', 'W', 12.19551675, -68.97119369},
	{'K', 'Y', 19.42896497, -80.91213321},  {'C', 'Y', 34.91667211, 33.0060022},
	{'C', 'Z', 49.73341233, 15.31240163},   {'D', 'E', 51.10698181, 10.38578051},
	{'D', 'J', 11.74871806, 42.5606754},    {'D', 'M', 15.4394702, -61.357726},
	{'D', 'K', 55.98125296, 10.02800992},   {'D', 'O', 18.89433082, -70.50568896},
	{'D', 'Z', 28.15893849, 2.61732301},    {'E', 'C', -1.42381612, -78.75201922},
	{'E', 'G', 26.49593311, 29.86190099},   {'E', 'R', 15.36186618, 38.84617011},
	{'E', 'S', 40.24448698, -3.64755047},   {'E', 'E', 58.67192972, 25.54248537},
	{'E', 'T', 8.62278679, 39.60080098},    {'F', 'I', 64.49884603, 26.2746656},
	{'F', 'J', -17.42858032, 165.4519543},  {'F', 'K', -51.74483954, -59.35238956},
	{'F', 'R', 42.17344011, -2.76172945},   {'F', 'O', 62.05385403, -6.88095423},
	{'F', 'M', 7.45246814, 153.2394379},    {'G', 'A', -0.58660025, 11.7886287},
	{'G', 'B', 54.12387156, -2.86563164},   {'G', 'E', 42.16855755, 43.50780252},
	{'G', 'G', 49.46809761, -2.57239064},   {'G', 'H', 7.95345644, -1.21676566},
	{'G', 'N', 10.43621593, -10.94066612},  {'G', 'M', 13.44965244, -15.39601295},
	{'G', 'W', 12.04744948, -14.94972445},  {'G', 'Q', 1.70555135, 10.34137924},
	{'G', 'R', 39.07469623, 22.95555794},   {'G', 'D', 12.11725044, -61.68220189},
	{'G', 'L', 74.71051289, -41.34191127},  {'G', 'T', 15.69403664, -90.36482009},
	{'G', 'U', 13.44165626, 144.7679102},   {'G', 'Y', 4.79378034, -58.98202459},
	{'H', 'K', 22.39827737, 114.1138045},   {'H', 'M', -53.08724656, 73.5205171},
	{'H', 'N', 14.82688165, -86.6151661},   {'H', 'R', 45.08047631, 16.40412899},
	{'H', 'T', 18.93502563, -72.68527509},  {'H', 'U', 47.16277506, 19.39559116},
	{'I', 'D', -2.21505456, 117.2401137},   {'I', 'M', 54.22418911, -4.53873952},
	{'I', 'N', 22.88578212, 79.6119761},    {'I', 'O', -7.33059751, 72.44541229},
	{'I', 'E', 53.1754487, -8.13793569},    {'I', 'R', 32.57503292, 54.27407004},
	{'I', 'Q', 33.03970582, 43.74353149},   {'I', 'S', 64.99575386, -18.57396167},
	{'I', 'L', 31.46110101, 35.00444693},   {'I', 'T', 42.79662641, 12.07001339},
	{'J', 'M', 18.15694878, -77.31482593},  {'J', 'E', 49.21837377, -2.12689938},
	{'J', 'O', 31.24579091, 36.77136104},   {'J', 'P', 37.59230135, 138.0308956},
	{'K', 'Z', 48.15688067, 67.29149357},   {'K', 'E', 0.59988022, 37.79593973},
	{'K', 'G', 41.46221943, 74.54165513},   {'K', 'H', 12.72004786, 104.9069433},
	{'K', 'I', 0.86001503, -45.61110513},   {'K', 'N', 17.2645995, -62.68755265},
	{'K', 'R', 36.38523983, 127.8391609},   {'K', 'W', 29.33431262, 47.58700459},
	{'L', 'A', 18.50217433, 103.7377241},   {'L', 'B', 33.92306631, 35.88016072},
	{'L', 'R', 6.45278492, -9.32207573},    {'L', 'Y', 27.03094495, 18.00866169},
	{'L', 'C', 13.89479481, -60.96969923},  {'L', 'I', 47.13665835, 9.53574312},
	{'L', 'K', 7.61266509, 80.70108238},    {'L', 'S', -29.58003188, 28.22723131},
	{'L', 'T', 55.32610984, 23.88719355},   {'L', 'U', 49.76725361, 6.07182201},
	{'L', 'V', 56.85085163, 24.91235983},   {'M', 'O', 22.22311688, 113.5093212},
	{'M', 'F', 18.08888611, -63.05972851},  {'M', 'A', 29.83762955, -8.45615795},
	{'M', 'C', 43.75274627, 7.40627677},    {'M', 'D', 47.19498804, 28.45673372},
	{'M', 'G', -19.37189587, 46.70473674},  {'M', 'V', 3.7287092, 73.45713004},
	{'M', 'X', 23.94753724, -102.5234517},  {'M', 'H', 7.00376358, 170.3397612},
	{'M', 'K', 41.59530893, 21.68211346},   {'M', 'L', 17.34581581, -3.54269065},
	{'M', 'T', 35.92149632, 14.40523316},   {'M', 'M', 21.18566599, 96.48843321},
	{'M', 'E', 42.78890259, 19.23883939},   {'M', 'N', 46.82681544, 103.0529977},
	{'M', 'P', 15.82927563, 145.6196965},   {'M', 'Z', -17.27381643, 35.53367543},
	{'M', 'R', 20.25736706, -10.34779815},  {'M', 'S', 16.73941406, -62.18518546},
	{'M', 'U', -20.27768704, 57.57120551},  {'M', 'W', -13.21808088, 34.28935599},
	{'M', 'Y', 3.78986846, 109.6976228},    {'N', 'A', -22.13032568, 17.20963567},
	{'N', 'C', -21.29991806, 165.6849237},  {'N', 'E', 17.41912493, 9.38545882},
	{'N', 'F', -29.0514609, 167.9492168},   {'N', 'G', 9.59411452, 8.08943895},
	{'N', 'I', 12.84709429, -85.0305297},   {'N', 'U', -19.04945708, -169.8699468},
	{'N', 'L', 52.1007899, 5.28144793},     {'N', 'O', 68.75015572, 15.34834656},
	{'N', 'P', 28.24891365, 83.9158264},    {'N', 'R', -0.51912639, 166.9325682},
	{'N', 'Z', -41.81113557, 171.4849235},  {'O', 'M', 20.60515333, 56.09166155},
	{'P', 'K', 29.9497515, 69.33957937},    {'P', 'A', 8.51750797, -80.11915156},
	{'P', 'N', -24.36500535, -128.317042},  {'P', 'E', -9.15280381, -74.38242685},
	{'P', 'H', 11.77536778, 122.8839325},   {'P', 'W', 7.28742784, 134.4080797},
	{'P', 'G', -6.46416646, 145.2074475},   {'P', 'L', 52.12759564, 19.39012835},
	{'P', 'R', 18.22813055, -66.47307604},  {'K', 'P', 40.15350311, 127.1924797},
	{'P', 'T', 39.59550671, -8.50104361},   {'P', 'Y', -23.22823913, -58.40013703},
	{'P', 'S', 31.91613893, 35.19628705},   {'P', 'F', -14.72227409, -144.9049439},
	{'Q', 'A', 25.30601188, 51.18479632},   {'R', 'O', 45.85243127, 24.97293039},
	{'R', 'U', 61.98052209, 96.68656112},   {'R', 'W', -1.99033832, 29.91988515},
	{'E', 'H', 24.22956739, -12.21982755},  {'S', 'A', 24.12245841, 44.53686271},
	{'S', 'D', 15.99035669, 29.94046812},   {'S', 'S', 7.30877945, 30.24790002},
	{'S', 'N', 14.36624173, -14.4734924},   {'S', 'G', 1.35876087, 103.8172559},
	{'G', 'S', -54.46488248, -36.43318388}, {'S', 'H', -12.40355951, -9.54779416},
	{'S', 'B', -8.92178022, 159.6328767},   {'S', 'L', 8.56329593, -11.79271247},
	{'S', 'V', 13.73943744, -88.87164469},  {'S', 'M', 43.94186747, 12.45922334},
	{'S', 'O', 4.75062876, 45.70714487},    {'P', 'M', 46.91918789, -56.30319779},
	{'R', 'S', 44.2215032, 20.78958334},    {'S', 'T', 0.44391445, 6.72429658},
	{'S', 'R', 4.13055413, -55.9123457},    {'S', 'K', 48.70547528, 19.47905218},
	{'S', 'I', 46.11554772, 14.80444238},   {'S', 'E', 62.77966519, 16.74558049},
	{'S', 'Z', -26.55843045, 31.4819369},   {'S', 'X', 18.05081728, -63.05713363},
	{'S', 'C', -4.66099094, 55.47603279},   {'S', 'Y', 35.02547389, 38.50788204},
	{'T', 'C', 21.83047572, -71.97387881},  {'T', 'D', 15.33333758, 18.64492513},
	{'T', 'G', 8.52531356, 0.96232845},     {'T', 'H', 15.11815794, 101.0028813},
	{'T', 'J', 38.5304539, 71.01362631},    {'T', 'M', 39.11554137, 59.37100021},
	{'T', 'L', -8.82889162, 125.8443898},   {'T', 'O', -20.42843174, -174.8098734},
	{'T', 'T', 10.45733408, -61.26567923},  {'T', 'N', 34.11956246, 9.55288359},
	{'T', 'R', 39.0616029, 35.16895346},    {'T', 'W', 23.7539928, 120.9542728},
	{'T', 'Z', -6.27565408, 34.81309981},   {'U', 'G', 1.27469299, 32.36907971},
	{'U', 'A', 48.99656673, 31.38326469},   {'U', 'Y', -32.79951534, -56.01807053},
	{'U', 'S', 39.8333333, -98.585522},     {'U', 'Z', 41.75554225, 63.14001528},
	{'V', 'A', 41.90174985, 12.43387177},   {'V', 'C', 13.22472269, -61.20129695},
	{'V', 'E', 7.12422421, -66.18184123},   {'V', 'G', 18.52585755, -64.47146992},
	{'V', 'I', 17.95500624, -64.80301538},  {'V', 'N', 16.6460167, 106.299147},
	{'V', 'U', -16.22640909, 167.6864464},  {'W', 'F', -13.88737039, -177.3483483},
	{'W', 'S', -13.75324346, -172.1648506}, {'Y', 'E', 15.90928005, 47.58676189},
	{'Z', 'A', -29.00034095, 25.08390093},  {'Z', 'M', -13.45824152, 27.77475946},
	{'Z', 'W', -19.00420419, 29.8514412},
};

static df_country* find_country_mut_locked(df_location_cache* self, uint32_t code)
{
	if (code == 0 || self->country_index.capacity == 0)
	{
		return NULL;
	}
	uint64_t idx = 0;
	if (df_hash_get(&self->country_index, (uint64_t)code, &idx) && (size_t)idx < self->countries.count)
	{
		return (df_country*)df_array_at(&self->countries, (size_t)idx);
	}
	return NULL;
}

static const df_country* find_country_locked(const df_location_cache* self, uint32_t code)
{
	if (code == 0 || self->country_index.capacity == 0)
	{
		return NULL;
	}
	uint64_t idx = 0;
	if (df_hash_get(&self->country_index, (uint64_t)code, &idx) && (size_t)idx < self->countries.count)
	{
		return (const df_country*)df_array_at(&self->countries, (size_t)idx);
	}
	return NULL;
}

static dd_string country_state_locked(const df_location_cache* self, uint32_t country_code, uint32_t state_code)
{
	if (country_code == 0 || state_code == 0 || self->state_index.capacity == 0)
	{
		return df_string_empty();
	}
	uint64_t idx = 0;
	if (df_hash_get(&self->state_index, state_key(country_code, state_code), &idx) &&
	    (size_t)idx < self->state_names.count)
	{
		return *(const dd_string*)df_array_at(&self->state_names, (size_t)idx);
	}
	return df_string_empty();
}

static void load_countries(df_location_cache* self)
{
	df_hash abbreviations_hash;
	df_array abbreviations;
	df_hash names_hash;
	df_array names;

	df_hash_init(&abbreviations_hash);
	df_array_init(&abbreviations, sizeof(county_norm_entry));
	df_hash_init(&names_hash);
	df_array_init(&names, sizeof(county_norm_entry));
	abbreviations_hash.alloc = df_alloc_process();
	abbreviations.alloc = df_alloc_process();
	names_hash.alloc = df_alloc_process();
	names.alloc = df_alloc_process();

	/* Records are assigned by code, so a reload would otherwise keep countries the new file no
	   longer has. Cleared before the open test, not inside it, because the normalization maps
	   below are swapped in unconditionally: a failed load has to leave all three empty together
	   rather than a stale country table with no names to match it by. */
	df_array_clear(&self->countries);
	df_hash_clear(&self->country_index);
	df_array_clear(&self->state_names);
	df_hash_clear(&self->state_index);

	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_probe_data_file(countries_file_name, dd_slice_of(path_buf, sizeof path_buf));

	mapped_line_reader file;
	mapped_line_reader_open(&file, path);

	if (file.open)
	{
		csv_entry entries[MAX_LOCATION_COLS];
		dd_string line = df_string_empty();
		uint64_t offset = 0;

		while (mapped_line_reader_next(&file, &line, &offset))
		{
			const int32_t entry_count = scan_entries(line, entries);

			if (entry_count > 1)
			{
				const uint32_t code = csv_to_code2(entries[0]);
				const dd_string code_text = csv_interned(entries[0]);
				const dd_string name = csv_interned(entries[1]);

				/* Issue #119: langmask + localized country names (ordered by bit) precede the
				   untagged search alt names. Localized names feed both display and the
				   abbreviation/name normalization maps so a country can be matched by any name. */
				const uint32_t langmask = csv_to_uint32(entries[2]);
				const int32_t localized_count = popcount_u32(langmask);

				dd_view_string localized_view = {NULL, 0};
				if (localized_count > 0)
				{
					int32_t actual_loc = 0;
					for (int32_t i = 0; i < localized_count && (3 + i) < entry_count; ++i)
					{
						++actual_loc;
					}
					if (actual_loc > 0)
					{
						dd_string* loc_arr = (dd_string*)dd_arena_array(&self->arena, (size_t)actual_loc,
						                                                sizeof(dd_string), _Alignof(dd_string));
						if (loc_arr != NULL)
						{
							for (int32_t i = 0; i < actual_loc; ++i)
							{
								const dd_string localized_name = csv_interned(entries[3 + i]);
								loc_arr[i] = localized_name;
								if (!csv_is_empty(entries[3 + i]))
								{
									norm_map_put(&abbreviations_hash, &abbreviations, localized_name, code_text);
									norm_map_put(&names_hash, &names, localized_name, name);
								}
							}
							localized_view.p = loc_arr;
							localized_view.len = (size_t)actual_loc;
						}
					}
				}

				const int32_t alt_start = 3 + localized_count;
				size_t alt_count = 0;
				for (int32_t i = alt_start; i < entry_count; ++i)
				{
					if (!csv_is_empty(entries[i]))
					{
						++alt_count;
					}
				}

				dd_view_string alt_view = {NULL, 0};
				if (alt_count > 0)
				{
					dd_string* alt_arr = (dd_string*)dd_arena_array(&self->arena, alt_count, sizeof(dd_string),
					                                                _Alignof(dd_string));
					if (alt_arr != NULL)
					{
						size_t w = 0;
						for (int32_t i = alt_start; i < entry_count; ++i)
						{
							if (!csv_is_empty(entries[i]))
							{
								const dd_string alt_name = csv_interned(entries[i]);
								alt_arr[w++] = alt_name;
								norm_map_put(&abbreviations_hash, &abbreviations, alt_name, code_text);
								norm_map_put(&names_hash, &names, alt_name, name);
							}
						}
						alt_view.p = alt_arr;
						alt_view.len = w;
					}
				}

				norm_map_put(&abbreviations_hash, &abbreviations, name, code_text);
				norm_map_put(&names_hash, &names, name, name);
				norm_map_put(&names_hash, &names, code_text, name);

				if (code != 0)
				{
					df_country* existing = find_country_mut_locked(self, code);
					df_country* dst = existing;
					if (dst == NULL)
					{
						const size_t new_idx = self->countries.count;
						dst = (df_country*)df_array_push(&self->countries);
						if (dst != NULL)
						{
							if (df_hash_put(&self->country_index, (uint64_t)code, (uint64_t)new_idx) != DD_OK)
							{
								df_array_remove(&self->countries, new_idx);
								dst = NULL;
							}
						}
					}

					if (dst != NULL)
					{
						*dst = df_country_empty();
						if (code_text.len >= 2)
						{
							dst->code[0] = (char)code_text.p[0];
							dst->code[1] = (char)code_text.p[1];
							dst->code[2] = 0;
						}
						dst->name = name;
						dst->alt_names = alt_view;
						dst->localized = localized_view;
						dst->langmask = langmask;
					}
				}
			}
		}

		const size_t centroid_count = sizeof(country_centroids) / sizeof(country_centroids[0]);
		for (size_t i = 0; i < centroid_count; ++i)
		{
			const uint32_t c_code = code2_lit((char)country_centroids[i].a, (char)country_centroids[i].b);
			df_country* found = find_country_mut_locked(self, c_code);
			if (found != NULL)
			{
				found->centroid = df_gps_make(country_centroids[i].lat, country_centroids[i].lon);
			}
		}
	}

	mapped_line_reader_close(&file);

	sys_mutex_lock_exclusive(&normalize_mutex);
	ensure_normalize_init_locked();
	df_hash old_abbr_h = county_abbreviations_hash;
	df_array old_abbr = county_abbreviations;
	df_hash old_names_h = county_names_hash;
	df_array old_names = county_names;
	county_abbreviations_hash = abbreviations_hash;
	county_abbreviations = abbreviations;
	county_names_hash = names_hash;
	county_names = names;
	sys_mutex_unlock_exclusive(&normalize_mutex);

	df_hash_free(&old_abbr_h);
	df_array_free(&old_abbr);
	df_hash_free(&old_names_h);
	df_array_free(&old_names);
}

static void load_states(df_location_cache* self)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_probe_data_file(states_file_name, dd_slice_of(path_buf, sizeof path_buf));

	mapped_line_reader file;
	mapped_line_reader_open(&file, path);

	if (file.open)
	{
		csv_entry entries[MAX_LOCATION_COLS];
		dd_string line = df_string_empty();
		uint64_t offset = 0;

		while (mapped_line_reader_next(&file, &line, &offset))
		{
			const int32_t entry_count = scan_entries(line, entries);
			if (entry_count == 2)
			{
				const dd_string id = entries[0].s;
				const uint8_t* sep = (const uint8_t*)memchr(id.p, '.', id.len);

				if (sep != NULL)
				{
					const size_t sep_pos = (size_t)(sep - id.p);
					const uint32_t country_code = df_to_code2(dd_string_make(id.p, sep_pos));
					if (find_country_locked(self, country_code) != NULL)
					{
						const uint32_t state_code = df_to_code2(
							dd_string_make(id.p + sep_pos + 1u, id.len - sep_pos - 1u));
						const dd_string state_name = csv_interned(entries[1]);
						if (country_code != 0 && state_code != 0)
						{
							const uint64_t k = state_key(country_code, state_code);
							uint64_t existing_idx = 0;
							if (df_hash_get(&self->state_index, k, &existing_idx))
							{
								dd_string* slot = (dd_string*)df_array_at(&self->state_names, (size_t)existing_idx);
								*slot = state_name;
							}
							else
							{
								const size_t idx = self->state_names.count;
								dd_string* slot = (dd_string*)df_array_push(&self->state_names);
								if (slot != NULL)
								{
									*slot = state_name;
									if (df_hash_put(&self->state_index, k, (uint64_t)idx) != DD_OK)
									{
										df_array_remove(&self->state_names, idx);
									}
								}
							}
						}
					}
				}
			}
		}
	}

	mapped_line_reader_close(&file);
}

/* docs/locations.md#place-data: a record from a current file has an all-digit flags column where a stale
   file has the place name. Detected once per load; a stale file is then read with the legacy
   offsets so it degrades to over-qualified names rather than wrong names. */
static bool is_flags_column(dd_string s)
{
	if (s.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] < '0' || s.p[i] > '9')
		{
			return false;
		}
	}
	return true;
}

static dd_string record_at_locked(const df_location_cache* self, uint32_t offset)
{
	if (self->places_map.view.len == 0 || (size_t)offset >= self->places_map.view.len)
	{
		return df_string_empty();
	}

	const uint8_t* const begin = self->places_map.view.p + offset;
	const size_t remaining = self->places_map.view.len - (size_t)offset;
	const uint8_t* const nl = (const uint8_t*)memchr(begin, '\n', remaining);
	size_t len = nl != NULL ? (size_t)(nl - begin) : remaining;
	if (len > 0 && begin[len - 1] == '\r')
	{
		--len;
	}

	return dd_string_make(begin, len);
}

static df_location build_location_from_entries_locked(const df_location_cache* self,
                                                      const csv_entry entries[MAX_LOCATION_COLS])
{
	const uint32_t country_code = csv_to_code2(entries[DF_COL_COUNTRY_CODE]);
	const df_country* country = find_country_locked(self, country_code);
	const dd_string state = country_state_locked(self, country_code, csv_to_code2(entries[DF_COL_STATE_CODE]));
	const double population = csv_to_double(entries[DF_COL_POPULATION]);
	const int32_t lang_bit = df_location_cache_display_language_bit(self);
	const int32_t name_col = self->place_name_col;

	/* docs/locations.md#place-data: bits 0-1 are the qualification level, bit 2 marks an extent feature.
	   A stale file has no flags column, so the record reads as level 0; df_location treats an
	   absent level conservatively where it matters. */
	const uint32_t flags = name_col == DF_COL_NAME ? csv_to_uint32(entries[DF_COL_FLAGS]) : 0u;

	/* Issue #119: prefer the place name in the selected UI language. langmask has one bit set
	   per localized name that follows the default name column, ordered by bit index; the
	   helper resolves the column offset. Offset 0 means fall back to the default name. */
	dd_string place = csv_interned(entries[name_col]);
	const int32_t offset = df_location_localized_name_offset(csv_to_uint32(entries[DF_COL_LANGMASK]), lang_bit);

	if (offset != 0 && (name_col + offset) < MAX_LOCATION_COLS)
	{
		const dd_string localized = csv_interned(entries[name_col + offset]);
		if (localized.len > 0)
		{
			place = localized;
		}
	}

	df_location loc;
	loc.id = (uint32_t)csv_to_int(entries[DF_COL_ID]);
	loc.place = place;
	loc.state = state;
	loc.country = country != NULL ? df_country_localized_name(country, lang_bit) : df_string_empty();
	loc.position = df_gps_make(csv_to_double(entries[DF_COL_LATITUDE]), csv_to_double(entries[DF_COL_LONGITUDE]));
	loc.population = population;
	loc.flags = flags;
	return loc;
}

static df_location build_location_locked(const df_location_cache* self, uint32_t offset)
{
	const dd_string line = record_at_locked(self, offset);
	if (line.len == 0)
	{
		return df_location_empty();
	}

	csv_entry entries[MAX_LOCATION_COLS];
	if (scan_entries(line, entries) <= 0)
	{
		return df_location_empty();
	}

	return build_location_from_entries_locked(self, entries);
}

/* ---- df_location_cache lifecycle & loading ------------------------------------------------------------------- */

void df_location_cache_init(df_location_cache* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	df_kd_tree_init(&self->tree);
	df_kd_points_init(&self->coords);
	df_array_init(&self->countries, sizeof(df_country));
	df_hash_init(&self->country_index);
	df_array_init(&self->state_names, sizeof(dd_string));
	df_hash_init(&self->state_index);
	dd_arena_init_growable(&self->arena, df_alloc_for(DF_MEMORY_LOCATIONS), 16u * 1024u);
	df_array_init(&self->locations_by_id, sizeof(uint32_t));
	df_array_init(&self->ngram_runs, sizeof(df_location_ngram_run));
	df_array_init(&self->ngram_places, sizeof(uint32_t));
	const dd_allocator* alloc = df_alloc_for(DF_MEMORY_LOCATIONS);
	self->tree.nodes.alloc = alloc;
	self->coords.points.alloc = alloc;
	self->coords.payloads.alloc = alloc;
	self->countries.alloc = alloc;
	self->country_index.alloc = alloc;
	self->state_names.alloc = alloc;
	self->state_index.alloc = alloc;
	self->locations_by_id.alloc = alloc;
	self->ngram_runs.alloc = alloc;
	self->ngram_places.alloc = alloc;
	self->place_name_col = DF_LOCATION_CACHE_DEFAULT_NAME_COL;

	const dd_string path = df_probe_data_file(places_file_name,
	                                          dd_slice_of((uint8_t*)self->locations_path, sizeof self->locations_path));
	self->locations_path_len = path.len;
}

void df_location_cache_free(df_location_cache* self)
{
	LD_CHECK(self != NULL);
	sys_mutex_lock_exclusive(&self->rw);
	sys_atomic_store_u32(&self->index_loaded, 0u);
	sys_unmap(&self->places_map);
	df_kd_tree_free(&self->tree);
	df_kd_points_free(&self->coords);
	df_array_free(&self->countries);
	df_hash_free(&self->country_index);
	df_array_free(&self->state_names);
	df_hash_free(&self->state_index);
	dd_arena_free(&self->arena);
	df_array_free(&self->locations_by_id);
	df_array_free(&self->ngram_runs);
	df_array_free(&self->ngram_places);
	sys_mutex_unlock_exclusive(&self->rw);
}

void df_location_cache_request_stop(df_location_cache* self)
{
	LD_CHECK(self != NULL);
	sys_atomic_store_u32(&self->stop_requested, 1u);
}

void df_location_cache_set_display_language(df_location_cache* self, dd_string code)
{
	LD_CHECK(self != NULL);
	int32_t bit = -1;
	const int32_t count = (int32_t)(sizeof(location_language_codes) / sizeof(location_language_codes[0]));

	for (int32_t i = 0; i < count; ++i)
	{
		if (df_text_ieq(location_language_codes[i], code))
		{
			bit = i;
			break;
		}
	}

	sys_atomic_store_u32(&self->display_lang_bit, (uint32_t)(bit + 1));
}

int32_t df_location_cache_display_language_bit(const df_location_cache* self)
{
	LD_CHECK(self != NULL);
	return (int32_t)sys_atomic_load_u32(&self->display_lang_bit) - 1;
}

bool df_location_cache_is_index_loaded(const df_location_cache* self)
{
	LD_CHECK(self != NULL);
	return sys_atomic_load_u32(&self->index_loaded) != 0u;
}

uint64_t df_location_cache_search_names_version(const df_location_cache* self)
{
	LD_CHECK(self != NULL);
	const uint32_t gen = sys_atomic_load_u32(&self->load_generation);
	const uint32_t lang = (uint32_t)(df_location_cache_display_language_bit(self) + 1);
	return ((uint64_t)gen << 32) | (uint64_t)lang;
}

/* Frees a table's memory for the load to size again; the array keeps the allocator it is counted under. */
static void release_table(df_array* table)
{
	const dd_allocator* alloc = table->alloc;
	df_array_free(table);
	table->alloc = alloc;
}

/* Groups the n-grams of every name into the runs a search reads. A place's names in several languages often start
   alike, and those are one entry. Sizes both arrays exactly, as they are kept for the whole run. */
static dd_status build_ngram_runs(df_location_cache* self, df_array* pairs)
{
	const size_t count = pairs->count;
	if (count == 0)
	{
		return DD_OK;
	}
	dd_status st = df_array_sort(pairs, cmp_ngram_and_offset, NULL);
	if (st != DD_OK)
	{
		return st;
	}

	const ngram_and_offset* items = (const ngram_and_offset*)pairs->p;
	size_t run_count = 1;
	size_t place_count = 1;
	for (size_t i = 1; i < count; ++i)
	{
		const bool new_run = ngram_cmp(items[i].ngram, items[i - 1].ngram) != 0;
		run_count += new_run ? 1u : 0u;
		place_count += new_run || items[i].offset != items[i - 1].offset ? 1u : 0u;
	}

	st = df_array_reserve(&self->ngram_runs, run_count + 1u);
	if (st == DD_OK)
	{
		st = df_array_reserve(&self->ngram_places, place_count);
	}
	if (st != DD_OK)
	{
		return st;
	}

	df_location_ngram_run* runs = (df_location_ngram_run*)self->ngram_runs.p;
	uint32_t* places = (uint32_t*)self->ngram_places.p;
	size_t run_i = 0;
	size_t place_i = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const bool new_run = i == 0 || ngram_cmp(items[i].ngram, items[i - 1].ngram) != 0;
		if (new_run)
		{
			runs[run_i++] = (df_location_ngram_run){items[i].ngram, (uint32_t)place_i};
		}
		if (new_run || items[i].offset != items[i - 1].offset)
		{
			places[place_i++] = items[i].offset;
		}
	}
	runs[run_i] = (df_location_ngram_run){{{0}}, (uint32_t)place_i};
	self->ngram_runs.count = run_count + 1u;
	self->ngram_places.count = place_count;
	return DD_OK;
}

/* Lists the places in id order. Runs after the tree is built, which is what settles their order in coords. */
static dd_status build_places_by_id(df_location_cache* self)
{
	const size_t count = self->coords.payloads.count;
	dd_status st = df_array_reserve(&self->locations_by_id, count);
	if (st != DD_OK || count == 0)
	{
		return st;
	}
	uint32_t* indexes = (uint32_t*)self->locations_by_id.p;
	for (size_t i = 0; i < count; ++i)
	{
		indexes[i] = (uint32_t)i;
	}
	self->locations_by_id.count = count;
	st = df_array_sort(&self->locations_by_id, cmp_place_id, self->coords.payloads.p);
	if (st != DD_OK)
	{
		df_array_clear(&self->locations_by_id);
	}
	return st;
}

void df_location_cache_load_index(df_location_cache* self)
{
	LD_CHECK(self != NULL);
	sys_mutex_lock_exclusive(&self->rw);

	/* A reload tears down what readers were gated on, so retract readiness for its duration. */
	sys_atomic_store_u32(&self->index_loaded, 0u);
	sys_unmap(&self->places_map);

	/* The load appends, so a second call has to start from empty or it would index every record
	   twice and leave lookups resolving to whichever duplicate sorted first. */
	df_kd_points_clear(&self->coords);
	release_table(&self->locations_by_id);
	release_table(&self->ngram_runs);
	release_table(&self->ngram_places);
	dd_arena_free(&self->arena);
	dd_arena_init_growable(&self->arena, df_alloc_for(DF_MEMORY_LOCATIONS), 16u * 1024u);

	load_countries(self);
	load_states(self);

	const dd_string loc_path = dd_string_make((const uint8_t*)self->locations_path, self->locations_path_len);

	/* Created before the scan so the section exists for the whole load. */
	sys_mapping places_map;
	memset(&places_map, 0, sizeof places_map);

	if (loc_path.len > 0)
	{
		sys_open_mode mode;
		memset(&mode, 0, sizeof mode);
		mode.access = SYS_ACCESS_READ;
		mode.disposition = SYS_OPEN_EXISTING;
		mode.share = SYS_SHARE_READ | SYS_SHARE_DELETE;

		sys_file map_file;
		memset(&map_file, 0, sizeof map_file);
		if (sys_file_open(loc_path, mode, &map_file, NULL) == DD_OK)
		{
			if (sys_map_file(&map_file, 0, 0, &places_map, NULL) != DD_OK)
			{
				sys_unmap(&places_map);
			}
			sys_file_close(&map_file);
		}
	}

	df_array ngrams;
	df_array_init(&ngrams, sizeof(ngram_and_offset));
	ngrams.alloc = df_alloc_for(DF_MEMORY_LOCATIONS);

	mapped_line_reader file;
	mapped_line_reader_open(&file, loc_path);

	if (file.open && places_map.view.len > 0)
	{
		const size_t record_count = count_records(loc_path);
		(void)df_kd_points_reserve(&self->coords, record_count);

		enum
		{
			MAX_NGRAM_RESERVE = 8u * 1024u * 1024u
		};
		const size_t capped = record_count < (MAX_NGRAM_RESERVE / 4u) ? record_count : (MAX_NGRAM_RESERVE / 4u);
		(void)df_array_reserve(&ngrams, capped * 4u);

		csv_entry entries[MAX_LOCATION_COLS];
		dd_string line = df_string_empty();
		uint64_t pos = 0;
		bool first_record = true;
		bool abandoned = false;

		while (mapped_line_reader_next(&file, &line, &pos))
		{
			if (sys_atomic_load_u32(&self->stop_requested) != 0u)
			{
				abandoned = true;
				break;
			}

			const int32_t entry_count = scan_entries(line, entries);

			if (first_record)
			{
				first_record = false;

				/* docs/locations.md#place-data: decide the layout once from the first record. A file without
				   the flags column is a stale file, not a supported variant - read it with the
				   legacy offsets so names stay correct, and say so once. */
				self->place_name_col = entry_count > DF_COL_NAME && is_flags_column(entries[DF_COL_FLAGS].s)
				                           ? (int32_t)DF_COL_NAME
				                           : (int32_t)DF_COL_LEGACY_NAME;

				if (self->place_name_col != DF_COL_NAME)
				{
					df_log(df_cs("df_location_cache_load_index"),
					       df_cs("location-places.txt predates the qualification-level column; place names will be "
					             "over-qualified"));
				}
			}

			const uint32_t id = (uint32_t)csv_to_int(entries[DF_COL_ID]);
			const uint32_t country = csv_to_code2(entries[DF_COL_COUNTRY_CODE]);
			const uint32_t offset = (uint32_t)pos;
			const float x = csv_to_float(entries[DF_COL_LATITUDE]);
			const float y = csv_to_float(entries[DF_COL_LONGITUDE]);
			const float population = csv_to_float(entries[DF_COL_POPULATION]);

			if (entry_count <= self->place_name_col || id == 0 || pos > (uint64_t)UINT32_MAX || !isfinite(x) ||
			    !isfinite(y) || fabsf(x) > 90.0f || fabsf(y) > 180.0f)
			{
				continue;
			}

			if (df_kd_points_push(&self->coords, x, y, offset, country, id, population) != DD_OK)
			{
				abandoned = true;
				break;
			}

			const int32_t name_entry_count = entry_count - self->place_name_col;
			const csv_entry* const name_entries = entries + self->place_name_col;

			for (int32_t i = 0; i < name_entry_count; ++i)
			{
				const dd_string r = name_entries[i].s;
				if (r.len > 0)
				{
					ngram_and_offset* ng_rec = (ngram_and_offset*)df_array_push(&ngrams);
					if (ng_rec == NULL)
					{
						abandoned = true;
						break;
					}
					ng_rec->ngram = ngram_from_string(r);
					ng_rec->offset = offset;
				}
			}

			if (abandoned)
			{
				break;
			}
		}

		if (abandoned || !file.open || file.failed)
		{
			df_array_clear(&ngrams);
			df_kd_points_clear(&self->coords);
			sys_unmap(&places_map);
		}
		else
		{
			self->places_map = places_map;
		}
	}
	else
	{
		sys_unmap(&places_map);
	}

	mapped_line_reader_close(&file);

	const dd_status named = build_ngram_runs(self, &ngrams);
	df_array_free(&ngrams);
	(void)df_kd_tree_build(&self->tree, &self->coords);
	const dd_status listed = build_places_by_id(self);
	if (named != DD_OK || listed != DD_OK)
	{
		df_log(df_cs("df_location_cache_load_index"), df_cs("no memory for the place name or id table"));
	}
	sys_atomic_add_u32(&self->load_generation, 1u);
	sys_atomic_store_u32(&self->index_loaded, !df_kd_tree_is_empty(&self->tree) ? 1u : 0u);

	sys_mutex_unlock_exclusive(&self->rw);
}

typedef struct load_index_payload
{
	df_location_cache* cache;
} load_index_payload;

static void load_index_task(dd_view_u8 payload)
{
	if (payload.len != sizeof(load_index_payload))
	{
		return;
	}
	load_index_payload p;
	memcpy(&p, payload.p, sizeof p);
	if (p.cache != NULL)
	{
		df_location_cache_load_index(p.cache);
	}
}

dd_status df_location_cache_post_load_index(df_location_cache* self)
{
	LD_CHECK(self != NULL);
	load_index_payload p = {self};
	return df_async_post(DF_QUEUE_LOCATION, load_index_task, DF_PAYLOAD(p));
}

/* ---- Nearest & spatial queries ------------------------------------------------------------------------------- */

/* docs/locations.md#place-data: a degree of longitude is only a degree of latitude's worth of ground at the
   equator, so a nearest-place search over raw degrees ranks somewhere too far east or west as
   nearer than somewhere just up the road. */
static float lon_scale_at(double latitude)
{
	const double c = cos(df_deg2rad(latitude));
	return (float)(c > 0.05 ? c : 0.05);
}

static double normalize_longitude(double longitude)
{
	while (longitude < -180.0)
	{
		longitude += 360.0;
	}
	while (longitude > 180.0)
	{
		longitude -= 360.0;
	}
	return longitude;
}

double df_location_longitude_span_degrees(double latitude, double max_km)
{
	const double lat_span = max_km / 111.0;
	const double min_lat = (latitude - lat_span) > -90.0 ? (latitude - lat_span) : -90.0;
	const double max_lat = (latitude + lat_span) < 90.0 ? (latitude + lat_span) : 90.0;
	const bool reaches_pole = min_lat <= -90.0 || max_lat >= 90.0;
	const double angular_radius = max_km / 6371.0;
	const double cos_latitude = fabs(cos(df_deg2rad(latitude)));

	if (reaches_pole || cos_latitude <= 1e-12)
	{
		return 180.0;
	}

	const double ratio = sin(angular_radius) / cos_latitude;
	return ratio < 1.0 ? df_rad2deg(asin(ratio)) : 180.0;
}

static df_kd_coordinates find_closest_geo_locked(const df_location_cache* self, double latitude, double longitude)
{
	const df_gps at = df_gps_make(latitude, longitude);
	const float y_scale = lon_scale_at(latitude);
	df_kd_coordinates result;
	memset(&result, 0, sizeof result);
	double best_km = DBL_MAX;

	const double wrapped[3] = {longitude, longitude - 360.0, longitude + 360.0};
	for (size_t i = 0; i < 3; ++i)
	{
		df_kd_coordinates candidate;
		if (!df_kd_tree_find_closest(&self->tree, &self->coords, (float)latitude, (float)wrapped[i], y_scale,
		                             &candidate) ||
		    candidate.id == 0)
		{
			continue;
		}

		const double km = df_gps_distance_km(at, df_gps_make((double)candidate.x, (double)candidate.y));
		if (km < best_km)
		{
			best_km = km;
			result = candidate;
		}
	}

	return result;
}

static df_location find_closest_locked(const df_location_cache* self, double x, double y, df_country_loc* country)
{
	const df_kd_coordinates closest = find_closest_geo_locked(self, x, y);

	if (country != NULL)
	{
		const df_country* found = find_country_locked(self, closest.country);
		if (found != NULL)
		{
			country->code = df_country_code2(found);
			country->name = found->name;
			country->centroid = found->centroid;
		}
		else
		{
			*country = df_country_loc_empty();
		}
	}

	return build_location_locked(self, closest.offset);
}

df_country_loc df_location_cache_find_country(df_location_cache* self, double x, double y)
{
	LD_CHECK(self != NULL);
	sys_mutex_lock_shared(&self->rw);
	const df_kd_coordinates closest = find_closest_geo_locked(self, x, y);
	const df_country* found = find_country_locked(self, closest.country);
	/* NOTE: returns the canonical (English) name deliberately. This feeds the map/heat-map
	   country grouping whose label doubles as a search term; the search must match the canonical
	   country name stored in the index, so it is NOT localized here. */
	df_country_loc res = df_country_loc_empty();
	if (found != NULL)
	{
		res.code = df_country_code2(found);
		res.name = found->name;
		res.centroid = found->centroid;
	}
	sys_mutex_unlock_shared(&self->rw);
	return res;
}

df_location df_location_cache_find_closest(df_location_cache* self, double x, double y, df_country_loc* country)
{
	LD_CHECK(self != NULL);
	sys_mutex_lock_shared(&self->rw);
	const df_location res = find_closest_locked(self, x, y, country);
	sys_mutex_unlock_shared(&self->rw);
	return res;
}

static void collect_within_km_locked(const df_location_cache* self, double x, double y, double max_km,
                                     df_array* candidates)
{
	const double lat_span = max_km / 111.0;
	const double min_lat = (x - lat_span) > -90.0 ? (x - lat_span) : -90.0;
	const double max_lat = (x + lat_span) < 90.0 ? (x + lat_span) : 90.0;
	const double lon_span = df_location_longitude_span_degrees(x, max_km);

	const double min_lon = y - lon_span;
	const double max_lon = y + lon_span;

	if (min_lon < -180.0)
	{
		(void)df_kd_tree_find_in_bounds(&self->tree, &self->coords, (float)min_lat, -180.0f, (float)max_lat,
		                                (float)normalize_longitude(max_lon), candidates);
		(void)df_kd_tree_find_in_bounds(&self->tree, &self->coords, (float)min_lat, (float)normalize_longitude(min_lon),
		                                (float)max_lat, 180.0f, candidates);
	}
	else if (max_lon > 180.0)
	{
		(void)df_kd_tree_find_in_bounds(&self->tree, &self->coords, (float)min_lat, (float)normalize_longitude(min_lon),
		                                (float)max_lat, 180.0f, candidates);
		(void)df_kd_tree_find_in_bounds(&self->tree, &self->coords, (float)min_lat, -180.0f, (float)max_lat,
		                                (float)normalize_longitude(max_lon), candidates);
	}
	else
	{
		(void)df_kd_tree_find_in_bounds(&self->tree, &self->coords, (float)min_lat, (float)min_lon, (float)max_lat,
		                                (float)max_lon, candidates);
	}
}

df_location df_location_cache_find_largest_attributed(df_location_cache* self, double x, double y, double max_km)
{
	LD_CHECK(self != NULL);
	const df_gps at = df_gps_make(x, y);
	if (!df_gps_is_valid(at))
	{
		return df_location_empty();
	}

	sys_mutex_lock_shared(&self->rw);
	if (df_kd_tree_is_empty(&self->tree))
	{
		sys_mutex_unlock_shared(&self->rw);
		return df_location_empty();
	}

	df_array candidates;
	df_array_init(&candidates, sizeof(df_kd_coordinates));
	collect_within_km_locked(self, x, y, max_km, &candidates);

	const df_kd_coordinates* largest = NULL;
	double largest_km = DBL_MAX;

	for (size_t i = 0; i < candidates.count; ++i)
	{
		const df_kd_coordinates* candidate = (const df_kd_coordinates*)df_array_at(&candidates, i);
		const double km = df_gps_distance_km(at, df_gps_make((double)candidate->x, (double)candidate->y));
		const double attr_r = df_location_attribution_radius_km((double)candidate->population);
		const double limit = max_km < attr_r ? max_km : attr_r;
		if (km > limit)
		{
			continue;
		}

		if (largest == NULL || candidate->population > largest->population ||
		    (candidate->population == largest->population && km < largest_km))
		{
			largest = candidate;
			largest_km = km;
		}
	}

	const df_location result = largest != NULL ? build_location_locked(self, largest->offset) : df_location_empty();
	df_array_free(&candidates);
	sys_mutex_unlock_shared(&self->rw);
	return result;
}

df_located_place df_location_cache_find_attributed(df_location_cache* self, double x, double y, df_country_loc* country)
{
	LD_CHECK(self != NULL);
	if (country != NULL)
	{
		*country = df_country_loc_empty();
	}

	df_located_place result;
	memset(&result, 0, sizeof result);
	result.place = df_location_empty();
	result.nearest = df_location_empty();

	const df_gps at = df_gps_make(x, y);
	if (!df_gps_is_valid(at))
	{
		return result;
	}

	sys_mutex_lock_shared(&self->rw);
	if (df_kd_tree_is_empty(&self->tree))
	{
		sys_mutex_unlock_shared(&self->rw);
		return result;
	}

	const df_kd_coordinates closest = find_closest_geo_locked(self, x, y);
	const double closest_km = df_gps_distance_km(at, df_gps_make((double)closest.x, (double)closest.y));

	df_kd_coordinates winner = closest;
	double winner_km = closest_km;
	df_location_attribution attribution = DF_LOCATION_ATTR_REMOTE;

	if (closest_km <= df_location_attribution_radius_km((double)closest.population))
	{
		attribution = DF_LOCATION_ATTR_AT;
	}
	else
	{
		df_array candidates;
		df_array_init(&candidates, sizeof(df_kd_coordinates));
		collect_within_km_locked(self, x, y, DF_LOCATION_MAX_ATTRIBUTION_KM, &candidates);

		double best_at_km = DBL_MAX;
		double best_near_km = DBL_MAX;
		const df_kd_coordinates* best_at = NULL;
		const df_kd_coordinates* best_near = NULL;

		for (size_t i = 0; i < candidates.count; ++i)
		{
			const df_kd_coordinates* candidate = (const df_kd_coordinates*)df_array_at(&candidates, i);
			const double km = df_gps_distance_km(at, df_gps_make((double)candidate->x, (double)candidate->y));
			const double radius = df_location_attribution_radius_km((double)candidate->population);

			if (km <= radius && km < best_at_km)
			{
				best_at_km = km;
				best_at = candidate;
			}
			else if (km <= radius * 3.0 && km < best_near_km)
			{
				best_near_km = km;
				best_near = candidate;
			}
		}

		if (best_at != NULL)
		{
			winner = *best_at;
			winner_km = best_at_km;
			attribution = DF_LOCATION_ATTR_AT;
		}
		else if (best_near != NULL)
		{
			winner = *best_near;
			winner_km = best_near_km;
			attribution = DF_LOCATION_ATTR_NEAR;
		}

		df_array_free(&candidates);
	}

	result.attribution = attribution;
	result.distance_km = attribution == DF_LOCATION_ATTR_REMOTE ? closest_km : winner_km;
	result.nearest_km = closest_km;
	result.nearest_bearing = df_location_bearing_from_degrees(
		df_location_bearing_degrees(df_gps_make((double)closest.x, (double)closest.y), at));

	const uint32_t country_code = attribution == DF_LOCATION_ATTR_REMOTE
	                                  ? (closest_km <= DF_LOCATION_MAX_ATTRIBUTION_KM ? closest.country : 0u)
	                                  : winner.country;

	if (country_code != 0)
	{
		const df_country* found = find_country_locked(self, country_code);
		if (found != NULL)
		{
			if (country != NULL)
			{
				country->code = df_country_code2(found);
				country->name = found->name;
				country->centroid = found->centroid;
			}

			if (attribution == DF_LOCATION_ATTR_REMOTE)
			{
				result.place.country = df_country_localized_name(found, df_location_cache_display_language_bit(self));
			}
		}
	}

	if (self->places_map.view.len > 0)
	{
		result.nearest = build_location_locked(self, closest.offset);

		if (attribution != DF_LOCATION_ATTR_REMOTE)
		{
			result.place = winner.offset == closest.offset ? result.nearest
			                                               : build_location_locked(self, winner.offset);
		}
	}

	sys_mutex_unlock_shared(&self->rw);
	return result;
}

df_location df_location_cache_find_largest(df_location_cache* self, double min_latitude, double min_longitude,
                                           double max_latitude, double max_longitude)
{
	LD_CHECK(self != NULL);
	sys_mutex_lock_shared(&self->rw);

	df_array candidates;
	df_array_init(&candidates, sizeof(df_kd_coordinates));
	(void)df_kd_tree_find_in_bounds(&self->tree, &self->coords, (float)min_latitude, (float)min_longitude,
	                                (float)max_latitude, (float)max_longitude, &candidates);

	const df_kd_coordinates* largest = NULL;
	for (size_t i = 0; i < candidates.count; ++i)
	{
		const df_kd_coordinates* candidate = (const df_kd_coordinates*)df_array_at(&candidates, i);
		if (largest == NULL || candidate->population > largest->population ||
		    (fabsf(candidate->population - largest->population) < 1e-6f && candidate->id < largest->id))
		{
			largest = candidate;
		}
	}

	const df_location result = largest != NULL ? build_location_locked(self, largest->offset) : df_location_empty();
	df_array_free(&candidates);
	sys_mutex_unlock_shared(&self->rw);
	return result;
}

/* ---- ID, name, and autocomplete lookups ---------------------------------------------------------------------- */

df_location df_location_cache_find_by_id(df_location_cache* self, uint32_t id)
{
	LD_CHECK(self != NULL);
	sys_mutex_lock_shared(&self->rw);

	df_location result = df_location_empty();
	const df_kd_payload* payloads = (const df_kd_payload*)self->coords.payloads.p;
	const uint32_t* items = (const uint32_t*)self->locations_by_id.p;
	size_t lo = 0;
	size_t hi = self->locations_by_id.count;

	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (payloads[items[mid]].id < id)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}

	if (lo < self->locations_by_id.count && payloads[items[lo]].id == id)
	{
		result = build_location_locked(self, payloads[items[lo]].offset);
	}

	sys_mutex_unlock_shared(&self->rw);
	return result;
}

static void collect_ngram_matches_locked(const df_location_cache* self, df_location_ngram ngram, df_array* out_offsets)
{
	if (self->ngram_runs.count == 0)
	{
		return;
	}
	const df_location_ngram_run* runs = (const df_location_ngram_run*)self->ngram_runs.p;
	const uint32_t* places = (const uint32_t*)self->ngram_places.p;
	const size_t run_count = self->ngram_runs.count - 1u;
	size_t lo = 0;
	size_t hi = run_count;

	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (ngram_cmp(runs[mid].ngram, ngram) < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}

	hi = lo;
	while (hi < run_count && ngram_is_possible_match(runs[hi].ngram, ngram))
	{
		++hi;
	}
	const size_t first = runs[lo].first;
	const size_t last = runs[hi].first;
	(void)df_array_append(out_offsets, dd_view_of((const uint8_t*)(places + first), (last - first) * sizeof *places));

	sort_and_unique_u32(out_offsets);
}

static bool is_comma_sep(uint8_t c)
{
	return c == ',';
}

static df_location find_named_record(df_location_cache* self, dd_string query, bool require_common_parent)
{
	sys_mutex_lock_shared(&self->rw);

	df_location result = df_location_empty();
	if (query.len == 0)
	{
		sys_mutex_unlock_shared(&self->rw);
		return result;
	}

	dd_string parts_buf[32];
	size_t part_count = 0;
	(void)txt_str_split(query, true, is_comma_sep, dd_slice_string_make(parts_buf, 32), &part_count);

	size_t clean_count = 0;
	for (size_t i = 0; i < part_count && i < 32; ++i)
	{
		const dd_string trimmed = txt_str_trim(parts_buf[i]);
		if (trimmed.len > 0)
		{
			parts_buf[clean_count++] = trimmed;
		}
	}

	if (clean_count == 0)
	{
		sys_mutex_unlock_shared(&self->rw);
		return result;
	}

	const dd_string name = parts_buf[0];

	df_array ngram_matches;
	df_array_init(&ngram_matches, sizeof(uint32_t));
	collect_ngram_matches_locked(self, ngram_from_string(name), &ngram_matches);

	if (self->places_map.view.len == 0)
	{
		df_array_free(&ngram_matches);
		sys_mutex_unlock_shared(&self->rw);
		return result;
	}

	double best_population = -1.0;
	const int32_t lang_bit = df_location_cache_display_language_bit(self);

	for (size_t idx = 0; idx < ngram_matches.count; ++idx)
	{
		const uint32_t line_offset = *(const uint32_t*)df_array_at(&ngram_matches, idx);
		csv_entry entries[MAX_LOCATION_COLS];
		const int32_t entry_count = scan_entries(record_at_locked(self, line_offset), entries);
		if (entry_count <= self->place_name_col)
		{
			continue;
		}

		bool name_matched = false;
		for (int32_t i = self->place_name_col; i < entry_count && !name_matched; ++i)
		{
			name_matched = df_text_ieq(txt_str_trim(entries[i].s), name);
		}
		if (!name_matched)
		{
			continue;
		}

		const uint32_t country_code = csv_to_code2(entries[DF_COL_COUNTRY_CODE]);
		const df_country* country = find_country_locked(self, country_code);
		const dd_string state = country_state_locked(self, country_code, csv_to_code2(entries[DF_COL_STATE_CODE]));
		bool qualifiers_matched = true;

		for (size_t i = 1; i < clean_count && qualifiers_matched; ++i)
		{
			const dd_string qualifier = parts_buf[i];
			qualifiers_matched = df_text_ieq(state, qualifier) ||
			                     df_text_ieq(entries[DF_COL_COUNTRY_CODE].s, qualifier) ||
			                     (country != NULL &&
			                      (df_text_ieq(df_country_localized_name(country, lang_bit), qualifier) ||
			                       df_text_ieq(country->name, qualifier)));
		}

		if (!qualifiers_matched)
		{
			continue;
		}

		if (require_common_parent)
		{
			const uint32_t parent = self->place_name_col == DF_COL_NAME ? (csv_to_uint32(entries[DF_COL_FLAGS]) >> 3)
			                                                            : 0u;
			if (parent == 0u || (result.id != 0u && parent != df_location_enclosing_city(&result)))
			{
				df_array_free(&ngram_matches);
				sys_mutex_unlock_shared(&self->rw);
				return df_location_empty();
			}
		}

		const double population = csv_to_double(entries[DF_COL_POPULATION]);
		if (population > best_population)
		{
			best_population = population;
			result = build_location_from_entries_locked(self, entries);
		}
	}

	df_array_free(&ngram_matches);
	sys_mutex_unlock_shared(&self->rw);
	return result;
}

df_location df_location_cache_find_by_name(df_location_cache* self, dd_string query)
{
	LD_CHECK(self != NULL);
	return find_named_record(self, query, false);
}

uint32_t df_location_cache_find_enclosing_city(df_location_cache* self, dd_string query)
{
	LD_CHECK(self != NULL);
	const df_location loc = find_named_record(self, query, true);
	return df_location_enclosing_city(&loc);
}

bool df_location_cache_find_country_by_code(df_location_cache* self, uint32_t code, df_country* out)
{
	LD_CHECK(self != NULL);
	LD_CHECK(out != NULL);
	sys_mutex_lock_shared(&self->rw);
	const df_country* found = find_country_locked(self, code);
	if (found != NULL)
	{
		*out = *found;
		sys_mutex_unlock_shared(&self->rw);
		return true;
	}
	*out = df_country_empty();
	sys_mutex_unlock_shared(&self->rw);
	return false;
}

dd_string df_location_cache_country_state(df_location_cache* self, uint32_t country_code, uint32_t state_code)
{
	LD_CHECK(self != NULL);
	sys_mutex_lock_shared(&self->rw);
	const dd_string res = country_state_locked(self, country_code, state_code);
	sys_mutex_unlock_shared(&self->rw);
	return res;
}

/* ---- Auto-complete ------------------------------------------------------------------------------------------- */

typedef struct location_match_possible
{
	uint32_t offset;
	df_location_match_part city;
	df_location_match_part state;
	df_location_match_part country;
	double distance_away;
	double population;
	int32_t name_rank;
} location_match_possible;

static int32_t cmp_match_possible(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const location_match_possible* ma = (const location_match_possible*)a;
	const location_match_possible* mb = (const location_match_possible*)b;
	if (ma->name_rank != mb->name_rank)
	{
		return ma->name_rank < mb->name_rank ? -1 : 1;
	}
	if (ma->population != mb->population)
	{
		return ma->population > mb->population ? -1 : 1;
	}
	if (ma->distance_away != mb->distance_away)
	{
		return ma->distance_away < mb->distance_away ? -1 : 1;
	}
	return 0;
}

static void add_highlight(df_location_match_part* part, size_t offset, size_t length)
{
	if (part->highlight_count < DF_LOCATION_MATCH_HIGHLIGHTS_MAX)
	{
		part->highlights[part->highlight_count].offset = offset;
		part->highlights[part->highlight_count].length = length;
		++part->highlight_count;
	}
}

static bool find_match_str(dd_string text, dd_string query, dd_string* text_result,
                           df_location_highlight* highlight_result)
{
	size_t found = 0;
	if (txt_ifind(text, query, &found))
	{
		*text_result = df_is_interned(text) ? text : df_intern(text);
		highlight_result->offset = found;
		highlight_result->length = query.len;
		return true;
	}
	return false;
}

static bool find_match_entries(const csv_entry* entries, int32_t entry_count, dd_string query, dd_string* text_result,
                               df_location_highlight* highlight_result)
{
	for (int32_t i = 0; i < entry_count; ++i)
	{
		if (find_match_str(entries[i].s, query, text_result, highlight_result))
		{
			return true;
		}
	}
	return false;
}

static bool find_match_country(const df_country* country, dd_string query, dd_string* text_result,
                               df_location_highlight* highlight_result)
{
	if (country == NULL)
	{
		return false;
	}
	if (find_match_str(country->name, query, text_result, highlight_result))
	{
		return true;
	}
	if (find_match_str(df_country_code(country), query, text_result, highlight_result))
	{
		return true;
	}
	for (size_t i = 0; i < country->alt_names.len; ++i)
	{
		if (find_match_str(country->alt_names.p[i], query, text_result, highlight_result))
		{
			return true;
		}
	}
	for (size_t i = 0; i < country->localized.len; ++i)
	{
		if (find_match_str(country->localized.p[i], query, text_result, highlight_result))
		{
			return true;
		}
	}
	return false;
}

dd_status df_location_cache_auto_complete(df_location_cache* self, dd_string query, uint32_t max_results,
                                          df_gps default_location, df_array* out)
{
	LD_CHECK(self != NULL);
	LD_CHECK(out != NULL);
	LD_CHECK(out->stride == sizeof(df_location_match));

	sys_mutex_lock_shared(&self->rw);

	df_country_loc closest_country = df_country_loc_empty();
	(void)find_closest_locked(self, default_location.latitude, default_location.longitude, &closest_country);

	uint8_t lower_buf[DF_LINE_CAP];
	size_t lower_len = 0;
	dd_string query_lower = query;
	if (txt_lower_string(query, dd_slice_of(lower_buf, sizeof lower_buf), &lower_len) == DD_OK)
	{
		query_lower = dd_string_make(lower_buf, lower_len);
	}

	dd_string query_parts[32];
	size_t part_count = 0;
	(void)txt_str_split(query_lower, true, NULL, dd_slice_string_make(query_parts, 32), &part_count);
	if (part_count > 32)
	{
		part_count = 32;
	}

	for (size_t i = 0; i < part_count; ++i)
	{
		query_parts[i] = txt_str_trim(query_parts[i]);
	}

	dd_status st = DD_OK;

	if (part_count > 0)
	{
		const bool short_query = part_count == 1 && query_parts[0].len < 3;
		const int32_t lang_bit = df_location_cache_display_language_bit(self);

		if (part_count == 1 && query_parts[0].len == 2)
		{
			const df_country* found_country = find_country_locked(self, df_to_code2(query_parts[0]));
			if (found_country != NULL)
			{
				df_location_match* country_match = (df_location_match*)df_array_push(out);
				if (country_match == NULL)
				{
					sys_mutex_unlock_shared(&self->rw);
					return DD_NO_MEMORY;
				}
				country_match->location = df_location_empty();
				country_match->location.country = df_country_localized_name(found_country, lang_bit);
				country_match->country.text = country_match->location.country;
				add_highlight(&country_match->country, 0, query_parts[0].len);
			}
		}

		df_array ngram_matches;
		df_array_init(&ngram_matches, sizeof(uint32_t));
		collect_ngram_matches_locked(self, ngram_from_string(query_parts[0]), &ngram_matches);

		df_array possible_matches;
		df_array_init(&possible_matches, sizeof(location_match_possible));

		if (self->places_map.view.len > 0)
		{
			for (size_t idx = 0; idx < ngram_matches.count; ++idx)
			{
				const uint32_t line_offset = *(const uint32_t*)df_array_at(&ngram_matches, idx);
				csv_entry entries[MAX_LOCATION_COLS];
				const int32_t entry_count = scan_entries(record_at_locked(self, line_offset), entries);
				const uint32_t country_code = csv_to_code2(entries[DF_COL_COUNTRY_CODE]);
				const df_country* country = find_country_locked(self, country_code);
				const dd_string state = country_state_locked(self, country_code,
				                                             csv_to_code2(entries[DF_COL_STATE_CODE]));
				const bool is_same_country = country != NULL && closest_country.code == df_country_code2(country);
				const int32_t name_col_count = entry_count - self->place_name_col;

				uint32_t match_count = 0;
				location_match_possible possible;
				memset(&possible, 0, sizeof possible);
				possible.name_rank = 2;

				for (size_t p_i = 0; p_i < part_count; ++p_i)
				{
					const dd_string part = query_parts[p_i];
					if (!short_query || is_same_country)
					{
						dd_string text_result = df_string_empty();
						df_location_highlight highlight_result = {0, 0};
						bool has_match = false;

						if (possible.city.text.len == 0)
						{
							if (find_match_entries(entries + self->place_name_col, name_col_count, part, &text_result,
							                       &highlight_result))
							{
								possible.city.text = text_result;
								add_highlight(&possible.city, highlight_result.offset, highlight_result.length);
								match_count += 1;
								has_match = true;
							}
						}
						else if (find_match_str(possible.city.text, part, &text_result, &highlight_result))
						{
							add_highlight(&possible.city, highlight_result.offset, highlight_result.length);
							match_count += 1;
							has_match = true;
						}

						if (!has_match)
						{
							if (possible.country.text.len == 0)
							{
								if (find_match_country(country, part, &text_result, &highlight_result))
								{
									possible.country.text = text_result;
									add_highlight(&possible.country, highlight_result.offset, highlight_result.length);
									match_count += 1;
									has_match = true;
								}
							}
							else if (find_match_str(possible.country.text, part, &text_result, &highlight_result))
							{
								add_highlight(&possible.country, highlight_result.offset, highlight_result.length);
								match_count += 1;
								has_match = true;
							}
						}

						if (!has_match)
						{
							if (possible.state.text.len == 0)
							{
								if (find_match_str(state, part, &text_result, &highlight_result))
								{
									possible.state.text = text_result;
									add_highlight(&possible.state, highlight_result.offset, highlight_result.length);
									match_count += 1;
									has_match = true;
								}
							}
							else if (find_match_str(possible.state.text, part, &text_result, &highlight_result))
							{
								add_highlight(&possible.state, highlight_result.offset, highlight_result.length);
								match_count += 1;
								has_match = true;
							}
						}

						if (!has_match)
						{
							break;
						}
					}
				}

				if (match_count == (uint32_t)part_count)
				{
					const df_gps position = df_gps_make(csv_to_double(entries[DF_COL_LATITUDE]),
					                                    csv_to_double(entries[DF_COL_LONGITUDE]));
					possible.distance_away = df_gps_magnitude_between(default_location, position);
					possible.population = csv_to_double(entries[DF_COL_POPULATION]);

					if (possible.city.text.len > 0)
					{
						const dd_string primary = query_parts[0];
						if (df_text_ieq(possible.city.text, primary))
						{
							possible.name_rank = 0;
						}
						else if (txt_str_starts(possible.city.text, primary))
						{
							possible.name_rank = 1;
						}
					}

					possible.offset = line_offset;
					location_match_possible* slot = (location_match_possible*)df_array_push(&possible_matches);
					if (slot == NULL)
					{
						st = DD_NO_MEMORY;
						break;
					}
					*slot = possible;
				}
			}

			if (st == DD_OK)
			{
				st = df_array_sort(&possible_matches, cmp_match_possible, NULL);
			}

			for (size_t i = 0; st == DD_OK && i < possible_matches.count && out->count < (size_t)max_results; ++i)
			{
				const location_match_possible* possible = (const location_match_possible*)df_array_at(&possible_matches,
				                                                                                      i);
				csv_entry entries[MAX_LOCATION_COLS];
				const int32_t col_count = scan_entries(record_at_locked(self, possible->offset), entries);

				df_location_match* lm = (df_location_match*)df_array_push(out);
				if (lm == NULL)
				{
					st = DD_NO_MEMORY;
					break;
				}

				lm->location = col_count > 0 ? build_location_from_entries_locked(self, entries) : df_location_empty();
				lm->city = possible->city;
				lm->state = possible->state;
				lm->country = possible->country;

				if (lm->city.text.len == 0)
				{
					lm->city.text = lm->location.place;
				}
				if (lm->state.text.len == 0)
				{
					lm->state.text = lm->location.state;
				}
				if (lm->country.text.len == 0)
				{
					lm->country.text = lm->location.country;
				}

				lm->distance_away = possible->distance_away;
			}
		}

		df_array_free(&possible_matches);
		df_array_free(&ngram_matches);
	}

	sys_mutex_unlock_shared(&self->rw);
	return st;
}

/* ---- df_gps_search_names (declared in model_location.h) ---------------------------------------------------- */

typedef struct gps_search_names_cell_entry
{
	df_attribution_cell cell;
	df_gps_search_names_result names;
} gps_search_names_cell_entry;

typedef struct gps_search_names_parent_entry
{
	const uint8_t* place_p;
	size_t place_len;
	const uint8_t* state_p;
	size_t state_len;
	const uint8_t* country_p;
	size_t country_len;
	uint32_t parent_id;
} gps_search_names_parent_entry;

static int32_t cmp_parent_key(const gps_search_names_parent_entry* a, const gps_search_names_parent_entry* b)
{
	if (a->place_p != b->place_p)
	{
		return (uintptr_t)a->place_p < (uintptr_t)b->place_p ? -1 : 1;
	}
	if (a->state_p != b->state_p)
	{
		return (uintptr_t)a->state_p < (uintptr_t)b->state_p ? -1 : 1;
	}
	if (a->country_p != b->country_p)
	{
		return (uintptr_t)a->country_p < (uintptr_t)b->country_p ? -1 : 1;
	}
	return 0;
}

void df_gps_search_names_init(df_gps_search_names* self)
{
	LD_CHECK(self != NULL);
	df_array_init(&self->cells, sizeof(gps_search_names_cell_entry));
	df_array_init(&self->place_parents, sizeof(gps_search_names_parent_entry));
}

void df_gps_search_names_free(df_gps_search_names* self)
{
	LD_CHECK(self != NULL);
	df_array_free(&self->cells);
	df_array_free(&self->place_parents);
}

df_gps_search_names_result df_gps_search_names_at(df_gps_search_names* self, struct df_location_cache* locations,
                                                  df_gps coordinate)
{
	LD_CHECK(self != NULL);
	df_gps_search_names_result empty;
	memset(&empty, 0, sizeof empty);

	if (locations == NULL || !df_gps_is_valid(coordinate) || !df_location_cache_is_index_loaded(locations))
	{
		return empty;
	}

	const df_attribution_cell cell = df_attribution_cell_from_gps(coordinate);
	const gps_search_names_cell_entry* entries = (const gps_search_names_cell_entry*)self->cells.p;
	size_t lo = 0;
	size_t hi = self->cells.count;

	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const int32_t c = df_attribution_cell_cmp(entries[mid].cell, cell);
		if (c < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}

	if (lo < self->cells.count && df_attribution_cell_cmp(entries[lo].cell, cell) == 0)
	{
		return entries[lo].names;
	}

	const double lat = df_clamp_f64(((double)cell.lat + 0.5) * DF_ATTRIBUTION_CELL_DEGREES, -90.0, 90.0);
	const double lon = ((double)cell.lon + 0.5) * DF_ATTRIBUTION_CELL_DEGREES;
	df_country_loc country = df_country_loc_empty();
	const df_located_place local = df_location_cache_find_attributed(locations, lat, lon, &country);

	df_gps_search_names_result result;
	memset(&result, 0, sizeof result);
	result.items[0] = local.place.place;
	result.items[1] = local.place.state;
	result.items[2] = local.place.country;
	result.items[3] = country.name;

	const uint32_t enc = df_location_enclosing_city(&local.place);
	if (local.attribution == DF_LOCATION_ATTR_AT && enc != 0u)
	{
		result.items[4] = df_location_cache_find_by_id(locations, enc).place;
	}

	if (self->cells.count >= 8192u)
	{
		df_array_clear(&self->cells);
		lo = 0;
	}

	gps_search_names_cell_entry* slot = (gps_search_names_cell_entry*)df_array_insert(&self->cells, lo);
	if (slot != NULL)
	{
		slot->cell = cell;
		slot->names = result;
	}

	return result;
}

uint32_t df_gps_search_names_parent_of(df_gps_search_names* self, struct df_location_cache* locations, dd_string place,
                                       dd_string state, dd_string country)
{
	LD_CHECK(self != NULL);
	if (locations == NULL || place.len == 0 || !df_location_cache_is_index_loaded(locations))
	{
		return 0u;
	}

	const dd_string i_place = df_is_interned(place) ? place : df_intern(place);
	const dd_string i_state = state.len > 0 ? (df_is_interned(state) ? state : df_intern(state)) : df_string_empty();
	const dd_string i_country = country.len > 0 ? (df_is_interned(country) ? country : df_intern(country))
	                                            : df_string_empty();

	gps_search_names_parent_entry key;
	memset(&key, 0, sizeof key);
	key.place_p = i_place.p;
	key.place_len = i_place.len;
	key.state_p = i_state.p;
	key.state_len = i_state.len;
	key.country_p = i_country.p;
	key.country_len = i_country.len;

	const gps_search_names_parent_entry* entries = (const gps_search_names_parent_entry*)self->place_parents.p;
	size_t lo = 0;
	size_t hi = self->place_parents.count;

	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const int32_t c = cmp_parent_key(&entries[mid], &key);
		if (c < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}

	if (lo < self->place_parents.count && cmp_parent_key(&entries[lo], &key) == 0)
	{
		return entries[lo].parent_id;
	}

	uint8_t query_buf[DF_LINE_CAP];
	txt_str_out builder = txt_str_out_make(dd_slice_of(query_buf, sizeof query_buf));
	txt_str_out_add(&builder, i_place);
	if (i_state.len > 0)
	{
		txt_str_join(&builder, i_state, df_cs(", "), false);
	}
	if (i_country.len > 0)
	{
		txt_str_join(&builder, i_country, df_cs(", "), false);
	}

	const uint32_t id = df_location_cache_find_enclosing_city(locations, txt_str_out_text(&builder));

	if (self->place_parents.count >= 8192u)
	{
		df_array_clear(&self->place_parents);
		lo = 0;
	}

	gps_search_names_parent_entry* slot = (gps_search_names_parent_entry*)df_array_insert(&self->place_parents, lo);
	if (slot != NULL)
	{
		*slot = key;
		slot->parent_id = id;
	}

	return id;
}
