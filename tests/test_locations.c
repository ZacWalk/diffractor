// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for places and location search (model_location*) -- the gazetteer, place naming,
// distance, map-driven queries, visits and the timeline, and the groups Places from nearby photos
// offers. Owning document: docs/locations.md.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#include "app_settings.h"
#include "app_version.h"
#include "files.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "model_dates.h"
#include "model_explore.h"
#include "model_faces.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_index_summary.h"
#include "model_items.h"
#include "model_location.h"
#include "model_locations.h"
#include "model_property.h"
#include "model_search.h"
#include "model_search_index.h"
#include "model_tile_cache.h"
#include "model_visits.h"
#include "render_globe.h"
#include "ui_globe.h"
#include "ui_map_common.h"
#include "util_interfaces.h"

#include <math.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

/* ---- Local helpers ------------------------------------------------------------------------------------------- */

static bool starts_with_ci(dd_string text, dd_string prefix)
{
	return text.len >= prefix.len && df_text_ieq(dd_string_make(text.p, prefix.len), prefix);
}

static int64_t make_sys_date(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second)
{
	txt_day d;
	d.year = year;
	d.month = month;
	d.day = day;
	d.hour = hour;
	d.minute = minute;
	d.second = second;
	return (int64_t)txt_date_from_day(d).intervals;
}

static uint32_t sys_days_from_ymd(int32_t year, int32_t month, int32_t day)
{
	txt_day d;
	memset(&d, 0, sizeof d);
	d.year = year;
	d.month = month;
	d.day = day;
	return txt_date_to_days(txt_date_from_day(d));
}

static uint32_t utc_now_days(void)
{
	const txt_date now = {(uint64_t)sys_utc_now()};
	return txt_date_to_days(now);
}

static void test_overview_release_fn(df_shared* s)
{
	df_overview* o = (df_overview*)(void*)s;
	df_array_free(&o->people);
	df_array_free(&o->picture_people);
	df_array_free(&o->people_in_pictures);
}

static df_overview* make_test_overview(void)
{
	df_overview* o = (df_overview*)df_shared_alloc(sizeof(df_overview), DF_SHARED_FACE_OVERVIEW,
	                                               test_overview_release_fn);
	if (o != NULL)
	{
		df_array_init(&o->people, sizeof(df_face_person));
		df_array_init(&o->picture_people, sizeof(df_picture_people_entry));
		df_array_init(&o->people_in_pictures, sizeof(df_picture_person));
	}
	return o;
}

static void test_overview_add_person(df_overview* o, uint32_t id, dd_string name)
{
	df_face_person* p = (df_face_person*)df_array_push(&o->people);
	if (p != NULL)
	{
		memset(p, 0, sizeof *p);
		p->id = id;
		p->name = df_intern(name);
	}
}

/* ---- Sidebar map grouping ------------------------------------------------------------------------------------ */

static void should_group_sidebar_map_by_place(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_histograms* histograms = df_index_histograms_make();
	if (!df_expect_bool_eq(t, true, histograms != NULL, "histograms allocated", __FILE__, __LINE__))
	{
		df_location_cache_free(&locations);
		return;
	}

	for (int i = 0; i < 2; ++i)
	{
		df_index_file file;
		memset(&file, 0, sizeof file);
		file.ft = df_files_file_type_from_name(df_cs("test.jpg"));
		file.has_metadata = true;
		file.metadata = df_item_metadata_empty();
		file.metadata.coordinate = df_gps_make(50.08806, 14.42083);
		file.metadata.location_place = df_interned_of(df_cs("Prague"));
		file.metadata.location_state = df_interned_of(df_cs("Prague"));
		file.metadata.location_country = df_interned_of(df_cs("Czechia"));
		df_index_histograms_record(histograms, &locations, &file, df_cs("c:\\test.jpg"));
	}

	const ld_point map_loc = df_location_heat_map_calc_loc(df_gps_make(50.08806, 14.42083));
	const uint32_t heat = histograms->locations.coordinates[map_loc.y * DF_HEAT_MAP_WIDTH + map_loc.x];
	df_expect_u32_eq(t, 2u, heat, "map heat accumulates repeated coordinates", __FILE__, __LINE__);
	if (df_expect_size_eq(t, 1u, histograms->location_groups.count, "one place group", __FILE__, __LINE__))
	{
		const df_location_group_entry* entry = (const df_location_group_entry*)df_array_at(&histograms->location_groups,
		                                                                                   0);
		df_expect_u32_eq(t, 2u, entry->group.count, "place group count", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, entry->group.country.len > 0, "place group country", __FILE__, __LINE__);
		const df_gps centroid = df_gps_make(entry->group.latitude_sum / (double)entry->group.count,
		                                    entry->group.longitude_sum / (double)entry->group.count);
		df_expect_bool_eq(t, true, df_gps_distance_km(centroid, df_gps_make(50.08806, 14.42083)) < 0.01,
		                  "place group uses photo centroid", __FILE__, __LINE__);
	}

	const char* const places[] = {"Athens", "Berlin", "Dublin", "Helsinki", "Lisbon",
	                              "London", "Madrid", "Paris",  "Rome",     "Vienna"};
	const size_t count = sizeof places / sizeof places[0];
	for (size_t i = 0; i < count; ++i)
	{
		df_index_file file = {.ft = df_files_file_type_from_name(df_cs("test.jpg")), .has_metadata = true};
		file.metadata = df_item_metadata_empty();
		file.metadata.coordinate = df_gps_make(45.0, (double)i + 10.0);
		file.metadata.location_place = df_interned_of(df_cs(places[i]));
		df_index_histograms_record(histograms, &locations, &file, df_cs("c:\\test.jpg"));
	}
	if (df_expect_size_eq(t, count + 1u, histograms->location_groups.count, "distinct places survive growth", __FILE__,
	                      __LINE__))
	{
		for (size_t i = 0; i < count; ++i)
		{
			const df_location_group_entry* entry = df_array_at(&histograms->location_groups, i + 1);
			df_expect_text_ieq(t, df_cs(places[i]), entry->group.name, "place name after growth", __FILE__, __LINE__);
			DD_EXPECT(t, entry->group.longitude_sum == (double)i + 10.0);
		}
	}

	df_index_histograms_release(histograms);
	df_location_cache_free(&locations);
}

/* ---- Map tiles (OpenStreetMap tile usage policy compliance) -------------------------------------------------- */

static void should_build_tile_user_agent(dd_test* t)
{
	/* The OSM tile usage policy requires a User-Agent that names the app + version
	   and provides a contact URL; a generic/library-default agent is blocked. */
	uint8_t ua_buf[128];
	const dd_string ua = df_tile_user_agent(dd_slice_of(ua_buf, sizeof ua_buf));
	const dd_string ver = df_app_version_text();

	char exp_buf[128];
	const int n = snprintf(exp_buf, sizeof exp_buf, "Diffractor/%.*s (+https://diffractor.com)", (int)ver.len,
	                       ver.p != NULL ? (const char*)ver.p : "");
	const dd_string expected = n > 0 ? dd_string_make((const uint8_t*)exp_buf, (size_t)n) : df_string_empty();

	df_expect_text_ieq(t, expected, ua, "tile user agent: stable product, version and contact url", __FILE__, __LINE__);

	bool has_invalid = false;
	for (size_t i = 0; i < ua.len; ++i)
	{
		if (ua.p[i] == '\r' || ua.p[i] == '\n' || ua.p[i] == '\t')
		{
			has_invalid = true;
			break;
		}
	}
	df_expect_bool_eq(t, false, has_invalid, "tile user agent: contains no invalid header characters", __FILE__,
	                  __LINE__);
}

static void should_pack_tile_database_keys(dd_test* t)
{
	/* Zoom caps at 18, so x and y stay below 2^20 and the whole address fits a positive int64 -
	   which is what lets the store key its rows on the rowid. */
	df_expect_bool_eq(t, true, df_map_tile_db_key(0, 0, 0) == 0, "tile key: origin", __FILE__, __LINE__);

	const int32_t widest = (int32_t)(UINT32_C(1) << DF_MAP_MAX_ZOOM);
	df_expect_bool_eq(t, true, df_map_tile_db_key(DF_MAP_MAX_ZOOM, widest - 1, widest - 1) > 0,
	                  "tile key: widest address stays positive", __FILE__, __LINE__);

	df_hash seen;
	df_hash_init(&seen);

	for (int32_t z = DF_MAP_MIN_ZOOM; z <= DF_MAP_MAX_ZOOM; ++z)
	{
		const int32_t span = (int32_t)(UINT32_C(1) << (uint32_t)z);
		const int32_t xs[4] = {0, 1, span / 2, span - 1};
		const int32_t ys[4] = {0, 1, span / 2, span - 1};

		for (int xi = 0; xi < 4; ++xi)
		{
			for (int yi = 0; yi < 4; ++yi)
			{
				const uint64_t key = (uint64_t)df_map_tile_db_key(z, xs[xi], ys[yi]) + 1u;
				const bool duplicate = df_hash_get(&seen, key, NULL);
				df_expect_bool_eq(t, false, duplicate, "tile key: address is unique", __FILE__, __LINE__);
				(void)df_hash_put(&seen, key, 1u);
			}
		}
	}

	df_hash_free(&seen);
}

static int64_t tile_days_ago(uint32_t days)
{
	return sys_utc_now() - (int64_t)days * (int64_t)TXT_DATE_INTERVALS_PER_DAY;
}

static void should_cache_tiles_in_a_database(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		char saved_path_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_tile_cache_db db;
	df_tile_cache_db_init(&db);
	const dd_string path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(fixture_scratch->path_buf,
	                                                                         sizeof fixture_scratch->path_buf));
	df_tile_cache_db_open(&db, path);

	if (!df_expect_bool_eq(t, true, df_tile_cache_db_is_open(&db), "tile cache: database opened", __FILE__, __LINE__))
	{
		df_tile_cache_db_close(&db);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	const int64_t key = df_map_tile_db_key(3, 1, 2);
	const df_bytes* absent = df_tile_cache_db_load(&db, key);
	df_expect_bool_eq(t, true, absent == NULL, "tile cache: load absent returns empty", __FILE__, __LINE__);
	df_bytes_release(absent);

	const uint8_t bytes[] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 1, 2, 3, 4};
	df_tile_cache_db_store(&db, key, dd_view_u8_make(bytes, sizeof bytes));
	df_tile_cache_db_flush(&db);

	const df_bytes* loaded = df_tile_cache_db_load(&db, key);
	if (df_expect_bool_eq(t, true, loaded != NULL, "tile cache: loaded non-null", __FILE__, __LINE__))
	{
		df_expect_size_eq(t, sizeof bytes, loaded->len, "tile cache: size round-trips", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  loaded->len == sizeof bytes && memcmp(df_bytes_view(loaded).p, bytes, sizeof bytes) == 0,
		                  "tile cache: bytes round-trip", __FILE__, __LINE__);
		df_bytes_release(loaded);
	}
	df_expect_i64_eq(t, 1, df_tile_cache_db_count(&db), "tile cache: one row stored", __FILE__, __LINE__);

	const dd_string saved_path = df_text_copy(dd_slice_of(fixture_scratch->saved_path_buf,
	                                                      sizeof fixture_scratch->saved_path_buf),
	                                          df_tile_cache_db_path(&db));
	df_tile_cache_db_close(&db);

	/* A fresh connection over the same file still finds it (persists between sessions). */
	df_tile_cache_db reopened;
	df_tile_cache_db_init(&reopened);
	df_tile_cache_db_open(&reopened, saved_path);
	const df_bytes* reloaded = df_tile_cache_db_load(&reopened, key);
	df_expect_bool_eq(t, true,
	                  reloaded != NULL && reloaded->len == sizeof bytes &&
	                      memcmp(df_bytes_view(reloaded).p, bytes, sizeof bytes) == 0,
	                  "tile cache: persists across sessions", __FILE__, __LINE__);
	df_bytes_release(reloaded);
	df_tile_cache_db_close(&reopened);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_prune_unused_tiles(dd_test* t)
{
	df_tile_cache_db db;
	df_tile_cache_db_init(&db);
	uint8_t path_buf[DF_PATH_CAP];
	df_tile_cache_db_open(&db, df_test_temps_next_path(df_cs(".db"), dd_slice_of(path_buf, sizeof path_buf)));

	const uint8_t bytes[] = {1, 2, 3, 4};
	const int64_t long_ago = tile_days_ago(60);

	for (int32_t i = 0; i < 3; ++i)
	{
		df_tile_cache_db_store_at(&db, df_map_tile_db_key(5, i, i), dd_view_u8_make(bytes, sizeof bytes), long_ago);
	}

	df_tile_cache_db_flush(&db);
	df_expect_i64_eq(t, 3, df_tile_cache_db_count(&db), "tile cache: stored before prune", __FILE__, __LINE__);

	df_tile_cache_db_prune_limits(&db, 30, DF_TILE_CACHE_MAX_BYTES);
	df_expect_i64_eq(t, 0, df_tile_cache_db_count(&db),
	                 "tile cache: tiles unused for longer than the window are dropped", __FILE__, __LINE__);

	df_tile_cache_db_close(&db);
}

static void should_bound_tile_cache_by_size(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t bytes[8192];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_tile_cache_db db;
	df_tile_cache_db_init(&db);
	df_tile_cache_db_open(&db, df_test_temps_next_path(df_cs(".db"), dd_slice_of(fixture_scratch->path_buf,
	                                                                             sizeof fixture_scratch->path_buf)));

	memset(fixture_scratch->bytes, 0x5a, sizeof fixture_scratch->bytes);
	const int64_t long_ago = tile_days_ago(60);

	for (int32_t i = 0; i < 8; ++i)
	{
		df_tile_cache_db_store_at(&db, df_map_tile_db_key(6, i, i),
		                          dd_view_u8_make(fixture_scratch->bytes, sizeof fixture_scratch->bytes), long_ago);
	}

	df_tile_cache_db_flush(&db);
	df_expect_i64_eq(t, 8, df_tile_cache_db_count(&db), "tile cache: stored before prune", __FILE__, __LINE__);

	/* A window wide enough that the age pass matches nothing, so only the size pass can evict. */
	df_tile_cache_db_prune_limits(&db, 365, 1);
	df_expect_i64_eq(t, 0, df_tile_cache_db_count(&db), "tile cache: size cap evicts least recently used", __FILE__,
	                 __LINE__);

	df_tile_cache_db_close(&db);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_budget_expired_tile_pruning(dd_test* t)
{
	df_tile_cache_db db;
	df_tile_cache_db_init(&db);
	uint8_t path_buf[DF_PATH_CAP];
	df_tile_cache_db_open(&db, df_test_temps_next_path(df_cs(".db"), dd_slice_of(path_buf, sizeof path_buf)));

	const uint8_t bytes[] = {1, 2, 3, 4};
	const int64_t long_ago = tile_days_ago(60);
	const int64_t recent = tile_days_ago(1);

	for (int32_t i = 0; i < 4100; ++i)
	{
		df_tile_cache_db_store_at(&db, df_map_tile_db_key(8, i, i), dd_view_u8_make(bytes, sizeof bytes), long_ago);
	}

	for (int32_t i = 0; i < 3; ++i)
	{
		df_tile_cache_db_store_at(&db, df_map_tile_db_key(9, i, i), dd_view_u8_make(bytes, sizeof bytes), recent);
	}

	df_expect_i64_eq(t, 4103, df_tile_cache_db_count(&db), "tile cache: stored before prune", __FILE__, __LINE__);

	df_tile_cache_db_prune_limits(&db, 30, DF_TILE_CACHE_MAX_BYTES);
	df_expect_i64_eq(t, 7, df_tile_cache_db_count(&db), "tile cache: one maintenance pass removes only its row budget",
	                 __FILE__, __LINE__);

	df_tile_cache_db_prune_limits(&db, 30, DF_TILE_CACHE_MAX_BYTES);
	df_expect_i64_eq(t, 3, df_tile_cache_db_count(&db), "tile cache: a later pass finishes expired cleanup", __FILE__,
	                 __LINE__);

	df_tile_cache_db_close(&db);
}

static void should_classify_tile_cache_open_failures_before_replacement(dd_test* t)
{
	df_expect_bool_eq(t, false, df_tile_cache_failure_allows_replacement(SQLITE_BUSY),
	                  "tile cache: busy is environmental, not replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_tile_cache_failure_allows_replacement(SQLITE_LOCKED),
	                  "tile cache: locked is environmental, not replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_tile_cache_failure_allows_replacement(SQLITE_IOERR),
	                  "tile cache: I/O is environmental, not replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tile_cache_failure_allows_replacement(SQLITE_ERROR),
	                  "tile cache: incompatible schema is replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tile_cache_failure_allows_replacement(SQLITE_CORRUPT),
	                  "tile cache: corrupt bytes are replaceable", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tile_cache_failure_allows_replacement(SQLITE_NOTADB),
	                  "tile cache: non-database bytes are replaceable", __FILE__, __LINE__);
}

static void should_keep_tile_transaction_bookkeeping_after_commit_failure(dd_test* t)
{
	df_tile_cache_db db;
	df_tile_cache_db_init(&db);
	uint8_t path_buf[DF_PATH_CAP];
	df_tile_cache_db_open(&db, df_test_temps_next_path(df_cs(".db"), dd_slice_of(path_buf, sizeof path_buf)));

	const uint8_t bytes[] = {1, 2, 3, 4};
	for (uint32_t i = 0; i < DF_TILE_CACHE_PRUNE_WRITE_INTERVAL; ++i)
	{
		df_tile_cache_db_store(&db, df_map_tile_db_key(10, (int32_t)i, (int32_t)i),
		                       dd_view_u8_make(bytes, sizeof bytes));
	}

	df_tile_cache_fail_next_commit();
	df_tile_cache_db_flush(&db);

	df_expect_bool_eq(t, false, df_tile_cache_wrapper_transaction_active(&db),
	                  "tile cache: wrapper state is not left inside a transaction", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_tile_cache_sqlite_transaction_active(&db),
	                  "tile cache: SQLite state agrees after failed commit recovery", __FILE__, __LINE__);
	df_expect_u32_eq(t, DF_TILE_CACHE_PRUNE_WRITE_INTERVAL, df_tile_cache_writes_since_prune(&db),
	                 "tile cache: prune is not run after persistence failed", __FILE__, __LINE__);
	df_expect_i64_eq(t, 0, df_tile_cache_db_count(&db), "tile cache: rolled back rows are not reported as stored",
	                 __FILE__, __LINE__);

	const int64_t key = df_map_tile_db_key(11, 1, 1);
	df_tile_cache_db_store(&db, key, dd_view_u8_make(bytes, sizeof bytes));
	df_tile_cache_db_flush(&db);
	const df_bytes* loaded = df_tile_cache_db_load(&db, key);
	df_expect_bool_eq(t, true,
	                  loaded != NULL && loaded->len == sizeof bytes &&
	                      memcmp(df_bytes_view(loaded).p, bytes, sizeof bytes) == 0,
	                  "tile cache: subsequent writes persist after the fault clears", __FILE__, __LINE__);
	df_bytes_release(loaded);

	df_tile_cache_db_close(&db);
}

static void should_keep_tiles_inside_the_retention_window(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t bytes[8192];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	/* The OSM tile usage policy asks clients to keep what they download for at least a week, so a
	   prune that has run out of anything older must give up rather than evict a fresh tile. */
	df_tile_cache_db db;
	df_tile_cache_db_init(&db);
	df_tile_cache_db_open(&db, df_test_temps_next_path(df_cs(".db"), dd_slice_of(fixture_scratch->path_buf,
	                                                                             sizeof fixture_scratch->path_buf)));

	memset(fixture_scratch->bytes, 0x5a, sizeof fixture_scratch->bytes);

	for (int32_t i = 0; i < 4; ++i)
	{
		df_tile_cache_db_store(&db, df_map_tile_db_key(7, i, i),
		                       dd_view_u8_make(fixture_scratch->bytes, sizeof fixture_scratch->bytes));
	}

	df_tile_cache_db_flush(&db);
	df_tile_cache_db_prune_limits(&db, 0, 1);

	df_expect_i64_eq(t, 4, df_tile_cache_db_count(&db), "tile cache: recently fetched tiles survive any cap", __FILE__,
	                 __LINE__);
	df_expect_u32_eq(t, 0u, df_tile_cache_writes_since_prune(&db),
	                 "tile cache: protected tiles over the cap do not reschedule idle prune passes", __FILE__,
	                 __LINE__);

	df_tile_cache_db_close(&db);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_replace_an_unreadable_tile_cache(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(path_buf, sizeof path_buf));
	uint8_t junk[4096];
	memset(junk, 0x7f, sizeof junk);
	df_test_write_file(path, dd_view_u8_make(junk, sizeof junk));

	df_tile_cache_db db;
	df_tile_cache_db_init(&db);
	df_tile_cache_db_open(&db, path);

	df_expect_bool_eq(t, true, df_tile_cache_db_is_open(&db), "tile cache: a file this build cannot read is replaced",
	                  __FILE__, __LINE__);

	const int64_t key = df_map_tile_db_key(4, 5, 6);
	const uint8_t bytes[] = {9, 8, 7};
	df_tile_cache_db_store(&db, key, dd_view_u8_make(bytes, sizeof bytes));
	df_tile_cache_db_flush(&db);

	const df_bytes* loaded = df_tile_cache_db_load(&db, key);
	df_expect_bool_eq(t, true,
	                  loaded != NULL && loaded->len == sizeof bytes &&
	                      memcmp(df_bytes_view(loaded).p, bytes, sizeof bytes) == 0,
	                  "tile cache: usable after replacement", __FILE__, __LINE__);
	df_bytes_release(loaded);

	df_tile_cache_db_close(&db);
}

static void should_resolve_tile_cache_db_beside_index_db(dd_test* t)
{
	/* The tile database shares the folder the index database (diffractor-cache.db) is opened from. */
	uint8_t db_buf[DF_PATH_CAP];
	const dd_string db_path = df_resolve_tile_cache_db_path(dd_slice_of(db_buf, sizeof db_buf));

	uint8_t base_buf[DF_PATH_CAP];
	dd_string base = df_string_empty();
	(void)df_app_cache_folder(dd_slice_of(base_buf, sizeof base_buf), &base);

	uint8_t expected_buf[DF_PATH_CAP];
	const dd_string expected = df_path_combine(base, df_cs("map-tiles-cache.db"),
	                                           dd_slice_of(expected_buf, sizeof expected_buf));

	df_expect_text_ieq(t, expected, db_path, "tile cache location: database beside index database", __FILE__, __LINE__);

	sys_file_info info;
	df_expect_bool_eq(t, true, sys_path_info(base, &info, NULL) == DD_OK, "tile cache location: base folder exists",
	                  __FILE__, __LINE__);
}

/* ---- Fetching map tiles -------------------------------------------------------------------------------------- */

/* A tile's worth of PNG, as the store keeps it and OpenStreetMap sends it. */
static const df_bytes* make_tile_png(void)
{
	df_image* surface = df_image_create(DD_PIXEL_BGRA8, 256, 256);
	if (surface == NULL)
	{
		return NULL;
	}

	for (int32_t y = 0; y < 256; ++y)
	{
		uint32_t* line = (uint32_t*)(void*)(surface->pixels.pixels + (ptrdiff_t)y * surface->pixels.stride);
		for (int32_t x = 0; x < 256; ++x)
		{
			line[x] = draw_color_to_color32(draw_color_rgba8((uint32_t)x, (uint32_t)y, 128u, 255u));
		}
	}

	df_encoded_image* enc = df_save_png(surface, NULL, NULL, NULL);
	df_image_release(surface);
	if (enc == NULL)
	{
		return NULL;
	}

	const df_bytes* result = df_bytes_make(df_encoded_image_data(enc));
	df_encoded_image_release(enc);
	return result;
}

typedef struct tile_fetch_fixture
{
	df_tile_cache_db db;
	int32_t invalidations;
	df_map_tile_cache cache;
	df_array downloaded; /* df_map_tile_id */
	bool downloads_succeed;
	bool network_was_allowed;
} tile_fetch_fixture;

static void tile_fetch_invalidate_cb(void* ctx)
{
	tile_fetch_fixture* f = (tile_fetch_fixture*)ctx;
	f->invalidations += 1;
}

static const df_bytes* tile_fetch_download_cb(void* ctx, df_map_tile_id coord)
{
	tile_fetch_fixture* f = (tile_fetch_fixture*)ctx;
	df_map_tile_id* slot = (df_map_tile_id*)df_array_push(&f->downloaded);
	if (slot != NULL)
	{
		*slot = coord;
	}
	return f->downloads_succeed ? make_tile_png() : NULL;
}

static void tile_fetch_fixture_init(tile_fetch_fixture* f, bool downloads_succeed)
{
	memset(f, 0, sizeof *f);
	f->downloads_succeed = downloads_succeed;
	f->network_was_allowed = df_network_allowed();
	df_set_network_allowed(true);

	df_array_init(&f->downloaded, sizeof(df_map_tile_id));
	df_tile_cache_db_init(&f->db);
	uint8_t path_buf[DF_PATH_CAP];
	df_tile_cache_db_open(&f->db, df_test_temps_next_path(df_cs(".db"), dd_slice_of(path_buf, sizeof path_buf)));

	df_map_tile_cache_set_test_db(&f->db);
	df_map_tile_cache_init(&f->cache, tile_fetch_invalidate_cb, f, 0);
	df_map_tile_cache_download_with(&f->cache, tile_fetch_download_cb, f);
}

static void tile_fetch_fixture_free(tile_fetch_fixture* f)
{
	df_map_tile_cache_free(&f->cache);
	(void)df_async_drain(10000);
	df_map_tile_cache_set_test_db(NULL);
	df_tile_cache_db_close(&f->db);
	df_array_free(&f->downloaded);
	df_set_network_allowed(f->network_was_allowed);
}

/* After a zoom or a turn, a tile the view has moved away from is not downloaded, wherever it was waiting, and the
   one the view shows is - into the store, and onto the screen. */
static void should_download_only_the_map_tiles_still_shown(dd_test* t)
{
	tile_fetch_fixture f;
	tile_fetch_fixture_init(&f, true);

	const df_map_tile_id a = df_map_tile_id_make(1, 1, 5);
	const df_map_tile_id b = df_map_tile_id_make(2, 1, 5);
	const df_map_tile_id c = df_map_tile_id_make(3, 1, 5);

	const df_map_tile_id initial[3] = {a, b, c};
	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){initial, 3});
	df_expect_size_eq(t, (size_t)DF_MAP_TILE_MAX_DOWNLOADS, df_async_waiting(DF_QUEUE_MAP_TILE),
	                  "tile fetch: no more downloads run at once than the limit", __FILE__, __LINE__);

	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){&c, 1});
	(void)df_async_drain(10000);

	if (df_expect_size_eq(t, 1u, f.downloaded.count, "tile fetch: only the tile still shown is downloaded", __FILE__,
	                      __LINE__))
	{
		const df_map_tile_id* first = (const df_map_tile_id*)df_array_at(&f.downloaded, 0);
		df_expect_bool_eq(t, true, df_map_tile_id_eq(*first, c), "tile fetch: the one the view moved to", __FILE__,
		                  __LINE__);
	}
	const df_image* surf_c = df_map_tile_cache_surface(&f.cache, c);
	df_expect_bool_eq(t, true, surf_c != NULL, "tile fetch: it is decoded", __FILE__, __LINE__);
	df_image_release(surf_c);

	df_expect_i32_eq(t, 1, f.invalidations, "tile fetch: and the view drawn again for it", __FILE__, __LINE__);
	const df_bytes* stored_c = df_tile_cache_db_load(&f.db, df_map_tile_db_key(c.z, c.x, c.y));
	df_expect_bool_eq(t, true, stored_c != NULL && stored_c->len > 0, "tile fetch: the store keeps it", __FILE__,
	                  __LINE__);
	df_bytes_release(stored_c);

	/* Shown again, the tiles let go are fetched again. */
	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){initial, 3});
	(void)df_async_drain(10000);
	df_expect_size_eq(t, 3u, f.downloaded.count, "tile fetch: tiles let go can be asked for again", __FILE__, __LINE__);

	tile_fetch_fixture_free(&f);
}

/* Downloads take the most wanted tile first, as the view last ranked them, and a tile the store holds is decoded by
   a worker of its own rather than waiting for a download to finish. */
static void should_download_the_most_wanted_map_tile_first(dd_test* t)
{
	tile_fetch_fixture f;
	tile_fetch_fixture_init(&f, true);

	const df_map_tile_id a = df_map_tile_id_make(1, 1, 5);
	const df_map_tile_id b = df_map_tile_id_make(2, 1, 5);
	const df_map_tile_id c = df_map_tile_id_make(3, 1, 5);
	const df_map_tile_id stored = df_map_tile_id_make(4, 1, 5);

	const df_bytes* png = make_tile_png();
	if (png != NULL)
	{
		df_tile_cache_db_store(&f.db, df_map_tile_db_key(stored.z, stored.x, stored.y), df_bytes_view(png));
		df_bytes_release(png);
	}

	const df_map_tile_id initial[4] = {a, b, c, stored};
	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){initial, 4});
	df_expect_size_eq(t, (size_t)DF_MAP_TILE_MAX_DOWNLOADS + 1u, df_async_waiting(DF_QUEUE_MAP_TILE),
	                  "tile fetch: the stored tile's decode is queued beside the downloads, not behind them", __FILE__,
	                  __LINE__);

	const df_map_tile_id reranked[4] = {c, b, a, stored};
	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){reranked, 4});
	(void)df_async_drain(10000);

	if (df_expect_size_eq(t, 3u, f.downloaded.count, "tile fetch: three downloads ran", __FILE__, __LINE__))
	{
		const df_map_tile_id* d0 = (const df_map_tile_id*)df_array_at(&f.downloaded, 0);
		const df_map_tile_id* d1 = (const df_map_tile_id*)df_array_at(&f.downloaded, 1);
		const df_map_tile_id* d2 = (const df_map_tile_id*)df_array_at(&f.downloaded, 2);
		df_expect_bool_eq(t, true, df_map_tile_id_eq(*d0, c) && df_map_tile_id_eq(*d1, b) && df_map_tile_id_eq(*d2, a),
		                  "tile fetch: the newest ranking decides the order", __FILE__, __LINE__);
	}

	const df_image* surf_stored = df_map_tile_cache_surface(&f.cache, stored);
	df_expect_bool_eq(t, true, surf_stored != NULL, "tile fetch: the stored tile is decoded without a download",
	                  __FILE__, __LINE__);
	df_image_release(surf_stored);

	tile_fetch_fixture_free(&f);
}

/* A tile that could not be had is not asked for again each time the view is drawn. */
static void should_not_ask_again_at_once_for_a_map_tile_that_failed(dd_test* t)
{
	tile_fetch_fixture f;
	tile_fetch_fixture_init(&f, false);

	const df_map_tile_id a = df_map_tile_id_make(1, 1, 5);

	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){&a, 1});
	(void)df_async_drain(10000);
	df_expect_size_eq(t, 1u, f.downloaded.count, "tile fetch: the tile is asked for", __FILE__, __LINE__);
	const df_image* s1 = df_map_tile_cache_surface(&f.cache, a);
	df_expect_bool_eq(t, true, s1 == NULL, "tile fetch: and is not there", __FILE__, __LINE__);
	df_image_release(s1);

	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){&a, 1});
	(void)df_async_drain(10000);
	df_expect_size_eq(t, 1u, f.downloaded.count, "tile fetch: drawn again a moment later, it is not asked for again",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, f.invalidations, "tile fetch: and nothing is drawn again for it", __FILE__, __LINE__);

	tile_fetch_fixture_free(&f);
}

static void should_not_strand_tiles_when_the_download_worker_is_refused(dd_test* t)
{
	tile_fetch_fixture f;
	tile_fetch_fixture_init(&f, true);

	const df_map_tile_id a = df_map_tile_id_make(1, 1, 5);
	const df_map_tile_id b = df_map_tile_id_make(2, 1, 5);
	const df_map_tile_id visible[2] = {a, b};

	df_async_refuse_queue_for_tests(DF_QUEUE_MAP_TILE, true);
	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){&a, 1});
	(void)df_async_drain(10000);
	df_async_refuse_queue_for_tests(DF_QUEUE_MAP_TILE, false);
	df_expect_size_eq(t, 0, f.downloaded.count, "the refused worker never ran", __FILE__, __LINE__);

	df_map_tile_cache_show(&f.cache, (df_map_tile_id_view){visible, 2});
	(void)df_async_drain(10000);
	if (df_expect_size_eq(t, 1, f.downloaded.count, "only the newly requested tile downloads during backoff", __FILE__,
	                      __LINE__))
	{
		const df_map_tile_id* first = (const df_map_tile_id*)df_array_at(&f.downloaded, 0);
		df_expect_bool_eq(t, true, df_map_tile_id_eq(*first, b), "the abandoned request did not survive refusal",
		                  __FILE__, __LINE__);
	}
	const df_image* surface = df_map_tile_cache_surface(&f.cache, b);
	df_expect_bool_eq(t, true, surface != NULL, "the cache can publish new tiles after a refusal", __FILE__, __LINE__);
	df_image_release(surface);

	tile_fetch_fixture_free(&f);
}

/* ---- Map geometry -------------------------------------------------------------------------------------------- */

static void should_anchor_map_marker_cells_to_world(dd_test* t)
{
	const df_gps first = df_gps_make(50.0755, 14.4378);
	const df_gps nearby = df_gps_make(50.07551, 14.43781);

	const ld_point first_cell = df_map_marker_world_cell(first, 16, DF_MAP_CLUSTER_CELL_PX);
	const ld_point nearby_cell = df_map_marker_world_cell(nearby, 16, DF_MAP_CLUSTER_CELL_PX);
	const ld_point check_cell = df_map_marker_world_cell(first, 16, DF_MAP_CLUSTER_CELL_PX);
	const ld_point zoom_cell = df_map_marker_world_cell(first, 17, DF_MAP_CLUSTER_CELL_PX);

	df_expect_bool_eq(t, true, first_cell.x == check_cell.x && first_cell.y == check_cell.y,
	                  "map markers: cell is independent of viewport center", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, first_cell.x == nearby_cell.x && first_cell.y == nearby_cell.y,
	                  "map markers: nearby markers aggregate in the same world cell", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, first_cell.x == zoom_cell.x && first_cell.y == zoom_cell.y,
	                  "map markers: zoom recalculates world cells", __FILE__, __LINE__);
}

static void noop_invalidate(void* ctx)
{
	(void)ctx;
}

static void bool_invalidate(void* ctx)
{
	bool* flag = (bool*)ctx;
	*flag = true;
}

static void should_publish_prepared_map_marker_snapshots(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	bool invalidated = false;
	df_map_engine engine;
	df_map_engine_init(&engine, bool_invalidate, &invalidated);

	const ld_size extent = {800, 600};
	const ld_rect bounds = {0, 0, extent.width, extent.height};
	const df_gps prague = df_gps_make(50.0755, 14.4378);

	df_map_marker markers[100];
	for (int i = 0; i < 100; ++i)
	{
		markers[i].coordinate = prague;
		markers[i].count = 1;
	}

	const df_map_marker_snapshot* snapshot = df_map_engine_prepare_marker_snapshot((df_map_marker_view){markers, 100},
	                                                                               16);
	if (!df_expect_bool_eq(t, true, snapshot != NULL && snapshot->has_markers, "map markers: snapshot has markers",
	                       __FILE__, __LINE__))
	{
		df_map_marker_snapshot_release(snapshot);
		df_map_engine_free(&engine, NULL);
		df_async_set_mode(prev_mode);
		return;
	}
	df_expect_size_eq(t, 1u, df_map_engine_prepared_marker_count(snapshot),
	                  "map markers: snapshot work is bounded by prepared cells", __FILE__, __LINE__);

	df_map_engine_set_location(&engine, prague, bounds, NULL);
	invalidated = false;
	df_map_engine_set_marker_snapshot(&engine, snapshot);
	df_map_marker_snapshot_release(snapshot);
	df_expect_bool_eq(t, true, invalidated, "map markers: publishing a snapshot invalidates once", __FILE__, __LINE__);

	df_array visible;
	df_array_init(&visible, sizeof(df_gps));
	(void)df_map_engine_visible_cluster_coordinates(&engine, extent, &visible);
	df_expect_size_eq(t, 1u, visible.count, "map markers: colocated markers form one bubble", __FILE__, __LINE__);
	df_expect_size_eq(t, 1u, df_map_engine_last_cluster_work(&engine),
	                  "map markers: paint clustering visits prepared cells, not source markers", __FILE__, __LINE__);
	df_array_free(&visible);

	ld_point anchor = {0, 0};
	int32_t count = 0;
	const ld_point mid = {extent.width / 2, extent.height / 2};
	const int32_t marker = df_map_engine_hit_test_marker(&engine, mid, extent, &anchor, &count);
	df_expect_bool_eq(t, true, marker >= 0, "map markers: the prepared bubble is hit-testable", __FILE__, __LINE__);
	df_expect_i32_eq(t, 100, count, "map markers: hit testing and paint use the same aggregate count", __FILE__,
	                 __LINE__);

	df_map_engine_free(&engine, NULL);
	df_async_set_mode(prev_mode);
}

static void should_cull_prepared_map_marker_cells_to_view(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_map_engine engine;
	df_map_engine_init(&engine, noop_invalidate, NULL);

	const ld_size extent = {800, 600};
	const ld_rect bounds = {0, 0, extent.width, extent.height};
	const df_gps prague = df_gps_make(50.0755, 14.4378);

	df_array markers;
	df_array_init(&markers, sizeof(df_map_marker));
	for (int32_t lat = -60; lat <= 60; lat += 5)
	{
		for (int32_t lon = -175; lon <= 175; lon += 5)
		{
			df_map_marker* m = (df_map_marker*)df_array_push(&markers);
			if (m != NULL)
			{
				m->coordinate = df_gps_make((double)lat, (double)lon);
				m->count = 1;
			}
		}
	}
	df_map_marker* pm = (df_map_marker*)df_array_push(&markers);
	if (pm != NULL)
	{
		pm->coordinate = prague;
		pm->count = 1;
	}

	const df_map_marker_snapshot* snapshot =
		df_map_engine_prepare_marker_snapshot((df_map_marker_view){(const df_map_marker*)markers.p, markers.count}, 8);
	df_array_free(&markers);

	const size_t prepared_count = df_map_engine_prepared_marker_count(snapshot);
	df_expect_bool_eq(t, true, prepared_count > 100u, "map markers: test prepares many cells", __FILE__, __LINE__);

	df_map_engine_set_location(&engine, prague, bounds, NULL);
	df_map_engine_set_marker_snapshot(&engine, snapshot);
	df_map_marker_snapshot_release(snapshot);

	df_array visible;
	df_array_init(&visible, sizeof(df_gps));
	(void)df_map_engine_visible_cluster_coordinates(&engine, extent, &visible);

	df_expect_bool_eq(t, true, visible.count > 0, "map markers: the viewport still has visible cells", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_map_engine_last_cluster_work(&engine) < prepared_count / 4u,
	                  "map markers: viewport clustering visits nearby prepared cells, not every prepared cell",
	                  __FILE__, __LINE__);

	df_array_free(&visible);
	df_map_engine_free(&engine, NULL);
	df_async_set_mode(prev_mode);
}

static void should_clear_map_marker_hits_when_snapshot_changes(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_map_engine engine;
	df_map_engine_init(&engine, noop_invalidate, NULL);

	const ld_size extent = {800, 600};
	const ld_rect bounds = {0, 0, extent.width, extent.height};
	const df_gps prague = df_gps_make(50.0755, 14.4378);
	const df_map_marker m = {prague, 1};

	df_map_engine_set_location(&engine, prague, bounds, NULL);
	const df_map_marker_snapshot* snapshot = df_map_engine_prepare_marker_snapshot((df_map_marker_view){&m, 1}, 16);
	df_map_engine_set_marker_snapshot(&engine, snapshot);
	df_map_marker_snapshot_release(snapshot);

	df_array visible;
	df_array_init(&visible, sizeof(df_gps));
	(void)df_map_engine_visible_cluster_coordinates(&engine, extent, &visible);
	df_array_free(&visible);

	ld_point anchor = {0, 0};
	int32_t count = 0;
	const ld_point mid = {extent.width / 2, extent.height / 2};
	df_expect_bool_eq(t, true, df_map_engine_hit_test_marker(&engine, mid, extent, &anchor, &count) >= 0,
	                  "map markers: initial snapshot is hit-testable", __FILE__, __LINE__);

	df_map_engine_set_marker_snapshot(&engine, NULL);
	df_expect_i32_eq(t, -1, df_map_engine_hit_test_marker(&engine, mid, extent, &anchor, &count),
	                 "map markers: a replaced snapshot cannot return stale hit-test indices", __FILE__, __LINE__);

	df_map_engine_free(&engine, NULL);
	df_async_set_mode(prev_mode);
}

static void should_measure_distance_to_map_cells(dd_test* t)
{
	const ld_rect cell = {10, 20, 30, 40};
	const ld_rect right_cell = {60, 20, 80, 40};
	df_expect_i32_eq(t, 0, (int32_t)df_distance_squared((ld_point){20, 30}, cell),
	                 "map cells: cursor inside cell has zero distance", __FILE__, __LINE__);
	df_expect_i32_eq(t, 25, (int32_t)df_distance_squared((ld_point){35, 30}, cell),
	                 "map cells: horizontal gap is measured", __FILE__, __LINE__);
	df_expect_i32_eq(t, 50, (int32_t)df_distance_squared((ld_point){35, 45}, cell),
	                 "map cells: diagonal gap is measured", __FILE__, __LINE__);
	const int64_t left_distance = (int64_t)df_distance_squared((ld_point){50, 30}, cell);
	const int64_t right_distance = (int64_t)df_distance_squared((ld_point){50, 30}, right_cell);
	df_expect_bool_eq(t, true, right_distance < left_distance, "map cells: nearest occupied cell wins between cells",
	                  __FILE__, __LINE__);
}

/* ---- The sidebar globe --------------------------------------------------------------------------------------- */

static void should_project_globe_coordinates(dd_test* t)
{
	const ld_point center = {160, 160};
	const double radius = 150.0;

	const df_globe_projection equator = df_globe_projection_make(df_gps_make(0.0, 0.0), center, radius);
	ld_point middle = {0, 0};
	df_expect_bool_eq(t, true, df_globe_projection_project(&equator, df_gps_make(0.0, 0.0), &middle, NULL),
	                  "globe: the view coordinate faces the viewer", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, middle.x == center.x && middle.y == center.y, "globe: and lands dead centre", __FILE__,
	                  __LINE__);

	ld_point east = {0, 0};
	df_expect_bool_eq(t, false, df_globe_projection_project(&equator, df_gps_make(0.0, 90.0), &east, NULL),
	                  "globe: a quarter turn away sits exactly on the limb", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_globe_projection_project(&equator, df_gps_make(0.0, 180.0), &east, NULL),
	                  "globe: the far side is not shown", __FILE__, __LINE__);

	ld_point right = {0, 0};
	df_expect_bool_eq(t, true, df_globe_projection_project(&equator, df_gps_make(0.0, 30.0), &right, NULL),
	                  "globe: an eastward place stays visible", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, right.x > center.x, "globe: and is drawn to the east", __FILE__, __LINE__);
	df_expect_i32_eq(t, center.y, right.y, "globe: with no northward drift", __FILE__, __LINE__);

	ld_point north = {0, 0};
	df_expect_bool_eq(t, true, df_globe_projection_project(&equator, df_gps_make(30.0, 0.0), &north, NULL),
	                  "globe: a northward place stays visible", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, north.y < center.y, "globe: and is drawn above the centre", __FILE__, __LINE__);

	/* Full pan: with the view over Australia the antipode is hidden and Australia is centred. */
	const df_gps sydney = df_gps_make(-33.8688, 151.2093);
	const df_globe_projection tilted = df_globe_projection_make(sydney, center, radius);
	ld_point framed = {0, 0};
	df_expect_bool_eq(t, true, df_globe_projection_project(&tilted, sydney, &framed, NULL),
	                  "globe: the framed place faces the viewer", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, framed.x == center.x && framed.y == center.y,
	                  "globe: and holds the centre under a tilted view", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_globe_projection_project(&tilted, df_gps_make(33.8688, -28.7907), &framed, NULL),
	                  "globe: its antipode is hidden", __FILE__, __LINE__);

	const df_globe_projection polar = df_globe_projection_make(df_gps_make(90.0, 0.0), center, radius);
	ld_point pole = {0, 0};
	df_expect_bool_eq(t, true, df_globe_projection_project(&polar, df_gps_make(90.0, 137.0), &pole, NULL),
	                  "globe: a polar view can hold the pole itself", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, pole.x == center.x && pole.y == center.y, "globe: wherever the longitude claims to be",
	                  __FILE__, __LINE__);
}

static void should_round_trip_globe_pixels(dd_test* t)
{
	const ld_point center = {160, 160};
	const double radius = 150.0;

	const df_gps views[4] = {{0.0, 0.0}, {-33.8688, 151.2093}, {39.5, -98.35}, {89.0, 0.0}};
	const df_gps places[5] = {{0.0, 0.0}, {51.5, -0.1}, {-33.8688, 151.2093}, {35.7, 139.7}, {-60.0, -170.0}};

	for (size_t vi = 0; vi < 4; ++vi)
	{
		const df_globe_projection projection = df_globe_projection_make(views[vi], center, radius);

		for (size_t pi = 0; pi < 5; ++pi)
		{
			ld_point pixel = {0, 0};
			if (!df_globe_projection_project(&projection, places[pi], &pixel, NULL))
			{
				continue;
			}

			df_gps shown = df_gps_empty();
			if (!df_expect_bool_eq(t, true, df_globe_projection_unproject(&projection, pixel, &shown),
			                       "globe: a pixel on the disc shows a coordinate", __FILE__, __LINE__))
			{
				continue;
			}

			/* Rounding to the pixel costs about a fifth of a degree at this radius, and more as
			   the limb compresses; a degree of slack keeps the check honest without being noise. */
			df_expect_near(t, places[pi].latitude, shown.latitude, 1.0, "globe: round trip latitude", __FILE__,
			               __LINE__);
			df_expect_near(t, 0.0, df_globe_wrap_longitude(places[pi].longitude - shown.longitude), 1.0,
			               "globe: round trip longitude", __FILE__, __LINE__);
		}
	}

	const df_globe_projection projection = df_globe_projection_make(df_gps_make(0.0, 0.0), center, radius);
	df_gps out = df_gps_empty();
	df_expect_bool_eq(t, false, df_globe_projection_unproject(&projection, (ld_point){center.x + 200, center.y}, &out),
	                  "globe: a pixel off the disc shows none", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_globe_projection_unproject(&projection, (ld_point){center.x + 149, center.y}, &out),
	                  "globe: a pixel inside the limb does", __FILE__, __LINE__);
}

static void should_rotate_globe_by_drag(dd_test* t)
{
	const double radius = 150.0;
	const df_gps start = df_gps_make(0.0, 0.0);

	const df_gps west = df_globe_view_from_drag(start, (ld_point){(int32_t)(radius * 2.0), 0}, radius);
	df_expect_near(t, -180.0, west.longitude, 0.0001, "globe: a drag across the diameter turns half way round",
	               __FILE__, __LINE__);
	df_expect_near(t, 0.0, west.latitude, 0.0001, "globe: and leaves the latitude alone", __FILE__, __LINE__);

	const df_gps east = df_globe_view_from_drag(start, (ld_point){-(int32_t)radius, 0}, radius);
	df_expect_near(t, 90.0, east.longitude, 0.0001, "globe: dragging left turns the globe east", __FILE__, __LINE__);

	/* Dragging down brings the north to the centre - the ball rolls under the finger. */
	const df_gps north = df_globe_view_from_drag(start, (ld_point){0, (int32_t)(radius / 2.0)}, radius);
	df_expect_near(t, 45.0, north.latitude, 0.0001, "globe: dragging down looks north", __FILE__, __LINE__);

	const df_gps clamped = df_globe_view_from_drag(df_gps_make(80.0, 0.0), (ld_point){0, (int32_t)radius}, radius);
	df_expect_near(t, 90.0, clamped.latitude, 0.0001, "globe: the pole is as far as the view tilts", __FILE__,
	               __LINE__);
	df_expect_near(t, -90.0,
	               df_globe_view_from_drag(df_gps_make(-80.0, 0.0), (ld_point){0, -(int32_t)radius}, radius).latitude,
	               0.0001, "globe: in both directions", __FILE__, __LINE__);

	/* Turning past the date line has to stay continuous: a jump here reads as the globe flipping. */
	const df_gps crossed = df_globe_view_from_drag(df_gps_make(0.0, -170.0), (ld_point){(int32_t)(radius / 3.0), 0},
	                                               radius);
	df_expect_near(t, 160.0, crossed.longitude, 0.0001, "globe: the view wraps through the date line", __FILE__,
	               __LINE__);
	df_expect_near(t, -179.0, df_globe_wrap_longitude(181.0), 0.0001, "globe: wrapping is symmetric", __FILE__,
	               __LINE__);

	/* df_gps spends exactly +-180 as its "no coordinate" sentinel, so a view that turns onto
	   the date line must still be a view rather than a hole. */
	df_expect_near(t, -180.0, df_globe_wrap_longitude(-180.0), 0.001, "globe: the date line stays the date line",
	               __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_gps_is_valid(df_gps_make(0.0, df_globe_wrap_longitude(-180.0))),
	                  "globe: and is a coordinate, not the invalid sentinel", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_gps_is_valid(df_gps_make(0.0, df_globe_wrap_longitude(540.0))),
	                  "globe: from either direction", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_globe_view_from_drag(start, (ld_point){50, 50}, 0.0).longitude == start.longitude,
	                  "globe: an unlaid-out globe cannot turn", __FILE__, __LINE__);
}

static void should_frame_globe_on_the_collection(dd_test* t)
{
	/* An Australian collection opens on Australia, a US one on the US: the default view is where
	   the photos are, not a fixed prime meridian. */
	df_globe_framer australian;
	df_globe_framer_init(&australian);
	df_globe_framer_add(&australian, df_gps_make(-33.8688, 151.2093), 400);
	df_globe_framer_add(&australian, df_gps_make(-37.8136, 144.9631), 100);
	const df_gps australia = df_globe_framer_view(&australian);
	df_expect_bool_eq(t, true, df_gps_is_valid(australia), "globe framing: a collection has a view", __FILE__,
	                  __LINE__);
	df_expect_near(t, -34.7, australia.latitude, 1.5, "globe framing: framed on the southern hemisphere", __FILE__,
	               __LINE__);
	df_expect_near(t, 149.9, australia.longitude, 1.5, "globe framing: and weighted toward the larger place", __FILE__,
	               __LINE__);

	df_globe_framer american;
	df_globe_framer_init(&american);
	df_globe_framer_add(&american, df_gps_make(37.7749, -122.4194), 300);
	df_globe_framer_add(&american, df_gps_make(40.7128, -74.0060), 300);
	const df_gps usa = df_globe_framer_view(&american);
	df_expect_near(t, -98.0, usa.longitude, 3.0, "globe framing: a coast-to-coast collection frames on the middle",
	               __FILE__, __LINE__);
	df_expect_bool_eq(t, true, usa.latitude > 30.0, "globe framing: in the northern hemisphere", __FILE__, __LINE__);

	/* The antimeridian trap: averaging the numbers would face the Atlantic instead. */
	df_globe_framer date_line;
	df_globe_framer_init(&date_line);
	df_globe_framer_add(&date_line, df_gps_make(0.0, 170.0), 1);
	df_globe_framer_add(&date_line, df_gps_make(0.0, -170.0), 1);
	const df_gps crossing = df_globe_framer_view(&date_line);
	df_expect_near(t, 180.0, fabs(crossing.longitude), 0.001, "globe framing: places either side face the date line",
	               __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_gps_is_valid(crossing), "globe framing: and the view is usable there", __FILE__,
	                  __LINE__);

	df_globe_framer empty;
	df_globe_framer_init(&empty);
	df_expect_bool_eq(t, false, df_gps_is_valid(df_globe_framer_view(&empty)),
	                  "globe framing: an empty collection frames nothing", __FILE__, __LINE__);

	df_globe_framer cancelling;
	df_globe_framer_init(&cancelling);
	df_globe_framer_add(&cancelling, df_gps_make(90.0, 0.0), 1);
	df_globe_framer_add(&cancelling, df_gps_make(-90.0, 0.0), 1);
	df_expect_bool_eq(t, false, df_gps_is_valid(df_globe_framer_view(&cancelling)),
	                  "globe framing: and neither does one with no deserved direction", __FILE__, __LINE__);

	df_globe_framer ignored;
	df_globe_framer_init(&ignored);
	df_globe_framer_add(&ignored, df_gps_empty(), 10);
	df_globe_framer_add(&ignored, df_gps_make(10.0, 20.0), 0);
	df_expect_bool_eq(t, false, df_gps_is_valid(df_globe_framer_view(&ignored)),
	                  "globe framing: places without a coordinate or a count are not framed on", __FILE__, __LINE__);
}

/* A drag keeps the point grabbed under the pointer, and a zoom the point under the pointer, by solving for the
   view that puts a coordinate at a point of the disc. Either is wrong as soon as the coordinate drifts from it. */
static void should_place_a_coordinate_under_the_pointer(dd_test* t)
{
	const ld_point center = {400, 400};
	const double radius = 300.0;

	const df_gps views[4] = {{0.0, 0.0}, {-33.8688, 151.2093}, {48.0, 16.0}, {-70.0, -120.0}};
	const df_gps places[5] = {{0.0, 0.0}, {43.5, 16.4}, {-33.8688, 151.2093}, {35.7, 139.7}, {64.1, -21.9}};
	const double offset_x[5] = {0.0, 0.3, -0.55, 0.1, -0.7};
	const double offset_y[5] = {0.0, -0.2, 0.4, 0.8, -0.6};

	for (size_t vi = 0; vi < 4; ++vi)
	{
		for (size_t pi = 0; pi < 5; ++pi)
		{
			for (size_t oi = 0; oi < 5; ++oi)
			{
				df_gps placed = df_gps_empty();
				if (!df_globe_view_placing(places[pi], offset_x[oi], offset_y[oi], views[vi], &placed))
				{
					continue;
				}

				const df_globe_projection proj = df_globe_projection_make(placed, center, radius);
				ld_point at = {0, 0};
				if (!df_globe_projection_project(&proj, places[pi], &at, NULL))
				{
					df_expect_bool_eq(t, true, fabs(placed.latitude) > 89.9,
					                  "globe placing: only a view held at a pole may leave the point out of sight",
					                  __FILE__, __LINE__);
					continue;
				}

				/* An upright view cannot always put the point exactly there: what it misses by is how far past a
				   pole it would have had to tip. Short of that it is exact to the pixel. */
				if (fabs(placed.latitude) < 89.9)
				{
					df_expect_near(t, (double)center.x + offset_x[oi] * radius, (double)at.x, 1.0,
					               "globe placing: the point lands where it was put, across", __FILE__, __LINE__);
					df_expect_near(t, (double)center.y - offset_y[oi] * radius, (double)at.y, 1.0,
					               "globe placing: and down", __FILE__, __LINE__);
				}
			}
		}
	}

	df_gps centred = df_gps_empty();
	df_expect_bool_eq(t, true,
	                  df_globe_view_placing(df_gps_make(43.5, 16.4), 0.0, 0.0, df_gps_make(0.0, 0.0), &centred),
	                  "globe placing: a coordinate can be put at the centre", __FILE__, __LINE__);
	df_expect_near(t, 43.5, centred.latitude, 0.0001, "globe placing: by facing it", __FILE__, __LINE__);
	df_expect_near(t, 16.4, centred.longitude, 0.0001, "globe placing: squarely", __FILE__, __LINE__);

	df_gps unused = df_gps_empty();
	df_expect_bool_eq(t, false,
	                  df_globe_view_placing(df_gps_make(10.0, 10.0), 0.9, 0.9, df_gps_make(0.0, 0.0), &unused),
	                  "globe placing: a point off the disc has no view", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_globe_view_placing(df_gps_make(85.0, 10.0), 0.5, 0.0, df_gps_make(0.0, 0.0), &unused),
	                  "globe placing: nor one a parallel that small cannot reach", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_globe_view_placing(df_gps_empty(), 0.0, 0.0, df_gps_make(0.0, 0.0), &unused),
	                  "globe placing: nor a coordinate that is not one", __FILE__, __LINE__);
}

/* ---- Explore helpers ----------------------------------------------------------------------------------------- */

typedef struct explore_test_item
{
	dd_string path; /* interned */
	df_index_file file;
} explore_test_item;

static explore_test_item* add_explore_item(df_array* items, const char* extension, uint32_t day, const char* country,
                                           const char* state, df_gps where)
{
	explore_test_item* item = (explore_test_item*)df_array_push(items);
	if (item == NULL)
	{
		return NULL;
	}
	memset(item, 0, sizeof *item);

	char path_buf[128];
	const bool win = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	const int n = snprintf(path_buf, sizeof path_buf, win ? "c:\\explore\\%zu.%s" : "/explore/%zu.%s",
	                       items->count - 1u, extension);
	item->path = df_intern(dd_string_make((const uint8_t*)path_buf, n > 0 ? (size_t)n : 0));

	/* Named as the index names it: face search finds the people in a picture by its folder and name. */
	item->file.name = df_interned_of(sys_path_file_name(item->path));
	item->file.ft = df_files_file_type_from_name(df_interned_text(item->file.name));
	item->file.has_metadata = true;
	item->file.metadata = df_item_metadata_empty();
	const int64_t stamp = (int64_t)txt_date_from_days(day).intervals + (int64_t)(TXT_DATE_INTERVALS_PER_DAY / 2u);
	df_date_pack_add_utc(&item->file.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, stamp);
	if (country != NULL && country[0] != 0)
	{
		item->file.metadata.location_country = df_interned_of(df_cs(country));
	}
	if (state != NULL && state[0] != 0)
	{
		item->file.metadata.location_state = df_interned_of(df_cs(state));
	}
	item->file.metadata.coordinate = where;
	return item;
}

static const df_explore_model* build_test_explore_model(const df_array* items, uint32_t today)
{
	df_explore_request request;
	df_explore_request_init(&request);
	request.today = today;

	for (size_t i = 0; i < items->count; ++i)
	{
		const explore_test_item* item = (const explore_test_item*)df_array_at(items, i);
		df_explore_sample sample;
		if (df_explore_sample_of(&item->file, item->path, &sample))
		{
			df_explore_sample* slot = (df_explore_sample*)df_array_push(&request.samples);
			if (slot != NULL)
			{
				*slot = sample;
			}
		}
	}

	const df_explore_model* model = df_build_explore_model(&request, NULL);
	df_explore_request_free(&request);
	return model;
}

/* An incomplete Explore calendar is not a model the UI can publish. */
static void should_refuse_an_incomplete_explore_calendar(dd_test* t)
{
	df_explore_request request;
	df_explore_request_init(&request);
	request.start_year = 2025;
	request.today = df_explore_day(2025, 1, 14);
	const df_explore_sample samples[] = {
		{.day = df_explore_day(2025, 1, 2),
	     .coordinate = df_gps_empty(),
	     .path = DD_STR("photo.jpg"),
	     .scope = DF_EXPLORE_SCOPE_THEIRS},
		{.day = df_explore_day(2025, 1, 3),
	     .coordinate = df_gps_empty(),
	     .path = DD_STR("suggested.jpg"),
	     .scope = DF_EXPLORE_SCOPE_SUGGESTED},
	};
	const dd_status setup = df_array_append(&request.samples, dd_view_u8_make((const uint8_t*)samples, sizeof samples));
	DD_EXPECT_OK(t, setup);
	if (setup == DD_OK)
	{
		const uint64_t live = t->tally.live_count;
		const df_explore_model* model = df_build_explore_model(&request, NULL);
		DD_EXPECT(t, model != NULL && model->total.photos == 1 && model->suggested == 1);
		df_explore_model_release(model);

		/* Model, sort, days, suggestions, day maps, years, months, weeks, and representative pictures. */
		for (uint64_t i = 1; i <= 9; ++i)
		{
			const uint64_t refused = t->tally.refused;
			dd_tally_refuse_nth(&t->tally, i);
			model = df_build_explore_model(&request, NULL);
			dd_tally_refuse_nth(&t->tally, 0);
			const bool no_model = model == NULL;
			df_explore_model_release(model);
			DD_EXPECT_EQ_U64(t, refused + 1, t->tally.refused);
			DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
			if (!df_expect_bool_eq(t, true, no_model, "a refused allocation leaves no calendar", __FILE__, __LINE__))
			{
				break;
			}
		}
	}
	df_explore_request_free(&request);
}

static uint32_t count_listed_explore(const df_array* items, const df_search* search)
{
	df_search_matcher matcher;
	if (df_search_matcher_init(&matcher, search, 0, NULL, NULL) != DD_OK)
	{
		return 0;
	}
	uint32_t count = 0;
	for (size_t i = 0; i < items->count; ++i)
	{
		const explore_test_item* item = (const explore_test_item*)df_array_at(items, i);
		const df_search_result r = df_search_matcher_match_item(&matcher, item->path, &item->file);
		if (df_search_result_is_match(&r))
		{
			count += 1;
		}
	}
	df_search_matcher_free(&matcher);
	return count;
}

/* Every part of Explore states a count and opens a search, so the two are the same question asked twice: a
   week, a month, a year, a trip and a place in a year each list exactly the items they counted. */
static void should_count_explore_parts_as_their_searches_list(dd_test* t)
{
	df_array items;
	df_array_init(&items, sizeof(explore_test_item));

	/* Home: New South Wales, a photo every third day for two years, and a video now and then. */
	for (uint32_t day = df_explore_day(2024, 1, 2); day <= df_explore_day(2025, 12, 28); day += 3)
	{
		add_explore_item(&items, day % 5 == 0 ? "mp4" : "jpg", day, "Australia", "New South Wales", df_gps_empty());
	}

	/* Abroad: a week in Croatia, four a day, one of them by a camera that recorded no place at all. */
	for (uint32_t day = df_explore_day(2025, 7, 5); day <= df_explore_day(2025, 7, 12); ++day)
	{
		for (int i = 0; i < 4; ++i)
		{
			add_explore_item(&items, "jpg", day, (i == 3 && day % 2 == 0) ? "" : "Croatia", "", df_gps_empty());
		}
	}

	/* A stray photo from Croatia a fortnight later is not a trip of its own, though it is of the year's places. */
	add_explore_item(&items, "jpg", df_explore_day(2025, 7, 26), "Croatia", "", df_gps_empty());

	/* A long weekend in another state of home's country. */
	for (uint32_t day = df_explore_day(2025, 4, 18); day <= df_explore_day(2025, 4, 20); ++day)
	{
		for (int i = 0; i < 3; ++i)
		{
			add_explore_item(&items, "jpg", day, "Australia", "Victoria", df_gps_empty());
		}
	}

	/* An older year, with years of nothing after it. */
	add_explore_item(&items, "jpg", df_explore_day(2021, 5, 1), "Australia", "New South Wales", df_gps_empty());

	const df_explore_model* model = build_test_explore_model(&items, df_explore_day(2025, 12, 31));
	if (!df_expect_bool_eq(t, true, model != NULL, "explore: model built", __FILE__, __LINE__))
	{
		df_array_free(&items);
		return;
	}

	df_expect_i32_eq(t, 2021, model->first_year, "explore: the timeline starts with the first year holding anything",
	                 __FILE__, __LINE__);
	df_expect_u32_eq(t, (uint32_t)items.count, df_explore_counts_total(&model->total), "explore: and counts every item",
	                 __FILE__, __LINE__);
	if (df_expect_size_eq(t, 2u, model->trips.count, "explore: two trips away from home", __FILE__, __LINE__))
	{
		const df_explore_trip* croatia = (const df_explore_trip*)df_array_at(&model->trips, 0);
		df_expect_text_ieq(t, df_cs("Croatia"), df_cs(croatia->place.name), "explore: the newest first, abroad",
		                   __FILE__, __LINE__);
		df_expect_bool_eq(t, true, croatia->place.level == DF_LOCATION_LEVEL_COUNTRY,
		                  "explore: labelled by its country", __FILE__, __LINE__);
		df_expect_u32_eq(t, df_explore_day(2025, 7, 5), croatia->first_day, "explore: from its first day", __FILE__,
		                 __LINE__);
		df_expect_u32_eq(t, df_explore_day(2025, 7, 12), croatia->last_day,
		                 "explore: to its last, not the stray photo after", __FILE__, __LINE__);

		const df_explore_trip* victoria = (const df_explore_trip*)df_array_at(&model->trips, 1);
		df_expect_text_ieq(t, df_cs("Victoria"), df_cs(victoria->place.name),
		                   "explore: a state of home's country is away too", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, victoria->place.level == DF_LOCATION_LEVEL_STATE, "explore: labelled by the state",
		                  __FILE__, __LINE__);
	}

	for (size_t i = 0; i < model->trips.count; ++i)
	{
		const df_explore_trip* trip = (const df_explore_trip*)df_array_at(&model->trips, i);
		const df_search s = df_explore_trip_search(trip);
		df_expect_u32_eq(t, trip->count, count_listed_explore(&items, &s), "explore: trip search lists what it counted",
		                 __FILE__, __LINE__);
	}

	bool croatia_2025 = false;
	for (size_t i = 0; i < model->year_places.count; ++i)
	{
		const df_explore_year_place* place = (const df_explore_year_place*)df_array_at(&model->year_places, i);
		if (place->year == 2025 && df_text_ieq(df_cs(place->place.name), df_cs("Croatia")))
		{
			croatia_2025 = true;
		}
		const df_search s = df_explore_year_place_search(place);
		df_expect_u32_eq(t, place->count, count_listed_explore(&items, &s),
		                 "explore: year place search lists what it counted", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, croatia_2025, "explore: Croatia 2025 is one of the year's places", __FILE__, __LINE__);

	for (size_t i = 0; i < model->years.count; ++i)
	{
		const df_explore_year* year = (const df_explore_year*)df_array_at(&model->years, i);
		const df_search s = df_explore_year_search(year->year);
		df_expect_u32_eq(t, df_explore_counts_total(&year->counts), count_listed_explore(&items, &s),
		                 "explore: year lists what it counted", __FILE__, __LINE__);
	}

	for (size_t i = 0; i < model->months.count; ++i)
	{
		const df_explore_month* month = (const df_explore_month*)df_array_at(&model->months, i);
		const df_search s = df_explore_month_search(month);
		df_expect_u32_eq(t, df_explore_counts_total(&month->counts), count_listed_explore(&items, &s),
		                 "explore: month lists what it counted", __FILE__, __LINE__);
	}

	int32_t weeks_with_items = 0;
	const df_explore_week* new_year = NULL;
	const uint32_t ny_day = df_explore_day(2025, 1, 1);

	for (size_t i = 0; i < model->weeks.count; ++i)
	{
		const df_explore_week* week = (const df_explore_week*)df_array_at(&model->weeks, i);
		df_expect_bool_eq(t, true, week->first_day <= week->last_day && week->last_day - week->first_day < 7u,
		                  "explore: a week is a week", __FILE__, __LINE__);
		df_expect_i32_eq(t, df_explore_date(week->first_day).year, df_explore_date(week->last_day).year,
		                 "explore: cut to the year it falls in", __FILE__, __LINE__);
		const df_search s = df_explore_days_search(week->first_day, week->last_day);
		df_expect_u32_eq(t, df_explore_counts_total(&week->counts), count_listed_explore(&items, &s),
		                 "explore: a week lists what it counted", __FILE__, __LINE__);
		if (!df_explore_counts_is_empty(&week->counts))
		{
			weeks_with_items += 1;
		}
		if (week->first_day == ny_day)
		{
			new_year = week;
		}
	}

	df_expect_bool_eq(t, true, weeks_with_items > 100, "explore: two years of weeks were counted", __FILE__, __LINE__);

	/* 1 January 2025 was a Wednesday, so its week starts with the year rather than on the Monday before. */
	if (df_expect_bool_eq(t, true, new_year != NULL, "explore: a week starts with the new year", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, df_explore_day(2025, 1, 5), new_year->last_day, "explore: and ends on its Sunday", __FILE__,
		                 __LINE__);
	}

	uint32_t videos = 0;
	for (size_t i = 0; i < items.count; ++i)
	{
		const explore_test_item* item = (const explore_test_item*)df_array_at(&items, i);
		if (item->file.ft->group == &df_file_group_video)
		{
			videos += 1;
		}
	}
	df_expect_u32_eq(t, videos, model->total.videos, "explore: videos are counted as videos", __FILE__, __LINE__);

	df_explore_model_release(model);
	df_array_free(&items);
}

/* Explore holds every dated item. The years before those the collection lives in - an old scan, a clock that once
   reset - fold into one row whose count is what its search lists, and only an item with no date is left out. A start
   year typed in Options is where the years the collection lives in start. */
static void should_fold_the_older_years_on_the_explore_timeline(dd_test* t)
{
	df_array items;
	df_array_init(&items, sizeof(explore_test_item));

	for (uint32_t day = df_explore_day(2015, 1, 3); day <= df_explore_day(2025, 12, 20); day += 3)
	{
		add_explore_item(&items, "jpg", day, "Australia", "", df_gps_empty());
	}

	/* Decades before, a scanned print and two photos from a camera whose clock had reset. */
	add_explore_item(&items, "jpg", df_explore_day(1985, 6, 1), "Australia", "", df_gps_empty());
	add_explore_item(&items, "jpg", df_explore_day(1990, 1, 1), "Australia", "", df_gps_empty());
	add_explore_item(&items, "mp4", df_explore_day(1990, 1, 1), "Australia", "", df_gps_empty());

	explore_test_item* undated = (explore_test_item*)df_array_push(&items);
	if (undated != NULL)
	{
		memset(undated, 0, sizeof *undated);
		undated->path = df_intern(df_cs("c:\\explore\\undated.jpg"));
		undated->file.name = df_interned_of(df_cs("undated.jpg"));
		undated->file.ft = df_files_file_type_from_name(df_interned_text(undated->file.name));
	}

	const df_explore_model* model = build_test_explore_model(&items, df_explore_day(2025, 12, 31));
	if (df_expect_bool_eq(t, true, model != NULL, "explore older years: model built", __FILE__, __LINE__))
	{
		df_expect_i32_eq(t, 1985, model->first_year,
		                 "explore older years: the timeline starts with the oldest dated item", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_explore_model_has_tail(model),
		                  "explore older years: the years before the collection's are folded", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2015, df_explore_model_busy_first_year(model),
		                 "explore older years: those it lives in are shown as they were", __FILE__, __LINE__);
		df_expect_i32_eq(t, 2014, model->tail_last_year, "explore older years: the fold ends where they begin",
		                 __FILE__, __LINE__);
		df_expect_u32_eq(t, 3u, df_explore_counts_total(&model->tail), "explore older years: it counts the older items",
		                 __FILE__, __LINE__);
		df_expect_u32_eq(t, 1u, model->tail.videos, "explore older years: by kind", __FILE__, __LINE__);
		const df_search tail_s = df_explore_tail_search(model);
		df_expect_u32_eq(t, df_explore_counts_total(&model->tail), count_listed_explore(&items, &tail_s),
		                 "explore older years: and lists what it counts", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1u, model->outside, "explore older years: only the undated item is left out", __FILE__,
		                 __LINE__);
		df_expect_u32_eq(t, (uint32_t)(items.count - 1u), df_explore_counts_total(&model->total),
		                 "explore older years: every dated item is on it", __FILE__, __LINE__);
		df_explore_model_release(model);
	}

	df_explore_request typed;
	df_explore_request_init(&typed);
	typed.today = df_explore_day(2025, 12, 31);
	typed.start_year = 2017;
	for (size_t i = 0; i < items.count; ++i)
	{
		const explore_test_item* item = (const explore_test_item*)df_array_at(&items, i);
		df_explore_sample sample;
		if (df_explore_sample_of(&item->file, item->path, &sample))
		{
			df_explore_sample* slot = (df_explore_sample*)df_array_push(&typed.samples);
			if (slot != NULL)
			{
				*slot = sample;
			}
		}
	}

	const df_explore_model* from_2017 = df_build_explore_model(&typed, NULL);
	df_explore_request_free(&typed);
	if (df_expect_bool_eq(t, true, from_2017 != NULL, "explore older years: from_2017 built", __FILE__, __LINE__))
	{
		df_expect_i32_eq(t, 1985, from_2017->first_year, "explore older years: a typed start year leaves nothing out",
		                 __FILE__, __LINE__);
		df_expect_i32_eq(t, 2017, df_explore_model_busy_first_year(from_2017),
		                 "explore older years: it starts the years shown unfolded", __FILE__, __LINE__);
		const df_search tail_s = df_explore_tail_search(from_2017);
		df_expect_u32_eq(t, df_explore_counts_total(&from_2017->tail), count_listed_explore(&items, &tail_s),
		                 "explore older years: and the fold lists what it counts", __FILE__, __LINE__);
		df_explore_model_release(from_2017);
	}

	/* A collection that lives in every year it has folds nothing. */
	df_array recent;
	df_array_init(&recent, sizeof(explore_test_item));
	for (uint32_t day = df_explore_day(2018, 1, 3); day <= df_explore_day(2025, 12, 20); day += 5)
	{
		add_explore_item(&recent, "jpg", day, "Australia", "", df_gps_empty());
	}
	const df_explore_model* recent_model = build_test_explore_model(&recent, df_explore_day(2025, 12, 31));
	df_expect_bool_eq(t, false, recent_model != NULL && df_explore_model_has_tail(recent_model),
	                  "explore older years: nothing to fold", __FILE__, __LINE__);
	df_explore_model_release(recent_model);
	df_array_free(&recent);
	df_array_free(&items);
}

/* The calendar counts how many of the years shown hold items taken on a date, of those that could - 29 February only
   leap years, a date this year only once it has come - and marks the dates that come back: in three quarters of
   those years, and in at least three. A date's column lists what it counts, in every year the collection has. */
static void should_count_explore_calendar_dates_as_their_searches_list(dd_test* t)
{
	df_array items;
	df_array_init(&items, sizeof(explore_test_item));

	for (int32_t year = 2016; year <= 2025; ++year)
	{
		/* A birthday kept every year but two. */
		if (year != 2018 && year != 2019)
		{
			add_explore_item(&items, "jpg", df_explore_day(year, 8, 26), "Australia", "", df_gps_empty());
		}
		/* Christmas Eve from 2017 to 2023: seven of the nine that have come by 1 December 2025, but not of ten. */
		if (year >= 2017 && year <= 2023)
		{
			add_explore_item(&items, "jpg", df_explore_day(year, 12, 24), "Australia", "", df_gps_empty());
		}
	}

	const int32_t leap_years[3] = {2016, 2020, 2024};
	for (size_t i = 0; i < 3; ++i)
	{
		add_explore_item(&items, "jpg", df_explore_day(leap_years[i], 2, 29), "Australia", "", df_gps_empty());
	}
	add_explore_item(&items, "jpg", df_explore_day(2016, 1, 1), "Australia", "", df_gps_empty());
	add_explore_item(&items, "mp4", df_explore_day(2017, 1, 1), "Australia", "", df_gps_empty());
	/* Long before: the birthday once, in a year folded away. */
	add_explore_item(&items, "jpg", df_explore_day(1990, 8, 26), "Australia", "", df_gps_empty());

	const df_explore_model* model = build_test_explore_model(&items, df_explore_day(2025, 12, 1));
	if (!df_expect_bool_eq(t, true, model != NULL, "explore calendar: model built", __FILE__, __LINE__))
	{
		df_array_free(&items);
		return;
	}
	df_expect_i32_eq(t, 2016, df_explore_model_busy_first_year(model),
	                 "explore calendar: the years shown start in 2016", __FILE__, __LINE__);

	df_array columns;
	df_array_init(&columns, sizeof(df_explore_column));
	(void)df_explore_columns(model, df_explore_model_busy_first_year(model), &columns);
	if (!df_expect_size_eq(t, (size_t)DF_EXPLORE_CALENDAR_COLUMNS, columns.count,
	                       "explore calendar: a column for each date", __FILE__, __LINE__))
	{
		df_array_free(&columns);
		df_explore_model_release(model);
		df_array_free(&items);
		return;
	}

	const df_explore_column* birthday = (const df_explore_column*)df_array_at(&columns,
	                                                                          (size_t)df_explore_column_of(8, 26));
	df_expect_u32_eq(t, 8u, birthday->years, "explore calendar: the birthday in eight years", __FILE__, __LINE__);
	df_expect_u32_eq(t, 10u, birthday->possible, "explore calendar: of the ten shown", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_explore_column_comes_back(birthday), "explore calendar: comes back", __FILE__,
	                  __LINE__);
	df_expect_u32_eq(t, 9u, birthday->items,
	                 "explore calendar: and its column lists it in every year, the folded one too", __FILE__, __LINE__);

	const df_explore_column* leap_day = (const df_explore_column*)df_array_at(&columns,
	                                                                          (size_t)df_explore_column_of(2, 29));
	df_expect_u32_eq(t, 3u, leap_day->possible, "explore calendar: 29 February is counted in leap years alone",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_explore_column_comes_back(leap_day),
	                  "explore calendar: so it comes back in every one", __FILE__, __LINE__);

	const df_explore_column* christmas_eve = (const df_explore_column*)df_array_at(&columns,
	                                                                               (size_t)df_explore_column_of(12,
	                                                                                                            24));
	df_expect_u32_eq(t, 9u, christmas_eve->possible,
	                 "explore calendar: a date still to come this year is not counted against it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_explore_column_comes_back(christmas_eve),
	                  "explore calendar: so seven of nine comes back", __FILE__, __LINE__);

	const df_explore_column* new_year = (const df_explore_column*)df_array_at(&columns,
	                                                                          (size_t)df_explore_column_of(1, 1));
	df_expect_u32_eq(t, 2u, new_year->years, "explore calendar: New Year in two years", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_explore_column_comes_back(new_year), "explore calendar: does not come back",
	                  __FILE__, __LINE__);

	for (int32_t column = 0; column < DF_EXPLORE_CALENDAR_COLUMNS; ++column)
	{
		int32_t month = 0;
		int32_t day = 0;
		df_explore_column_date(column, &month, &day);
		df_expect_i32_eq(t, column, df_explore_column_of(month, day), "explore calendar: a column is its date's",
		                 __FILE__, __LINE__);
		const df_explore_column* col = (const df_explore_column*)df_array_at(&columns, (size_t)column);
		const df_search col_s = df_explore_column_search(column);
		df_expect_u32_eq(t, col->items, count_listed_explore(&items, &col_s),
		                 "explore calendar: column lists what it counts", __FILE__, __LINE__);
	}

	uint32_t out_day = 0;
	df_expect_bool_eq(t, false, df_explore_column_day(2023, df_explore_column_of(2, 29), &out_day),
	                  "explore calendar: a common year has no 29 February", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_explore_column_day(2024, df_explore_column_of(2, 29), &out_day) &&
	                      out_day == df_explore_day(2024, 2, 29),
	                  "explore calendar: a leap year has", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_explore_column_day(2023, df_explore_column_of(3, 1), &out_day) &&
	                      out_day == df_explore_day(2023, 3, 1),
	                  "explore calendar: and 1 March is the day after 28 February in either", __FILE__, __LINE__);

	/* A day's picture, which its bubble shows, is one taken on it - the first item, the 2016 birthday's, here - and a
	   day with nothing taken has none. */
	const explore_test_item* first_item = (const explore_test_item*)df_array_at(&items, 0);
	df_expect_bool_eq(t, true,
	                  dd_string_eq(df_explore_model_day_picture(model, df_explore_day(2016, 8, 26)).path,
	                               first_item->path),
	                  "explore calendar: a day is pictured by what was taken on it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_explore_model_day_picture(model, df_explore_day(2016, 8, 27)).path.len == 0,
	                  "explore calendar: an empty day has no picture", __FILE__, __LINE__);

	df_array_free(&columns);
	df_explore_model_release(model);
	df_array_free(&items);
}

/* `person:"Anna"!` lists them - a year of theirs as `person:"Anna"! original:2025` - and the items face search only
   suggests them in apart, faintly. Their trips are the collection's that they were on, worked out from everyone's days:
   from hers alone, where most of her photos are from the trip, there would be none. */
static void should_count_a_persons_years_from_their_confirmed_and_named_items(dd_test* t)
{
	struct
	{
		df_search_matcher theirs;
		df_search_matcher listed;
		df_search reparsed;
		df_search their_search;
		df_search listed_search;
		df_search ys;
		df_search scoped_ys;
		df_search with_suggested;
		df_search ms;
		df_search scoped_ms;
		df_search ws;
		df_search scoped_ws;
		df_search ts;
		df_search scoped_ts;
		df_search ps;
		df_search scoped_ps;
		df_search ys2025;
		df_search year_search;
		df_search unscoped;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_array items;
	df_array_init(&items, sizeof(explore_test_item));

	/* Home: New South Wales, a photo every third day for three years, naming nobody. */
	for (uint32_t day = df_explore_day(2023, 1, 2); day <= df_explore_day(2025, 12, 28); day += 3)
	{
		add_explore_item(&items, "jpg", day, "Australia", "New South Wales", df_gps_empty());
	}

	/* Anna, named in her files with Jan on three days at home, and with Eva - and twice, by two regions - on six days
	   of the family's week in Croatia. */
	const uint32_t home_days[3] = {df_explore_day(2024, 3, 1), df_explore_day(2024, 9, 9), df_explore_day(2025, 2, 2)};
	for (size_t i = 0; i < 3; ++i)
	{
		explore_test_item* it = add_explore_item(&items, "jpg", home_days[i], "Australia", "New South Wales",
		                                         df_gps_empty());
		if (it != NULL)
		{
			it->file.metadata.people = df_interned_of(df_cs("Anna;Jan"));
		}
	}

	for (uint32_t day = df_explore_day(2025, 7, 5); day <= df_explore_day(2025, 7, 12); ++day)
	{
		for (int i = 0; i < 4; ++i)
		{
			explore_test_item* it = add_explore_item(&items, "jpg", day, "Croatia", "", df_gps_empty());
			if (it != NULL && i == 0 && day <= df_explore_day(2025, 7, 10))
			{
				it->file.metadata.people = df_interned_of(df_cs("Anna;Anna;Eva"));
			}
		}
	}

	/* A long weekend in Victoria she was not on. */
	for (uint32_t day = df_explore_day(2025, 4, 18); day <= df_explore_day(2025, 4, 20); ++day)
	{
		for (int i = 0; i < 3; ++i)
		{
			add_explore_item(&items, "jpg", day, "Australia", "Victoria", df_gps_empty());
		}
	}

	/* Face search: a video whose face is confirmed as her, and pictures it only suggests her in, four of them in a year
	   before anything names her. */
	explore_test_item* conf_item = add_explore_item(&items, "mp4", df_explore_day(2024, 12, 24), "Australia",
	                                                "New South Wales", df_gps_empty());
	const dd_string confirmed = conf_item != NULL ? conf_item->path : df_string_empty();

	const uint32_t sug_days[5] = {df_explore_day(2022, 6, 1), df_explore_day(2022, 6, 2), df_explore_day(2022, 8, 3),
	                              df_explore_day(2022, 11, 4), df_explore_day(2025, 3, 3)};
	dd_string suggested[5];
	for (size_t i = 0; i < 5; ++i)
	{
		explore_test_item* si = add_explore_item(&items, "jpg", sug_days[i], "Australia", "New South Wales",
		                                         df_gps_empty());
		suggested[i] = si != NULL ? si->path : df_string_empty();
	}

	df_overview* overview = make_test_overview();
	if (!df_expect_bool_eq(t, true, overview != NULL, "person's years: overview allocated", __FILE__, __LINE__))
	{
		df_array_free(&items);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	test_overview_add_person(overview, 1, df_cs("Anna"));
	test_overview_add_person(overview, 2, df_cs("Jan"));
	df_test_add_picture_person(overview, confirmed, 0, true);
	df_test_add_picture_person(overview, confirmed, 1, true);
	for (size_t i = 0; i < 5; ++i)
	{
		df_test_add_picture_person(overview, suggested[i], 0, false);
	}

	const df_overview* previous = df_faces_active_overview();
	df_faces_set_active_overview(overview);
	df_overview_release(overview);

	/* Each item marked as her searches list it, as her years are built from the collection. */
	df_explore_request request;
	df_explore_request_init(&request);
	request.today = df_explore_day(2025, 12, 31);
	request.person = df_intern(df_cs("Anna"));

	fixture_scratch->their_search = df_explore_person_search(df_cs("Anna"), false);
	fixture_scratch->listed_search = df_explore_person_search(df_cs("Anna"), true);
	(void)df_search_matcher_init(&fixture_scratch->theirs, &fixture_scratch->their_search, 0, NULL, NULL);
	(void)df_search_matcher_init(&fixture_scratch->listed, &fixture_scratch->listed_search, 0, NULL, NULL);

	for (size_t i = 0; i < items.count; ++i)
	{
		const explore_test_item* item = (const explore_test_item*)df_array_at(&items, i);
		df_explore_sample sample;
		if (!df_explore_sample_of(&item->file, item->path, &sample))
		{
			continue;
		}
		const df_search_result r_theirs = df_search_matcher_match_item(&fixture_scratch->theirs, item->path,
		                                                               &item->file);
		const df_search_result r_listed = df_search_matcher_match_item(&fixture_scratch->listed, item->path,
		                                                               &item->file);
		sample.scope = df_search_result_is_match(&r_theirs)   ? DF_EXPLORE_SCOPE_THEIRS
		               : df_search_result_is_match(&r_listed) ? DF_EXPLORE_SCOPE_SUGGESTED
		                                                      : DF_EXPLORE_SCOPE_OTHER;
		df_explore_sample* slot = (df_explore_sample*)df_array_push(&request.samples);
		if (slot != NULL)
		{
			*slot = sample;
		}
	}

	df_search_matcher_free(&fixture_scratch->theirs);
	df_search_matcher_free(&fixture_scratch->listed);

	const df_explore_model* model = df_build_explore_model(&request, NULL);
	df_explore_request_free(&request);

	if (!df_expect_bool_eq(t, true, model != NULL, "person's years: model built", __FILE__, __LINE__))
	{
		df_faces_set_active_overview(previous);
		df_overview_release(previous);
		df_array_free(&items);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_expect_u32_eq(t, 10u, df_explore_counts_total(&model->total),
	                 "person's years: her items are those a file or a confirmed face names her in, each once", __FILE__,
	                 __LINE__);
	df_expect_u32_eq(t, count_listed_explore(&items, &fixture_scratch->their_search),
	                 df_explore_counts_total(&model->total), "person's years: which her search lists", __FILE__,
	                 __LINE__);
	df_expect_u32_eq(t, 5u, model->suggested,
	                 "person's years: those face search only suggests her in are counted apart", __FILE__, __LINE__);
	df_expect_u32_eq(t,
	                 count_listed_explore(&items, &fixture_scratch->listed_search) -
	                     df_explore_counts_total(&model->total),
	                 model->suggested, "person's years: as her search with suggestions lists them besides", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 2022, model->first_year, "person's years: her years start with the first she is suggested in",
	                 __FILE__, __LINE__);

	const df_explore_year* year_2022 = NULL;
	for (size_t i = 0; i < model->years.count; ++i)
	{
		const df_explore_year* year = (const df_explore_year*)df_array_at(&model->years, i);
		fixture_scratch->ys = df_explore_year_search(year->year);
		fixture_scratch->scoped_ys = df_explore_scoped_search(df_cs("Anna"), &fixture_scratch->ys);
		df_expect_u32_eq(t, count_listed_explore(&items, &fixture_scratch->scoped_ys),
		                 df_explore_counts_total(&year->counts), "person's years: year lists what it counted of hers",
		                 __FILE__, __LINE__);

		fixture_scratch->with_suggested = df_explore_person_search(df_cs("Anna"), true);
		for (size_t ti = 0; ti < fixture_scratch->ys.term_count; ++ti)
		{
			(void)df_search_add_term(&fixture_scratch->with_suggested, &fixture_scratch->ys.terms[ti]);
		}
		const uint32_t sug_in = count_listed_explore(&items, &fixture_scratch->with_suggested) -
		                        count_listed_explore(&items, &fixture_scratch->scoped_ys);
		df_expect_u32_eq(t, sug_in, year->suggested, "person's years: and year what face search only suggests her in",
		                 __FILE__, __LINE__);

		if (year->year == 2022)
		{
			year_2022 = year;
		}
	}

	df_expect_bool_eq(t, true,
	                  year_2022 != NULL && df_explore_counts_is_empty(&year_2022->counts) && year_2022->suggested == 4u,
	                  "person's years: a year she is only suggested in is shown, faintly", __FILE__, __LINE__);

	for (size_t i = 0; i < model->months.count; ++i)
	{
		const df_explore_month* month = (const df_explore_month*)df_array_at(&model->months, i);
		fixture_scratch->ms = df_explore_month_search(month);
		fixture_scratch->scoped_ms = df_explore_scoped_search(df_cs("Anna"), &fixture_scratch->ms);
		df_expect_u32_eq(t, count_listed_explore(&items, &fixture_scratch->scoped_ms),
		                 df_explore_counts_total(&month->counts), "person's years: month lists what it counted of hers",
		                 __FILE__, __LINE__);
	}

	for (size_t i = 0; i < model->weeks.count; ++i)
	{
		const df_explore_week* week = (const df_explore_week*)df_array_at(&model->weeks, i);
		fixture_scratch->ws = df_explore_days_search(week->first_day, week->last_day);
		fixture_scratch->scoped_ws = df_explore_scoped_search(df_cs("Anna"), &fixture_scratch->ws);
		df_expect_u32_eq(t, count_listed_explore(&items, &fixture_scratch->scoped_ws),
		                 df_explore_counts_total(&week->counts), "person's years: a week lists what it counted of hers",
		                 __FILE__, __LINE__);
	}

	/* The collection's trip she was on, counting her items on it, and not the one she was not on. */
	if (df_expect_size_eq(t, 1u, model->trips.count, "person's years: the trip she was on, not the one she was not",
	                      __FILE__, __LINE__))
	{
		const df_explore_trip* croatia = (const df_explore_trip*)df_array_at(&model->trips, 0);
		df_expect_text_ieq(t, df_cs("Croatia"), df_cs(croatia->place.name),
		                   "person's years: the collection's trip, though most of her photos are from it", __FILE__,
		                   __LINE__);
		df_expect_u32_eq(t, df_explore_day(2025, 7, 5), croatia->first_day,
		                 "person's years: its days are the collection's", __FILE__, __LINE__);
		df_expect_u32_eq(t, 6u, croatia->count, "person's years: counting her items on it", __FILE__, __LINE__);
		fixture_scratch->ts = df_explore_trip_search(croatia);
		fixture_scratch->scoped_ts = df_explore_scoped_search(df_cs("Anna"), &fixture_scratch->ts);
		df_expect_u32_eq(t, count_listed_explore(&items, &fixture_scratch->scoped_ts), croatia->count,
		                 "person's years: which its search narrowed to her lists", __FILE__, __LINE__);

		for (size_t i = 0; i < model->year_places.count; ++i)
		{
			const df_explore_year_place* place = (const df_explore_year_place*)df_array_at(&model->year_places, i);
			fixture_scratch->ps = df_explore_year_place_search(place);
			fixture_scratch->scoped_ps = df_explore_scoped_search(df_cs("Anna"), &fixture_scratch->ps);
			df_expect_u32_eq(t, count_listed_explore(&items, &fixture_scratch->scoped_ps), place->count,
			                 "person's years: year place lists what it counted of hers", __FILE__, __LINE__);
		}

		/* A year of hers opens as her confirmed term and the year, which reads back as it is written. */
		fixture_scratch->ys2025 = df_explore_year_search(2025);
		fixture_scratch->year_search = df_explore_scoped_search(df_cs("Anna"), &fixture_scratch->ys2025);
		const df_search_term* first = &fixture_scratch->year_search.terms[0];
		df_expect_bool_eq(t, true,
		                  first->key == DF_PROP_PERSON && first->confirmed_person &&
		                      dd_string_eq(first->text, df_cs("Anna")),
		                  "person's years: her term first: person:\"Anna\"! original:2025", __FILE__, __LINE__);
		uint8_t fmt_buf[1024];
		const dd_string formatted = df_search_format_terms(&fixture_scratch->year_search,
		                                                   dd_slice_of(fmt_buf, sizeof fmt_buf));
		(void)df_search_parse(formatted, &fixture_scratch->reparsed);
		bool terms_equal = fixture_scratch->reparsed.term_count == fixture_scratch->year_search.term_count;
		for (size_t ti = 0; ti < fixture_scratch->year_search.term_count && terms_equal; ++ti)
		{
			terms_equal = df_search_term_eq(&fixture_scratch->reparsed.terms[ti],
			                                &fixture_scratch->year_search.terms[ti]);
		}
		df_expect_bool_eq(t, true, terms_equal, "person's years: which reads back as it is written", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs("Anna"), df_explore_person_of(&fixture_scratch->year_search),
		                   "person's years: and names her", __FILE__, __LINE__);
		fixture_scratch->unscoped = df_explore_scoped_search(df_string_empty(), &fixture_scratch->ys2025);
		df_expect_bool_eq(t, true, df_search_eq(&fixture_scratch->unscoped, &fixture_scratch->ys2025),
		                  "person's years: the whole collection's searches are as they were", __FILE__, __LINE__);
	}

	df_explore_model_release(model);
	df_faces_set_active_overview(previous);
	df_overview_release(previous);
	df_array_free(&items);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* docs/product.md#explore: the people most often with a person, by the items of theirs that hold them too - each once
   an item however many of its faces or regions name them - the most first and then by name; nobody is their own. */
static void should_rank_the_people_most_often_with_a_person(dd_test* t)
{
	const dd_string p0[3] = {df_cs("Anna"), df_cs("Jan"), df_cs("Eva")};
	const dd_string p1[3] = {df_cs("Anna"), df_cs("eva"), df_cs("Eva")};
	const dd_string p2[2] = {df_cs("anna"), df_cs("Jan")};
	const dd_string p3[2] = {df_cs("Anna"), df_cs("Bob")};
	const dd_string p4[3] = {df_cs("Anna"), df_cs("Eva"), df_cs("Zoe")};
	const dd_string p5[1] = {df_cs("Zoe")};

	const df_explore_held_people items[6] = {
		{df_explore_day(2025, 1, 2), {p0, 3}}, {df_explore_day(2025, 1, 2), {p1, 3}},
		{df_explore_day(2024, 5, 1), {p2, 2}}, {df_explore_day(2023, 5, 1), {p3, 2}},
		{df_explore_day(2025, 3, 1), {p4, 3}}, {df_explore_day(2025, 3, 2), {p5, 1}},
	};

	df_array companions;
	df_array_init(&companions, sizeof(df_explore_companion));
	(void)df_explore_companions((df_explore_held_people_view){items, 6}, df_cs("Anna"), 3, &companions);

	if (df_expect_size_eq(t, 3u, companions.count, "person's companions: no more of them than asked for", __FILE__,
	                      __LINE__))
	{
		const df_explore_companion* c0 = (const df_explore_companion*)df_array_at(&companions, 0);
		const df_explore_companion* c1 = (const df_explore_companion*)df_array_at(&companions, 1);
		const df_explore_companion* c2 = (const df_explore_companion*)df_array_at(&companions, 2);

		df_expect_text_ieq(t, df_cs("Eva"), c0->name, "person's companions: the most often with her first", __FILE__,
		                   __LINE__);
		df_expect_u32_eq(t, 3u, c0->items, "person's companions: an item once however many of its faces name them",
		                 __FILE__, __LINE__);
		df_expect_size_eq(t, 2u, c0->days.count, "person's companions: on the days of those items, each once", __FILE__,
		                  __LINE__);
		df_expect_text_ieq(t, df_cs("Jan"), c1->name, "person's companions: of two as often, by name", __FILE__,
		                   __LINE__);
		df_expect_text_ieq(t, df_cs("Zoe"), c2->name, "person's companions: then the next", __FILE__, __LINE__);

		bool self_found = false;
		for (size_t i = 0; i < companions.count; ++i)
		{
			const df_explore_companion* c = (const df_explore_companion*)df_array_at(&companions, i);
			if (df_text_ieq(c->name, df_cs("Anna")))
			{
				self_found = true;
			}
		}
		df_expect_bool_eq(t, false, self_found, "person's companions: nobody is their own companion", __FILE__,
		                  __LINE__);

		const df_search shared = df_explore_companion_search(df_cs("Anna"), c0);
		bool all_confirmed = shared.term_count == 2;
		for (size_t i = 0; i < shared.term_count && all_confirmed; ++i)
		{
			if (shared.terms[i].key != DF_PROP_PERSON || !shared.terms[i].confirmed_person)
			{
				all_confirmed = false;
			}
		}
		df_expect_bool_eq(
			t, true, all_confirmed,
			"person's companions: what they share lists both, confirmed or named: person:\"Anna\"! person:\"Eva\"!",
			__FILE__, __LINE__);
	}

	for (size_t i = 0; i < companions.count; ++i)
	{
		df_explore_companion_free((df_explore_companion*)df_array_at(&companions, i));
	}
	df_array_free(&companions);
}

/* The globe gathers places into cells about a marker across at the scale it is seen at: zoomed out, a city and
   the next one share a marker; zoomed in, they part. */
static void should_cluster_explore_places_by_scale(dd_test* t)
{
	df_explore_request request;
	df_explore_request_init(&request);
	request.today = df_explore_day(2025, 12, 31);

	const df_gps pts[3] = {{-33.87, 151.21}, {-34.42, 150.89}, {45.81, 15.98}};
	const int counts[3] = {5, 3, 2};
	for (size_t p = 0; p < 3; ++p)
	{
		for (int i = 0; i < counts[p]; ++i)
		{
			df_explore_sample* sample = (df_explore_sample*)df_array_push(&request.samples);
			if (sample != NULL)
			{
				memset(sample, 0, sizeof *sample);
				sample->day = df_explore_day(2025, 3, 1) + (uint32_t)i;
				sample->kind = DF_EXPLORE_KIND_PHOTO;
				sample->rank = 1;
				sample->coordinate = df_gps_make(pts[p].latitude + (double)i * 0.001, pts[p].longitude);
				char path_buf[64];
				const int n = snprintf(path_buf, sizeof path_buf, "c:\\places\\%.2f-%d.jpg", pts[p].latitude, i);
				sample->path = df_intern(dd_string_make((const uint8_t*)path_buf, n > 0 ? (size_t)n : 0));
			}
		}
	}

	const df_explore_model* model = df_build_explore_model(&request, NULL);
	df_explore_request_free(&request);
	if (!df_expect_bool_eq(t, true, model != NULL, "explore clusters: model built", __FILE__, __LINE__))
	{
		return;
	}
	df_expect_size_eq(t, 10u, model->located.count, "explore clusters: every located item is placed", __FILE__,
	                  __LINE__);

	/* A refused cell, index or output allocation must never publish a partial map. */
	const uint64_t live = t->tally.live_count;
	for (uint64_t i = 1; i <= 32; ++i)
	{
		df_explore_clusters result;
		df_explore_clusters_init(&result);
		const uint64_t refused = t->tally.refused;
		dd_tally_refuse_nth(&t->tally, i);
		const dd_status status = df_cluster_explore_model(model, df_explore_cluster_level(300.0), &result);
		dd_tally_refuse_nth(&t->tally, 0);
		df_explore_clusters_free(&result);
		DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
		if (t->tally.refused == refused)
		{
			DD_EXPECT_OK(t, status);
			break;
		}
		DD_EXPECT(t, status == DD_NO_MEMORY);
	}

	df_explore_clusters far;
	df_explore_clusters near;
	df_explore_clusters_init(&far);
	df_explore_clusters_init(&near);
	(void)df_cluster_explore_model(model, df_explore_cluster_level(300.0), &far);
	(void)df_cluster_explore_model(model, df_explore_cluster_level(300.0 * 1024.0), &near);

	df_expect_bool_eq(t, true, near.level > far.level, "explore clusters: zooming in asks for finer cells", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 2u, far.clusters.count, "explore clusters: seen whole, Sydney and Wollongong are one place",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 3u, near.clusters.count, "explore clusters: zoomed in, they part", __FILE__, __LINE__);

	const df_explore_clusters* both[2] = {&far, &near};
	for (size_t bi = 0; bi < 2; ++bi)
	{
		const df_explore_clusters* clusters = both[bi];
		uint32_t total = 0;
		for (size_t i = 0; i < clusters->clusters.count; ++i)
		{
			const df_explore_cluster* c = (const df_explore_cluster*)df_array_at(&clusters->clusters, i);
			DD_EXPECT_EQ_U64(t, df_explore_day(2025, 3, 1), c->first_day);
			DD_EXPECT_EQ_U64(t, df_explore_day(2025, 3, c->count == 8 ? 5 : (int32_t)c->count), c->last_day);
			total += c->count;
		}
		df_expect_u32_eq(t, 10u, total, "explore clusters: every item is in exactly one cluster", __FILE__, __LINE__);

		uint32_t counted[8] = {0};
		for (size_t i = 0; i < clusters->of_located.count; ++i)
		{
			const uint32_t idx = *(const uint32_t*)df_array_at(&clusters->of_located, i);
			if (idx < 8u)
			{
				counted[idx] += 1;
			}
		}
		for (size_t i = 0; i < clusters->clusters.count; ++i)
		{
			const df_explore_cluster* c = (const df_explore_cluster*)df_array_at(&clusters->clusters, i);
			df_expect_u32_eq(t, c->count, counted[i], "explore clusters: and each item says which", __FILE__, __LINE__);
		}
	}

	df_explore_clusters_free(&far);
	df_explore_clusters_free(&near);
	df_explore_model_release(model);
}

static void should_build_aggregate_location_matrix(dd_test* t)
{
	df_location_matrix_params params = df_location_matrix_params_default();
	params.zoom = 16;
	params.cell_size = 44;
	params.min_latitude = -60.0;
	params.min_longitude = -30.0;
	params.max_latitude = 60.0;
	params.max_longitude = 170.0;

	df_location_matrix matrix;
	df_location_matrix_init(&matrix, &params);
	const df_gps prague1 = df_gps_make(50.0755, 14.4378);
	const df_gps prague2 = df_gps_make(50.0756, 14.4379);
	const df_gps sydney = df_gps_make(-33.8688, 151.2093);
	const df_gps excluded_by_bounds = df_gps_make(64.1466, -21.9426);

	(void)df_location_matrix_add(&matrix, df_cs("c:\\b.jpg"), prague2, true, 5);
	(void)df_location_matrix_add(&matrix, df_cs("c:\\sydney.jpg"), sydney, true, 0);
	(void)df_location_matrix_add(&matrix, df_cs("c:\\a.jpg"), prague1, true, 3);
	(void)df_location_matrix_add(&matrix, df_cs("c:\\reykjavik.jpg"), excluded_by_bounds, true, 5);
	(void)df_location_matrix_finalize(&matrix);

	df_expect_size_eq(t, 2u, matrix.cells.count, "location matrix: only occupied in-bounds cells are stored", __FILE__,
	                  __LINE__);

	const ld_point target_cell = df_location_matrix_params_cell(&matrix.params, prague1);
	const df_location_matrix_cell* prague = NULL;
	for (size_t i = 0; i < matrix.cells.count; ++i)
	{
		const df_location_matrix_cell* c = (const df_location_matrix_cell*)df_array_at(&matrix.cells, i);
		if (c->index.x == target_cell.x && c->index.y == target_cell.y)
		{
			prague = c;
			break;
		}
	}
	if (df_expect_bool_eq(t, true, prague != NULL, "location matrix: nearby items share a cell", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, 2u, prague->count, "location matrix: cell retains the item count", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("b.jpg"), sys_path_file_name(prague->representative_path),
		                   "location matrix: high-rated media is representative", __FILE__, __LINE__);
		df_expect_f64_eq(t, 50.07555, prague->centroid.latitude, "location matrix: cell coordinate is the centroid",
		                 __FILE__, __LINE__);
		df_expect_f64_eq(t, 50.0755, prague->min_latitude, "location matrix: cell retains minimum latitude", __FILE__,
		                 __LINE__);
		df_expect_f64_eq(t, 14.4379, prague->max_longitude, "location matrix: cell retains maximum longitude", __FILE__,
		                 __LINE__);
	}
	df_location_matrix_free(&matrix);

	df_location_matrix_params def_params = df_location_matrix_params_default();
	df_location_matrix ranked;
	df_location_matrix_init(&ranked, &def_params);
	(void)df_location_matrix_add(&ranked, df_cs("c:\\0.txt"), prague1, false, 5);
	(void)df_location_matrix_add(&ranked, df_cs("c:\\a.jpg"), prague1, true, 3);
	(void)df_location_matrix_add(&ranked, df_cs("c:\\b.jpg"), prague1, true, 5);
	(void)df_location_matrix_finalize(&ranked);
	if (df_expect_bool_eq(t, true, ranked.cells.count > 0, "location matrix: ranked has cells", __FILE__, __LINE__))
	{
		const df_location_matrix_cell* c0 = (const df_location_matrix_cell*)df_array_at(&ranked.cells, 0);
		df_expect_text_ieq(t, df_cs("b.jpg"), sys_path_file_name(c0->representative_path),
		                   "location matrix: rated visual media outranks non-visual and lower-rated items", __FILE__,
		                   __LINE__);
	}
	df_location_matrix_free(&ranked);

	df_location_matrix_params sidebar_params = df_location_matrix_params_default();
	sidebar_params.projection = DF_LOCATION_MATRIX_HEAT_MAP;
	sidebar_params.area_cell_span = 4;
	const ld_point heat_cell = df_location_heat_map_calc_loc(prague1);
	const ld_point sidebar_cell = df_location_matrix_params_cell(&sidebar_params, prague1);
	df_expect_i32_eq(t, heat_cell.x / 4 * 4, sidebar_cell.x, "location matrix: fixed projection aligns horizontally",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, heat_cell.y / 4 * 4, sidebar_cell.y, "location matrix: fixed projection aligns vertically",
	                 __FILE__, __LINE__);
}

static df_index_file make_rep_file(const char* name, int16_t rating)
{
	df_index_file result;
	memset(&result, 0, sizeof result);
	result.name = df_interned_of(df_cs(name));
	result.ft = df_files_file_type_from_name(df_interned_text(result.name));
	result.has_metadata = true;
	result.metadata = df_item_metadata_empty();
	result.metadata.rating = rating;
	return result;
}

static void should_select_thumbnail_representatives_while_counting(dd_test* t)
{
	struct
	{
		df_date_histogram dates;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const df_index_file text = make_rep_file("0.txt", 5);
	const df_index_file ordinary_photo = make_rep_file("a.jpg", 3);
	const df_index_file rated_photo = make_rep_file("b.jpg", 5);

	df_file_group_histogram first;
	memset(&first, 0, sizeof first);
	df_file_group_histogram_record_file(&first, &text, df_cs("c:\\0.txt"),
	                                    df_thumbnail_representative_rank(&text, &text.metadata));
	df_file_group_histogram_record_file(&first, &ordinary_photo, df_cs("c:\\a.jpg"),
	                                    df_thumbnail_representative_rank(&ordinary_photo, &ordinary_photo.metadata));
	df_expect_text_ieq(t, df_cs("a.jpg"), sys_path_file_name(first.representative_path),
	                   "summary thumbnail: visual media outranks non-thumbnail files", __FILE__, __LINE__);

	df_file_group_histogram second;
	memset(&second, 0, sizeof second);
	df_file_group_histogram_record_file(&second, &rated_photo, df_cs("c:\\b.jpg"),
	                                    df_thumbnail_representative_rank(&rated_photo, &rated_photo.metadata));
	df_file_group_histogram_add(&first, &second);
	df_expect_text_ieq(t, df_cs("b.jpg"), sys_path_file_name(first.representative_path),
	                   "summary thumbnail: rated media survives histogram merge", __FILE__, __LINE__);

	memset(&fixture_scratch->dates, 0, sizeof fixture_scratch->dates);
	df_date_histogram_record_representative(&fixture_scratch->dates, 0, &ordinary_photo, df_cs("c:\\a.jpg"));
	df_date_histogram_record_representative(&fixture_scratch->dates, 0, &rated_photo, df_cs("c:\\b.jpg"));
	df_expect_text_ieq(t, df_cs("b.jpg"), sys_path_file_name(fixture_scratch->dates.representative_paths[0]),
	                   "summary thumbnail: date bucket prioritises rated media", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* ---- Gazetteer lookup ---------------------------------------------------------------------------------------- */

static bool auto_complete_top_str(df_location_cache* locations, const char* query, df_gps default_loc,
                                  dd_slice_u8 out_buf, dd_string* out_str)
{
	df_array matches;
	df_array_init(&matches, sizeof(df_location_match));
	(void)df_location_cache_auto_complete(locations, df_cs(query), 8, default_loc, &matches);
	bool ok = false;
	if (matches.count > 0)
	{
		const df_location_match* m = (const df_location_match*)df_array_at(&matches, 0);
		*out_str = df_location_str(&m->location, out_buf);
		ok = true;
	}
	df_array_free(&matches);
	return ok;
}

static bool auto_complete_has_place_country(df_location_cache* locations, const char* query, uint32_t max_res,
                                            df_gps default_loc, const char* place, const char* country,
                                            size_t* out_count)
{
	df_array matches;
	df_array_init(&matches, sizeof(df_location_match));
	(void)df_location_cache_auto_complete(locations, df_cs(query), max_res, default_loc, &matches);
	if (out_count != NULL)
	{
		*out_count = matches.count;
	}
	bool found = false;
	for (size_t i = 0; i < matches.count; ++i)
	{
		const df_location_match* m = (const df_location_match*)df_array_at(&matches, i);
		if (df_text_ieq(m->location.place, df_cs(place)) &&
		    (country == NULL || df_text_ieq(m->location.country, df_cs(country))))
		{
			found = true;
			break;
		}
	}
	df_array_free(&matches);
	return found;
}

static void should_list_every_place_once_in_the_lookup_tables(dd_test* t)
{
	df_location_cache* locations = df_test_locations();
	const df_kd_payload* places = (const df_kd_payload*)locations->coords.payloads.p;
	const size_t place_count = locations->coords.payloads.count;
	const uint32_t* by_id = (const uint32_t*)locations->locations_by_id.p;

	df_expect_bool_eq(t, true, place_count > 0 && locations->locations_by_id.count == place_count,
	                  "every place is listed by id", __FILE__, __LINE__);
	bool ordered = true;
	for (size_t i = 1; i < locations->locations_by_id.count; ++i)
	{
		ordered = ordered && places[by_id[i - 1]].id <= places[by_id[i]].id;
	}
	df_expect_bool_eq(t, true, ordered, "the id list is in id order after the tree reorders the places", __FILE__,
	                  __LINE__);

	const df_location_ngram_run* runs = (const df_location_ngram_run*)locations->ngram_runs.p;
	const uint32_t* offsets = (const uint32_t*)locations->ngram_places.p;
	const size_t run_count = locations->ngram_runs.count;
	bool unique = run_count > 1 && runs[0].first == 0 && runs[run_count - 1].first == locations->ngram_places.count;
	for (size_t r = 0; unique && r + 1 < run_count; ++r)
	{
		unique = runs[r].first < runs[r + 1].first;
		for (uint32_t i = runs[r].first + 1u; unique && i < runs[r + 1].first; ++i)
		{
			unique = offsets[i - 1] < offsets[i];
		}
	}
	df_expect_bool_eq(t, true, unique, "each run of names holds its places once, in order", __FILE__, __LINE__);
}

static void should_find_location(dd_test* t)
{
	struct
	{
		df_search boulder_city_search;
		df_search_matcher boulder_city_matcher;
		uint8_t ac_buf[DF_LINE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_location_cache* locations = df_test_locations();
	const df_gps default_location = df_gps_make(51.5255317687988, -0.116743430495262); /* London */

	const df_location city_london = df_location_cache_find_by_id(locations, 2643741);
	df_expect_text_ieq(t, df_cs("City of London"), city_london.place, "City", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, city_london.population > 0.0, "City population", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("King of Prussia"), df_location_cache_find_by_id(locations, 5196220).place, "City",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("London"), df_location_cache_find_largest(locations, 51.3, -0.5, 51.7, 0.3).place,
	                   "largest population center inside photo bounds", __FILE__, __LINE__);

	const df_gps boulder_city_coord = df_gps_make(35.9786, -114.8325);
	df_expect_text_ieq(t, df_cs("Boulder City"),
	                   df_location_cache_find_closest(locations, boulder_city_coord.latitude,
	                                                  boulder_city_coord.longitude, NULL)
	                       .place,
	                   "Boulder City reverse geocode", __FILE__, __LINE__);

	df_index_file boulder_city_file;
	memset(&boulder_city_file, 0, sizeof boulder_city_file);
	boulder_city_file.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	boulder_city_file.has_metadata = true;
	boulder_city_file.metadata = df_item_metadata_empty();
	boulder_city_file.metadata.coordinate = boulder_city_coord;
	boulder_city_file.metadata.location_state = df_interned_of(df_cs("Nevada"));
	boulder_city_file.metadata.location_country = df_interned_of(df_cs("United States"));

	(void)df_search_parse(df_cs("loc:\"Boulder City\""), &fixture_scratch->boulder_city_search);
	(void)df_search_matcher_init(&fixture_scratch->boulder_city_matcher, &fixture_scratch->boulder_city_search,
	                             utc_now_days(), locations, NULL);
	const df_search_result bc_res = df_search_matcher_match_item(&fixture_scratch->boulder_city_matcher,
	                                                             df_string_empty(), &boulder_city_file);
	df_expect_bool_eq(t, true, df_search_result_is_match(&bc_res),
	                  "loc place uses map reverse geocode when stored place is empty", __FILE__, __LINE__);
	df_search_matcher_free(&fixture_scratch->boulder_city_matcher);

	/* docs/locations.md#location-search: a prediction is labelled at its qualification level, not always fully. */
	dd_string ac_str = df_string_empty();
	df_expect_bool_eq(t, true,
	                  auto_complete_top_str(locations, "london", default_location,
	                                        dd_slice_of(fixture_scratch->ac_buf, sizeof fixture_scratch->ac_buf),
	                                        &ac_str) &&
	                      df_text_ieq(df_cs("London, United Kingdom"), ac_str),
	                  "City: london", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  auto_complete_top_str(locations, "london canada", default_location,
	                                        dd_slice_of(fixture_scratch->ac_buf, sizeof fixture_scratch->ac_buf),
	                                        &ac_str) &&
	                      df_text_ieq(df_cs("London, Canada"), ac_str),
	                  "City: london canada", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  auto_complete_top_str(locations, "armid aust", default_location,
	                                        dd_slice_of(fixture_scratch->ac_buf, sizeof fixture_scratch->ac_buf),
	                                        &ac_str) &&
	                      df_text_ieq(df_cs("Armidale"), ac_str),
	                  "City: armid aust", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  auto_complete_top_str(locations, "birm gb", default_location,
	                                        dd_slice_of(fixture_scratch->ac_buf, sizeof fixture_scratch->ac_buf),
	                                        &ac_str) &&
	                      df_text_ieq(df_cs("Birmingham, United Kingdom"), ac_str),
	                  "City: birm gb", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  auto_complete_top_str(locations, "king pru usa", default_location,
	                                        dd_slice_of(fixture_scratch->ac_buf, sizeof fixture_scratch->ac_buf),
	                                        &ac_str) &&
	                      df_text_ieq(df_cs("King of Prussia"), ac_str),
	                  "City: king pru usa", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  auto_complete_top_str(locations, "king of prussia pennsylvania", default_location,
	                                        dd_slice_of(fixture_scratch->ac_buf, sizeof fixture_scratch->ac_buf),
	                                        &ac_str) &&
	                      df_text_ieq(df_cs("King of Prussia"), ac_str),
	                  "State: king of prussia pennsylvania", __FILE__, __LINE__);

	df_array czech_matches;
	df_array_init(&czech_matches, sizeof(df_location_match));
	(void)df_location_cache_auto_complete(locations, df_cs("cz"), 8, default_location, &czech_matches);
	if (df_expect_bool_eq(t, true, czech_matches.count > 0, "country code produces location predictions", __FILE__,
	                      __LINE__))
	{
		const df_location_match* m0 = (const df_location_match*)df_array_at(&czech_matches, 0);
		df_expect_text_ieq(t, df_cs("Czechia"), m0->location.country, "CZ predicts Czechia", __FILE__, __LINE__);
	}
	df_array_free(&czech_matches);

	size_t short_local_count = 0;
	df_expect_bool_eq(t, true,
	                  auto_complete_has_place_country(locations, "bi", 4, default_location, "Birmingham",
	                                                  "United Kingdom", &short_local_count),
	                  "short prefixes include local places by canonical country code", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, short_local_count <= 4u, "short completion honours the result cap", __FILE__, __LINE__);

	df_expect_bool_eq(t, false,
	                  auto_complete_has_place_country(locations, "ar", 8, default_location, "Armidale", NULL, NULL),
	                  "short prefixes still suppress non-local place matches", __FILE__, __LINE__);

	/* Issue #119: the displayed place and country names follow the selected UI language. */
	df_location_cache_set_display_language(locations, df_cs("de"));
	const df_location munich_de = df_location_cache_find_by_id(locations, 2867714);
	df_expect_text_ieq(t, df_cs("M\xC3\xBCnchen"), munich_de.place, "German place", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Deutschland"), munich_de.country, "German country", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  auto_complete_has_place_country(locations, "bi", 4, default_location, "Birmingham",
	                                                  "Vereinigtes K\xC3\xB6nigreich", NULL),
	                  "localized display names do not break short local completion", __FILE__, __LINE__);

	df_location_cache_set_display_language(locations, df_cs("es"));
	const df_location munich_es = df_location_cache_find_by_id(locations, 2867714);
	df_expect_text_ieq(t, df_cs("M\xC3\xBAnich"), munich_es.place, "Spanish place", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Alemania"), munich_es.country, "Spanish country", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  auto_complete_has_place_country(locations, "bi", 4, default_location, "Birmingham", "Reino Unido",
	                                                  NULL),
	                  "a second localized display language still completes local short prefixes", __FILE__, __LINE__);

	df_location_cache_set_display_language(locations, df_cs("zh"));
	const df_location munich_zh = df_location_cache_find_by_id(locations, 2867714);
	df_expect_text_ieq(t, df_cs("\xE6\x85\x95\xE5\xB0\xBC\xE9\xBB\x91"), munich_zh.place, "Chinese place", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("\xE5\xBE\xB7\xE5\x9B\xBD"), munich_zh.country, "Chinese country", __FILE__, __LINE__);

	/* Issue #119 regression guard: find_country() feeds the map/heat-map country grouping whose
	   label doubles as a SEARCH term. It must stay canonical (English) regardless of display language. */
	const df_country_loc grouping = df_location_cache_find_country(locations, 48.137, 11.575);
	df_expect_text_ieq(t, df_cs("Germany"), grouping.name,
	                   "Country grouping key stays canonical while display is localized", __FILE__, __LINE__);

	df_country_loc combined_country = df_country_loc_empty();
	const df_location combined_location = df_location_cache_find_closest(locations, 48.137, 11.575, &combined_country);
	df_expect_text_ieq(t, df_cs("\xE6\x85\x95\xE5\xB0\xBC\xE9\xBB\x91"), combined_location.place,
	                   "Combined lookup keeps localized place", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Germany"), combined_country.name,
	                   "Combined lookup keeps canonical country grouping key", __FILE__, __LINE__);

	df_location_cache_set_display_language(locations, df_cs("xx"));
	const df_location munich_default = df_location_cache_find_by_id(locations, 2867714);
	df_expect_text_ieq(t, df_cs("Munich"), munich_default.place, "Unknown language falls back", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Germany"), munich_default.country, "Default country", __FILE__, __LINE__);

	df_location_cache_set_display_language(locations, df_cs("en"));
	df_expect_text_ieq(t, df_cs("Munich"), df_location_cache_find_by_id(locations, 2867714).place, "English name",
	                   __FILE__, __LINE__);

	df_location_cache_set_display_language(locations, df_string_empty());
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_return_no_place_for_empty_location_lookup(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);

	const df_location closest = df_location_cache_find_closest(&locations, 0.0, 0.0, NULL);
	df_expect_bool_eq(t, true, closest.place.len == 0, "empty gazetteer has no closest place", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0u, closest.id, "empty gazetteer has no closest id", __FILE__, __LINE__);

	const double nan_val = strtod("NAN", NULL);
	const df_location invalid = df_location_cache_find_closest(&locations, nan_val, 0.0, NULL);
	df_expect_bool_eq(t, true, invalid.place.len == 0, "invalid lookup has no closest place", __FILE__, __LINE__);

	const df_country_loc country = df_location_cache_find_country(&locations, nan_val, 0.0);
	df_expect_u32_eq(t, 0u, country.code, "invalid country lookup has no country code", __FILE__, __LINE__);

	df_location_cache_free(&locations);
}

static void should_find_places_across_the_antimeridian_and_poles(dd_test* t)
{
	df_location_cache* locations = df_test_locations();

	const df_location seam = df_location_cache_find_closest(locations, 66.323, 179.9, NULL);
	df_expect_text_ieq(t, df_cs("Egvekinot"), seam.place, "nearest lookup wraps across the antimeridian", __FILE__,
	                   __LINE__);

	const df_located_place attributed = df_location_cache_find_attributed(locations, 66.323, 179.9, NULL);
	df_expect_text_ieq(t, df_cs("Egvekinot"), attributed.nearest.place,
	                   "attribution starts from the wrapped nearest place", __FILE__, __LINE__);

	df_expect_f64_eq(t, 180.0, df_location_longitude_span_degrees(89.9, 100.0),
	                 "a polar attribution radius conservatively spans every longitude", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_location_longitude_span_degrees(0.0, 100.0) < 1.0,
	                  "ordinary midlatitude bounds stay narrow", __FILE__, __LINE__);
}

/* Records are read back through a mapping that load_index drops and rebuilds, and the index is
   appended to rather than assigned, so a reload is the case where both a stale mapping and a
   doubled index would first show up. */
static void should_reload_location_index(dd_test* t)
{
	df_location_cache* locations = df_test_locations();
	const df_gps default_location = df_gps_make(51.5255317687988, -0.116743430495262);

	df_array before;
	df_array_init(&before, sizeof(df_location_match));
	(void)df_location_cache_auto_complete(locations, df_cs("london"), 8, default_location, &before);
	const size_t before_count = before.count;
	df_array_free(&before);
	df_expect_bool_eq(t, true, before_count > 0, "predictions before reload", __FILE__, __LINE__);

	const dd_allocator* saved = df_alloc();
	df_alloc_use(df_alloc_process());
	df_location_cache_load_index(locations);
	df_alloc_use(saved);

	df_expect_bool_eq(t, true, df_location_cache_is_index_loaded(locations), "index is loaded again after a reload",
	                  __FILE__, __LINE__);

	df_expect_text_ieq(t, df_cs("City of London"), df_location_cache_find_by_id(locations, 2643741).place,
	                   "id lookup survives a reload", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("London"), df_location_cache_find_largest(locations, 51.3, -0.5, 51.7, 0.3).place,
	                   "bounds lookup survives a reload", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Boulder City"),
	                   df_location_cache_find_closest(locations, 35.9786, -114.8325, NULL).place,
	                   "reverse geocode survives a reload", __FILE__, __LINE__);

	df_array after;
	df_array_init(&after, sizeof(df_location_match));
	(void)df_location_cache_auto_complete(locations, df_cs("london"), 8, default_location, &after);
	df_expect_size_eq(t, before_count, after.count, "reload does not change the number of predictions", __FILE__,
	                  __LINE__);
	if (after.count > 0)
	{
		const df_location_match* m0 = (const df_location_match*)df_array_at(&after, 0);
		uint8_t str_buf[DF_LINE_CAP];
		const dd_string s = df_location_str(&m0->location, dd_slice_of(str_buf, sizeof str_buf));
		df_expect_text_ieq(t, df_cs("London, United Kingdom"), s, "reload keeps the top prediction", __FILE__,
		                   __LINE__);
	}
	df_array_free(&after);
	df_location_cache_set_display_language(locations, df_string_empty());
}

static void should_find_closest_location(dd_test* t)
{
	if (df_debug_build())
	{
		dd_test_skip(t, "release-only test");
		return;
	}

	df_location_cache* locations = df_test_locations();

	df_expect_text_ieq(t, df_cs("Bread Street"),
	                   df_location_cache_find_closest(locations, 51.5142, -000.0985, NULL).place, "City", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Armidale"), df_location_cache_find_closest(locations, -30.515, 151.665, NULL).place,
	                   "City", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Johannesburg"),
	                   df_location_cache_find_closest(locations, -26.204444, 28.045556, NULL).place, "City", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Santiago"), df_location_cache_find_closest(locations, -33.45, -70.666667, NULL).place,
	                   "City", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Eastern Parkway"),
	                   df_location_cache_find_closest(locations, 40.664167, -73.938611, NULL).place, "City", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Beijing"),
	                   df_location_cache_find_closest(locations, 39.913889, 116.391667, NULL).place, "City", __FILE__,
	                   __LINE__);
}

static void should_offset_localized_name(dd_test* t)
{
	/* Issue #119: bit unset (or no language selected) resolves to the default name (offset 0). */
	df_expect_i32_eq(t, 0, df_location_localized_name_offset(0u, 2), "no bits set", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_location_localized_name_offset(0x2u, 2), "requested bit unset", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, df_location_localized_name_offset(0xFFFFFFFFu, -1), "no language selected", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 0, df_location_localized_name_offset(0xFFFFFFFFu, 32), "bit out of range", __FILE__, __LINE__);

	/* Only the requested bit set -> first localized name (offset 1). */
	df_expect_i32_eq(t, 1, df_location_localized_name_offset(0x1u, 0), "first bit", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_location_localized_name_offset(0x4u, 2), "single higher bit", __FILE__, __LINE__);

	/* Lower set bits push the localized name further along, one column per earlier name. */
	df_expect_i32_eq(t, 2, df_location_localized_name_offset(0x5u, 2), "one lower bit", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_location_localized_name_offset(0x7u, 2), "two lower bits", __FILE__, __LINE__);

	/* Highest bit works and counts all lower set bits. */
	df_expect_i32_eq(t, 1, df_location_localized_name_offset(UINT32_C(1) << 31, 31), "top bit alone", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 2, df_location_localized_name_offset((UINT32_C(1) << 31) | 1u, 31), "top bit with one lower",
	                 __FILE__, __LINE__);
}

/* ---- Place naming and attribution ---------------------------------------------------------------------------- */

static void should_read_place_qualification_level(dd_test* t)
{
	/* docs/locations.md#place-data: the flags column carries the smallest name form that identifies
	   the place. Levels are assigned by tools/generate_locations.py over the emitted records. */
	df_location_cache* locations = df_test_locations();

	const df_location r1 = df_location_cache_find_by_name(locations, df_cs("Reykjav\xC3\xADk"));
	const df_location r2 = df_location_cache_find_by_name(locations, df_cs("Ouagadougou"));
	const df_location r3 = df_location_cache_find_by_name(locations, df_cs("London"));
	const df_location r4 = df_location_cache_find_by_name(locations, df_cs("London, Canada"));
	const df_location r5 = df_location_cache_find_by_name(locations, df_cs("Springfield"));
	const df_location r6 = df_location_cache_find_by_name(locations, df_cs("Toronto"));

	df_expect_i32_eq(t, 0, (int32_t)df_location_qualification_of(&r1), "unique name is level 0", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)df_location_qualification_of(&r2), "unique name is level 0", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_location_qualification_of(&r3), "name unique within its country is level 1",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_location_qualification_of(&r4), "the qualifier does not change the level",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)df_location_qualification_of(&r5), "name repeated within a country is level 2",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)df_location_qualification_of(&r6), "name repeated within a country is level 2",
	                 __FILE__, __LINE__);

	df_expect_bool_eq(t, false, df_location_is_extent(&r3), "a place is not an extent feature", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_location_is_extent(&r1), "a place is not an extent feature", __FILE__, __LINE__);

	/* The reserved level encoding 3 degrades to level 2, so a newer file over-qualifies
	   rather than mislabels. */
	df_location reserved = df_location_empty();
	reserved.flags = 3u;
	df_expect_i32_eq(t, 2, (int32_t)df_location_qualification_of(&reserved), "reserved level reads as level 2",
	                 __FILE__, __LINE__);

	df_location extent = df_location_empty();
	extent.flags = DF_LOCATION_FLAG_EXTENT;
	df_expect_i32_eq(t, 0, (int32_t)df_location_qualification_of(&extent), "the extent bit does not disturb the level",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_location_is_extent(&extent), "the extent bit is readable", __FILE__, __LINE__);
}

static void should_compose_qualified_place_name(dd_test* t)
{
	/* docs/locations.md#place-data: one composer, driven by the qualification level, using the country's
	   short common form. */
	df_location_cache* locations = df_test_locations();
	uint8_t buf[DF_LINE_CAP];

	const df_location reyk = df_location_cache_find_by_name(locations, df_cs("Reykjav\xC3\xADk"));
	const df_location kop = df_location_cache_find_by_name(locations, df_cs("King of Prussia"));
	const df_location lon = df_location_cache_find_by_name(locations, df_cs("London"));
	const df_location lon_ca = df_location_cache_find_by_name(locations, df_cs("London, Canada"));
	const df_location birm = df_location_cache_find_by_name(locations, df_cs("Birmingham, United Kingdom"));
	const df_location reno = df_location_cache_find_by_name(locations, df_cs("Reno, Nevada"));

	df_expect_text_ieq(t, df_cs("Reykjav\xC3\xADk"), df_qualified_name(&reyk, dd_slice_of(buf, sizeof buf)),
	                   "level 0 is the bare name", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("King of Prussia"), df_qualified_name(&kop, dd_slice_of(buf, sizeof buf)),
	                   "level 0 is the bare name", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("London, United Kingdom"), df_qualified_name(&lon, dd_slice_of(buf, sizeof buf)),
	                   "level 1 is name and country", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("London, Canada"), df_qualified_name(&lon_ca, dd_slice_of(buf, sizeof buf)),
	                   "level 1 is name and country", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Birmingham, United Kingdom"), df_qualified_name(&birm, dd_slice_of(buf, sizeof buf)),
	                   "level 1 is name and country", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("United Kingdom"), lon.country, "the country is the short common form", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Reno, Nevada, United States"), df_qualified_name(&reno, dd_slice_of(buf, sizeof buf)),
	                   "level 2 is name, region and country", __FILE__, __LINE__);

	/* A repeated part is dropped and the level is treated as satisfied. */
	df_location city_state = df_location_empty();
	city_state.place = df_intern(df_cs("Singapore"));
	city_state.state = df_intern(df_cs("Singapore"));
	city_state.country = df_intern(df_cs("Singapore"));
	city_state.flags = 2u;
	df_expect_text_ieq(t, df_cs("Singapore"), df_qualified_name(&city_state, dd_slice_of(buf, sizeof buf)),
	                   "a city-state does not repeat itself", __FILE__, __LINE__);

	df_location place_is_region = df_location_empty();
	place_is_region.place = df_intern(df_cs("Luxembourg"));
	place_is_region.state = df_intern(df_cs("Luxembourg"));
	place_is_region.country = df_intern(df_cs("Luxembourg"));
	place_is_region.flags = 2u;
	df_expect_text_ieq(t, df_cs("Luxembourg"), df_qualified_name(&place_is_region, dd_slice_of(buf, sizeof buf)),
	                   "a place equal to its region does not repeat it", __FILE__, __LINE__);

	/* A record with no place name still labels itself. */
	df_location country_only = df_location_empty();
	country_only.country = df_intern(df_cs("Portugal"));
	df_expect_text_ieq(t, df_cs("Portugal"), df_qualified_name(&country_only, dd_slice_of(buf, sizeof buf)),
	                   "a country hit labels itself", __FILE__, __LINE__);

	const df_location empty_loc = df_location_empty();
	df_expect_text_ieq(t, df_string_empty(), df_qualified_name(&empty_loc, dd_slice_of(buf, sizeof buf)),
	                   "an empty location has no label", __FILE__, __LINE__);
}

static void should_bound_place_attribution(dd_test* t)
{
	/* docs/locations.md#item-locations: a place may label an item only within a radius scaled to its
	   significance, so a photo taken far from anywhere is not confidently mislabelled. */
	df_expect_f64_eq(t, 100.0, df_location_attribution_radius_km(8961989.0), "a megacity reaches 100km", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 100.0, df_location_attribution_radius_km(1000000.0), "the 1M boundary is inclusive", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 50.0, df_location_attribution_radius_km(999999.0), "just below 1M reaches 50km", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 25.0, df_location_attribution_radius_km(10000.0), "the 10k boundary is inclusive", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 15.0, df_location_attribution_radius_km(1000.0), "the 1k boundary is inclusive", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 10.0, df_location_attribution_radius_km(0.0), "an unknown population reaches 10km", __FILE__,
	                 __LINE__);
	df_expect_f64_eq(t, 300.0, DF_LOCATION_MAX_ATTRIBUTION_KM, "no place ever reaches beyond three max radii", __FILE__,
	                 __LINE__);

	df_location_cache* locations = df_test_locations();
	uint8_t buf[DF_LINE_CAP];

	/* Step 2: the nearest place is close enough to stand for the item. */
	const df_located_place london = df_location_cache_find_attributed(locations, 51.5142, -0.0985, NULL);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_ATTR_AT, (int32_t)london.attribution, "a city centre is At its place",
	                 __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Bread Street"), london.place.place, "At keeps the nearest place", __FILE__, __LINE__);

	const df_located_place singapore = df_location_cache_find_attributed(locations, 1.291985, 103.866511, NULL);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_ATTR_AT, (int32_t)singapore.attribution,
	                 "a Singapore photo is At its nearest feature", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Marina Bay"), singapore.place.place, "item attribution keeps the nearest feature",
	                   __FILE__, __LINE__);
	const df_location largest_sg = df_location_cache_find_largest_attributed(locations, 1.291985, 103.866511,
	                                                                         df_location_attribution_radius_km(
																				 1000000.0));
	df_expect_text_ieq(t, df_cs("Singapore"), df_qualified_name(&largest_sg, dd_slice_of(buf, sizeof buf)),
	                   "a map cluster prefers the recognizable city", __FILE__, __LINE__);

	/* Step 3: outside its radius but within three, on land. */
	const df_located_place outback = df_location_cache_find_attributed(locations, -25.153, 131.75, NULL);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_ATTR_NEAR, (int32_t)outback.attribution, "20km from a hamlet is Near it",
	                 __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Curtin Springs"), outback.place.place, "Near keeps the place identity", __FILE__,
	                   __LINE__);
	df_expect_bool_eq(t, true, df_located_place_is_located(&outback), "Near is located", __FILE__, __LINE__);

	/* Step 5: land, nothing within three radii. The country is still a true answer. */
	const df_located_place sahara = df_location_cache_find_attributed(locations, 23.0, 15.0, NULL);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_ATTR_REMOTE, (int32_t)sahara.attribution,
	                 "220km from a small town is Remote", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sahara.place.place.len == 0, "Remote names no place", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Libya"), sahara.place.country, "Remote still names a country when it can", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("Libya"), df_qualified_name(&sahara.place, dd_slice_of(buf, sizeof buf)),
	                   "a Remote label is the country alone", __FILE__, __LINE__);

	const df_located_place iceland = df_location_cache_find_attributed(locations, 64.85, -18.6, NULL);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_ATTR_REMOTE, (int32_t)iceland.attribution,
	                 "96km from a 19k town is Remote", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Iceland"), iceland.place.country, "Remote still names a country when it can", __FILE__,
	                   __LINE__);

	/* Issue #119: the out-param country stays canonical because it doubles as a search term. */
	df_location_cache_set_display_language(locations, df_cs("de"));
	df_country_loc canonical = df_country_loc_empty();
	const df_located_place munich_area = df_location_cache_find_attributed(locations, 48.137, 11.575, &canonical);
	df_expect_text_ieq(t, df_cs("Deutschland"), munich_area.place.country, "the displayed country is localized",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Germany"), canonical.name, "the search country stays canonical", __FILE__, __LINE__);
	df_location_cache_set_display_language(locations, df_string_empty());

	/* find_closest stays unbounded because the bearing descriptor needs the nearest place at any distance. */
	const df_located_place atlantic = df_location_cache_find_attributed(locations, 35.0, -45.0, NULL);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_ATTR_REMOTE, (int32_t)atlantic.attribution, "mid-ocean is Remote",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, atlantic.place.country.len == 0, "mid-ocean claims no country", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_string_empty(), df_qualified_name(&atlantic.place, dd_slice_of(buf, sizeof buf)),
	                   "mid-ocean has no place label", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_location_cache_find_closest(locations, 35.0, -45.0, NULL).place.len == 0,
	                  "find_closest stays unbounded for the bearing descriptor", __FILE__, __LINE__);

	/* An item with no coordinates is not located at all. */
	const df_gps empty_gps = df_gps_empty();
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_ATTR_NONE,
	                 (int32_t)df_location_cache_find_attributed(locations, empty_gps.latitude, empty_gps.longitude,
	                                                            NULL)
	                     .attribution,
	                 "no coordinate is not located", __FILE__, __LINE__);
}

static void should_describe_bearing(dd_test* t)
{
	/* docs/locations.md#item-locations: every item resolved Near a place or Remote also gets a secondary descriptor
	   computed from the nearest place regardless of radius. */
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH, (int32_t)df_location_bearing_from_degrees(0.0),
	                 "0 degrees is north", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH, (int32_t)df_location_bearing_from_degrees(22.4),
	                 "just under 22.5 is still north", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH_EAST, (int32_t)df_location_bearing_from_degrees(22.5),
	                 "22.5 rounds up to north-east", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_EAST, (int32_t)df_location_bearing_from_degrees(90.0),
	                 "90 degrees is east", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_SOUTH_EAST, (int32_t)df_location_bearing_from_degrees(135.0),
	                 "135 degrees is south-east", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_SOUTH, (int32_t)df_location_bearing_from_degrees(180.0),
	                 "180 degrees is south", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_SOUTH_WEST, (int32_t)df_location_bearing_from_degrees(225.0),
	                 "225 degrees is south-west", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_WEST, (int32_t)df_location_bearing_from_degrees(270.0),
	                 "270 degrees is west", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH_WEST, (int32_t)df_location_bearing_from_degrees(315.0),
	                 "315 degrees is north-west", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH, (int32_t)df_location_bearing_from_degrees(350.0),
	                 "350 degrees wraps back to north", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH_WEST, (int32_t)df_location_bearing_from_degrees(-45.0),
	                 "a negative bearing wraps", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH, (int32_t)df_location_bearing_from_degrees(720.0),
	                 "a bearing beyond one turn wraps", __FILE__, __LINE__);

	const df_gps origin = df_gps_make(10.0, 10.0);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH,
	                 (int32_t)df_location_bearing_from_degrees(
						 df_location_bearing_degrees(origin, df_gps_make(11.0, 10.0))),
	                 "due north", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_SOUTH,
	                 (int32_t)df_location_bearing_from_degrees(
						 df_location_bearing_degrees(origin, df_gps_make(9.0, 10.0))),
	                 "due south", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_EAST,
	                 (int32_t)df_location_bearing_from_degrees(
						 df_location_bearing_degrees(origin, df_gps_make(10.0, 11.0))),
	                 "due east", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_WEST,
	                 (int32_t)df_location_bearing_from_degrees(
						 df_location_bearing_degrees(origin, df_gps_make(10.0, 9.0))),
	                 "due west", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_NORTH_WEST,
	                 (int32_t)df_location_bearing_from_degrees(
						 df_location_bearing_degrees(origin, df_gps_make(11.0, 9.0))),
	                 "north-west", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_LOCATION_BEARING_SOUTH_EAST,
	                 (int32_t)df_location_bearing_from_degrees(
						 df_location_bearing_degrees(origin, df_gps_make(9.0, 11.0))),
	                 "south-east", __FILE__, __LINE__);

	/* The composed string, pinned without depending on which gazetteer record wins. */
	uint8_t buf[DF_LINE_CAP];
	df_located_place composed;
	memset(&composed, 0, sizeof composed);
	composed.attribution = DF_LOCATION_ATTR_REMOTE;
	composed.nearest = df_location_empty();
	composed.nearest.place = df_intern(df_cs("Lisbon"));
	composed.nearest.country = df_intern(df_cs("Portugal"));
	composed.nearest.flags = 1u;
	composed.nearest_km = 410.0;
	composed.nearest_bearing = DF_LOCATION_BEARING_NORTH_WEST;
	df_expect_text_ieq(t, df_cs("410 km NW of Lisbon, Portugal"),
	                   df_bearing_descriptor(&composed, dd_slice_of(buf, sizeof buf)),
	                   "the descriptor is distance, compass point and qualified place", __FILE__, __LINE__);

	composed.nearest_bearing = DF_LOCATION_BEARING_SOUTH;
	composed.nearest_km = 0.4;
	df_expect_text_ieq(t, df_cs("400 m S of Lisbon, Portugal"),
	                   df_bearing_descriptor(&composed, dd_slice_of(buf, sizeof buf)),
	                   "the descriptor shares the distance format the user types", __FILE__, __LINE__);

	composed.attribution = DF_LOCATION_ATTR_AT;
	df_expect_text_ieq(t, df_string_empty(), df_bearing_descriptor(&composed, dd_slice_of(buf, sizeof buf)),
	                   "an item At its place carries no bearing", __FILE__, __LINE__);
	df_located_place empty_lp;
	memset(&empty_lp, 0, sizeof empty_lp);
	df_expect_text_ieq(t, df_string_empty(), df_bearing_descriptor(&empty_lp, dd_slice_of(buf, sizeof buf)),
	                   "an unlocated item carries no bearing", __FILE__, __LINE__);

	df_location_cache* locations = df_test_locations();

	const df_located_place atlantic = df_location_cache_find_attributed(locations, 35.0, -45.0, NULL);
	const dd_string atlantic_text = df_bearing_descriptor(&atlantic, dd_slice_of(buf, sizeof buf));
	df_expect_bool_eq(t, false, atlantic.nearest.place.len == 0, "Remote still resolves a nearest place", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, atlantic.nearest_km > DF_LOCATION_MAX_ATTRIBUTION_KM,
	                  "the nearest place is beyond every attribution radius", __FILE__, __LINE__);
	uint8_t qbuf[DF_LINE_CAP];
	const dd_string nearest_q = df_qualified_name(&atlantic.nearest, dd_slice_of(qbuf, sizeof qbuf));
	size_t found_at = 0;
	df_expect_bool_eq(t, true, txt_ifind(atlantic_text, nearest_q, &found_at),
	                  "the descriptor names the nearest place regardless of radius", __FILE__, __LINE__);

	const df_located_place outback = df_location_cache_find_attributed(locations, -25.153, 131.75, NULL);
	df_expect_bool_eq(t, false, df_bearing_descriptor(&outback, dd_slice_of(buf, sizeof buf)).len == 0,
	                  "a Near item carries a bearing", __FILE__, __LINE__);

	const df_located_place london = df_location_cache_find_attributed(locations, 51.5142, -0.0985, NULL);
	df_expect_text_ieq(t, df_cs("Bread Street"), london.nearest.place, "At records the nearest place as well", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_string_empty(), df_bearing_descriptor(&london, dd_slice_of(buf, sizeof buf)),
	                   "an item At its place carries no bearing", __FILE__, __LINE__);
}

static void should_attribute_from_the_place_find_closest_names(dd_test* t)
{
	df_location_cache* locations = df_test_locations();
	int32_t compared = 0;
	int32_t disagreements = 0;

	for (double latitude = 56.0; latitude <= 70.0; latitude += 0.5)
	{
		for (double longitude = 5.0; longitude <= 60.0; longitude += 1.5)
		{
			const df_located_place attributed = df_location_cache_find_attributed(locations, latitude, longitude, NULL);
			const df_location closest = df_location_cache_find_closest(locations, latitude, longitude, NULL);

			if (attributed.nearest.id != closest.id)
			{
				disagreements += 1;
			}
			compared += 1;
		}
	}

	df_expect_bool_eq(t, true, compared > 1000, "the grid covers a wide band of high latitudes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, disagreements, "attribution starts from the place find_closest names", __FILE__, __LINE__);
}

/* ---- Location search ----------------------------------------------------------------------------------------- */

#if defined(__GNUC__) || defined(__clang__)
#define DF_TEST_NOINLINE __attribute__((noinline))
#else
#define DF_TEST_NOINLINE
#endif
DF_TEST_NOINLINE static bool search_matches_file(const df_search* search, df_location_cache* locations,
                                                 const df_index_file* file)
{
	df_search_matcher matcher;
	if (df_search_matcher_init(&matcher, search, utc_now_days(), locations, NULL) != DD_OK)
	{
		return false;
	}
	const df_search_result r = df_search_matcher_match_item(&matcher, df_string_empty(), file);
	df_search_matcher_free(&matcher);
	return df_search_result_is_match(&r);
}

static bool query_matches_file(const char* query, df_location_cache* locations, const df_index_file* file)
{
	df_search search;
	(void)df_search_parse(df_cs(query), &search);
	return search_matches_file(&search, locations, file);
}

static void should_recover_from_an_empty_location_search(dd_test* t)
{
	struct
	{
		df_search search;
		uint8_t fmt_buf[DF_LINE_CAP];
		df_search widened;
		df_search all_named;
		df_search unplaced;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	(void)df_search_parse(df_cs("loc:\"London, Canada, 2km\""), &fixture_scratch->search);
	const df_search_term* term = df_search_single_place_term(&fixture_scratch->search);

	if (!df_expect_bool_eq(t, true, term != NULL, "the empty state only speaks for a single place term", __FILE__,
	                       __LINE__))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_expect_text_ieq(t, df_cs("London, Canada"), term->text, "the resolved centre is what the message names",
	                   __FILE__, __LINE__);
	df_expect_f64_eq(t, 2.0, term->float_val, "and the radius it searched", __FILE__, __LINE__);

	const double wider = df_location_distance_at_detent(df_location_nearest_distance_detent(term->float_val) + 1);
	df_expect_f64_eq(t, 5.0, wider, "2 km widens to 5 km", __FILE__, __LINE__);

	fixture_scratch->widened = fixture_scratch->search;
	df_search_set_place_distance(&fixture_scratch->widened, wider);
	df_expect_text_ieq(t, df_cs("loc:London, Canada, 5km"),
	                   df_search_format_terms(&fixture_scratch->widened,
	                                          dd_slice_of(fixture_scratch->fmt_buf, sizeof fixture_scratch->fmt_buf)),
	                   "widening keeps the place", __FILE__, __LINE__);
	df_expect_f64_eq(t, df_location_distance_at_detent(DF_LOCATION_DISTANCE_DETENT_COUNT - 1),
	                 df_location_distance_at_detent(DF_LOCATION_DISTANCE_DETENT_COUNT),
	                 "the widest detent has nothing above it to offer", __FILE__, __LINE__);

	fixture_scratch->all_named = fixture_scratch->search;
	df_search_set_place_name(&fixture_scratch->all_named, df_cs("London"));
	df_expect_text_ieq(t, df_cs("loc:London, 2km"),
	                   df_search_format_terms(&fixture_scratch->all_named,
	                                          dd_slice_of(fixture_scratch->fmt_buf, sizeof fixture_scratch->fmt_buf)),
	                   "dropping the qualifier keeps the radius", __FILE__, __LINE__);

	fixture_scratch->unplaced = fixture_scratch->search;
	df_search_clear_terms(&fixture_scratch->unplaced);
	(void)df_search_add_without_flag(&fixture_scratch->unplaced, DF_SEARCH_TERM_HAS_LOCATION);
	df_expect_bool_eq(t, true, df_search_single_place_term(&fixture_scratch->unplaced) == NULL,
	                  "the location term is gone", __FILE__, __LINE__);

	df_index_file f_none;
	memset(&f_none, 0, sizeof f_none);
	f_none.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	f_none.has_metadata = true;
	f_none.metadata = df_item_metadata_empty();
	df_index_file_calc_search_presence(&f_none);

	df_index_file f_coord = f_none;
	f_coord.metadata.coordinate = df_gps_make(51.5142, -0.0985);
	df_index_file_calc_search_presence(&f_coord);

	df_index_file f_text = f_none;
	f_text.metadata.location_place = df_interned_of(df_cs("London"));
	df_index_file_calc_search_presence(&f_text);

	df_expect_bool_eq(t, true, search_matches_file(&fixture_scratch->unplaced, NULL, &f_none),
	                  "neither text nor coordinates", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, search_matches_file(&fixture_scratch->unplaced, NULL, &f_coord),
	                  "coordinates are a location", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, search_matches_file(&fixture_scratch->unplaced, NULL, &f_text),
	                  "stored text is a location", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_reproduce_a_location_group_from_its_header(dd_test* t)
{
	df_search search;
	df_search_init(&search);
	(void)df_search_add_location_name(&search, df_cs("London"), DF_LOCATION_LEVEL_PLACE);
	(void)df_search_add_location_name(&search, df_cs("England"), DF_LOCATION_LEVEL_STATE);

	df_index_file f1;
	memset(&f1, 0, sizeof f1);
	f1.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	f1.has_metadata = true;
	f1.metadata = df_item_metadata_empty();
	f1.metadata.location_place = df_interned_of(df_cs("London"));
	f1.metadata.location_state = df_interned_of(df_cs("England"));
	df_index_file_calc_search_presence(&f1);

	df_index_file f2 = f1;
	f2.metadata.location_state = df_interned_of(df_cs("Ontario"));
	df_index_file_calc_search_presence(&f2);

	df_index_file f3 = f1;
	f3.metadata.location_place = df_interned_of(df_cs("Bristol"));
	df_index_file_calc_search_presence(&f3);

	df_expect_bool_eq(t, true, search_matches_file(&search, NULL, &f1), "the group's own items come back", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, search_matches_file(&search, NULL, &f2), "the other London does not", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, search_matches_file(&search, NULL, &f3), "nor the rest of the region", __FILE__,
	                  __LINE__);
}

static void should_search_unbuilt_height_classes_as_typed(dd_test* t)
{
	uint8_t buf[DF_LINE_CAP];
	df_search s;

	(void)df_search_parse(df_cs("@flying"), &s);
	df_expect_text_ieq(t, df_cs("\"@flying\""), df_search_format_terms(&s, dd_slice_of(buf, sizeof buf)),
	                   "flying is searched as typed", __FILE__, __LINE__);

	(void)df_search_parse(df_cs("@altitude"), &s);
	df_expect_text_ieq(t, df_cs("\"@altitude\""), df_search_format_terms(&s, dd_slice_of(buf, sizeof buf)),
	                   "altitude is searched as typed", __FILE__, __LINE__);

	(void)df_search_parse(df_cs("@underwater"), &s);
	df_expect_text_ieq(t, df_cs("\"@underwater\""), df_search_format_terms(&s, dd_slice_of(buf, sizeof buf)),
	                   "underwater is searched as typed", __FILE__, __LINE__);
}

static void should_step_search_distance(dd_test* t)
{
	struct
	{
		df_search place;
		df_search s;
		uint8_t fmt_buf[DF_LINE_CAP];
		df_search widened;
		df_search added;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_expect_f64_eq(t, 0.1, df_location_distance_at_detent(0), "the smallest detent", __FILE__, __LINE__);
	df_expect_f64_eq(t, 100.0, df_location_distance_at_detent(DF_LOCATION_DISTANCE_DETENT_COUNT - 1),
	                 "the largest detent", __FILE__, __LINE__);
	df_expect_f64_eq(t, 0.1, df_location_distance_at_detent(-5), "below the ladder clamps", __FILE__, __LINE__);
	df_expect_f64_eq(t, 100.0, df_location_distance_at_detent(99), "above the ladder clamps", __FILE__, __LINE__);

	df_expect_i32_eq(t, 0, df_location_nearest_distance_detent(0.0), "no radius sits at the smallest detent", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 3, df_location_nearest_distance_detent(1.0), "an exact detent is itself", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, df_location_nearest_distance_detent(2.0), "an exact detent is itself", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_location_nearest_distance_detent(1.4), "1.4 km is nearer 1 km on a ratio scale", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 4, df_location_nearest_distance_detent(1.5), "1.5 km is nearer 2 km on a ratio scale", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 4, df_location_nearest_distance_detent(3.0), "3 km is nearer 2 km than 5 km", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 5, df_location_nearest_distance_detent(3.5), "3.5 km is nearer 5 km", __FILE__, __LINE__);
	df_expect_i32_eq(t, 9, df_location_nearest_distance_detent(1000.0), "beyond the ladder clamps", __FILE__, __LINE__);

	df_expect_i32_eq(t, 3, df_location_distance_detent_at_least(1.0), "an exact detent needs no widening", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 5, df_location_distance_detent_at_least(3.0), "3 km rounds up to 5 km, never down", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 9, df_location_distance_detent_at_least(1000.0), "beyond the ladder clamps", __FILE__,
	                 __LINE__);

	uint8_t buf[64];
	df_expect_text_ieq(t, df_cs("100 m"), df_format_distance_km(0.1, dd_slice_of(buf, sizeof buf)),
	                   "below a kilometre reads in metres", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("250 m"), df_format_distance_km(0.25, dd_slice_of(buf, sizeof buf)),
	                   "below a kilometre reads in metres", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("1 km"), df_format_distance_km(1.0, dd_slice_of(buf, sizeof buf)),
	                   "a whole kilometre drops the fraction", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("2.5 km"), df_format_distance_km(2.5, dd_slice_of(buf, sizeof buf)),
	                   "a small fraction is kept", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("100 km"), df_format_distance_km(100.0, dd_slice_of(buf, sizeof buf)),
	                   "the widest detent", __FILE__, __LINE__);

	(void)df_search_parse(df_cs("loc:\"London, 2km\""), &fixture_scratch->place);
	const df_search_term* pt = df_search_single_place_term(&fixture_scratch->place);
	df_expect_bool_eq(t, true, pt != NULL, "one named place offers a radius", __FILE__, __LINE__);
	if (pt != NULL)
	{
		df_expect_f64_eq(t, 2.0, pt->float_val, "the parsed radius in km", __FILE__, __LINE__);
	}

	(void)df_search_parse(df_cs("loc:London"), &fixture_scratch->s);
	df_expect_bool_eq(t, true, df_search_single_place_term(&fixture_scratch->s) != NULL,
	                  "a place with no radius still offers one", __FILE__, __LINE__);
	(void)df_search_parse(df_cs("country:France"), &fixture_scratch->s);
	df_expect_bool_eq(t, true, df_search_single_place_term(&fixture_scratch->s) != NULL,
	                  "a level-constrained place is still a place", __FILE__, __LINE__);
	(void)df_search_parse(df_cs("loc:+51.5-0.09+10"), &fixture_scratch->s);
	df_expect_bool_eq(t, false, df_search_single_place_term(&fixture_scratch->s) != NULL,
	                  "a coordinate the user typed is not widened for them", __FILE__, __LINE__);
	(void)df_search_parse(df_cs("loc:London loc:Paris"), &fixture_scratch->s);
	df_expect_bool_eq(t, false, df_search_single_place_term(&fixture_scratch->s) != NULL,
	                  "two places have no single radius", __FILE__, __LINE__);
	(void)df_search_parse(df_cs("@remote"), &fixture_scratch->s);
	df_expect_bool_eq(t, false, df_search_single_place_term(&fixture_scratch->s) != NULL,
	                  "a built-in class takes no distance", __FILE__, __LINE__);
	(void)df_search_parse(df_cs("cat"), &fixture_scratch->s);
	df_expect_bool_eq(t, false, df_search_single_place_term(&fixture_scratch->s) != NULL,
	                  "a search with no location has no slider", __FILE__, __LINE__);

	(void)df_search_parse(df_cs("loc:\"London, 2km\""), &fixture_scratch->widened);
	df_search_set_place_distance(&fixture_scratch->widened, 10.0);
	df_expect_text_ieq(t, df_cs("loc:London, 10km"),
	                   df_search_format_terms(&fixture_scratch->widened,
	                                          dd_slice_of(fixture_scratch->fmt_buf, sizeof fixture_scratch->fmt_buf)),
	                   "widening rewrites the canonical term", __FILE__, __LINE__);

	(void)df_search_parse(df_cs("loc:London"), &fixture_scratch->added);
	df_search_set_place_distance(&fixture_scratch->added, 0.5);
	df_expect_text_ieq(t, df_cs("loc:London, 500m"),
	                   df_search_format_terms(&fixture_scratch->added,
	                                          dd_slice_of(fixture_scratch->fmt_buf, sizeof fixture_scratch->fmt_buf)),
	                   "a radius can be added to a bare place", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_read_only_signed_numbers_as_a_coordinate(dd_test* t)
{
	const df_split_location_result iso = df_split_location(df_cs("+47.6062-122.3321+056.000/"));
	df_expect_bool_eq(t, true, iso.success, "ISO 6709 with an altitude", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fabs(iso.x - 47.6062) < 1e-9 && fabs(iso.y + 122.3321) < 1e-9, "its position", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_split_location(df_cs("+37.3317-122.0306/")).success, "ISO 6709 without one", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_split_location(df_cs("-30.515+151.66+5")).success, "a coordinate typed into a search",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_split_location(df_cs("Stratford-upon-Avon")).success, "a place with two hyphens",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_split_location(df_cs("Aix-en-Provence, France")).success, "named with its country",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_split_location(df_cs("-upon-Avon")).success, "words after a sign", __FILE__,
	                  __LINE__);

	df_search s;
	(void)df_search_parse(df_cs("loc:Stratford-upon-Avon"), &s);
	df_expect_bool_eq(t, true, df_search_single_place_term(&s) != NULL, "searched as a place", __FILE__, __LINE__);
	(void)df_search_parse(df_cs("near:Aix-en-Provence"), &s);
	df_expect_bool_eq(t, true, df_search_single_place_term(&s) != NULL, "near: too", __FILE__, __LINE__);
}

static void should_resolve_location_vocabulary(dd_test* t)
{
	df_location_cache* locations = df_test_locations();
	const df_gps boulder_city_coord = df_gps_make(35.9786, -114.8325);

	/* A GPS-only item: no stored place, region or country field at all. */
	df_index_file gps_only;
	memset(&gps_only, 0, sizeof gps_only);
	gps_only.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	gps_only.has_metadata = true;
	gps_only.metadata = df_item_metadata_empty();
	gps_only.metadata.coordinate = boulder_city_coord;

	/* An item with stored text but no coordinates. */
	df_index_file text_only;
	memset(&text_only, 0, sizeof text_only);
	text_only.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	text_only.has_metadata = true;
	text_only.metadata = df_item_metadata_empty();
	text_only.metadata.location_place = df_interned_of(df_cs("Boulder City"));
	text_only.metadata.location_state = df_interned_of(df_cs("Nevada"));
	text_only.metadata.location_country = df_interned_of(df_cs("United States"));

	df_expect_bool_eq(t, true, query_matches_file("place:\"Boulder City\"", locations, &gps_only),
	                  "place resolves a location for a GPS-only item", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("city:\"Boulder City\"", locations, &gps_only),
	                  "city is a synonym of place", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("state:Nevada", locations, &gps_only),
	                  "state resolves for a GPS-only item", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("country:\"United States\"", locations, &gps_only),
	                  "country resolves for a GPS-only item", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("countries:\"United States\"", locations, &gps_only),
	                  "countries is a synonym of country", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("near:\"Boulder City\"", locations, &gps_only),
	                  "near is a synonym of loc", __FILE__, __LINE__);

	/* Level constraints: the point of keeping the narrower spellings. */
	df_expect_bool_eq(t, false, query_matches_file("state:\"Boulder City\"", locations, &gps_only),
	                  "a place does not match at region level", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("place:Nevada", locations, &gps_only),
	                  "a region does not match at place level", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("place:\"United States\"", locations, &gps_only),
	                  "a country does not match at place level", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("loc:Nevada", locations, &gps_only), "loc matches at any level",
	                  __FILE__, __LINE__);

	/* Stored text is authoritative and needs no coordinates. */
	df_expect_bool_eq(t, true, query_matches_file("place:\"Boulder City\"", locations, &text_only),
	                  "stored place matches without coordinates", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("country:\"United States\"", locations, &text_only),
	                  "stored country matches without coordinates", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("place:Reno", locations, &text_only),
	                  "a different place does not match", __FILE__, __LINE__);

	/* Negation still composes. */
	df_expect_bool_eq(t, false, query_matches_file("-place:\"Boulder City\"", locations, &gps_only),
	                  "negated location term excludes the item", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("-place:Reno", locations, &gps_only),
	                  "negated non-matching location term keeps the item", __FILE__, __LINE__);

	df_index_file london;
	memset(&london, 0, sizeof london);
	london.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	london.has_metadata = true;
	london.metadata = df_item_metadata_empty();
	london.metadata.coordinate = df_gps_make(51.5142, -0.0985);

	df_search london_commit;
	df_search_init(&london_commit);
	(void)df_search_add_location_name(&london_commit, df_cs("London, United Kingdom"), DF_LOCATION_LEVEL_ANY);
	uint8_t fmt_buf[DF_LINE_CAP];
	df_expect_text_ieq(t, df_cs("loc:\"London, United Kingdom\""),
	                   df_search_format_terms(&london_commit, dd_slice_of(fmt_buf, sizeof fmt_buf)),
	                   "the term the address bar commits for a London completion", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("loc:\"London, United Kingdom\"", locations, &london),
	                  "a name qualified to its country matches an item qualified to its region", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("loc:London", locations, &london), "the bare name still matches",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("loc:\"London, Ontario\"", locations, &london),
	                  "and the other London still does not", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("loc:\"Reno, United States\"", locations, &london),
	                  "nor a qualifier that holds without the place", __FILE__, __LINE__);

	df_index_file windsor;
	memset(&windsor, 0, sizeof windsor);
	windsor.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	windsor.has_metadata = true;
	windsor.metadata = df_item_metadata_empty();
	windsor.metadata.coordinate = df_gps_make(51.483, -0.6);

	df_expect_bool_eq(t, true, query_matches_file("loc:Windsor", locations, &windsor), "the town answers for itself",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("loc:\"London, United Kingdom\"", locations, &windsor),
	                  "35 km away is not in London", __FILE__, __LINE__);
}

static void should_read_every_location_scope_from_one_table(dd_test* t)
{
	const df_location_scope_view scopes = df_location_scopes();
	for (size_t i = 0; i < scopes.len; ++i)
	{
		const df_location_scope* scope = &scopes.p[i];
		char query_buf[128];
		const int qn = snprintf(query_buf, sizeof query_buf, "%.*s:Paris", (int)scope->name.len,
		                        (const char*)scope->name.p);
		const dd_string query = dd_string_make((const uint8_t*)query_buf, qn > 0 ? (size_t)qn : 0);

		const df_search_scope_completion completion = df_classify_search_scope(query);
		df_expect_bool_eq(t, true, completion.kind == DF_SEARCH_SCOPE_LOCATION, "completes as a location", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, completion.level == scope->level, "completes at its level", __FILE__, __LINE__);

		df_search search;
		(void)df_search_parse(query, &search);
		df_expect_size_eq(t, 1u, search.term_count, "parses to one term", __FILE__, __LINE__);
		if (search.term_count > 0)
		{
			df_expect_bool_eq(t, true, search.terms[0].type == DF_SEARCH_TERM_LOCATION, "parses to a location term",
			                  __FILE__, __LINE__);
			df_expect_bool_eq(t, true, search.terms[0].level == scope->level, "parses at its level", __FILE__,
			                  __LINE__);
		}

		const dd_string canon = df_location_scope_name(scope->level);
		char exp_buf[128];
		const int en = snprintf(exp_buf, sizeof exp_buf, "%.*s:Paris", (int)canon.len, (const char*)canon.p);
		const dd_string expected = dd_string_make((const uint8_t*)exp_buf, en > 0 ? (size_t)en : 0);
		uint8_t fmt_buf[DF_LINE_CAP];
		df_expect_text_ieq(t, expected, df_search_format_terms(&search, dd_slice_of(fmt_buf, sizeof fmt_buf)),
		                   "written back in its level's spelling", __FILE__, __LINE__);
	}
}

static void should_complete_locations_as_search_terms(dd_test* t)
{
	df_location_cache* locations = df_test_locations();
	df_index_state index;
	df_index_state_init(&index, locations);

	df_array london;
	df_array_init(&london, sizeof(df_auto_complete_word));
	(void)df_index_state_auto_complete_locations(&index, df_cs("london"), 5, DF_LOCATION_LEVEL_ANY, &london);
	if (df_expect_bool_eq(t, true, london.count > 0, "london predicts a location", __FILE__, __LINE__))
	{
		const df_auto_complete_word* w0 = (const df_auto_complete_word*)df_array_at(&london, 0);
		const dd_string text = df_cs(w0->text);
		df_expect_text_ieq(t, df_cs("loc:\"London, United Kingdom\""), text, "bare name predicts the canonical term",
		                   __FILE__, __LINE__);
		df_expect_bool_eq(t, true, w0->highlight_count > 0, "typed fragment is highlighted", __FILE__, __LINE__);

		df_search parsed;
		(void)df_search_parse(text, &parsed);
		df_expect_size_eq(t, 1u, parsed.term_count, "prediction is a single term", __FILE__, __LINE__);
		if (parsed.term_count > 0)
		{
			df_expect_bool_eq(t, true, parsed.terms[0].type == DF_SEARCH_TERM_LOCATION,
			                  "prediction commits a location term", __FILE__, __LINE__);
		}
	}
	df_array_free(&london);

	df_array states;
	df_array_init(&states, sizeof(df_auto_complete_word));
	(void)df_index_state_auto_complete_locations(&index, df_cs("cali"), 5, DF_LOCATION_LEVEL_STATE, &states);
	if (df_expect_bool_eq(t, true, states.count > 0, "state scope predicts states", __FILE__, __LINE__))
	{
		const df_auto_complete_word* w0 = (const df_auto_complete_word*)df_array_at(&states, 0);
		const dd_string text = df_cs(w0->text);
		df_expect_bool_eq(t, true, starts_with_ci(text, df_cs("state:")), "state scope keeps its prefix", __FILE__,
		                  __LINE__);
	}
	df_array_free(&states);

	df_array countries;
	df_array_init(&countries, sizeof(df_auto_complete_word));
	(void)df_index_state_auto_complete_locations(&index, df_cs("franc"), 5, DF_LOCATION_LEVEL_COUNTRY, &countries);
	if (df_expect_bool_eq(t, true, countries.count > 0, "country scope predicts countries", __FILE__, __LINE__))
	{
		const df_auto_complete_word* w0 = (const df_auto_complete_word*)df_array_at(&countries, 0);
		const dd_string text = df_cs(w0->text);
		df_expect_text_ieq(t, df_cs("country:France"), text, "country scope labels at country level", __FILE__,
		                   __LINE__);
	}
	df_array_free(&countries);

	df_array many;
	df_array_init(&many, sizeof(df_auto_complete_word));
	(void)df_index_state_auto_complete_locations(&index, df_cs("lond"), 8, DF_LOCATION_LEVEL_ANY, &many);
	df_hash seen;
	df_hash_init(&seen);
	for (size_t i = 0; i < many.count; ++i)
	{
		const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&many, i);
		const uint64_t key = df_hash_string_nocase(df_cs(w->text));
		df_expect_bool_eq(t, false, df_hash_get(&seen, key, NULL), "predictions are distinct", __FILE__, __LINE__);
		(void)df_hash_put(&seen, key, 1u);
	}
	df_hash_free(&seen);
	df_array_free(&many);

	df_array empty_res;
	df_array_init(&empty_res, sizeof(df_auto_complete_word));
	(void)df_index_state_auto_complete_locations(&index, df_string_empty(), 5, DF_LOCATION_LEVEL_ANY, &empty_res);
	df_expect_size_eq(t, 0u, empty_res.count, "empty query predicts nothing", __FILE__, __LINE__);
	df_array_free(&empty_res);

	df_index_state_free(&index);
}

static void should_match_location_radius_and_presence(dd_test* t)
{
	struct
	{
		df_search radius_search;
		df_search s;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_location_cache* locations = df_test_locations();
	const df_gps boulder_city_coord = df_gps_make(35.9786, -114.8325);

	df_index_file gps_only;
	memset(&gps_only, 0, sizeof gps_only);
	gps_only.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	gps_only.has_metadata = true;
	gps_only.metadata = df_item_metadata_empty();
	gps_only.metadata.coordinate = boulder_city_coord;

	df_index_file text_only;
	memset(&text_only, 0, sizeof text_only);
	text_only.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	text_only.has_metadata = true;
	text_only.metadata = df_item_metadata_empty();
	text_only.metadata.location_place = df_interned_of(df_cs("Boulder City"));
	text_only.metadata.location_state = df_interned_of(df_cs("Nevada"));
	text_only.metadata.location_country = df_interned_of(df_cs("United States"));

	df_index_file unlocated;
	memset(&unlocated, 0, sizeof unlocated);
	unlocated.ft = df_files_file_type_from_name(df_cs("test.jpg"));
	unlocated.has_metadata = true;
	unlocated.metadata = df_item_metadata_empty();
	unlocated.metadata.title = df_interned_of(df_cs("no location here"));

	(void)df_search_parse(df_cs("loc:\"Boulder City, 10km\""), &fixture_scratch->radius_search);
	df_expect_size_eq(t, 1u, fixture_scratch->radius_search.term_count, "radius query is one term", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Boulder City"), fixture_scratch->radius_search.terms[0].text,
	                   "distance is stripped from the name", __FILE__, __LINE__);
	df_expect_near(t, 10.0, fixture_scratch->radius_search.terms[0].float_val, 0.0001, "distance parsed as kilometres",
	               __FILE__, __LINE__);

	(void)df_search_parse(df_cs("loc:\"Boulder City, 1000m\""), &fixture_scratch->s);
	df_expect_near(t, 1.0, fixture_scratch->s.terms[0].float_val, 0.0001, "metres convert to kilometres", __FILE__,
	               __LINE__);
	(void)df_search_parse(df_cs("loc:\"Boulder City, 1mi\""), &fixture_scratch->s);
	df_expect_near(t, 1.609344, fixture_scratch->s.terms[0].float_val, 0.0001, "miles convert to kilometres", __FILE__,
	               __LINE__);
	(void)df_search_parse(df_cs("loc:\"Boulder City, 1 miles\""), &fixture_scratch->s);
	df_expect_near(t, 1.609344, fixture_scratch->s.terms[0].float_val, 0.0001, "the plural unit is accepted", __FILE__,
	               __LINE__);

	(void)df_search_parse(df_cs("loc:\"Boulder City, 10 furlongs\""), &fixture_scratch->s);
	df_expect_text_ieq(t, df_cs("Boulder City, 10 furlongs"), fixture_scratch->s.terms[0].text,
	                   "an unrecognised unit is not a distance", __FILE__, __LINE__);
	(void)df_search_parse(df_cs("loc:\"Nevada, United States\""), &fixture_scratch->s);
	df_expect_text_ieq(t, df_cs("Nevada, United States"), fixture_scratch->s.terms[0].text,
	                   "an ordinary qualifier is not a distance", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, query_matches_file("loc:\"Boulder City, 10km\"", locations, &gps_only),
	                  "an item inside the radius matches", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("loc:\"Boulder City, 1km\"", locations, &text_only),
	                  "stored text without coordinates never satisfies a radius", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("loc:\"Boulder City\"", locations, &text_only),
	                  "the same query without a radius still matches", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("loc:\"Reno, 10km\"", locations, &gps_only),
	                  "an item outside the radius does not match", __FILE__, __LINE__);

	const df_location reno = df_location_cache_find_by_name(locations, df_cs("Reno"));
	df_expect_text_ieq(t, df_cs("Reno"), reno.place, "a bare name resolves to its canonical record (place)", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("United States"), reno.country,
	                   "a bare name resolves to its canonical record (country)", __FILE__, __LINE__);

	const df_location reno_nv = df_location_cache_find_by_name(locations, df_cs("Reno, Nevada"));
	df_expect_text_ieq(t, df_cs("Reno"), reno_nv.place, "a region qualifier selects the same record (place)", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_cs("United States"), reno_nv.country,
	                   "a region qualifier selects the same record (country)", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_location_cache_find_by_name(locations, df_cs("Reno, France")).place.len == 0,
	                  "a qualifier that does not hold resolves nothing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("loc:\"Reno, 800km\"", locations, &gps_only),
	                  "a wide enough radius reaches the item", __FILE__, __LINE__);

	(void)df_search_parse(df_cs("state:\"Nevada, 10km\""), &fixture_scratch->s);
	df_expect_text_ieq(t, df_cs("Nevada, 10km"), fixture_scratch->s.terms[0].text, "state does not take a distance",
	                   __FILE__, __LINE__);

	df_expect_bool_eq(t, true, query_matches_file("without:location", locations, &unlocated),
	                  "an item with neither text nor coordinates matches", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("without:location", locations, &gps_only),
	                  "coordinates alone count as a location", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("without:location", locations, &text_only),
	                  "stored text alone counts as a location", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, query_matches_file("with:location", locations, &gps_only),
	                  "with:location is the complement", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, query_matches_file("with:location", locations, &unlocated),
	                  "with:location excludes the unlocated item", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static bool never_abandon(void* ctx)
{
	(void)ctx;
	return false;
}

static void should_search_suburbs_by_their_enclosing_city(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		df_search search;
		df_search_matcher matcher;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_location_cache* locations = df_test_locations();
	const dd_string folder = df_test_temps_next_folder(df_cs("search-city-parent"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));

	df_index_folder* node = df_index_folder_make(5, 0);
	if (!df_expect_bool_eq(t, true, node != NULL, "folder allocated", __FILE__, __LINE__))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	node->path = df_intern(folder);
	node->name = df_intern(sys_path_file_name(folder));
	node->is_in_collection = true;

	df_index_file* files = df_index_folder_files_to_fill(node);
	for (size_t i = 0; i < 5; ++i)
	{
		char name_buf[16];
		const int n = snprintf(name_buf, sizeof name_buf, "%zu.jpg", i);
		files[i].name = df_interned_of(dd_string_make((const uint8_t*)name_buf, n > 0 ? (size_t)n : 0));
		files[i].ft = df_files_file_type_from_name(df_interned_text(files[i].name));
		files[i].has_metadata = true;
		files[i].metadata = df_item_metadata_empty();
		files[i].metadata.people = df_interned_of(df_cs("Zac"));
	}
	files[0].metadata.coordinate = df_gps_make(-27.480, 153.020);
	files[1].metadata.location_place = df_interned_of(df_cs("Indooroopilly"));
	files[1].metadata.location_country = df_interned_of(df_cs("Australia"));
	files[2].metadata.coordinate = df_gps_make(-27.623, 152.760);
	files[3].metadata.location_place = df_interned_of(df_cs("Gold Coast"));
	files[4].metadata.location_place = df_interned_of(df_cs("Greenwich"));
	for (size_t i = 0; i < 5; ++i)
	{
		df_index_file_calc_search_presence(&files[i]);
	}

	const df_search_index_folder_item folder_item = {node->path, node};
	const df_search_index_folder_list flist = {&folder_item, 1};
	const df_search_index* index = NULL;
	(void)df_search_index_build(flist, locations, 1, never_abandon, NULL, &index);
	df_search_index_evaluator evaluator;
	(void)df_search_index_evaluator_init(&evaluator, index, flist);

	const char* queries[2] = {"Zac Brisbane", "zac loc:\"Brisbane, Australia\""};
	for (size_t qi = 0; qi < 2; ++qi)
	{
		(void)df_search_parse(df_cs(queries[qi]), &fixture_scratch->search);
		(void)df_search_matcher_init(&fixture_scratch->matcher, &fixture_scratch->search, utc_now_days(), locations,
		                             NULL);
		df_doc_set docs;
		df_doc_set_init(&docs);
		(void)df_search_index_evaluator_evaluate(&evaluator, &fixture_scratch->matcher, &df_test_cancel,
		                                         df_test_cancel_gen, &docs);

		for (uint32_t i = 0; i < 5; ++i)
		{
			const df_search_result r = df_search_matcher_match_all_terms(&fixture_scratch->matcher, node->path,
			                                                             &node->files[i]);
			df_expect_bool_eq(t, i < 2u, df_search_result_is_match(&r), "scan match", __FILE__, __LINE__);
			df_expect_bool_eq(t, i < 2u, df_doc_set_test(&docs, i), "index match", __FILE__, __LINE__);
		}

		df_doc_set_free(&docs);
		df_search_matcher_free(&fixture_scratch->matcher);
	}

	df_expect_u32_eq(t, 0u, df_location_cache_find_enclosing_city(locations, df_cs("Greenwich")),
	                 "ambiguous names do not gain a city", __FILE__, __LINE__);

	df_search_index_evaluator_free(&evaluator);
	df_search_index_release(index);
	df_index_folder_release(node);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_search_gps_faces_and_metadata_as_independent_words(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t p0_buf[DF_PATH_CAP];
		df_search search;
		df_search_matcher matcher;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_location_cache* locations = df_test_locations();
	const dd_string folder = df_test_temps_next_folder(df_cs("gps-word-search"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));

	df_index_folder* node = df_index_folder_make(4, 0);
	if (!df_expect_bool_eq(t, true, node != NULL, "folder allocated", __FILE__, __LINE__))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	node->path = df_intern(folder);
	node->name = df_intern(sys_path_file_name(folder));
	node->is_in_collection = true;

	df_index_file* files = df_index_folder_files_to_fill(node);
	for (size_t i = 0; i < 4; ++i)
	{
		char name_buf[16];
		const int n = snprintf(name_buf, sizeof name_buf, "%zu.jpg", i);
		files[i].name = df_interned_of(dd_string_make((const uint8_t*)name_buf, n > 0 ? (size_t)n : 0));
		files[i].ft = df_files_file_type_from_name(df_interned_text(files[i].name));
		files[i].has_metadata = true;
		files[i].metadata = df_item_metadata_empty();
	}
	files[0].metadata.coordinate = df_gps_make(51.5142, -0.0985);
	files[1].metadata.title = df_interned_of(df_cs("London trip"));
	files[1].metadata.tags = df_interned_of(df_cs("zac"));
	files[2].metadata.coordinate = df_gps_make(51.5142, -0.0985);
	files[3].metadata.title = df_interned_of(df_cs("Zac's trip"));
	for (size_t i = 0; i < 4; ++i)
	{
		df_index_file_calc_search_presence(&files[i]);
	}

	const df_search_index_folder_item folder_item = {node->path, node};
	const df_search_index_folder_list flist = {&folder_item, 1};
	const df_search_index* index = NULL;
	(void)df_search_index_build(flist, locations, 1, never_abandon, NULL, &index);
	df_search_index_evaluator evaluator;
	(void)df_search_index_evaluator_init(&evaluator, index, flist);

	df_overview* overview = make_test_overview();
	test_overview_add_person(overview, 1, df_cs("Zac Walker"));
	const dd_string p0 = df_path_combine(folder, df_cs("0.jpg"),
	                                     dd_slice_of(fixture_scratch->p0_buf, sizeof fixture_scratch->p0_buf));
	df_test_add_picture_person(overview, p0, 0, false);

	const df_overview* previous = df_faces_active_overview();
	df_faces_set_active_overview(overview);
	df_overview_release(overview);

	const char* queries[3] = {"london zac", "zac -london", "london zac!"};
	const bool expected[3][4] = {
		{true, true, false, false},
		{false, false, false, true},
		{false, false, false, false},
	};

	for (size_t qi = 0; qi < 3; ++qi)
	{
		(void)df_search_parse(df_cs(queries[qi]), &fixture_scratch->search);
		(void)df_search_matcher_init(&fixture_scratch->matcher, &fixture_scratch->search, utc_now_days(), locations,
		                             NULL);
		df_doc_set docs;
		df_doc_set_init(&docs);
		(void)df_search_index_evaluator_evaluate(&evaluator, &fixture_scratch->matcher, &df_test_cancel,
		                                         df_test_cancel_gen, &docs);

		for (uint32_t i = 0; i < 4; ++i)
		{
			const df_search_result r = df_search_matcher_match_all_terms(&fixture_scratch->matcher, node->path,
			                                                             &node->files[i]);
			df_expect_bool_eq(t, expected[qi][i], df_search_result_is_match(&r), "scan match", __FILE__, __LINE__);
			df_expect_bool_eq(t, expected[qi][i], df_doc_set_test(&docs, i), "index match", __FILE__, __LINE__);
		}

		df_doc_set_free(&docs);
		df_search_matcher_free(&fixture_scratch->matcher);
	}

	df_faces_set_active_overview(previous);
	df_overview_release(previous);
	df_search_index_evaluator_free(&evaluator);
	df_search_index_release(index);
	df_index_folder_release(node);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* ---- Map areas ----------------------------------------------------------------------------------------------- */

static void should_open_a_map_area_as_a_place_and_radius(dd_test* t)
{
	struct
	{
		df_search named;
		uint8_t fmt_buf[DF_LINE_CAP];
		df_search unnamed;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_map_location_area area;
	memset(&area, 0, sizeof area);
	df_text_copy(dd_slice_of((uint8_t*)area.name, sizeof area.name), df_cs("London, United Kingdom"));
	area.position = df_gps_make(51.5, -0.1);
	area.place_position = df_gps_make(51.5142, -0.0985);
	area.min_latitude = 51.4;
	area.max_latitude = 51.6;
	area.min_longitude = -0.2;
	area.max_longitude = 0.0;

	const double km = df_map_location_area_search_radius_km(&area);
	const double furthest = df_gps_distance_km(area.place_position, df_gps_make(51.4, 0.0));

	df_expect_bool_eq(t, true, km >= furthest, "the radius never drops an item the area contained", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_location_distance_at_detent(df_location_distance_detent_at_least(furthest) - 1) < furthest,
	                  "and is the smallest detent that covers it", __FILE__, __LINE__);

	df_map_location_area point;
	memset(&point, 0, sizeof point);
	point.position = df_gps_make(51.5, -0.1);
	point.place_position = point.position;
	point.min_latitude = 51.5;
	point.max_latitude = 51.5;
	point.min_longitude = -0.1;
	point.max_longitude = -0.1;
	df_expect_f64_eq(t, df_location_distance_at_detent(0), df_map_location_area_search_radius_km(&point),
	                 "a degenerate area uses the smallest detent", __FILE__, __LINE__);

	df_map_location_area wide;
	memset(&wide, 0, sizeof wide);
	wide.position = df_gps_make(0.0, 0.0);
	wide.place_position = wide.position;
	wide.min_latitude = -10.0;
	wide.max_latitude = 10.0;
	wide.min_longitude = -10.0;
	wide.max_longitude = 10.0;

	const double wide_furthest = df_gps_distance_km(wide.place_position, df_gps_make(10.0, 10.0));
	df_expect_bool_eq(t, true, wide_furthest > df_location_distance_at_detent(DF_LOCATION_DISTANCE_DETENT_COUNT - 1),
	                  "the fixture is wider than the ladder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_map_location_area_search_radius_km(&wide) >= wide_furthest,
	                  "a radius past the widest detent still covers the area", __FILE__, __LINE__);

	df_search_init(&fixture_scratch->named);
	(void)df_search_add_location_name(&fixture_scratch->named, df_cs(area.name), DF_LOCATION_LEVEL_ANY);
	df_search_set_place_distance(&fixture_scratch->named, km);

	const df_search_term* term = df_search_single_place_term(&fixture_scratch->named);
	if (df_expect_bool_eq(t, true, term != NULL, "the map produces a place term the slider can drive", __FILE__,
	                      __LINE__))
	{
		df_expect_text_ieq(t, df_cs("London, United Kingdom"), term->text, "qualified, so the right London is searched",
		                   __FILE__, __LINE__);
		df_expect_f64_eq(t, km, term->float_val, "carrying the area's radius", __FILE__, __LINE__);
	}
	df_expect_f64_eq(t, 25.0, km, "these bounds round up to the 25 km detent", __FILE__, __LINE__);

	df_expect_text_ieq(t, df_cs("loc:\"London, United Kingdom, 25km\""),
	                   df_search_format_terms(&fixture_scratch->named,
	                                          dd_slice_of(fixture_scratch->fmt_buf, sizeof fixture_scratch->fmt_buf)),
	                   "and canonicalizes to a loc: term, never an area: term", __FILE__, __LINE__);

	df_search_init(&fixture_scratch->unnamed);
	(void)df_search_add_location_coord(&fixture_scratch->unnamed, area.position, km);
	df_expect_bool_eq(t, true,
	                  starts_with_ci(df_search_format_terms(&fixture_scratch->unnamed,
	                                                        dd_slice_of(fixture_scratch->fmt_buf,
	                                                                    sizeof fixture_scratch->fmt_buf)),
	                                 df_cs("loc:")),
	                  "unnamed area opens as coordinates", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_search_single_place_term(&fixture_scratch->unnamed) == NULL,
	                  "an unnamed coordinate area does not pretend to be a named place", __FILE__, __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_contain_map_location_cells(dd_test* t)
{
	df_map_location_area area;
	memset(&area, 0, sizeof area);
	area.cell = (ld_point){16, 24};
	area.cell_span = 4;

	df_expect_bool_eq(t, true, df_map_location_area_contains(&area, (ld_point){16, 24}), "top-left cell is inside",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_map_location_area_contains(&area, (ld_point){19, 27}), "bottom-right cell is inside",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_map_location_area_contains(&area, (ld_point){20, 24}),
	                  "cell past right edge is outside", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_map_location_area_contains(&area, (ld_point){16, 28}),
	                  "cell past bottom edge is outside", __FILE__, __LINE__);
}

static void should_scale_map_location_cells(dd_test* t)
{
	df_expect_i32_eq(t, 16, df_map_location_cell_span(0, 220), "default span before map layout", __FILE__, __LINE__);
	df_expect_i32_eq(t, 8, df_map_location_cell_span(256, 220), "world map uses regional areas", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, df_map_location_cell_span(85, 220), "regional crop uses local areas", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_map_location_cell_span(45, 220), "tight crop exposes finer areas", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_map_location_cell_span(20, 220), "closest crop uses individual cells", __FILE__,
	                 __LINE__);
}

static void should_average_map_location_coordinates(dd_test* t)
{
	df_index_histograms* histograms = df_index_histograms_make();
	if (!df_expect_bool_eq(t, true, histograms != NULL, "histograms allocated", __FILE__, __LINE__))
	{
		return;
	}

	const size_t first = (size_t)(48 * DF_HEAT_MAP_WIDTH + 32);
	const size_t second = (size_t)(49 * DF_HEAT_MAP_WIDTH + 33);
	histograms->locations.coordinates[first] = 2;
	histograms->location_latitude_sums[first] = 20.0;
	histograms->location_longitude_sums[first] = 40.0;
	histograms->location_min_latitudes[first] = 8.0;
	histograms->location_min_longitudes[first] = 18.0;
	histograms->location_max_latitudes[first] = 12.0;
	histograms->location_max_longitudes[first] = 22.0;
	histograms->locations.coordinates[second] = 1;
	histograms->location_latitude_sums[second] = 40.0;
	histograms->location_longitude_sums[second] = 80.0;
	histograms->location_min_latitudes[second] = 40.0;
	histograms->location_min_longitudes[second] = 80.0;
	histograms->location_max_latitudes[second] = 40.0;
	histograms->location_max_longitudes[second] = 80.0;

	df_array areas;
	df_array_init(&areas, sizeof(df_map_location_area));
	(void)df_index_histograms_map_locations(histograms, 4, &areas);

	if (df_expect_size_eq(t, 1u, areas.count, "cells fold into one map area", __FILE__, __LINE__))
	{
		const df_map_location_area* a = (const df_map_location_area*)df_array_at(&areas, 0);
		df_expect_u32_eq(t, 3u, a->count, "area contains all photos", __FILE__, __LINE__);
		df_expect_f64_eq(t, 20.0, a->position.latitude, "latitude is weighted by photo count", __FILE__, __LINE__);
		df_expect_f64_eq(t, 40.0, a->position.longitude, "longitude is weighted by photo count", __FILE__, __LINE__);
		df_expect_f64_eq(t, 8.0, a->min_latitude, "area tracks southern photo bound", __FILE__, __LINE__);
		df_expect_f64_eq(t, 18.0, a->min_longitude, "area tracks western photo bound", __FILE__, __LINE__);
		df_expect_f64_eq(t, 40.0, a->max_latitude, "area tracks northern photo bound", __FILE__, __LINE__);
		df_expect_f64_eq(t, 80.0, a->max_longitude, "area tracks eastern photo bound", __FILE__, __LINE__);
	}

	df_array_free(&areas);
	df_index_histograms_release(histograms);
}

static void should_resolve_named_map_area_on_demand(dd_test* t)
{
	df_location_cache* locations = df_test_locations();
	df_index_histograms* histograms = df_index_histograms_make();
	if (!df_expect_bool_eq(t, true, histograms != NULL, "histograms allocated", __FILE__, __LINE__))
	{
		return;
	}

	const df_gps munich = df_gps_make(48.137, 11.575);
	const ld_point cell = df_location_heat_map_calc_loc(munich);
	const size_t map_index = (size_t)(cell.y * DF_HEAT_MAP_WIDTH + cell.x);
	histograms->locations.coordinates[map_index] = 1;
	histograms->location_latitude_sums[map_index] = munich.latitude;
	histograms->location_longitude_sums[map_index] = munich.longitude;
	histograms->location_min_latitudes[map_index] = 48.0;
	histograms->location_min_longitudes[map_index] = 11.4;
	histograms->location_max_latitudes[map_index] = 48.3;
	histograms->location_max_longitudes[map_index] = 11.8;

	df_map_location_area area;
	const bool found = df_index_histograms_find_map_location(histograms, df_cs("Munich"), locations, munich, &area);
	if (df_expect_bool_eq(t, true, found, "name-only area is reconstructed from histogram", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs("Munich"), df_cs(area.name), "reconstructed area keeps its population-center name",
		                   __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, area.cell_span, "on-demand resolution selects the finest matching bucket", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true, df_map_location_area_contains(&area, cell),
		                  "reconstructed area contains the named center", __FILE__, __LINE__);

		df_search search;
		(void)df_search_parse(df_cs("area:Munich"), &search);
		df_search_resolve_area(&search, &area);
		df_expect_i32_eq(t, 1, search.terms[0].location_cell_span, "saved area address receives geometry", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true,
		                  cell.x == search.terms[0].location_cell.x && cell.y == search.terms[0].location_cell.y,
		                  "saved area resolves to the photo bucket", __FILE__, __LINE__);
	}

	df_index_histograms_release(histograms);
}

static void should_parse_map_area(dd_test* t)
{
	df_map_location_area area;
	memset(&area, 0, sizeof area);
	df_text_copy(dd_slice_of((uint8_t*)area.name, sizeof area.name), df_cs("Brisbane"));
	area.cell = (ld_point){32, 48};
	area.cell_span = 4;

	df_search search;
	df_search_init(&search);
	(void)df_search_add_area(&search, &area);

	uint8_t buf[DF_LINE_CAP];
	df_expect_text_ieq(t, df_cs("area:Brisbane"), df_search_format_terms(&search, dd_slice_of(buf, sizeof buf)),
	                   "formatted map area", __FILE__, __LINE__);
}

/* ---- Visits and timeline ------------------------------------------------------------------------------------- */

static df_visit_sample visit_sample_at(int32_t y, int32_t m, int32_t d, double lat, double lon, const char* place)
{
	df_visit_sample s;
	memset(&s, 0, sizeof s);
	s.days = sys_days_from_ymd(y, m, d);
	s.coordinate = df_gps_make(lat, lon);
	if (place != NULL && place[0] != 0)
	{
		s.place = df_intern(df_cs(place));
	}
	return s;
}

static void push_visit_sample(df_visit_request* req, df_visit_sample s)
{
	df_visit_sample* slot = (df_visit_sample*)df_array_push(&req->samples);
	if (slot != NULL)
	{
		*slot = s;
	}
}

static df_visit_sample text_place_sample(int32_t day, const char* place, const char* state, const char* country)
{
	df_visit_sample s = visit_sample_at(2022, 4, day, 0.0, 0.0, place);
	s.coordinate = df_gps_empty();
	if (state != NULL && state[0] != 0)
	{
		s.state = df_intern(df_cs(state));
	}
	if (country != NULL && country[0] != 0)
	{
		s.country = df_intern(df_cs(country));
	}
	return s;
}

static uint32_t count_matching_place_chip(dd_test* t, df_location_cache* locations, const df_visit_request* request,
                                          const df_visit_place_tally* place)
{
	struct
	{
		df_search empty_s;
		df_search_matcher matcher;
		df_search search;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return 0;
	}

	df_search_init(&fixture_scratch->empty_s);
	fixture_scratch->search = df_visit_place_search(&fixture_scratch->empty_s, place);
	if (df_search_matcher_init(&fixture_scratch->matcher, &fixture_scratch->search, utc_now_days(), locations, NULL) !=
	    DD_OK)
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return 0;
	}

	uint32_t count = 0;
	for (size_t i = 0; i < request->samples.count; ++i)
	{
		const df_visit_sample* s = (const df_visit_sample*)df_array_at(&request->samples, i);
		df_index_file file;
		memset(&file, 0, sizeof file);
		file.ft = df_files_file_type_from_name(df_cs("test.jpg"));
		file.has_metadata = true;
		file.metadata = df_item_metadata_empty();
		file.metadata.coordinate = s->coordinate;
		file.metadata.location_place = df_interned_of(s->place);
		file.metadata.location_state = df_interned_of(s->state);
		file.metadata.location_country = df_interned_of(s->country);
		df_index_file_calc_search_presence(&file);

		const df_search_result r = df_search_matcher_match_item(&fixture_scratch->matcher, df_string_empty(), &file);
		if (df_search_result_is_match(&r))
		{
			count += 1;
		}
	}

	df_search_matcher_free(&fixture_scratch->matcher);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
	return count;
}

static bool place_chip_part_matches(dd_string chip, dd_string value)
{
	return chip.len == 0 || (value.len > 0 && df_text_ieq(chip, value));
}

static bool place_chip_matches_sample(const df_visit_place_tally* place, const df_visit_sample* sample)
{
	return place_chip_part_matches(place->place, sample->place) &&
	       place_chip_part_matches(place->state, sample->state) &&
	       place_chip_part_matches(place->country, sample->country);
}

static uint32_t count_matching_place_chip_direct(const df_visit_request* request, const df_visit_place_tally* place)
{
	uint32_t count = 0;
	for (size_t i = 0; i < request->samples.count; ++i)
	{
		const df_visit_sample* sample = (const df_visit_sample*)df_array_at(&request->samples, i);
		if (place_chip_matches_sample(place, sample))
		{
			count += 1;
		}
	}
	return count;
}

static void assert_place_chips_match_direct_predicates(dd_test* t, const df_visit_request* request,
                                                       const df_visit_timeline* timeline, const char* context)
{
	for (size_t i = 0; i < timeline->places.count; ++i)
	{
		const df_visit_place_tally* place = (const df_visit_place_tally*)df_array_at(&timeline->places, i);
		df_expect_u32_eq(t, place->count, count_matching_place_chip_direct(request, place), context, __FILE__,
		                 __LINE__);
	}
}

static void should_derive_visits_from_a_result_set(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t d = 1; d <= 10; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2019, 6, d, 35.68, 139.69, "Tokyo"));
	}
	for (int32_t d = 1; d <= 8; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2021, 3, d, -33.87, 151.21, "Sydney"));
	}
	for (int32_t d = 1; d <= 9; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2023, 9, d, 51.51, -0.13, "London"));
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, 27u, timeline->located_count, "located count", __FILE__, __LINE__);
		df_expect_u32_eq(t, 0u, timeline->undated_count, "undated count", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, timeline->publish, "publishes a timeline", __FILE__, __LINE__);

		if (df_expect_size_eq(t, 3u, timeline->nodes.count, "node count", __FILE__, __LINE__))
		{
			const df_visit_node* n0 = (const df_visit_node*)df_array_at(&timeline->nodes, 0);
			const df_visit_node* n1 = (const df_visit_node*)df_array_at(&timeline->nodes, 1);
			const df_visit_node* n2 = (const df_visit_node*)df_array_at(&timeline->nodes, 2);
			df_expect_text_ieq(t, df_cs("Tokyo"), df_cs(n0->name), "first node", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("Sydney"), df_cs(n1->name), "second node", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("London"), df_cs(n2->name), "third node", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, n0->first < n1->first, "nodes ordered by date", __FILE__, __LINE__);
			df_expect_u32_eq(t, 10u, n0->count, "first node count", __FILE__, __LINE__);
		}

		if (df_expect_size_eq(t, 3u, timeline->places.count, "place tallies", __FILE__, __LINE__))
		{
			const df_visit_place_tally* p0 = (const df_visit_place_tally*)df_array_at(&timeline->places, 0);
			df_expect_text_ieq(t, df_cs("Tokyo"), df_cs(p0->name), "largest place first", __FILE__, __LINE__);
			df_expect_u32_eq(t, 10u, p0->count, "largest place count", __FILE__, __LINE__);
		}

		df_visit_timeline_release(timeline);
	}

	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_publish_visits_to_a_new_view(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_view_state_refresh_visits(&fx->state);
	(void)df_async_drain(256);
	const df_visit_timeline* first = df_visit_timeline_retain(fx->state.visits);
	if (df_expect_bool_eq(t, true, first != NULL, "the new view receives an empty timeline", __FILE__, __LINE__))
	{
		df_view_state_refresh_visits(&fx->state);
		(void)df_async_drain(256);
		df_expect_bool_eq(t, true, fx->state.visits != NULL && fx->state.visits != first,
		                  "the next result replaces the first", __FILE__, __LINE__);
	}
	df_visit_timeline_release(first);
	df_view_state_refresh_visits(&fx->state);
	df_view_state_clear_visits(&fx->state);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, fx->state.visits == NULL, "clearing a view discards its pending result", __FILE__,
	                  __LINE__);
	df_test_fixture_destroy(fx);
}

static void should_centre_a_visit_across_the_antimeridian(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t d = 1; d <= 6; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2022, 5, d, -16.9, 179.9, "Taveuni"));
		push_visit_sample(&request, visit_sample_at(2022, 5, d + 6, -16.9, -179.9, "Taveuni"));
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__) &&
	    df_expect_size_eq(t, 1u, timeline->nodes.count, "one visit either side of the line", __FILE__, __LINE__))
	{
		const df_visit_node* n0 = (const df_visit_node*)df_array_at(&timeline->nodes, 0);
		df_expect_bool_eq(t, true, df_gps_is_valid(n0->centre), "the visit has a centre", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(n0->centre.longitude) > 179.0,
		                  "the centre stays on the meridian the samples straddle", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabs(n0->centre.latitude + 16.9) < 0.5, "and keeps the latitude it was given",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, n0->radius_km < 100.0, "the covering radius is local, not half the planet", __FILE__,
		                  __LINE__);
	}

	df_visit_timeline_release(timeline);
	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_tell_text_only_namesakes_apart(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t d = 1; d <= 8; ++d)
	{
		push_visit_sample(&request, text_place_sample(d, "Springfield", "Illinois", "United States"));
	}
	for (int32_t d = 1; d <= 8; ++d)
	{
		df_visit_sample s = text_place_sample(d, "Springfield", "Massachusetts", "United States");
		s.days = sys_days_from_ymd(2023, 9, d);
		push_visit_sample(&request, s);
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__) &&
	    df_expect_size_eq(t, 2u, timeline->nodes.count, "two Springfields are two visits", __FILE__, __LINE__))
	{
		df_expect_size_eq(t, 2u, timeline->places.count, "and two places", __FILE__, __LINE__);
		const df_visit_node* front = (const df_visit_node*)df_array_at(&timeline->nodes, 0);
		const df_visit_node* back = (const df_visit_node*)df_array_at(&timeline->nodes, 1);
		df_expect_u32_eq(t, 8u, front->count, "neither absorbed the other", __FILE__, __LINE__);
		df_expect_u32_eq(t, 8u, back->count, "and both kept their own items", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, front->cluster == back->cluster,
		                  "and they are two clusters, not one split at the gap", __FILE__, __LINE__);
	}

	df_visit_timeline_release(timeline);
	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_split_a_cluster_at_long_gaps(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t d = 1; d <= 12; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2018, 7, d, 45.44, 12.34, "Venice"));
		push_visit_sample(&request, visit_sample_at(2021, 7, d, 45.44, 12.34, "Venice"));
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__))
	{
		if (df_expect_size_eq(t, 2u, timeline->nodes.count, "one node per summer", __FILE__, __LINE__))
		{
			const df_visit_node* n0 = (const df_visit_node*)df_array_at(&timeline->nodes, 0);
			const df_visit_node* n1 = (const df_visit_node*)df_array_at(&timeline->nodes, 1);
			df_expect_i32_eq(t, 2018, txt_date_to_day((txt_date){(uint64_t)n0->first}).year, "first visit year",
			                 __FILE__, __LINE__);
			df_expect_i32_eq(t, 2021, txt_date_to_day((txt_date){(uint64_t)n1->first}).year, "second visit year",
			                 __FILE__, __LINE__);
		}
		if (df_expect_size_eq(t, 1u, timeline->places.count, "one place", __FILE__, __LINE__))
		{
			const df_visit_place_tally* p0 = (const df_visit_place_tally*)df_array_at(&timeline->places, 0);
			df_expect_u32_eq(t, 24u, p0->count, "place holds both visits", __FILE__, __LINE__);
		}
		df_visit_timeline_release(timeline);
	}

	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_exclude_items_that_cannot_sit_on_a_timeline(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t d = 1; d <= 8; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2020, 5, d, 48.85, 2.35, "Paris"));
		push_visit_sample(&request, visit_sample_at(2022, 1, d, 40.71, -74.01, "New York"));
	}

	df_visit_sample dated_only = visit_sample_at(2020, 5, 20, 0.0, 0.0, NULL);
	dated_only.coordinate = df_gps_empty();
	push_visit_sample(&request, dated_only);

	df_visit_sample located_only = visit_sample_at(2020, 5, 21, 48.85, 2.35, "Paris");
	located_only.days = 0;
	push_visit_sample(&request, located_only);

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, 16u, timeline->located_count, "located count excludes both", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1u, timeline->undated_count, "undated count", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1u, timeline->unlocated_count, "unlocated count", __FILE__, __LINE__);
		df_expect_size_eq(t, 2u, timeline->nodes.count, "node count", __FILE__, __LINE__);
		df_visit_timeline_release(timeline);
	}

	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_count_a_state_only_sample_as_located(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t d = 1; d <= 8; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2020, 5, d, 48.85, 2.35, "Paris"));
	}

	df_visit_sample state_only = visit_sample_at(2020, 5, 20, 0.0, 0.0, NULL);
	state_only.coordinate = df_gps_empty();
	state_only.state = df_intern(df_cs("Bavaria"));
	push_visit_sample(&request, state_only);

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, 0u, timeline->unlocated_count, "a state-only sample is not unlocated", __FILE__, __LINE__);
		df_expect_u32_eq(t, 9u, timeline->located_count, "it is counted among the located", __FILE__, __LINE__);
		df_visit_timeline_release(timeline);
	}

	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_fold_place_breakdown_identity_case(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	push_visit_sample(&request, text_place_sample(1, "Paris", "Ile-de-France", "France"));
	push_visit_sample(&request, text_place_sample(2, "paris", "ile-de-france", "france"));
	push_visit_sample(&request, text_place_sample(3, "PARIS", "ILE-DE-FRANCE", "FRANCE"));

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__) &&
	    df_expect_size_eq(t, 1u, timeline->places.count, "case variants form one identity", __FILE__, __LINE__))
	{
		const df_visit_place_tally* p0 = (const df_visit_place_tally*)df_array_at(&timeline->places, 0);
		df_expect_u32_eq(t, 3u, p0->count, "case variants aggregate", __FILE__, __LINE__);
		df_expect_u32_eq(t, 3u, count_matching_place_chip(t, &locations, &request, p0),
		                 "the case-folded chip search returns its count", __FILE__, __LINE__);
	}

	df_visit_timeline_release(timeline);
	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_merge_overlapping_partial_place_breakdowns(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);

	const df_visit_sample samples[3] = {
		text_place_sample(1, "Paris", "", "France"),
		text_place_sample(2, "", "Ile-de-France", "France"),
		text_place_sample(3, "Paris", "Ile-de-France", "France"),
	};
	const int orders[6][3] = {
		{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0},
	};

	for (size_t oi = 0; oi < 6; ++oi)
	{
		df_visit_request request;
		df_visit_request_init(&request, NULL, 0);
		for (size_t si = 0; si < 3; ++si)
		{
			push_visit_sample(&request, samples[orders[oi][si]]);
		}

		const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
		if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__) &&
		    df_expect_size_eq(t, 1u, timeline->places.count, "overlapping partial identities merge to one predicate",
		                      __FILE__, __LINE__))
		{
			const df_visit_place_tally* p0 = (const df_visit_place_tally*)df_array_at(&timeline->places, 0);
			df_expect_text_ieq(t, df_cs("France"), df_cs(p0->name), "the common predicate is deterministic", __FILE__,
			                   __LINE__);
			df_expect_u32_eq(t, 3u, p0->count, "the merged chip counts all overlapping items", __FILE__, __LINE__);
			df_expect_u32_eq(t, 3u, count_matching_place_chip(t, &locations, &request, p0),
			                 "the merged chip search returns its count", __FILE__, __LINE__);
		}

		df_visit_timeline_release(timeline);
		df_visit_request_free(&request);
	}

	df_location_cache_free(&locations);
}

static bool next_perm_5(int order[5])
{
	int i = 3;
	while (i >= 0 && order[i] >= order[i + 1])
	{
		--i;
	}
	if (i < 0)
	{
		return false;
	}
	int j = 4;
	while (order[j] <= order[i])
	{
		--j;
	}
	const int tmp = order[i];
	order[i] = order[j];
	order[j] = tmp;
	for (int l = i + 1, r = 4; l < r; ++l, --r)
	{
		const int sw = order[l];
		order[l] = order[r];
		order[r] = sw;
	}
	return true;
}

static void should_drop_unbounded_partial_place_breakdowns(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);

	typedef struct place_group
	{
		const char* place;
		const char* state;
		const char* country;
		uint32_t count;
	} place_group;

	const place_group groups[5] = {
		{"Paris", "", "", 1},
		{"", "", "France", 1},
		{"Paris", "Ile-de-France", "France", 1},
		{"Lyon", "Auvergne-Rhone-Alpes", "France", 5},
		{"Nice", "Provence-Alpes-Cote d'Azur", "France", 7},
	};

	int order[5] = {0, 1, 2, 3, 4};
	uint32_t permutations = 0;

	do
	{
		df_visit_request request;
		df_visit_request_init(&request, NULL, 0);
		int32_t day = 1;

		for (size_t gi = 0; gi < 5; ++gi)
		{
			const place_group* g = &groups[order[gi]];
			for (uint32_t i = 0; i < g->count; ++i)
			{
				push_visit_sample(&request, text_place_sample(day++, g->place, g->state, g->country));
			}
		}

		const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
		if (timeline != NULL)
		{
			assert_place_chips_match_direct_predicates(
				t, &request, timeline, "permuted partial place identities: chip predicate returns its count");
			df_visit_timeline_release(timeline);
		}
		df_visit_request_free(&request);
		permutations += 1;
	} while (next_perm_5(order));

	df_expect_u32_eq(t, 120u, permutations, "all group-order permutations were checked", __FILE__, __LINE__);
	df_location_cache_free(&locations);
}

static void should_keep_the_largest_partial_place_candidate(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);
	int32_t day = 1;

	for (int i = 0; i < 1000; ++i)
	{
		push_visit_sample(&request, text_place_sample(day++, "", "", "France"));
	}

	push_visit_sample(&request, text_place_sample(day++, "Paris", "", ""));
	push_visit_sample(&request, text_place_sample(day++, "Paris", "Ile-de-France", "France"));

	for (int i = 0; i < 5; ++i)
	{
		push_visit_sample(&request, text_place_sample(day++, "Lyon", "Auvergne-Rhone-Alpes", "France"));
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL && timeline->places.count > 0, "the row keeps a visible place chip",
	                      __FILE__, __LINE__))
	{
		assert_place_chips_match_direct_predicates(t, &request, timeline, "largest partial place candidate");
		const df_visit_place_tally* p0 = (const df_visit_place_tally*)df_array_at(&timeline->places, 0);
		df_expect_text_ieq(t, df_cs("France"), df_cs(p0->name), "the largest valid predicate survives", __FILE__,
		                   __LINE__);
		df_expect_u32_eq(t, 1006u, p0->count, "the largest predicate keeps its covered items", __FILE__, __LINE__);
	}

	df_visit_timeline_release(timeline);
	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_keep_random_place_breakdown_predicates_authoritative(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	const char* places[4] = {"Paris", "Lyon", "Nice", "Rouen"};
	const char* states[4] = {"Ile-de-France", "Auvergne-Rhone-Alpes", "Provence-Alpes-Cote d'Azur", "Normandy"};
	const char* countries[2] = {"France", "Germany"};
	uint32_t rng = 0x6008u;

	for (int iteration = 0; iteration < 200; ++iteration)
	{
		df_visit_request request;
		df_visit_request_init(&request, NULL, 0);

		for (int i = 0; i < 18; ++i)
		{
			rng = rng * 1664525u + 1013904223u;
			const size_t place_index = rng % 4u;
			rng = rng * 1664525u + 1013904223u;
			const size_t country_index = rng % 2u;
			rng = rng * 1664525u + 1013904223u;
			uint32_t mask = rng % 7u + 1u;
			rng = rng * 1664525u + 1013904223u;
			if ((mask & 4u) == 0 && (rng % 3u) == 0)
			{
				mask |= 4u;
			}

			push_visit_sample(&request, text_place_sample(i + 1, (mask & 1u) != 0 ? places[place_index] : "",
			                                              (mask & 2u) != 0 ? states[place_index] : "",
			                                              (mask & 4u) != 0 ? countries[country_index] : ""));
		}

		const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
		if (timeline != NULL)
		{
			assert_place_chips_match_direct_predicates(t, &request, timeline, "random partial identity set");
			df_visit_timeline_release(timeline);
		}
		df_visit_request_free(&request);
	}

	df_location_cache_free(&locations);
}

static uint64_t run_collapse_work(dd_test* t, df_location_cache* locations, int distinct_places)
{
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);
	df_visit_work_counters counters;
	memset(&counters, 0, sizeof counters);
	request.counters = &counters;

	push_visit_sample(&request, text_place_sample(1, "", "", "France"));

	for (int i = 0; i < distinct_places; ++i)
	{
		char place[32];
		char state[32];
		(void)snprintf(place, sizeof place, "Place%04d", i);
		(void)snprintf(state, sizeof state, "State%04d", i);
		push_visit_sample(&request, text_place_sample(i + 2, place, state, "France"));
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, locations);
	if (timeline != NULL)
	{
		assert_place_chips_match_direct_predicates(t, &request, timeline, "bounded collapse work");
		df_visit_timeline_release(timeline);
	}
	df_visit_request_free(&request);
	return counters.place_predicate_unions;
}

static void should_bound_place_breakdown_collapse_work(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);

	const uint64_t small = run_collapse_work(t, &locations, 64);
	const uint64_t medium = run_collapse_work(t, &locations, 128);
	const uint64_t large = run_collapse_work(t, &locations, 256);

	df_expect_bool_eq(t, true, medium <= small * 3u, "doubling identities keeps bounded work near linear", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, large <= medium * 3u, "doubling again keeps bounded work near linear", __FILE__,
	                  __LINE__);

	df_location_cache_free(&locations);
}

static void should_cancel_place_breakdown_derivation(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_cancel cancel = {0};
	const uint32_t gen = df_cancel_begin(&cancel);
	(void)df_cancel_begin(&cancel); /* advance generation so gen is cancelled */

	df_visit_request request;
	df_visit_request_init(&request, &cancel, gen);

	for (int i = 0; i < 512; ++i)
	{
		push_visit_sample(&request, text_place_sample(i + 1, "Paris", "Ile-de-France", "France"));
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline returned", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, 0u, timeline->located_count, "cancelled visit derivation stops before tallying places",
		                 __FILE__, __LINE__);
		df_expect_size_eq(t, 0u, timeline->places.count, "cancelled visit derivation publishes no chips", __FILE__,
		                  __LINE__);
		df_visit_timeline_release(timeline);
	}

	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_reproduce_a_place_breakdown_from_its_chip(dd_test* t)
{
	df_location_cache* locations = df_test_locations();
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t d = 1; d <= 10; ++d)
	{
		df_visit_sample s = visit_sample_at(2019, 6, d, 35.9786 + (double)d * 0.002, -114.8325 + (double)d * 0.002,
		                                    "Boulder City");
		s.state = df_intern(df_cs("Nevada"));
		s.country = df_intern(df_cs("United States"));
		push_visit_sample(&request, s);
	}

	for (int32_t d = 1; d <= 5; ++d)
	{
		df_visit_sample s = visit_sample_at(2019, 6, d, 0.0, 0.0, "Boulder City");
		s.coordinate = df_gps_empty();
		s.state = df_intern(df_cs("Nevada"));
		s.country = df_intern(df_cs("United States"));
		push_visit_sample(&request, s);
	}

	df_visit_sample undated = visit_sample_at(2019, 6, 1, 35.9786, -114.8325, "Boulder City");
	undated.state = df_intern(df_cs("Nevada"));
	undated.country = df_intern(df_cs("United States"));
	undated.days = 0;
	push_visit_sample(&request, undated);

	for (int32_t d = 1; d <= 60; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2021, 3, 1 + d % 28, 35.2325, 139.1069, NULL));
	}

	for (int32_t d = 1; d <= 5; ++d)
	{
		push_visit_sample(&request, visit_sample_at(2021, 4, d, 35.0955, 138.8634, NULL));
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__) &&
	    df_expect_size_eq(t, 3u, timeline->places.count, "three places", __FILE__, __LINE__))
	{
		const df_visit_place_tally* p0 = (const df_visit_place_tally*)df_array_at(&timeline->places, 0);
		const df_visit_place_tally* p1 = (const df_visit_place_tally*)df_array_at(&timeline->places, 1);
		const df_visit_place_tally* p2 = (const df_visit_place_tally*)df_array_at(&timeline->places, 2);
		df_expect_u32_eq(t, 60u, p0->count, "the large neighbour", __FILE__, __LINE__);
		df_expect_u32_eq(t, 16u, p1->count, "an undated item is still in the place it was taken", __FILE__, __LINE__);
		df_expect_u32_eq(t, 5u, p2->count, "the small place is not swallowed by the large one", __FILE__, __LINE__);

		uint32_t tallied = 0;
		for (size_t i = 0; i < timeline->places.count; ++i)
		{
			const df_visit_place_tally* p = (const df_visit_place_tally*)df_array_at(&timeline->places, i);
			tallied += p->count;
			df_expect_u32_eq(t, p->count, count_matching_place_chip(t, locations, &request, p),
			                 "the chip's search returns the count it displayed", __FILE__, __LINE__);
		}
		df_expect_u32_eq(t, 81u, tallied, "the breakdown partitions the items that have a place", __FILE__, __LINE__);
	}

	df_visit_timeline_release(timeline);
	df_visit_request_free(&request);
}

static void should_tell_two_place_chips_apart(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t d = 1; d <= 9; ++d)
	{
		push_visit_sample(&request, text_place_sample(d, "Singapore", "", "Singapore"));
	}
	for (int32_t d = 1; d <= 4; ++d)
	{
		push_visit_sample(&request, text_place_sample(d, "Singapore", "Singapore", "Singapore"));
	}
	for (int32_t d = 1; d <= 2; ++d)
	{
		push_visit_sample(&request, text_place_sample(d, "Singapore", "Singapore (general)", "Singapore"));
	}
	for (int32_t d = 1; d <= 8; ++d)
	{
		push_visit_sample(&request, text_place_sample(d, "London", "England", "United Kingdom"));
	}
	for (int32_t d = 1; d <= 3; ++d)
	{
		push_visit_sample(&request, text_place_sample(d, "London", "Ontario", "Canada"));
	}

	const df_visit_timeline* timeline = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, timeline != NULL, "timeline computed", __FILE__, __LINE__) &&
	    df_expect_size_eq(t, 3u, timeline->places.count, "three distinguishable places", __FILE__, __LINE__))
	{
		const df_visit_place_tally* p0 = (const df_visit_place_tally*)df_array_at(&timeline->places, 0);
		const df_visit_place_tally* p1 = (const df_visit_place_tally*)df_array_at(&timeline->places, 1);
		const df_visit_place_tally* p2 = (const df_visit_place_tally*)df_array_at(&timeline->places, 2);
		df_expect_text_ieq(t, df_cs("Singapore"), df_cs(p0->name), "one chip for one place", __FILE__, __LINE__);
		df_expect_u32_eq(t, 15u, p0->count, "the vaguest chip absorbs what its query returns", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("London, United Kingdom"), df_cs(p1->name), "a shared name is qualified", __FILE__,
		                   __LINE__);
		df_expect_text_ieq(t, df_cs("London, Canada"), df_cs(p2->name), "and so is the place it collided with",
		                   __FILE__, __LINE__);
		df_expect_u32_eq(t, 8u, p1->count, "the larger London", __FILE__, __LINE__);
		df_expect_u32_eq(t, 3u, p2->count, "the smaller London", __FILE__, __LINE__);
	}

	df_visit_timeline_release(timeline);
	df_visit_request_free(&request);
	df_location_cache_free(&locations);
}

static void should_suppress_an_era_until_the_query_names_it(dd_test* t)
{
	df_visit_request request;
	df_visit_request_init(&request, NULL, 0);

	for (int32_t y = 2015; y <= 2020; ++y)
	{
		for (int32_t m = 1; m <= 12; ++m)
		{
			for (int32_t d = 1; d <= 6; ++d)
			{
				push_visit_sample(&request, visit_sample_at(y, m, d, 51.51, -0.13, "London"));
			}
		}
	}

	df_location_cache locations;
	df_location_cache_init(&locations);

	const df_visit_timeline* suppressed = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, suppressed != NULL, "suppressed timeline computed", __FILE__, __LINE__))
	{
		df_expect_size_eq(t, 0u, suppressed->nodes.count, "era suppressed by default", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, suppressed->publish, "nothing published for an era alone", __FILE__, __LINE__);
		df_visit_timeline_release(suppressed);
	}

	df_text_copy(dd_slice_of((uint8_t*)request.intent_place, sizeof request.intent_place), df_cs("London"));

	const df_visit_timeline* revealed = df_compute_visits(&request, &locations);
	if (df_expect_bool_eq(t, true, revealed != NULL, "revealed timeline computed", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, false, revealed->nodes.count == 0, "era revealed when named", __FILE__, __LINE__);
		if (revealed->nodes.count > 0)
		{
			const df_visit_node* n0 = (const df_visit_node*)df_array_at(&revealed->nodes, 0);
			df_expect_bool_eq(t, true, n0->kind == DF_VISIT_KIND_ERA, "revealed node is an era", __FILE__, __LINE__);
		}
		df_visit_timeline_release(revealed);
	}

	df_location_cache_free(&locations);
	df_visit_request_free(&request);
}

static void should_run_the_search_a_timeline_node_promises(dd_test* t)
{
	struct
	{
		df_search current;
		uint8_t fmt_buf[DF_LINE_CAP];
		df_search reparsed;
		uint8_t re_buf[DF_LINE_CAP];
		df_search range;
		df_search empty_cur;
		df_search search;
		df_search rem_s;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_visit_node node;
	memset(&node, 0, sizeof node);
	df_text_copy(dd_slice_of((uint8_t*)node.name, sizeof node.name), df_cs("Tokyo, Japan"));
	node.named = true;
	node.first = make_sys_date(2019, 6, 12, 0, 0, 0);
	node.last = make_sys_date(2019, 6, 21, 0, 0, 0);
	node.count = 10;
	node.radius_km = 25.0;
	node.centre = df_gps_make(35.68, 139.69);

	uint8_t buf[64];
	df_expect_text_ieq(t, df_cs("Jun 2019"), df_visit_node_dates(&node, dd_slice_of(buf, sizeof buf)),
	                   "node label inside one month", __FILE__, __LINE__);

	df_search_init(&fixture_scratch->current);
	(void)df_search_add_location_name(&fixture_scratch->current, df_cs("Paris"), DF_LOCATION_LEVEL_ANY);
	(void)df_search_add_year(&fixture_scratch->current, 2011, DF_DATE_PARTS_ANY);

	fixture_scratch->search = df_visit_node_search(&fixture_scratch->current, &node);
	const dd_string formatted = df_search_format_terms(&fixture_scratch->search,
	                                                   dd_slice_of(fixture_scratch->fmt_buf,
	                                                               sizeof fixture_scratch->fmt_buf));
	(void)df_search_parse(formatted, &fixture_scratch->reparsed);
	df_expect_text_ieq(t, formatted,
	                   df_search_format_terms(&fixture_scratch->reparsed,
	                                          dd_slice_of(fixture_scratch->re_buf, sizeof fixture_scratch->re_buf)),
	                   "node search round-trips", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_is_visit_node_selected(&fixture_scratch->search, &node),
	                  "node latched by its own search", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_is_visit_node_selected(&fixture_scratch->current, &node),
	                  "node not latched by another search", __FILE__, __LINE__);

	df_search_init(&fixture_scratch->range);
	(void)df_search_add_date_range(&fixture_scratch->range, txt_date_to_day((txt_date){(uint64_t)node.first}),
	                               txt_date_to_day((txt_date){(uint64_t)node.last}), DF_DATE_PARTS_ANY);

	const int32_t days[5] = {15, 12, 21, 11, 22};
	const bool exp[5] = {true, true, true, false, false};
	const char* labels[5] = {"item inside the range", "item on the first day", "item on the last day",
	                         "item before the range", "item after the range"};
	for (size_t i = 0; i < 5; ++i)
	{
		df_index_file file;
		memset(&file, 0, sizeof file);
		file.ft = df_files_file_type_from_name(df_cs("test.jpg"));
		file.has_metadata = true;
		file.metadata = df_item_metadata_empty();
		df_date_pack_add_utc(&file.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL,
		                     make_sys_date(2019, 6, days[i], 12, 0, 0));
		df_index_file_calc_search_presence(&file);
		df_expect_bool_eq(t, exp[i], search_matches_file(&fixture_scratch->range, NULL, &file), labels[i], __FILE__,
		                  __LINE__);
	}

	df_visit_node remote;
	memset(&remote, 0, sizeof remote);
	df_text_copy(dd_slice_of((uint8_t*)remote.name, sizeof remote.name), df_cs("Remote area"));
	remote.first = make_sys_date(2004, 2, 1, 0, 0, 0);
	remote.last = make_sys_date(2006, 9, 4, 0, 0, 0);
	remote.radius_km = 100.0;
	remote.centre = df_gps_make(-40.5, -110.25);

	df_expect_text_ieq(t, df_cs("2004-2006"), df_visit_node_dates(&remote, dd_slice_of(buf, sizeof buf)),
	                   "node label across years", __FILE__, __LINE__);
	df_search_init(&fixture_scratch->empty_cur);
	fixture_scratch->rem_s = df_visit_node_search(&fixture_scratch->empty_cur, &remote);
	const dd_string rem_fmt = df_search_format_terms(&fixture_scratch->rem_s,
	                                                 dd_slice_of(fixture_scratch->fmt_buf,
	                                                             sizeof fixture_scratch->fmt_buf));
	df_expect_bool_eq(t, true, starts_with_ci(rem_fmt, df_cs("loc:")), "unnamed node searches coordinates", __FILE__,
	                  __LINE__);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* ---- Places from nearby photos ------------------------------------------------------------------------------- */

static void should_suggest_places_from_nearby_photos(dd_test* t)
{
	const dd_string pompei = df_intern(df_cs("C:\\a\\pompei.jpg"));
	const dd_string naples = df_intern(df_cs("C:\\b\\naples.jpg"));
	const dd_string first = df_intern(df_cs("C:\\b\\1.jpg"));
	const dd_string second = df_intern(df_cs("C:\\b\\2.jpg"));
	const dd_string locked = df_intern(df_cs("C:\\b\\locked.jpg"));

	df_array collection;
	df_array_init(&collection, sizeof(df_dated_location));
	df_dated_location* c0 = (df_dated_location*)df_array_push(&collection);
	if (c0 != NULL)
	{
		c0->created = make_sys_date(2019, 7, 3, 10, 0, 0);
		c0->coordinate = df_gps_make(40.75, 14.48);
		c0->path = pompei;
	}

	df_array given;
	df_array_init(&given, sizeof(df_nearby_item));
	const df_nearby_item given_items[4] = {
		{first, make_sys_date(2019, 7, 3, 10, 5, 0), df_gps_empty(), true},
		{locked, make_sys_date(2019, 7, 3, 10, 6, 0), df_gps_empty(), false},
		{naples, make_sys_date(2019, 7, 3, 12, 0, 0), df_gps_make(40.85, 14.26), true},
		{second, make_sys_date(2019, 7, 3, 12, 10, 0), df_gps_empty(), true},
	};
	for (size_t i = 0; i < 4; ++i)
	{
		df_nearby_item* slot = (df_nearby_item*)df_array_push(&given);
		if (slot != NULL)
		{
			*slot = given_items[i];
		}
	}

	df_array groups;
	df_array_init(&groups, sizeof(df_location_suggestion));
	(void)df_suggest_nearby_places(&given, &collection, NULL, DF_NEARBY_PLACE_GAP_S, &groups);

	if (df_expect_size_eq(t, 2u, groups.count, "a group for each photo with a place", __FILE__, __LINE__))
	{
		const df_location_suggestion* g0 = (const df_location_suggestion*)df_array_at(&groups, 0);
		const df_location_suggestion* g1 = (const df_location_suggestion*)df_array_at(&groups, 1);

		df_expect_text_ieq(t, pompei, g0->located.path, "the collection's photo lends its place", __FILE__, __LINE__);
		if (df_expect_size_eq(t, 1u, g0->items.count, "to the one taken near it that can take one", __FILE__, __LINE__))
		{
			const df_unplaced_item* u0 = (const df_unplaced_item*)df_array_at(&g0->items, 0);
			df_expect_text_ieq(t, first, u0->path, "and not to one whose place cannot be written", __FILE__, __LINE__);
		}

		df_expect_text_ieq(t, naples, g1->located.path, "a photo given with a place lends its own", __FILE__, __LINE__);
		if (df_expect_size_eq(t, 1u, g1->items.count, "and is not offered one", __FILE__, __LINE__))
		{
			const df_unplaced_item* u1 = (const df_unplaced_item*)df_array_at(&g1->items, 0);
			df_expect_text_ieq(t, second, u1->path, "to the one taken ten minutes after it", __FILE__, __LINE__);
		}
	}
	for (size_t i = 0; i < groups.count; ++i)
	{
		df_location_suggestion_free((df_location_suggestion*)df_array_at(&groups, i));
	}
	df_array_free(&groups);

	df_hash placed;
	df_hash_init(&placed);
	(void)df_hash_put(&placed, df_hash_string_nocase(naples), 1u);

	df_array after_placing;
	df_array_init(&after_placing, sizeof(df_location_suggestion));
	(void)df_suggest_nearby_places(&given, &collection, &placed, DF_NEARBY_PLACE_GAP_S, &after_placing);

	if (df_expect_size_eq(t, 1u, after_placing.count, "a place the review wrote lends none on", __FILE__, __LINE__))
	{
		const df_location_suggestion* g0 = (const df_location_suggestion*)df_array_at(&after_placing, 0);
		df_expect_text_ieq(t, pompei, g0->located.path, "while the others still do", __FILE__, __LINE__);
	}
	for (size_t i = 0; i < after_placing.count; ++i)
	{
		df_location_suggestion_free((df_location_suggestion*)df_array_at(&after_placing, i));
	}
	df_array_free(&after_placing);

	df_hash_free(&placed);
	df_array_free(&given);
	df_array_free(&collection);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case locations_cases[] = {
	{"Should group sidebar map by place", should_group_sidebar_map_by_place},

	/* Map tiles */
	{"Should build tile user agent", should_build_tile_user_agent},
	{"Should pack tile database keys", should_pack_tile_database_keys},
	{"Should cache tiles in a database", should_cache_tiles_in_a_database},
	{"Should prune unused tiles", should_prune_unused_tiles},
	{"Should bound tile cache by size", should_bound_tile_cache_by_size},
	/* MOD-023 - age pruning and vacuum share bounded maintenance work with size pruning. */
	{"Should budget expired tile pruning", should_budget_expired_tile_pruning},
	{"Should keep tiles inside the retention window", should_keep_tiles_inside_the_retention_window},
	/* SRC-037 - environmental tile-cache open failures must not replace healthy bytes. */
	{"Should classify tile cache open failures before replacement",
     should_classify_tile_cache_open_failures_before_replacement},
	{"Should replace an unreadable tile cache", should_replace_an_unreadable_tile_cache},
	/* MOD-022 - failed COMMIT must leave wrapper and SQLite transaction state coherent. */
	{"Should keep tile transaction bookkeeping after commit failure",
     should_keep_tile_transaction_bookkeeping_after_commit_failure},
	{"Should resolve tile cache db beside index db", should_resolve_tile_cache_db_beside_index_db},
	{"Should download only the map tiles still shown", should_download_only_the_map_tiles_still_shown},
	{"Should download the most wanted map tile first", should_download_the_most_wanted_map_tile_first},
	{"Should not ask again at once for a map tile that failed",
     should_not_ask_again_at_once_for_a_map_tile_that_failed},
	{"Should not strand tiles when the download worker is refused",
     should_not_strand_tiles_when_the_download_worker_is_refused},

	/* Map geometry */
	{"Should anchor map marker cells to world", should_anchor_map_marker_cells_to_world},
	/* UI-008 - marker snapshots are prepared before UI publication */
	{"Should publish prepared map marker snapshots", should_publish_prepared_map_marker_snapshots},
	{"Should cull prepared map marker cells to view", should_cull_prepared_map_marker_cells_to_view},
	{"Should clear map marker hits when snapshot changes", should_clear_map_marker_hits_when_snapshot_changes},
	{"Should measure distance to map cells", should_measure_distance_to_map_cells},
	{"Should build aggregate location matrix", should_build_aggregate_location_matrix},
	{"Should select thumbnail representatives while counting", should_select_thumbnail_representatives_while_counting},

	/* The sidebar globe */
	{"Should project globe coordinates", should_project_globe_coordinates},
	{"Should round trip globe pixels", should_round_trip_globe_pixels},
	{"Should rotate globe by drag", should_rotate_globe_by_drag},
	{"Should frame globe on the collection", should_frame_globe_on_the_collection},
	{"Should place a coordinate under the pointer", should_place_a_coordinate_under_the_pointer},
	{"Should refuse an incomplete explore calendar", should_refuse_an_incomplete_explore_calendar},
	{"Should count explore parts as their searches list", should_count_explore_parts_as_their_searches_list},
	{"Should fold the older years on the explore timeline", should_fold_the_older_years_on_the_explore_timeline},
	{"Should count explore calendar dates as their searches list",
     should_count_explore_calendar_dates_as_their_searches_list},
	{"Should count a person's years from their confirmed and named items",
     should_count_a_persons_years_from_their_confirmed_and_named_items},
	{"Should rank the people most often with a person", should_rank_the_people_most_often_with_a_person},
	{"Should cluster explore places by scale", should_cluster_explore_places_by_scale},

	/* Gazetteer lookup */
	/* MOD-003/MOD-004/MOD-005 - canonical country identity and bounded gazetteer lookup */
	{"Should list every place once in the Location lookup tables", should_list_every_place_once_in_the_lookup_tables},
	{"Should find Location", should_find_location},
	{"Should return no place for empty location lookup", should_return_no_place_for_empty_location_lookup},
	{"Should find places across the antimeridian and poles", should_find_places_across_the_antimeridian_and_poles},
	{"Should reload location index", should_reload_location_index},
	/* Issue #119 - localized place and country names */
	{"Should offset localized name", should_offset_localized_name},

	/* Place naming */
	{"Should read place qualification level", should_read_place_qualification_level},
	{"Should compose qualified place name", should_compose_qualified_place_name},
	{"Should bound place attribution", should_bound_place_attribution},
	{"Should describe bearing", should_describe_bearing},
	{"Should attribute from the place find closest names", should_attribute_from_the_place_find_closest_names},

	/* Location search */
	{"Should recover from an empty location search", should_recover_from_an_empty_location_search},
	{"Should reproduce a location group from its header", should_reproduce_a_location_group_from_its_header},
	{"Should search unbuilt height classes as typed", should_search_unbuilt_height_classes_as_typed},
	{"Should step search distance", should_step_search_distance},
	{"Should read only signed numbers as a coordinate", should_read_only_signed_numbers_as_a_coordinate},
	{"Should resolve location vocabulary", should_resolve_location_vocabulary},
	{"Should read every location scope from one table", should_read_every_location_scope_from_one_table},
	{"Should complete locations as search terms", should_complete_locations_as_search_terms},
	{"Should match location radius and presence", should_match_location_radius_and_presence},
	{"Should search suburbs by their enclosing city", should_search_suburbs_by_their_enclosing_city},
	{"Should search GPS faces and metadata as independent words",
     should_search_gps_faces_and_metadata_as_independent_words},

	/* Map areas */
	{"Should open a map area as a place and radius", should_open_a_map_area_as_a_place_and_radius},
	{"Should contain map location cells", should_contain_map_location_cells},
	{"Should scale map location cells", should_scale_map_location_cells},
	{"Should average map location coordinates", should_average_map_location_coordinates},
	{"Should resolve named map area on demand", should_resolve_named_map_area_on_demand},
	{"Should parse map area", should_parse_map_area},

	/* Visits and timeline */
	{"Should derive visits from a result set", should_derive_visits_from_a_result_set},
	{"Should publish visits to a new view", should_publish_visits_to_a_new_view},
	{"Should split a cluster at long gaps", should_split_a_cluster_at_long_gaps},
	{"Should centre a visit across the antimeridian", should_centre_a_visit_across_the_antimeridian},
	{"Should tell text only namesakes apart", should_tell_text_only_namesakes_apart},
	{"Should exclude items that cannot sit on a timeline", should_exclude_items_that_cannot_sit_on_a_timeline},
	{"Should count a state only sample as located", should_count_a_state_only_sample_as_located},
	/* MOD-006 - place breakdown identity case folding */
	{"Should fold place breakdown identity case", should_fold_place_breakdown_identity_case},
	{"Should reproduce a place breakdown from its chip", should_reproduce_a_place_breakdown_from_its_chip},
	/* MOD-007/MOD-008 - deterministic non-overlapping place breakdown predicates */
	{"Should merge overlapping partial place breakdowns", should_merge_overlapping_partial_place_breakdowns},
	{"Should drop unbounded partial place breakdowns", should_drop_unbounded_partial_place_breakdowns},
	{"Should keep the largest partial place candidate", should_keep_the_largest_partial_place_candidate},
	{"Should keep random place breakdown predicates authoritative",
     should_keep_random_place_breakdown_predicates_authoritative},
	/* MOD-008 - collapse work scales with identities, not identity pairs */
	{"Should bound place breakdown collapse work", should_bound_place_breakdown_collapse_work},
	{"Should cancel place breakdown derivation", should_cancel_place_breakdown_derivation},
	{"Should tell two place chips apart", should_tell_two_place_chips_apart},
	{"Should suppress an era until the query names it", should_suppress_an_era_until_the_query_names_it},
	{"Should run the search a timeline node promises", should_run_the_search_a_timeline_node_promises},

	/* Places from nearby photos */
	{"Should suggest places from nearby photos", should_suggest_places_from_nearby_photos},

	/* Release-only in C++ (#ifndef _DEBUG); skips at runtime in debug builds */
	{"Should Find Closest Location", should_find_closest_location},
};

const dd_test_suite df_test_locations_suite = {
	"locations",
	locations_cases,
	sizeof locations_cases / sizeof locations_cases[0],
};
