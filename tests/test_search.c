// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Search query tests. Verifies search parsing, term matching, date matching,
// selectors, file selection, related results, search navigation and prediction.

#include "app.h"
#include "app_icons.h"
#include "app_match.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_text_ids.h"
#include "app_util.h"
#include "crypto.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/sys/encoding.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/text/wildcard.h"
#include "model.h"
#include "model_dates.h"
#include "model_index.h"
#include "model_index_internal.h"
#include "model_items.h"
#include "model_location.h"
#include "model_locations.h"
#include "model_postings.h"
#include "model_property.h"
#include "model_property_ids.h"
#include "model_related.h"
#include "model_search.h"
#include "model_tags.h"
#include "model_tokenizer.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include <stdio.h>
#include <string.h>

/* ---- Static helpers ------------------------------------------------------------------------------------------ */

static bool windows_path_semantics(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static uint8_t preferred_path_sep(void)
{
	return windows_path_semantics() ? (uint8_t)'\\' : (uint8_t)'/';
}

// Path syntax is the vehicle in most of these tests, not the subject: what they constrain - where
// the folder ends, what makes a browse recursive, which part is a wildcard, what a parent is - is
// the same wherever Diffractor runs. This spells the same path for the platform under test, so a
// drive root becomes the filesystem root and separators follow suit.
static dd_string as_platform_path(dd_string windows_form, dd_slice_u8 out)
{
	if (windows_path_semantics())
	{
		return df_text_copy(out, windows_form);
	}
	txt_str_out b = txt_str_out_make(out);
	dd_string w = windows_form;
	// A drive letter names nothing here, so the filesystem root stands in for the drive root.
	if (w.len >= 2 && w.p[1] == ':' && ((w.p[0] | 0x20u) >= 'a' && (w.p[0] | 0x20u) <= 'z'))
	{
		txt_str_out_byte(&b, '/');
		w = dd_string_make(w.p + 2, w.len - 2);
		if (w.len > 0 && (w.p[0] == '\\' || w.p[0] == '/'))
		{
			w = dd_string_make(w.p + 1, w.len - 1);
		}
	}
	for (size_t i = 0; i < w.len; ++i)
	{
		txt_str_out_byte(&b, w.p[i] == '\\' ? (uint8_t)'/' : w.p[i]);
	}
	return txt_str_out_text(&b);
}

static int64_t make_date(int32_t y, int32_t m, int32_t d, int32_t hh, int32_t mm, int32_t ss)
{
	const txt_day day = {y, m, d, hh, mm, ss};
	return (int64_t)txt_date_from_day(day).intervals;
}

static int64_t make_date_ymd(int32_t y, int32_t m, int32_t d)
{
	return make_date(y, m, d, 0, 0, 0);
}

static uint32_t make_days_ymd(int32_t y, int32_t m, int32_t d)
{
	const txt_day day = {y, m, d, 0, 0, 0};
	return txt_date_to_days(txt_date_from_day(day));
}

static dd_string combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s%c%.*s", (int)folder.len, (const char*)folder.p,
	                       (char)preferred_path_sep(), (int)name.len, (const char*)name.p);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static bool copy_file_test(dd_string src, dd_string dst)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result res;
	memset(&res, 0, sizeof res);
	const dd_status s = sys_copy_file(src, dst, NULL, &scratch, &res, NULL);
	dd_arena_free(&scratch);
	return s == DD_OK && !res.cancelled;
}

/* ---- prop_test helper ---------------------------------------------------------------------------------------- */

typedef struct prop_test_ctx
{
	df_index_file f;
	uint32_t now_days;
} prop_test_ctx;

static prop_test_ctx prop_test_init(void)
{
	prop_test_ctx p;
	memset(&p, 0, sizeof p);
	p.f.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	p.f.metadata = df_item_metadata_empty();
	p.now_days = make_days_ymd(2000, 1, 1);
	return p;
}

static void prop_test_tag(prop_test_ctx* p, dd_string s)
{
	p->f.has_metadata = true;
	p->f.metadata.tags = df_interned_of(s);
}

static void prop_test_people(prop_test_ctx* p, dd_view_string names)
{
	char buf[DF_LINE_CAP];
	txt_str_out out = txt_str_out_make(dd_slice_of((uint8_t*)buf, sizeof buf));
	for (size_t i = 0; i < names.len; ++i)
	{
		if (i > 0)
		{
			txt_str_out_byte(&out, ' ');
		}
		char qbuf[DF_LINE_CAP];
		txt_str_out_add(&out, df_quote_term_value(names.p[i], dd_slice_of((uint8_t*)qbuf, sizeof qbuf)));
	}
	p->f.has_metadata = true;
	p->f.metadata.people = df_interned_of(txt_str_out_text(&out));
}

static void prop_test_date(prop_test_ctx* p, int32_t y, int32_t m, int32_t d)
{
	p->f.has_metadata = true;
	df_date_pack_add(&p->f.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date_ymd(y, m, d),
	                 DF_DATE_PACK_NO_OFFSET);
}

static void prop_test_file_created_date(prop_test_ctx* p, int32_t y, int32_t m, int32_t d)
{
	const int64_t dt = make_date_ymd(y, m, d);
	p->f.file_created = dt;
	p->f.file_modified = dt;
}

static void prop_test_digitized(prop_test_ctx* p, int32_t y, int32_t m, int32_t d)
{
	p->f.has_metadata = true;
	df_date_pack_add(&p->f.metadata.dates, DF_DATE_SOURCE_EXIF_DIGITIZED, make_date_ymd(y, m, d),
	                 DF_DATE_PACK_NO_OFFSET);
}

static void prop_test_desc(prop_test_ctx* p, dd_string s)
{
	p->f.has_metadata = true;
	p->f.metadata.description = df_interned_of(s);
}

static void prop_test_genre(prop_test_ctx* p, dd_string s)
{
	p->f.has_metadata = true;
	df_test_set_detail(&p->f.metadata, genre, df_interned_of(s));
}

static void prop_test_rate(prop_test_ctx* p, int16_t n)
{
	p->f.has_metadata = true;
	p->f.metadata.rating = n;
}

static void prop_test_track(prop_test_ctx* p, int16_t n, int16_t of)
{
	p->f.has_metadata = true;
	df_test_set_detail(&p->f.metadata, track, (df_xy16){n, of});
}

static void prop_test_disk(prop_test_ctx* p, int16_t n, int16_t of)
{
	p->f.has_metadata = true;
	df_test_set_detail(&p->f.metadata, disk, (df_xy16){n, of});
}

static void prop_test_episode(prop_test_ctx* p, int16_t n, int16_t of)
{
	p->f.has_metadata = true;
	df_test_set_detail(&p->f.metadata, episode, (df_xy16){n, of});
}

static void prop_test_kind(prop_test_ctx* p, df_media_kind k)
{
	p->f.has_metadata = true;
	p->f.metadata.kind = k;
}

static void prop_test_duration(prop_test_ctx* p, uint16_t s)
{
	p->f.has_metadata = true;
	p->f.metadata.duration = s;
}

static void prop_test_media_position(prop_test_ctx* p, double s)
{
	p->f.has_metadata = true;
	p->f.metadata.media_position = s;
}

static void prop_test_dimensions(prop_test_ctx* p, uint16_t w, uint16_t h)
{
	p->f.has_metadata = true;
	p->f.metadata.width = w;
	p->f.metadata.height = h;
}

static void prop_test_orientation(prop_test_ctx* p, dd_orientation o)
{
	p->f.has_metadata = true;
	p->f.metadata.orientation = o;
}

static void prop_test_iso(prop_test_ctx* p, uint16_t iso)
{
	p->f.has_metadata = true;
	p->f.metadata.iso_speed = iso;
}

static void prop_test_focal_length(prop_test_ctx* p, double mm)
{
	p->f.has_metadata = true;
	p->f.metadata.focal_length = (float)mm;
}

static void prop_test_exposure_time(prop_test_ctx* p, double s)
{
	p->f.has_metadata = true;
	p->f.metadata.exposure_time = (float)s;
}

static void prop_test_audio_sample_rate(prop_test_ctx* p, uint16_t hz)
{
	p->f.has_metadata = true;
	df_test_set_detail(&p->f.metadata, audio_sample_rate, hz);
}

static void prop_test_audio_channels(prop_test_ctx* p, uint8_t channels)
{
	p->f.has_metadata = true;
	df_test_set_detail(&p->f.metadata, audio_channels, channels);
}

static void prop_test_media_type(prop_test_ctx* p, dd_string name)
{
	p->f.ft = df_files_file_type_from_name(name);
}

static bool prop_test_eval(const prop_test_ctx* p, dd_string query)
{
	df_index_file file = p->f;
	df_index_file_calc_search_presence(&file);
	df_search search;
	df_search_init(&search);
	(void)df_search_parse(query, &search);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, &search, p->now_days, NULL, NULL);
	const df_search_result res = df_search_matcher_match_item(&matcher, df_string_empty(), &file);
	df_search_matcher_free(&matcher);
	return df_search_result_is_match(&res);
}

static void prop_test_is_match(dd_test* t, const prop_test_ctx* p, const char* query, const char* file, int line)
{
	df_expect_bool_eq(t, true, prop_test_eval(p, df_cs(query)), query, file, line);
}

static void prop_test_is_not_match(dd_test* t, const prop_test_ctx* p, const char* query, const char* file, int line)
{
	df_expect_bool_eq(t, false, prop_test_eval(p, df_cs(query)), query, file, line);
}

/* ---- Related test helpers ------------------------------------------------------------------------------------ */

static df_index_file make_related_candidate(dd_string name)
{
	df_index_file result;
	memset(&result, 0, sizeof result);
	result.ft = df_files_file_type_from_name(name);
	result.name = df_interned_of(name);
	result.metadata = df_item_metadata_empty();
	result.has_metadata = true;
	return result;
}

static dd_string related_axis_name(df_related_axis axis)
{
	switch (axis)
	{
	case DF_RELATED_AXIS_DUPLICATE: return df_cs("duplicate");
	case DF_RELATED_AXIS_FILM: return df_cs("film");
	case DF_RELATED_AXIS_ALBUM: return df_cs("album");
	case DF_RELATED_AXIS_SERIES: return df_cs("series");
	case DF_RELATED_AXIS_TIME: return df_cs("time");
	case DF_RELATED_AXIS_ON_THIS_DAY: return df_cs("on this day");
	case DF_RELATED_AXIS_LOCATION: return df_cs("location");
	}
	return df_cs("location");
}

static dd_string matched_axis(const df_search_result* match)
{
	return related_axis_name(df_related_axis_of(match->type));
}

typedef struct related_summary_ctx
{
	df_array* found; /* dd_string (interned) */
} related_summary_ctx;

static void related_summary_cb(void* ctx, df_array* items, bool complete)
{
	(void)complete;
	related_summary_ctx* rc = (related_summary_ctx*)ctx;
	for (size_t i = 0; i < items->count; ++i)
	{
		const df_query_item* qi = (const df_query_item*)df_array_at(items, i);
		const dd_string ax = matched_axis(&qi->match);
		const dd_string nm = sys_path_file_name(qi->path);
		char buf[DF_LINE_CAP];
		const int n = snprintf(buf, sizeof buf, "%.*s:%.*s", (int)ax.len, (const char*)ax.p, (int)nm.len,
		                       (const char*)nm.p);
		if (n > 0 && (size_t)n < sizeof buf)
		{
			const dd_string s = df_intern(dd_string_make((const uint8_t*)buf, (size_t)n));
			dd_string* slot = (dd_string*)df_array_push(rc->found);
			if (slot != NULL)
			{
				*slot = s;
			}
		}
	}
}

static int32_t cmp_dd_string_lex(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string* sa = (const dd_string*)a;
	const dd_string* sb = (const dd_string*)b;
	const size_t min_len = sa->len < sb->len ? sa->len : sb->len;
	const int r = min_len > 0 ? memcmp(sa->p, sb->p, min_len) : 0;
	if (r != 0)
	{
		return r;
	}
	return sa->len < sb->len ? -1 : (sa->len > sb->len ? 1 : 0);
}

static dd_status test_array_push_copy(df_array* a, const void* item)
{
	return df_array_append(a, dd_view_u8_make((const uint8_t*)item, a->stride));
}

// Names each result with the relation that earned it, so a related search is asserted on what it
// found and why rather than on a bare count.
static dd_string related_result_summary(df_index_state* index, const df_search* search, dd_slice_u8 out)
{
	df_array found;
	df_array_init(&found, sizeof(dd_string));
	related_summary_ctx rc = {&found};
	df_index_state_query_items(index, search, related_summary_cb, &rc, &df_test_cancel, df_test_cancel_gen,
	                           DF_SEARCH_EXECUTION_AUTOMATIC);
	(void)df_array_sort(&found, cmp_dd_string_lex, NULL);

	txt_str_out b = txt_str_out_make(out);
	for (size_t i = 0; i < found.count; ++i)
	{
		if (i > 0)
		{
			txt_str_out_byte(&b, ' ');
		}
		txt_str_out_add(&b, *(const dd_string*)df_array_at(&found, i));
	}
	df_array_free(&found);
	return txt_str_out_text(&b);
}

static df_related_info make_related_anchor(void)
{
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t p_buf[DF_PATH_CAP];
	const dd_string tf = df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf));
	df_related_info anchor;
	memset(&anchor, 0, sizeof anchor);
	anchor.path = df_intern(combine_path(tf, df_cs("anchor.jpg"), dd_slice_of(p_buf, sizeof p_buf)));
	anchor.name = df_intern(df_cs("anchor.jpg"));
	anchor.ft = df_files_file_type_from_name(df_cs("anchor.jpg"));
	anchor.gps = df_gps_empty();
	anchor.size = 1000;
	anchor.is_loaded = true;
	return anchor;
}

static df_search_result match_related(dd_test* t, const df_related_info* anchor, dd_string name,
                                      const df_index_file* candidate)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t p_buf[DF_PATH_CAP];
		df_search search;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return (df_search_result){0};
	}
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const dd_string path = combine_path(tf, name, dd_slice_of(storage->p_buf, sizeof storage->p_buf));

	df_search_init(&storage->search);
	df_search_set_related(&storage->search, anchor);
	(void)df_search_matcher_init(&storage->matcher, &storage->search, 0, NULL, NULL);
	const df_search_result r = df_search_matcher_match_item(&storage->matcher, path, candidate);
	df_search_matcher_free(&storage->matcher);
	dd_free(t->alloc, storage, sizeof *storage);
	return r;
}

static uint64_t phash_bits(const int32_t* bits, size_t count)
{
	uint64_t result = 0;
	for (size_t i = 0; i < count; ++i)
	{
		result |= UINT64_C(1) << (uint32_t)bits[i];
	}
	return result;
}

/* ---- Search parsing tests ------------------------------------------------------------------------------------ */

static void should_parse_searches(dd_test* t)
{
	df_search date_filter;
	df_search_init(&date_filter);
	(void)df_search_parse(df_cs("2012-09-14"), &date_filter);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, &date_filter, 0, NULL, NULL);

	df_index_file info;
	memset(&info, 0, sizeof info);
	info.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	info.has_metadata = true;
	df_date_pack_add(&info.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date_ymd(2012, 9, 14),
	                 DF_DATE_PACK_NO_OFFSET);
	const df_search_result r1 = df_search_matcher_match_item(&matcher, df_string_empty(), &info);
	df_expect_bool_eq(t, true, df_search_result_is_match(&r1), "date", __FILE__, __LINE__);

	df_date_pack_clear(&info.metadata.dates);
	df_date_pack_add(&info.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date_ymd(2012, 9, 13),
	                 DF_DATE_PACK_NO_OFFSET);
	const df_search_result r2 = df_search_matcher_match_item(&matcher, df_string_empty(), &info);
	df_expect_bool_eq(t, false, df_search_result_is_match(&r2), "date", __FILE__, __LINE__);

	df_search_matcher_free(&matcher);
}

// Group by Date Original keys on the capture-first ladder and Group by Date Created keys on the
// Created concept, so each header has to be answered by its own key and by nothing else: answered by
// the wrong one, a header lists items the cell never counted; answered by neither, it opens empty.
// That is #184 on whichever order loses the rung.
static void should_answer_a_date_group_header_with_its_own_items(dd_test* t)
{
	struct
	{
		df_index_file info;
		df_index_file stamped;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	memset(&storage->info, 0, sizeof storage->info);
	storage->info.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	storage->info.has_metadata = true;

	// A photograph taken in 2019 and written to this disk by an export in 2026 - the ordinary shape
	// of a file whose two dates disagree, and the whole reason Created is an order of its own.
	df_date_pack_add(&storage->info.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date_ymd(2019, 5, 4),
	                 DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add(&storage->info.metadata.dates, DF_DATE_SOURCE_XMP_CREATE, make_date_ymd(2026, 8, 19),
	                 DF_DATE_PACK_NO_OFFSET);

	df_expect_date_eq(t, make_date_ymd(2019, 5, 4), df_date_pack_original(&storage->info.metadata.dates),
	                  "the shutter is Original", __FILE__, __LINE__);
	df_expect_date_eq(t, make_date_ymd(2026, 8, 19), df_date_pack_created(&storage->info.metadata.dates),
	                  "and the export is Created", __FILE__, __LINE__);

	// Day zero is the whole month, which is what a group header stands for.
	struct header_probe
	{
		int32_t month;
		int32_t year;
		df_date_parts_prop target;
		bool expected;
		const char* msg;
	};
	const struct header_probe info_probes[] = {
		{5, 2019, DF_DATE_PARTS_ORIGINAL, true, "the Original header lists it"},
		{8, 2026, DF_DATE_PARTS_CREATED, true, "the Created header lists it"},
		// The two probes that pin the split. While the targets were one word both of these matched, so
		// each header listed the other's items and the two orders were the same order.
		{8, 2026, DF_DATE_PARTS_ORIGINAL, false, "the Original header does not list the export month"},
		{5, 2019, DF_DATE_PARTS_CREATED, false, "the Created header does not list the shutter month"},
		// Still a date test, not a date-shaped wildcard.
		{7, 2022, DF_DATE_PARTS_ORIGINAL, false, "a month neither date names lists nothing"},
	};
	for (size_t i = 0; i < sizeof info_probes / sizeof info_probes[0]; ++i)
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_add_day(&s, 0, info_probes[i].month, info_probes[i].year, info_probes[i].target);
		df_search_matcher m;
		(void)df_search_matcher_init(&m, &s, 0, NULL, NULL);
		const df_search_result r = df_search_matcher_match_item(&m, df_string_empty(), &storage->info);
		df_expect_bool_eq(t, info_probes[i].expected, df_search_result_is_match(&r), info_probes[i].msg, __FILE__,
		                  __LINE__);
		df_search_matcher_free(&m);
	}

	// Where the concept has no tag the header is drawn from the filesystem stamp, so the stamp has
	// to answer that order - and only that order, or Created reaches back into the shutter time.
	memset(&storage->stamped, 0, sizeof storage->stamped);
	storage->stamped.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	storage->stamped.has_metadata = true;
	df_date_pack_add(&storage->stamped.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date_ymd(2019, 5, 4),
	                 DF_DATE_PACK_NO_OFFSET);
	storage->stamped.file_created = make_date_ymd(2021, 3, 9);

	df_expect_bool_eq(t, false, df_date_is_valid(df_date_pack_created(&storage->stamped.metadata.dates)),
	                  "no tag names a creation date", __FILE__, __LINE__);

	// Derived rather than written out: the group key converts the stamp to local, so the month the
	// header carries depends on the machine and hard-coding one would pin nothing off UTC.
	int64_t local_stamp = 0;
	(void)sys_utc_to_local(storage->stamped.file_created, &local_stamp);
	const txt_day stamp_parts = txt_date_to_day((txt_date){(uint64_t)local_stamp});

	const struct header_probe stamp_probes[] = {
		{stamp_parts.month, stamp_parts.year, DF_DATE_PARTS_CREATED, true,
	     "the Created header drawn from the stamp lists it"},
		{5, 2019, DF_DATE_PARTS_ORIGINAL, true, "and its Original header lists it too"},
		{5, 2019, DF_DATE_PARTS_CREATED, false, "while Created still does not reach the shutter time"},
	};
	for (size_t i = 0; i < sizeof stamp_probes / sizeof stamp_probes[0]; ++i)
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_add_day(&s, 0, stamp_probes[i].month, stamp_probes[i].year, stamp_probes[i].target);
		df_search_matcher m;
		(void)df_search_matcher_init(&m, &s, 0, NULL, NULL);
		const df_search_result r = df_search_matcher_match_item(&m, df_string_empty(), &storage->stamped);
		df_expect_bool_eq(t, stamp_probes[i].expected, df_search_result_is_match(&r), stamp_probes[i].msg, __FILE__,
		                  __LINE__);
		df_search_matcher_free(&m);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_calculate_safe_presence_requirements(dd_test* t)
{
	const uint32_t photo_bit = df_file_group_search_presence_bit(&df_file_group_photo);
	const uint32_t video_bit = df_file_group_search_presence_bit(&df_file_group_video);

	const struct
	{
		const char* query;
		uint32_t expected;
		const char* msg;
	} cases[] = {
		{"@photo", photo_bit, "positive media type is required"},
		{"-@photo", 0u, "negated media type cannot be required"},
		{"@photo or @video", 0u, "OR branches have no individually required bit"},
		{"@photo @video", photo_bit | video_bit, "positive conjunction requires every media bit"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs(cases[i].query), &s);
		df_expect_u32_eq(t, cases[i].expected, df_search_calc_required_presence(&s), cases[i].msg, __FILE__, __LINE__);
	}
}

static void should_update_duplicate_search_presence(dd_test* t)
{
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (!DD_EXPECT(t, folder != NULL))
	{
		return;
	}
	df_index_file* files = df_index_folder_files_to_fill(folder);
	files[0].ft = df_files_file_type_from_name(df_cs("test.jpg"));
	df_index_file_calc_search_presence(&files[0]);
	df_index_folder_reset_search_presence(folder);

	df_search duplicate_search;
	df_search_init(&duplicate_search);
	(void)df_search_parse(df_cs("@duplicates"), &duplicate_search);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, &duplicate_search, 0, NULL, NULL);

	df_expect_bool_eq(t, false, df_search_matcher_can_contain(&matcher, files[0].search_presence),
	                  "initial item presence", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_search_matcher_can_contain(&matcher, folder->search_presence_summary),
	                  "initial folder presence", __FILE__, __LINE__);

	files[0].duplicates = (df_duplicate_info){.group = 7, .count = 2};
	df_index_file_calc_search_presence(&files[0]);
	df_index_folder_recompute_presence_summary(folder);
	df_expect_bool_eq(t, true, df_search_matcher_can_contain(&matcher, files[0].search_presence), "added item presence",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_matcher_can_contain(&matcher, folder->search_presence_summary),
	                  "added folder presence", __FILE__, __LINE__);
	const df_search_result r1 = df_search_matcher_match_item(&matcher, df_string_empty(), &files[0]);
	df_expect_bool_eq(t, true, df_search_result_is_match(&r1), "added exact duplicate state", __FILE__, __LINE__);

	const df_search_presence_mask prev_summary = folder->search_presence_summary;
	files[0].duplicates = (df_duplicate_info){0};
	df_index_file_calc_search_presence(&files[0]);
	folder->search_presence_summary = prev_summary;
	df_expect_bool_eq(t, false, df_search_matcher_can_contain(&matcher, files[0].search_presence),
	                  "removed item presence", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_matcher_can_contain(&matcher, folder->search_presence_summary),
	                  "safe stale folder presence", __FILE__, __LINE__);
	const df_search_result r2 = df_search_matcher_match_item(&matcher, df_string_empty(), &files[0]);
	df_expect_bool_eq(t, false, df_search_result_is_match(&r2), "removed exact duplicate state", __FILE__, __LINE__);

	df_search_matcher_free(&matcher);
	df_index_folder_release(folder);
}

// Issue #265 - a folder's copies are `duplicates:` and its path, which reads back as itself and finds only the copy
// sets the index says the folder shares with another folder; `@duplicates` is left as it was.
static void should_read_a_folders_copies_back_as_itself(dd_test* t)
{
	struct
	{
		char typed_buf[DF_PATH_CAP];
		df_search made;
		df_search parsed;
		df_search at_dups;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string folder = windows_path_semantics() ? df_cs("C:\\Pictures\\2020-07-10")
	                                                  : df_cs("/home/someone/2020-07-10");
	const int tn = snprintf(storage->typed_buf, sizeof storage->typed_buf, "duplicates:\"%.*s\"", (int)folder.len,
	                        (const char*)folder.p);
	const dd_string typed = dd_string_make((const uint8_t*)storage->typed_buf, (size_t)tn);

	storage->made = df_copies_elsewhere_search(folder);
	char made_buf[DF_LINE_CAP];
	df_expect_text_ieq(t, typed, df_search_text(&storage->made, dd_slice_of((uint8_t*)made_buf, sizeof made_buf)),
	                   "the search the footer opens reads as typed", __FILE__, __LINE__);

	df_search_init(&storage->parsed);
	(void)df_search_parse(typed, &storage->parsed);
	df_expect_bool_eq(t, true,
	                  storage->parsed.term_count == 1 && storage->parsed.terms[0].type == DF_SEARCH_TERM_DUPLICATE,
	                  "one duplicates term", __FILE__, __LINE__);
	if (storage->parsed.term_count >= 1)
	{
		df_expect_text_ieq(t, folder, storage->parsed.terms[0].text, "naming the folder", __FILE__, __LINE__);
	}
	char fmt_buf[DF_LINE_CAP];
	df_expect_text_ieq(t, typed,
	                   df_search_format_terms(&storage->parsed, dd_slice_of((uint8_t*)fmt_buf, sizeof fmt_buf)),
	                   "which reads back as itself", __FILE__, __LINE__);

	df_search_init(&storage->at_dups);
	(void)df_search_parse(df_cs("@duplicates"), &storage->at_dups);
	char at_buf[DF_LINE_CAP];
	df_expect_text_ieq(t, df_cs("@duplicates"),
	                   df_search_format_terms(&storage->at_dups, dd_slice_of((uint8_t*)at_buf, sizeof at_buf)),
	                   "@duplicates is unchanged", __FILE__, __LINE__);

	df_index_folder* holder = df_index_folder_make(1, 0);
	if (!DD_EXPECT(t, holder != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_index_file* files = df_index_folder_files_to_fill(holder);
	files[0].ft = df_files_file_type_from_name(df_cs("copy.jpg"));
	files[0].duplicates = (df_duplicate_info){.group = 7, .count = 2};
	df_index_file_calc_search_presence(&files[0]);
	df_index_folder_recompute_presence_summary(holder);

	(void)df_search_matcher_init(&storage->matcher, &storage->parsed, 0, NULL, NULL);
	const df_search_result r1 = df_search_matcher_match_item(&storage->matcher, df_string_empty(), &files[0]);
	df_expect_bool_eq(t, false, df_search_result_is_match(&r1), "nothing before the index names the sets", __FILE__,
	                  __LINE__);

	const uint32_t g7[] = {7};
	(void)df_search_matcher_copy_groups(&storage->matcher, folder, (dd_view_u32){g7, 1});
	const df_search_result r2 = df_search_matcher_match_item(&storage->matcher, df_string_empty(), &files[0]);
	df_expect_bool_eq(t, true, df_search_result_is_match(&r2), "a copy in a set the folder shares", __FILE__, __LINE__);

	const uint32_t g8[] = {8};
	(void)df_search_matcher_copy_groups(&storage->matcher, folder, (dd_view_u32){g8, 1});
	const df_search_result r3 = df_search_matcher_match_item(&storage->matcher, df_string_empty(), &files[0]);
	df_expect_bool_eq(t, false, df_search_result_is_match(&r3), "and not one in another set", __FILE__, __LINE__);

	df_search_matcher_free(&storage->matcher);
	df_index_folder_release(holder);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_search_boolean_presence_terms(dd_test* t)
{
	df_test_shared_context* stc = df_test_shared_context_get(t);

	const int32_t photos = df_count_search_results_query(&stc->test_index, df_cs("@photo"));
	const int32_t videos = df_count_search_results_query(&stc->test_index, df_cs("@video"));

	// The positive media term keeps these comparisons file-only (a bare negative term
	// can also match folders). These identities verify that the bitmap prefilter does
	// not discard files before the exact Boolean matcher sees them.
	df_expect_i32_eq(t, photos, df_count_search_results_query(&stc->test_index, df_cs("@photo -@video")),
	                 "negated media search", __FILE__, __LINE__);
	df_expect_i32_eq(t, photos + videos, df_count_search_results_query(&stc->test_index, df_cs("@photo or @video")),
	                 "OR media search", __FILE__, __LINE__);

	const int32_t duplicate_photos = df_count_search_results_query(&stc->test_index, df_cs("@photo @duplicates"));
	df_expect_i32_eq(t, photos - duplicate_photos,
	                 df_count_search_results_query(&stc->test_index, df_cs("@photo -@duplicates")),
	                 "negated duplicate search", __FILE__, __LINE__);
}

static void should_match_terms(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("aaa"));
		prop_test_is_match(t, &p, "#aaa", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#bbb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "-#bbb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "!#bbb", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "-#aaa", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "!#aaa", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#aaa or #bbb", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#aaa and #bbb", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#aaa #bbb", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("bbb"));
		prop_test_is_not_match(t, &p, "#aaa", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#bbb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#aaa or #bbb", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("'aa bb'"));
		prop_test_is_not_match(t, &p, "#aaa", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#bb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#'aa bb'", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("aaa bbb"));
		prop_test_is_match(t, &p, "#aaa", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#bbb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#aaa or #bbb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#aaa and #bbb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#aaa #bbb", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#aaa !#bbb", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 4);
		prop_test_is_match(t, &p, "rate:4", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "4", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">= 4", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "> 4", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">3", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "3 | 4", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "3 or 4", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "3 and 4", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_desc(&p, df_cs("one two three"));
		prop_test_is_match(t, &p, "two", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "one two", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "two three", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "'two three'", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "'one three'", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 1999, 12, 27);
		prop_test_is_match(t, &p, "age:5", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "age:10", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "age:1", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "age:2", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2000, 1, 1);
		prop_test_is_match(t, &p, "age:1", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "age:5", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "-age:5", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "!age:5", __FILE__, __LINE__);
	}
	// original: is the capture-first ladder the tile shows and Group by Date Original keys on;
	// created: is the Created concept alone. A file carrying only a shutter time answers the first
	// and not the second, which is what stops the two words being synonyms.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("aaa"));
		prop_test_date(&p, 2000, 1, 1);
		prop_test_is_match(t, &p, "#aaa age:1", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#aaa original:2000-jan", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "original:2000-feb", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#bbb original:2000-jan", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "created:2000-jan", __FILE__, __LINE__);
	}
	// The reverse asymmetry: the shutter time answers original: and the filesystem stamp behind it
	// answers created:, so neither word reaches the other's date.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_file_created_date(&p, 2000, 1, 1);
		prop_test_date(&p, 1999, 5, 25);
		prop_test_is_match(t, &p, "original:1999-may", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "original:1998-mar", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "created:1999-may", __FILE__, __LINE__);
	}
	// With no metadata date at all both ladders fall back to the same stamp, which is what keeps a
	// header drawn from it clickable under either order.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_file_created_date(&p, 2000, 1, 1);
		prop_test_is_match(t, &p, "age:10", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "created:2000-jan", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "original:2000-jan", __FILE__, __LINE__);
	}
}

static bool search_terms_eq(const df_search* a, const df_search* b)
{
	if (a->term_count != b->term_count)
	{
		return false;
	}
	for (size_t i = 0; i < a->term_count; ++i)
	{
		if (!df_search_term_eq(&a->terms[i], &b->terms[i]))
		{
			return false;
		}
	}
	return true;
}

// docs/product.md#navigation-and-search: a year and a month find that month whether the month is named or, after a
// dash, numbered with or without its leading zero - one search, so the same items, the same prediction and the same
// line saying how it was read. A whole date is a day, and a number that numbers no month, or anything else that is no
// year and month, is looked for as the text it is.
static void should_search_a_year_and_a_month_number_as_that_month(dd_test* t)
{
	struct
	{
		df_search may;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_search_init(&storage->may);
	(void)df_search_parse(df_cs("2022-may"), &storage->may);

	const char* ym_texts[] = {"2022-05", "2022-5"};
	for (size_t i = 0; i < sizeof ym_texts / sizeof ym_texts[0]; ++i)
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs(ym_texts[i]), &s);
		df_expect_bool_eq(t, true, search_terms_eq(&s, &storage->may), ym_texts[i], __FILE__, __LINE__);
	}

	{
		df_search a;
		df_search b;
		df_search_init(&a);
		df_search_init(&b);
		(void)df_search_parse(df_cs("original:2022-05"), &a);
		(void)df_search_parse(df_cs("original:2022-may"), &b);
		df_expect_bool_eq(t, true, search_terms_eq(&a, &b), "after a date scope too", __FILE__, __LINE__);
	}
	{
		df_search a;
		df_search b;
		df_search_init(&a);
		df_search_init(&b);
		(void)df_search_parse(df_cs(">2022-05"), &a);
		(void)df_search_parse(df_cs(">2022-may"), &b);
		df_expect_bool_eq(t, true, search_terms_eq(&a, &b), "and after a comparison", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, df_search_icon(df_cs("2022-05")) == DF_ICON_TIME, "predicted as a date", __FILE__,
	                  __LINE__);

	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2022, 5, 3);
		prop_test_is_match(t, &p, "2022-05", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "2022-5", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "2022-may", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2022, 6, 3);
		prop_test_is_not_match(t, &p, "2022-05", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "2022-may", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2021, 5, 3);
		prop_test_is_not_match(t, &p, "2022-05", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "2022-may", __FILE__, __LINE__);
	}

	df_test_shared_context* stc = df_test_shared_context_get(t);
	const int32_t september = df_count_search_results_query(&stc->test_index, df_cs("2012-sep"));
	df_expect_bool_eq(t, true, september > 0, "the collection holds items from September 2012", __FILE__, __LINE__);
	df_expect_i32_eq(t, september, df_count_search_results_query(&stc->test_index, df_cs("2012-09")),
	                 "which 2012-09 finds too", __FILE__, __LINE__);

	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2022, 5, 1);
		prop_test_is_match(t, &p, "2022-05-01", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2022, 5, 2);
		prop_test_is_not_match(t, &p, "2022-05-01", __FILE__, __LINE__);
	}

	const char* text_cases[] = {"2022-13", "2022-0", "2022-005", "1850-05", "2022-05x"};
	for (size_t i = 0; i < sizeof text_cases / sizeof text_cases[0]; ++i)
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs(text_cases[i]), &s);
		df_expect_bool_eq(t, true,
		                  s.term_count == 1 && s.terms[0].type == DF_SEARCH_TERM_TEXT &&
		                      dd_string_eq(s.terms[0].text, df_cs(text_cases[i])),
		                  text_cases[i], __FILE__, __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

// A query the user is midway through typing has an unbalanced '(' on almost every
// keystroke. The Boolean evaluator must fold that open group back into the outermost
// level, otherwise the outermost level keeps its initial 'true' and the query silently
// matches every item in scope.
static void should_match_unbalanced_groups(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("aaa"));
		prop_test_is_match(t, &p, "(#aaa", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "(#aaa)", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "(#bbb", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "(#bbb)", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "#aaa (#bbb or #aaa", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#aaa (#bbb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "((#aaa", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "((#bbb", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("bbb"));
		prop_test_is_not_match(t, &p, "(#aaa", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "(#aaa or #bbb", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "(#aaa #bbb", __FILE__, __LINE__);
	}
}

// An unknown property name after with:/without: used to build a null-key term, which
// inverted into "match everything" for without: and "match nothing" for with:.
static void should_ignore_unknown_property_scopes(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("aaa"));
		prop_test_is_match(t, &p, "without:rating", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "with:rating", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "without:not-a-property #bbb", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "with:tag", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 4);
		prop_test_is_match(t, &p, "with:rating", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "without:rating", __FILE__, __LINE__);
	}
}

// A word typed before a colon that names nothing to search by is read as though the scope were not there, and the
// search keeps the scope so the listing can say it was not understood.
static void should_record_a_scope_it_does_not_know(dd_test* t)
{
	struct
	{
		df_search beach;
		df_search beach_only;
		df_search year;
		df_search year_only;
		df_search s;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_search_init(&storage->beach);
	df_search_init(&storage->beach_only);
	(void)df_search_parse(df_cs("abcdef:beach"), &storage->beach);
	(void)df_search_parse(df_cs("beach"), &storage->beach_only);
	if (df_expect_size_eq(t, 1, storage->beach.unknown_scope_count, "an unknown scope is recorded", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true,
		                  dd_string_eq(storage->beach.unknown_scopes[0].scope, df_cs("abcdef")) &&
		                      dd_string_eq(storage->beach.unknown_scopes[0].term, df_cs("beach")),
		                  "with the word looked for in its place", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, search_terms_eq(&storage->beach, &storage->beach_only),
	                  "which is searched for as though it were typed alone", __FILE__, __LINE__);

	df_search_init(&storage->year);
	df_search_init(&storage->year_only);
	(void)df_search_parse(df_cs("abcdef:2019"), &storage->year);
	(void)df_search_parse(df_cs("2019"), &storage->year_only);
	df_expect_size_eq(t, 1, storage->year.unknown_scope_count, "a word read as a year keeps its scope too", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, search_terms_eq(&storage->year, &storage->year_only), "and is read as that year",
	                  __FILE__, __LINE__);

	const char* known[] =
		{"beach",      "#beach", "title:beach",  "camera:canon", "with:not-a-property", "without:not-a-property",
	     "face:beach", "@hdrr",  "original:2019"};
	for (size_t i = 0; i < sizeof known / sizeof known[0]; ++i)
	{
		df_search_init(&storage->s);
		(void)df_search_parse(df_cs(known[i]), &storage->s);
		df_expect_size_eq(t, 0, storage->s.unknown_scope_count, "a scope it knows, or none, is not recorded", __FILE__,
		                  __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

// docs/product.md#navigation-and-search: one letter before a colon is a drive's, as in c:\photos, which the tokenizer
// keeps whole, so no scope is a single letter - none is read as one, offered by with: or listed by the agent session's
// help - and y:2020 is looked for as the text it always was.
static void should_name_no_search_scope_by_one_letter(dd_test* t)
{
	struct
	{
		df_search year;
		df_search ws;
		uint8_t pbuf[DF_PATH_CAP];
		df_search drive;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_search_init(&storage->year);
	(void)df_search_parse(df_cs("y:2020"), &storage->year);
	df_expect_size_eq(t, 1, storage->year.term_count, "y:2020 is one term", __FILE__, __LINE__);
	if (storage->year.term_count >= 1)
	{
		df_expect_bool_eq(t, true,
		                  storage->year.terms[0].type == DF_SEARCH_TERM_TEXT &&
		                      dd_string_eq(storage->year.terms[0].text, df_cs("y:2020")),
		                  "looked for as the text it is", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2020, 6, 1);
		p.f.metadata.year = 2020;
		prop_test_is_not_match(t, &p, "y:2020", __FILE__, __LINE__);
	}

	for (char letter = 'a'; letter <= 'z'; ++letter)
	{
		char name_buf[2] = {letter, '\0'};
		char with_buf[16];
		const int wn = snprintf(with_buf, sizeof with_buf, "with:%c", letter);
		const dd_string name = dd_string_make((const uint8_t*)name_buf, 1);
		df_expect_bool_eq(t, true, df_prop_from_prefix(name)->id == DF_PROP_NONE, name_buf, __FILE__, __LINE__);
		df_search_init(&storage->ws);
		(void)df_search_parse(dd_string_make((const uint8_t*)with_buf, (size_t)wn), &storage->ws);
		df_expect_bool_eq(t, false, df_search_has_term_type(&storage->ws, DF_SEARCH_TERM_HAS_TYPE), with_buf, __FILE__,
		                  __LINE__);
	}

	df_prop_scope scopes_buf[DF_PROP_KEY_COUNT + 2];
	const size_t n1 = df_search_scopes((df_prop_scope_slice){scopes_buf, DF_PROP_KEY_COUNT + 2});
	for (size_t i = 0; i < n1; ++i)
	{
		df_expect_bool_eq(t, true, scopes_buf[i].scope.len > 1, "offered search scope is not one letter", __FILE__,
		                  __LINE__);
	}
	const size_t n2 = df_key_scopes((df_prop_scope_slice){scopes_buf, DF_PROP_KEY_COUNT + 2});
	for (size_t i = 0; i < n2; ++i)
	{
		df_expect_bool_eq(t, true, scopes_buf[i].scope.len > 1, "offered key scope is not one letter", __FILE__,
		                  __LINE__);
	}

	df_search_init(&storage->drive);
	(void)df_search_parse(as_platform_path(df_cs("c:\\photos"), dd_slice_of(storage->pbuf, sizeof storage->pbuf)),
	                      &storage->drive);
	df_expect_bool_eq(t, true, df_search_has_selector(&storage->drive) && !df_search_has_terms(&storage->drive),
	                  "a drive's path is a folder", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A folder a search names is read wherever it is, in the collection or not, but only its own items: one whose matches
// are all in its subfolders lists none of them until they are included, which is why `"...\test-media" beach` listed
// nothing.
static void should_search_the_folder_a_search_names_outside_the_collection(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t out_buf[DF_PATH_CAP];
		uint8_t ph_buf[DF_PATH_CAP];
		uint8_t d1_buf[DF_PATH_CAP];
		uint8_t d2_buf[DF_PATH_CAP];
		df_index_state index;
		char q1_buf[DF_PATH_CAP + 32];
		char q2_buf[DF_PATH_CAP + 32];
		df_search rec;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const dd_string source = combine_path(tf, df_cs("Test.jpg"),
	                                      dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string outside = df_test_temps_next_folder(df_cs("outside-named"),
	                                                    dd_slice_of(storage->out_buf, sizeof storage->out_buf));
	const dd_string photos = combine_path(outside, df_cs("photos"),
	                                      dd_slice_of(storage->ph_buf, sizeof storage->ph_buf));
	(void)sys_dir_create(photos, NULL);

	df_expect_bool_eq(t, true,
	                  copy_file_test(source, combine_path(outside, df_cs("notes.jpg"),
	                                                      dd_slice_of(storage->d1_buf, sizeof storage->d1_buf))),
	                  "copy a photo into the folder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  copy_file_test(source, combine_path(photos, df_cs("beach.jpg"),
	                                                      dd_slice_of(storage->d2_buf, sizeof storage->d2_buf))),
	                  "and one into its subfolder", __FILE__, __LINE__);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state_init(&storage->index, &locations);
	df_expect_bool_eq(t, false, df_index_state_is_in_collection(&storage->index, outside),
	                  "the folder is outside the collection", __FILE__, __LINE__);

	const int q1n = snprintf(storage->q1_buf, sizeof storage->q1_buf, "\"%.*s\" notes", (int)outside.len,
	                         (const char*)outside.p);
	df_expect_i32_eq(t, 1,
	                 df_count_search_results_query(&storage->index,
	                                               dd_string_make((const uint8_t*)storage->q1_buf, (size_t)q1n)),
	                 "the folder is read, though outside the collection", __FILE__, __LINE__);

	const int q2n = snprintf(storage->q2_buf, sizeof storage->q2_buf, "\"%.*s\" beach", (int)outside.len,
	                         (const char*)outside.p);
	df_expect_i32_eq(t, 0,
	                 df_count_search_results_query(&storage->index,
	                                               dd_string_make((const uint8_t*)storage->q2_buf, (size_t)q2n)),
	                 "but only its own items: a match in its subfolder is not listed", __FILE__, __LINE__);

	df_search_init(&storage->rec);
	const df_item_selector sel = df_item_selector_make(outside, true, df_string_empty());
	(void)df_search_add_selector(&storage->rec, &sel);
	(void)df_search_add_text(&storage->rec, df_cs("beach"));
	df_expect_i32_eq(t, 1, df_count_search_results(&storage->index, &storage->rec), "until its subfolders are included",
	                 __FILE__, __LINE__);

	df_index_state_free(&storage->index);
	df_location_cache_free(&locations);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Property kinds that the parser used to drop entirely, leaving an empty term list and
// therefore an unfiltered result set.
static void should_match_parsed_property_values(dd_test* t)
{
	// int_pair: "N" matches that number of any total, "N/M" must match both parts.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_track(&p, 3, 12);
		prop_test_is_match(t, &p, "track:3", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "track:3/12", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "track:4", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "track:3/11", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_track(&p, 4, 12);
		prop_test_is_match(t, &p, ">track:3", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">=track:3", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "<track:3", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_track(&p, 2, 12);
		prop_test_is_match(t, &p, "<track:3", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "<=track:3", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, ">track:3", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_track(&p, 3, 13);
		prop_test_is_match(t, &p, "track:3", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">track:3/12", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "=track:3/12", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_disk(&p, 4, 12);
		prop_test_is_match(t, &p, ">disk:3", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "<disk:3", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_disk(&p, 3, 13);
		prop_test_is_match(t, &p, "disk:3", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">disk:3/12", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_episode(&p, 4, 12);
		prop_test_is_match(t, &p, ">episode:3", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "<episode:3", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_episode(&p, 3, 13);
		prop_test_is_match(t, &p, "episode:3", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">episode:3/12", __FILE__, __LINE__);
	}
	// A number with no total is still that number.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_episode(&p, 5, 0);
		prop_test_is_match(t, &p, "episode:5", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "episode:6", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_track(&p, 7, 0);
		prop_test_is_match(t, &p, "track:7", __FILE__, __LINE__);
	}

	// What a library of films and television says an item is.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_kind(&p, DF_MEDIA_KIND_FILM);
		prop_test_is_match(t, &p, "@movie", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@film", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@episode", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "-@episode", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_kind(&p, DF_MEDIA_KIND_EPISODE);
		prop_test_is_match(t, &p, "@episode", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@tv", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@movie", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_is_not_match(t, &p, "@movie", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@episode", __FILE__, __LINE__);
	}

	// Started and not finished; neither just opened nor played to the credits.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_duration(&p, 3600);
		prop_test_media_position(&p, 1200);
		prop_test_is_match(t, &p, "@inprogress", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@watching", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_duration(&p, 3600);
		prop_test_media_position(&p, 10);
		prop_test_is_not_match(t, &p, "@inprogress", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_duration(&p, 3600);
		prop_test_media_position(&p, 3500);
		prop_test_is_not_match(t, &p, "@inprogress", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_duration(&p, 3600);
		prop_test_is_not_match(t, &p, "@inprogress", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 4000, 3000);
		prop_test_is_match(t, &p, ">dimensions:3000x2000", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "<dimensions:3000x2000", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "dimensions:4000", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 3000, 2200);
		prop_test_is_match(t, &p, ">dimensions:3000x2000", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "=dimensions:3000x2000", __FILE__, __LINE__);
	}

	// a date property other than created/modified reached a poisoned comparison
	{
		prop_test_ctx p = prop_test_init();
		prop_test_digitized(&p, 2000, 1, 1);
		prop_test_is_match(t, &p, "digitized:2000-jan", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "digitized:2000-feb", __FILE__, __LINE__);
	}

	// "ISO400" parsed the number but then matched against zero
	{
		prop_test_ctx p = prop_test_init();
		prop_test_iso(&p, 400);
		prop_test_is_match(t, &p, "iso:ISO400", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "iso:400", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "iso:800", __FILE__, __LINE__);
	}

	// "%d:%d" also matches the prefix of "1:02:03", so H:MM:SS must be tried first
	{
		prop_test_ctx p = prop_test_init();
		prop_test_duration(&p, 3723);
		prop_test_is_match(t, &p, "duration:1:02:03", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "duration:1:02", __FILE__, __LINE__);
	}
}

static void should_match_multi_value_genre(dd_test* t)
{
	// A single ';'-separated genre field should match a query for any one of its values.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_genre(&p, df_cs("Rock; Pop; Hip Hop"));
		prop_test_is_match(t, &p, "genre:Rock", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "genre:Pop", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "genre:'Hip Hop'", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "genre:Jazz", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "genre:Rock or genre:Jazz", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "-genre:Rock", __FILE__, __LINE__);
	}

	// A single-value genre still matches exactly.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_genre(&p, df_cs("Jazz"));
		prop_test_is_match(t, &p, "genre:Jazz", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "genre:Rock", __FILE__, __LINE__);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #139 / #178 - Quoted terms containing spaces.
// A quoted value with spaces (e.g. a path or multi-word tag) must be parsed as a
// single term, not split on the space, and must survive round-tripping through
// the parser. This is the search-engine capability behind #139 (auto-quoting
// paths with spaces) and #178 (quoted/edited terms must not be silently dropped);
// the search-bar UI behaviour in those reports is tracked separately.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_match_quoted_terms(dd_test* t)
{
	// A multi-word tag is kept whole when quoted and does not match its parts.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("'holiday photos'"));
		prop_test_is_match(t, &p, "#'holiday photos'", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#holiday", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "#photos", __FILE__, __LINE__);
	}

	// A quoted phrase matches a contiguous substring only.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_desc(&p, df_cs("new york city"));
		prop_test_is_match(t, &p, "'new york'", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "'york new'", __FILE__, __LINE__);
	}

	// A path-like value with spaces round-trips through parse + match.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_desc(&p, df_cs("C:/My Photos/trip"));
		prop_test_is_match(t, &p, "'My Photos'", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "'Your Photos'", __FILE__, __LINE__);
	}
}

// Issue #178 - the search bar must echo exactly what the user typed instead of
// silently reverting it to the normalized form. Issue #139 - a bare path that
// contains spaces is auto-quoted so it reads as a single term.
static void should_preserve_and_auto_quote_search_input(dd_test* t)
{
	struct
	{
		df_search base;
		char tbuf[DF_PATH_CAP];
		uint8_t mp_buf[DF_PATH_CAP];
		uint8_t p_buf[DF_PATH_CAP];
		char qmp_buf[DF_PATH_CAP];
		uint8_t tf_buf[DF_PATH_CAP];
		char fq_buf[DF_PATH_CAP];
		df_search scoped;
		df_search resubmitted;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_search_init(&storage->base);

	// #178: user text is preserved, not reverted to a normalized reconstruction.
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse_from_input(&storage->base, df_cs("#a #b #a"), &s);
		df_expect_text_ieq(t, df_cs("#a #b #a"),
		                   df_search_text(&s, dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
		                   "duplicate tags preserved in search bar text", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse_from_input(&storage->base, df_cs("\"aaa\""), &s);
		df_expect_text_ieq(t, df_cs("\"aaa\""),
		                   df_search_text(&s, dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
		                   "quotes preserved in search bar text", __FILE__, __LINE__);
	}

	// #139: a bare path containing spaces is auto-quoted.
	const dd_string my_photos = as_platform_path(df_cs("C:\\My Photos"),
	                                             dd_slice_of(storage->mp_buf, sizeof storage->mp_buf));
	const dd_string photos = as_platform_path(df_cs("C:\\Photos"), dd_slice_of(storage->p_buf, sizeof storage->p_buf));

	const int qmp_n = snprintf(storage->qmp_buf, sizeof storage->qmp_buf, "\"%.*s\"", (int)my_photos.len,
	                           (const char*)my_photos.p);
	const dd_string quoted_my_photos = dd_string_make((const uint8_t*)storage->qmp_buf, (size_t)qmp_n);

	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse_from_input(&storage->base, my_photos, &s);
		df_expect_text_ieq(t, quoted_my_photos,
		                   df_search_text(&s, dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
		                   "path with spaces auto-quoted", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse_from_input(&storage->base, photos, &s);
		df_expect_text_ieq(t, photos, df_search_text(&s, dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
		                   "path without spaces left unquoted", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse_from_input(&storage->base, quoted_my_photos, &s);
		df_expect_text_ieq(t, quoted_my_photos,
		                   df_search_text(&s, dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
		                   "already-quoted path not double-quoted", __FILE__, __LINE__);
	}

	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const int fq_n = snprintf(storage->fq_buf, sizeof storage->fq_buf, "%.*s Test", (int)tf.len, (const char*)tf.p);
	const dd_string folder_query = dd_string_make((const uint8_t*)storage->fq_buf, (size_t)fq_n);

	df_search_init(&storage->scoped);
	(void)df_search_parse_from_input(&storage->base, folder_query, &storage->scoped);
	df_expect_size_eq(t, 1, storage->scoped.selector_count, "folder query has one selector", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, storage->scoped.term_count, "the filename term is separate from the folder", __FILE__,
	                  __LINE__);
	const dd_string scoped_text = df_search_text(&storage->scoped,
	                                             dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf));
	df_expect_text_ieq(t, folder_query, scoped_text, "the whole query is not quoted as one folder", __FILE__, __LINE__);

	df_search_init(&storage->resubmitted);
	(void)df_search_parse_from_input(&storage->base, scoped_text, &storage->resubmitted);
	char f1[DF_LINE_CAP];
	char f2[DF_LINE_CAP];
	df_expect_text_ieq(t, df_search_format_terms(&storage->scoped, dd_slice_of((uint8_t*)f1, sizeof f1)),
	                   df_search_format_terms(&storage->resubmitted, dd_slice_of((uint8_t*)f2, sizeof f2)),
	                   "resubmission preserves the query", __FILE__, __LINE__);
	if (storage->scoped.selector_count >= 1 && storage->resubmitted.selector_count >= 1)
	{
		df_expect_text_ieq(t, storage->scoped.selectors[0].folder, storage->resubmitted.selectors[0].folder,
		                   "resubmission preserves the folder", __FILE__, __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_preserve_unavailable_path_scopes(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		df_search current;
		uint8_t m_buf[DF_PATH_CAP];
		char v1[DF_PATH_CAP];
		char v2[DF_PATH_CAP];
		char v3[DF_PATH_CAP];
		df_search parsed;
		df_search from_input;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("unavailable-scope"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	df_search_init(&storage->current);
	(void)df_search_add_selector_text(&storage->current, root);
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &storage->current, dd_view_string_make(NULL, 0)),
	                  "the starting scope is available", __FILE__, __LINE__);

	const char* names[] = {"missing", "missing photos"};
	const dd_string norm_root = storage->current.selector_count >= 1 ? storage->current.selectors[0].folder : root;
	for (size_t ni = 0; ni < sizeof names / sizeof names[0]; ++ni)
	{
		const dd_string missing = combine_path(norm_root, df_cs(names[ni]),
		                                       dd_slice_of(storage->m_buf, sizeof storage->m_buf));
		const int n1 = snprintf(storage->v1, sizeof storage->v1, "%.*s%c", (int)missing.len, (const char*)missing.p,
		                        (char)preferred_path_sep());
		const int n2 = snprintf(storage->v2, sizeof storage->v2, "\"%.*s\"", (int)missing.len, (const char*)missing.p);
		const int n3 = snprintf(storage->v3, sizeof storage->v3, "'%.*s'", (int)missing.len, (const char*)missing.p);
		const dd_string texts[] = {
			missing,
			dd_string_make((const uint8_t*)storage->v1, (size_t)n1),
			dd_string_make((const uint8_t*)storage->v2, (size_t)n2),
			dd_string_make((const uint8_t*)storage->v3, (size_t)n3),
		};
		for (size_t ti = 0; ti < sizeof texts / sizeof texts[0]; ++ti)
		{
			df_search_init(&storage->parsed);
			df_search_init(&storage->from_input);
			(void)df_search_parse(texts[ti], &storage->parsed);
			(void)df_search_parse_from_input(&storage->current, texts[ti], &storage->from_input);
			const df_search* searches[] = {&storage->parsed, &storage->from_input};
			for (size_t si = 0; si < 2; ++si)
			{
				const df_search* search = searches[si];
				df_expect_size_eq(t, 1, search->selector_count, "an unavailable absolute path retains its scope",
				                  __FILE__, __LINE__);
				if (search->selector_count >= 1)
				{
					df_expect_text_ieq(t, missing, search->selectors[0].folder, "the intended folder is retained",
					                   __FILE__, __LINE__);
				}
				df_expect_bool_eq(t, true, !df_search_has_terms(search), "a missing path is not a collection text term",
				                  __FILE__, __LINE__);
				const uint32_t before = df_frame_unavailable_reports();
				df_expect_bool_eq(t, false, df_view_state_open(&fx->state, search, dd_view_string_make(NULL, 0)),
				                  "unavailable navigation is refused", __FILE__, __LINE__);
				df_expect_u32_eq(t, before + 1u, df_frame_unavailable_reports(),
				                 "the existing unavailable-scope recovery is reached", __FILE__, __LINE__);
				df_expect_bool_eq(t, true, df_search_eq(&fx->state.search, &storage->current),
				                  "refused navigation retains the current scope", __FILE__, __LINE__);
			}
		}
	}
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #157 - scope-aware search auto-completion. The active (last) token of a query
// is classified so the value part of a scoped term can be completed from the matching
// vocabulary, and matches are formatted back into the text that will be committed.
#if defined(__GNUC__) || defined(__clang__)
#define DF_TEST_NOINLINE __attribute__((noinline))
#else
#define DF_TEST_NOINLINE
#endif
DF_TEST_NOINLINE static void read_search_scope(dd_string query, df_search_scope_completion* out)
{
	*out = df_classify_search_scope(query);
}

DF_TEST_NOINLINE static df_search_scope_kind classify_scope_kind(dd_string query)
{
	return df_classify_search_scope(query).kind;
}

DF_TEST_NOINLINE static df_location_level classify_scope_level(dd_string query)
{
	return df_classify_search_scope(query).level;
}

static void should_classify_search_scope(dd_test* t)
{
	struct
	{
		df_search_scope_completion s;
		df_search_scope_completion sw;
		df_search_scope_completion swo;
		df_search_scope_completion loc;
		df_search_scope_completion lead;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	char vbuf[DF_LINE_CAP];
	char fbuf[DF_LINE_CAP];

	// A plain word / empty query is not scoped.
	df_expect_bool_eq(t, true, classify_scope_kind(df_cs("hello")) == DF_SEARCH_SCOPE_NONE, "plain word not scoped",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, classify_scope_kind(df_string_empty()) == DF_SEARCH_SCOPE_NONE, "empty query not scoped",
	                  __FILE__, __LINE__);

	// '#' tag scope: completes from "#tag" vocabulary and keeps the '#' form.
	{
		read_search_scope(df_cs("#do"), &storage->s);
		df_expect_bool_eq(t, true, storage->s.kind == DF_SEARCH_SCOPE_TAG, "# is a tag scope", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, storage->s.tag_as_scope, "# is not the tag: form", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("do"), storage->s.value, "# value fragment", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("#do"),
		                   df_search_scope_vocab_query(&storage->s, dd_slice_of((uint8_t*)vbuf, sizeof vbuf)),
		                   "# vocabulary query", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("#dog"),
		                   df_search_scope_format(&storage->s, df_cs("#dog"), dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "# keeps the hash form", __FILE__, __LINE__);
	}

	// 'tag:' scope: completes from the same vocabulary but rewrites to the tag: form.
	{
		read_search_scope(df_cs("tag:do"), &storage->s);
		df_expect_bool_eq(t, true, storage->s.kind == DF_SEARCH_SCOPE_TAG, "tag: is a tag scope", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, storage->s.tag_as_scope, "tag: form recorded", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("#do"),
		                   df_search_scope_vocab_query(&storage->s, dd_slice_of((uint8_t*)vbuf, sizeof vbuf)),
		                   "tag: uses the # vocabulary", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("tag:dog"),
		                   df_search_scope_format(&storage->s, df_cs("#dog"), dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "tag: rewrites #dog -> tag:dog", __FILE__, __LINE__);
	}

	// '@' media group scope.
	{
		read_search_scope(df_cs("@vi"), &storage->s);
		df_expect_bool_eq(t, true, storage->s.kind == DF_SEARCH_SCOPE_GROUP, "@ is a group scope", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("@vi"),
		                   df_search_scope_vocab_query(&storage->s, dd_slice_of((uint8_t*)vbuf, sizeof vbuf)),
		                   "@ vocabulary query", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("@video"),
		                   df_search_scope_format(&storage->s, df_cs("@video"),
		                                          dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "@ keeps the group form", __FILE__, __LINE__);
	}

	// with: / without: complete from property scope names (no vocabulary query).
	{
		read_search_scope(df_cs("with:ex"), &storage->sw);
		df_expect_bool_eq(t, true, storage->sw.kind == DF_SEARCH_SCOPE_WITH, "with: scope", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_string_empty(),
		                   df_search_scope_vocab_query(&storage->sw, dd_slice_of((uint8_t*)vbuf, sizeof vbuf)),
		                   "with: has no word vocabulary", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("with:exposure"),
		                   df_search_scope_format(&storage->sw, df_cs("exposure"),
		                                          dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "with: formats the scope name", __FILE__, __LINE__);

		read_search_scope(df_cs("without:ta"), &storage->swo);
		df_expect_bool_eq(t, true, storage->swo.kind == DF_SEARCH_SCOPE_WITHOUT, "without: scope", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("without:tag"),
		                   df_search_scope_format(&storage->swo, df_cs("tag"),
		                                          dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "without: formats the scope name", __FILE__, __LINE__);
	}

	// Only the last token is scoped; the lead text is preserved verbatim.
	{
		read_search_scope(df_cs("beach tag:do"), &storage->s);
		df_expect_bool_eq(t, true, storage->s.kind == DF_SEARCH_SCOPE_TAG, "last token classified", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("beach "), storage->s.lead, "lead text preserved", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("do"), storage->s.value, "value taken from last token", __FILE__, __LINE__);
		const dd_string fmt = df_search_scope_format(&storage->s, df_cs("#dog"),
		                                             dd_slice_of((uint8_t*)fbuf, sizeof fbuf));
		char combined[DF_LINE_CAP];
		const int cn = snprintf(combined, sizeof combined, "%.*s%.*s", (int)storage->s.lead.len,
		                        (const char*)storage->s.lead.p, (int)fmt.len, (const char*)fmt.p);
		df_expect_text_ieq(t, df_cs("beach tag:dog"), dd_string_make((const uint8_t*)combined, (size_t)cn),
		                   "lead + formatted value", __FILE__, __LINE__);
	}

	// Scope prefixes are case-insensitive.
	df_expect_bool_eq(t, true, classify_scope_kind(df_cs("TAG:do")) == DF_SEARCH_SCOPE_TAG, "tag: is case-insensitive",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, classify_scope_kind(df_cs("WITH:x")) == DF_SEARCH_SCOPE_WITH,
	                  "with: is case-insensitive", __FILE__, __LINE__);

	// An empty value (just the prefix) still classifies and yields a broad vocabulary query.
	{
		read_search_scope(df_cs("tag:"), &storage->s);
		df_expect_bool_eq(t, true, storage->s.kind == DF_SEARCH_SCOPE_TAG, "bare tag: is a tag scope", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs("#"),
		                   df_search_scope_vocab_query(&storage->s, dd_slice_of((uint8_t*)vbuf, sizeof vbuf)),
		                   "bare tag: matches all tags", __FILE__, __LINE__);
	}

	// docs/locations.md#location-search: every location scope completes from the gazetteer, differing only in
	// the level it constrains to, and the candidate arrives as a finished canonical term.
	{
		read_search_scope(df_cs("loc:lond"), &storage->loc);
		df_expect_bool_eq(t, true, storage->loc.kind == DF_SEARCH_SCOPE_LOCATION, "loc: is a location scope", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, storage->loc.level == DF_LOCATION_LEVEL_ANY, "loc: is unqualified", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs("lond"), storage->loc.value, "loc: value fragment", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_string_empty(),
		                   df_search_scope_vocab_query(&storage->loc, dd_slice_of((uint8_t*)vbuf, sizeof vbuf)),
		                   "loc: has no word vocabulary", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("loc:\"London, United Kingdom\""),
		                   df_search_scope_format(&storage->loc, df_cs("loc:\"London, United Kingdom\""),
		                                          dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "location candidates commit verbatim", __FILE__, __LINE__);

		df_expect_bool_eq(t, true, classify_scope_kind(df_cs("near:lond")) == DF_SEARCH_SCOPE_LOCATION,
		                  "near: is a location scope", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, classify_scope_level(df_cs("place:lond")) == DF_LOCATION_LEVEL_PLACE,
		                  "place: is place level", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, classify_scope_level(df_cs("city:lond")) == DF_LOCATION_LEVEL_PLACE,
		                  "city: is place level", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, classify_scope_level(df_cs("state:cali")) == DF_LOCATION_LEVEL_STATE,
		                  "state: is state level", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, classify_scope_level(df_cs("country:fra")) == DF_LOCATION_LEVEL_COUNTRY,
		                  "country: is country level", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, classify_scope_level(df_cs("countries:fra")) == DF_LOCATION_LEVEL_COUNTRY,
		                  "countries: is country level", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, classify_scope_kind(df_cs("LOC:x")) == DF_SEARCH_SCOPE_LOCATION,
		                  "loc: is case-insensitive", __FILE__, __LINE__);

		// Only the last token is scoped, and a bare prefix still classifies.
		read_search_scope(df_cs("beach loc:lond"), &storage->lead);
		df_expect_bool_eq(t, true, storage->lead.kind == DF_SEARCH_SCOPE_LOCATION, "last token classified", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs("beach "), storage->lead.lead, "lead text preserved", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_string_empty(), df_classify_search_scope(df_cs("loc:")).value,
		                   "bare loc: matches all places", __FILE__, __LINE__);

		// A word that merely begins with a scope name is not a scope.
		df_expect_bool_eq(t, true, classify_scope_kind(df_cs("location")) == DF_SEARCH_SCOPE_NONE,
		                  "'location' is a plain word", __FILE__, __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_format_search_predictions(dd_test* t)
{
	struct
	{
		uint8_t mp_buf[DF_PATH_CAP];
		uint8_t p_buf[DF_PATH_CAP];
		char qmp_buf[DF_PATH_CAP];
		char hqmp_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	char lbuf[DF_LINE_CAP];
	char ebuf[DF_LINE_CAP];

	{
		const dd_string lead = df_auto_complete_lead(df_cs("#holiday"), dd_slice_of((uint8_t*)lbuf, sizeof lbuf));
		char cbuf[DF_LINE_CAP];
		const int cn = snprintf(cbuf, sizeof cbuf, "%.*s#beach", (int)lead.len, (const char*)lead.p);
		df_expect_text_ieq(t, df_cs("#holiday #beach"), dd_string_make((const uint8_t*)cbuf, (size_t)cn),
		                   "missing separator is inserted", __FILE__, __LINE__);
	}
	{
		const dd_string lead = df_auto_complete_lead(df_cs("#holiday "), dd_slice_of((uint8_t*)lbuf, sizeof lbuf));
		char cbuf[DF_LINE_CAP];
		const int cn = snprintf(cbuf, sizeof cbuf, "%.*s#beach", (int)lead.len, (const char*)lead.p);
		df_expect_text_ieq(t, df_cs("#holiday #beach"), dd_string_make((const uint8_t*)cbuf, (size_t)cn),
		                   "existing separator is preserved", __FILE__, __LINE__);
	}

	// Issue #139 - a completed path containing spaces reads as one term. Committing it after a lead
	// term is the case the whole-input auto-quote cannot reach.
	df_expect_text_ieq(t, df_cs("london person:\"Zac Walker\""),
	                   df_auto_complete_edit_text(df_cs("london "), df_cs("person:\"Zac Walker\""), false, false,
	                                              dd_slice_of((uint8_t*)ebuf, sizeof ebuf)),
	                   "the separator is part of the drawn line", __FILE__, __LINE__);

	const dd_string my_photos = as_platform_path(df_cs("C:\\My Photos"),
	                                             dd_slice_of(storage->mp_buf, sizeof storage->mp_buf));
	const dd_string photos = as_platform_path(df_cs("C:\\Photos"), dd_slice_of(storage->p_buf, sizeof storage->p_buf));

	const int qmp_n = snprintf(storage->qmp_buf, sizeof storage->qmp_buf, "\"%.*s\"", (int)my_photos.len,
	                           (const char*)my_photos.p);
	const dd_string quoted_my_photos = dd_string_make((const uint8_t*)storage->qmp_buf, (size_t)qmp_n);

	const int hqmp_n = snprintf(storage->hqmp_buf, sizeof storage->hqmp_buf, "#holiday \"%.*s\"", (int)my_photos.len,
	                            (const char*)my_photos.p);
	const dd_string holiday_quoted = dd_string_make((const uint8_t*)storage->hqmp_buf, (size_t)hqmp_n);

	df_expect_text_ieq(t, quoted_my_photos,
	                   df_auto_complete_edit_text(df_string_empty(), my_photos, true, false,
	                                              dd_slice_of((uint8_t*)ebuf, sizeof ebuf)),
	                   "completed path with spaces is quoted", __FILE__, __LINE__);
	df_expect_text_ieq(t, photos,
	                   df_auto_complete_edit_text(df_string_empty(), photos, true, false,
	                                              dd_slice_of((uint8_t*)ebuf, sizeof ebuf)),
	                   "completed path without spaces is left alone", __FILE__, __LINE__);
	df_expect_text_ieq(t, holiday_quoted,
	                   df_auto_complete_edit_text(df_cs("#holiday"), my_photos, true, false,
	                                              dd_slice_of((uint8_t*)ebuf, sizeof ebuf)),
	                   "completed path after a lead term is quoted", __FILE__, __LINE__);
	df_expect_text_ieq(t, my_photos,
	                   df_auto_complete_edit_text(df_string_empty(), my_photos, true, true,
	                                              dd_slice_of((uint8_t*)ebuf, sizeof ebuf)),
	                   "folder picker completions keep raw paths", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_search_icon(df_cs("holiday")) == DF_ICON_SEARCH, "plain text uses search icon",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_icon(photos) == DF_ICON_FOLDER, "path uses folder icon", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_icon(df_cs("#holiday")) == DF_ICON_TAG, "tag uses tag icon", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_search_icon(df_cs("rating:4")) == df_prop_key_of(DF_PROP_RATING)->icon,
	                  "property uses property icon", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_icon(df_cs("2012-09-14")) == DF_ICON_TIME, "date uses time icon", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_search_icon(df_cs("@photo")) == DF_ICON_PHOTO, "media group uses media icon",
	                  __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

DF_TEST_NOINLINE static uint64_t parse_size_of(dd_string query)
{
	df_search s;
	df_search_init(&s);
	(void)df_search_parse(query, &s);
	return s.term_count == 0 ? 0 : s.terms[0].int64_val;
}

// A bare byte count went through an int, so anything above two billion wrapped and matched small
// files, and TB was not a unit the parser knew at all - the formatter already wrote it, so a
// terabyte query did not survive a round trip through the address box.
static void should_parse_file_size_terms(dd_test* t)
{
	struct
	{
		df_search s1;
		df_search s2;
		char fbuf[DF_LINE_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const uint64_t kb = UINT64_C(1024);
	const uint64_t mb = kb * UINT64_C(1024);
	const uint64_t gb = mb * UINT64_C(1024);
	const uint64_t tb = gb * UINT64_C(1024);

	df_expect_u64_eq(t, 14 * kb, parse_size_of(df_cs("size:14kb")), "kilobytes", __FILE__, __LINE__);
	df_expect_u64_eq(t, mb, parse_size_of(df_cs("size:1mb")), "megabytes", __FILE__, __LINE__);
	df_expect_u64_eq(t, 2 * gb, parse_size_of(df_cs("size:2gb")), "gigabytes", __FILE__, __LINE__);
	df_expect_u64_eq(t, tb, parse_size_of(df_cs("size:1tb")), "terabytes", __FILE__, __LINE__);
	df_expect_u64_eq(t, 3 * tb / 2, parse_size_of(df_cs("size:1.5tb")), "fractional terabytes", __FILE__, __LINE__);
	df_expect_u64_eq(t, 512, parse_size_of(df_cs("size:512")), "a bare byte count", __FILE__, __LINE__);

	// Larger than a signed 32-bit count, which is where the int overflowed.
	df_expect_u64_eq(t, UINT64_C(3000000000), parse_size_of(df_cs("size:3000000000")),
	                 "a bare count past the int range", __FILE__, __LINE__);
	df_expect_u64_eq(t, tb, parse_size_of(df_cs("size:1099511627776")), "a bare count of a terabyte", __FILE__,
	                 __LINE__);

	// The formatter writes a terabyte as "size: 1 TB", the unit apart from its number, so the unit
	// has to be recognised on its own as well or the query reads back as one byte and a text term.
	df_search_init(&storage->s1);
	df_search_init(&storage->s2);
	(void)df_search_parse(df_cs("size:1tb"), &storage->s1);
	const dd_string formatted = df_search_format_terms(&storage->s1,
	                                                   dd_slice_of((uint8_t*)storage->fbuf, sizeof storage->fbuf));
	(void)df_search_parse(formatted, &storage->s2);
	df_expect_size_eq(t, 1, storage->s2.term_count, "a formatted terabyte is still one term", __FILE__, __LINE__);
	df_expect_u64_eq(t, tb, parse_size_of(formatted), "and still a terabyte", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_not_match_folder_without(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		df_search search;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const uint32_t now_days = make_days_ymd(2000, 1, 1);
	df_search_init(&storage->search);
	(void)df_search_parse(df_cs("without:tag"), &storage->search);
	(void)df_search_matcher_init(&storage->matcher, &storage->search, now_days, NULL, NULL);
	const df_search_result r = df_search_matcher_match_folder(&storage->matcher, tf, df_cs("test"));
	df_expect_bool_eq(t, false, df_search_result_is_match(&r), "folder name test", __FILE__, __LINE__);
	df_search_matcher_free(&storage->matcher);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool group_matches_name(dd_test* t, dd_string query, dd_string name)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		df_index_file file;
		df_search search;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return false;
	}
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	memset(&storage->file, 0, sizeof storage->file);
	storage->file.name = df_interned_of(name);
	storage->file.ft = df_files_file_type_from_name(name);
	storage->file.has_metadata = true;

	df_search_init(&storage->search);
	(void)df_search_parse(query, &storage->search);
	(void)df_search_matcher_init(&storage->matcher, &storage->search, make_days_ymd(2000, 1, 1), NULL, NULL);
	const df_search_result r = df_search_matcher_match_all_terms(&storage->matcher, tf, &storage->file);
	df_search_matcher_free(&storage->matcher);
	dd_free(t->alloc, storage, sizeof *storage);
	return df_search_result_is_match(&r);
}

static bool group_matches_shot(dd_test* t, dd_string query, dd_string camera, float aperture, uint16_t iso)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		df_index_file file;
		df_search search;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return false;
	}
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	memset(&storage->file, 0, sizeof storage->file);
	storage->file.name = df_interned_of(df_cs("shot.jpg"));
	storage->file.ft = df_files_file_type_from_name(df_cs("shot.jpg"));
	storage->file.has_metadata = true;
	storage->file.metadata.camera_model = df_interned_of(camera);
	storage->file.metadata.f_number = aperture;
	storage->file.metadata.iso_speed = iso;

	df_search_init(&storage->search);
	(void)df_search_parse(query, &storage->search);
	(void)df_search_matcher_init(&storage->matcher, &storage->search, make_days_ymd(2000, 1, 1), NULL, NULL);
	const df_search_result r = df_search_matcher_match_all_terms(&storage->matcher, tf, &storage->file);
	df_search_matcher_free(&storage->matcher);
	dd_free(t->alloc, storage, sizeof *storage);
	return df_search_result_is_match(&r);
}

// A level used to start at `true`, the identity for AND but the annihilator for OR. A group opened
// by an OR term folded into a parent seeded with `true`, so the parent stayed true whatever it
// received and the whole expression matched every item.
static void should_group_search_terms(dd_test* t)
{
	df_expect_bool_eq(t, true, group_matches_name(t, df_cs("alpha or (beta gamma)"), df_cs("alpha.jpg")),
	                  "the left side of an or still matches", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, group_matches_name(t, df_cs("alpha or (beta gamma)"), df_cs("beta.jpg")),
	                  "half of an and-group does not", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, group_matches_name(t, df_cs("alpha or (beta gamma)"), df_cs("delta.jpg")),
	                  "neither side matches nothing", __FILE__, __LINE__);

	// The regression: the same expression with the group nested one deeper.
	df_expect_bool_eq(t, false, group_matches_name(t, df_cs("alpha or ((beta gamma))"), df_cs("delta.jpg")),
	                  "a nested group after or does not match everything", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, group_matches_name(t, df_cs("alpha or ((beta gamma))"), df_cs("beta.jpg")),
	                  "and still binds inside the nested group", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, group_matches_name(t, df_cs("alpha or ((beta gamma))"), df_cs("alpha.jpg")),
	                  "and the or still matches its left side", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, group_matches_name(t, df_cs("(alpha) (beta)"), df_cs("alpha.jpg")),
	                  "two and-groups both have to match", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, group_matches_name(t, df_cs("(alpha) or (beta)"), df_cs("beta.jpg")),
	                  "either or-group may match", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, group_matches_name(t, df_cs("(alpha) or (beta)"), df_cs("delta.jpg")),
	                  "an or of groups is not unconditional", __FILE__, __LINE__);

	// A bare f/N reads as text or as an aperture, a pair that stands where the term stood. The
	// aperture arm took the group's closing bracket with it, so it was ored in a level outside the
	// group - and an f/2.8 from any camera answered "(camera:canon f/2.8)".
	const dd_string grouped = df_cs("(camera:canon f/2.8) or iso:100");
	df_expect_bool_eq(t, false, group_matches_shot(t, grouped, df_cs("Nikon"), 2.8f, 200),
	                  "the aperture alone does not answer the group", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, group_matches_shot(t, grouped, df_cs("Canon"), 2.8f, 200), "the whole group does",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, group_matches_shot(t, grouped, df_cs("Nikon"), 4.0f, 100),
	                  "and so does the term ored after it", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, group_matches_shot(t, grouped, df_cs("Canon"), 4.0f, 200),
	                  "a group with its aperture unmet does not", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  group_matches_shot(t, df_cs("(f/2.8 camera:canon) or iso:100"), df_cs("Canon"), 2.8f, 200),
	                  "an f/N that opens a group keeps the group's and", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  group_matches_shot(t, df_cs("(f/2.8 camera:canon) or iso:100"), df_cs("Nikon"), 2.8f, 200),
	                  "with the rest of its group", __FILE__, __LINE__);
}

// Four ways a query came back as a different question from the one that was asked. Each is a silent
// wrong answer: the search runs, returns a plausible set, and never says the question changed.
static void should_read_a_query_back_as_it_was_asked(dd_test* t)
{
	struct
	{
		df_search query;
		df_search reparsed;
		df_search parsed;
		df_search track;
		df_search sub_mm_q;
		df_search eq;
		df_search rq;
		df_search quoted;
		df_search bare;
		df_search reread;
		uint8_t tf_buf[DF_PATH_CAP];
		df_index_file file;
		df_search s;
		df_search_matcher m;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	// Dimensions are written "WxH", but the pair was split on '/' alone - so the height fell off,
	// and compare_term reads a zero second component as "any". The query then matched every image
	// of that width whatever its height, which is broader than what was asked and than what the
	// list had shown.
	{
		df_search_init(&storage->parsed);
		(void)df_search_parse(df_cs("dimensions:1920x1080"), &storage->parsed);
		df_expect_size_eq(t, 1, storage->parsed.term_count, "a dimension is one term", __FILE__, __LINE__);
		if (storage->parsed.term_count >= 1)
		{
			df_expect_i32_eq(t, 1920, storage->parsed.terms[0].xy_val.x, "the width is read", __FILE__, __LINE__);
			df_expect_i32_eq(t, 1080, storage->parsed.terms[0].xy_val.y, "and so is the height", __FILE__, __LINE__);
		}

		df_search_init(&storage->track);
		(void)df_search_parse(df_cs("track:3/12"), &storage->track);
		if (storage->track.term_count >= 1)
		{
			df_expect_i32_eq(t, 3, storage->track.terms[0].xy_val.x, "a track still reads its number", __FILE__,
			                 __LINE__);
			df_expect_i32_eq(t, 12, storage->track.terms[0].xy_val.y, "and its total", __FILE__, __LINE__);
		}
	}

	// Every delimiter the tokenizer would otherwise split is quoted when it is data, not grammar.
	const char* delim_values[] = {"Part(1)", "a,b", "a;b", "a|b", "a#b", "<3", ">x", "=x", "&ME"};
	for (size_t i = 0; i < sizeof delim_values / sizeof delim_values[0]; ++i)
	{
		const dd_string value = df_cs(delim_values[i]);
		df_search_init(&storage->query);
		(void)df_search_add_prop_text(&storage->query, DF_PROP_TITLE, value);
		char tbuf[DF_LINE_CAP];
		const dd_string text = df_search_format_terms(&storage->query, dd_slice_of((uint8_t*)tbuf, sizeof tbuf));
		df_search_init(&storage->reparsed);
		(void)df_search_parse(text, &storage->reparsed);
		df_expect_size_eq(t, 1, storage->reparsed.term_count, delim_values[i], __FILE__, __LINE__);
		if (storage->reparsed.term_count >= 1)
		{
			df_expect_text_ieq(t, value, storage->reparsed.terms[0].text, delim_values[i], __FILE__, __LINE__);
		}
		char rbuf[DF_LINE_CAP];
		df_expect_text_ieq(t, text,
		                   df_search_format_terms(&storage->reparsed, dd_slice_of((uint8_t*)rbuf, sizeof rbuf)),
		                   delim_values[i], __FILE__, __LINE__);
	}

	// Numeric query operands keep the exact predicate value rather than the rounded display label.
	{
		df_search_init(&storage->query);
		(void)df_search_add_prop_double(&storage->query, DF_PROP_FOCAL_LENGTH, 8.8);
		char tbuf[DF_LINE_CAP];
		const dd_string text = df_search_format_terms(&storage->query, dd_slice_of((uint8_t*)tbuf, sizeof tbuf));
		df_expect_text_ieq(t, df_cs("focal.length: 8.8mm"), text, "focal length query text", __FILE__, __LINE__);

		df_search_init(&storage->reparsed);
		(void)df_search_parse(text, &storage->reparsed);
		if (storage->reparsed.term_count >= 1)
		{
			df_expect_f64_eq(t, 8.8, storage->reparsed.terms[0].float_val, "focal length operand survives", __FILE__,
			                 __LINE__);
		}

		{
			prop_test_ctx p = prop_test_init();
			prop_test_focal_length(&p, 8.8);
			df_expect_bool_eq(t, true, prop_test_eval(&p, text), "focal length 8.8 matches", __FILE__, __LINE__);
		}
		{
			prop_test_ctx p = prop_test_init();
			prop_test_focal_length(&p, 9.0);
			df_expect_bool_eq(t, false, prop_test_eval(&p, text), "focal length 9.0 does not match", __FILE__,
			                  __LINE__);
		}

		df_search_init(&storage->sub_mm_q);
		(void)df_search_add_prop_double(&storage->sub_mm_q, DF_PROP_FOCAL_LENGTH, 0.8);
		char sm_buf[DF_LINE_CAP];
		const dd_string sub_mm = df_search_format_terms(&storage->sub_mm_q,
		                                                dd_slice_of((uint8_t*)sm_buf, sizeof sm_buf));
		df_expect_text_ieq(t, df_cs("focal.length: 0.8mm"), sub_mm, "sub-millimetre focal length text", __FILE__,
		                   __LINE__);
		{
			prop_test_ctx p = prop_test_init();
			prop_test_focal_length(&p, 0.8);
			df_expect_bool_eq(t, true, prop_test_eval(&p, sub_mm), "sub-mm focal length matches", __FILE__, __LINE__);
		}

		const double exposures[] = {0.3, 1.6, 1.0 / 250.0};
		for (size_t i = 0; i < sizeof exposures / sizeof exposures[0]; ++i)
		{
			df_search_init(&storage->eq);
			(void)df_search_add_prop_double(&storage->eq, DF_PROP_EXPOSURE_TIME, exposures[i]);
			char eb[DF_LINE_CAP];
			const dd_string et = df_search_format_terms(&storage->eq, dd_slice_of((uint8_t*)eb, sizeof eb));
			prop_test_ctx p = prop_test_init();
			prop_test_exposure_time(&p, exposures[i]);
			df_expect_bool_eq(t, true, prop_test_eval(&p, et), "exposure round-trip matches", __FILE__, __LINE__);
		}

		const uint16_t rates[] = {22050, 44100};
		for (size_t i = 0; i < sizeof rates / sizeof rates[0]; ++i)
		{
			df_search_init(&storage->rq);
			(void)df_search_add_prop_int(&storage->rq, DF_PROP_AUDIO_SAMPLE_RATE, (int32_t)rates[i]);
			char rb[DF_LINE_CAP];
			const dd_string rt = df_search_format_terms(&storage->rq, dd_slice_of((uint8_t*)rb, sizeof rb));
			prop_test_ctx p = prop_test_init();
			prop_test_audio_sample_rate(&p, rates[i]);
			df_expect_bool_eq(t, true, prop_test_eval(&p, rt), "sample rate round-trip matches", __FILE__, __LINE__);
		}
	}

	// A quoted word is the word. Rewriting it into an operator changed the query's own logic
	// instead of matching the text between the quotes.
	{
		df_search_init(&storage->quoted);
		df_search_init(&storage->bare);
		df_search_init(&storage->reread);
		(void)df_search_parse(df_cs("alpha \"and\" beta"), &storage->quoted);
		df_expect_size_eq(t, 3, storage->quoted.term_count, "a quoted and is a term of its own", __FILE__, __LINE__);

		(void)df_search_parse(df_cs("alpha and beta"), &storage->bare);
		df_expect_size_eq(t, 2, storage->bare.term_count, "an unquoted one still joins the two either side", __FILE__,
		                  __LINE__);

		// Written back it has to stay quoted: format_terms is what the address box shows once the
		// typed text is gone, and a bare "and" there reads back as the operator again.
		char qbuf[DF_LINE_CAP];
		(void)df_search_parse(df_search_format_terms(&storage->quoted, dd_slice_of((uint8_t*)qbuf, sizeof qbuf)),
		                      &storage->reread);
		df_expect_size_eq(t, 3, storage->reread.term_count, "a quoted and survives being written back", __FILE__,
		                  __LINE__);
	}

	// "-f/2.8" expands to a group matching either reading of the value: the text of a lens
	// description, or the aperture. Negated, the arms have to be joined the other way round -
	// "not either" is "neither". Left as an OR the pair read as "not the text or not the
	// aperture", which is true whenever the two readings disagree, so the exclusion let through
	// exactly the photographs it was asked to remove.
	{
		const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
		memset(&storage->file, 0, sizeof storage->file);
		storage->file.name = df_interned_of(df_cs("shot.jpg"));
		storage->file.ft = df_files_file_type_from_name(df_cs("shot.jpg"));
		storage->file.has_metadata = true;
		storage->file.metadata.lens = df_interned_of(df_cs("EF 24-105mm f/3.5-5.6 IS"));
		storage->file.metadata.f_number = 5.6f;

		const struct
		{
			const char* term;
			bool expected;
			const char* msg;
		} probes[] = {
			{"f/3.5", true, "the lens description is one of the two readings"},
			{"-f/3.5", false, "so excluding that value excludes this photograph"},
			{"f/5.6", true, "the aperture it was taken at is the other reading"},
			{"-f/5.6", false, "and excluding that excludes it too"},
		};
		for (size_t i = 0; i < sizeof probes / sizeof probes[0]; ++i)
		{
			df_search_init(&storage->s);
			(void)df_search_parse(df_cs(probes[i].term), &storage->s);
			(void)df_search_matcher_init(&storage->m, &storage->s, make_days_ymd(2000, 1, 1), NULL, NULL);
			const df_search_result r = df_search_matcher_match_all_terms(&storage->m, tf, &storage->file);
			df_expect_bool_eq(t, probes[i].expected, df_search_result_is_match(&r), probes[i].msg, __FILE__, __LINE__);
			df_search_matcher_free(&storage->m);
		}
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct cancel_query_counts
{
	int32_t complete_runs;
	int32_t partial_runs;
} cancel_query_counts;

static void cancel_query_cb(void* ctx, df_array* items, bool is_complete)
{
	(void)items;
	cancel_query_counts* c = (cancel_query_counts*)ctx;
	if (is_complete)
	{
		++c->complete_runs;
	}
	else
	{
		++c->partial_runs;
	}
}

// A cancelled walk stops where the token was raised, so what it holds is a prefix of the answer.
// Reporting that as complete let a superseded pass settle the list showing fewer items than exist
// and announce that it had finished - and because re-opening the same search leaves the search
// identity unchanged, the identity test at the publication point could not tell the two apart.
static void should_not_call_a_cancelled_query_complete(dd_test* t)
{
	df_test_shared_context* stc = df_test_shared_context_get(t);
	uint8_t tf_buf[DF_PATH_CAP];
	const dd_string tf = df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf));

	df_search search;
	df_search_init(&search);
	(void)df_search_add_selector_text(&search, tf);

	cancel_query_counts counts = {0, 0};
	df_index_state_query_items(&stc->test_index, &search, cancel_query_cb, &counts, &df_test_cancel, df_test_cancel_gen,
	                           DF_SEARCH_EXECUTION_AUTOMATIC);
	df_expect_i32_eq(t, 1, counts.complete_runs, "a walk that ran to the end reports completion", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, counts.partial_runs, "and reports it once", __FILE__, __LINE__);

	counts.complete_runs = 0;
	counts.partial_runs = 0;

	df_cancel stopped = {0};
	const uint32_t stopped_gen = df_cancel_begin(&stopped);
	(void)df_cancel_begin(&stopped);
	df_index_state_query_items(&stc->test_index, &search, cancel_query_cb, &counts, &stopped, stopped_gen,
	                           DF_SEARCH_EXECUTION_AUTOMATIC);

	df_expect_i32_eq(t, 0, counts.complete_runs, "a cancelled walk does not claim to be complete", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, counts.partial_runs, "it still answers, but as the partial set it holds", __FILE__,
	                 __LINE__);
}

static bool match_vol(df_drive_label_view labels, dd_string folder, const char* query)
{
	char qbuf[DF_LINE_CAP];
	const int qn = snprintf(qbuf, sizeof qbuf, "volume:%s", query);
	df_search s;
	df_search_init(&s);
	(void)df_search_parse(dd_string_make((const uint8_t*)qbuf, (size_t)qn), &s);
	return s.term_count > 0 && df_match_volume_label(folder, labels, &s.terms[0]);
}

static void should_match_volume_label(dd_test* t)
{
	struct
	{
		uint8_t b_photos[DF_PATH_CAP];
		uint8_t p_photos[DF_PATH_CAP];
		uint8_t s_photos[DF_PATH_CAP];
		uint8_t b_x[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	// The drives are made up so the volume: term can be matched without depending on those this machine has. A drive
	// is named by its path, as scan_drives names it: a letter's root on Windows, a mount point on Linux.
	const bool win = windows_path_semantics();
	const dd_string backup_root = win ? df_cs("X:\\") : df_cs("/media/zac/Backup");
	const dd_string photos_root = win ? df_cs("Y:\\") : df_cs("/media/zac/Photos");
	const dd_string system_root = win ? df_cs("C:\\") : df_cs("/");

	const df_drive_label raw_drives[] = {
		{system_root, df_string_empty()},
		{backup_root, df_cs("Backup")},
		{photos_root, df_cs("Photos")},
	};
	df_array labels_arr;
	df_array_init(&labels_arr, sizeof(df_drive_label));
	(void)df_labelled_drives_from_for_tests(raw_drives, sizeof raw_drives / sizeof raw_drives[0], &labels_arr);
	df_expect_size_eq(t, 2, labels_arr.count, "a drive with no label has none to match", __FILE__, __LINE__);
	const df_drive_label_view labels = {(const df_drive_label*)labels_arr.p, labels_arr.count};

	const dd_string backup_photos = combine_path(backup_root, df_cs("photos/2024"),
	                                             dd_slice_of(storage->b_photos, sizeof storage->b_photos));
	const dd_string photos_sub = combine_path(photos_root, df_cs("photos"),
	                                          dd_slice_of(storage->p_photos, sizeof storage->p_photos));
	const dd_string system_sub = combine_path(system_root, df_cs("photos"),
	                                          dd_slice_of(storage->s_photos, sizeof storage->s_photos));
	const dd_string backup_x = combine_path(backup_root, df_cs("x"), dd_slice_of(storage->b_x, sizeof storage->b_x));

	df_expect_bool_eq(t, true, match_vol(labels, backup_photos, "Backup"), "match on the drive", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, match_vol(labels, backup_root, "Backup"), "and on the drive itself", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, match_vol(labels, photos_sub, "Backup"), "different drive", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, match_vol(labels, system_sub, "Backup"), "a drive with no label", __FILE__, __LINE__);

	if (win)
	{
		df_expect_bool_eq(t, true, match_vol(labels, df_cs("x:\\photos"), "Backup"), "drive letter case-insensitive",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, false, match_vol(labels, df_cs("\\\\server\\share"), "Backup"),
		                  "unc path has no drive letter", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, match_vol(labels, backup_x, "BACKUP"), "label case-insensitive", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, match_vol(labels, backup_x, "Back*"), "label wildcard", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, match_vol(labels, backup_x, "Other"), "non-matching label", __FILE__, __LINE__);
	df_array_free(&labels_arr);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_match_date_case(dd_test* t, const char* query, int32_t year, int32_t month, int32_t day)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		df_index_file props_without_val;
		df_index_file props_with_val;
		df_search search;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));

	memset(&storage->props_without_val, 0, sizeof storage->props_without_val);
	storage->props_without_val.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	storage->props_without_val.file_modified = make_date_ymd(1972, 5, 25);
	storage->props_without_val.has_metadata = true;

	memset(&storage->props_with_val, 0, sizeof storage->props_with_val);
	storage->props_with_val.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	storage->props_with_val.has_metadata = true;
	df_date_pack_add(&storage->props_with_val.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL,
	                 make_date_ymd(year, month, day), DF_DATE_PACK_NO_OFFSET);

	df_search_init(&storage->search);
	(void)df_search_parse(df_cs(query), &storage->search);
	(void)df_search_matcher_init(&storage->matcher, &storage->search, make_days_ymd(2000, 1, 1), NULL, NULL);

	const df_search_result rw = df_search_matcher_match_all_terms(&storage->matcher, tf, &storage->props_with_val);
	const df_search_result rwo = df_search_matcher_match_all_terms(&storage->matcher, tf, &storage->props_without_val);
	df_expect_bool_eq(t, true, df_search_result_is_match(&rw), query, __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_search_result_is_match(&rwo), query, __FILE__, __LINE__);
	df_search_matcher_free(&storage->matcher);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void assert_parse_sel(dd_test* t, dd_string selector, dd_string display, dd_string folder, bool is_recursive,
                             dd_string wildcard, int line)
{
	const df_item_selector sel = df_item_selector_parse(selector);
	char sbuf[DF_PATH_CAP];
	df_expect_text_ieq(t, display, df_item_selector_str(&sel, dd_slice_of((uint8_t*)sbuf, sizeof sbuf)),
	                   "item_selector.str", __FILE__, line);
	df_expect_text_ieq(t, folder, sel.folder, "item_selector.folder", __FILE__, line);
	df_expect_bool_eq(t, is_recursive, sel.recursive, "item_selector.is_recursive", __FILE__, line);
	df_expect_text_ieq(t, wildcard, sel.wildcard, "item_selector.wildcard", __FILE__, line);
}

static void should_parse_selector(dd_test* t)
{
	uint8_t b1[DF_PATH_CAP];
	uint8_t b2[DF_PATH_CAP];
	uint8_t b3[DF_PATH_CAP];
	assert_parse_sel(t, as_platform_path(df_cs("c:\\"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\"), dd_slice_of(b3, sizeof b3)), false, df_cs("*.*"), __LINE__);
	assert_parse_sel(t, as_platform_path(df_cs("c:\\**"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\**"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\"), dd_slice_of(b3, sizeof b3)), true, df_cs("*.*"), __LINE__);
	assert_parse_sel(t, as_platform_path(df_cs("c:\\**\\"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\**"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\"), dd_slice_of(b3, sizeof b3)), true, df_cs("*.*"), __LINE__);
	assert_parse_sel(t, as_platform_path(df_cs("c:/**/"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\**"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\"), dd_slice_of(b3, sizeof b3)), true, df_cs("*.*"), __LINE__);
	assert_parse_sel(t, as_platform_path(df_cs("c:\\*.jpg"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\*.jpg"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\"), dd_slice_of(b3, sizeof b3)), false, df_cs("*.jpg"), __LINE__);
	assert_parse_sel(t, as_platform_path(df_cs("c:\\temp\\*.jpg"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\temp\\*.jpg"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\temp"), dd_slice_of(b3, sizeof b3)), false, df_cs("*.jpg"), __LINE__);
	assert_parse_sel(t, as_platform_path(df_cs("c:\\temp\\**\\*.jpg"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\temp\\**\\*.jpg"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\temp"), dd_slice_of(b3, sizeof b3)), true, df_cs("*.jpg"), __LINE__);
	assert_parse_sel(t, as_platform_path(df_cs("c:\\temp\\***.jpg"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\temp\\***.jpg"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\temp"), dd_slice_of(b3, sizeof b3)), false, df_cs("***.jpg"),
	                 __LINE__);
	assert_parse_sel(t, as_platform_path(df_cs("c:\\temp\\?x.jpg"), dd_slice_of(b1, sizeof b1)),
	                 as_platform_path(df_cs("c:\\temp\\?x.jpg"), dd_slice_of(b2, sizeof b2)),
	                 as_platform_path(df_cs("c:\\temp"), dd_slice_of(b3, sizeof b3)), false, df_cs("?x.jpg"), __LINE__);
}

static void should_detect_folder_browse(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		df_search unc_empty;
		df_search server;
		df_search p1;
		df_search p2;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string folder = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));

	if (windows_path_semantics())
	{
		// A UNC path is a Windows spelling; elsewhere a leading backslash is an ordinary name character. "\\"
		// names no server, so it searches for nothing. A server is a place - its folders are the shares it
		// offers - read from its spelling alone, since the file system would only wait on the network to say it
		// is no folder.
		df_search_init(&storage->unc_empty);
		(void)df_search_parse(df_cs("\\\\"), &storage->unc_empty);
		df_expect_bool_eq(t, true, df_search_is_empty(&storage->unc_empty), "a UNC prefix alone names nothing",
		                  __FILE__, __LINE__);

		df_search_init(&storage->server);
		const df_item_selector srv_sel = df_item_selector_make(df_cs("\\\\server"), false, df_string_empty());
		(void)df_search_add_selector(&storage->server, &srv_sel);

		df_search_init(&storage->p1);
		df_search_init(&storage->p2);
		(void)df_search_parse(df_cs("\\\\server"), &storage->p1);
		(void)df_search_parse(df_cs("\\\\server\\"), &storage->p2);
		df_expect_bool_eq(t, true, df_search_eq(&storage->p1, &storage->server), "a server opens on its shares",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_search_eq(&storage->p2, &storage->server), "with or without a closing separator",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_search_is_folder(&storage->server), "browsed as a folder is", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_search_can_be_read_from(&storage->server, df_cs("\\\\server")),
		                  "and read back from its text, as a favourite is", __FILE__, __LINE__);
	}

	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(folder, &s);
		df_expect_bool_eq(t, true, df_search_is_folder(&s), "plain folder path", __FILE__, __LINE__);
	}
	{
		uint8_t b[DF_PATH_CAP];
		const dd_string rec = combine_path(folder, df_cs("**"), dd_slice_of(b, sizeof b));
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(rec, &s);
		df_expect_bool_eq(t, true, df_search_is_folder(&s), "recursive folder browse", __FILE__, __LINE__);
	}
	{
		uint8_t b[DF_PATH_CAP];
		const dd_string wc = combine_path(folder, df_cs("*.jpg"), dd_slice_of(b, sizeof b));
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(wc, &s);
		df_expect_bool_eq(t, true, df_search_is_folder(&s), "folder with wildcard, no terms", __FILE__, __LINE__);
	}

	// A search - even one scoped to a folder - is not a folder browse.
	{
		char b[DF_PATH_CAP];
		const int n = snprintf(b, sizeof b, "%.*s with:tag", (int)folder.len, (const char*)folder.p);
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(dd_string_make((const uint8_t*)b, (size_t)n), &s);
		df_expect_bool_eq(t, false, df_search_is_folder(&s), "folder scoped search", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs("dog"), &s);
		df_expect_bool_eq(t, false, df_search_is_folder(&s), "term with no selector", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs("2014"), &s);
		df_expect_bool_eq(t, false, df_search_is_folder(&s), "date term", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		df_expect_bool_eq(t, false, df_search_is_folder(&s), "empty search", __FILE__, __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

// The favourite star compares the search in view with every favourite at each navigation, on the UI
// thread, so it reads them rather than parsing them: parsing asks the file system, and a favourite on a
// share that was away held the window for twenty seconds. Wherever parsing matched, reading has to.
static void should_read_a_favourite_without_the_file_system(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t q_buf[DF_PATH_CAP];
		uint8_t pl_buf[DF_PATH_CAP];
		uint8_t sp_buf[DF_PATH_CAP];
		uint8_t qsp_buf[DF_PATH_CAP];
		uint8_t b_rec[DF_PATH_CAP];
		uint8_t b_jpg[DF_PATH_CAP];
		char b_ph[DF_PATH_CAP];
		char b_yr[DF_PATH_CAP];
		char b_syr[DF_PATH_CAP];
		df_search search;
		df_search reparsed;
		char sbuf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		df_search file_search;
		char amb_buf[DF_PATH_CAP];
		uint8_t away_buf[DF_PATH_CAP];
		df_search away_search;
		df_search parsed_away;
		df_search in_view;
		df_search empty;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string folder = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const dd_string quoted = df_quote_path_term(folder, dd_slice_of(storage->q_buf, sizeof storage->q_buf));
	const dd_string plain = df_test_temps_next_folder(df_cs("favourite"),
	                                                  dd_slice_of(storage->pl_buf, sizeof storage->pl_buf));
	const dd_string spaced = df_test_temps_next_folder(df_cs("favourite place"),
	                                                   dd_slice_of(storage->sp_buf, sizeof storage->sp_buf));
	const dd_string qspaced = df_quote_path_term(spaced, dd_slice_of(storage->qsp_buf, sizeof storage->qsp_buf));

	const dd_string f_rec = combine_path(folder, df_cs("**"), dd_slice_of(storage->b_rec, sizeof storage->b_rec));
	const dd_string f_jpg = combine_path(folder, df_cs("*.jpg"), dd_slice_of(storage->b_jpg, sizeof storage->b_jpg));
	const int n_ph = snprintf(storage->b_ph, sizeof storage->b_ph, "%.*s @photo", (int)quoted.len,
	                          (const char*)quoted.p);
	const int n_yr = snprintf(storage->b_yr, sizeof storage->b_yr, "%.*s 2019", (int)quoted.len, (const char*)quoted.p);
	const int n_syr = snprintf(storage->b_syr, sizeof storage->b_syr, "%.*s 2019", (int)qspaced.len,
	                           (const char*)qspaced.p);

	const dd_string typed_cases[] = {
		folder,
		spaced,
		f_rec,
		f_jpg,
		dd_string_make((const uint8_t*)storage->b_ph, (size_t)n_ph),
		dd_string_make((const uint8_t*)storage->b_yr, (size_t)n_yr),
		dd_string_make((const uint8_t*)storage->b_syr, (size_t)n_syr),
		df_cs("dog"),
		df_cs("@photo"),
	};
	for (size_t i = 0; i < sizeof typed_cases / sizeof typed_cases[0]; ++i)
	{
		df_search_init(&storage->search);
		df_search_init(&storage->reparsed);
		(void)df_search_parse(typed_cases[i], &storage->search);
		const dd_string saved = df_search_text(&storage->search,
		                                       dd_slice_of((uint8_t*)storage->sbuf, sizeof storage->sbuf));
		(void)df_search_parse(saved, &storage->reparsed);
		df_expect_bool_eq(t, true, df_search_eq(&storage->reparsed, &storage->search),
		                  "parses back as the star compared it", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_search_can_be_read_from(&storage->search, saved), "reads back as saved", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, df_search_can_be_read_from(&storage->search, typed_cases[i]), "reads back as typed",
		                  __FILE__, __LINE__);
	}

	const dd_string file = combine_path(folder, df_cs("Test.jpg"),
	                                    dd_slice_of(storage->file_buf, sizeof storage->file_buf));
	df_search_init(&storage->file_search);
	(void)df_search_parse(file, &storage->file_search);
	df_expect_size_eq(t, 1, storage->file_search.term_count, "a file parses as its folder and its name", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_search_can_be_read_from(&storage->file_search, file), "a file reads back", __FILE__,
	                  __LINE__);

	// Without the file system a path and the words after it read either way: the folder named by all of
	// it, or a folder and a year. Parsing picks the one that is there, as the place in view is.
	const int amb_n = snprintf(storage->amb_buf, sizeof storage->amb_buf, "%.*s 2019", (int)plain.len,
	                           (const char*)plain.p);
	const dd_string ambiguous = dd_string_make((const uint8_t*)storage->amb_buf, (size_t)amb_n);
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(ambiguous, &s);
		df_expect_bool_eq(t, true, df_search_can_be_read_from(&s, ambiguous), "a folder and a year", __FILE__,
		                  __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		const df_item_selector sel = df_item_selector_parse(ambiguous);
		(void)df_search_add_selector(&s, &sel);
		df_expect_bool_eq(t, true, df_search_can_be_read_from(&s, ambiguous),
		                  "a folder named with a year, read without asking whether it is there", __FILE__, __LINE__);
	}

	// A favourite on a place that is away reads as that place, as parsing it does.
	const dd_string away = combine_path(plain, df_cs("away"), dd_slice_of(storage->away_buf, sizeof storage->away_buf));
	df_search_init(&storage->away_search);
	df_search_init(&storage->parsed_away);
	const df_item_selector away_sel = df_item_selector_parse(away);
	(void)df_search_add_selector(&storage->away_search, &away_sel);
	(void)df_search_parse(away, &storage->parsed_away);
	df_expect_bool_eq(t, true, df_search_eq(&storage->parsed_away, &storage->away_search),
	                  "parsing keeps a place that is away", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_can_be_read_from(&storage->away_search, away),
	                  "a place that is away reads back", __FILE__, __LINE__);

	df_search_init(&storage->in_view);
	(void)df_search_parse(folder, &storage->in_view);
	df_expect_bool_eq(t, false, df_search_can_be_read_from(&storage->in_view, spaced), "another folder", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_search_can_be_read_from(&storage->in_view, f_rec), "the folder's tree", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false,
	                  df_search_can_be_read_from(&storage->in_view,
	                                             dd_string_make((const uint8_t*)storage->b_yr, (size_t)n_yr)),
	                  "the folder and a year", __FILE__, __LINE__);
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(dd_string_make((const uint8_t*)storage->b_yr, (size_t)n_yr), &s);
		df_expect_bool_eq(t, false, df_search_can_be_read_from(&s, folder), "the folder alone", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs("dog"), &s);
		df_expect_bool_eq(t, false, df_search_can_be_read_from(&s, df_cs("cat")), "another word", __FILE__, __LINE__);
	}
	{
		df_search_init(&storage->empty);
		df_expect_bool_eq(t, false, df_search_can_be_read_from(&storage->empty, df_string_empty()), "an empty search",
		                  __FILE__, __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

// The toolbar's star shows whether the search in view is a favourite, worked out at each navigation from
// the favourites as saved - one without a title too - and never from a heading, which is not a search.
static void should_star_a_favourite_search_in_view(dd_test* t)
{
	struct
	{
		uint8_t st_buf[DF_PATH_CAP];
		uint8_t un_buf[DF_PATH_CAP];
		df_search folder;
		df_search filtered;
		df_search other;
		uint8_t qst_buf[DF_PATH_CAP];
		char filt_buf[DF_PATH_CAP];
		char folder_text_buf[DF_PATH_CAP];
		char filtered_text_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	df_array saved_favs;
	df_array_init(&saved_favs, sizeof(df_favorite_search));
	for (size_t i = 0; i < df_setting()->favorite_searches.count; ++i)
	{
		df_favorite_search* slot = (df_favorite_search*)df_array_push(&saved_favs);
		if (slot != NULL)
		{
			*slot = *(const df_favorite_search*)df_array_at(&df_setting()->favorite_searches, i);
		}
	}

	const dd_string starred = df_test_temps_next_folder(df_cs("starred"),
	                                                    dd_slice_of(storage->st_buf, sizeof storage->st_buf));
	const dd_string unstarred = df_test_temps_next_folder(df_cs("unstarred"),
	                                                      dd_slice_of(storage->un_buf, sizeof storage->un_buf));

	df_search_init(&storage->folder);
	df_search_init(&storage->filtered);
	df_search_init(&storage->other);
	(void)df_search_add_selector_text(&storage->folder, starred);
	const dd_string qst = df_quote_path_term(starred, dd_slice_of(storage->qst_buf, sizeof storage->qst_buf));
	const int fn = snprintf(storage->filt_buf, sizeof storage->filt_buf, "%.*s 2019", (int)qst.len, (const char*)qst.p);
	(void)df_search_parse(dd_string_make((const uint8_t*)storage->filt_buf, (size_t)fn), &storage->filtered);
	(void)df_search_add_selector_text(&storage->other, unstarred);

	const dd_string folder_text = df_intern(
		df_search_text(&storage->folder,
	                   dd_slice_of((uint8_t*)storage->folder_text_buf, sizeof storage->folder_text_buf)));
	const dd_string filtered_text = df_intern(
		df_search_text(&storage->filtered,
	                   dd_slice_of((uint8_t*)storage->filtered_text_buf, sizeof storage->filtered_text_buf)));

	// The heading holds the folder too, as a store edited by hand might: it is still no search.
	df_array_clear(&df_setting()->favorite_searches);
	const df_favorite_search f0 = {df_intern(df_cs("Folders")), folder_text, true};
	const df_favorite_search f1 = {df_string_empty(), folder_text, false};
	const df_favorite_search f2 = {df_intern(df_cs("Filtered")), filtered_text, false};
	(void)test_array_push_copy(&df_setting()->favorite_searches, &f0);
	(void)test_array_push_copy(&df_setting()->favorite_searches, &f1);
	(void)test_array_push_copy(&df_setting()->favorite_searches, &f2);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &storage->folder, dd_view_string_make(NULL, 0)),
	                  "the favourite folder opens", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fx->state.search_is_favorite, "a favourite folder is starred", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &storage->filtered, dd_view_string_make(NULL, 0)),
	                  "the favourite search opens", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fx->state.search_is_favorite, "a favourite folder and year is starred", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &storage->other, dd_view_string_make(NULL, 0)),
	                  "another folder opens", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fx->state.search_is_favorite, "another folder is not starred", __FILE__, __LINE__);

	df_array_clear(&df_setting()->favorite_searches);
	(void)test_array_push_copy(&df_setting()->favorite_searches, &f0);
	(void)test_array_push_copy(&df_setting()->favorite_searches, &f2);
	df_expect_bool_eq(t, true, df_view_state_open(&fx->state, &storage->folder, dd_view_string_make(NULL, 0)),
	                  "the folder opens again", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, fx->state.search_is_favorite, "a heading holding the folder does not star it", __FILE__,
	                  __LINE__);

	df_array_clear(&df_setting()->favorite_searches);
	for (size_t i = 0; i < saved_favs.count; ++i)
	{
		(void)test_array_push_copy(&df_setting()->favorite_searches, df_array_at(&saved_favs, i));
	}
	df_array_free(&saved_favs);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool listing_contains_file(const df_item_selector* sel, dd_string find)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 8192);
	dd_pack pack = dd_pack_alloc(df_alloc());
	const dd_block* block = NULL;
	bool found = false;
	if (sys_listing_select(sel->folder, sel->wildcard, sel->recursive, true, NULL, &scratch, &pack, &block, NULL) ==
	        DD_OK &&
	    block != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(block, &count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string name = sys_path_file_name(sys_listing_name(block, &entries[i]));
			if (df_text_ieq(name, find))
			{
				found = true;
				break;
			}
		}
		dd_block_free(block, df_alloc());
	}
	dd_arena_free(&scratch);
	return found;
}

static bool listing_contains_folder(const df_item_selector* sel, dd_string find)
{
	if (sel->recursive)
	{
		return false;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 8192);
	dd_pack pack = dd_pack_alloc(df_alloc());
	const dd_block* block = NULL;
	bool found = false;
	if (sys_listing_list(sel->folder, true, &scratch, &pack, &block, NULL) == DD_OK && block != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(block, &count);
		for (size_t i = 0; i < count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) != 0)
			{
				const dd_string name = sys_listing_name(block, &entries[i]);
				if (df_text_ieq(name, find))
				{
					found = true;
					break;
				}
			}
		}
		dd_block_free(block, df_alloc());
	}
	dd_arena_free(&scratch);
	return found;
}

static void should_select_files(dd_test* t)
{
	uint8_t tf_buf[DF_PATH_CAP];
	const dd_string tf = df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf));

	const df_item_selector recursive = df_item_selector_make(tf, true, df_string_empty());
	df_expect_bool_eq(t, true, listing_contains_file(&recursive, df_cs("Screws.CR2")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listing_contains_file(&recursive, df_cs("Cube.png")), "files from sub folders", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, listing_contains_file(&recursive, df_cs("Test.jpg")), "files from sub folders", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, listing_contains_folder(&recursive, df_cs("raw")), "no folders", __FILE__, __LINE__);

	const df_item_selector not_recursive = df_item_selector_make(tf, false, df_string_empty());
	df_expect_bool_eq(t, false, listing_contains_file(&not_recursive, df_cs("Screws.CR2")), "no files from sub folder",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listing_contains_file(&not_recursive, df_cs("Cube.png")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listing_contains_file(&not_recursive, df_cs("Test.jpg")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listing_contains_folder(&not_recursive, df_cs("raw")), "include folders", __FILE__,
	                  __LINE__);

	const df_item_selector recursive_png = df_item_selector_make(tf, true, df_cs("*.png"));
	df_expect_bool_eq(t, false, listing_contains_file(&recursive_png, df_cs("Screws.CR2")), "no files from sub folder",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listing_contains_file(&recursive_png, df_cs("Cube.png")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, listing_contains_file(&recursive_png, df_cs("Test.jpg")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, listing_contains_folder(&recursive_png, df_cs("raw")), "include folders", __FILE__,
	                  __LINE__);

	const df_item_selector not_recursive_cr2 = df_item_selector_make(tf, false, df_cs("*.cr2"));
	df_expect_bool_eq(t, false, listing_contains_file(&not_recursive_cr2, df_cs("Screws.CR2")),
	                  "no files from sub folder", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, listing_contains_file(&not_recursive_cr2, df_cs("Cube.png")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, listing_contains_file(&not_recursive_cr2, df_cs("Test.jpg")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, listing_contains_folder(&not_recursive_cr2, df_cs("raw")), "include folders", __FILE__,
	                  __LINE__);

	const df_item_selector recursive_cr2 = df_item_selector_make(tf, true, df_cs("*.cr2"));
	df_expect_bool_eq(t, true, listing_contains_file(&recursive_cr2, df_cs("Screws.CR2")), "no files from sub folder",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, listing_contains_file(&recursive_cr2, df_cs("Cube.png")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, listing_contains_file(&recursive_cr2, df_cs("Test.jpg")), "files from sub folders",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, listing_contains_folder(&recursive_cr2, df_cs("raw")), "include folders", __FILE__,
	                  __LINE__);
}

static void should_preserve_query_when_toggling_recursive_selectors(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		df_search search;
		df_search recursive;
		df_search simple;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));

	df_search_init(&storage->search);
	(void)df_search_parse(df_cs("#family @photo created:2020"), &storage->search);
	const df_item_selector s0 = df_item_selector_make(tf, false, df_string_empty());
	const df_item_selector s1 = df_item_selector_make(tf, false, df_cs("*.jpg"));
	(void)df_search_add_selector(&storage->search, &s0);
	(void)df_search_add_selector(&storage->search, &s1);

	storage->recursive = storage->search;
	df_search_set_recursive(&storage->recursive, true);
	df_expect_bool_eq(t, true, df_search_has_recursive_selector(&storage->recursive), "selectors become recursive",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, storage->search.term_count, storage->recursive.term_count, "terms are preserved", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, storage->search.selector_count, storage->recursive.selector_count,
	                  "selector count is preserved", __FILE__, __LINE__);
	if (storage->recursive.selector_count >= 2)
	{
		df_expect_text_ieq(t, df_cs("*.jpg"),
		                   storage->recursive.selectors[storage->recursive.selector_count - 1].wildcard,
		                   "selector wildcard is preserved", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, df_search_has_media_type(&storage->recursive), "media type is preserved", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 2020, df_search_find_date_parts(&storage->recursive).year, "date is preserved", __FILE__,
	                 __LINE__);

	df_search_remove_recursive(&storage->recursive);
	char f1[DF_LINE_CAP];
	char f2[DF_LINE_CAP];
	df_expect_text_ieq(t, df_search_format_terms(&storage->search, dd_slice_of((uint8_t*)f1, sizeof f1)),
	                   df_search_format_terms(&storage->recursive, dd_slice_of((uint8_t*)f2, sizeof f2)),
	                   "recursive toggle round-trips", __FILE__, __LINE__);

	df_search_init(&storage->simple);
	(void)df_search_add_selector_text(&storage->simple, tf);
	df_search_set_recursive(&storage->simple, true);
	df_expect_bool_eq(t, true, df_search_has_recursive_selector(&storage->simple),
	                  "simple folder can still become recursive", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A recursive selector names a folder, not a string. Normalisation drops the trailing separator, so
// a raw prefix compare claims every sibling whose name the root is a prefix of - `C:\Pics` swallowing
// `C:\Pictures` is a scope that silently holds files the user never pointed at.
static void should_bound_a_recursive_selector_at_a_folder_boundary(dd_test* t)
{
	const df_item_selector pics = df_item_selector_make(df_cs("c:\\Pics"), true, df_string_empty());
	const df_search_term pics_term = df_search_term_in_folder(&pics, df_search_term_modifier_make(true));

	df_expect_bool_eq(t, true, df_folder_term_holds(&pics_term, df_cs("c:\\Pics"), df_cs("a.jpg")),
	                  "the root itself is in scope", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_folder_term_holds(&pics_term, df_cs("c:\\Pics\\holiday"), df_cs("b.jpg")),
	                  "and so is a folder below it", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_folder_term_holds(&pics_term, df_cs("c:\\Pictures"), df_cs("c.jpg")),
	                  "a sibling the root merely prefixes is not", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_folder_term_holds(&pics_term, df_cs("c:\\PicsOld\\holiday"), df_cs("d.jpg")),
	                  "and neither is anything under one", __FILE__, __LINE__);

	// Non-recursive was already an equality test; pinned so the two branches cannot drift apart.
	const df_item_selector one_folder = df_item_selector_make(df_cs("c:\\Pics"), false, df_string_empty());
	const df_search_term one_term = df_search_term_in_folder(&one_folder, df_search_term_modifier_make(true));
	df_expect_bool_eq(t, true, df_folder_term_holds(&one_term, df_cs("c:\\Pics"), df_cs("a.jpg")),
	                  "one folder holds its own files", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_folder_term_holds(&one_term, df_cs("c:\\Pictures"), df_cs("c.jpg")),
	                  "and claims no sibling", __FILE__, __LINE__);
}

// A related search answers with the closest matches on each axis, so the collector has to keep the
// best `limit` and drop the rest whatever order the index happened to hand them over in.
static void should_bound_related_results_by_closeness(dd_test* t)
{
	df_bounded_best slots;
	df_bounded_best_init(&slots);
	df_bounded_best_set_limit(&slots, 3);

	const int64_t distances[] = {50, 10, 40, 20, 30};
	for (size_t i = 0; i < sizeof distances / sizeof distances[0]; ++i)
	{
		char name_buf[32];
		const int nn = snprintf(name_buf, sizeof name_buf, "%" PRId64 ".jpg", distances[i]);
		uint8_t pbuf[DF_PATH_CAP];
		const dd_string path = combine_path(df_cs("c:\\test"), dd_string_make((const uint8_t*)name_buf, (size_t)nn),
		                                    dd_slice_of(pbuf, sizeof pbuf));
		(void)df_bounded_best_offer(&slots, distances[i], path, (uint64_t)distances[i]);
	}

	df_array best;
	df_array_init(&best, sizeof(df_bounded_best_entry));
	(void)df_bounded_best_take(&slots, &best);

	df_expect_u32_eq(t, 3u, (uint32_t)best.count, "cap holds", __FILE__, __LINE__);
	if (best.count >= 3)
	{
		const df_bounded_best_entry* e = (const df_bounded_best_entry*)best.p;
		df_expect_u64_eq(t, 10, e[0].value, "closest first", __FILE__, __LINE__);
		df_expect_u64_eq(t, 20, e[1].value, "then next closest", __FILE__, __LINE__);
		df_expect_u64_eq(t, 30, e[2].value, "furthest kept is the third closest", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, df_bounded_best_empty(&slots), "taking drains the collector", __FILE__, __LINE__);

	df_array_free(&best);
	df_bounded_best_free(&slots);
}

static dd_string tie_survivors(dd_string p0, dd_string p1, dd_string p2, dd_slice_u8 out)
{
	df_bounded_best slots;
	df_bounded_best_init(&slots);
	df_bounded_best_set_limit(&slots, 2);
	const dd_string order[3] = {p0, p1, p2};
	for (size_t i = 0; i < 3; ++i)
	{
		(void)df_bounded_best_offer(&slots, 7, order[i], 0);
	}
	df_array best;
	df_array_init(&best, sizeof(df_bounded_best_entry));
	(void)df_bounded_best_take(&slots, &best);
	txt_str_out b = txt_str_out_make(out);
	for (size_t i = 0; i < best.count; ++i)
	{
		const df_bounded_best_entry* e = (const df_bounded_best_entry*)df_array_at(&best, i);
		txt_str_out_add(&b, sys_path_file_name(e->path));
	}
	df_array_free(&best);
	df_bounded_best_free(&slots);
	return txt_str_out_text(&b);
}

// Which items survive a full axis must not depend on the order folders were walked in, or the same
// search would answer differently each time it ran.
static void should_break_related_ties_on_path(dd_test* t)
{
	const dd_string a = df_cs("c:\\test\\a.jpg");
	const dd_string b = df_cs("c:\\test\\b.jpg");
	const dd_string c = df_cs("c:\\test\\c.jpg");
	char buf[128];

	df_expect_text_ieq(t, df_cs("a.jpgb.jpg"), tie_survivors(a, b, c, dd_slice_of((uint8_t*)buf, sizeof buf)),
	                   "equal distances keep the first paths", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("a.jpgb.jpg"), tie_survivors(c, b, a, dd_slice_of((uint8_t*)buf, sizeof buf)),
	                   "and do not depend on offer order", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("a.jpgb.jpg"), tie_survivors(b, c, a, dd_slice_of((uint8_t*)buf, sizeof buf)),
	                   "or on which arrived first", __FILE__, __LINE__);
}

static void drain_order_cb(void* ctx, dd_string path, uint64_t value)
{
	(void)path;
	txt_str_out* out = (txt_str_out*)ctx;
	char nbuf[32];
	const int n = snprintf(nbuf, sizeof nbuf, "%" PRIu64, value);
	if (n > 0)
	{
		txt_str_out_add(out, dd_string_make((const uint8_t*)nbuf, (size_t)n));
	}
}

static void should_group_related_results_by_axis(dd_test* t)
{
	df_related_collector collector;
	df_related_collector_init(&collector);

	(void)df_related_collector_offer(&collector, (df_related_match){DF_RELATED_AXIS_LOCATION, 5},
	                                 df_cs("c:\\test\\place.jpg"), 4);
	(void)df_related_collector_offer(&collector, (df_related_match){DF_RELATED_AXIS_DUPLICATE, 0},
	                                 df_cs("c:\\test\\copy.jpg"), 1);
	(void)df_related_collector_offer(&collector, (df_related_match){DF_RELATED_AXIS_TIME, 5},
	                                 df_cs("c:\\test\\when.jpg"), 3);
	(void)df_related_collector_offer(&collector, (df_related_match){DF_RELATED_AXIS_ALBUM, 5},
	                                 df_cs("c:\\test\\album.jpg"), 2);

	df_expect_u32_eq(t, 4u, (uint32_t)df_related_collector_size(&collector), "every axis holds its own matches",
	                 __FILE__, __LINE__);
	df_expect_u32_eq(t, 1u, (uint32_t)df_related_collector_axis_size(&collector, DF_RELATED_AXIS_TIME),
	                 "per axis count", __FILE__, __LINE__);

	char obuf[64];
	txt_str_out order = txt_str_out_make(dd_slice_of((uint8_t*)obuf, sizeof obuf));
	(void)df_related_collector_drain(&collector, drain_order_cb, &order);
	df_expect_text_ieq(t, df_cs("1234"), txt_str_out_text(&order), "axes drain in priority order", __FILE__, __LINE__);

	df_related_collector_free(&collector);
}

static void should_match_related_by_album(dd_test* t)
{
	df_related_info anchor = make_related_anchor();
	anchor.album = df_intern(df_cs("Album"));
	anchor.disk = (df_xy16){1, 1};
	anchor.track = (df_xy16){3, 12};

	df_index_file candidate = make_related_candidate(df_cs("track5.mp3"));
	df_test_set_detail(&candidate.metadata, album, df_interned_of(df_cs("Album")));
	df_test_set_detail(&candidate.metadata, disk, (df_xy16){1, 1});
	df_test_set_detail(&candidate.metadata, track, (df_xy16){5, 12});

	const df_search_result match = match_related(t, &anchor, df_cs("track5.mp3"), &candidate);
	df_expect_bool_eq(t, true, df_search_result_is_match(&match), "same album is related", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("album"), matched_axis(&match), "album axis", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, match.distance, "distance is the gap in track order", __FILE__, __LINE__);

	// Two artists can both have a "Greatest Hits", so a named artist on each side has to agree.
	anchor.album_artist = df_intern(df_cs("One"));
	df_test_set_detail(&candidate.metadata, album_artist, df_interned_of(df_cs("Another")));
	const df_search_result diff_artist = match_related(t, &anchor, df_cs("track5.mp3"), &candidate);
	df_expect_bool_eq(t, false, df_search_result_is_match(&diff_artist),
	                  "a different album artist is not the same album", __FILE__, __LINE__);
}

static void should_match_related_by_series(dd_test* t)
{
	df_related_info anchor = make_related_anchor();
	anchor.show = df_intern(df_cs("Show"));
	anchor.season = 2;
	anchor.episode = (df_xy16){5, 10};

	df_index_file candidate = make_related_candidate(df_cs("episode7.mkv"));
	df_test_set_detail(&candidate.metadata, show, df_interned_of(df_cs("Show")));
	df_test_set_detail(&candidate.metadata, season, 2);
	df_test_set_detail(&candidate.metadata, episode, (df_xy16){7, 10});

	const df_search_result match = match_related(t, &anchor, df_cs("episode7.mkv"), &candidate);
	df_expect_bool_eq(t, true, df_search_result_is_match(&match), "same series is related", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("series"), matched_axis(&match), "series axis", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, match.distance, "distance is the gap in episode order", __FILE__, __LINE__);

	df_test_set_detail(&candidate.metadata, show, df_interned_of(df_cs("Other show")));
	const df_search_result diff_show = match_related(t, &anchor, df_cs("episode7.mkv"), &candidate);
	df_expect_bool_eq(t, false, df_search_result_is_match(&diff_show), "a different show is unrelated", __FILE__,
	                  __LINE__);
}

// The same film in another file is evidence beside it, graded by whether its year agrees; a remake is not it.
static void should_match_related_by_film(dd_test* t)
{
	df_related_info anchor = make_related_anchor();
	anchor.title = df_intern(df_cs("Don't Look Up"));
	anchor.year = 2021;
	anchor.kind = DF_MEDIA_KIND_FILM;

	df_index_file candidate = make_related_candidate(df_cs("Dont.Look.Up.2021.720p.mkv"));
	candidate.metadata.title = df_interned_of(df_cs("Dont Look Up"));
	candidate.metadata.year = 2021;
	candidate.metadata.kind = DF_MEDIA_KIND_FILM;

	const df_search_result match = match_related(t, &anchor, df_cs("Dont.Look.Up.2021.720p.mkv"), &candidate);
	df_expect_bool_eq(t, true, df_search_result_is_match(&match), "another release of the film is related", __FILE__,
	                  __LINE__);
	df_expect_text_ieq(t, df_cs("film"), matched_axis(&match), "film axis", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, match.distance, "title and year agree", __FILE__, __LINE__);

	candidate.metadata.year = 0;
	df_expect_i32_eq(t, 1, match_related(t, &anchor, df_cs("Dont.Look.Up.2021.720p.mkv"), &candidate).distance,
	                 "only the title agrees", __FILE__, __LINE__);

	candidate.metadata.year = 1984;
	const df_search_result diff_year = match_related(t, &anchor, df_cs("Dont.Look.Up.2021.720p.mkv"), &candidate);
	df_expect_bool_eq(t, false, df_search_result_is_match(&diff_year), "a film of another year is another film",
	                  __FILE__, __LINE__);

	candidate.metadata.year = 2021;
	candidate.metadata.kind = DF_MEDIA_KIND_NONE;
	const df_search_result home_vid = match_related(t, &anchor, df_cs("Dont.Look.Up.2021.720p.mkv"), &candidate);
	df_expect_bool_eq(t, false, df_search_result_is_match(&home_vid),
	                  "a home video of the same name is no copy of the film", __FILE__, __LINE__);
}

static void should_match_related_by_capture_time(dd_test* t)
{
	df_related_info anchor = make_related_anchor();
	anchor.metadata_created = make_date(2020, 5, 1, 12, 0, 0);

	df_index_file candidate = make_related_candidate(df_cs("burst.jpg"));
	df_date_pack_add(&candidate.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2020, 5, 1, 12, 0, 30),
	                 DF_DATE_PACK_NO_OFFSET);

	const df_search_result match = match_related(t, &anchor, df_cs("burst.jpg"), &candidate);
	df_expect_bool_eq(t, true, df_search_result_is_match(&match), "a near capture time is related", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("time"), matched_axis(&match), "time axis", __FILE__, __LINE__);
	df_expect_i32_eq(t, 30, match.distance, "distance is the gap in seconds", __FILE__, __LINE__);

	df_date_pack_clear(&candidate.metadata.dates);
	df_date_pack_add(&candidate.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2020, 5, 3, 12, 0, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	const df_search_result far = match_related(t, &anchor, df_cs("burst.jpg"), &candidate);
	df_expect_bool_eq(t, false, df_search_result_is_match(&far), "outside the window is not the same time", __FILE__,
	                  __LINE__);

	// A whole collection copied in one pass shares a file time, which would otherwise make every
	// item in it equally and meaninglessly close.
	df_index_file file_time_only = make_related_candidate(df_cs("copied.jpg"));
	file_time_only.has_metadata = false;
	file_time_only.file_created = anchor.metadata_created;
	const df_search_result fto = match_related(t, &anchor, df_cs("copied.jpg"), &file_time_only);
	df_expect_bool_eq(t, false, df_search_result_is_match(&fto), "file time alone is not capture time", __FILE__,
	                  __LINE__);
}

static void should_match_related_by_capture_place(dd_test* t)
{
	df_related_info anchor = make_related_anchor();
	anchor.gps = (df_gps){51.5007, -0.1246};

	df_index_file candidate = make_related_candidate(df_cs("nearby.jpg"));
	candidate.metadata.coordinate = (df_gps){51.5033, -0.1195};

	const df_search_result match = match_related(t, &anchor, df_cs("nearby.jpg"), &candidate);
	df_expect_bool_eq(t, true, df_search_result_is_match(&match), "a near capture place is related", __FILE__,
	                  __LINE__);
	df_expect_text_ieq(t, df_cs("location"), matched_axis(&match), "location axis", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, match.distance > 0 && match.distance < 1000, "distance is metres apart", __FILE__,
	                  __LINE__);

	candidate.metadata.coordinate = (df_gps){48.8584, 2.2945};
	const df_search_result far = match_related(t, &anchor, df_cs("nearby.jpg"), &candidate);
	df_expect_bool_eq(t, false, df_search_result_is_match(&far), "outside the window is not the same place", __FILE__,
	                  __LINE__);
}

// An item can be near in time and in place at once. It belongs to one group, so the strongest
// relation decides which, and it is never listed twice.
static void should_report_the_strongest_related_axis(dd_test* t)
{
	df_related_info anchor = make_related_anchor();
	anchor.metadata_created = make_date(2020, 5, 1, 12, 0, 0);
	anchor.gps = (df_gps){51.5007, -0.1246};
	anchor.album = df_intern(df_cs("Album"));

	df_index_file candidate = make_related_candidate(df_cs("everything.jpg"));
	df_date_pack_add(&candidate.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, anchor.metadata_created,
	                 DF_DATE_PACK_NO_OFFSET);
	candidate.metadata.coordinate = anchor.gps;
	df_test_set_detail(&candidate.metadata, album, df_interned_of(df_cs("Album")));

	const df_search_result r1 = match_related(t, &anchor, df_cs("everything.jpg"), &candidate);
	df_expect_text_ieq(t, df_cs("album"), matched_axis(&r1), "album outranks time and place", __FILE__, __LINE__);

	df_test_set_detail(&candidate.metadata, album, df_interned_empty());
	const df_search_result r2 = match_related(t, &anchor, df_cs("everything.jpg"), &candidate);
	df_expect_text_ieq(t, df_cs("time"), matched_axis(&r2), "time outranks place", __FILE__, __LINE__);

	df_date_pack_clear(&candidate.metadata.dates);
	const df_search_result r3 = match_related(t, &anchor, df_cs("everything.jpg"), &candidate);
	df_expect_text_ieq(t, df_cs("location"), matched_axis(&r3), "place is the weakest relation", __FILE__, __LINE__);
}

static df_index_file make_taken_item(int64_t d, dd_string person)
{
	df_index_file item;
	memset(&item, 0, sizeof item);
	item.ft = df_files_file_type_from_name(df_cs("photo.jpg"));
	item.name = df_interned_of(df_cs("photo.jpg"));
	item.has_metadata = true;
	df_date_pack_add(&item.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, d, DF_DATE_PACK_NO_OFFSET);
	if (person.len > 0)
	{
		char qbuf[DF_LINE_CAP];
		item.metadata.people = df_interned_of(df_quote_term_value(person, dd_slice_of((uint8_t*)qbuf, sizeof qbuf)));
	}
	return item;
}

static bool found_in_folder(const df_search* search, const df_index_file* item, dd_string folder)
{
	uint8_t pbuf[DF_PATH_CAP];
	const dd_string path = combine_path(folder, df_cs("photo.jpg"), dd_slice_of(pbuf, sizeof pbuf));
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, search, 0, NULL, NULL);
	const df_search_result r = df_search_matcher_match_item(&matcher, path, item);
	df_search_matcher_free(&matcher);
	return df_search_result_is_match(&r);
}

// docs/product.md#selection-and-viewing: On this day finds its day and month in every year, by the Original date,
// and leaves out what Options says - a folder with every folder in it, and a person - reading back as it shows.
static void should_find_a_day_and_month_in_every_year_with_on_this_day(dd_test* t)
{
	struct
	{
		uint8_t b1[DF_PATH_CAP];
		uint8_t b2[DF_PATH_CAP];
		uint8_t b3[DF_PATH_CAP];
		uint8_t b4[DF_PATH_CAP];
		df_search christmas_eve;
		df_search leap_day;
		df_search without;
		char wbuf[DF_PATH_CAP];
		df_search reparsed;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string kept = as_platform_path(df_cs("c:\\photos\\kept"), dd_slice_of(storage->b1, sizeof storage->b1));
	const dd_string left_out = as_platform_path(df_cs("c:\\photos\\left out"),
	                                            dd_slice_of(storage->b2, sizeof storage->b2));
	const dd_string deeper = combine_path(left_out, df_cs("deeper"), dd_slice_of(storage->b3, sizeof storage->b3));
	const dd_string left_outside = as_platform_path(df_cs("c:\\photos\\left outside"),
	                                                dd_slice_of(storage->b4, sizeof storage->b4));

	df_search_init(&storage->christmas_eve);
	(void)df_on_this_day_search(12, 24, NULL, &storage->christmas_eve);
	{
		const df_index_file f = make_taken_item(make_date(2019, 12, 24, 10, 0, 0), df_string_empty());
		df_expect_bool_eq(t, true, found_in_folder(&storage->christmas_eve, &f, kept), "the day finds itself", __FILE__,
		                  __LINE__);
	}
	{
		const df_index_file f = make_taken_item(make_date(2005, 12, 24, 18, 0, 0), df_string_empty());
		df_expect_bool_eq(t, true, found_in_folder(&storage->christmas_eve, &f, kept), "in any year", __FILE__,
		                  __LINE__);
	}
	{
		const df_index_file f = make_taken_item(make_date(2019, 12, 25, 10, 0, 0), df_string_empty());
		df_expect_bool_eq(t, false, found_in_folder(&storage->christmas_eve, &f, kept), "and no other day", __FILE__,
		                  __LINE__);
	}

	df_search_init(&storage->leap_day);
	(void)df_on_this_day_search(2, 29, NULL, &storage->leap_day);
	{
		const df_index_file f = make_taken_item(make_date(2020, 2, 29, 12, 0, 0), df_string_empty());
		df_expect_bool_eq(t, true, found_in_folder(&storage->leap_day, &f, kept), "29 February finds itself", __FILE__,
		                  __LINE__);
	}
	{
		const df_index_file f = make_taken_item(make_date(2021, 3, 1, 12, 0, 0), df_string_empty());
		df_expect_bool_eq(t, false, found_in_folder(&storage->leap_day, &f, kept),
		                  "and not 1 March in a year without one", __FILE__, __LINE__);
	}
	{
		const df_index_file f = make_taken_item(make_date(2021, 2, 28, 12, 0, 0), df_string_empty());
		df_expect_bool_eq(t, false, found_in_folder(&storage->leap_day, &f, kept), "nor 28 February", __FILE__,
		                  __LINE__);
	}

	const dd_string ex_folders[] = {left_out, df_cs("not a folder")};
	const dd_string ex_people[] = {df_cs("Ann Lee")};
	df_on_this_day_exclusions exclusions;
	memset(&exclusions, 0, sizeof exclusions);
	exclusions.folders = (dd_view_string){ex_folders, 2};
	exclusions.people = (dd_view_string){ex_people, 1};

	df_search_init(&storage->without);
	(void)df_on_this_day_search(12, 24, &exclusions, &storage->without);
	const int64_t christmas = make_date(2019, 12, 24, 10, 0, 0);

	{
		const df_index_file f = make_taken_item(christmas, df_cs("Ann Lee"));
		df_expect_bool_eq(t, false, found_in_folder(&storage->without, &f, kept), "a person left out is left out",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, found_in_folder(&storage->christmas_eve, &f, left_out),
		                  "and what is left out is found by a search that does not say so", __FILE__, __LINE__);
	}
	{
		const df_index_file f = make_taken_item(christmas, df_cs("Bob Lee"));
		df_expect_bool_eq(t, true, found_in_folder(&storage->without, &f, kept), "and only that person", __FILE__,
		                  __LINE__);
	}
	{
		const df_index_file f = make_taken_item(christmas, df_string_empty());
		df_expect_bool_eq(t, false, found_in_folder(&storage->without, &f, left_out), "a folder left out is left out",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, false, found_in_folder(&storage->without, &f, deeper), "with every folder in it", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, found_in_folder(&storage->without, &f, left_outside),
		                  "but not a folder whose name only begins the same", __FILE__, __LINE__);
	}

	// A line that names no folder by its path leaves nothing out, rather than every item whose text holds it.
	int32_t folder_term_count = 0;
	for (size_t i = 0; i < storage->without.term_count; ++i)
	{
		if (storage->without.terms[i].type == DF_SEARCH_TERM_FOLDER)
		{
			++folder_term_count;
		}
	}
	df_expect_i32_eq(t, 1, folder_term_count, "one folder left out", __FILE__, __LINE__);

	// The search is the text the address box shows, so Back, a favorite or an agent finds the same items.
	df_search_init(&storage->reparsed);
	(void)df_search_parse(df_search_text(&storage->without, dd_slice_of((uint8_t*)storage->wbuf, sizeof storage->wbuf)),
	                      &storage->reparsed);
	df_expect_bool_eq(t, true, search_terms_eq(&storage->reparsed, &storage->without), "it reads back as it is written",
	                  __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

// docs/product.md#related-items: Related's On this day group holds the anchor's capture day and month in other years -
// after the same time, before the same place - and leaves out what Options leaves out of On this day.
static void should_relate_the_same_day_in_other_years_as_on_this_day(dd_test* t)
{
	const df_on_this_day_exclusions* saved = df_current_on_this_day_exclusions();
	df_set_on_this_day_exclusions(dd_view_string_make(NULL, 0), dd_view_string_make(NULL, 0));

	df_related_info anchor = make_related_anchor();
	anchor.metadata_created = make_date(2019, 12, 24, 10, 0, 0);
	anchor.gps = (df_gps){51.5007, -0.1246};

	df_index_file earlier = make_related_candidate(df_cs("christmas-2015.jpg"));
	df_date_pack_add(&earlier.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2015, 12, 24, 10, 0, 30),
	                 DF_DATE_PACK_NO_OFFSET);

	const df_search_result match = match_related(t, &anchor, df_cs("christmas-2015.jpg"), &earlier);
	df_expect_text_ieq(t, df_cs("on this day"), matched_axis(&match), "another year's same day is On this day",
	                   __FILE__, __LINE__);
	df_expect_i32_eq(t, 4 * 24 * 60 * 60 + 30, match.distance, "the years apart, then the time of day", __FILE__,
	                 __LINE__);

	earlier.metadata.coordinate = anchor.gps;
	const df_search_result r_place = match_related(t, &anchor, df_cs("christmas-2015.jpg"), &earlier);
	df_expect_text_ieq(t, df_cs("on this day"), matched_axis(&r_place), "On this day outranks the same place", __FILE__,
	                   __LINE__);

	// Left out of On this day, it is found by its place as it was before there was a group for the day.
	char pbuf[64];
	earlier.metadata.people = df_interned_of(
		df_quote_term_value(df_cs("Ann Lee"), dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
	const dd_string ex_people[] = {df_cs("Ann Lee")};
	df_set_on_this_day_exclusions(dd_view_string_make(NULL, 0), (dd_view_string){ex_people, 1});
	const df_search_result r_excl = match_related(t, &anchor, df_cs("christmas-2015.jpg"), &earlier);
	df_expect_text_ieq(t, df_cs("location"), matched_axis(&r_excl),
	                   "a person left out of On this day is left out of its group", __FILE__, __LINE__);
	df_set_on_this_day_exclusions(dd_view_string_make(NULL, 0), dd_view_string_make(NULL, 0));

	df_index_file same_day = make_related_candidate(df_cs("later.jpg"));
	df_date_pack_add(&same_day.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2019, 12, 24, 11, 0, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	const df_search_result r_same = match_related(t, &anchor, df_cs("later.jpg"), &same_day);
	df_expect_text_ieq(t, df_cs("time"), matched_axis(&r_same), "the same day of the same year is the same time",
	                   __FILE__, __LINE__);

	// A file's own stamp says when it was copied, not when it was taken.
	df_index_file copied = make_related_candidate(df_cs("copied.jpg"));
	copied.metadata.title = df_interned_of(df_cs("Copied"));
	copied.file_created = make_date(2015, 12, 24, 12, 0, 0);
	const df_search_result r_cop = match_related(t, &anchor, df_cs("copied.jpg"), &copied);
	df_expect_bool_eq(t, false, df_search_result_is_match(&r_cop), "a file stamp alone is not On this day", __FILE__,
	                  __LINE__);

	df_index_file next_day = make_related_candidate(df_cs("boxing-day.jpg"));
	df_date_pack_add(&next_day.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, make_date(2015, 12, 25, 10, 0, 0),
	                 DF_DATE_PACK_NO_OFFSET);
	const df_search_result r_next = match_related(t, &anchor, df_cs("boxing-day.jpg"), &next_day);
	df_expect_bool_eq(t, false, df_search_result_is_match(&r_next), "another day is not", __FILE__, __LINE__);

	if (saved != NULL)
	{
		df_set_on_this_day_exclusions(saved->folders, saved->people);
		df_shared_release(&saved->shared);
	}
}

// A file matched by two overlapping selectors is still one file. `folders_scanned` only stops a
// folder being walked twice within one selector, so the result set is what has to hold the rule.
static void should_list_an_item_once(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t raw_buf[DF_PATH_CAP];
		df_search s1;
		df_search s2;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_test_shared_context* stc = df_test_shared_context_get(t);
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const dd_string raw = combine_path(tf, df_cs("raw"), dd_slice_of(storage->raw_buf, sizeof storage->raw_buf));

	const df_item_selector whole_tree = df_item_selector_make(tf, true, df_string_empty());
	const df_item_selector sub_folder = df_item_selector_make(raw, true, df_string_empty());

	df_search_init(&storage->s1);
	df_search_init(&storage->s2);
	(void)df_search_add_selector(&storage->s1, &whole_tree);
	(void)df_search_add_selector(&storage->s2, &whole_tree);
	(void)df_search_add_selector(&storage->s2, &sub_folder);

	const int32_t tree_only = df_count_search_results(&stc->test_index, &storage->s1);
	const int32_t overlapping = df_count_search_results(&stc->test_index, &storage->s2);
	df_expect_i32_eq(t, tree_only, overlapping, "an overlapping selector adds no items", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_match_related(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_index_file item_file;
		df_search rel_search;
		df_index_file different_size;
		df_search related_search;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_test_shared_context* stc = df_test_shared_context_get(t);
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const dd_string path = combine_path(tf, df_cs("Test.jpg"),
	                                    dd_slice_of(storage->path_buf, sizeof storage->path_buf));

	const df_index_folder* folder = df_index_items_find(&stc->test_index.items, tf);
	df_index_state_scan_item(&stc->test_index, folder, path, true, false, false, false, 0, false,
	                         df_files_file_type_from_name(sys_path_file_name(path)), false, false, false, NULL, 0);
	if (folder != NULL)
	{
		df_index_folder_release(folder);
	}

	memset(&storage->item_file, 0, sizeof storage->item_file);
	if (!df_expect_bool_eq(t, true, df_index_state_find_item(&stc->test_index, path, &storage->item_file),
	                       "find Test.jpg", __FILE__, __LINE__))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	const df_index_folder* scanned_folder = df_index_items_find(&stc->test_index.items, tf);
	const df_index_file* scanned_file = scanned_folder != NULL
	                                        ? df_index_folder_find_file(scanned_folder, df_cs("Test.jpg"))
	                                        : NULL;
	df_item item;
	memset(&item, 0, sizeof item);
	if (scanned_folder != NULL && scanned_file != NULL)
	{
		df_item_init_file(&item, scanned_folder, scanned_file);
	}

	df_related_info r;
	memset(&r, 0, sizeof r);
	df_related_info_load(&r, &item);
	if (scanned_folder != NULL)
	{
		df_index_folder_release(scanned_folder);
	}

	df_search_init(&storage->rel_search);
	df_search_set_related(&storage->rel_search, &r);
	char sum_buf[DF_LINE_CAP];
	// The item the search started at, then the perceptual copies that duplicate search can also see.
	df_expect_text_ieq(
		t,
		df_cs(
			"duplicate:Small.jpg duplicate:Test.jpg duplicate:Test180.jpg duplicate:Test270.jpg duplicate:Test90.jpg"),
		related_result_summary(&stc->test_index, &storage->rel_search, dd_slice_of((uint8_t*)sum_buf, sizeof sum_buf)),
		"Related", __FILE__, __LINE__);

	r.group = 0;
	storage->different_size = storage->item_file;
	storage->different_size.name = df_interned_of(df_cs("different-name.jpg"));
	storage->different_size.size += 1;
	storage->different_size.has_phash = false;

	df_search_init(&storage->related_search);
	df_search_set_related(&storage->related_search, &r);
	(void)df_search_matcher_init(&storage->matcher, &storage->related_search, 0, NULL, NULL);
	const df_search_result res = df_search_matcher_match_item(&storage->matcher, df_string_empty(),
	                                                          &storage->different_size);

	// Equal CRC is evidence of a copy only when the sizes agree, so a bumped size has to fall through
	// the duplicate rules. It is still the same photo, so capture time catches it.
	df_expect_text_ieq(t, df_cs("time"), matched_axis(&res), "Related CRC requires equal size", __FILE__, __LINE__);
	df_search_matcher_free(&storage->matcher);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_not_treat_anchored_perceptual_group_as_pairwise_duplicate(dd_test* t)
{
	const int32_t bits[] = {1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16,
	                        17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
	const uint64_t base = phash_bits(bits, sizeof bits / sizeof bits[0]);
	const uint64_t left = (base & ~(UINT64_C(1) << 1) & ~(UINT64_C(1) << 2) & ~(UINT64_C(1) << 3)) |
	                      (UINT64_C(1) << 32) | (UINT64_C(1) << 33) | (UINT64_C(1) << 34);
	const uint64_t right = (base & ~(UINT64_C(1) << 4) & ~(UINT64_C(1) << 5) & ~(UINT64_C(1) << 6)) |
	                       (UINT64_C(1) << 35) | (UINT64_C(1) << 36) | (UINT64_C(1) << 37);

	df_related_info related;
	memset(&related, 0, sizeof related);
	related.path = df_intern(df_cs("c:\\photos\\left.jpg"));
	related.name = df_intern(df_cs("left.jpg"));
	related.ft = df_files_file_type_from_name(df_cs("left.jpg"));
	related.group = 7;
	related.duplicate_grade = DF_COPY_GRADE_SAME_PICTURE;
	related.metadata_created = make_date(2026, 1, 1, 12, 0, 0);
	related.phash = (df_phash_rotations){{left, 0, 0, 0}};
	related.dimensions = (ld_size){100, 100};
	related.is_loaded = true;

	df_index_file candidate;
	memset(&candidate, 0, sizeof candidate);
	candidate.name = df_interned_of(df_cs("right.jpg"));
	candidate.ft = df_files_file_type_from_name(df_interned_text(candidate.name));
	candidate.has_metadata = true;
	df_date_pack_add(&candidate.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, related.metadata_created,
	                 DF_DATE_PACK_NO_OFFSET);
	candidate.metadata.width = 100;
	candidate.metadata.height = 100;
	df_index_file_set_phash(&candidate, (df_phash_rotations){{right, 0, 0, 0}});
	candidate.duplicates = (df_duplicate_info){.group = 7, .count = 3, .grade = DF_COPY_GRADE_SAME_PICTURE};

	df_expect_i32_eq(t, 12, df_phash_distance(left, right), "non-anchor pair distance", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_dup_match_matched(df_dup_match(&related, &candidate)),
	                  "sharing an anchored perceptual group is not pairwise duplicate evidence", __FILE__, __LINE__);

	df_index_file_set_phash(&candidate, (df_phash_rotations){{base, 0, 0, 0}});
	df_expect_i32_eq(t, (int32_t)DF_COPY_GRADE_SAME_PICTURE, (int32_t)df_dup_match(&related, &candidate).grade,
	                 "direct perceptual evidence against the queried item still matches", __FILE__, __LINE__);

	related.duplicate_crowded = true;
	df_expect_bool_eq(t, false, df_dup_match_matched(df_dup_match(&related, &candidate)),
	                  "a crowd-declined burst frame is not a related duplicate", __FILE__, __LINE__);
	related.duplicate_crowded = false;
	candidate.duplicates = (df_duplicate_info){.group = 7,
	                                           .count = 3,
	                                           .same_picture_crowded = 1,
	                                           .grade = DF_COPY_GRADE_SAME_PICTURE};
	df_expect_bool_eq(t, false, df_dup_match_matched(df_dup_match(&related, &candidate)),
	                  "a candidate from a crowd-declined burst is not a related duplicate", __FILE__, __LINE__);
}

static void should_use_only_exact_groups_for_related_duplicate_shortcut(dd_test* t)
{
	const int32_t bits[] = {1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16,
	                        17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
	const uint64_t base = phash_bits(bits, sizeof bits / sizeof bits[0]);
	const uint64_t turned = (base & ~(UINT64_C(1) << 1) & ~(UINT64_C(1) << 2) & ~(UINT64_C(1) << 3)) |
	                        (UINT64_C(1) << 32) | (UINT64_C(1) << 33) | (UINT64_C(1) << 34);

	df_related_info related;
	memset(&related, 0, sizeof related);
	related.path = df_intern(df_cs("c:\\photos\\original.jpg"));
	related.name = df_intern(df_cs("original.jpg"));
	related.ft = df_files_file_type_from_name(df_cs("original.jpg"));
	related.group = 11;
	related.exact_group = 1;
	related.duplicate_grade = DF_COPY_GRADE_IDENTICAL;
	related.metadata_created = make_date(2026, 1, 1, 12, 0, 0);
	related.phash = (df_phash_rotations){{base, 0, 0, 0}};
	related.dimensions = (ld_size){100, 100};
	related.is_loaded = true;

	df_index_file candidate;
	memset(&candidate, 0, sizeof candidate);
	candidate.name = df_interned_of(df_cs("turned.jpg"));
	candidate.ft = df_files_file_type_from_name(df_interned_text(candidate.name));
	candidate.has_metadata = true;
	df_date_pack_add(&candidate.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, related.metadata_created,
	                 DF_DATE_PACK_NO_OFFSET);
	candidate.metadata.width = 100;
	candidate.metadata.height = 100;
	df_index_file_set_phash(&candidate, (df_phash_rotations){{turned, 0, 0, 0}});
	candidate.duplicates = (df_duplicate_info){.group = 11, .count = 4, .grade = DF_COPY_GRADE_IDENTICAL};
	candidate.exact_duplicate_group = 2;

	df_expect_i32_eq(t, (int32_t)DF_COPY_GRADE_SAME_PICTURE, (int32_t)df_dup_match(&related, &candidate).grade,
	                 "a mixed group does not reuse another exact pair's grade", __FILE__, __LINE__);

	candidate.exact_duplicate_group = related.exact_group;
	df_expect_i32_eq(t, (int32_t)DF_COPY_GRADE_IDENTICAL, (int32_t)df_dup_match(&related, &candidate).grade,
	                 "the exact shortcut still applies within the same exact subgroup", __FILE__, __LINE__);
}

static void should_clear_exact_duplicate_shortcut_outside_collection(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t r1_buf[DF_PATH_CAP];
		uint8_t r2_buf[DF_PATH_CAP];
		uint8_t fa_buf[DF_PATH_CAP];
		uint8_t fb_buf[DF_PATH_CAP];
		uint8_t sa_buf[DF_PATH_CAP];
		uint8_t sb_buf[DF_PATH_CAP];
		uint8_t tj_buf[DF_PATH_CAP];
		uint8_t sj_buf[DF_PATH_CAP];
		df_index_state index;
		df_index_file fa_file;
		df_index_file sa_file;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const dd_string first_root = df_test_temps_next_folder(df_cs("outside-exact-first"),
	                                                       dd_slice_of(storage->r1_buf, sizeof storage->r1_buf));
	const dd_string second_root = df_test_temps_next_folder(df_cs("outside-exact-second"),
	                                                        dd_slice_of(storage->r2_buf, sizeof storage->r2_buf));
	const dd_string first_a = combine_path(first_root, df_cs("first-a.jpg"),
	                                       dd_slice_of(storage->fa_buf, sizeof storage->fa_buf));
	const dd_string first_b = combine_path(first_root, df_cs("first-b.jpg"),
	                                       dd_slice_of(storage->fb_buf, sizeof storage->fb_buf));
	const dd_string second_a = combine_path(second_root, df_cs("second-a.jpg"),
	                                        dd_slice_of(storage->sa_buf, sizeof storage->sa_buf));
	const dd_string second_b = combine_path(second_root, df_cs("second-b.jpg"),
	                                        dd_slice_of(storage->sb_buf, sizeof storage->sb_buf));
	const dd_string test_jpg = combine_path(tf, df_cs("Test.jpg"),
	                                        dd_slice_of(storage->tj_buf, sizeof storage->tj_buf));
	const dd_string small_jpg = combine_path(tf, df_cs("Small.jpg"),
	                                         dd_slice_of(storage->sj_buf, sizeof storage->sj_buf));

	(void)copy_file_test(test_jpg, first_a);
	(void)copy_file_test(test_jpg, first_b);
	(void)copy_file_test(small_jpg, second_a);
	(void)copy_file_test(small_jpg, second_b);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state_init(&storage->index, &locations);

	df_index_roots first_roots;
	df_index_roots_init(&first_roots);
	const dd_string fr = df_intern(first_root);
	(void)test_array_push_copy(&first_roots.folders, &fr);
	df_index_state_index_roots(&storage->index, &first_roots, dd_view_string_make(NULL, 0));
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);
	df_index_roots_free(&first_roots);

	memset(&storage->fa_file, 0, sizeof storage->fa_file);
	(void)df_index_state_find_item(&storage->index, first_a, &storage->fa_file);
	df_expect_bool_eq(t, true, storage->fa_file.exact_duplicate_group != 0, "first collection earned an exact group",
	                  __FILE__, __LINE__);

	df_index_roots second_roots;
	df_index_roots_init(&second_roots);
	const dd_string sr = df_intern(second_root);
	(void)test_array_push_copy(&second_roots.folders, &sr);
	df_index_state_index_roots(&storage->index, &second_roots, dd_view_string_make(NULL, 0));
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&storage->index);
	df_index_roots_free(&second_roots);

	memset(&storage->fa_file, 0, sizeof storage->fa_file);
	(void)df_index_state_find_item(&storage->index, first_a, &storage->fa_file);
	memset(&storage->sa_file, 0, sizeof storage->sa_file);
	(void)df_index_state_find_item(&storage->index, second_a, &storage->sa_file);

	df_related_info related;
	memset(&related, 0, sizeof related);
	related.path = df_intern(first_a);
	related.ft = df_files_file_type_from_name(first_a);
	related.size = storage->fa_file.size;
	related.crc32c = storage->fa_file.crc32c;
	related.exact_group = storage->fa_file.exact_duplicate_group;
	related.is_loaded = true;

	df_expect_u32_eq(t, 0u, related.exact_group, "outside collection rows do not keep stale exact group ids", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, df_dup_match_matched(df_dup_match(&related, &storage->sa_file)),
	                  "a stale outside exact id cannot match an unrelated current exact group", __FILE__, __LINE__);

	(void)df_async_drain(1024);
	df_index_state_free(&storage->index);
	df_location_cache_free(&locations);
	dd_free(t->alloc, storage, sizeof *storage);
}

// A related search written as text - a favorite, a saved search, or typed into the address
// box - carries only the path, so the query must resolve the rest instead of matching
// against unloaded fields.
static void should_match_related_from_text(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_search rel;
		char fbuf[DF_PATH_CAP];
		df_search reparsed;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_test_shared_context* stc = df_test_shared_context_get(t);
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const dd_string path = combine_path(tf, df_cs("Test.jpg"),
	                                    dd_slice_of(storage->path_buf, sizeof storage->path_buf));

	const df_index_folder* folder = df_index_items_find(&stc->test_index.items, tf);
	df_index_state_scan_item(&stc->test_index, folder, path, true, false, false, false, 0, false,
	                         df_files_file_type_from_name(sys_path_file_name(path)), false, false, false, NULL, 0);
	if (folder != NULL)
	{
		df_index_folder_release(folder);
	}

	const df_index_folder* scanned_folder = df_index_items_find(&stc->test_index.items, tf);
	const df_index_file* scanned_file = scanned_folder != NULL
	                                        ? df_index_folder_find_file(scanned_folder, df_cs("Test.jpg"))
	                                        : NULL;
	df_item item;
	memset(&item, 0, sizeof item);
	if (scanned_folder != NULL && scanned_file != NULL)
	{
		df_item_init_file(&item, scanned_folder, scanned_file);
	}

	df_related_info r;
	memset(&r, 0, sizeof r);
	df_related_info_load(&r, &item);
	if (scanned_folder != NULL)
	{
		df_index_folder_release(scanned_folder);
	}

	df_search_init(&storage->rel);
	df_search_set_related(&storage->rel, &r);
	df_search_init(&storage->reparsed);
	(void)df_search_parse(df_search_format_terms(&storage->rel,
	                                             dd_slice_of((uint8_t*)storage->fbuf, sizeof storage->fbuf)),
	                      &storage->reparsed);

	df_expect_bool_eq(t, true, df_search_has_related(&storage->reparsed), "related survives a text round trip",
	                  __FILE__, __LINE__);
	df_expect_text_ieq(t, path, storage->reparsed.related.path, "related path", __FILE__, __LINE__);

	// Every field the axes compare has to be recovered from the index, so a favorite answers with the
	// same relations as the command that created it.
	char s1[DF_LINE_CAP];
	char s2[DF_LINE_CAP];
	df_expect_text_ieq(t, related_result_summary(&stc->test_index, &storage->rel, dd_slice_of((uint8_t*)s1, sizeof s1)),
	                   related_result_summary(&stc->test_index, &storage->reparsed,
	                                          dd_slice_of((uint8_t*)s2, sizeof s2)),
	                   "related search from text", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_parse_search(dd_test* t)
{
	const char* message = "Should tokenize search";
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	df_array parts;
	df_array_init(&parts, sizeof(df_search_part));

	(void)df_search_tokenize(
		df_cs("  (#tree or house)    -nega-tive aperture:f/2.0   's\"om:e#inv-lid~s' -description:\"hello world\" tag "
	          ": spaces c:\\test 12:00 or -#tree|ant"),
		&parts, &scratch);

	if (df_expect_bool_eq(t, true, parts.count >= 11, message, __FILE__, __LINE__))
	{
		const df_search_part* p = (const df_search_part*)parts.p;

		df_expect_bool_eq(t, true, p[0].modifier.positive, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, DF_SEARCH_BOOL_NONE, (int32_t)p[0].modifier.logical_op, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, p[0].modifier.begin_group, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, p[0].modifier.end_group, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("tag"), p[0].scope, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("tree"), p[0].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, true, p[1].modifier.positive, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, DF_SEARCH_BOOL_OR, (int32_t)p[1].modifier.logical_op, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, p[1].modifier.begin_group, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, p[1].modifier.end_group, message, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, p[1].scope.len == 0, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("house"), p[1].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, false, p[2].modifier.positive, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, DF_SEARCH_BOOL_NONE, (int32_t)p[2].modifier.logical_op, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, p[2].modifier.begin_group, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, p[2].modifier.end_group, message, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, p[2].scope.len == 0, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("nega-tive"), p[2].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, true, p[3].modifier.positive, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, DF_SEARCH_BOOL_NONE, (int32_t)p[3].modifier.logical_op, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, p[3].modifier.begin_group, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, p[3].modifier.end_group, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("aperture"), p[3].scope, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("f/2.0"), p[3].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, true, p[4].modifier.positive, message, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, p[4].scope.len == 0, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("s\"om:e#inv-lid~s"), p[4].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, false, p[5].modifier.positive, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("description"), p[5].scope, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("hello world"), p[5].term, message, __FILE__, __LINE__);

		df_expect_text_ieq(t, df_cs("tag"), p[6].scope, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("spaces"), p[6].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, true, p[7].modifier.positive, message, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, p[7].scope.len == 0, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("c:\\test"), p[7].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, true, p[8].modifier.positive, message, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, p[8].scope.len == 0, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("12:00"), p[8].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, false, p[9].modifier.positive, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, DF_SEARCH_BOOL_OR, (int32_t)p[9].modifier.logical_op, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("tag"), p[9].scope, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("tree"), p[9].term, message, __FILE__, __LINE__);

		df_expect_bool_eq(t, true, p[10].modifier.positive, message, __FILE__, __LINE__);
		df_expect_i32_eq(t, DF_SEARCH_BOOL_OR, (int32_t)p[10].modifier.logical_op, message, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, p[10].scope.len == 0, message, __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("ant"), p[10].term, message, __FILE__, __LINE__);
	}

	df_array_clear(&parts);
	(void)df_search_tokenize(df_cs("loc: London, UK 5km"), &parts, &scratch);
	if (df_expect_i32_eq(t, 3, (int32_t)parts.count, "a comma separates without creating a term", __FILE__, __LINE__))
	{
		const df_search_part* p = (const df_search_part*)parts.p;
		df_expect_text_ieq(t, df_cs("loc"), p[0].scope, "location scope is retained", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("London"), p[0].term, "location term", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, p[1].after_comma, "a comma binds the following token", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("UK"), p[1].term, "comma bound token", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, p[2].after_comma, "a space does not bind", __FILE__, __LINE__);
	}

	// A comma-bound '-' is a sign only where a latitude precedes it. Everywhere else the comma
	// separates terms and the '-' negates the one after it, as it did before coordinates had signs.
	df_array_clear(&parts);
	(void)df_search_tokenize(df_cs("loc:51.5142,-0.0985"), &parts, &scratch);
	if (df_expect_i32_eq(t, 2, (int32_t)parts.count, "a coordinate tokenizes as two components", __FILE__, __LINE__))
	{
		const df_search_part* p = (const df_search_part*)parts.p;
		df_expect_bool_eq(t, true, p[1].modifier.positive, "a longitude's sign is not a negation", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("-0.0985"), p[1].term, "the sign stays with the longitude", __FILE__, __LINE__);
	}

	df_array_clear(&parts);
	(void)df_search_tokenize(df_cs("sunset, -2019"), &parts, &scratch);
	if (df_expect_i32_eq(t, 2, (int32_t)parts.count, "a comma separates two terms", __FILE__, __LINE__))
	{
		const df_search_part* p = (const df_search_part*)parts.p;
		df_expect_bool_eq(t, false, p[1].modifier.positive, "a '-' after an ordinary term still negates", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs("2019"), p[1].term, "and the number is the negated term", __FILE__, __LINE__);
	}

	df_array_clear(&parts);
	(void)df_search_tokenize(df_cs("loc:London,-2019"), &parts, &scratch);
	if (df_expect_bool_eq(t, true, parts.count > 0, "loc:London,-2019 has parts", __FILE__, __LINE__))
	{
		const df_search_part* back = (const df_search_part*)df_array_at(&parts, parts.count - 1);
		df_expect_bool_eq(t, false, back->modifier.positive, "a place name is not a latitude", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("2019"), back->term, "so the '-' after it negates", __FILE__, __LINE__);
	}

	df_array_free(&parts);
	dd_arena_free(&scratch);
}

static void assert_date_shift(dd_test* t, df_search d, const char* expected_prev, const char* expected_next, int line)
{
	char b1[DF_LINE_CAP];
	char b2[DF_LINE_CAP];
	df_search_next_date(&d, false);
	df_expect_text_ieq(t, df_cs(expected_prev), df_search_text(&d, dd_slice_of((uint8_t*)b1, sizeof b1)), "prev date",
	                   __FILE__, line);
	df_search_next_date(&d, true);
	df_expect_text_ieq(t, df_cs(expected_next), df_search_text(&d, dd_slice_of((uint8_t*)b2, sizeof b2)), "next date",
	                   __FILE__, line);
}

static void should_next_date_search(dd_test* t)
{
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 25, 5, 1972, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "1972-may-24", "1972-may-25", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 1, 1, 2020, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "2019-dec-31", "2020-jan-1", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 1, 1, 0, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "dec-31", "jan-1", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_year(&d, 2010, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "2009", "2010", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_month(&d, 1, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "December", "January", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_month(&d, 1, DF_DATE_PARTS_ANY);
		(void)df_search_add_year(&d, 2010, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "2009-dec", "2010-jan", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 1, 1, 2020, DF_DATE_PARTS_MODIFIED);
		assert_date_shift(t, d, "modified:2019-dec-31", "modified:2020-jan-1", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 1, 1, 0, DF_DATE_PARTS_MODIFIED);
		assert_date_shift(t, d, "modified:dec-31", "modified:jan-1", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_year(&d, 2010, DF_DATE_PARTS_CREATED);
		assert_date_shift(t, d, "created:2009", "created:2010", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_month(&d, 1, DF_DATE_PARTS_CREATED);
		(void)df_search_add_year(&d, 2010, DF_DATE_PARTS_CREATED);
		assert_date_shift(t, d, "created:2009-dec", "created:2010-jan", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_year(&d, 2010, DF_DATE_PARTS_ORIGINAL);
		assert_date_shift(t, d, "original:2009", "original:2010", __LINE__);
	}

	// A leap February has 29 days, and the step read the month without its year - so navigating
	// across the end of February 2024 jumped straight over the 29th in both directions.
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 29, 2, 2024, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "2024-feb-28", "2024-feb-29", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 1, 3, 2024, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "2024-feb-29", "2024-mar-1", __LINE__);
	}

	// 1900 is not a leap year, and a year-less February keeps the 28-day reading it always had.
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 1, 3, 1900, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "1900-feb-28", "1900-mar-1", __LINE__);
	}
	{
		df_search d;
		df_search_init(&d);
		(void)df_search_add_day(&d, 1, 3, 0, DF_DATE_PARTS_ANY);
		assert_date_shift(t, d, "feb-28", "mar-1", __LINE__);
	}
}

static void should_parse_search_input(dd_test* t)
{
	uint8_t tf_buf[DF_PATH_CAP];
	const dd_string base_folder = df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	char tbuf[DF_PATH_CAP];
	df_view_state_open_text(&fx->state, base_folder);
	df_view_state_open_text(&fx->state, df_cs(".."));
	df_expect_text_ieq(t, sys_path_folder(base_folder),
	                   df_search_text(&fx->state.search, dd_slice_of((uint8_t*)tbuf, sizeof tbuf)), "Parse ..",
	                   __FILE__, __LINE__);

	uint8_t rec_buf[DF_PATH_CAP];
	const dd_string expected_rec = combine_path(base_folder, df_cs("**"), dd_slice_of(rec_buf, sizeof rec_buf));
	df_view_state_open_text(&fx->state, base_folder);
	df_view_state_open_text(&fx->state, df_cs("**"));
	df_expect_text_ieq(t, expected_rec, df_search_text(&fx->state.search, dd_slice_of((uint8_t*)tbuf, sizeof tbuf)),
	                   "Parse **", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, base_folder);
	df_view_state_open_text(&fx->state, df_cs("aaa"));
	df_expect_text_ieq(t, df_cs("aaa"), df_search_text(&fx->state.search, dd_slice_of((uint8_t*)tbuf, sizeof tbuf)),
	                   "Parse aaa", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, df_cs("\"aaa\""));
	df_expect_text_ieq(t, df_cs("\"aaa\""), df_search_text(&fx->state.search, dd_slice_of((uint8_t*)tbuf, sizeof tbuf)),
	                   "Parse \"aaa\"", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

static void read_search_parent(const df_search* search, df_search_parent* out)
{
	*out = df_find_parent_search(search);
}

static void read_parent_query(const df_search* search, df_search* out)
{
	*out = df_find_parent_search(search).parent;
}

static void should_parent(dd_test* t)
{
	struct
	{
		df_search s;
		uint8_t rb[DF_PATH_CAP];
		uint8_t p1[DF_PATH_CAP];
		uint8_t p2[DF_PATH_CAP];
		uint8_t p3[DF_PATH_CAP];
		uint8_t tf_buf[DF_PATH_CAP];
		char qbuf[DF_PATH_CAP];
		char tbuf[DF_PATH_CAP];
		uint8_t raw_buf[DF_PATH_CAP];
		uint8_t png_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		df_search rs;
		df_search_parent rp;
		df_search_parent root_parent_1;
		df_search_parent root_parent_2;
		df_search folder_photo_date;
		df_search p;
		df_search place;
		df_search place_parent;
		df_search_parent pp;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string folder = as_platform_path(df_cs("c:\\windows\\system32"),
	                                          dd_slice_of(storage->p1, sizeof storage->p1));
	df_expect_text_ieq(t, as_platform_path(df_cs("c:\\windows"), dd_slice_of(storage->p2, sizeof storage->p2)),
	                   sys_path_folder(folder), "parent test", __FILE__, __LINE__);
	df_expect_text_ieq(t, as_platform_path(df_cs("c:\\"), dd_slice_of(storage->p3, sizeof storage->p3)),
	                   sys_path_folder(sys_path_folder(folder)), "parent test", __FILE__, __LINE__);
	df_expect_text_ieq(t, as_platform_path(df_cs("c:\\"), dd_slice_of(storage->p3, sizeof storage->p3)),
	                   sys_path_folder(sys_path_folder(sys_path_folder(folder))), "parent test", __FILE__, __LINE__);

	const dd_string base_folder = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string bf = df_intern(base_folder);
	(void)test_array_push_copy(&roots.folders, &bf);
	df_index_state_index_roots(&fx->index, &roots, dd_view_string_make(NULL, 0));
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_roots_free(&roots);

	(void)snprintf(storage->qbuf, sizeof storage->qbuf, "%.*s test", (int)base_folder.len, (const char*)base_folder.p);
	df_view_state_open_text(&fx->state, dd_string_cstr(storage->qbuf));
	df_expect_text_ieq(t, base_folder,
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent test", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, combine_path(base_folder, df_cs("raw"),
	                                                 dd_slice_of(storage->raw_buf, sizeof storage->raw_buf)));
	df_expect_text_ieq(t, base_folder,
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent \\raw", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("raw"), fx->state.parent_search.name, "parent name \\raw", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, combine_path(base_folder, df_cs("*.png"),
	                                                 dd_slice_of(storage->png_buf, sizeof storage->png_buf)));
	df_expect_text_ieq(t, base_folder,
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent *.png", __FILE__, __LINE__);

	(void)snprintf(storage->qbuf, sizeof storage->qbuf, "%.*s @photo", (int)base_folder.len,
	               (const char*)base_folder.p);
	df_view_state_open_text(&fx->state, dd_string_cstr(storage->qbuf));
	df_expect_text_ieq(t, base_folder,
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent @photo", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, df_cs("@photo"));
	df_expect_text_ieq(t, df_string_empty(),
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent @photo", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, df_cs("@photo"));
	df_view_state_update_item_groups(&fx->state);
	df_view_state_select_next(&fx->state, true, false, false);
	(void)df_view_state_update_selection(&fx->state);
	// Parent broadens the query. It must not switch to a folder taken from the selection -
	// that would be a different scope, not a wider one.
	df_expect_text_ieq(t, df_string_empty(),
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent @photo with selection", __FILE__, __LINE__);

	// DATES
	df_view_state_open_text(&fx->state, df_cs("1972-may-25"));
	df_expect_text_ieq(t, df_cs("1972-may"),
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, df_cs("may-25"));
	df_expect_text_ieq(t, df_cs("May"),
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, df_cs("1972-may"));
	df_expect_text_ieq(t, df_cs("1972"),
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent", __FILE__, __LINE__);

	df_view_state_open_text(&fx->state, df_cs("2009 December"));
	df_expect_text_ieq(t, df_cs("2009"),
	                   df_search_text(&fx->state.parent_search.parent,
	                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
	                   "parent", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);

	// A drive root has nothing wider to show, so Parent reports no parent and the command is
	// disabled rather than re-running the same query.
	const dd_string root = as_platform_path(df_cs("c:\\"), dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	{
		df_search_init(&storage->rs);
		(void)df_search_parse(root, &storage->rs);
		read_search_parent(&storage->rs, &storage->rp);
		df_expect_bool_eq(t, true, df_search_is_empty(&storage->rp.parent), "parent of drive root", __FILE__, __LINE__);
	}

	// A wildcard or recursive scope at a root still broadens - to the plain root folder.
	{
		df_search_init(&storage->s);
		(void)df_search_parse(as_platform_path(df_cs("c:\\*.png"), dd_slice_of(storage->rb, sizeof storage->rb)),
		                      &storage->s);
		read_search_parent(&storage->s, &storage->root_parent_1);
		df_expect_text_ieq(t, root,
		                   df_search_text(&storage->root_parent_1.parent,
		                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
		                   "parent of root *.png", __FILE__, __LINE__);
	}
	{
		df_search_init(&storage->s);
		(void)df_search_parse(as_platform_path(df_cs("c:\\**"), dd_slice_of(storage->rb, sizeof storage->rb)),
		                      &storage->s);
		read_search_parent(&storage->s, &storage->root_parent_2);
		df_expect_text_ieq(t, root,
		                   df_search_text(&storage->root_parent_2.parent,
		                                  dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
		                   "parent of root **", __FILE__, __LINE__);
	}

	// Terms are dropped one at a time, dates first, whether or not a folder selector is present.
	{
		(void)snprintf(storage->qbuf, sizeof storage->qbuf, "%.*s @photo 1972-may", (int)base_folder.len,
		               (const char*)base_folder.p);
		df_search_init(&storage->s);
		(void)df_search_parse(dd_string_cstr(storage->qbuf), &storage->s);
		read_parent_query(&storage->s, &storage->folder_photo_date);
		df_expect_bool_eq(t, true, df_search_has_media_type(&storage->folder_photo_date), "parent keeps the media type",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_search_has_selector(&storage->folder_photo_date), "parent keeps the folder scope",
		                  __FILE__, __LINE__);
		df_expect_i32_eq(t, 1972, df_search_find_date_parts(&storage->folder_photo_date).year,
		                 "parent steps the date first", __FILE__, __LINE__);
		df_expect_i32_eq(t, 0, df_search_find_date_parts(&storage->folder_photo_date).month,
		                 "parent steps the date first", __FILE__, __LINE__);
	}
	{
		(void)snprintf(storage->qbuf, sizeof storage->qbuf, "%.*s @photo", (int)base_folder.len,
		               (const char*)base_folder.p);
		df_search_init(&storage->s);
		(void)df_search_parse(dd_string_cstr(storage->qbuf), &storage->s);
		read_parent_query(&storage->s, &storage->p);
		df_expect_text_ieq(t, base_folder,
		                   df_search_text(&storage->p, dd_slice_of((uint8_t*)storage->tbuf, sizeof storage->tbuf)),
		                   "parent then drops the media type", __FILE__, __LINE__);
	}

	// A place inside a state inside a country steps straight out to the country. Location terms are
	// written most specific first, so dropping the last term would widen the broadest end instead.
	df_search_init(&storage->place);
	(void)df_search_add_location_name(&storage->place, df_cs("London"), DF_LOCATION_LEVEL_PLACE);
	(void)df_search_add_location_name(&storage->place, df_cs("England"), DF_LOCATION_LEVEL_STATE);
	(void)df_search_add_location_name(&storage->place, df_cs("United Kingdom"), DF_LOCATION_LEVEL_COUNTRY);
	read_parent_query(&storage->place, &storage->place_parent);
	df_expect_i32_eq(t, 1, (int32_t)storage->place_parent.term_count, "parent keeps one location term", __FILE__,
	                 __LINE__);
	if (storage->place_parent.term_count >= 1)
	{
		df_expect_text_ieq(t, df_cs("United Kingdom"), storage->place_parent.terms[0].text, "parent keeps the country",
		                   __FILE__, __LINE__);
	}

	// The country is then the whole location, so the next step drops it.
	read_search_parent(&storage->place_parent, &storage->pp);
	df_expect_bool_eq(t, true, !df_search_has_terms(&storage->pp.parent), "parent of a country drops it", __FILE__,
	                  __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_escape(dd_test* t)
{
	uint8_t tf_buf[DF_PATH_CAP];
	uint8_t rec_buf[DF_PATH_CAP];
	const dd_string base_folder = df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf));
	const dd_string rec_path = combine_path(base_folder, df_cs("**"), dd_slice_of(rec_buf, sizeof rec_buf));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}

	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string bf = df_intern(base_folder);
	(void)test_array_push_copy(&roots.folders, &bf);
	df_index_state_index_roots(&fx->index, &roots, dd_view_string_make(NULL, 0));
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_roots_free(&roots);

	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_ITEMS);
	df_view_state_open_text(&fx->state, rec_path);
	const uint32_t toggles0 = df_frame_full_screen_toggles();
	fx->state.is_full_screen = true;
	df_expect_bool_eq(t, true, df_view_state_escape(&fx->state), "fullscreen escape handled", __FILE__, __LINE__);
	df_expect_u32_eq(t, toggles0 + 1u, df_frame_full_screen_toggles(), "fullscreen escape toggled fullscreen", __FILE__,
	                 __LINE__);
	char tbuf[DF_PATH_CAP];
	df_expect_text_ieq(t, rec_path, df_search_text(&fx->state.search, dd_slice_of((uint8_t*)tbuf, sizeof tbuf)),
	                   "fullscreen escape preserves search", __FILE__, __LINE__);
	fx->state.is_full_screen = false;
	(void)df_view_state_escape(&fx->state);
	df_expect_text_ieq(t, base_folder, df_search_text(&fx->state.search, dd_slice_of((uint8_t*)tbuf, sizeof tbuf)),
	                   "parent escape **", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

static bool test_is_remote(df_location_cache* locations, df_gps coord, dd_string stored_place)
{
	df_index_file file;
	memset(&file, 0, sizeof file);
	file.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	file.has_metadata = true;
	file.metadata.coordinate = coord;
	file.metadata.location_place = stored_place.len > 0 ? df_interned_of(stored_place) : df_interned_empty();
	df_index_file_calc_search_presence(&file);

	df_search search;
	df_search_init(&search);
	(void)df_search_parse(df_cs("@remote"), &search);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, &search, txt_date_to_days((txt_date){(uint64_t)sys_utc_now()}), locations,
	                             NULL);
	const df_search_result r = df_search_matcher_match_item(&matcher, df_string_empty(), &file);
	df_search_matcher_free(&matcher);
	return df_search_result_is_match(&r);
}

// docs/locations.md#location-search: `@remote` is a built-in location class -- a closed word, no argument -- that
// selects the items the last step of the attribution ladder refuses to name.
static void should_select_remote_items(dd_test* t)
{
	char fbuf[DF_LINE_CAP];
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs("@remote"), &s);
		df_expect_text_ieq(t, df_cs("@remote"), df_search_format_terms(&s, dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "the canonical spelling", __FILE__, __LINE__);
		df_expect_u32_eq(t, DF_PRESENCE_LOCATION, df_search_calc_required_presence(&s),
		                 "only a coordinate can be remote", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs("loc:remote"), &s);
		df_expect_text_ieq(t, df_cs("@remote"), df_search_format_terms(&s, dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "the guessable spelling canonicalizes to the class", __FILE__, __LINE__);
	}
	{
		df_search s;
		df_search_init(&s);
		(void)df_search_parse(df_cs("-@remote"), &s);
		df_expect_text_ieq(t, df_cs("-@remote"), df_search_format_terms(&s, dd_slice_of((uint8_t*)fbuf, sizeof fbuf)),
		                   "negation", __FILE__, __LINE__);
	}

	df_location_cache* locations = df_test_locations();
	df_expect_bool_eq(t, true, test_is_remote(locations, (df_gps){23.0, 15.0}, df_string_empty()),
	                  "the Sahara is remote", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, test_is_remote(locations, (df_gps){51.5142, -0.0985}, df_string_empty()),
	                  "central London is not remote", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, test_is_remote(locations, (df_gps){-25.153, 131.75}, df_string_empty()),
	                  "Near a place is not remote", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, test_is_remote(locations, (df_gps){23.0, 15.0}, df_cs("Camp")),
	                  "a stored place name is the user's own answer", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, test_is_remote(locations, df_gps_empty(), df_string_empty()),
	                  "an item with no coordinate is not remote", __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #203 - Search broken with Russian letter "Х" (U+0425)
// Cyrillic characters must be properly case-folded for case-insensitive comparison.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_search_cyrillic_text(dd_test* t)
{
	// "Фото с буквой Х в описании"
	const char* description_with_x =
		"\xD0\xA4\xD0\xBE\xD1\x82\xD0\xBE \xD1\x81 \xD0\xB1\xD1\x83\xD0\xBA\xD0\xB2\xD0\xBE\xD0\xB9 "
		"\xD0\xA5 \xD0\xB2 \xD0\xBE\xD0\xBF\xD0\xB8\xD1\x81\xD0\xB0\xD0\xBD\xD0\xB8\xD0\xB8";

	df_search search;
	df_search_init(&search);
	(void)df_search_parse(df_cs("\xD0\xA5"), &search);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, &search, 0, NULL, NULL);

	df_index_file info;
	memset(&info, 0, sizeof info);
	info.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	info.has_metadata = true;
	info.metadata.description = df_interned_of(df_cs(description_with_x));

	const df_search_result r = df_search_matcher_match_item(&matcher, df_string_empty(), &info);
	df_expect_bool_eq(t, true, df_search_result_is_match(&r), "Cyrillic X search", __FILE__, __LINE__);
	df_search_matcher_free(&matcher);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #177 - Excluding terms from search excludes everything
// Negated search terms (e.g., "-term" or "!term") should exclude only matching items.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_negate_search_terms(dd_test* t)
{
	prop_test_ctx p = prop_test_init();
	prop_test_tag(&p, df_cs("aaa"));
	prop_test_is_not_match(t, &p, "-#aaa", __FILE__, __LINE__);
	prop_test_is_not_match(t, &p, "!#aaa", __FILE__, __LINE__);
	prop_test_is_match(t, &p, "-#bbb", __FILE__, __LINE__);
	prop_test_is_match(t, &p, "!#bbb", __FILE__, __LINE__);
}

static void should_negate_text_search(dd_test* t)
{
	prop_test_ctx p = prop_test_init();
	prop_test_desc(&p, df_cs("hello world"));
	prop_test_is_not_match(t, &p, "-hello", __FILE__, __LINE__);
	prop_test_is_match(t, &p, "-goodbye", __FILE__, __LINE__);
}

static void should_combine_positive_and_negative_terms(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("aaa bbb"));
		prop_test_is_not_match(t, &p, "#aaa !#bbb", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("aaa"));
		prop_test_is_match(t, &p, "#aaa !#bbb", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs("bbb"));
		prop_test_is_not_match(t, &p, "#aaa !#bbb", __FILE__, __LINE__);
	}
}

static void should_negate_rating_search(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 5);
		prop_test_is_not_match(t, &p, "-rate:5", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 3);
		prop_test_is_match(t, &p, "-rate:5", __FILE__, __LINE__);
	}
}

static bool fw_matches(dd_test* t, dd_string query, dd_string folder, dd_string tag)
{
	struct
	{
		df_index_file file;
		uint8_t pbuf[DF_PATH_CAP];
		df_search search;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return false;
	}
	memset(&storage->file, 0, sizeof storage->file);
	storage->file.name = df_interned_of(df_cs("photo.jpg"));
	storage->file.ft = df_files_file_type_from_name(df_cs("photo.jpg"));
	storage->file.has_metadata = true;
	storage->file.metadata.tags = tag.len > 0 ? df_interned_of(tag) : df_interned_empty();
	df_index_file_calc_search_presence(&storage->file);

	const dd_string path = combine_path(folder, df_cs("photo.jpg"), dd_slice_of(storage->pbuf, sizeof storage->pbuf));

	df_search_init(&storage->search);
	(void)df_search_parse(query, &storage->search);
	(void)df_search_matcher_init(&storage->matcher, &storage->search, 0, NULL, NULL);
	const df_search_result r = df_search_matcher_match_item(&storage->matcher, path, &storage->file);
	df_search_matcher_free(&storage->matcher);
	dd_free(t->alloc, storage, sizeof *storage);
	return df_search_result_is_match(&r);
}

static void should_evaluate_folder_wildcards_inside_boolean_search(dd_test* t)
{
	df_expect_bool_eq(t, false, fw_matches(t, df_cs("-**Private**"), df_cs("c:\\photos\\Private"), df_string_empty()),
	                  "a negated folder wildcard excludes its folder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fw_matches(t, df_cs("-**Private**"), df_cs("c:\\photos\\Public"), df_string_empty()),
	                  "and leaves unrelated folders alone", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  fw_matches(t, df_cs("**Private** -#hidden"), df_cs("c:\\photos\\Private"), df_cs("hidden")),
	                  "a positive folder wildcard does not bypass a later exclusion", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fw_matches(t, df_cs("**Private** -#hidden"), df_cs("c:\\photos\\Private"), df_cs("shown")),
	                  "but still matches when the exclusion does not", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  fw_matches(t, df_cs("(**Private** or **Public**) -#hidden"), df_cs("c:\\photos\\Public"),
	                             df_cs("hidden")),
	                  "grouped or folder matches still respect exclusions", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  fw_matches(t, df_cs("(**Private** or **Public**) #shown"), df_cs("c:\\photos\\Public"),
	                             df_cs("shown")),
	                  "grouped folder matches remain positive terms", __FILE__, __LINE__);
}

static bool left_out_finds(const df_search* search, dd_string folder, dd_string name)
{
	df_index_file file;
	memset(&file, 0, sizeof file);
	file.name = df_interned_of(name);
	file.ft = df_files_file_type_from_name(name);
	file.has_metadata = true;
	file.metadata.tags = df_interned_of(df_cs("beach"));
	df_index_file_calc_search_presence(&file);

	uint8_t pbuf[DF_PATH_CAP];
	const dd_string path = combine_path(folder, name, dd_slice_of(pbuf, sizeof pbuf));

	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, search, 0, NULL, NULL);
	const df_search_result r = df_search_matcher_match_item(&matcher, path, &file);
	df_search_matcher_free(&matcher);
	return df_search_result_is_match(&r);
}

// Issue #177 - a minus before a folder's path leaves the folder out, quoted or not, rather than making it the folder
// searched; with `\**` everything under it is left out too.
static void should_leave_out_a_folder_a_minus_names(dd_test* t)
{
	struct
	{
		uint8_t b_col[DF_PATH_CAP];
		uint8_t b_yr[DF_PATH_CAP];
		uint8_t b_yt[DF_PATH_CAP];
		uint8_t b_sum[DF_PATH_CAP];
		uint8_t b_sp[DF_PATH_CAP];
		uint8_t b_21[DF_PATH_CAP];
		uint8_t b_201[DF_PATH_CAP];
		uint8_t b_tmp[DF_PATH_CAP];
		char q_tree[DF_PATH_CAP];
		char q_quoted[DF_PATH_CAP];
		char q_bang[DF_PATH_CAP];
		char q_col[DF_PATH_CAP];
		char q_alone[DF_PATH_CAP];
		char q_pat[DF_PATH_CAP];
		char q_only[DF_PATH_CAP];
		char q_either[DF_PATH_CAP];
		df_search tree;
		df_search quoted;
		df_search bang;
		df_search no_probe;
		df_search s;
		char fbuf[DF_PATH_CAP];
		df_search alone;
		df_search pattern;
		df_search only;
		df_search_matcher only_matcher;
		df_search_matcher tree_matcher;
		df_search either;
		df_search_matcher either_matcher;
		df_search_matcher alone_matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string collection = as_platform_path(df_cs("C:\\collection"),
	                                              dd_slice_of(storage->b_col, sizeof storage->b_col));
	const dd_string year = as_platform_path(df_cs("C:\\collection\\2020"),
	                                        dd_slice_of(storage->b_yr, sizeof storage->b_yr));
	const dd_string year_tree = as_platform_path(df_cs("C:\\collection\\2020\\**"),
	                                             dd_slice_of(storage->b_yt, sizeof storage->b_yt));
	const dd_string summer = as_platform_path(df_cs("C:\\collection\\2020\\summer"),
	                                          dd_slice_of(storage->b_sum, sizeof storage->b_sum));
	const dd_string spaced = as_platform_path(df_cs("C:\\my photos\\2020"),
	                                          dd_slice_of(storage->b_sp, sizeof storage->b_sp));
	const dd_string y2021 = as_platform_path(df_cs("C:\\collection\\2021"),
	                                         dd_slice_of(storage->b_21, sizeof storage->b_21));
	const dd_string y20201 = as_platform_path(df_cs("C:\\collection\\20201"),
	                                          dd_slice_of(storage->b_201, sizeof storage->b_201));
	const dd_string ytmp = as_platform_path(df_cs("C:\\collection\\2020\\*.tmp"),
	                                        dd_slice_of(storage->b_tmp, sizeof storage->b_tmp));

	(void)snprintf(storage->q_tree, sizeof storage->q_tree, "#beach -%.*s", (int)year_tree.len,
	               (const char*)year_tree.p);
	(void)snprintf(storage->q_quoted, sizeof storage->q_quoted, "#beach -\"%.*s\"", (int)spaced.len,
	               (const char*)spaced.p);
	(void)snprintf(storage->q_bang, sizeof storage->q_bang, "!%.*s", (int)year.len, (const char*)year.p);
	(void)snprintf(storage->q_col, sizeof storage->q_col, "%.*s #beach", (int)collection.len,
	               (const char*)collection.p);
	(void)snprintf(storage->q_alone, sizeof storage->q_alone, "#beach -%.*s", (int)year.len, (const char*)year.p);
	(void)snprintf(storage->q_pat, sizeof storage->q_pat, "#beach -%.*s", (int)ytmp.len, (const char*)ytmp.p);
	(void)snprintf(storage->q_only, sizeof storage->q_only, "-%.*s", (int)year_tree.len, (const char*)year_tree.p);
	(void)snprintf(storage->q_either, sizeof storage->q_either, "#beach or -%.*s", (int)year_tree.len,
	               (const char*)year_tree.p);

	df_search_init(&storage->tree);
	(void)df_search_parse(dd_string_cstr(storage->q_tree), &storage->tree);
	df_expect_bool_eq(t, false, df_search_has_selector(&storage->tree), "a folder left out is not the folder searched",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 2, storage->tree.term_count, "the tag and the folder", __FILE__, __LINE__);
	if (storage->tree.term_count >= 2)
	{
		const df_search_term tf = storage->tree.terms[storage->tree.term_count - 1];
		df_expect_bool_eq(t, true, tf.type == DF_SEARCH_TERM_FOLDER, "the folder is a term", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, tf.modifiers.positive, "and left out", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, tf.folder_val.recursive, "with everything under it", __FILE__, __LINE__);
	}

	df_search_init(&storage->quoted);
	(void)df_search_parse(dd_string_cstr(storage->q_quoted), &storage->quoted);
	df_expect_bool_eq(t, true,
	                  !df_search_has_selector(&storage->quoted) && storage->quoted.term_count > 0 &&
	                      storage->quoted.terms[storage->quoted.term_count - 1].type == DF_SEARCH_TERM_FOLDER,
	                  "a quoted path is left out too", __FILE__, __LINE__);
	if (storage->quoted.term_count > 0)
	{
		df_expect_text_ieq(t, spaced, storage->quoted.terms[storage->quoted.term_count - 1].folder_val.folder,
		                   "the whole path, spaces and all", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, storage->quoted.terms[storage->quoted.term_count - 1].folder_val.recursive,
		                  "the folder alone", __FILE__, __LINE__);
	}

	df_search_init(&storage->bang);
	(void)df_search_parse(dd_string_cstr(storage->q_bang), &storage->bang);
	df_expect_bool_eq(t, true,
	                  !df_search_has_selector(&storage->bang) && storage->bang.term_count == 1 &&
	                      storage->bang.terms[0].type == DF_SEARCH_TERM_FOLDER,
	                  "a bang leaves a folder out as a minus does", __FILE__, __LINE__);

	df_search_init(&storage->no_probe);
	(void)df_search_parse_without_probing(dd_string_cstr(storage->q_col), &storage->no_probe);
	df_expect_bool_eq(t, true, df_search_has_selector(&storage->no_probe),
	                  "without a minus a path is still the folder searched", __FILE__, __LINE__);

	const dd_string rt_texts[] = {dd_string_cstr(storage->q_tree), dd_string_cstr(storage->q_quoted)};
	for (size_t i = 0; i < 2; ++i)
	{
		df_search_init(&storage->s);
		(void)df_search_parse(rt_texts[i], &storage->s);
		df_expect_text_ieq(t, rt_texts[i],
		                   df_search_format_terms(&storage->s,
		                                          dd_slice_of((uint8_t*)storage->fbuf, sizeof storage->fbuf)),
		                   "written back as it was read", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_search_can_be_read_from(&storage->s, rt_texts[i]),
		                  "read alike with or without probing", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, false, left_out_finds(&storage->tree, year, df_cs("a.jpg")),
	                  "what the folder holds is left out", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, left_out_finds(&storage->tree, summer, df_cs("b.jpg")), "and what is under it",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, left_out_finds(&storage->tree, y2021, df_cs("c.jpg")), "another folder is not", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, left_out_finds(&storage->tree, y20201, df_cs("d.jpg")),
	                  "nor one whose name only begins the same", __FILE__, __LINE__);

	df_search_init(&storage->alone);
	(void)df_search_parse(dd_string_cstr(storage->q_alone), &storage->alone);
	df_expect_bool_eq(t, false, left_out_finds(&storage->alone, year, df_cs("a.jpg")),
	                  "a folder named without \\** is left out", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, left_out_finds(&storage->alone, summer, df_cs("b.jpg")), "but not the folders under it",
	                  __FILE__, __LINE__);

	df_search_init(&storage->pattern);
	(void)df_search_parse(dd_string_cstr(storage->q_pat), &storage->pattern);
	df_expect_bool_eq(t, false, left_out_finds(&storage->pattern, year, df_cs("x.tmp")),
	                  "a file pattern leaves out the files it names", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, left_out_finds(&storage->pattern, year, df_cs("a.jpg")), "and only those", __FILE__,
	                  __LINE__);

	df_search_init(&storage->only);
	(void)df_search_parse(dd_string_cstr(storage->q_only), &storage->only);
	(void)df_search_matcher_init(&storage->only_matcher, &storage->only, 0, NULL, NULL);
	const df_search_result r_yr = df_search_matcher_match_folder(&storage->only_matcher, year, df_cs("2020"));
	const df_search_result r_21 = df_search_matcher_match_folder(&storage->only_matcher, y2021, df_cs("2021"));
	df_expect_bool_eq(t, false, df_search_result_is_match(&r_yr), "the folder itself is not listed", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_search_result_is_match(&r_21), "another folder is", __FILE__, __LINE__);
	df_search_matcher_free(&storage->only_matcher);

	(void)df_search_matcher_init(&storage->tree_matcher, &storage->tree, 0, NULL, NULL);
	df_expect_bool_eq(t, true, df_search_matcher_leaves_out_tree(&storage->tree_matcher, summer),
	                  "a walk need not read under it", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_search_matcher_leaves_out_tree(&storage->tree_matcher, collection),
	                  "but reads the folder above it", __FILE__, __LINE__);
	df_search_matcher_free(&storage->tree_matcher);

	df_search_init(&storage->either);
	(void)df_search_parse(dd_string_cstr(storage->q_either), &storage->either);
	(void)df_search_matcher_init(&storage->either_matcher, &storage->either, 0, NULL, NULL);
	df_expect_bool_eq(t, false, df_search_matcher_leaves_out_tree(&storage->either_matcher, summer),
	                  "an OR may still find what the folder holds, so it is read", __FILE__, __LINE__);
	df_search_matcher_free(&storage->either_matcher);

	(void)df_search_matcher_init(&storage->alone_matcher, &storage->alone, 0, NULL, NULL);
	df_expect_bool_eq(t, false, df_search_matcher_leaves_out_tree(&storage->alone_matcher, year),
	                  "nor is a folder left out alone skipped, since its folders are not", __FILE__, __LINE__);
	df_search_matcher_free(&storage->alone_matcher);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #177 - the search index answers a folder left out as a scan does, and a walk of the folders skips it.
static void should_search_with_a_folder_left_out(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		uint8_t raw_buf[DF_PATH_CAP];
		char q1[DF_PATH_CAP];
		char q2[DF_PATH_CAP];
		char q3[DF_PATH_CAP];
		char q4[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_test_shared_context* stc = df_test_shared_context_get(t);
	const dd_string tf = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	const dd_string raw = combine_path(tf, df_cs("raw"), dd_slice_of(storage->raw_buf, sizeof storage->raw_buf));
	const int32_t photos = df_count_search_results_query(&stc->test_index, df_cs("@photo"));

	(void)snprintf(storage->q1, sizeof storage->q1, "@photo -\"%.*s%c**\"", (int)raw.len, (const char*)raw.p,
	               (char)preferred_path_sep());
	(void)snprintf(storage->q2, sizeof storage->q2, "@photo -\"%.*s\"", (int)raw.len, (const char*)raw.p);
	(void)snprintf(storage->q3, sizeof storage->q3, "@photo -\"%.*s%c**\"", (int)tf.len, (const char*)tf.p,
	               (char)preferred_path_sep());
	(void)snprintf(storage->q4, sizeof storage->q4, "\"%.*s%c**\" @photo -excluded -\"%.*s%c**\"", (int)tf.len,
	               (const char*)tf.p, (char)preferred_path_sep(), (int)raw.len, (const char*)raw.p,
	               (char)preferred_path_sep());

	// Screws.CR2 is the one photo in raw.
	df_expect_i32_eq(t, photos - 1, df_count_search_results_query(&stc->test_index, dd_string_cstr(storage->q1)),
	                 "everything under a folder is left out", __FILE__, __LINE__);
	df_expect_i32_eq(t, photos - 1, df_count_search_results_query(&stc->test_index, dd_string_cstr(storage->q2)),
	                 "and what a folder holds", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_count_search_results_query(&stc->test_index, dd_string_cstr(storage->q3)),
	                 "leaving out the whole collection leaves nothing", __FILE__, __LINE__);
	const dd_allocator* saved_alloc = df_alloc();
	df_alloc_use(df_alloc_process());
	const int32_t walk_count = df_count_search_results_query(&stc->empty_index, dd_string_cstr(storage->q4));
	df_alloc_use(saved_alloc);
	df_expect_i32_eq(t, photos - 1, walk_count, "a walk of the folders leaves it out too", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef void (*set_md_fn)(df_item_metadata* md);

static void md_nothing(df_item_metadata* md)
{
	(void)md;
}
static void md_described(df_item_metadata* md)
{
	md->description = df_interned_of(df_cs("At the beach"));
}
static void md_tagged(df_item_metadata* md)
{
	md->tags = df_interned_of(df_cs("beach"));
}
static void md_placed(df_item_metadata* md)
{
	md->coordinate = (df_gps){33.767, -118.19};
}

static bool wildcard_finds(dd_test* t, const char* query, const char* name, set_md_fn set_md)
{
	struct
	{
		df_index_file file;
		uint8_t p_buf[DF_PATH_CAP];
		uint8_t f_buf[DF_PATH_CAP];
		df_search search;
		df_search_matcher matcher;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return false;
	}
	memset(&storage->file, 0, sizeof storage->file);
	storage->file.name = df_interned_of(df_cs(name));
	storage->file.ft = df_files_file_type_from_name(df_cs(name));
	storage->file.has_metadata = true;
	set_md(&storage->file.metadata);
	df_index_file_calc_search_presence(&storage->file);

	const dd_string folder = as_platform_path(df_cs("C:\\photos"), dd_slice_of(storage->f_buf, sizeof storage->f_buf));
	const dd_string path = combine_path(folder, df_cs(name), dd_slice_of(storage->p_buf, sizeof storage->p_buf));

	df_search_init(&storage->search);
	(void)df_search_parse(df_cs(query), &storage->search);
	(void)df_search_matcher_init(&storage->matcher, &storage->search,
	                             txt_date_to_days((txt_date){(uint64_t)sys_utc_now()}), df_test_locations(), NULL);
	const df_search_result r = df_search_matcher_match_item(&storage->matcher, path, &storage->file);
	df_search_matcher_free(&storage->matcher);
	dd_free(t->alloc, storage, sizeof *storage);
	return df_search_result_is_match(&r);
}

// Issue #177 - a wildcard is found wherever its word is - inside a name, a text field and a place's name - so it
// finds at least what the word finds.
static void should_find_with_a_wildcard_what_its_word_finds(dd_test* t)
{
	const char* queries[] = {"beach", "bea*", "*each", "b*ch", "BEA*"};
	for (size_t i = 0; i < sizeof queries / sizeof queries[0]; ++i)
	{
		const char* q = queries[i];
		df_expect_bool_eq(t, true, wildcard_finds(t, q, "longbeach.jpg", md_nothing), q, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, wildcard_finds(t, q, "IMG_1.jpg", md_described), q, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, wildcard_finds(t, q, "IMG_2.jpg", md_tagged), q, __FILE__, __LINE__);
		df_expect_bool_eq(t, true, wildcard_finds(t, q, "IMG_3.jpg", md_placed), q, __FILE__, __LINE__);
		df_expect_bool_eq(t, false, wildcard_finds(t, q, "IMG_4.jpg", md_nothing), q, __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, false, wildcard_finds(t, "bea*z", "longbeach.jpg", md_nothing),
	                  "the letters after a star still have to follow", __FILE__, __LINE__);

	// Free text finds a person by the start of a word of the name, with a wildcard as without; person: still matches
	// a wildcard against the whole name.
	{
		prop_test_ctx p = prop_test_init();
		const dd_string names[] = {df_cs("Mary-Ann Smith")};
		prop_test_people(&p, (dd_view_string){names, 1});
		prop_test_is_match(t, &p, "ann", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "ann*", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "person:ann*", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		const dd_string names[] = {df_cs("Joanna Smith")};
		prop_test_people(&p, (dd_view_string){names, 1});
		prop_test_is_not_match(t, &p, "ann*", __FILE__, __LINE__);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Occasions: a date scope names the days of a time of year, found in every year.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_find_an_occasion_in_every_year(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 24);
		prop_test_is_match(t, &p, "original:christmas", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "taken:Christmas", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 25);
		prop_test_is_match(t, &p, "original:christmas", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "original:v\xC3\xA1noce", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 1999, 12, 26);
		prop_test_is_match(t, &p, "original:christmas", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "original:vanoce", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 23);
		prop_test_is_not_match(t, &p, "original:christmas", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 27);
		prop_test_is_not_match(t, &p, "original:christmas", __FILE__, __LINE__);
	}

	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 24);
		prop_test_is_match(t, &p, "original:\"christmas eve\"", __FILE__, __LINE__);
		prop_test_is_match(t, &p,
		                   "original:\"\xC5\xA0t\xC4\x9B"
		                   "dr\xC3\xBD den\"",
		                   __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 25);
		prop_test_is_not_match(t, &p, "original:\"christmas eve\"", __FILE__, __LINE__);
	}

	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 31);
		prop_test_is_match(t, &p, "original:\"new year\"", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2020, 1, 1);
		prop_test_is_match(t, &p, "original:\"new year\"", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 30);
		prop_test_is_not_match(t, &p, "original:\"new year\"", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2020, 1, 2);
		prop_test_is_not_match(t, &p, "original:\"new year\"", __FILE__, __LINE__);
	}

	// Good Friday to Easter Monday: 19-22 April 2019 and 18-21 April 2025 in the West, 26-29 April 2019 in the East,
	// which in 2025 kept Easter on the same day.
	for (int32_t day = 19; day <= 22; ++day)
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 4, day);
		prop_test_is_match(t, &p, "original:easter", __FILE__, __LINE__);
	}
	const int32_t non_easter_2019[] = {18, 23};
	for (size_t i = 0; i < 2; ++i)
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 4, non_easter_2019[i]);
		prop_test_is_not_match(t, &p, "original:easter", __FILE__, __LINE__);
	}
	for (int32_t day = 18; day <= 21; ++day)
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2025, 4, day);
		prop_test_is_match(t, &p, "original:easter", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2025, 4, 17);
		prop_test_is_not_match(t, &p, "original:easter", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2025, 4, 22);
		prop_test_is_not_match(t, &p, "original:easter", __FILE__, __LINE__);
	}
	for (int32_t day = 26; day <= 29; ++day)
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 4, day);
		prop_test_is_match(t, &p, "original:\xD0\xBF\xD0\xB0\xD1\x81\xD1\x85\xD0\xB0", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 4, 21);
		prop_test_is_not_match(t, &p, "original:\xD0\xBF\xD0\xB0\xD1\x81\xD1\x85\xD0\xB0", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "original:\"orthodox easter\"", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2025, 4, 20);
		prop_test_is_match(t, &p, "original:\"orthodox easter\"", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "original:easter", __FILE__, __LINE__);
	}

	// Negation and combination work as for any date.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 25);
		prop_test_is_not_match(t, &p, "-original:christmas", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "original:christmas original:2019", __FILE__, __LINE__);
		// An occasion has no order, so a comparison finds none of its days.
		prop_test_is_not_match(t, &p, "< original:christmas", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 27);
		prop_test_is_match(t, &p, "-original:christmas", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2018, 12, 25);
		prop_test_is_not_match(t, &p, "original:christmas original:2019", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 4, 21);
		prop_test_is_match(t, &p, "original:christmas or original:easter", __FILE__, __LINE__);
	}

	// The Original date: when taken, else when the file was created.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 8, 3);
		prop_test_file_created_date(&p, 2019, 12, 25);
		prop_test_is_not_match(t, &p, "original:christmas", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_file_created_date(&p, 2019, 12, 25);
		prop_test_is_match(t, &p, "original:christmas", __FILE__, __LINE__);
	}

	// A plain word goes on finding what it found: the word, not the days.
	df_search plain;
	df_search_init(&plain);
	(void)df_search_parse(df_cs("christmas"), &plain);
	df_expect_bool_eq(t, true, plain.term_count == 1 && plain.terms[0].type == DF_SEARCH_TERM_TEXT,
	                  "a plain word is text", __FILE__, __LINE__);
	{
		prop_test_ctx p = prop_test_init();
		prop_test_date(&p, 2019, 12, 25);
		prop_test_is_not_match(t, &p, "christmas", __FILE__, __LINE__);
	}
}

static dd_string format_easter(int32_t year, bool orthodox, dd_slice_u8 out)
{
	const txt_day day = df_easter_sunday(year, orthodox);
	char buf[32];
	const int n = snprintf(buf, sizeof buf, "%d-%02d-%02d", day.year, day.month, day.day);
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static void should_work_out_easter_for_each_year(dd_test* t)
{
	uint8_t b[32];
	df_expect_text_ieq(t, df_cs("2008-03-23"), format_easter(2008, false, dd_slice_of(b, sizeof b)),
	                   "the West's earliest in a lifetime", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2019-04-21"), format_easter(2019, false, dd_slice_of(b, sizeof b)), "the West, 2019",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2024-03-31"), format_easter(2024, false, dd_slice_of(b, sizeof b)), "the West, 2024",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2025-04-20"), format_easter(2025, false, dd_slice_of(b, sizeof b)), "the West, 2025",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2038-04-25"), format_easter(2038, false, dd_slice_of(b, sizeof b)),
	                   "the West's latest", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2019-04-28"), format_easter(2019, true, dd_slice_of(b, sizeof b)), "the East, 2019",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2021-05-02"), format_easter(2021, true, dd_slice_of(b, sizeof b)), "the East, 2021",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2024-05-05"), format_easter(2024, true, dd_slice_of(b, sizeof b)), "the East, 2024",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2025-04-20"), format_easter(2025, true, dd_slice_of(b, sizeof b)), "the East, 2025",
	                   __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_is_occasion_day(DF_OCCASION_EASTER, (txt_day){2024, 3, 29, 0, 0, 0}),
	                  "Good Friday in March", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_occasion_day(DF_OCCASION_EASTER, (txt_day){2024, 4, 1, 0, 0, 0}),
	                  "Easter Monday in April", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_is_occasion_day(DF_OCCASION_EASTER, (txt_day){2024, 4, 2, 0, 0, 0}),
	                  "Tuesday is past it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_occasion_day(DF_OCCASION_ORTHODOX_EASTER, (txt_day){2024, 5, 6, 0, 0, 0}),
	                  "the East's Monday in May", __FILE__, __LINE__);
}

DF_TEST_NOINLINE static df_occasion_type occasion_of_word(const char* word, const char* lang, df_search* out_s)
{
	df_search s;
	df_search_init(&s);
	const bool ok = df_occasion_search_for_word_lang(df_cs(word), df_cs(lang), &s);
	if (out_s != NULL)
	{
		*out_s = s;
	}
	return ok && s.term_count == 1 ? s.terms[0].date_val.occasion : DF_OCCASION_NONE;
}

static dd_string offered_occasions(const char* prefix, const char* lang, dd_slice_u8 out)
{
	df_array names;
	df_array_init(&names, sizeof(df_occasion_name));
	(void)df_occasions_named_from(df_cs(prefix), df_cs(lang), &names);
	txt_str_out b = txt_str_out_make(out);
	for (size_t i = 0; i < names.count; ++i)
	{
		if (i > 0)
		{
			txt_str_out_byte(&b, ' ');
		}
		const df_occasion_name* on = (const df_occasion_name*)df_array_at(&names, i);
		char qbuf[DF_LINE_CAP];
		txt_str_out_add(&b, df_quote_path_term(on->name, dd_slice_of((uint8_t*)qbuf, sizeof qbuf)));
	}
	df_array_free(&names);
	return txt_str_out_text(&b);
}

static void should_name_occasions_in_the_interface_language(dd_test* t)
{
	struct
	{
		df_search christmas;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_search* christmas = &storage->christmas;
	df_expect_bool_eq(t, true, occasion_of_word("Christmas", "en", christmas) == DF_OCCASION_CHRISTMAS,
	                  "an English word names its occasion", __FILE__, __LINE__);
	char exp_buf[DF_LINE_CAP];
	char txt_buf[DF_LINE_CAP];
	const dd_string q_orig = df_tt(DF_T_QUERY_ORIGINAL);
	const int en = snprintf(exp_buf, sizeof exp_buf, "%.*s:christmas", (int)q_orig.len, (const char*)q_orig.p);
	df_expect_text_ieq(t, dd_string_make((const uint8_t*)exp_buf, (size_t)en),
	                   df_search_text(christmas, dd_slice_of((uint8_t*)txt_buf, sizeof txt_buf)),
	                   "as a term of the Original date", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, occasion_of_word("new year", "en", NULL) == DF_OCCASION_NEW_YEAR, "a name of two words",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, occasion_of_word("v\xC3\xA1noce", "cs", NULL) == DF_OCCASION_CHRISTMAS,
	                  "the interface's language names it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, occasion_of_word("christmas", "cs", NULL) == DF_OCCASION_CHRISTMAS,
	                  "and English still does", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  occasion_of_word("\xD0\xBF\xD0\xB0\xD1\x81\xD1\x85\xD0\xB0", "ru", NULL) ==
	                      DF_OCCASION_ORTHODOX_EASTER,
	                  "the Russian Easter is the Orthodox one", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_occasion_search_for_word_lang(df_cs("natal"), df_cs("en"), christmas),
	                  "another language's name is no occasion to a plain word", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_occasion_search_for_word_lang(df_cs("beach"), df_cs("en"), christmas),
	                  "nor is any other word", __FILE__, __LINE__);

	char obuf[DF_LINE_CAP];
	df_expect_text_ieq(t, df_cs("Christmas \"Christmas Eve\""),
	                   offered_occasions("chr", "en", dd_slice_of((uint8_t*)obuf, sizeof obuf)),
	                   "completion offers the names a prefix begins", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Velikonoce"), offered_occasions("vel", "cs", dd_slice_of((uint8_t*)obuf, sizeof obuf)),
	                   "in the interface's language", __FILE__, __LINE__);

	df_array all_cs;
	df_array_init(&all_cs, sizeof(df_occasion_name));
	(void)df_occasions_named_from(df_string_empty(), df_cs("cs"), &all_cs);
	df_expect_size_eq(t, 5, all_cs.count, "every occasion once for no prefix", __FILE__, __LINE__);
	df_array_free(&all_cs);

	df_expect_text_ieq(t, df_cs("V\xC3\xA1noce"), df_occasion_display_name(DF_OCCASION_CHRISTMAS, df_cs("cs")),
	                   "named in the interface's language", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Orthodox Easter"), df_occasion_display_name(DF_OCCASION_ORTHODOX_EASTER, df_cs("cs")),
	                   "or in English where it has no name of its own", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #174 - Folders starting with '.' can't be excluded with '-'
// Wildcard patterns like ".*" should match folder names starting with a dot.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_exclude_dot_folders_with_wildcard(dd_test* t)
{
	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string pat = df_intern(df_cs(".*"));
	(void)test_array_push_copy(&roots.exclude_wildcards, &pat);

	// Folder names starting with '.' should be excluded
	df_expect_bool_eq(t, true, df_is_excluded(&roots, df_cs("c:\\photos\\.git")), ".git excluded", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_excluded(&roots, df_cs("c:\\photos\\.thumbnails")), ".thumbnails excluded",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_excluded(&roots, df_cs("c:\\photos\\.hidden")), ".hidden excluded", __FILE__,
	                  __LINE__);

	// Folder names NOT starting with '.' should NOT be excluded
	df_expect_bool_eq(t, false, df_is_excluded(&roots, df_cs("c:\\photos\\vacation")), "vacation not excluded",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_is_excluded(&roots, df_cs("c:\\photos\\2024")), "2024 not excluded", __FILE__,
	                  __LINE__);

	df_index_roots_free(&roots);
}

static void should_exclude_specific_folder_name(dd_test* t)
{
	df_index_roots roots;
	df_index_roots_init(&roots);
	const dd_string pat = df_intern(df_cs("Proxy"));
	(void)test_array_push_copy(&roots.exclude_wildcards, &pat);

	df_expect_bool_eq(t, true, df_is_excluded(&roots, df_cs("c:\\photos\\Proxy")), "Proxy excluded", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_is_excluded(&roots, df_cs("c:\\videos\\Proxy")), "Proxy in different parent excluded",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_is_excluded(&roots, df_cs("c:\\photos\\originals")), "originals not excluded",
	                  __FILE__, __LINE__);

	df_index_roots_free(&roots);
}

// Reproduces the follow-up report on #174: excluding a dot-folder by NAME
// ("-.dtrash") must work the same as excluding it by full path
// ("-c:\path\.dtrash"). This exercises the real parse path used by the
// collection-folders edit box (parse_more_folders), not just is_excluded.
static void should_parse_exclude_dot_folder_by_name(dd_test* t)
{
	df_index_roots by_name;
	df_index_roots_init(&by_name);
	df_parse_more_folders(&by_name, df_cs("-.dtrash"));

	df_expect_size_eq(t, 0, by_name.excludes.count, "no full-path excludes", __FILE__, __LINE__);
	if (df_expect_size_eq(t, 1, by_name.exclude_wildcards.count, "dot name stored as wildcard", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs(".dtrash"), *(const dd_string*)df_array_at(&by_name.exclude_wildcards, 0),
		                   "wildcard text preserved", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, df_is_excluded(&by_name, df_cs("c:\\photos\\.dtrash")), ".dtrash excluded by name",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_excluded(&by_name, df_cs("d:\\other\\sub\\.dtrash")),
	                  ".dtrash excluded by name in any parent", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_is_excluded(&by_name, df_cs("c:\\photos\\dtrash")), "non-dot folder not excluded",
	                  __FILE__, __LINE__);
	df_index_roots_free(&by_name);

	// Exclude the same dot-folder by full path - the case the user confirmed works.
	df_index_roots by_path;
	df_index_roots_init(&by_path);
	uint8_t dt_buf[DF_PATH_CAP];
	const dd_string dtrash = as_platform_path(df_cs("c:\\photos\\.dtrash"), dd_slice_of(dt_buf, sizeof dt_buf));
	char md_buf[DF_PATH_CAP];
	const int mn = snprintf(md_buf, sizeof md_buf, "-%.*s", (int)dtrash.len, (const char*)dtrash.p);
	df_parse_more_folders(&by_path, dd_string_make((const uint8_t*)md_buf, (size_t)mn));

	df_expect_size_eq(t, 1, by_path.excludes.count, "full path stored as exclude", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_excluded(&by_path, dtrash), ".dtrash excluded by full path", __FILE__, __LINE__);
	df_index_roots_free(&by_path);
}

// A dot-prefixed wildcard ("-.*") entered in the collection box should also
// round-trip through the parser into an exclude wildcard.
static void should_parse_exclude_dot_wildcard(dd_test* t)
{
	df_index_roots roots;
	df_index_roots_init(&roots);
	df_parse_more_folders(&roots, df_cs("-.*"));

	if (df_expect_size_eq(t, 1, roots.exclude_wildcards.count, "dot wildcard stored", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs(".*"), *(const dd_string*)df_array_at(&roots.exclude_wildcards, 0),
		                   "wildcard text preserved", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, df_is_excluded(&roots, df_cs("c:\\photos\\.git")), ".git excluded by .* wildcard",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_is_excluded(&roots, df_cs("c:\\photos\\normal")),
	                  "normal folder not excluded by .* wildcard", __FILE__, __LINE__);
	df_index_roots_free(&roots);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #219 - Korean tags are not working
// Korean (Hangul) tags must round-trip through tag parsing and be searchable.
// Hangul has no letter case, so case-folding must leave it unchanged.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_search_korean_tags(dd_test* t)
{
	const char* family = "\xEA\xB0\x80\xEC\xA1\xB1"; // 가족
	const char* travel = "\xEC\x97\xAC\xED\x96\x89"; // 여행
	const char* photo = "\xEC\x82\xAC\xEC\xA7\x84";  // 사진

	char tag_list[64];
	char q_fam[64];
	char q_trv[64];
	char q_pho[64];
	(void)snprintf(tag_list, sizeof tag_list, "%s %s", family, travel);
	(void)snprintf(q_fam, sizeof q_fam, "#%s", family);
	(void)snprintf(q_trv, sizeof q_trv, "#%s", travel);
	(void)snprintf(q_pho, sizeof q_pho, "#%s", photo);

	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs(tag_list));
		prop_test_is_match(t, &p, q_fam, __FILE__, __LINE__);
		prop_test_is_match(t, &p, q_trv, __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, q_pho, __FILE__, __LINE__);
	}

	// Bare (non-scoped) text search across metadata finds the Korean tag too.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs(family));
		prop_test_is_match(t, &p, family, __FILE__, __LINE__);
	}
}

static void should_search_korean_description(dd_test* t)
{
	// "서울에서 찍은 사진"
	const char* description = "\xEC\x84\x9C\xEC\x9A\xB8\xEC\x97\x90\xEC\x84\x9C \xEC\xB0\x8D\xEC\x9D\x80 "
							  "\xEC\x82\xAC\xEC\xA7\x84";
	const char* seoul = "\xEC\x84\x9C\xEC\x9A\xB8";

	df_search search;
	df_search_init(&search);
	(void)df_search_parse(df_cs(seoul), &search);
	df_search_matcher matcher;
	(void)df_search_matcher_init(&matcher, &search, 0, NULL, NULL);

	df_index_file info;
	memset(&info, 0, sizeof info);
	info.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	info.has_metadata = true;
	info.metadata.description = df_interned_of(df_cs(description));

	const df_search_result r = df_search_matcher_match_item(&matcher, df_string_empty(), &info);
	df_expect_bool_eq(t, true, df_search_result_is_match(&r), "Korean description search", __FILE__, __LINE__);
	df_search_matcher_free(&matcher);
}

// Issue #219 - Korean tags stored in a different Unicode normalization form.
static void should_match_korean_nfc_nfd(dd_test* t)
{
	const char* nfc = "\xEA\xB0\x80";             // 가 precomposed syllable
	const char* nfd = "\xE1\x84\x80\xE1\x85\xA1"; // 가 decomposed conjoining jamo

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_string n1 = df_string_empty();
	dd_string n2 = df_string_empty();
	df_expect_bool_eq(t, true, sys_normalize_nfc(df_cs(nfc), &scratch, &n1) == DD_OK, "NFC of the precomposed form",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sys_normalize_nfc(df_cs(nfd), &scratch, &n2) == DD_OK, "NFC of the decomposed form",
	                  __FILE__, __LINE__);
	df_expect_text_eq(t, n1, n2, "NFC(nfc) == NFC(nfd)", __FILE__, __LINE__);
	dd_arena_free(&scratch);

	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs(nfd));
		prop_test_is_match(t, &p, nfc, __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs(nfc));
		prop_test_is_match(t, &p, nfd, __FILE__, __LINE__);
	}

	char tag_nfc[64];
	char tag_nfd[64];
	(void)snprintf(tag_nfc, sizeof tag_nfc, "tag:%s", nfc);
	(void)snprintf(tag_nfd, sizeof tag_nfd, "tag:%s", nfd);
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs(nfd));
		prop_test_is_match(t, &p, tag_nfc, __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs(nfc));
		prop_test_is_match(t, &p, tag_nfd, __FILE__, __LINE__);
	}

	const char* travel = "\xEC\x97\xAC\xED\x96\x89"; // 여행
	char both[64];
	(void)snprintf(both, sizeof both, "%s %s", travel, nfd);
	{
		prop_test_ctx p = prop_test_init();
		prop_test_tag(&p, df_cs(both));
		prop_test_is_match(t, &p, tag_nfc, __FILE__, __LINE__);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #134 - Emojis breaking labels and rating
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_handle_emoji_tags(dd_test* t)
{
	const char* party = "\xF0\x9F\x8E\x89"; // 🎉
	const char* cat = "\xF0\x9F\x90\xB1";   // 🐱

	char both[32];
	(void)snprintf(both, sizeof both, "%s %s", party, cat);

	df_tag_set tags;
	df_tag_set_init(&tags);
	(void)df_tag_set_parse(&tags, df_cs(both));
	df_expect_i32_eq(t, 2, (int32_t)df_tag_set_size(&tags), "emoji tag count", __FILE__, __LINE__);

	char lbuf[32];
	size_t llen = 0;
	(void)txt_lower_string(df_cs(party), dd_slice_of((uint8_t*)lbuf, sizeof lbuf), &llen);
	const dd_string lower = dd_string_make((const uint8_t*)lbuf, llen);
	df_expect_text_eq(t, df_cs(party), lower, "emoji to_lower identity", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, txt_icmp(df_cs(party), df_cs(party)), "emoji icmp equal", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_icmp(df_cs(party), df_cs(cat)) != 0, "different emoji differ", __FILE__, __LINE__);

	df_tag_set cat_set;
	df_tag_set_init(&cat_set);
	(void)df_tag_set_parse(&cat_set, df_cs(cat));
	(void)df_tag_set_remove(&tags, &cat_set);
	df_expect_i32_eq(t, 1, (int32_t)df_tag_set_size(&tags), "emoji tag count after remove", __FILE__, __LINE__);
	char jbuf[64];
	const dd_string joined = df_tag_set_to_string(&tags, df_cs(" "), false, dd_slice_of((uint8_t*)jbuf, sizeof jbuf));
	df_expect_bool_eq(t, false, txt_contains(joined, df_cs(cat)), "cat emoji removed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_contains(joined, df_cs(party)), "party emoji remains", __FILE__, __LINE__);

	df_tag_set_free(&cat_set);
	df_tag_set_free(&tags);

	char q_party[32];
	char q_cat[32];
	(void)snprintf(q_party, sizeof q_party, "#%s", party);
	(void)snprintf(q_cat, sizeof q_cat, "#%s", cat);
	prop_test_ctx p = prop_test_init();
	prop_test_tag(&p, df_cs(party));
	prop_test_is_match(t, &p, q_party, __FILE__, __LINE__);
	prop_test_is_not_match(t, &p, q_cat, __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Issue #58 - Search "with"/"without" scope returns identical results
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_distinguish_with_without_scope(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_genre(&p, df_cs("Rock"));
		prop_test_is_match(t, &p, "with:genre", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "without:genre", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 3);
		prop_test_is_match(t, &p, "without:genre", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "with:genre", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 5);
		prop_test_is_match(t, &p, "with:rating", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "without:rating", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_genre(&p, df_cs("Jazz"));
		prop_test_is_match(t, &p, "without:rating", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "with:rating", __FILE__, __LINE__);
	}
}

// The scope spells the polarity, but everything else the tokenizer read belongs to the term. A
// leading `-` inverts, and an `or` joins - both were being discarded because the modifier was
// rebuilt from the polarity alone rather than carried.
static void should_carry_modifiers_through_with_and_without(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 5);
		prop_test_is_not_match(t, &p, "-with:rating", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "-without:rating", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "with:genre or with:rating", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "-with:location", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "-without:location", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_genre(&p, df_cs("Jazz"));
		prop_test_is_match(t, &p, "-with:rating", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "-without:rating", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "with:genre or with:rating", __FILE__, __LINE__);
	}
}

static bool scope_offered(const df_prop_scope* scopes, size_t count, const char* name)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (dd_string_eq(scopes[i].scope, df_cs(name)))
		{
			return true;
		}
	}
	return false;
}

// `with:` completes from prop::key_scopes(), so a name on that list is a promise that asking for it
// answers. These are the arms that were missing, and the names that had no stored value behind them.
static void should_answer_every_offered_with_scope(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_orientation(&p, DD_ORIENTATION_LEFT_TOP);
		prop_test_is_match(t, &p, "with:orientation", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "without:orientation", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_orientation(&p, DD_ORIENTATION_TOP_LEFT);
		prop_test_rate(&p, 3);
		prop_test_is_not_match(t, &p, "with:orientation", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "without:orientation", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_orientation(&p, DD_ORIENTATION_NONE);
		prop_test_rate(&p, 3);
		prop_test_is_not_match(t, &p, "with:orientation", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "without:orientation", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 4000, 3000);
		prop_test_is_match(t, &p, "with:megapixels", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "without:megapixels", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 3);
		prop_test_is_not_match(t, &p, "with:megapixels", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "without:megapixels", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_audio_channels(&p, 2);
		prop_test_is_match(t, &p, "with:audio.channels", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "without:audio.channels", __FILE__, __LINE__);
	}

	df_prop_scope scopes[DF_PROP_KEY_COUNT + 2];
	const size_t count = df_key_scopes((df_prop_scope_slice){scopes, DF_PROP_KEY_COUNT + 2});

	df_expect_bool_eq(t, true, scope_offered(scopes, count, "orientation"), "an answerable scope stays on the list",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, scope_offered(scopes, count, "megapixels"), "megapixels answers and stays on the list",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, scope_offered(scopes, count, "audio.channels"),
	                  "audio.channels answers and stays on the list", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, scope_offered(scopes, count, "null"), "null is not a scope", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, scope_offered(scopes, count, "encoding.tool"), "encoding.tool is never stored",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, scope_offered(scopes, count, "media.category"), "media.category is never stored",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, scope_offered(scopes, count, "streams"), "streams is never stored", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, scope_offered(scopes, count, "id"), "id is never stored", __FILE__, __LINE__);
}

static void should_read_back_a_media_type_term(dd_test* t)
{
	struct
	{
		df_search search;
		df_search reparsed;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_file_group_ref photo = &df_file_group_photo;
	char dbuf1[64];
	char dbuf2[64];
	const dd_string disp_sg = df_file_group_display_name(photo, false, dd_slice_of((uint8_t*)dbuf1, sizeof dbuf1));
	const dd_string disp_pl = df_file_group_display_name(photo, true, dd_slice_of((uint8_t*)dbuf2, sizeof dbuf2));

	df_expect_bool_eq(t, true, df_parse_file_group(df_cs("photo")) == photo, "the canonical name parses", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_parse_file_group(df_cs("photos")) == photo, "the plural the vocabulary offers parses",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_parse_file_group(disp_sg) == photo, "the display name format_term writes parses",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_parse_file_group(disp_pl) == photo, "the plural display name parses", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_parse_file_group(df_cs("PHOTOS")) == photo, "the match does not depend on case",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_parse_file_group(df_string_empty()) == NULL, "an empty term names no group", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_parse_file_group(df_cs("not-a-group")) == NULL, "an unknown term names no group",
	                  __FILE__, __LINE__);

	df_search_init(&storage->search);
	(void)df_search_add_media_type(&storage->search, photo);
	char tbuf[DF_LINE_CAP];
	const dd_string text = df_search_text(&storage->search, dd_slice_of((uint8_t*)tbuf, sizeof tbuf));

	df_search_init(&storage->reparsed);
	(void)df_search_parse(text, &storage->reparsed);
	df_expect_bool_eq(t, true, df_search_has_media_type(&storage->reparsed),
	                  "a formatted media type survives a re-parse", __FILE__, __LINE__);

	{
		prop_test_ctx p = prop_test_init();
		df_expect_bool_eq(t, true, prop_test_eval(&p, text), "formatted media type matches photo", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@photos", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_media_type(&p, df_cs("test.mp4"));
		df_expect_bool_eq(t, false, prop_test_eval(&p, text), "formatted media type does not match video", __FILE__,
		                  __LINE__);
		prop_test_is_not_match(t, &p, "@photos", __FILE__, __LINE__);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

// The `@` words for how a picture or video was made, and the scopes for how it is coded, answer from its file type
// and its record.
static void should_match_how_a_picture_is_coded(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		prop_test_media_type(&p, df_cs("test.cr2"));
		prop_test_is_match(t, &p, "@raw", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "-@raw", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 1);
		prop_test_is_not_match(t, &p, "@raw", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@hdr", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@animated", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@transparent", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		p.f.has_metadata = true;
		p.f.metadata.hdr = DF_HDR_HLG;
		prop_test_is_match(t, &p, "@hdr", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "hdr:hlg", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "hdr:HLG", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "hdr", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "hdr:pq", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		p.f.has_metadata = true;
		p.f.metadata.hdr = DF_HDR_GAIN_MAP;
		prop_test_is_match(t, &p, "@hdr", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "hdr:\"gain map\"", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "hdr:gainmap", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "hdr:hlg", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		p.f.has_metadata = true;
		p.f.metadata.picture_flags = DF_PICTURE_ANIMATED;
		prop_test_is_match(t, &p, "@animated", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@animation", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@transparent", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		p.f.has_metadata = true;
		p.f.metadata.picture_flags = DF_PICTURE_ALPHA;
		prop_test_is_match(t, &p, "@transparent", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@alpha", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@animated", __FILE__, __LINE__);
	}

	// The shape as shown: a photo the camera held upright is a portrait whatever its sensor recorded.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 4000, 3000);
		prop_test_is_match(t, &p, "@landscape", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@portrait", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@square", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 4000, 3000);
		prop_test_orientation(&p, DD_ORIENTATION_RIGHT_TOP);
		prop_test_is_match(t, &p, "@portrait", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@landscape", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 1000, 1030);
		prop_test_is_match(t, &p, "@square", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@portrait", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 1000, 1031);
		prop_test_is_match(t, &p, "@portrait", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@square", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 8000, 4000);
		prop_test_is_match(t, &p, "@wide", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@panoramic", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@landscape", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 7999, 4000);
		prop_test_is_not_match(t, &p, "@wide", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_dimensions(&p, 4000, 8000);
		prop_test_is_not_match(t, &p, "@wide", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 1);
		prop_test_is_not_match(t, &p, "@square", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@landscape", __FILE__, __LINE__);
	}

	// A whole rate asks for what rounds to it, and one with a fraction for that rate to the hundredth.
	{
		prop_test_ctx p = prop_test_init();
		prop_test_media_type(&p, df_cs("test.mp4"));
		p.f.has_metadata = true;
		p.f.metadata.frame_rate = 29.97f;
		prop_test_is_match(t, &p, "fps:30", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "fps:29.97", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "fps:29.98", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "fps:25", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">fps:25", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "@slowmo", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_media_type(&p, df_cs("test.mp4"));
		p.f.has_metadata = true;
		p.f.metadata.frame_rate = 120.0f;
		prop_test_is_match(t, &p, "@slowmo", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "@slowmotion", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">=fps:100", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		p.f.has_metadata = true;
		p.f.metadata.bit_depth = 10;
		prop_test_is_match(t, &p, "bits:10", __FILE__, __LINE__);
		prop_test_is_match(t, &p, ">bits:8", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "bits:8", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "10bit", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		p.f.has_metadata = true;
		df_test_set_detail(&p.f.metadata, color_profile, df_interned_of(df_cs("Display P3")));
		prop_test_is_match(t, &p, "color:\"Display P3\"", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "colour:'display p3'", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "p3", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "color:sRGB", __FILE__, __LINE__);
	}
}

// What a Commodore image lists is searched as its words, and as the names it holds, one at a time.
static void should_match_what_a_disk_holds(dd_test* t)
{
	prop_test_ctx disk = prop_test_init();
	prop_test_media_type(&disk, df_cs("game.d64"));
	disk.f.has_metadata = true;
	disk.f.metadata.title = df_interned_of(df_cs("ASS PRESENTS:"));
	df_test_set_detail(&disk.f.metadata, system, df_interned_of(df_cs("Commodore 64")));
	df_test_set_detail(&disk.f.metadata, contents, df_interned_of(df_cs("ACE OF ACES+\nA1\nA2")));

	prop_test_is_match(t, &disk, "@commodore", __FILE__, __LINE__);
	prop_test_is_match(t, &disk, "@c64", __FILE__, __LINE__);
	prop_test_is_match(t, &disk, "commodore", __FILE__, __LINE__);
	prop_test_is_match(t, &disk, "presents", __FILE__, __LINE__);
	prop_test_is_match(t, &disk, "aces", __FILE__, __LINE__);

	prop_test_is_match(t, &disk, "contents:A1", __FILE__, __LINE__);
	prop_test_is_match(t, &disk, "contents:\"ACE OF ACES+\"", __FILE__, __LINE__);
	prop_test_is_not_match(t, &disk, "contents:A3", __FILE__, __LINE__);
	prop_test_is_not_match(t, &disk, "contents:ACE", __FILE__, __LINE__);

	prop_test_is_match(t, &disk, "system:\"Commodore 64\"", __FILE__, __LINE__);
	prop_test_is_match(t, &disk, "with:contents", __FILE__, __LINE__);

	prop_test_ctx plain = prop_test_init();
	prop_test_rate(&plain, 1);
	prop_test_is_match(t, &plain, "without:contents", __FILE__, __LINE__);
	prop_test_is_not_match(t, &plain, "commodore", __FILE__, __LINE__);
}

// faces.md 2.3: a person is found by the start of any word of their name - unquoted, in person: or in plain text - or,
// quoted in person:, by their whole name, whatever its case. with:person asks whether a picture names anyone. None of it
// needs face search.
static void should_match_the_people_a_picture_names(dd_test* t)
{
	{
		prop_test_ctx p = prop_test_init();
		const dd_string names[] = {df_cs("Jane Doe"), df_cs("Ann")};
		prop_test_people(&p, (dd_view_string){names, 2});
		prop_test_is_match(t, &p, "person:\"Jane Doe\"", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "people:\"jane doe\"", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "person:Ann", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "person:Jane*", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "person:Jane", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "person:doe", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "person:ja", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "person:ane", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "person:\"Jane\"", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "person:\"ann\"", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "-person:Ann", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "-person:do", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "person:jane person:ann", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "person:jane person:bob", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "\"Jane Doe\"", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "doe", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "jane doe", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "oe", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "with:person", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "without:person", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		const dd_string names[] = {df_cs("Mary-Ann O'Neil")};
		prop_test_people(&p, (dd_view_string){names, 1});
		prop_test_is_match(t, &p, "person:ann", __FILE__, __LINE__);
		prop_test_is_match(t, &p, "person:neil", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "person:nn", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		const dd_string names[] = {df_cs("Annabel")};
		prop_test_people(&p, (dd_view_string){names, 1});
		prop_test_is_match(t, &p, "person:ann", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "person:\"Ann\"", __FILE__, __LINE__);
	}
	{
		prop_test_ctx p = prop_test_init();
		prop_test_rate(&p, 3);
		prop_test_is_match(t, &p, "without:person", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "with:person", __FILE__, __LINE__);
		prop_test_is_not_match(t, &p, "person:Ann", __FILE__, __LINE__);
	}
}

static bool person_reads_back(const df_search* search)
{
	char fbuf[DF_LINE_CAP];
	df_search reparsed;
	df_search_init(&reparsed);
	(void)df_search_parse(df_search_format_terms(search, dd_slice_of((uint8_t*)fbuf, sizeof fbuf)), &reparsed);
	return search_terms_eq(&reparsed, search);
}

// faces.md 8: a person: term reads back as it was typed - by the start of a word, or quoted, whole - and a link's term,
// made for one person, is that person's whole name.
static void should_read_back_how_a_person_term_finds_a_name(dd_test* t)
{
	struct
	{
		df_search typed;
		df_search quoted;
		df_search link;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_search_init(&storage->typed);
	(void)df_search_parse(df_cs("person:zac"), &storage->typed);
	df_expect_bool_eq(t, true, storage->typed.term_count == 1 && storage->typed.terms[0].by_word_start,
	                  "typed unquoted, by word", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, person_reads_back(&storage->typed), "and read back so", __FILE__, __LINE__);

	df_search_init(&storage->quoted);
	(void)df_search_parse(df_cs("person:\"Zac\""), &storage->quoted);
	df_expect_bool_eq(t, true, storage->quoted.term_count == 1 && !storage->quoted.terms[0].by_word_start,
	                  "quoted, whole", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, person_reads_back(&storage->quoted), "and read back so", __FILE__, __LINE__);

	df_search_init(&storage->link);
	(void)df_search_add_prop_text(&storage->link, DF_PROP_PERSON, df_cs("Ann"));
	char lbuf[DF_LINE_CAP];
	df_expect_text_ieq(t, df_cs("person: \"Ann\""),
	                   df_search_format_terms(&storage->link, dd_slice_of((uint8_t*)lbuf, sizeof lbuf)),
	                   "a link's term is written whole", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, person_reads_back(&storage->link), "and read back whole", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_complete_on_every_word(dd_test* t)
{
	df_match_highlights m;
	const dd_string two[] = {df_cs("my"), df_cs("pictures")};
	df_expect_bool_eq(t, true,
	                  df_find_auto_complete((dd_view_string){two, 2}, df_cs("c:\\users\\zac\\my pictures"), true, &m),
	                  "both words present is a match", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, m.count, "one highlight per query part", __FILE__, __LINE__);

	const dd_string reversed[] = {df_cs("pictures"), df_cs("my")};
	df_expect_bool_eq(t, true,
	                  df_find_auto_complete((dd_view_string){reversed, 2}, df_cs("c:\\users\\zac\\my pictures"), true,
	                                        &m),
	                  "word order does not decide the match", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, m.count, "still one highlight per query part", __FILE__, __LINE__);
	if (m.count >= 2)
	{
		df_expect_bool_eq(t, true, m.spans[0].offset < m.spans[1].offset, "the highlights are in text order", __FILE__,
		                  __LINE__);
	}

	const dd_string missing[] = {df_cs("my"), df_cs("videos")};
	df_expect_bool_eq(t, false,
	                  df_find_auto_complete((dd_view_string){missing, 2}, df_cs("c:\\users\\zac\\my pictures"), true,
	                                        &m),
	                  "one word absent is not a match", __FILE__, __LINE__);

	const dd_string one[] = {df_cs("pictures")};
	df_expect_bool_eq(t, true,
	                  df_find_auto_complete((dd_view_string){one, 1}, df_cs("c:\\users\\zac\\my pictures"), true, &m),
	                  "a single word still matches", __FILE__, __LINE__);
}

static void should_highlight_the_actual_auto_complete_match_text(dd_test* t)
{
	df_match_highlights m;

	const dd_string accented[] = {df_cs("cafe")};
	df_expect_bool_eq(t, true, df_find_auto_complete((dd_view_string){accented, 1}, df_cs("caf\xc3\xa9X"), false, &m),
	                  "normalized query matches accented text", __FILE__, __LINE__);
	if (df_expect_size_eq(t, 1, m.count, "one accented highlight", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, 0u, m.spans[0].offset, "accented match starts at the first byte", __FILE__, __LINE__);
		df_expect_u32_eq(t, 5u, m.spans[0].length,
		                 "accented highlight consumes the matched UTF-8 text, not the query bytes", __FILE__, __LINE__);
	}

	const dd_string decomposed[] = {df_cs("cafe")};
	df_expect_bool_eq(t, true,
	                  df_find_auto_complete((dd_view_string){decomposed, 1}, df_cs("cafe\xcc\x81X"), false, &m),
	                  "normalized query matches decomposed text", __FILE__, __LINE__);
	if (m.count >= 1)
	{
		df_expect_u32_eq(t, 4u, m.spans[0].length, "the complete matched base text is highlighted without the suffix",
		                 __FILE__, __LINE__);
	}

	const dd_string emoji[] = {df_cs("\xf0\x9f\x98\x80")};
	df_expect_bool_eq(t, true,
	                  df_find_auto_complete((dd_view_string){emoji, 1},
	                                        df_cs("A\xf0\x9f\x98\x80"
	                                              "B"),
	                                        false, &m),
	                  "supplementary characters match", __FILE__, __LINE__);
	if (m.count >= 1)
	{
		df_expect_u32_eq(t, 1u, m.spans[0].offset, "emoji match begins after the ASCII prefix", __FILE__, __LINE__);
		df_expect_u32_eq(t, 4u, m.spans[0].length,
		                 "emoji highlight remains a UTF-8 byte span for the renderer to translate", __FILE__, __LINE__);
	}
}

static void should_measure_search_highlights_as_text_bytes(dd_test* t)
{
	txt_find_part parts[8];
	txt_find_result res;
	memset(&res, 0, sizeof res);
	(void)txt_ifind2(df_cs("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82"), df_cs("\xD0\xB2\xD0\xB5"), 0,
	                 (txt_find_part_slice){parts, 8}, &res);
	df_expect_bool_eq(t, true, res.found, "cyrillic substring matches", __FILE__, __LINE__);
	if (df_expect_size_eq(t, 1, res.count, "one cyrillic highlight", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, 6u, parts[0].offset, "cyrillic byte offset", __FILE__, __LINE__);
		df_expect_u32_eq(t, 4u, parts[0].length, "cyrillic highlight covers both two-byte letters", __FILE__, __LINE__);
	}

	df_expect_u32_eq(t, 8u, (uint32_t)txt_matched_text_byte_length(df_cs("M\xc3\xbcnchen"), 0, df_cs("m\xc3\xbcnchen")),
	                 "folded umlaut prefix covers the whole UTF-8 folder name", __FILE__, __LINE__);
	df_expect_u32_eq(t, 7u, (uint32_t)txt_matched_text_byte_length(df_cs("Z\xc3\xbcrich"), 0, df_cs("zurich")),
	                 "folded ASCII query covers the whole UTF-8 location text", __FILE__, __LINE__);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Prediction and completion
///////////////////////////////////////////////////////////////////////////////////////////////////

static int32_t cmp_u32_asc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint32_t ua = *(const uint32_t*)a;
	const uint32_t ub = *(const uint32_t*)b;
	return ua < ub ? -1 : (ua > ub ? 1 : 0);
}

// Mirrors the vocabulary substring-prediction path in auto_complete_words: for single-token
// queries, trigram candidates verified with ifind2 must reproduce a full ifind2 scan of
// the vocabulary exactly (the correctness guarantee behind the per-keystroke acceleration).
static void should_accelerate_substring_prediction(dd_test* t)
{
	const char* words[] = {"amsterdam", "index", "indigo", "industry", "reindex", "window", "windmill", "grind", "din"};
	const size_t word_count = sizeof words / sizeof words[0];

	df_trigram_index tri;
	df_trigram_index_init(&tri);
	for (uint32_t i = 0; i < (uint32_t)word_count; ++i)
	{
		(void)df_trigram_index_add(&tri, i, df_cs(words[i]));
	}
	(void)df_trigram_index_freeze(&tri);

	const char* queries[] = {"ind", "win", "dex", "ndu", "zzz"};
	for (size_t qi = 0; qi < sizeof queries / sizeof queries[0]; ++qi)
	{
		const dd_string q = df_cs(queries[qi]);
		bool has_cand = false;
		df_array cand;
		df_array_init(&cand, sizeof(uint32_t));
		(void)df_trigram_index_candidates(&tri, q, &has_cand, &cand);
		df_expect_bool_eq(t, true, has_cand, queries[qi], __FILE__, __LINE__);

		df_array via_index;
		df_array scan;
		df_array_init(&via_index, sizeof(uint32_t));
		df_array_init(&scan, sizeof(uint32_t));
		txt_find_part parts[8];
		txt_find_result res;

		for (size_t i = 0; i < cand.count; ++i)
		{
			const uint32_t id = *(const uint32_t*)df_array_at(&cand, i);
			memset(&res, 0, sizeof res);
			(void)txt_ifind2(df_cs(words[id]), q, 0, (txt_find_part_slice){parts, 8}, &res);
			if (res.found)
			{
				(void)test_array_push_copy(&via_index, &id);
			}
		}
		(void)df_array_sort(&via_index, cmp_u32_asc, NULL);

		for (uint32_t i = 0; i < (uint32_t)word_count; ++i)
		{
			memset(&res, 0, sizeof res);
			(void)txt_ifind2(df_cs(words[i]), q, 0, (txt_find_part_slice){parts, 8}, &res);
			if (res.found)
			{
				(void)test_array_push_copy(&scan, &i);
			}
		}

		bool same = via_index.count == scan.count;
		for (size_t i = 0; same && i < scan.count; ++i)
		{
			if (*(const uint32_t*)df_array_at(&via_index, i) != *(const uint32_t*)df_array_at(&scan, i))
			{
				same = false;
			}
		}
		df_expect_bool_eq(t, true, same, queries[qi], __FILE__, __LINE__);

		df_array_free(&scan);
		df_array_free(&via_index);
		df_array_free(&cand);
	}

	df_trigram_index_free(&tri);
}

static const df_auto_complete_word* find_ac_word(const df_array* words, const char* text)
{
	for (size_t i = 0; i < words->count; ++i)
	{
		const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(words, i);
		if (dd_string_eq(dd_string_cstr(w->text), df_cs(text)))
		{
			return w;
		}
	}
	return NULL;
}

typedef struct predict_completions_ctx
{
	df_index_state* index;
	df_array* words;
	df_array* companions;
	df_array* filtered;
	df_array* kinds;
} predict_completions_ctx;

static void predict_completions_worker(void* arg)
{
	predict_completions_ctx* c = (predict_completions_ctx*)arg;
	const dd_string key1_tag[] = {df_cs("key1")};
	(void)df_index_state_auto_complete_words(c->index, df_cs("#key"), 10, c->words);
	(void)df_index_state_auto_complete_tag_companions(c->index, (dd_view_string){key1_tag, 1}, df_string_empty(), 10,
	                                                  c->companions);
	(void)df_index_state_auto_complete_tag_companions(c->index, (dd_view_string){key1_tag, 1}, df_cs("key3"), 10,
	                                                  c->filtered);
	(void)df_index_state_auto_complete_words(c->index, df_cs("@"), 64, c->kinds);
}

static void should_predict_search_completions(dd_test* t)
{
	df_test_shared_context* stc = df_test_shared_context_get(t);
	const dd_allocator* saved_alloc = df_alloc();
	df_alloc_use(df_alloc_process());
	df_index_state_update_summary(&stc->test_index, 0);
	df_alloc_use(saved_alloc);

	df_array words;
	df_array companions;
	df_array filtered;
	df_array kinds;
	df_array_init(&words, sizeof(df_auto_complete_word));
	df_array_init(&companions, sizeof(df_auto_complete_word));
	df_array_init(&filtered, sizeof(df_auto_complete_word));
	df_array_init(&kinds, sizeof(df_auto_complete_word));

	predict_completions_ctx ctx = {&stc->test_index, &words, &companions, &filtered, &kinds};
	sys_thread worker = {0};
	if (df_expect_bool_eq(t, true, sys_thread_start(&worker, predict_completions_worker, &ctx, NULL) == DD_OK,
	                      "start prediction worker", __FILE__, __LINE__))
	{
		sys_thread_join(&worker);
	}

	const df_auto_complete_word* key1 = find_ac_word(&words, "#key1");
	df_expect_bool_eq(t, true, key1 != NULL, "indexed tag is suggested", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, key1 != NULL && key1->occurrences > 0, "tag occurrence count is returned", __FILE__,
	                  __LINE__);

	const df_auto_complete_word* k_anim = find_ac_word(&kinds, "@animated");
	const df_auto_complete_word* k_raw = find_ac_word(&kinds, "@raw");
	const df_auto_complete_word* k_comm = find_ac_word(&kinds, "@commodore");
	const df_auto_complete_word* k_slow = find_ac_word(&kinds, "@slowmo");
	df_expect_i32_eq(t, 2, k_anim != NULL ? k_anim->occurrences : -1, "the two animations are offered as animated",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, k_raw != NULL ? k_raw->occurrences : -1, "the two raw files as raw", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, k_comm != NULL ? k_comm->occurrences : -1, "and the disk as Commodore", __FILE__, __LINE__);
	df_expect_i32_eq(t, -1, k_slow != NULL ? k_slow->occurrences : -1,
	                 "while slow motion, which the collection holds none of, is not offered", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, find_ac_word(&companions, "#key2") != NULL, "co-occurring tag is suggested", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, find_ac_word(&companions, "#key1") == NULL, "existing tag is not suggested again",
	                  __FILE__, __LINE__);

	if (df_expect_size_eq(t, 1, filtered.count, "companion prefix filters suggestions", __FILE__, __LINE__))
	{
		const df_auto_complete_word* first = (const df_auto_complete_word*)df_array_at(&filtered, 0);
		df_expect_text_ieq(t, df_cs("#key3"), dd_string_cstr(first->text), "matching companion is retained", __FILE__,
		                   __LINE__);
		df_expect_bool_eq(t, true, first->occurrences > 0, "companion co-occurrence count is returned", __FILE__,
		                  __LINE__);
	}

	df_array_free(&kinds);
	df_array_free(&filtered);
	df_array_free(&companions);
	df_array_free(&words);
}

// product.md: Parent "drops one narrowing at a time - date, then media type, then the remaining
// terms, then a folder level - so the step is the same size whether or not a folder is in the
// query". The order is the whole point: a Parent that dropped the folder first would jump the user
// out of the folder they are standing in while their date and type narrowings survived.
static void should_broaden_one_narrowing_at_a_time(dd_test* t)
{
	struct
	{
		uint8_t tf_buf[DF_PATH_CAP];
		char qbuf[DF_PATH_CAP];
		df_search search;
		df_search parent;
		df_search next;
		df_search_parent folder_parent;
		df_search root;
		df_search_parent root_parent;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string folder = df_test_files_folder(dd_slice_of(storage->tf_buf, sizeof storage->tf_buf));
	(void)snprintf(storage->qbuf, sizeof storage->qbuf, "%.*s @photo beach 2019-06-15", (int)folder.len,
	               (const char*)folder.p);

	df_search_init(&storage->search);
	(void)df_search_parse(dd_string_cstr(storage->qbuf), &storage->search);

	df_expect_bool_eq(t, true, df_search_has_date(&storage->search), "the query starts with a date", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_search_has_media_type(&storage->search), "the query starts with a media type",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_has_terms(&storage->search), "the query starts with terms", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_search_has_selector(&storage->search), "the query starts with a folder", __FILE__,
	                  __LINE__);

	// 1. The date goes first, and it widens by one level rather than vanishing.
	read_parent_query(&storage->search, &storage->parent);
	df_expect_bool_eq(t, true, df_search_has_media_type(&storage->parent), "broadening a date keeps the media type",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_has_terms(&storage->parent), "broadening a date keeps the terms", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_search_has_selector(&storage->parent), "broadening a date keeps the folder", __FILE__,
	                  __LINE__);

	// Walk out the remaining date levels; each step must still be a date step.
	int32_t guard = 0;
	while (df_search_has_date(&storage->parent) && ++guard < 8)
	{
		read_parent_query(&storage->parent, &storage->next);
		df_expect_bool_eq(t, true, df_search_has_selector(&storage->next), "widening a date never leaves the folder",
		                  __FILE__, __LINE__);
		storage->parent = storage->next;
	}
	df_expect_bool_eq(t, false, df_search_has_date(&storage->parent), "the date is fully broadened away", __FILE__,
	                  __LINE__);

	// 2. Then the media type.
	read_parent_query(&storage->parent, &storage->parent);
	df_expect_bool_eq(t, false, df_search_has_media_type(&storage->parent), "the media type goes after the date",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_has_terms(&storage->parent), "dropping the media type keeps the terms",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_has_selector(&storage->parent), "dropping the media type keeps the folder",
	                  __FILE__, __LINE__);

	// 3. Then the remaining terms.
	read_parent_query(&storage->parent, &storage->parent);
	df_expect_bool_eq(t, false, df_search_has_terms(&storage->parent), "the terms go after the media type", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_search_has_selector(&storage->parent), "dropping the terms keeps the folder",
	                  __FILE__, __LINE__);

	// 4. Only then a folder level.
	read_search_parent(&storage->parent, &storage->folder_parent);
	df_expect_bool_eq(t, true, df_search_has_selector(&storage->folder_parent.parent),
	                  "the last step is one folder level", __FILE__, __LINE__);
	df_expect_text_ieq(t, sys_path_file_name(folder), storage->folder_parent.name, "the departed folder is named",
	                   __FILE__, __LINE__);
	if (storage->folder_parent.parent.selector_count >= 1)
	{
		df_expect_text_ieq(t, sys_path_folder(folder), storage->folder_parent.parent.selectors[0].folder,
		                   "the folder step goes up exactly one level", __FILE__, __LINE__);
	}

	// product.md: "A scope with nothing wider to show, such as a drive root, reports no parent".
	df_search_init(&storage->root);
	const df_item_selector rsel = df_item_selector_make(df_cs(sys_environment_facts_now().family == SYS_FAMILY_WINDOWS
	                                                              ? "c:\\"
	                                                              : "/"),
	                                                    false, df_string_empty());
	(void)df_search_add_selector(&storage->root, &rsel);
	read_search_parent(&storage->root, &storage->root_parent);
	df_expect_bool_eq(t, true, df_search_is_empty(&storage->root_parent.parent), "a drive root has no parent", __FILE__,
	                  __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* ---- Parameterized date match cases -------------------------------------------------------------------------- */

static void should_match_date_0(dd_test* t)
{
	should_match_date_case(t, "2012-09-14", 2012, 9, 14);
}
static void should_match_date_1(dd_test* t)
{
	should_match_date_case(t, "2012", 2012, 1, 14);
}
static void should_match_date_2(dd_test* t)
{
	should_match_date_case(t, "2012|2013", 2012, 1, 14);
}
static void should_match_date_3(dd_test* t)
{
	should_match_date_case(t, "(April or June) (2013 or 2015)", 2013, 4, 22);
}
static void should_match_date_4(dd_test* t)
{
	should_match_date_case(t, "(April or June) (2013 or 2015)", 2015, 6, 7);
}
static void should_match_date_5(dd_test* t)
{
	should_match_date_case(t, "age:4", 1999, 12, 30);
}
static void should_match_date_6(dd_test* t)
{
	should_match_date_case(t, "august", 2019, 8, 3);
}
static void should_match_date_7(dd_test* t)
{
	should_match_date_case(t, "original:august", 2019, 8, 3);
}
static void should_match_date_8(dd_test* t)
{
	should_match_date_case(t, "taken:august", 2019, 8, 3);
}

/* ---- Parameterized format round-trip cases ------------------------------------------------------------------- */

static void assert_format_roundtrip(dd_test* t, const df_search* query)
{
	char b1[DF_PATH_CAP];
	char b2[DF_PATH_CAP];
	const dd_string text = df_search_format_terms(query, dd_slice_of((uint8_t*)b1, sizeof b1));
	df_search reparsed;
	df_search_init(&reparsed);
	(void)df_search_parse(text, &reparsed);
	const dd_string parsed = df_search_format_terms(&reparsed, dd_slice_of((uint8_t*)b2, sizeof b2));
	df_expect_text_ieq(t, text, parsed, "assert_parse", __FILE__, __LINE__);
}

static dd_string test_app_data_folder(dd_slice_u8 out)
{
	dd_string p = df_string_empty();
	if (sys_known_folder_path(SYS_KNOWN_ROAMING_APP_DATA, out, &p, NULL) == DD_OK && p.len > 0)
	{
		return p;
	}
	return df_test_files_folder(out);
}

static void should_format_0(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_has_type(&q, DF_PROP_DURATION);
	assert_format_roundtrip(t, &q);
}
static void should_format_1(dd_test* t)
{
	uint8_t b[DF_PATH_CAP];
	df_search q;
	df_search_init(&q);
	(void)df_search_add_selector_text(&q, test_app_data_folder(dd_slice_of(b, sizeof b)));
	assert_format_roundtrip(t, &q);
}
static void should_format_2(dd_test* t)
{
	uint8_t b[DF_PATH_CAP];
	df_search q;
	df_search_init(&q);
	(void)df_search_add_selector_text(&q, test_app_data_folder(dd_slice_of(b, sizeof b)));
	(void)df_search_add_text(&q, df_cs("*.jpg"));
	assert_format_roundtrip(t, &q);
}
static void should_format_3(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_without_type(&q, DF_PROP_TAG);
	assert_format_roundtrip(t, &q);
}
static void should_format_4(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_without_type(&q, DF_PROP_LOCATION_PLACE);
	(void)df_search_add_has_type(&q, DF_PROP_LATITUDE);
	assert_format_roundtrip(t, &q);
}
static void should_format_5(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_year(&q, 2000, DF_DATE_PARTS_ANY);
	assert_format_roundtrip(t, &q);
}
static void should_format_6(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_year(&q, 2000, DF_DATE_PARTS_ANY);
	(void)df_search_add_month(&q, 5, DF_DATE_PARTS_ANY);
	assert_format_roundtrip(t, &q);
}
static void should_format_7(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_day(&q, 25, 5, 1972, DF_DATE_PARTS_ANY);
	assert_format_roundtrip(t, &q);
}
static void should_format_8(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_day(&q, 25, 5, 0, DF_DATE_PARTS_ANY);
	assert_format_roundtrip(t, &q);
}
static void should_format_9(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_day(&q, 0, 5, 2005, DF_DATE_PARTS_ANY);
	assert_format_roundtrip(t, &q);
}
static void should_format_10(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_prop_text(&q, DF_PROP_TAG, df_cs("Alfie"));
	assert_format_roundtrip(t, &q);
}
static void should_format_11(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_prop_int(&q, DF_PROP_DURATION, 500);
	assert_format_roundtrip(t, &q);
}
static void should_format_12(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_text(&q, df_cs("!-"));
	assert_format_roundtrip(t, &q);
}
static void should_format_13(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_without_prop_text(&q, DF_PROP_TAG, df_cs("Alfie"));
	assert_format_roundtrip(t, &q);
}
static void should_format_14(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_prop_text(&q, DF_PROP_TAG, df_cs("Alfie"));
	(void)df_search_add_prop_text(&q, DF_PROP_TAG, df_cs("Jana"));
	assert_format_roundtrip(t, &q);
}
static void should_format_15(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_prop_text(&q, DF_PROP_TAG, df_cs("Alfie"));
	(void)df_search_add_without_prop_text(&q, DF_PROP_TAG, df_cs("Jana"));
	assert_format_roundtrip(t, &q);
}
static void should_format_16(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_prop_text(&q, DF_PROP_TAG, df_cs("tag with space"));
	(void)df_search_add_without_prop_text(&q, DF_PROP_TAG, df_cs("space tag"));
	assert_format_roundtrip(t, &q);
}
static void should_format_17(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_text(&q, df_cs("Alfie"));
	(void)df_search_add_text(&q, df_cs("Jana"));
	assert_format_roundtrip(t, &q);
}
static void should_format_18(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_age(&q, 7, DF_DATE_PARTS_ANY);
	assert_format_roundtrip(t, &q);
}
static void should_format_19(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_age(&q, 7, DF_DATE_PARTS_MODIFIED);
	assert_format_roundtrip(t, &q);
}
static void should_format_20(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_age(&q, 7, DF_DATE_PARTS_CREATED);
	assert_format_roundtrip(t, &q);
}
static void should_format_21(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_age(&q, 7, DF_DATE_PARTS_ORIGINAL);
	assert_format_roundtrip(t, &q);
}
static void should_format_22(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_day(&q, 0, 5, 2019, DF_DATE_PARTS_ORIGINAL);
	assert_format_roundtrip(t, &q);
}
static void should_format_23(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_month(&q, 5, DF_DATE_PARTS_ORIGINAL);
	assert_format_roundtrip(t, &q);
}
static void should_format_24(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_month(&q, 5, DF_DATE_PARTS_CREATED);
	assert_format_roundtrip(t, &q);
}
static void should_format_25(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_month(&q, 5, DF_DATE_PARTS_MODIFIED);
	assert_format_roundtrip(t, &q);
}
static void should_format_26(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	const df_search_term tm = df_search_term_make_prop_int(DF_PROP_DURATION, 33, df_search_term_modifier_make(true));
	(void)df_search_add_term(&q, &tm);
	assert_format_roundtrip(t, &q);
}
static void should_format_27(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_location_coord(&q, (df_gps){-30.515, 151.665}, 5.0);
	assert_format_roundtrip(t, &q);
}
static void should_format_28(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_location_coord(&q, (df_gps){51.5142, -0.0985}, 2.0);
	assert_format_roundtrip(t, &q);
}
static void should_format_29(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_extension(&q, df_cs("jpg"));
	assert_format_roundtrip(t, &q);
}
static void should_format_30(dd_test* t)
{
	uint8_t b[DF_PATH_CAP];
	df_search q;
	df_search_init(&q);
	(void)df_search_add_prop_text(&q, DF_PROP_TAG, df_cs("Alfie"));
	const df_item_selector sel = df_item_selector_make(test_app_data_folder(dd_slice_of(b, sizeof b)), true,
	                                                   df_string_empty());
	(void)df_search_add_without_folder(&q, &sel);
	assert_format_roundtrip(t, &q);
}
static void should_format_31(dd_test* t)
{
	df_search q;
	df_search_init(&q);
	(void)df_search_add_occasion(&q, DF_OCCASION_NEW_YEAR, DF_DATE_PARTS_ANY, df_string_empty());
	assert_format_roundtrip(t, &q);
}

/* ---- Parameterized parse round-trip cases -------------------------------------------------------------------- */

static void assert_parse_query(dd_test* t, const char* query, const char* expected)
{
	struct
	{
		df_search s;
		df_search s2;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	char fbuf[DF_LINE_CAP];
	char rbuf[DF_LINE_CAP];
	df_search_init(&storage->s);
	(void)df_search_parse(df_cs(query), &storage->s);
	const dd_string formatted = df_search_format_terms(&storage->s, dd_slice_of((uint8_t*)fbuf, sizeof fbuf));
	df_expect_text_ieq(t, df_cs(expected != NULL ? expected : query), formatted, "parse query", __FILE__, __LINE__);

	// The canonical form must survive a second trip, or the address box would rewrite
	// itself every time the user pressed Enter on an unchanged query.
	df_search_init(&storage->s2);
	(void)df_search_parse(formatted, &storage->s2);
	const dd_string reparsed = df_search_format_terms(&storage->s2, dd_slice_of((uint8_t*)rbuf, sizeof rbuf));
	df_expect_text_ieq(t, formatted, reparsed, "parse formatted", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_roundtrip_numeric_gps_properties(dd_test* t)
{
	// These fields use the generic numeric parser and must also survive formatting.
	assert_parse_query(t, "altitude:42.5", "altitude: 42.5");
	assert_parse_query(t, "gps.speed:12.25", "gps.speed: 12.25");
}

static void should_parse_0(dd_test* t)
{
	assert_parse_query(t, "2014 2015", NULL);
}
static void should_parse_1(dd_test* t)
{
	assert_parse_query(t, "2014 @photo", NULL);
}
static void should_parse_2(dd_test* t)
{
	assert_parse_query(t, "2014 -@video", NULL);
}
static void should_parse_3(dd_test* t)
{
	assert_parse_query(t, "2014 @audio", NULL);
}
static void should_parse_4(dd_test* t)
{
	assert_parse_query(t, "2014 or 2015", NULL);
}
static void should_parse_5(dd_test* t)
{
	assert_parse_query(t, "Jana Alfie", NULL);
}
static void should_parse_6(dd_test* t)
{
	assert_parse_query(t, "Jana or Alfie", NULL);
}
static void should_parse_7(dd_test* t)
{
	assert_parse_query(t, "Jana -Alfie", NULL);
}
static void should_parse_8(dd_test* t)
{
	assert_parse_query(t, "genre: Rock -artist: \"Counting Crows\"", NULL);
}
static void should_parse_9(dd_test* t)
{
	assert_parse_query(t, "Created:7", NULL);
}
static void should_parse_10(dd_test* t)
{
	assert_parse_query(t, "Modified:7", NULL);
}
static void should_parse_11(dd_test* t)
{
	assert_parse_query(t, "(2014 or 2015) (May or June)", NULL);
}
static void should_parse_12(dd_test* t)
{
	assert_parse_query(t, "Bertie or ((Jana or Alfie) or Amalka)", NULL);
}
static void should_parse_13(dd_test* t)
{
	assert_parse_query(t, "(2013 or 2014 or 2015) (May or June or July)", NULL);
}
static void should_parse_14(dd_test* t)
{
	assert_parse_query(t, "Rating:5", "rating: 5");
}
static void should_parse_15(dd_test* t)
{
	assert_parse_query(t, "dec-25", NULL);
}
static void should_parse_16(dd_test* t)
{
	assert_parse_query(t, "2020-aug-16", NULL);
}
static void should_parse_17(dd_test* t)
{
	assert_parse_query(t, "2020-aug", NULL);
}
static void should_parse_18(dd_test* t)
{
	assert_parse_query(t, "modified:2020-aug", NULL);
}
static void should_parse_19(dd_test* t)
{
	assert_parse_query(t, "modified:2020-aug-16", NULL);
}
static void should_parse_20(dd_test* t)
{
	assert_parse_query(t, "modified:aug-16", NULL);
}
static void should_parse_21(dd_test* t)
{
	assert_parse_query(t, "original:christmas", NULL);
}
static void should_parse_22(dd_test* t)
{
	assert_parse_query(t, "original:\"new year\"", NULL);
}
static void should_parse_23(dd_test* t)
{
	assert_parse_query(t, "-original:easter", NULL);
}
static void should_parse_24(dd_test* t)
{
	assert_parse_query(t, "taken:V\xC3\xA1noce", "original:V\xC3\xA1noce");
}
static void should_parse_25(dd_test* t)
{
	assert_parse_query(t, "modified:christmas original:2019", NULL);
}
static void should_parse_26(dd_test* t)
{
	assert_parse_query(t, "@duplicates", NULL);
}
static void should_parse_27(dd_test* t)
{
	assert_parse_query(t, "@remote", NULL);
}
static void should_parse_28(dd_test* t)
{
	assert_parse_query(t, "@panorama", NULL);
}
static void should_parse_29(dd_test* t)
{
	assert_parse_query(t, "@pano", "@panorama");
}
static void should_parse_30(dd_test* t)
{
	assert_parse_query(t, "@movie", NULL);
}
static void should_parse_31(dd_test* t)
{
	assert_parse_query(t, "@films", "@movie");
}
static void should_parse_32(dd_test* t)
{
	assert_parse_query(t, "@episode", NULL);
}
static void should_parse_33(dd_test* t)
{
	assert_parse_query(t, "@tv", "@episode");
}
static void should_parse_34(dd_test* t)
{
	assert_parse_query(t, "@inprogress", NULL);
}
static void should_parse_35(dd_test* t)
{
	assert_parse_query(t, "@watching", "@inprogress");
}
static void should_parse_36(dd_test* t)
{
	assert_parse_query(t, "@raw", NULL);
}
static void should_parse_37(dd_test* t)
{
	assert_parse_query(t, "-@hdr", NULL);
}
static void should_parse_38(dd_test* t)
{
	assert_parse_query(t, "@animated", NULL);
}
static void should_parse_39(dd_test* t)
{
	assert_parse_query(t, "@alpha", "@transparent");
}
static void should_parse_40(dd_test* t)
{
	assert_parse_query(t, "@vertical", "@portrait");
}
static void should_parse_41(dd_test* t)
{
	assert_parse_query(t, "@landscape @square", NULL);
}
static void should_parse_42(dd_test* t)
{
	assert_parse_query(t, "@panoramic", "@wide");
}
static void should_parse_43(dd_test* t)
{
	assert_parse_query(t, "@slowmotion", "@slowmo");
}
static void should_parse_44(dd_test* t)
{
	assert_parse_query(t, "@c64", "@commodore");
}
static void should_parse_45(dd_test* t)
{
	assert_parse_query(t, "@hdrr", "\"@hdrr\"");
}
static void should_parse_46(dd_test* t)
{
	assert_parse_query(t, "fps:30", "frame.rate: 30");
}
static void should_parse_47(dd_test* t)
{
	assert_parse_query(t, "bits:10", "bit.depth: 10");
}
static void should_parse_48(dd_test* t)
{
	assert_parse_query(t, "hdr:hlg", "hdr: hlg");
}
static void should_parse_49(dd_test* t)
{
	assert_parse_query(t, "colour:\"Display P3\"", "color.profile: \"Display P3\"");
}
static void should_parse_50(dd_test* t)
{
	assert_parse_query(t, "contents:A1", "contents: A1");
}
static void should_parse_51(dd_test* t)
{
	assert_parse_query(t, "loc:-30.515+151.66+5", "loc:-30.515,151.66,5km");
}
static void should_parse_52(dd_test* t)
{
	assert_parse_query(t, "loc:\"Boulder City\"", NULL);
}
static void should_parse_53(dd_test* t)
{
	assert_parse_query(t, "place:London", NULL);
}
static void should_parse_54(dd_test* t)
{
	assert_parse_query(t, "state:Nevada", NULL);
}
static void should_parse_55(dd_test* t)
{
	assert_parse_query(t, "country:\"United Kingdom\"", NULL);
}
static void should_parse_56(dd_test* t)
{
	assert_parse_query(t, "city:London", "place:London");
}
static void should_parse_57(dd_test* t)
{
	assert_parse_query(t, "countries:France", "country:France");
}
static void should_parse_58(dd_test* t)
{
	assert_parse_query(t, "near:London", "loc:London");
}
static void should_parse_59(dd_test* t)
{
	assert_parse_query(t, "loc:\"London, 10km\"", "loc:London, 10km");
}
static void should_parse_60(dd_test* t)
{
	assert_parse_query(t, "loc: 'London UK 5km'", "loc:\"London UK, 5km\"");
}
static void should_parse_61(dd_test* t)
{
	assert_parse_query(t, "loc: London UK 5km", "loc:London, UK, 5km");
}
static void should_parse_62(dd_test* t)
{
	assert_parse_query(t, "loc: London, UK, 5km", "loc:London, UK, 5km");
}
static void should_parse_63(dd_test* t)
{
	assert_parse_query(t, "loc: London UK tag:travel", "loc:London, UK #travel");
}
static void should_parse_64(dd_test* t)
{
	assert_parse_query(t, "loc: London, Ontario, 5km", "loc:London, Ontario, 5km");
}
static void should_parse_65(dd_test* t)
{
	assert_parse_query(t, "loc: London sunset", "loc:London sunset");
}
static void should_parse_66(dd_test* t)
{
	assert_parse_query(t, "place:\"London, 2.5km\"", "place:London, 2.5km");
}
static void should_parse_67(dd_test* t)
{
	assert_parse_query(t, "loc:\"London, 500m\"", "loc:London, 500m");
}
static void should_parse_68(dd_test* t)
{
	assert_parse_query(t, "with:location", "with: location");
}
static void should_parse_69(dd_test* t)
{
	assert_parse_query(t, "without:location", "without: location");
}
static void should_parse_70(dd_test* t)
{
	assert_parse_query(t, "area:Brisbane", NULL);
}
static void should_parse_71(dd_test* t)
{
	assert_parse_query(t, "size:1mb", "size: 1 MB");
}
static void should_parse_72(dd_test* t)
{
	assert_parse_query(t, "> size:1mb", "> size: 1 MB");
}
static void should_parse_73(dd_test* t)
{
	assert_parse_query(t, "ext:jpg", NULL);
}
static void should_parse_74(dd_test* t)
{
	assert_parse_query(t, "volume:Backup", NULL);
}
static void should_parse_75(dd_test* t)
{
	assert_parse_query(t, "with:tag", "with: tag");
}
static void should_parse_76(dd_test* t)
{
	assert_parse_query(t, "without:tag", "without: tag");
}
static void should_parse_77(dd_test* t)
{
	assert_parse_query(t, "c:\\windows", NULL);
}
static void should_parse_78(dd_test* t)
{
	assert_parse_query(t, "c:\\windows with:tag", "c:\\windows with: tag");
}
static void should_parse_79(dd_test* t)
{
	assert_parse_query(t, "c:\\windows without:tag", "c:\\windows without: tag");
}
static void should_parse_80(dd_test* t)
{
	assert_parse_query(t, "@ photo", "@photo");
}
static void should_parse_81(dd_test* t)
{
	assert_parse_query(t, "# key1", "#key1");
}
static void should_parse_82(dd_test* t)
{
	assert_parse_query(t, "# \"tag with space\"", "#\"tag with space\"");
}
static void should_parse_83(dd_test* t)
{
	assert_parse_query(t, "#'tag with space'", "#\"tag with space\"");
}

/* ---- Parameterized search execution cases -------------------------------------------------------------------- */

static void run_should_search(dd_test* t, const char* query, int32_t expected_index, int32_t expected_recurse,
                              int32_t expected_folder)
{
	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_expect_i32_eq(t, expected_index, df_count_search_results_query(&stc->test_index, df_cs(query)), query, __FILE__,
	                 __LINE__);

	uint8_t tf_buf[DF_PATH_CAP];
	const dd_string tf = df_test_files_folder(dd_slice_of(tf_buf, sizeof tf_buf));

	char rec_buf[DF_PATH_CAP];
	char fol_buf[DF_PATH_CAP];
	(void)snprintf(rec_buf, sizeof rec_buf, "\"%.*s%c**\" %s -excluded", (int)tf.len, (const char*)tf.p,
	               (char)preferred_path_sep(), query);
	(void)snprintf(fol_buf, sizeof fol_buf, "\"%.*s\" %s", (int)tf.len, (const char*)tf.p, query);

	const dd_allocator* saved_alloc = df_alloc();
	df_alloc_use(df_alloc_process());
	const int32_t rec_count = df_count_search_results_query(&stc->empty_index, dd_string_cstr(rec_buf));
	const int32_t fol_count = df_count_search_results_query(&stc->empty_index, dd_string_cstr(fol_buf));
	df_alloc_use(saved_alloc);

	df_expect_i32_eq(t, expected_recurse, rec_count, rec_buf, __FILE__, __LINE__);
	df_expect_i32_eq(t, expected_folder, fol_count, fol_buf, __FILE__, __LINE__);
}

static void should_search_0(dd_test* t)
{
	run_should_search(t, "2012-09-14", 5, 5, 5);
}
static void should_search_1(dd_test* t)
{
	run_should_search(t, "Created:2012-09-14", 5, 5, 5);
}
static void should_search_2(dd_test* t)
{
	run_should_search(t, "2010-05-25", 0, 0, 0);
}
static void should_search_3(dd_test* t)
{
	run_should_search(t, "2010-5-25", 0, 0, 0);
}
static void should_search_4(dd_test* t)
{
	run_should_search(t, "Created:2010-05-25", 0, 0, 0);
}
static void should_search_5(dd_test* t)
{
	run_should_search(t, "2009-11-15", 1, 1, 1);
}
static void should_search_6(dd_test* t)
{
	run_should_search(t, "@video", 14, 14, 14);
}
static void should_search_7(dd_test* t)
{
	run_should_search(t, "@audio", 6, 6, 5);
}
static void should_search_8(dd_test* t)
{
	run_should_search(t, "@commodore", 1, 1, 0);
}
static void should_search_9(dd_test* t)
{
	run_should_search(t, "@c64", 1, 1, 0);
}
static void should_search_10(dd_test* t)
{
	run_should_search(t, "presents", 1, 1, 0);
}
static void should_search_11(dd_test* t)
{
	run_should_search(t, "contents:A1", 1, 1, 0);
}
static void should_search_12(dd_test* t)
{
	run_should_search(t, "system:\"Commodore 64\"", 1, 1, 0);
}
static void should_search_13(dd_test* t)
{
	run_should_search(t, "@animated", 2, 2, 2);
}
static void should_search_14(dd_test* t)
{
	run_should_search(t, "@raw", 2, 2, 1);
}
static void should_search_15(dd_test* t)
{
	run_should_search(t, "fps:15", 4, 4, 4);
}
static void should_search_16(dd_test* t)
{
	run_should_search(t, "fps:23.98", 1, 1, 1);
}
static void should_search_17(dd_test* t)
{
	run_should_search(t, "@slowmo", 0, 0, 0);
}
static void should_search_18(dd_test* t)
{
	run_should_search(t, "@transparent", 3, 3, 3);
}
static void should_search_19(dd_test* t)
{
	run_should_search(t, "@square", 4, 4, 4);
}
static void should_search_20(dd_test* t)
{
	run_should_search(t, "bits:10", 1, 1, 1);
}
static void should_search_21(dd_test* t)
{
	run_should_search(t, "@hdr", 0, 0, 0);
}
static void should_search_22(dd_test* t)
{
	run_should_search(t, "@archive", 1, 1, 1);
}
static void should_search_23(dd_test* t)
{
	run_should_search(t, "@photo", 29, 29, 28);
}
static void should_search_24(dd_test* t)
{
	run_should_search(t, "@ photo", 29, 29, 28);
}
static void should_search_25(dd_test* t)
{
	run_should_search(t, "@   photo", 29, 29, 28);
}
static void should_search_26(dd_test* t)
{
	run_should_search(t, "key1", 4, 4, 4);
}
static void should_search_27(dd_test* t)
{
	run_should_search(t, "Tag:key1", 4, 4, 4);
}
static void should_search_28(dd_test* t)
{
	run_should_search(t, "Tag :key1", 4, 4, 4);
}
static void should_search_29(dd_test* t)
{
	run_should_search(t, "Tag: key1", 4, 4, 4);
}
static void should_search_30(dd_test* t)
{
	run_should_search(t, "#key1", 4, 4, 4);
}
static void should_search_31(dd_test* t)
{
	run_should_search(t, "# key1", 4, 4, 4);
}
static void should_search_32(dd_test* t)
{
	run_should_search(t, "Tag:dog Tag:london", 1, 1, 1);
}
static void should_search_33(dd_test* t)
{
	run_should_search(t, "not_exist", 0, 0, 0);
}
static void should_search_34(dd_test* t)
{
	run_should_search(t, "Tag:not_exist", 0, 0, 0);
}
static void should_search_35(dd_test* t)
{
	run_should_search(t, "#ke*", 4, 4, 4);
}
static void should_search_36(dd_test* t)
{
	run_should_search(t, "ke*", 8, 8, 7);
}
static void should_search_37(dd_test* t)
{
	run_should_search(t, "Megapixels:1.6 dog", 1, 1, 1);
}
static void should_search_38(dd_test* t)
{
	run_should_search(t, "Megapixels:1.6", 2, 2, 2);
}
static void should_search_39(dd_test* t)
{
	run_should_search(t, "(< Megapixels:1.0 > Megapixels:0.5)", 8, 8, 8);
}
static void should_search_40(dd_test* t)
{
	run_should_search(t, "Megapixels:2", 1, 1, 1);
}
static void should_search_41(dd_test* t)
{
	run_should_search(t, "pixels:2", 1, 1, 1);
}
static void should_search_42(dd_test* t)
{
	run_should_search(t, "> pixels:1", 11, 11, 10);
}
static void should_search_43(dd_test* t)
{
	run_should_search(t, ">pixels:1", 11, 11, 10);
}
static void should_search_44(dd_test* t)
{
	run_should_search(t, ">pixels :1", 11, 11, 10);
}
static void should_search_45(dd_test* t)
{
	run_should_search(t, ">pixels: 1", 11, 11, 10);
}
static void should_search_46(dd_test* t)
{
	run_should_search(t, "> pixels : 1", 11, 11, 10);
}
static void should_search_47(dd_test* t)
{
	run_should_search(t, "2mp", 1, 1, 1);
}
static void should_search_48(dd_test* t)
{
	run_should_search(t, "6000x4000", 1, 1, 1);
}
static void should_search_49(dd_test* t)
{
	run_should_search(t, "Aperture:f/5", 1, 1, 1);
}
static void should_search_50(dd_test* t)
{
	run_should_search(t, "f/3.5", 6, 6, 6);
}
static void should_search_51(dd_test* t)
{
	run_should_search(t, "f/1.8", 0, 0, 0);
}
static void should_search_52(dd_test* t)
{
	run_should_search(t, "f/4.0", 0, 0, 0);
}
static void should_search_53(dd_test* t)
{
	run_should_search(t, "f/6.3", 5, 5, 5);
}
static void should_search_54(dd_test* t)
{
	run_should_search(t, "with:Exposure @photo", 17, 17, 16);
}
static void should_search_55(dd_test* t)
{
	run_should_search(t, "with: Exposure @ photo", 17, 17, 16);
}
static void should_search_56(dd_test* t)
{
	run_should_search(t, "without:Exposure @photo", 12, 12, 12);
}
static void should_search_57(dd_test* t)
{
	run_should_search(t, "without:Exposure", 35, 35, 33);
}
static void should_search_58(dd_test* t)
{
	run_should_search(t, "with:Exposure", 18, 18, 17);
}
static void should_search_59(dd_test* t)
{
	run_should_search(t, "with: Exposure", 18, 18, 17);
}
static void should_search_60(dd_test* t)
{
	run_should_search(t, "ExposureTime:1/20s", 1, 1, 1);
}
static void should_search_61(dd_test* t)
{
	run_should_search(t, "ExposureTime: 1/20s", 1, 1, 1);
}
static void should_search_62(dd_test* t)
{
	run_should_search(t, "1/20s", 1, 1, 1);
}
static void should_search_63(dd_test* t)
{
	run_should_search(t, "1/100s", 5, 5, 5);
}
static void should_search_64(dd_test* t)
{
	run_should_search(t, "1/1000s", 0, 0, 0);
}
static void should_search_65(dd_test* t)
{
	run_should_search(t, "iso400 @photo", 2, 2, 2);
}
static void should_search_66(dd_test* t)
{
	run_should_search(t, "iso:400 @photo", 2, 2, 2);
}
static void should_search_67(dd_test* t)
{
	run_should_search(t, "iso: 400 @photo", 2, 2, 2);
}
static void should_search_68(dd_test* t)
{
	run_should_search(t, "iso : 400 @photo", 2, 2, 2);
}
static void should_search_69(dd_test* t)
{
	run_should_search(t, ">= iso:400 @photo", 3, 3, 3);
}
static void should_search_70(dd_test* t)
{
	run_should_search(t, "1:26", 1, 1, 1);
}
static void should_search_71(dd_test* t)
{
	run_should_search(t, "0:10", 6, 6, 6);
}
static void should_search_72(dd_test* t)
{
	run_should_search(t, "7:77", 0, 0, 0);
}
static void should_search_73(dd_test* t)
{
	run_should_search(t, "10:00", 0, 0, 0);
}
static void should_search_74(dd_test* t)
{
	run_should_search(t, "size:0.3mb", 5, 5, 5);
}
static void should_search_75(dd_test* t)
{
	run_should_search(t, "size:14kb", 1, 1, 1);
}
static void should_search_76(dd_test* t)
{
	run_should_search(t, "size:5.1mb", 1, 1, 1);
}
static void should_search_77(dd_test* t)
{
	run_should_search(t, ">size:1mb", 11, 11, 10);
}
static void should_search_78(dd_test* t)
{
	run_should_search(t, "dog london", 1, 1, 1);
}
static void should_search_79(dd_test* t)
{
	run_should_search(t, "prague", 5, 5, 5);
}
static void should_search_80(dd_test* t)
{
	run_should_search(t, "loc:prague", 5, 5, 5);
}
static void should_search_81(dd_test* t)
{
	run_should_search(t, "ipad", 1, 1, 1);
}
static void should_search_82(dd_test* t)
{
	run_should_search(t, "48kHz", 5, 5, 4);
}
static void should_search_83(dd_test* t)
{
	run_should_search(t, "44.1kHz", 5, 5, 5);
}
static void should_search_84(dd_test* t)
{
	run_should_search(t, "dog or london", 4, 4, 4);
}
static void should_search_85(dd_test* t)
{
	run_should_search(t, "Rock", 3, 3, 3);
}
static void should_search_86(dd_test* t)
{
	run_should_search(t, "canon @photo", 10, 10, 9);
}
static void should_search_87(dd_test* t)
{
	run_should_search(t, "nikon d100", 1, 1, 1);
}
static void should_search_88(dd_test* t)
{
	run_should_search(t, "ext:cr2", 2, 2, 1);
}
static void should_search_89(dd_test* t)
{
	run_should_search(t, "ext:.cr2", 2, 2, 1);
}
static void should_search_90(dd_test* t)
{
	run_should_search(t, "sony", 1, 1, 1);
}
static void should_search_91(dd_test* t)
{
	run_should_search(t, "\"sony\"", 1, 1, 1);
}
static void should_search_92(dd_test* t)
{
	run_should_search(t, "sony*", 1, 1, 1);
}
static void should_search_93(dd_test* t)
{
	run_should_search(t, "*sony*", 1, 1, 1);
}
static void should_search_94(dd_test* t)
{
	run_should_search(t, "screws", 1, 1, 0);
}
static void should_search_95(dd_test* t)
{
	run_should_search(t, "\"screws\"", 1, 1, 0);
}
static void should_search_96(dd_test* t)
{
	run_should_search(t, "screws*", 1, 1, 0);
}
static void should_search_97(dd_test* t)
{
	run_should_search(t, "*screws*", 1, 1, 0);
}
static void should_search_98(dd_test* t)
{
	run_should_search(t, "london", 4, 4, 4);
}
static void should_search_99(dd_test* t)
{
	run_should_search(t, "\"london\"", 4, 4, 4);
}
static void should_search_100(dd_test* t)
{
	run_should_search(t, "london*", 4, 4, 4);
}
static void should_pack_searches(dd_test* t)
{
	const char* const texts[] = {"", "rating:5",
	                             "c:\\photos\\** canon -nikon (tag:a or tag:b) nosuchscope:42 iso:>400"};
	for (size_t i = 0; i < sizeof texts / sizeof texts[0]; ++i)
	{
		for (int related = 0; related < 2; ++related)
		{
			df_search search;
			df_search_init(&search);
			(void)df_search_parse(df_cs(texts[i]), &search);
			if (related != 0)
			{
				const df_related_info anchor = make_related_anchor();
				df_search_set_related(&search, &anchor);
			}
			const df_packed_search* packed = df_packed_search_create(df_alloc(), &search);
			if (!DD_EXPECT(t, packed != NULL))
			{
				return;
			}
			DD_EXPECT(t, df_packed_search_eq(packed, &search));
			df_search back;
			memset(&back, 0xa5, sizeof back);
			df_packed_search_read(packed, &back);
			DD_EXPECT(t, df_search_eq(&back, &search));
			DD_EXPECT(t, back.related.crc32c == search.related.crc32c);
			DD_EXPECT(t, df_gps_is_valid(back.related.gps) == df_gps_is_valid(search.related.gps));
			DD_EXPECT(t, back.unknown_scope_count == search.unknown_scope_count);
			for (size_t u = 0; u < search.unknown_scope_count; ++u)
			{
				DD_EXPECT(t, dd_string_eq(back.unknown_scopes[u].scope, search.unknown_scopes[u].scope));
			}
			DD_EXPECT(t, df_search_add_flag(&search, DF_SEARCH_TERM_DUPLICATE) == DD_OK);
			DD_EXPECT(t, !df_packed_search_eq(packed, &search));
			df_packed_search_release(packed);
		}
	}
}

static void should_search_101(dd_test* t)
{
	run_should_search(t, "*london*", 4, 4, 4);
}
static void should_search_102(dd_test* t)
{
	run_should_search(t, "d64", 1, 1, 0);
}
static void should_search_103(dd_test* t)
{
	run_should_search(t, "ace -retro", 1, 1, 1);
}
static void should_search_104(dd_test* t)
{
	run_should_search(t, "jpg", 15, 15, 15);
}
static void should_search_105(dd_test* t)
{
	run_should_search(t, "-jpg", 41, 40, 39);
}
static void should_search_106(dd_test* t)
{
	run_should_search(t, "-ext:jpg", 41, 40, 39);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case search_cases[] = {
	/* Search parsing */
	{"Should parse search", should_parse_search},
	{"Should parse search input", should_parse_search_input},
	{"Should parse searches", should_parse_searches},
	{"Should answer a date group header with its own items", should_answer_a_date_group_header_with_its_own_items},
	{"Should bound a recursive selector at a folder boundary", should_bound_a_recursive_selector_at_a_folder_boundary},
	{"Should calculate safe presence requirements", should_calculate_safe_presence_requirements},
	{"Should update duplicate search presence", should_update_duplicate_search_presence},
	{"Should read a folder's copies back as itself", should_read_a_folders_copies_back_as_itself},
	{"Should next date search", should_next_date_search},
	{"Should parse selector", should_parse_selector},
	{"Should detect folder browse", should_detect_folder_browse},
	{"Should read a favourite without the file system", should_read_a_favourite_without_the_file_system},
	{"Should star a favourite search in view", should_star_a_favourite_search_in_view},
	{"Should select files", should_select_files},
	{"Should preserve query when toggling recursive selectors",
     should_preserve_query_when_toggling_recursive_selectors},
	{"Should parent", should_parent},
	{"Should broaden one narrowing at a time", should_broaden_one_narrowing_at_a_time},
	{"Should escape", should_escape},
	{"Should select remote items", should_select_remote_items},

	/* Search matching */
	{"Should match terms", should_match_terms},
	{"Should search a year and a month's number as that month", should_search_a_year_and_a_month_number_as_that_month},
	{"Should match unbalanced groups", should_match_unbalanced_groups},
	{"Should ignore unknown property scopes", should_ignore_unknown_property_scopes},
	{"Should record a scope it does not know", should_record_a_scope_it_does_not_know},
	{"Should name no search scope by one letter", should_name_no_search_scope_by_one_letter},
	{"Should search the folder a search names outside the collection",
     should_search_the_folder_a_search_names_outside_the_collection},
	{"Should match parsed property values", should_match_parsed_property_values},
	{"Should search Boolean presence terms", should_search_boolean_presence_terms},
	{"Should match related", should_match_related},
	{"Should not treat anchored perceptual group as pairwise duplicate",
     should_not_treat_anchored_perceptual_group_as_pairwise_duplicate},
	{"Should use only exact groups for related duplicate shortcut",
     should_use_only_exact_groups_for_related_duplicate_shortcut},
	{"Should clear exact duplicate shortcut outside collection",
     should_clear_exact_duplicate_shortcut_outside_collection},
	{"Should list an item once", should_list_an_item_once},
	{"Should match related from text", should_match_related_from_text},
	{"Should bound related results by closeness", should_bound_related_results_by_closeness},
	{"Should break related ties on path", should_break_related_ties_on_path},
	{"Should group related results by axis", should_group_related_results_by_axis},
	{"Should match related by album", should_match_related_by_album},
	{"Should match related by series", should_match_related_by_series},
	{"Should match related by film", should_match_related_by_film},
	{"Should match related by capture time", should_match_related_by_capture_time},
	{"Should match related by capture place", should_match_related_by_capture_place},
	{"Should report the strongest related axis", should_report_the_strongest_related_axis},
	{"Should find a day and month in every year with On this day",
     should_find_a_day_and_month_in_every_year_with_on_this_day},
	{"Should relate the same day in other years as On this day",
     should_relate_the_same_day_in_other_years_as_on_this_day},
	{"Should match volume label", should_match_volume_label},
	{"Should match multi-value genre", should_match_multi_value_genre},
	{"Should match quoted terms", should_match_quoted_terms},
	{"Should preserve and auto-quote search input", should_preserve_and_auto_quote_search_input},
	{"Should preserve unavailable path scopes", should_preserve_unavailable_path_scopes},
	{"Should classify search scope", should_classify_search_scope},
	{"Should format search predictions", should_format_search_predictions},
	{"Should not match folder against without:tag", should_not_match_folder_without},
	{"Should group search terms", should_group_search_terms},
	{"Should read a query back as it was asked", should_read_a_query_back_as_it_was_asked},
	{"Should not call a cancelled query complete", should_not_call_a_cancelled_query_complete},
	{"Should parse file size terms", should_parse_file_size_terms},
	{"Should search Cyrillic text", should_search_cyrillic_text},
	{"Should negate search terms", should_negate_search_terms},
	{"Should negate text search", should_negate_text_search},
	{"Should combine positive and negative terms", should_combine_positive_and_negative_terms},
	{"Should negate rating search", should_negate_rating_search},
	{"Should evaluate folder wildcards inside Boolean search", should_evaluate_folder_wildcards_inside_boolean_search},
	{"Should leave out a folder a minus names", should_leave_out_a_folder_a_minus_names},
	{"Should search with a folder left out", should_search_with_a_folder_left_out},
	{"Should find with a wildcard what its word finds", should_find_with_a_wildcard_what_its_word_finds},
	{"Should find an occasion in every year", should_find_an_occasion_in_every_year},
	{"Should work out Easter for each year", should_work_out_easter_for_each_year},
	{"Should name occasions in the interface language", should_name_occasions_in_the_interface_language},
	{"Should exclude dot folders with wildcard", should_exclude_dot_folders_with_wildcard},
	{"Should exclude specific folder name", should_exclude_specific_folder_name},
	{"Should parse -.dtrash exclude by name", should_parse_exclude_dot_folder_by_name},
	{"Should parse -.* exclude wildcard", should_parse_exclude_dot_wildcard},
	{"Should search Korean tags", should_search_korean_tags},
	{"Should search Korean description", should_search_korean_description},
	{"Should match Korean NFC and NFD", should_match_korean_nfc_nfd},
	{"Should handle emoji tags", should_handle_emoji_tags},
	{"Should distinguish with/without scope", should_distinguish_with_without_scope},
	{"Should carry modifiers through with and without", should_carry_modifiers_through_with_and_without},
	{"Should answer every offered with scope", should_answer_every_offered_with_scope},
	{"Should read back a media type term", should_read_back_a_media_type_term},
	{"Should match how a picture is coded", should_match_how_a_picture_is_coded},
	{"Should match what a disk holds", should_match_what_a_disk_holds},
	{"Should match the people a picture names", should_match_the_people_a_picture_names},
	{"Should read back how a person term finds a name", should_read_back_how_a_person_term_finds_a_name},
	{"Should complete on every word", should_complete_on_every_word},
	{"Should highlight the actual auto complete match text", should_highlight_the_actual_auto_complete_match_text},
	{"Should measure search highlights as text bytes", should_measure_search_highlights_as_text_bytes},

	/* Date match rows */
	{"Should match date 2012-09-14 on 2012-09-14", should_match_date_0},
	{"Should match date 2012 on 2012-01-14", should_match_date_1},
	{"Should match date 2012|2013 on 2012-01-14", should_match_date_2},
	{"Should match date (April or June) (2013 or 2015) on 2013-04-22", should_match_date_3},
	{"Should match date (April or June) (2013 or 2015) on 2015-06-07", should_match_date_4},
	{"Should match date age:4 on 1999-12-30", should_match_date_5},
	{"Should match date august on 2019-08-03", should_match_date_6},
	{"Should match date original:august on 2019-08-03", should_match_date_7},
	{"Should match date taken:august on 2019-08-03", should_match_date_8},

	/* Search format round-trip */
	{"Should format with: duration", should_format_0},
	{"Should format app_data_folder", should_format_1},
	{"Should format app_data_folder *.jpg", should_format_2},
	{"Should format without: tag", should_format_3},
	{"Should format without: place with: latitude", should_format_4},
	{"Should format 2000", should_format_5},
	{"Should format 2000-may", should_format_6},
	{"Should format 1972-may-25", should_format_7},
	{"Should format may-25", should_format_8},
	{"Should format 2005-may", should_format_9},
	{"Should format #Alfie", should_format_10},
	{"Should format duration: 0:33", should_format_11},
	{"Should format \"!-\"", should_format_12},
	{"Should format -#Alfie", should_format_13},
	{"Should format #Alfie #Jana", should_format_14},
	{"Should format #Alfie -#Jana", should_format_15},
	{"Should format #\"tag with space\" -#\"space tag\"", should_format_16},
	{"Should format Alfie Jana", should_format_17},
	{"Should format age:7", should_format_18},
	{"Should format modified:7", should_format_19},
	{"Should format created:7", should_format_20},
	{"Should format original:7", should_format_21},
	{"Should format original:2019-may", should_format_22},
	{"Should format original:May", should_format_23},
	{"Should format created:May", should_format_24},
	{"Should format modified:May", should_format_25},
	{"Should format duration: 0:33 (fuzzy)", should_format_26},
	{"Should format loc:-30.515,151.665,5km", should_format_27},
	{"Should format loc:51.5142,-0.0985,2km", should_format_28},
	{"Should format ext:jpg", should_format_29},
	{"Should format #Alfie -app_data_folder", should_format_30},
	{"Should format \"new year\"", should_format_31},

	/* Search parse round-trip */
	{"Should parse 2014 2015", should_parse_0},
	{"Should parse 2014 @photo", should_parse_1},
	{"Should parse 2014 -@video", should_parse_2},
	{"Should parse 2014 @audio", should_parse_3},
	{"Should parse 2014 or 2015", should_parse_4},
	{"Should parse Jana Alfie", should_parse_5},
	{"Should parse Jana or Alfie", should_parse_6},
	{"Should parse Jana -Alfie", should_parse_7},
	{"Should parse genre: Rock -artist: \"Counting Crows\"", should_parse_8},
	{"Should parse Created:7", should_parse_9},
	{"Should parse Modified:7", should_parse_10},
	{"Should parse (2014 or 2015) (May or June)", should_parse_11},
	{"Should parse Bertie or ((Jana or Alfie) or Amalka)", should_parse_12},
	{"Should parse (2013 or 2014 or 2015) (May or June or July)", should_parse_13},
	{"Should parse Rating:5", should_parse_14},
	{"Should parse dec-25", should_parse_15},
	{"Should parse 2020-aug-16", should_parse_16},
	{"Should parse 2020-aug", should_parse_17},
	{"Should parse modified:2020-aug", should_parse_18},
	{"Should parse modified:2020-aug-16", should_parse_19},
	{"Should parse modified:aug-16", should_parse_20},
	{"Should parse original:christmas", should_parse_21},
	{"Should parse original:\"new year\"", should_parse_22},
	{"Should parse -original:easter", should_parse_23},
	{"Should parse taken:V\xC3\xA1noce", should_parse_24},
	{"Should parse modified:christmas original:2019", should_parse_25},
	{"Should parse @duplicates", should_parse_26},
	{"Should parse @remote", should_parse_27},
	{"Should parse @panorama", should_parse_28},
	{"Should parse @pano", should_parse_29},
	{"Should parse @movie", should_parse_30},
	{"Should parse @films", should_parse_31},
	{"Should parse @episode", should_parse_32},
	{"Should parse @tv", should_parse_33},
	{"Should parse @inprogress", should_parse_34},
	{"Should parse @watching", should_parse_35},
	{"Should parse @raw", should_parse_36},
	{"Should parse -@hdr", should_parse_37},
	{"Should parse @animated", should_parse_38},
	{"Should parse @alpha", should_parse_39},
	{"Should parse @vertical", should_parse_40},
	{"Should parse @landscape @square", should_parse_41},
	{"Should parse @panoramic", should_parse_42},
	{"Should parse @slowmotion", should_parse_43},
	{"Should parse @c64", should_parse_44},
	{"Should parse @hdrr", should_parse_45},
	{"Should parse fps:30", should_parse_46},
	{"Should round trip numeric GPS properties", should_roundtrip_numeric_gps_properties},
	{"Should parse bits:10", should_parse_47},
	{"Should parse hdr:hlg", should_parse_48},
	{"Should parse colour:\"Display P3\"", should_parse_49},
	{"Should parse contents:A1", should_parse_50},
	{"Should parse loc:-30.515+151.66+5", should_parse_51},
	{"Should parse loc:\"Boulder City\"", should_parse_52},
	{"Should parse place:London", should_parse_53},
	{"Should parse state:Nevada", should_parse_54},
	{"Should parse country:\"United Kingdom\"", should_parse_55},
	{"Should parse city:London", should_parse_56},
	{"Should parse countries:France", should_parse_57},
	{"Should parse near:London", should_parse_58},
	{"Should parse loc:\"London, 10km\"", should_parse_59},
	{"Should parse loc: 'London UK 5km'", should_parse_60},
	{"Should parse loc: London UK 5km", should_parse_61},
	{"Should parse loc: London, UK, 5km", should_parse_62},
	{"Should parse loc: London UK tag:travel", should_parse_63},
	{"Should parse loc: London, Ontario, 5km", should_parse_64},
	{"Should parse loc: London sunset", should_parse_65},
	{"Should parse place:\"London, 2.5km\"", should_parse_66},
	{"Should parse loc:\"London, 500m\"", should_parse_67},
	{"Should parse with:location", should_parse_68},
	{"Should parse without:location", should_parse_69},
	{"Should parse area:Brisbane", should_parse_70},
	{"Should parse size:1mb", should_parse_71},
	{"Should parse > size:1mb", should_parse_72},
	{"Should parse ext:jpg", should_parse_73},
	{"Should parse volume:Backup", should_parse_74},
	{"Should parse with:tag", should_parse_75},
	{"Should parse without:tag", should_parse_76},
	{"Should parse c:\\windows", should_parse_77},
	{"Should parse c:\\windows with:tag", should_parse_78},
	{"Should parse c:\\windows without:tag", should_parse_79},
	{"Should parse @ photo", should_parse_80},
	{"Should parse # key1", should_parse_81},
	{"Should parse # \"tag with space\"", should_parse_82},
	{"Should parse #'tag with space'", should_parse_83},

	/* Search execution */
	{"Should search 2012-09-14", should_search_0},
	{"Should search Created:2012-09-14", should_search_1},
	{"Should search 2010-05-25", should_search_2},
	{"Should search 2010-5-25", should_search_3},
	{"Should search Created:2010-05-25", should_search_4},
	{"Should search 2009-11-15", should_search_5},
	{"Should search @video", should_search_6},
	{"Should search @audio", should_search_7},
	{"Should search @commodore", should_search_8},
	{"Should search @c64", should_search_9},
	{"Should search presents", should_search_10},
	{"Should search contents:A1", should_search_11},
	{"Should search system:\"Commodore 64\"", should_search_12},
	{"Should search @animated", should_search_13},
	{"Should search @raw", should_search_14},
	{"Should search fps:15", should_search_15},
	{"Should search fps:23.98", should_search_16},
	{"Should search @slowmo", should_search_17},
	{"Should search @transparent", should_search_18},
	{"Should search @square", should_search_19},
	{"Should search bits:10", should_search_20},
	{"Should search @hdr", should_search_21},
	{"Should search @archive", should_search_22},
	{"Should search @photo", should_search_23},
	{"Should search @ photo", should_search_24},
	{"Should search @   photo", should_search_25},
	{"Should search key1", should_search_26},
	{"Should search Tag:key1", should_search_27},
	{"Should search Tag :key1", should_search_28},
	{"Should search Tag: key1", should_search_29},
	{"Should search #key1", should_search_30},
	{"Should search # key1", should_search_31},
	{"Should search Tag:dog Tag:london", should_search_32},
	{"Should search not_exist", should_search_33},
	{"Should search Tag:not_exist", should_search_34},
	{"Should search #ke*", should_search_35},
	{"Should search ke*", should_search_36},
	{"Should search Megapixels:1.6 dog", should_search_37},
	{"Should search Megapixels:1.6", should_search_38},
	{"Should search (< Megapixels:1.0 > Megapixels:0.5)", should_search_39},
	{"Should search Megapixels:2", should_search_40},
	{"Should search pixels:2", should_search_41},
	{"Should search > pixels:1", should_search_42},
	{"Should search >pixels:1", should_search_43},
	{"Should search >pixels :1", should_search_44},
	{"Should search >pixels: 1", should_search_45},
	{"Should search > pixels : 1", should_search_46},
	{"Should search 2mp", should_search_47},
	{"Should search 6000x4000", should_search_48},
	{"Should search Aperture:f/5", should_search_49},
	{"Should search f/3.5", should_search_50},
	{"Should search f/1.8", should_search_51},
	{"Should search f/4.0", should_search_52},
	{"Should search f/6.3", should_search_53},
	{"Should search with:Exposure @photo", should_search_54},
	{"Should search with: Exposure @ photo", should_search_55},
	{"Should search without:Exposure @photo", should_search_56},
	{"Should search without:Exposure", should_search_57},
	{"Should search with:Exposure", should_search_58},
	{"Should search with: Exposure", should_search_59},
	{"Should search ExposureTime:1/20s", should_search_60},
	{"Should search ExposureTime: 1/20s", should_search_61},
	{"Should search 1/20s", should_search_62},
	{"Should search 1/100s", should_search_63},
	{"Should search 1/1000s", should_search_64},
	{"Should search iso400 @photo", should_search_65},
	{"Should search iso:400 @photo", should_search_66},
	{"Should search iso: 400 @photo", should_search_67},
	{"Should search iso : 400 @photo", should_search_68},
	{"Should search >= iso:400 @photo", should_search_69},
	{"Should search 1:26", should_search_70},
	{"Should search 0:10", should_search_71},
	{"Should search 7:77", should_search_72},
	{"Should search 10:00", should_search_73},
	{"Should search size:0.3mb", should_search_74},
	{"Should search size:14kb", should_search_75},
	{"Should search size:5.1mb", should_search_76},
	{"Should search >size:1mb", should_search_77},
	{"Should search dog london", should_search_78},
	{"Should search prague", should_search_79},
	{"Should search loc:prague", should_search_80},
	{"Should search ipad", should_search_81},
	{"Should search 48kHz", should_search_82},
	{"Should search 44.1kHz", should_search_83},
	{"Should search dog or london", should_search_84},
	{"Should search Rock", should_search_85},
	{"Should search canon @photo", should_search_86},
	{"Should search nikon d100", should_search_87},
	{"Should search ext:cr2", should_search_88},
	{"Should search ext:.cr2", should_search_89},
	{"Should search sony", should_search_90},
	{"Should search \"sony\"", should_search_91},
	{"Should search sony*", should_search_92},
	{"Should search *sony*", should_search_93},
	{"Should search screws", should_search_94},
	{"Should search \"screws\"", should_search_95},
	{"Should search screws*", should_search_96},
	{"Should search *screws*", should_search_97},
	{"Should search london", should_search_98},
	{"Should search \"london\"", should_search_99},
	{"Should search london*", should_search_100},
	{"Should search *london*", should_search_101},
	{"Should search d64", should_search_102},
	{"Should search ace -retro", should_search_103},
	{"Should search jpg", should_search_104},
	{"Should search -jpg", should_search_105},
	{"Should search -ext:jpg", should_search_106},

	{"Should pack a search and read all of it back", should_pack_searches},

	/* Prediction and completion */
	{"Should accelerate substring prediction", should_accelerate_substring_prediction},
	{"Should predict search completions", should_predict_search_completions},
};

const dd_test_suite df_test_search_suite = {
	"search",
	search_cases,
	sizeof search_cases / sizeof search_cases[0],
};
