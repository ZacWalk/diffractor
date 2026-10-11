// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Index and database tests (part 2). Verifies duplicate bucket bounds, presence,
// stale result discarding, perceptual hash prediction, concurrent indexing, folder validation
// retries/deferrals, postings/trigram/search index, thumbnail staging/trimming/planning,
// metadata packing, subtitle sidecars, and cloud placeholder hydration/dehydration.

#include "app_perf.h"
#include "app_settings.h"
#include "app_util.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "metadata.h"
#include "model.h"
#include "model_db.h"
#include "model_db_pack.h"
#include "model_display.h"
#include "model_explore.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_index_duplicates.h"
#include "model_index_internal.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_postings.h"
#include "model_property.h"
#include "model_search.h"
#include "model_search_index.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "ui_view.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- Local test helpers -------------------------------------------------------------------------------------- */

static bool test_ifind(const dd_string text, const dd_string sub)
{
	size_t at = 0;
	return txt_ifind(text, sub, &at);
}

static int64_t test_make_date(int32_t y, int32_t m, int32_t d, int32_t hh, int32_t mm, int32_t ss)
{
	const txt_day day = {y, m, d, hh, mm, ss};
	return (int64_t)txt_date_from_day(day).intervals;
}

static dd_string test_combine(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static void test_write_text_file(dd_string path, dd_string text)
{
	(void)df_test_write_file(path, dd_view_of(text.p, text.len));
}

static void test_copy_file(dd_string src, dd_string dst)
{
	sys_transfer_options opts;
	memset(&opts, 0, sizeof opts);
	sys_transfer_result res;
	memset(&res, 0, sizeof res);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	(void)sys_copy_file(src, dst, &opts, &scratch, &res, NULL);
	dd_arena_free(&scratch);
}

static dd_string test_replace_ext(dd_string path, dd_string new_ext, dd_slice_u8 out)
{
	const dd_string ext = sys_path_extension(path);
	const size_t stem_len = ext.len <= path.len ? path.len - ext.len : path.len;
	char buf[DF_PATH_CAP];
	const int n = snprintf(buf, sizeof buf, "%.*s%.*s", (int)stem_len, (const char*)path.p, (int)new_ext.len,
	                       (const char*)new_ext.p);
	if (n <= 0 || (size_t)n >= sizeof buf)
	{
		return df_string_empty();
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)n));
}

static df_item test_load_item(df_index_state* index, dd_string path, bool load_thumb)
{
	const dd_string folder_path = sys_path_folder(path);
	const df_validate_folder_result v = df_index_state_validate_folder(index, folder_path, true, sys_utc_now());
	df_item item;
	memset(&item, 0, sizeof item);
	if (v.folder != NULL)
	{
		const df_index_file* file = df_index_folder_find_file(v.folder, sys_path_file_name(path));
		if (file != NULL)
		{
			df_item_init_file(&item, v.folder, file);
			df_item* live_p = &item;
			df_items_set_live_for_test(&live_p, 1);
			df_index_state_scan_listed_item(index, &item, load_thumb, true);
			df_items_set_live_for_test(NULL, 0);
			df_index_file updated;
			if (df_index_state_find_item(index, path, &updated))
			{
				const df_index_folder* cur = df_index_items_find(&index->items, folder_path);
				if (cur != NULL)
				{
					const df_index_file* cur_file = df_index_folder_find_file(cur, sys_path_file_name(path));
					if (cur_file != NULL)
					{
						df_item_update(&item, cur, cur_file);
					}
					df_index_folder_release(cur);
				}
			}
		}
		df_index_folder_release(v.folder);
	}
	df_index_folder_retain(item.folder);
	return item;
}

static void test_free_item(df_item* item)
{
	if (item->folder != NULL)
	{
		df_index_folder_release(item->folder);
		item->folder = NULL;
	}
	item->file = NULL;
}

static dd_string make_numbered_tags(dd_string prefix, int32_t count, dd_slice_u8 out)
{
	size_t pos = 0;
	for (int32_t i = 0; i < count; ++i)
	{
		char tag[64];
		const int n = snprintf(tag, sizeof tag, i == 0 ? "%.*s%" PRId32 : " %.*s%" PRId32, (int)prefix.len,
		                       (const char*)prefix.p, i);
		if (n <= 0 || pos + (size_t)n >= out.len)
		{
			break;
		}
		memcpy(out.p + pos, tag, (size_t)n);
		pos += (size_t)n;
	}
	if (pos < out.len)
	{
		out.p[pos] = 0;
	}
	return dd_string_make(out.p, pos);
}

static df_db_item make_cached_tag_item(dd_string name, dd_string tags)
{
	df_db_item item;
	memset(&item, 0, sizeof item);
	item.path = df_intern(name);
	item.has_metadata = true;
	item.metadata.file_name = df_interned_of(item.path);
	item.metadata.tags = df_interned_of(tags);
	item.metadata_scanned = sys_utc_now();
	return item;
}

static void publish_test_tag_scan(df_index_state* index, dd_string path, dd_string tag)
{
	df_index_file found;
	memset(&found, 0, sizeof found);
	(void)df_index_state_find_item(index, path, &found);
	const dd_string folder_path = sys_path_folder(path);
	const df_index_folder* folder = df_index_items_find(&index->items, folder_path);
	df_item item;
	memset(&item, 0, sizeof item);
	if (folder != NULL)
	{
		const df_index_file* file = df_index_folder_find_file(folder, sys_path_file_name(path));
		if (file != NULL)
		{
			df_item_init_file(&item, folder, file);
		}
		df_index_folder_release(folder);
	}
	const df_item_scan_request request = df_index_state_make_scan_request(&item, false);
	df_file_scan_result sr;
	df_file_scan_result_init(&sr);
	sr.success = true;
	dd_string* kw = (dd_string*)df_array_push(&sr.keywords);
	if (kw != NULL)
	{
		*kw = df_intern(tag);
	}
	df_index_state_apply_scan_now(index, &request, &sr, true, sys_utc_now(), false);
	df_file_scan_result_free(&sr);
}

typedef struct describe_query_ctx
{
	df_array lines; /* dd_string (interned) */
} describe_query_ctx;

static int32_t cmp_dd_string_asc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string sa = *(const dd_string*)a;
	const dd_string sb = *(const dd_string*)b;
	const size_t min_len = sa.len < sb.len ? sa.len : sb.len;
	const int r = min_len > 0 ? memcmp(sa.p, sb.p, min_len) : 0;
	if (r != 0)
	{
		return r < 0 ? -1 : 1;
	}
	if (sa.len < sb.len)
	{
		return -1;
	}
	return sa.len > sb.len ? 1 : 0;
}

static void describe_query_cb(void* ctx, df_array* items, bool complete)
{
	(void)complete;
	describe_query_ctx* dq = (describe_query_ctx*)ctx;
	for (size_t i = 0; i < items->count; ++i)
	{
		const df_query_item* item = (const df_query_item*)df_array_at(items, i);
		char line[DF_PATH_CAP + 256];
		int n = 0;
		if (item->kind == DF_QUERY_ITEM_FOLDER)
		{
			n = snprintf(line, sizeof line, "folder %.*s", (int)item->folder_path.len,
			             (const char*)item->folder_path.p);
		}
		else
		{
			const uint32_t key_id = item->match.key != DF_PROP_NONE ? (uint32_t)item->match.key : 0u;
			n = snprintf(line, sizeof line, "%.*s %d %u %.*s", (int)item->path.len, (const char*)item->path.p,
			             (int)item->match.type, key_id, (int)item->match.text.len, (const char*)item->match.text.p);
		}
		if (n > 0 && (size_t)n < sizeof line)
		{
			dd_string* slot = (dd_string*)df_array_push(&dq->lines);
			if (slot != NULL)
			{
				*slot = df_intern(dd_string_make((const uint8_t*)line, (size_t)n));
			}
		}
	}
}

static void describe_query_items(df_index_state* index, const df_search* search, df_search_execution execution,
                                 df_array* out_bytes)
{
	describe_query_ctx dq;
	df_array_init(&dq.lines, sizeof(dd_string));
	df_index_state_query_items(index, search, describe_query_cb, &dq, &df_test_cancel, df_test_cancel_gen, execution);
	(void)df_array_sort(&dq.lines, cmp_dd_string_asc, NULL);
	df_array_clear(out_bytes);
	for (size_t i = 0; i < dq.lines.count; ++i)
	{
		const dd_string s = *(const dd_string*)df_array_at(&dq.lines, i);
		(void)df_array_append(out_bytes, dd_view_of(s.p, s.len));
		const uint8_t nl = '\n';
		(void)df_array_append(out_bytes, dd_view_of(&nl, 1));
	}
	df_array_free(&dq.lines);
}

static void make_search_index_collection(dd_string folder, df_index_state* index)
{
	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* fp = (dd_string*)df_array_push(&roots.folders);
	if (fp != NULL)
	{
		*fp = df_intern(folder);
	}
	df_index_state_index_roots(index, &roots, (dd_view_string){NULL, 0});
	/* No database: nothing more is coming from a cache, as on a first run. */
	df_index_state_cache_load_complete(index);
	df_index_state_index_folders(index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(index, &df_test_cancel, df_test_cancel_gen);
	df_index_roots_free(&roots);
}

static uint64_t count_found(df_index_state* index, dd_string query)
{
	df_search search;
	df_search_init(&search);
	(void)df_search_parse(query, &search);
	const df_file_group_histogram h = df_index_state_count_matches(index, &search, &df_test_cancel, df_test_cancel_gen,
	                                                               DF_SEARCH_EXECUTION_AUTOMATIC);
	return df_file_group_histogram_total_items(&h).count;
}

/* Items for copies of Test.jpg in a folder of their own, indexed and on screen, as a view's working set
   holds them. */
static void make_visible_test_jpegs(df_index_state* index, int32_t count, df_item_set* out_items)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("plan"), dd_slice_of(folder_buf, sizeof folder_buf));
	uint8_t path_buf[DF_PATH_CAP];
	uint8_t test_jpg_buf[DF_PATH_CAP];
	const dd_string src_folder = df_test_files_folder(dd_slice_of(path_buf, sizeof path_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(test_jpg_buf, sizeof test_jpg_buf));

	df_array paths;
	df_array_init(&paths, sizeof(dd_string));
	for (int32_t i = 0; i < count; ++i)
	{
		char name[32];
		(void)snprintf(name, sizeof name, "plan-%" PRId32 ".jpg", i);
		const dd_string dst = test_combine(folder, df_cs(name), dd_slice_of(path_buf, sizeof path_buf));
		test_copy_file(test_jpg, dst);
		dd_string* slot = (dd_string*)df_array_push(&paths);
		if (slot != NULL)
		{
			*slot = df_intern(dst);
		}
	}

	const df_validate_folder_result v = df_index_state_validate_folder(index, folder, true, sys_utc_now());
	for (size_t i = 0; i < paths.count; ++i)
	{
		const dd_string path = *(const dd_string*)df_array_at(&paths, i);
		const df_index_file* file = v.folder != NULL ? df_index_folder_find_file(v.folder, sys_path_file_name(path))
		                                             : NULL;
		if (file != NULL)
		{
			df_item item;
			df_item_init_file(&item, v.folder, file);
			df_item_set_visible(&item, true);
			(void)df_item_set_add(out_items, &item);
		}
	}
	if (v.folder != NULL)
	{
		df_index_folder_release(v.folder);
	}
	df_array_free(&paths);
}

/* ---- Tests --------------------------------------------------------------------------------------------------- */

static void should_bound_weak_duplicate_buckets(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t copy_root_buf[DF_PATH_CAP];
		uint8_t first_buf[DF_PATH_CAP];
		uint8_t second_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_index_state exact_index;
		uint8_t cached_root_buf[DF_PATH_CAP];
		uint8_t cached_leaf_buf[DF_PATH_CAP];
		uint8_t temp_parent_buf[DF_PATH_CAP];
		df_index_state cached_index;
		uint8_t img1_buf[DF_PATH_CAP];
		uint8_t outside_buf[DF_PATH_CAP];
		uint8_t dated_parent_buf[DF_PATH_CAP];
		uint8_t dated_root_buf[DF_PATH_CAP];
		uint8_t dated_left_buf[DF_PATH_CAP];
		uint8_t dated_right_buf[DF_PATH_CAP];
		df_index_state dated_index;
		uint8_t dated_left_img_buf[DF_PATH_CAP];
		uint8_t ov_parent_buf[DF_PATH_CAP];
		uint8_t ov_root_buf[DF_PATH_CAP];
		uint8_t ov_left_buf[DF_PATH_CAP];
		uint8_t ov_right_buf[DF_PATH_CAP];
		df_index_state ov_index;
		uint8_t ov_left_mp4_buf[DF_PATH_CAP];
		uint8_t onv_root_buf[DF_PATH_CAP];
		uint8_t onv_left_buf[DF_PATH_CAP];
		uint8_t onv_right_buf[DF_PATH_CAP];
		uint8_t onv_lfile_buf[DF_PATH_CAP];
		uint8_t onv_rfile_buf[DF_PATH_CAP];
		df_index_state onv_index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string root = df_test_temps_next_folder(df_cs("weak-duplicates"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));

	for (int32_t i = 0; i < 160; ++i)
	{
		char name[32];
		(void)snprintf(name, sizeof name, "weak-%" PRId32 ".txt", i);
		const dd_string p = test_combine(root, df_cs(name),
		                                 dd_slice_of(fixture_scratch->file_buf, sizeof fixture_scratch->file_buf));
		test_write_text_file(p, df_cs("same-size"));
	}

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_update_predictions(&fixture_scratch->index);

	df_expect_bool_eq(t, true, fixture_scratch->index.stats.indexed_max_compare_count <= 1,
	                  "weak size or timestamp buckets do not drive all-pairs comparison", __FILE__, __LINE__);
	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);

	const dd_string copy_root = df_test_temps_next_folder(df_cs("exact-duplicates"),
	                                                      dd_slice_of(fixture_scratch->copy_root_buf,
	                                                                  sizeof fixture_scratch->copy_root_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	const dd_string first = test_combine(copy_root, df_cs("first.jpg"),
	                                     dd_slice_of(fixture_scratch->first_buf, sizeof fixture_scratch->first_buf));
	const dd_string second = test_combine(copy_root, df_cs("second.jpg"),
	                                      dd_slice_of(fixture_scratch->second_buf, sizeof fixture_scratch->second_buf));
	test_copy_file(test_jpg, first);
	test_copy_file(test_jpg, second);

	df_index_state_init(&fixture_scratch->exact_index, &fixture_scratch->locations);
	df_index_roots exact_roots;
	df_index_roots_init(&exact_roots);
	rp = (dd_string*)df_array_push(&exact_roots.folders);
	*rp = df_intern(copy_root);
	df_index_state_index_roots(&fixture_scratch->exact_index, &exact_roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->exact_index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&fixture_scratch->exact_index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&fixture_scratch->exact_index);

	df_index_file first_file;
	df_index_file second_file;
	(void)df_index_state_find_item(&fixture_scratch->exact_index, first, &first_file);
	(void)df_index_state_find_item(&fixture_scratch->exact_index, second, &second_file);

	df_expect_u32_eq(t, 2u, first_file.duplicates.count, "exact duplicates are still grouped", __FILE__, __LINE__);
	df_expect_u32_eq(t, first_file.duplicates.group, second_file.duplicates.group, "exact duplicates share a group",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_COPY_GRADE_IDENTICAL, (int32_t)first_file.duplicates.grade,
	                 "exact duplicates keep the strongest grade", __FILE__, __LINE__);
	df_index_roots_free(&exact_roots);
	df_index_state_free(&fixture_scratch->exact_index);

	const dd_string temp_base = df_test_temps_next_folder(df_cs("case-duplicates-base"),
	                                                      dd_slice_of(fixture_scratch->temp_parent_buf,
	                                                                  sizeof fixture_scratch->temp_parent_buf));
	const dd_string cached_root = test_combine(temp_base, df_cs("case-duplicates"),
	                                           dd_slice_of(fixture_scratch->cached_root_buf,
	                                                       sizeof fixture_scratch->cached_root_buf));
	const dd_string cached_leaf = test_combine(cached_root, df_cs("offline"),
	                                           dd_slice_of(fixture_scratch->cached_leaf_buf,
	                                                       sizeof fixture_scratch->cached_leaf_buf));

	df_db_item cached_items[2];
	memset(cached_items, 0, sizeof cached_items);
	cached_items[0].path = df_intern(df_cs("IMG_1.JPG"));
	cached_items[1].path = df_intern(df_cs("img_1.jpg"));

	df_index_state_init(&fixture_scratch->cached_index, &fixture_scratch->locations);
	df_index_state_merge_folder(&fixture_scratch->cached_index, cached_root, (df_db_item_view){NULL, 0});
	df_index_state_merge_folder(&fixture_scratch->cached_index, cached_leaf, (df_db_item_view){cached_items, 2});
	df_index_state_cache_load_complete(&fixture_scratch->cached_index);

	df_index_roots cached_roots;
	df_index_roots_init(&cached_roots);
	rp = (dd_string*)df_array_push(&cached_roots.folders);
	*rp = df_intern(cached_root);
	df_index_state_index_roots(&fixture_scratch->cached_index, &cached_roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->cached_index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_update_predictions(&fixture_scratch->cached_index);

	const dd_string img1_path = test_combine(cached_leaf, df_cs("IMG_1.JPG"),
	                                         dd_slice_of(fixture_scratch->img1_buf, sizeof fixture_scratch->img1_buf));
	df_index_file img1_file;
	memset(&img1_file, 0, sizeof img1_file);
	(void)df_index_state_find_item(&fixture_scratch->cached_index, img1_path, &img1_file);
	df_expect_u32_eq(t, 0u, img1_file.duplicates.count,
	                 "same-name matching needs a valid date when rows are cached offline", __FILE__, __LINE__);

	const dd_string outside_path = test_combine(sys_path_folder(cached_root), df_cs("IMG_1.JPG"),
	                                            dd_slice_of(fixture_scratch->outside_buf,
	                                                        sizeof fixture_scratch->outside_buf));
	df_index_file outside_info = df_make_index_file_info(0);
	df_index_folder* outside_folder = df_index_folder_make(1, 0);
	outside_folder->path = df_intern(sys_path_folder(outside_path));
	outside_folder->name = df_intern(sys_path_file_name(outside_folder->path));
	df_index_folder_files_to_fill(outside_folder)[0] = outside_info;
	df_index_folder_files_to_fill(outside_folder)[0].name = df_interned_of(df_cs("IMG_1.JPG"));
	df_item outside;
	df_item_init_file(&outside, outside_folder, &outside_folder->files[0]);
	df_item_set outside_set;
	df_item_set_init(&outside_set);
	(void)df_item_set_add(&outside_set, &outside);
	df_index_state_set_test_presence_target(&outside_set);
	df_index_state_queue_update_presence(&fixture_scratch->cached_index, &outside_set);
	df_index_state_set_test_presence_target(NULL);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_UNKNOWN, (int32_t)df_item_set_at(&outside_set, 0)->presence,
	                 "presence also refuses same-name pairs with no valid date", __FILE__, __LINE__);
	df_item_set_free(&outside_set);
	df_index_folder_release(outside_folder);
	df_index_roots_free(&cached_roots);
	df_index_state_free(&fixture_scratch->cached_index);

	const dd_string dated_parent = test_combine(temp_base, df_cs("dated-name-duplicates-parent"),
	                                            dd_slice_of(fixture_scratch->dated_parent_buf,
	                                                        sizeof fixture_scratch->dated_parent_buf));
	const dd_string dated_root = test_combine(dated_parent, df_cs("dated-name-duplicates"),
	                                          dd_slice_of(fixture_scratch->dated_root_buf,
	                                                      sizeof fixture_scratch->dated_root_buf));
	const dd_string dated_left = test_combine(dated_root, df_cs("left"),
	                                          dd_slice_of(fixture_scratch->dated_left_buf,
	                                                      sizeof fixture_scratch->dated_left_buf));
	const dd_string dated_right = test_combine(dated_root, df_cs("right"),
	                                           dd_slice_of(fixture_scratch->dated_right_buf,
	                                                       sizeof fixture_scratch->dated_right_buf));
	const int64_t dated = test_make_date(2026, 2, 3, 4, 5, 6);

	df_db_item dated_left_item;
	memset(&dated_left_item, 0, sizeof dated_left_item);
	dated_left_item.path = df_intern(df_cs("IMG_1.JPG"));
	dated_left_item.has_metadata = true;
	dated_left_item.metadata.file_name = df_interned_of(dated_left_item.path);
	df_date_pack_add(&dated_left_item.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, dated, DF_DATE_PACK_NO_OFFSET);

	df_db_item dated_right_item = dated_left_item;

	df_index_state_init(&fixture_scratch->dated_index, &fixture_scratch->locations);
	df_index_state_merge_folder(&fixture_scratch->dated_index, dated_root, (df_db_item_view){NULL, 0});
	df_index_state_merge_folder(&fixture_scratch->dated_index, dated_left, (df_db_item_view){&dated_left_item, 1});
	df_index_state_merge_folder(&fixture_scratch->dated_index, dated_right, (df_db_item_view){&dated_right_item, 1});
	df_index_state_cache_load_complete(&fixture_scratch->dated_index);

	df_index_roots dated_roots;
	df_index_roots_init(&dated_roots);
	rp = (dd_string*)df_array_push(&dated_roots.folders);
	*rp = df_intern(dated_root);
	df_index_state_index_roots(&fixture_scratch->dated_index, &dated_roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->dated_index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_update_predictions(&fixture_scratch->dated_index);

	const dd_string dated_left_img = test_combine(dated_left, df_cs("IMG_1.JPG"),
	                                              dd_slice_of(fixture_scratch->dated_left_img_buf,
	                                                          sizeof fixture_scratch->dated_left_img_buf));
	df_index_file dated_dups_file;
	memset(&dated_dups_file, 0, sizeof dated_dups_file);
	(void)df_index_state_find_item(&fixture_scratch->dated_index, dated_left_img, &dated_dups_file);
	df_expect_u32_eq(t, 2u, dated_dups_file.duplicates.count, "same-name rows with a valid equal date still group",
	                 __FILE__, __LINE__);

	df_index_file dated_outside_info = df_make_index_file_info(dated);
	dated_outside_info.has_metadata = true;
	df_date_pack_add(&dated_outside_info.metadata.dates, DF_DATE_SOURCE_EXIF_ORIGINAL, dated, DF_DATE_PACK_NO_OFFSET);
	df_index_folder* dated_out_folder = df_index_folder_make(1, 0);
	dated_out_folder->path = df_intern(sys_path_folder(dated_root));
	dated_out_folder->name = df_intern(sys_path_file_name(dated_out_folder->path));
	df_index_folder_files_to_fill(dated_out_folder)[0] = dated_outside_info;
	df_index_folder_files_to_fill(dated_out_folder)[0].name = df_interned_of(df_cs("img_1.jpg"));
	df_item dated_outside;
	df_item_init_file(&dated_outside, dated_out_folder, &dated_out_folder->files[0]);
	df_item_set dated_outside_set;
	df_item_set_init(&dated_outside_set);
	(void)df_item_set_add(&dated_outside_set, &dated_outside);
	df_index_state_set_test_presence_target(&dated_outside_set);
	df_index_state_queue_update_presence(&fixture_scratch->dated_index, &dated_outside_set);
	df_index_state_set_test_presence_target(NULL);
	const uint8_t dated_presence = df_item_set_at(&dated_outside_set, 0)->presence;
	df_expect_bool_eq(t, true,
	                  dated_presence == DF_ITEM_PRESENCE_SIMILAR_IN || dated_presence == DF_ITEM_PRESENCE_NEWER_IN ||
	                      dated_presence == DF_ITEM_PRESENCE_OLDER_IN,
	                  "same-name rows with a valid equal date still match presence", __FILE__, __LINE__);
	df_item_set_free(&dated_outside_set);
	df_index_folder_release(dated_out_folder);
	df_index_roots_free(&dated_roots);
	df_index_state_free(&fixture_scratch->dated_index);

	const dd_string ov_parent = test_combine(temp_base, df_cs("offline-video-parent"),
	                                         dd_slice_of(fixture_scratch->ov_parent_buf,
	                                                     sizeof fixture_scratch->ov_parent_buf));
	const dd_string ov_root = test_combine(ov_parent, df_cs("offline-video"),
	                                       dd_slice_of(fixture_scratch->ov_root_buf,
	                                                   sizeof fixture_scratch->ov_root_buf));
	const dd_string ov_left = test_combine(ov_root, df_cs("trip-a"),
	                                       dd_slice_of(fixture_scratch->ov_left_buf,
	                                                   sizeof fixture_scratch->ov_left_buf));
	const dd_string ov_right = test_combine(ov_root, df_cs("trip-b"),
	                                        dd_slice_of(fixture_scratch->ov_right_buf,
	                                                    sizeof fixture_scratch->ov_right_buf));

	df_db_item ov_item;
	memset(&ov_item, 0, sizeof ov_item);
	ov_item.path = df_intern(df_cs("GOPR0001.MP4"));

	df_index_state_init(&fixture_scratch->ov_index, &fixture_scratch->locations);
	df_index_state_merge_folder(&fixture_scratch->ov_index, ov_root, (df_db_item_view){NULL, 0});
	df_index_state_merge_folder(&fixture_scratch->ov_index, ov_left, (df_db_item_view){&ov_item, 1});
	df_index_state_merge_folder(&fixture_scratch->ov_index, ov_right, (df_db_item_view){&ov_item, 1});
	df_index_state_cache_load_complete(&fixture_scratch->ov_index);

	df_index_roots ov_roots;
	df_index_roots_init(&ov_roots);
	rp = (dd_string*)df_array_push(&ov_roots.folders);
	*rp = df_intern(ov_root);
	df_index_state_index_roots(&fixture_scratch->ov_index, &ov_roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->ov_index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_update_predictions(&fixture_scratch->ov_index);

	const dd_string ov_left_mp4 = test_combine(ov_left, df_cs("GOPR0001.MP4"),
	                                           dd_slice_of(fixture_scratch->ov_left_mp4_buf,
	                                                       sizeof fixture_scratch->ov_left_mp4_buf));
	df_index_file ov_found;
	memset(&ov_found, 0, sizeof ov_found);
	(void)df_index_state_find_item(&fixture_scratch->ov_index, ov_left_mp4, &ov_found);
	df_expect_u32_eq(t, 0u, ov_found.duplicates.group, "offline same-name videos with unknown size do not group",
	                 __FILE__, __LINE__);
	df_index_roots_free(&ov_roots);
	df_index_state_free(&fixture_scratch->ov_index);

	const dd_string onv_root = df_test_temps_next_folder(df_cs("online-video-size"),
	                                                     dd_slice_of(fixture_scratch->onv_root_buf,
	                                                                 sizeof fixture_scratch->onv_root_buf));
	const dd_string onv_left = test_combine(onv_root, df_cs("trip-a"),
	                                        dd_slice_of(fixture_scratch->onv_left_buf,
	                                                    sizeof fixture_scratch->onv_left_buf));
	const dd_string onv_right = test_combine(onv_root, df_cs("trip-b"),
	                                         dd_slice_of(fixture_scratch->onv_right_buf,
	                                                     sizeof fixture_scratch->onv_right_buf));
	(void)sys_dir_create(onv_left, NULL);
	(void)sys_dir_create(onv_right, NULL);
	const dd_string onv_lfile = test_combine(onv_left, df_cs("GOPR0001.MP4"),
	                                         dd_slice_of(fixture_scratch->onv_lfile_buf,
	                                                     sizeof fixture_scratch->onv_lfile_buf));
	const dd_string onv_rfile = test_combine(onv_right, df_cs("GOPR0001.MP4"),
	                                         dd_slice_of(fixture_scratch->onv_rfile_buf,
	                                                     sizeof fixture_scratch->onv_rfile_buf));
	test_write_text_file(onv_lfile, df_cs("video-bytes"));
	test_write_text_file(onv_rfile, df_cs("video-bytes"));

	df_index_state_init(&fixture_scratch->onv_index, &fixture_scratch->locations);
	df_index_roots onv_roots;
	df_index_roots_init(&onv_roots);
	rp = (dd_string*)df_array_push(&onv_roots.folders);
	*rp = df_intern(onv_root);
	df_index_state_index_roots(&fixture_scratch->onv_index, &onv_roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->onv_index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_update_predictions(&fixture_scratch->onv_index);

	df_index_file onv_found;
	(void)df_index_state_find_item(&fixture_scratch->onv_index, onv_lfile, &onv_found);
	df_expect_u32_eq(t, 2u, onv_found.duplicates.count, "same-name videos with known equal size still group", __FILE__,
	                 __LINE__);

	df_index_roots_free(&onv_roots);
	df_index_state_free(&fixture_scratch->onv_index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Issue #137 - the duplicate badge showed "1" on files that have no duplicate at all, because the
// count includes the file itself. A badge reporting a number that is true of every file tells the
// reader nothing, and the reader has to learn that before they can ignore it.
static void should_badge_only_a_duplicated_item(dd_test* t)
{
	df_item_display_info info;
	memset(&info, 0, sizeof info);
	info.presence = DF_ITEM_PRESENCE_NOT_IN;

	info.duplicates = 0;
	df_expect_bool_eq(t, false, df_can_show_duplicates(&info), "an item no pass has grouped carries no badge", __FILE__,
	                  __LINE__);

	info.duplicates = 1;
	df_expect_bool_eq(t, false, df_can_show_duplicates(&info), "an item that is its own only copy carries no badge",
	                  __FILE__, __LINE__);

	info.duplicates = 2;
	df_expect_bool_eq(t, true, df_can_show_duplicates(&info), "two copies is the first count worth reporting", __FILE__,
	                  __LINE__);

	// Presence remains the gate: a count drawn while the check is still running would read as an
	// answer it has not reached.
	info.presence = DF_ITEM_PRESENCE_UNKNOWN;
	df_expect_bool_eq(t, false, df_can_show_duplicates(&info), "nothing is claimed before presence answers", __FILE__,
	                  __LINE__);
}

static void should_update_collection_presence(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t source_path_buf[DF_PATH_CAP];
		uint8_t tmp_buf[DF_PATH_CAP];
		uint8_t same_buf[DF_PATH_CAP];
		uint8_t newer_buf[DF_PATH_CAP];
		uint8_t older_buf[DF_PATH_CAP];
		uint8_t excl_buf[DF_PATH_CAP];
		uint8_t doc_png_buf[DF_PATH_CAP];
		uint8_t inc_buf[DF_PATH_CAP];
		uint8_t fld_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);
	df_test_shared_context* stc = df_test_shared_context_get(t);

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string source_path = test_combine(src_folder, df_cs("Test.jpg"),
	                                           dd_slice_of(fixture_scratch->source_path_buf,
	                                                       sizeof fixture_scratch->source_path_buf));

	df_index_file source_info;
	memset(&source_info, 0, sizeof source_info);
	(void)df_index_state_find_item(&stc->test_index, source_path, &source_info);

	const dd_string external_root = df_test_temps_next_folder(df_cs("presence-test"),
	                                                          dd_slice_of(fixture_scratch->tmp_buf,
	                                                                      sizeof fixture_scratch->tmp_buf));

	const df_index_folder* source_folder = df_index_items_find(&stc->test_index.items, src_folder);
	const df_index_file* source_file = source_folder != NULL
	                                       ? df_index_folder_find_file(source_folder, df_cs("Test.jpg"))
	                                       : NULL;

	df_item in_collection;
	memset(&in_collection, 0, sizeof in_collection);
	if (source_folder != NULL && source_file != NULL)
	{
		df_item_init_file(&in_collection, source_folder, source_file);
	}
	if (source_folder != NULL)
	{
		df_index_folder_release(source_folder);
	}

	df_index_folder* ext_same_f = df_index_folder_make(1, 0);
	ext_same_f->path = df_intern(
		test_combine(external_root, df_cs("same"),
	                 dd_slice_of(fixture_scratch->same_buf, sizeof fixture_scratch->same_buf)));
	ext_same_f->name = df_intern(df_cs("same"));
	df_index_folder_files_to_fill(ext_same_f)[0] = source_info;
	df_index_folder_files_to_fill(ext_same_f)[0].name = df_interned_of(df_cs("Test.jpg"));
	df_item possible_copy;
	df_item_init_file(&possible_copy, ext_same_f, &ext_same_f->files[0]);

	df_index_folder* ext_newer_f = df_index_folder_make(1, 0);
	ext_newer_f->path = df_intern(
		test_combine(external_root, df_cs("newer-outside"),
	                 dd_slice_of(fixture_scratch->newer_buf, sizeof fixture_scratch->newer_buf)));
	ext_newer_f->name = df_intern(df_cs("newer-outside"));
	df_index_folder_files_to_fill(ext_newer_f)[0] = source_info;
	df_index_folder_files_to_fill(ext_newer_f)[0].name = df_interned_of(df_cs("Test.jpg"));
	df_index_folder_files_to_fill(ext_newer_f)[0].crc32c = 0;
	df_index_folder_files_to_fill(ext_newer_f)[0].file_modified = test_make_date(2099, 1, 1, 0, 0, 0);
	df_item possible_older_copy;
	df_item_init_file(&possible_older_copy, ext_newer_f, &ext_newer_f->files[0]);

	df_index_folder* ext_older_f = df_index_folder_make(1, 0);
	ext_older_f->path = df_intern(
		test_combine(external_root, df_cs("older-outside"),
	                 dd_slice_of(fixture_scratch->older_buf, sizeof fixture_scratch->older_buf)));
	ext_older_f->name = df_intern(df_cs("older-outside"));
	df_index_folder_files_to_fill(ext_older_f)[0] = source_info;
	df_index_folder_files_to_fill(ext_older_f)[0].name = df_interned_of(df_cs("Test.jpg"));
	df_index_folder_files_to_fill(ext_older_f)[0].crc32c = 0;
	df_index_folder_files_to_fill(ext_older_f)[0].file_modified = test_make_date(1990, 1, 1, 0, 0, 0);
	df_item possible_newer_copy;
	df_item_init_file(&possible_newer_copy, ext_older_f, &ext_older_f->files[0]);

	const dd_string excl_dir = test_combine(src_folder, df_cs("excluded1"),
	                                        dd_slice_of(fixture_scratch->excl_buf, sizeof fixture_scratch->excl_buf));
	const dd_string doc_png = test_combine(excl_dir, df_cs("document.png"),
	                                       dd_slice_of(fixture_scratch->doc_png_buf,
	                                                   sizeof fixture_scratch->doc_png_buf));
	const dd_allocator* saved_alloc1 = df_alloc();
	df_alloc_use(NULL);
	df_item absent = test_load_item(&stc->test_index, doc_png, false);
	df_alloc_use(saved_alloc1);

	df_index_folder* ext_inc_f = df_index_folder_make(1, 0);
	ext_inc_f->path = df_intern(test_combine(external_root, df_cs("incomplete"),
	                                         dd_slice_of(fixture_scratch->inc_buf, sizeof fixture_scratch->inc_buf)));
	ext_inc_f->name = df_intern(df_cs("incomplete"));
	df_index_folder_files_to_fill(ext_inc_f)[0] = source_info;
	df_index_folder_files_to_fill(ext_inc_f)[0].name = df_interned_of(df_cs("not-present.jpg"));
	df_index_folder_files_to_fill(ext_inc_f)[0].crc32c = 0;
	df_item incomplete;
	df_item_init_file(&incomplete, ext_inc_f, &ext_inc_f->files[0]);

	df_index_folder* folder_info = df_index_folder_make(0, 0);
	folder_info->path = df_intern(test_combine(external_root, df_cs("folder"),
	                                           dd_slice_of(fixture_scratch->fld_buf, sizeof fixture_scratch->fld_buf)));
	folder_info->name = df_intern(df_cs("folder"));
	df_item folder;
	df_item_init_folder(&folder, folder_info);
	df_item_set_presence(&folder, DF_ITEM_PRESENCE_SIMILAR_IN);

	df_item_set set;
	df_item_set_init(&set);
	(void)df_item_set_add(&set, &in_collection);
	(void)df_item_set_add(&set, &possible_copy);
	(void)df_item_set_add(&set, &possible_older_copy);
	(void)df_item_set_add(&set, &possible_newer_copy);
	(void)df_item_set_add(&set, &absent);
	(void)df_item_set_add(&set, &incomplete);
	(void)df_item_set_add(&set, &folder);

	df_index_state_set_test_presence_target(&set);
	df_index_state_queue_update_presence(&stc->test_index, &set);
	df_index_state_set_test_presence_target(NULL);

	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_THIS_IN, (int32_t)df_item_set_at(&set, 0)->presence,
	                 "collection member presence", __FILE__, __LINE__);
	df_expect_u32_eq(t, source_info.duplicates.count, df_item_set_at(&set, 0)->file->duplicates.count,
	                 "collection member duplicate summary", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_SIMILAR_IN, (int32_t)df_item_set_at(&set, 1)->presence,
	                 "possible copy presence", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_OLDER_IN, (int32_t)df_item_set_at(&set, 2)->presence,
	                 "possible older collection copy presence", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_NEWER_IN, (int32_t)df_item_set_at(&set, 3)->presence,
	                 "possible newer collection copy presence", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_NOT_IN, (int32_t)df_item_set_at(&set, 4)->presence,
	                 "no possible collection copy presence", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_UNKNOWN, (int32_t)df_item_set_at(&set, 5)->presence,
	                 "incomplete presence remains provisional", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_UNKNOWN, (int32_t)df_item_set_at(&set, 6)->presence,
	                 "folder has no file presence", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0u, df_item_set_at(&set, 6)->duplicates.count, "folder has no duplicate summary", __FILE__,
	                 __LINE__);

	df_cancel scan_cancel = {0};
	const uint32_t canceled_gen = df_cancel_begin(&scan_cancel);
	const uint32_t current_gen = df_cancel_begin(&scan_cancel);
	df_index_state_scan_uncached(&stc->test_index, &scan_cancel, canceled_gen);

	df_item_set absent_set;
	df_item_set_init(&absent_set);
	(void)df_item_set_add(&absent_set, &absent);
	df_index_state_set_test_presence_target(&absent_set);
	df_index_state_queue_update_presence(&stc->test_index, &absent_set);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_UNKNOWN, (int32_t)df_item_set_at(&absent_set, 0)->presence,
	                 "absence remains provisional after an incomplete collection scan", __FILE__, __LINE__);

	const dd_allocator* saved_alloc2 = df_alloc();
	df_alloc_use(NULL);
	df_index_state_scan_uncached(&stc->test_index, &scan_cancel, current_gen);
	df_alloc_use(saved_alloc2);
	df_index_state_queue_update_presence(&stc->test_index, &absent_set);
	df_index_state_set_test_presence_target(NULL);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_NOT_IN, (int32_t)df_item_set_at(&absent_set, 0)->presence,
	                 "absence is published after the collection scan completes", __FILE__, __LINE__);

	df_item_set_free(&absent_set);
	df_item_set_free(&set);
	test_free_item(&absent);
	df_index_folder_release(ext_same_f);
	df_index_folder_release(ext_newer_f);
	df_index_folder_release(ext_older_f);
	df_index_folder_release(ext_inc_f);
	df_index_folder_release(folder_info);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_discard_stale_presence_result(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_index_folder* folder = df_index_folder_make(1, 0);
	folder->path = df_intern(df_cs("c:\\"));
	folder->name = df_intern(df_cs("c:"));
	df_index_file* f = df_index_folder_files_to_fill(folder);
	f->name = df_interned_of(df_cs("presence.jpg"));
	f->ft = df_files_file_type_from_name(df_interned_text(f->name));
	f->size = 100;
	f->file_modified = test_make_date(2020, 1, 1, 0, 0, 0);

	df_item item;
	df_item_init_file(&item, folder, f);
	df_item_set_presence(&item, DF_ITEM_PRESENCE_SIMILAR_IN);

	df_item_set set;
	df_item_set_init(&set);
	(void)df_item_set_add(&set, &item);
	df_index_state_queue_update_presence(&index, &set);

	df_index_folder* changed_folder = df_index_folder_clone(folder, 1, 0);
	df_index_file* cf = df_index_folder_files_to_fill(changed_folder);
	cf->size = 200;
	cf->file_modified = test_make_date(2021, 1, 1, 0, 0, 0);
	(void)df_item_update(&item, changed_folder, cf);

	df_expect_bool_eq(t, true, df_async_waiting(DF_QUEUE_INDEX_PRESENCE_SINGLE) > 0, "presence work was queued",
	                  __FILE__, __LINE__);
	(void)df_async_drain(1024);

	df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_SIMILAR_IN, (int32_t)item.presence,
	                 "stale presence result was discarded", __FILE__, __LINE__);

	df_item_set_free(&set);
	df_index_folder_release(folder);
	df_index_folder_release(changed_folder);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
}

static void should_discard_stale_scan_item_update(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t repl_buf[DF_PATH_CAP];
		uint8_t cur_path_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	const df_validate_folder_result v = df_index_state_validate_folder(&fixture_scratch->index,
	                                                                   sys_path_folder(file_path), true, sys_utc_now());
	const df_index_file* indexed = v.folder != NULL ? df_index_folder_find_file(v.folder, sys_path_file_name(file_path))
	                                                : NULL;

	df_item item;
	memset(&item, 0, sizeof item);
	if (v.folder != NULL && indexed != NULL)
	{
		df_item_init_file(&item, v.folder, indexed);
		df_index_state_scan_listed_item(&fixture_scratch->index, &item, false, false);
	}

	if (!df_expect_bool_eq(t, true, indexed != NULL, "the test photo is indexed", __FILE__, __LINE__))
	{
		if (v.folder != NULL)
		{
			df_index_folder_release(v.folder);
		}
		df_index_state_free(&fixture_scratch->index);
		df_location_cache_free(&fixture_scratch->locations);
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	const dd_string replacement_path = test_replace_ext(file_path, df_cs(".changed.jpg"),
	                                                    dd_slice_of(fixture_scratch->repl_buf,
	                                                                sizeof fixture_scratch->repl_buf));
	df_index_folder* repl_folder = df_index_folder_make(1, 0);
	repl_folder->path = df_intern(sys_path_folder(replacement_path));
	repl_folder->name = df_intern(sys_path_file_name(repl_folder->path));
	df_index_folder_files_to_fill(repl_folder)[0] = *indexed;
	df_index_folder_files_to_fill(repl_folder)[0].name = df_interned_of(sys_path_file_name(replacement_path));
	(void)df_item_update(&item, repl_folder, &repl_folder->files[0]);
	(void)df_async_drain(1024);

	const dd_string cur_path = df_item_path(&item, dd_slice_of(fixture_scratch->cur_path_buf,
	                                                           sizeof fixture_scratch->cur_path_buf));
	df_expect_bool_eq(t, true, df_item_key(replacement_path) == df_item_key(cur_path),
	                  "stale scan item update was discarded", __FILE__, __LINE__);

	if (v.folder != NULL)
	{
		df_index_folder_release(v.folder);
	}
	df_index_folder_release(repl_folder);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_discard_stale_crc_result(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_index_folder* folder = df_index_folder_make(1, 0);
	folder->path = df_intern(df_cs("c:\\"));
	folder->name = df_intern(df_cs("c:"));
	df_index_file* f = df_index_folder_files_to_fill(folder);
	f->name = df_interned_of(df_cs("crc.jpg"));
	f->ft = df_files_file_type_from_name(df_interned_text(f->name));
	f->size = 100;
	f->file_modified = test_make_date(2026, 1, 1, 10, 0, 0);
	const dd_string path = df_intern(df_cs("c:\\crc.jpg"));

	df_item item;
	df_item_init_file(&item, folder, f);
	df_item* live_item = &item;
	df_items_set_live_for_test(&live_item, 1);
	df_index_state_publish_crc(&index, item.key, path, f->size, f->file_modified, DF_ITEM_ONLINE_STATUS_DISK, 0, 123);

	df_index_folder* changed_folder = df_index_folder_clone(folder, 1, 0);
	df_index_folder_files_to_fill(changed_folder)[0].size = 200;
	(void)df_item_update(&item, changed_folder, &changed_folder->files[0]);
	(void)df_async_drain(1024);

	df_expect_u32_eq(t, 0u, item.crc32c, "stale CRC result was discarded", __FILE__, __LINE__);

	// A replacement of the same length is still a different file, and only its modified time says
	// so. Size alone let the previous file's checksum land on the new content.
	df_item same_size;
	df_item_init_file(&same_size, folder, f);
	df_item* live_same = &same_size;
	df_items_set_live_for_test(&live_same, 1);
	df_index_state_publish_crc(&index, same_size.key, path, f->size, f->file_modified, DF_ITEM_ONLINE_STATUS_DISK, 0,
	                           123);
	df_index_folder* retouched_folder = df_index_folder_clone(folder, 1, 0);
	df_index_folder_files_to_fill(retouched_folder)[0].file_modified = test_make_date(2026, 1, 1, 11, 0, 0);
	(void)df_item_update(&same_size, retouched_folder, &retouched_folder->files[0]);
	(void)df_async_drain(1024);

	df_expect_u32_eq(t, 0u, same_size.crc32c, "a same-size replacement does not take the old checksum", __FILE__,
	                 __LINE__);

	// The unchanged file still gets its checksum, or the guard would simply stop CRCs working.
	df_item unchanged;
	df_item_init_file(&unchanged, folder, f);
	df_item* live_unchanged = &unchanged;
	df_items_set_live_for_test(&live_unchanged, 1);
	df_index_state_publish_crc(&index, unchanged.key, path, f->size, f->file_modified, DF_ITEM_ONLINE_STATUS_DISK, 0,
	                           123);
	(void)df_async_drain(1024);
	df_items_set_live_for_test(NULL, 0);

	df_expect_u32_eq(t, 123u, unchanged.crc32c, "an unchanged file keeps its checksum", __FILE__, __LINE__);

	df_index_folder_release(folder);
	df_index_folder_release(changed_folder);
	df_index_folder_release(retouched_folder);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
}

static void should_continue_predictions_after_terminal_phash_publication(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(sys_path_folder(file_path));
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	df_index_file file;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &file);
	const df_phash_result result = {df_intern(file_path),
	                                df_index_file_revision_of(&file),
	                                {{DF_PHASH_DECLINED, 0, 0, 0}},
	                                true};

	df_array b1;
	df_array_init(&b1, sizeof(df_phash_result));
	*(df_phash_result*)df_array_push(&b1) = result;
	df_index_state_save_phashes(&fixture_scratch->index, &b1, false, false);
	df_array_free(&b1);

	df_array b2;
	df_array_init(&b2, sizeof(df_phash_result));
	*(df_phash_result*)df_array_push(&b2) = result;
	df_index_state_save_phashes(&fixture_scratch->index, &b2, false, true);
	df_array_free(&b2);

	df_expect_size_eq(t, 2u, df_async_waiting(DF_QUEUE_WORK), "phash publication is queued in groups", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 0u, df_async_waiting(DF_QUEUE_INDEX_PREDICTIONS_SINGLE),
	                  "prediction does not run before the terminal hash is published", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_WORK), "phash publication ran", __FILE__, __LINE__);
	df_expect_size_eq(t, 0u, df_async_waiting(DF_QUEUE_INDEX_PREDICTIONS_SINGLE),
	                  "an intermediate publication does not continue while more hashes are in flight", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_WORK), "final phash publication ran", __FILE__, __LINE__);
	df_expect_size_eq(t, 1u, df_async_waiting(DF_QUEUE_INDEX_PREDICTIONS_SINGLE),
	                  "the final terminal publication, including decline, queues one continuation", __FILE__, __LINE__);

	/* The runner drains deferred work after the test; drop the continuation while its index is still alive. */
	df_async_set_mode(DF_ASYNC_INLINE);
	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A picture the crash list skips is declined for the run without the refusal being stored, so the
// release line that drops it from the list decodes it again rather than finding it in the database.
static void should_publish_a_phash_without_storing_it_when_asked(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(sys_path_folder(file_path));
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	df_array taken;
	df_array_init(&taken, sizeof(df_item_db_write));
	df_handoff_queue_take_all(&fixture_scratch->index.db_writes, &taken);
	for (size_t i = 0; i < taken.count; ++i)
	{
		df_item_db_write_free((df_item_db_write*)df_array_at(&taken, i));
	}
	df_array_clear(&taken);

	const df_phash_rotations declined = {{DF_PHASH_DECLINED, 0, 0, 0}};
	df_index_file file;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &file);
	df_index_state_save_phash(&fixture_scratch->index, file_path, df_index_file_revision_of(&file), declined, false);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_WORK), "the unstored refusal is published", __FILE__,
	                  __LINE__);
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &file);
	df_expect_bool_eq(t, true, file.has_phash, "the index holds it", __FILE__, __LINE__);
	df_handoff_queue_take_all(&fixture_scratch->index.db_writes, &taken);
	df_expect_bool_eq(t, true, taken.count == 0, "and the database is not asked to store it", __FILE__, __LINE__);

	df_index_state_save_phash(&fixture_scratch->index, file_path, df_index_file_revision_of(&file), declined, true);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_WORK), "a stored refusal is published", __FILE__, __LINE__);
	df_handoff_queue_take_all(&fixture_scratch->index.db_writes, &taken);
	df_expect_size_eq(t, 1u, taken.count, "and written", __FILE__, __LINE__);
	for (size_t i = 0; i < taken.count; ++i)
	{
		df_item_db_write_free((df_item_db_write*)df_array_at(&taken, i));
	}
	df_array_free(&taken);

	df_async_set_mode(DF_ASYNC_INLINE);
	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct anchor_clear_ctx
{
	int32_t anchors;
} anchor_clear_ctx;

static void anchor_clear_hook(void* ctx, const df_index_file* anchor)
{
	anchor_clear_ctx* c = (anchor_clear_ctx*)ctx;
	// Once, as one rescan would: the anchor is cleared after it was chosen and before it is used.
	if (c->anchors == 0)
	{
		df_index_file* mutable_anchor = (df_index_file*)(uintptr_t)anchor;
		mutable_anchor->has_phash = false;
	}
	c->anchors += 1;
}

// The perceptual walk holds no index lock, so a rescan of an edited picture can clear a record's hash
// between choosing the anchor and comparing against it. Loading the anchor's hash a second time read
// that null and crashed; the walk compares against the hash it chose the anchor for.
static void should_compare_against_the_anchor_hash_it_chose(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t small_jpg_buf[DF_PATH_CAP];
		uint8_t orig_buf[DF_PATH_CAP];
		uint8_t resized_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string root = df_test_temps_next_folder(df_cs("phash-anchor-cleared"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	const dd_string small_jpg = test_combine(src_folder, df_cs("Small.jpg"),
	                                         dd_slice_of(fixture_scratch->small_jpg_buf,
	                                                     sizeof fixture_scratch->small_jpg_buf));
	const dd_string orig = test_combine(root, df_cs("original.jpg"),
	                                    dd_slice_of(fixture_scratch->orig_buf, sizeof fixture_scratch->orig_buf));
	const dd_string resized = test_combine(root, df_cs("resized.jpg"),
	                                       dd_slice_of(fixture_scratch->resized_buf,
	                                                   sizeof fixture_scratch->resized_buf));
	test_copy_file(test_jpg, orig);
	test_copy_file(small_jpg, resized);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen);

	anchor_clear_ctx ctx = {0};
	df_index_state_set_test_after_duplicate_anchor_hook(anchor_clear_hook, &ctx);
	df_index_state_update_predictions(&fixture_scratch->index);
	df_index_state_set_test_after_duplicate_anchor_hook(NULL, NULL);

	df_index_file resized_file;
	(void)df_index_state_find_item(&fixture_scratch->index, resized, &resized_file);
	df_expect_bool_eq(t, true, ctx.anchors > 0, "the perceptual stage chose an anchor", __FILE__, __LINE__);
	df_expect_u32_eq(t, 2u, resized_file.duplicates.count,
	                 "the pair is compared against the hash its anchor was chosen with", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_mark_oversized_capture_time_as_crowded(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t b0_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string root = df_test_temps_next_folder(df_cs("crowded-capture-time"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	for (int32_t i = 0; i < 9; ++i)
	{
		char name[32];
		(void)snprintf(name, sizeof name, "burst-%" PRId32 ".jpg", i);
		test_copy_file(test_jpg, test_combine(root, df_cs(name),
		                                      dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf)));
	}

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&fixture_scratch->index);

	const dd_string b0 = test_combine(root, df_cs("burst-0.jpg"),
	                                  dd_slice_of(fixture_scratch->b0_buf, sizeof fixture_scratch->b0_buf));
	df_index_file b0_file;
	(void)df_index_state_find_item(&fixture_scratch->index, b0, &b0_file);
	df_expect_u32_eq(t, 1u, (uint32_t)b0_file.duplicates.same_picture_crowded,
	                 "a capture time that exceeds the comparison bound stays marked as crowded", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_not_report_presence_against_crowd_declined_members(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t out_dir_buf[DF_PATH_CAP];
		uint8_t outside_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t test90_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t b0_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string root = df_test_temps_next_folder(df_cs("crowded-presence"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string out_dir = df_test_temps_next_folder(df_cs("crowded-presence-outside"),
	                                                    dd_slice_of(fixture_scratch->out_dir_buf,
	                                                                sizeof fixture_scratch->out_dir_buf));
	const dd_string outside = test_combine(out_dir, df_cs("turned.jpg"),
	                                       dd_slice_of(fixture_scratch->outside_buf,
	                                                   sizeof fixture_scratch->outside_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	const dd_string test90 = test_combine(src_folder, df_cs("Test90.jpg"),
	                                      dd_slice_of(fixture_scratch->test90_buf, sizeof fixture_scratch->test90_buf));

	for (int32_t i = 0; i < 4; ++i)
	{
		char name[32];
		(void)snprintf(name, sizeof name, "burst-%" PRId32 ".jpg", i);
		test_copy_file(test_jpg, test_combine(root, df_cs(name),
		                                      dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf)));
	}
	test_copy_file(test90, outside);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen);
	df_index_state_update_predictions(&fixture_scratch->index);

	const dd_string b0 = test_combine(root, df_cs("burst-0.jpg"),
	                                  dd_slice_of(fixture_scratch->b0_buf, sizeof fixture_scratch->b0_buf));
	df_index_file b0_file;
	(void)df_index_state_find_item(&fixture_scratch->index, b0, &b0_file);
	df_expect_u32_eq(t, 1u, (uint32_t)b0_file.duplicates.same_picture_crowded,
	                 "the collection member was crowd-declined", __FILE__, __LINE__);

	df_item outside_item = test_load_item(&fixture_scratch->index, outside, true);
	df_item_set set;
	df_item_set_init(&set);
	(void)df_item_set_add(&set, &outside_item);
	df_index_state_queue_update_presence(&fixture_scratch->index, &set);

	const uint8_t presence = df_item_set_at(&set, 0)->presence;
	df_expect_bool_eq(t, true, presence == DF_ITEM_PRESENCE_UNKNOWN || presence == DF_ITEM_PRESENCE_NOT_IN,
	                  "presence refuses collection members from a crowd-declined burst", __FILE__, __LINE__);

	df_item_set_free(&set);
	test_free_item(&outside_item);
	df_item_clear_thumb_cache_for_tests();
	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_detect_rotation(dd_test* t)
{
	struct
	{
		uint8_t index_path_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t src_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(fixture_scratch->index_path_buf,
	                                                                 sizeof fixture_scratch->index_path_buf));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_database db;
	df_database_init(&db, &fixture_scratch->index);
	const dd_string db_stem = sys_path_file_name(index_path);
	const dd_string db_ext = sys_path_extension(db_stem);
	const dd_string db_name = dd_string_make(db_stem.p, db_stem.len - db_ext.len);
	(void)df_database_open(&db, sys_path_folder(index_path), db_name, NULL);

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));

	df_index_roots paths;
	df_index_roots_init(&paths);
	dd_string* rp = (dd_string*)df_array_push(&paths.folders);
	*rp = df_intern(src_folder);
	df_index_state_index_roots(&fixture_scratch->index, &paths, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	const df_index_folder* fld = df_index_items_find(&fixture_scratch->index.items, src_folder);
	const df_index_file* fl = fld != NULL ? df_index_folder_find_file(fld, df_cs("exif-rotated.jpg")) : NULL;
	df_item_set items;
	df_item_set_init(&items);
	if (DD_EXPECT(t, fl != NULL))
	{
		df_item item = {0};
		df_item_init_file(&item, fld, fl);
		DD_EXPECT(t, df_item_set_add(&items, &item) == DD_OK);
	}
	if (fld != NULL)
	{
		df_index_folder_release(fld);
	}
	if (items.items.count != 0)
	{
		df_item* item = df_array_at(&items.items, 0);
		df_items_set_live_set_for_test(&items);
		df_expect_orientation_eq(t, DD_ORIENTATION_TOP_LEFT, (dd_orientation)item->orientation, "initial orientation",
		                         __FILE__, __LINE__);

		df_index_state_scan_items(&fixture_scratch->index, &items, false, false, false, false, &df_test_cancel,
		                          df_test_cancel_gen, false);
		df_database_perform_writes(&db);
		df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, (dd_orientation)item->orientation, "scanned orientation",
		                         __FILE__, __LINE__);

		// Request the database thumbnail as a visible item does so the subsequent decode does not stay gated.
		(void)df_item_begin_db_thumbnail_query(item);
		df_array reqs;
		df_array_init(&reqs, sizeof(df_thumbnail_request));
		DD_EXPECT(t, df_database_make_thumbnail_requests(&items, &reqs) == DD_OK);
		df_database_load_thumbnails(&db, &fixture_scratch->index, &reqs);
		df_array_free(&reqs);
		df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, (dd_orientation)item->orientation,
		                         "orientation after db thumb load", __FILE__, __LINE__);

		df_index_state_scan_items(&fixture_scratch->index, &items, true, false, false, false, &df_test_cancel,
		                          df_test_cancel_gen, false);
		df_database_perform_writes(&db);
		df_expect_orientation_eq(t, DD_ORIENTATION_RIGHT_TOP, (dd_orientation)item->orientation,
		                         "orientation after visible scan", __FILE__, __LINE__);
		DD_EXPECT(t, (item->flags & DF_ITEM_HAS_THUMBNAIL) != 0);
		df_items_set_live_set_for_test(NULL);
	}
	df_item_set_free(&items);
	df_item_clear_thumb_cache_for_tests();
	df_index_roots_free(&paths);
	df_database_destroy(&db);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct concurrent_reader_ctx
{
	df_index_state* index;
	dd_string test_folder;
	sys_event* readers_ready_event;
	sys_event* writer_start_event;
	sys_event* active_iter_event;
	uint32_t* readers_ready;
	uint32_t* writer_active;
	uint32_t* stop;
	uint32_t* reader_iterations;
	uint32_t* active_reader_iterations;
} concurrent_reader_ctx;

static void concurrent_reader_fn(void* raw)
{
	concurrent_reader_ctx* c = (concurrent_reader_ctx*)raw;
	if (sys_atomic_add_u32(c->readers_ready, 1u) + 1u >= 3u)
	{
		sys_event_set(c->readers_ready_event);
	}
	(void)sys_event_wait(c->writer_start_event, SYS_WAIT_INFINITE);

	while (sys_atomic_load_u32(c->stop) == 0u)
	{
		const bool active = sys_atomic_load_u32(c->writer_active) != 0u;

		df_array words;
		df_array_init(&words, sizeof(df_auto_complete_folder));
		(void)df_index_state_auto_complete_folders(c->index, df_cs("test"), 32, &words);
		df_array_free(&words);

		(void)df_index_state_is_in_collection(c->index, c->test_folder);
		const df_folder_set* ds = df_index_state_distinct_folders(c->index);
		if (ds != NULL)
		{
			df_folder_set_release(ds);
		}
		df_array dups;
		df_array_init(&dups, sizeof(df_duplicate_item_entry));
		(void)df_index_state_duplicate_list(c->index, 0, &dups);
		df_array_free(&dups);

		(void)sys_atomic_add_u32(c->reader_iterations, 1u);
		if (active)
		{
			if (sys_atomic_add_u32(c->active_reader_iterations, 1u) + 1u >= 3u)
			{
				sys_event_set(c->active_iter_event);
			}
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Index concurrency (thread-synchronisation regression)
// The indexing thread rebuilds the folder index (index_folders) - replacing the summary folder
// sets and flipping the per-folder is_in_collection/is_excluded flags under the summary/map locks -
// while UI and worker threads read the same state through the const query methods. Before the sync
// review, auto_complete_folders read _summary without the lock and the folder flags were plain
// bools, so this pattern was a data race. This soak test drives that exact reader/writer overlap;
// it must finish without crashing, deadlocking, or corrupting the index.
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_index_concurrently(dd_test* t)
{
	struct
	{
		uint8_t index_path_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t src_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                     dd_slice_of(fixture_scratch->index_path_buf,
	                                                                 sizeof fixture_scratch->index_path_buf));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_database db;
	df_database_init(&db, &fixture_scratch->index);
	const dd_string db_stem = sys_path_file_name(index_path);
	const dd_string db_ext = sys_path_extension(db_stem);
	const dd_string db_name = dd_string_make(db_stem.p, db_stem.len - db_ext.len);
	(void)df_database_open(&db, sys_path_folder(index_path), db_name, NULL);

	const dd_string test_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	df_index_roots paths;
	df_index_roots_init(&paths);
	dd_string* rp = (dd_string*)df_array_push(&paths.folders);
	*rp = df_intern(test_folder);
	df_index_state_index_roots(&fixture_scratch->index, &paths, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	uint32_t reader_iterations = 0;
	uint32_t active_reader_iterations = 0;
	sys_event readers_ready_event = {0};
	sys_event writer_start_event = {0};
	sys_event active_iter_event = {0};
	(void)sys_event_init(&readers_ready_event, true, false, NULL);
	(void)sys_event_init(&writer_start_event, true, false, NULL);
	(void)sys_event_init(&active_iter_event, true, false, NULL);
	uint32_t readers_ready = 0;
	uint32_t writer_active = 0;
	uint32_t stop = 0;

	concurrent_reader_ctx rctx = {&fixture_scratch->index, test_folder,
	                              &readers_ready_event,    &writer_start_event,
	                              &active_iter_event,      &readers_ready,
	                              &writer_active,          &stop,
	                              &reader_iterations,      &active_reader_iterations};
	sys_thread readers[3];
	memset(readers, 0, sizeof readers);
	for (int32_t i = 0; i < 3; ++i)
	{
		(void)sys_thread_start(&readers[i], concurrent_reader_fn, &rctx, NULL);
	}

	(void)sys_event_wait(&readers_ready_event, SYS_WAIT_INFINITE);
	sys_atomic_store_u32(&writer_active, 1u);
	sys_event_set(&writer_start_event);

	// A single writer, matching the real design (one indexing thread), repeatedly rebuilds
	// the folder index while readers are in their acknowledged active phase.
	for (int32_t i = 0; i < 8; ++i)
	{
		df_index_state_index_roots(&fixture_scratch->index, &paths, (dd_view_string){NULL, 0});
		df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
		if (i == 0)
		{
			(void)sys_event_wait(&active_iter_event, SYS_WAIT_INFINITE);
		}
	}

	sys_atomic_store_u32(&stop, 1u);
	sys_atomic_store_u32(&writer_active, 0u);
	sys_event_set(&writer_start_event);
	for (int32_t i = 0; i < 3; ++i)
	{
		sys_thread_join(&readers[i]);
	}

	df_expect_bool_eq(t, true, sys_atomic_load_u32(&reader_iterations) > 0u, "concurrent readers ran", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, sys_atomic_load_u32(&active_reader_iterations) >= 3u,
	                  "each reader acknowledged the writer-active phase", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_index_state_is_in_collection(&fixture_scratch->index, test_folder),
	                  "collection intact after concurrent indexing", __FILE__, __LINE__);

	sys_event_destroy(&active_iter_event);
	sys_event_destroy(&writer_start_event);
	sys_event_destroy(&readers_ready_event);
	df_index_roots_free(&paths);
	df_database_destroy(&db);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// validate_folder reads the folder node, enumerates the file system without holding a lock, then
// publishes what it built. Another thread that rebuilt or scanned the same folder inside that
// window leaves newer state in the index - this pass copied the file items, atomics and all, when
// it started - so an unconditional store puts the pre-enumeration copy back over it, losing every
// scan result recorded since and sending those files through the scanner again.
static void should_not_publish_a_stale_folder_rebuild(dd_test* t)
{
	df_index_items items;
	df_index_items_init(&items);

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string src_folder = df_test_files_folder(dd_slice_of(src_buf, sizeof src_buf));
	const dd_string folder = test_combine(src_folder, df_cs("stale-rebuild"),
	                                      dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string name = df_intern(df_cs("stale-rebuild"));

	df_index_folder* original = df_index_folder_make(0, 0);
	original->name = name;
	df_index_items_replace(&items, folder, original);

	// What a rebuild that read `original` before it enumerated would publish.
	df_index_folder* stale = df_index_folder_make(0, 0);
	stale->name = name;

	// Another thread finishes its own rebuild of the same folder first.
	df_index_folder* newer = df_index_folder_make(0, 0);
	newer->name = name;
	df_index_items_replace(&items, folder, newer);

	const df_index_folder_snapshot original_snapshot = {original, original->content_revision};
	const df_index_folder* res1 = df_index_items_replace_if(&items, folder, original_snapshot.folder,
	                                                        original_snapshot.content_revision, stale);
	df_expect_bool_eq(t, true, res1 == newer, "a rebuild built from a superseded node does not publish", __FILE__,
	                  __LINE__);
	df_index_folder_release(res1);
	const df_index_folder* cur1 = df_index_items_find(&items, folder);
	df_expect_bool_eq(t, true, cur1 == newer, "the newer node is what the folder still holds", __FILE__, __LINE__);
	df_index_folder_release(cur1);

	const df_index_folder_snapshot newer_snapshot = df_index_items_find_snapshot(&items, folder);
	const df_index_folder* res2 = df_index_items_replace_if(&items, folder, newer_snapshot.folder,
	                                                        newer_snapshot.content_revision, stale);
	df_expect_bool_eq(t, true, res2 == stale, "a rebuild built from the current node publishes", __FILE__, __LINE__);
	df_index_folder_release(res2);
	df_index_folder_release(newer_snapshot.folder);
	const df_index_folder* cur2 = df_index_items_find(&items, folder);
	df_expect_bool_eq(t, true, cur2 == stale, "and becomes what the folder holds", __FILE__, __LINE__);
	df_index_folder_release(cur2);

	df_index_folder_release(original);
	df_index_folder_release(stale);
	df_index_folder_release(newer);
	df_index_items_free(&items);
}

static bool update_stale_content_file_fn(void* ctx, df_index_folder* clone, df_index_file* file)
{
	const dd_string file_name = *(const dd_string*)ctx;
	file->has_metadata = true;
	file->metadata.file_name = df_interned_of(file_name);
	file->metadata.tags = df_interned_of(df_cs("newer"));
	file->metadata_scanned = sys_utc_now();
	df_index_file_calc_search_presence(file);
	df_index_folder_recompute_presence_summary(clone);
	return true;
}

static void should_not_publish_a_folder_rebuild_over_in_place_content(dd_test* t)
{
	df_index_items items;
	df_index_items_init(&items);

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t fpath_buf[DF_PATH_CAP];
	const dd_string src_folder = df_test_files_folder(dd_slice_of(src_buf, sizeof src_buf));
	const dd_string folder = test_combine(src_folder, df_cs("stale-content-rebuild"),
	                                      dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string name = df_intern(df_cs("stale-content-rebuild"));
	const dd_string file_name = df_intern(df_cs("changed.jpg"));
	const dd_string added_name = df_intern(df_cs("added.jpg"));

	df_index_folder* original = df_index_folder_make(1, 0);
	original->name = name;
	df_index_file* orig_files = df_index_folder_files_to_fill(original);
	orig_files[0].name = df_interned_of(file_name);
	orig_files[0].ft = df_files_file_type_from_name(file_name);
	df_index_items_replace(&items, folder, original);

	const df_index_folder_snapshot snapshot = df_index_items_find_snapshot(&items, folder);
	df_index_folder* rebuilt = df_index_folder_make(2, 0);
	rebuilt->name = name;
	df_index_file* rebuilt_files = df_index_folder_files_to_fill(rebuilt);
	rebuilt_files[0] = snapshot.folder->files[0];
	rebuilt_files[0].metadata_scanned = 0;
	rebuilt_files[1].name = df_interned_of(added_name);
	rebuilt_files[1].ft = df_files_file_type_from_name(added_name);

	const dd_string fpath = test_combine(folder, file_name, dd_slice_of(fpath_buf, sizeof fpath_buf));
	dd_string fn_ctx = file_name;
	const bool wrote = df_index_items_update_file(&items, fpath, update_stale_content_file_fn, &fn_ctx, true);

	df_expect_bool_eq(t, true, wrote, "the in-place writer updated the current node", __FILE__, __LINE__);
	const df_index_folder* refused = df_index_items_replace_if(&items, folder, snapshot.folder,
	                                                           snapshot.content_revision, rebuilt);
	df_expect_bool_eq(t, true, refused != rebuilt, "the stale rebuild is refused", __FILE__, __LINE__);
	df_index_folder_release(refused);
	df_index_folder_release(snapshot.folder);

	const df_index_folder_snapshot retry_snapshot = df_index_items_find_snapshot(&items, folder);
	df_index_folder* retry = df_index_folder_make(2, 0);
	retry->name = name;
	df_index_file* retry_files = df_index_folder_files_to_fill(retry);
	retry_files[0] = retry_snapshot.folder->files[0];
	retry_files[1].name = df_interned_of(added_name);
	retry_files[1].ft = df_files_file_type_from_name(added_name);

	const df_index_folder* pub_res = df_index_items_replace_if(&items, folder, retry_snapshot.folder,
	                                                           retry_snapshot.content_revision, retry);
	df_expect_bool_eq(t, true, pub_res == retry, "a rebuild retried from current content publishes file-system changes",
	                  __FILE__, __LINE__);
	df_index_folder_release(pub_res);
	df_index_folder_release(retry_snapshot.folder);

	const df_index_folder* published = df_index_items_find(&items, folder);
	df_expect_bool_eq(t, true, published == retry, "the retried rebuild becomes current", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)published->file_count, "the validation's new file survives the content race",
	                 __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("newer"), df_interned_text(published->files[0].metadata.tags),
	                   "newer metadata survives", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_is_valid(published->files[0].metadata_scanned), "newer scan stamp survives",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (published->files[0].search_presence & DF_PRESENCE_TAG) != 0,
	                  "newer search state survives", __FILE__, __LINE__);
	df_index_folder_release(published);

	df_index_folder_release(original);
	df_index_folder_release(rebuilt);
	df_index_folder_release(retry);
	df_index_items_free(&items);
}

typedef struct replace_child_ctx
{
	df_index_items* items;
	dd_string child_path;
	df_index_folder* replacement;
	sys_event* ready_event;
	sys_event* start_event;
	uint32_t* ready;
} replace_child_ctx;

static void replace_child_thread_fn(void* raw)
{
	replace_child_ctx* c = (replace_child_ctx*)raw;
	if (sys_atomic_add_u32(c->ready, 1u) + 1u >= 2u)
	{
		sys_event_set(c->ready_event);
	}
	(void)sys_event_wait(c->start_event, SYS_WAIT_INFINITE);
	df_index_items_replace(c->items, c->child_path, c->replacement);
}

static void should_keep_parent_child_current_after_replacement_ordering(dd_test* t)
{
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t parent_buf[DF_PATH_CAP];
	uint8_t child_buf[DF_PATH_CAP];
	const dd_string src_folder = df_test_files_folder(dd_slice_of(src_buf, sizeof src_buf));
	const dd_string parent_path = test_combine(src_folder, df_cs("parent-replace-order"),
	                                           dd_slice_of(parent_buf, sizeof parent_buf));
	const dd_string child_path = test_combine(parent_path, df_cs("child"), dd_slice_of(child_buf, sizeof child_buf));
	const dd_string child_name = df_intern(df_cs("child"));

	for (int32_t round = 0; round < 200; ++round)
	{
		df_index_items items;
		df_index_items_init(&items);

		df_index_folder* original = df_index_folder_make(0, 0);
		original->name = child_name;
		df_index_folder* parent = df_index_folder_make(0, 1);
		parent->name = df_intern(sys_path_file_name(parent_path));
		df_index_folder_children_to_fill(parent)[0] = child_name;
		df_index_items_replace(&items, parent_path, parent);
		df_index_items_replace(&items, child_path, original);

		df_index_folder* first = df_index_folder_make(0, 0);
		first->name = child_name;
		df_index_folder* second = df_index_folder_make(0, 0);
		second->name = child_name;

		sys_event ready_event = {0};
		sys_event start_event = {0};
		(void)sys_event_init(&ready_event, true, false, NULL);
		(void)sys_event_init(&start_event, true, false, NULL);
		uint32_t ready = 0;

		replace_child_ctx c1 = {&items, child_path, first, &ready_event, &start_event, &ready};
		replace_child_ctx c2 = {&items, child_path, second, &ready_event, &start_event, &ready};
		sys_thread t1;
		sys_thread t2;
		memset(&t1, 0, sizeof t1);
		memset(&t2, 0, sizeof t2);
		(void)sys_thread_start(&t1, replace_child_thread_fn, &c1, NULL);
		(void)sys_thread_start(&t2, replace_child_thread_fn, &c2, NULL);

		(void)sys_event_wait(&ready_event, SYS_WAIT_INFINITE);
		sys_event_set(&start_event);
		sys_thread_join(&t1);
		sys_thread_join(&t2);

		const df_index_folder* current = df_index_items_find(&items, child_path);
		const df_index_folder* parent_cur = df_index_items_find(&items, parent_path);
		df_expect_i32_eq(t, 1, (int32_t)parent_cur->child_count, "parent still has one child", __FILE__, __LINE__);
		const df_index_folder* resolved_child = df_index_items_find(&items, child_path);
		df_expect_bool_eq(t, true, resolved_child == current, "parent child snapshot matches the map entry", __FILE__,
		                  __LINE__);

		df_index_folder_release(resolved_child);
		df_index_folder_release(parent_cur);
		df_index_folder_release(current);
		sys_event_destroy(&start_event);
		sys_event_destroy(&ready_event);
		df_index_folder_release(original);
		df_index_folder_release(parent);
		df_index_folder_release(first);
		df_index_folder_release(second);
		df_index_items_free(&items);
	}
}

typedef struct validate_hook_ctx
{
	df_index_state* index;
	dd_string target_folder;
	dd_string target_file;
	dd_string child_folder;
	int32_t validations;
	bool contended;
	bool only_first;
	bool merge_child;
	dd_string hook_tag;
} validate_hook_ctx;

static void validate_retry_once_hook(void* raw, dd_string folder, int32_t attempt)
{
	validate_hook_ctx* c = (validate_hook_ctx*)raw;
	if (df_text_ieq(folder, c->target_folder) && attempt == 0)
	{
		publish_test_tag_scan(c->index, c->target_file, c->hook_tag.len > 0 ? c->hook_tag : df_cs("hooktag"));
	}
}

static void validate_always_contend_hook(void* raw, dd_string folder, int32_t attempt)
{
	validate_hook_ctx* c = (validate_hook_ctx*)raw;
	if (c->contended && df_text_ieq(folder, c->target_folder))
	{
		char tag[32];
		(void)snprintf(tag, sizeof tag, "hooktag%" PRId32, attempt);
		publish_test_tag_scan(c->index, c->target_file, df_cs(tag));
	}
}

static void validate_deferred_fixture_hook(void* raw, dd_string folder, int32_t attempt)
{
	validate_hook_ctx* c = (validate_hook_ctx*)raw;
	if (!df_text_ieq(folder, c->target_folder))
	{
		return;
	}
	if (attempt == 0)
	{
		c->validations += 1;
	}
	if (c->contended && (!c->only_first || c->validations == 1))
	{
		char tag[32];
		(void)snprintf(tag, sizeof tag, "hooktag%" PRId32, attempt);
		publish_test_tag_scan(c->index, c->target_file, df_cs(tag));
	}
}

static void validate_parent_child_hook(void* raw, dd_string folder, int32_t attempt)
{
	validate_hook_ctx* c = (validate_hook_ctx*)raw;
	if (df_text_ieq(folder, c->target_folder) && attempt == 0)
	{
		const df_db_item new_child = make_cached_tag_item(df_cs("new.jpg"), df_cs("newchild"));
		df_index_state_merge_folder(c->index, c->child_folder, (df_db_item_view){&new_child, 1});
	}
}

static void should_retry_folder_validation_from_current_content(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t existing_buf[DF_PATH_CAP];
		uint8_t added_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string root = df_test_temps_next_folder(df_cs("validation-current-content"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string existing_path = test_combine(root, df_cs("existing.jpg"),
	                                             dd_slice_of(fixture_scratch->existing_buf,
	                                                         sizeof fixture_scratch->existing_buf));
	const dd_string added_path = test_combine(root, df_cs("added.jpg"),
	                                          dd_slice_of(fixture_scratch->added_buf,
	                                                      sizeof fixture_scratch->added_buf));
	test_write_text_file(existing_path, df_cs("existing"));
	test_write_text_file(added_path, df_cs("added"));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	const df_db_item cached = make_cached_tag_item(df_cs("existing.jpg"), df_cs("oldtag"));
	df_index_state_merge_folder(&fixture_scratch->index, root, (df_db_item_view){&cached, 1});

	validate_hook_ctx hctx = {&fixture_scratch->index, root, existing_path, df_string_empty(), 0, true, false, false,
	                          df_string_empty()};
	df_index_set_test_after_validate_folder_snapshot(validate_retry_once_hook, &hctx);
	const df_validate_folder_result result = df_index_state_validate_folder(&fixture_scratch->index, root, true,
	                                                                        sys_utc_now());
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	df_expect_bool_eq(t, false, result.deferred, "one mismatch is retried synchronously", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)result.folder->file_count, "validation's new file is published", __FILE__,
	                 __LINE__);
	const df_index_file* existing = df_index_folder_find_file(result.folder, df_cs("existing.jpg"));
	df_expect_bool_eq(t, true, existing != NULL, "existing file remains indexed", __FILE__, __LINE__);
	if (existing != NULL)
	{
		df_expect_bool_eq(t, true, df_date_is_valid(existing->metadata_scanned), "in-place scan stamp survives retry",
		                  __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("hooktag"), df_interned_text(existing->metadata.tags),
		                   "in-place metadata survives retry", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, (result.folder->search_presence_summary & DF_PRESENCE_TAG) != 0,
	                  "folder summary includes the in-place tag", __FILE__, __LINE__);
	df_index_folder_release(result.folder);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
	df_expect_i32_eq(t, 1, df_count_search_results_query(&fixture_scratch->index, df_cs("hooktag")),
	                 "real query path finds the in-place tag", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_defer_folder_validation_after_repeated_content_changes(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t existing_buf[DF_PATH_CAP];
		uint8_t added_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string root = df_test_temps_next_folder(df_cs("validation-deferred"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string existing_path = test_combine(root, df_cs("existing.jpg"),
	                                             dd_slice_of(fixture_scratch->existing_buf,
	                                                         sizeof fixture_scratch->existing_buf));
	const dd_string added_path = test_combine(root, df_cs("added.jpg"),
	                                          dd_slice_of(fixture_scratch->added_buf,
	                                                      sizeof fixture_scratch->added_buf));
	test_write_text_file(existing_path, df_cs("existing"));
	test_write_text_file(added_path, df_cs("added"));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	const df_db_item cached = make_cached_tag_item(df_cs("existing.jpg"), df_cs("oldtag"));
	df_index_state_merge_folder(&fixture_scratch->index, root, (df_db_item_view){&cached, 1});

	validate_hook_ctx hctx = {&fixture_scratch->index, root, existing_path, df_string_empty(), 0, true, false, false,
	                          df_string_empty()};
	df_index_set_test_after_validate_folder_snapshot(validate_always_contend_hook, &hctx);
	const df_validate_folder_result deferred = df_index_state_validate_folder(&fixture_scratch->index, root, true,
	                                                                          sys_utc_now());
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	df_expect_bool_eq(t, true, deferred.deferred, "repeated mismatches are reported as deferred", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_async_waiting(DF_QUEUE_SCAN_FOLDER) > 0,
	                  "deferred validation queues a plain revalidation", __FILE__, __LINE__);
	if (deferred.folder != NULL)
	{
		df_index_folder_release(deferred.folder);
	}

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_SCAN_FOLDER), "queued revalidation runs", __FILE__, __LINE__);

	const df_validate_folder_result current = df_index_state_validate_folder(&fixture_scratch->index, root, false,
	                                                                         sys_utc_now());
	df_expect_bool_eq(t, false, current.deferred, "deferred revalidation settled", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)current.folder->file_count, "queued revalidation publishes the new file", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_REFRESH_ITEMS),
	                  "queued revalidation refreshes items", __FILE__, __LINE__);
	df_index_folder_release(current.folder);

	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_keep_validation_resets_across_content_retry(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t media_buf[DF_PATH_CAP];
		uint8_t sidecar_buf[DF_PATH_CAP];
		uint8_t other_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string root = df_test_temps_next_folder(df_cs("validation-reset-retry"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string media_path = test_combine(root, df_cs("media.jpg"),
	                                          dd_slice_of(fixture_scratch->media_buf,
	                                                      sizeof fixture_scratch->media_buf));
	const dd_string sidecar_path = test_combine(root, df_cs("media.xmp"),
	                                            dd_slice_of(fixture_scratch->sidecar_buf,
	                                                        sizeof fixture_scratch->sidecar_buf));
	const dd_string other_path = test_combine(root, df_cs("other.jpg"),
	                                          dd_slice_of(fixture_scratch->other_buf,
	                                                      sizeof fixture_scratch->other_buf));
	test_write_text_file(media_path, df_cs("media"));
	test_write_text_file(other_path, df_cs("other"));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	const df_validate_folder_result init_v = df_index_state_validate_folder(&fixture_scratch->index, root, true,
	                                                                        sys_utc_now());
	if (init_v.folder != NULL)
	{
		df_index_folder_release(init_v.folder);
	}
	publish_test_tag_scan(&fixture_scratch->index, media_path, df_cs("mediaold"));
	test_write_text_file(sidecar_path, df_cs("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>"));

	validate_hook_ctx hctx = {&fixture_scratch->index, root, other_path, df_string_empty(), 0, true, false, false,
	                          df_cs("othertag")};
	df_index_set_test_after_validate_folder_snapshot(validate_retry_once_hook, &hctx);
	const df_validate_folder_result result = df_index_state_validate_folder(&fixture_scratch->index, root, true,
	                                                                        sys_utc_now());
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	const df_index_file* media = df_index_folder_find_file(result.folder, df_cs("media.jpg"));
	const df_index_file* other = df_index_folder_find_file(result.folder, df_cs("other.jpg"));

	df_expect_bool_eq(t, true, media != NULL, "media file remains indexed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, other != NULL, "other file remains indexed", __FILE__, __LINE__);
	if (media != NULL)
	{
		df_expect_bool_eq(t, false, df_date_is_valid(media->metadata_scanned),
		                  "sidecar association reset survives retry", __FILE__, __LINE__);
	}
	if (other != NULL)
	{
		df_expect_text_ieq(t, df_cs("othertag"), df_interned_text(other->metadata.tags),
		                   "other in-place write survives retry", __FILE__, __LINE__);
	}

	df_index_folder_release(result.folder);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_retry_parent_validation_after_child_publication(dd_test* t)
{
	struct
	{
		uint8_t parent_buf[DF_PATH_CAP];
		uint8_t child_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string parent_path = df_test_temps_next_folder(df_cs("parent-validation-retry"),
	                                                        dd_slice_of(fixture_scratch->parent_buf,
	                                                                    sizeof fixture_scratch->parent_buf));
	const dd_string child_path = test_combine(parent_path, df_cs("child"),
	                                          dd_slice_of(fixture_scratch->child_buf,
	                                                      sizeof fixture_scratch->child_buf));
	(void)sys_dir_create(child_path, NULL);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	const df_db_item cached_child = make_cached_tag_item(df_cs("old.jpg"), df_cs("oldchild"));
	df_index_state_merge_folder(&fixture_scratch->index, parent_path, (df_db_item_view){NULL, 0});
	df_index_state_merge_folder(&fixture_scratch->index, child_path, (df_db_item_view){&cached_child, 1});

	validate_hook_ctx hctx = {&fixture_scratch->index, parent_path, df_string_empty(), child_path, 0, true, false, true,
	                          df_string_empty()};
	df_index_set_test_after_validate_folder_snapshot(validate_parent_child_hook, &hctx);
	const df_validate_folder_result parent = df_index_state_validate_folder(&fixture_scratch->index, parent_path, true,
	                                                                        sys_utc_now());
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	const df_validate_folder_result current_child = df_index_state_validate_folder(&fixture_scratch->index, child_path,
	                                                                               false, sys_utc_now());
	df_expect_i32_eq(t, 1, (int32_t)parent.folder->child_count, "parent has one child", __FILE__, __LINE__);
	const df_index_folder* map_child = df_index_items_find(&fixture_scratch->index.items, child_path);
	df_expect_bool_eq(t, true, map_child == current_child.folder, "parent child pointer is the current map node",
	                  __FILE__, __LINE__);

	df_index_folder_release(map_child);
	df_index_folder_release(current_child.folder);
	df_index_folder_release(parent.folder);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct deferred_folder_fixture
{
	uint8_t root_buf[DF_PATH_CAP];
	uint8_t existing_buf[DF_PATH_CAP];
	uint8_t sub_buf[DF_PATH_CAP];
	uint8_t sub_path_buf[DF_PATH_CAP];
	dd_string root;
	dd_string existing_path;
	dd_string sub;
	dd_string sub_path;
	validate_hook_ctx hook;
} deferred_folder_fixture;

static void deferred_folder_fixture_init(deferred_folder_fixture* f, dd_string name, df_index_state* index,
                                         bool only_first)
{
	memset(f, 0, sizeof *f);
	f->root = df_test_temps_next_folder(name, dd_slice_of(f->root_buf, sizeof f->root_buf));
	f->existing_path = test_combine(f->root, df_cs("existing.jpg"),
	                                dd_slice_of(f->existing_buf, sizeof f->existing_buf));
	f->sub = test_combine(f->root, df_cs("sub"), dd_slice_of(f->sub_buf, sizeof f->sub_buf));
	f->sub_path = test_combine(f->sub, df_cs("inside.jpg"), dd_slice_of(f->sub_path_buf, sizeof f->sub_path_buf));
	test_write_text_file(f->existing_path, df_cs("existing"));
	(void)sys_dir_create(f->sub, NULL);
	test_write_text_file(f->sub_path, df_cs("inside"));

	const df_db_item cached = make_cached_tag_item(df_cs("existing.jpg"), df_cs("oldtag"));
	df_index_state_merge_folder(index, f->root, (df_db_item_view){&cached, 1});

	f->hook.index = index;
	f->hook.target_folder = f->root;
	f->hook.target_file = f->existing_path;
	f->hook.contended = true;
	f->hook.only_first = only_first;
}

static void should_rescan_folder_after_deferred_folder_scan(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
		deferred_folder_fixture f;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	deferred_folder_fixture_init(&fixture_scratch->f, df_cs("deferred-folder-scan"), &fixture_scratch->index, false);
	df_index_set_test_after_validate_folder_snapshot(validate_deferred_fixture_hook, &fixture_scratch->f.hook);

	df_expect_bool_eq(t, false,
	                  df_index_state_scan_folder_path(&fixture_scratch->index, fixture_scratch->f.root, true,
	                                                  sys_utc_now()),
	                  "a contended folder scan is deferred", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  df_index_state_scan_folder_path(&fixture_scratch->index, fixture_scratch->f.root, true,
	                                                  sys_utc_now()),
	                  "and so is a second one", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_async_waiting(DF_QUEUE_SCAN_FOLDER),
	                 "repeated deferrals of one folder share one follow-up", __FILE__, __LINE__);

	fixture_scratch->f.hook.contended = false;
	while (df_async_run_next(DF_QUEUE_SCAN_FOLDER))
	{
	}
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	df_index_file sub_file;
	df_expect_bool_eq(t, true,
	                  df_index_state_find_item(&fixture_scratch->index, fixture_scratch->f.sub_path, &sub_file) &&
	                      sub_file.ft != NULL,
	                  "the follow-up rescans into the subfolder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_REFRESH_ITEMS),
	                  "the follow-up refreshes the view", __FILE__, __LINE__);

	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_revisit_deferred_folder_during_index_walk(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
		deferred_folder_fixture f;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	deferred_folder_fixture_init(&fixture_scratch->f, df_cs("deferred-index-walk"), &fixture_scratch->index, true);
	df_index_set_test_after_validate_folder_snapshot(validate_deferred_fixture_hook, &fixture_scratch->f.hook);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(fixture_scratch->f.root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	df_expect_i32_eq(t, 2, fixture_scratch->f.hook.validations, "the deferred collection folder is walked again",
	                 __FILE__, __LINE__);
	df_index_file sub_file;
	df_expect_bool_eq(t, true,
	                  df_index_state_find_item(&fixture_scratch->index, fixture_scratch->f.sub_path, &sub_file) &&
	                      sub_file.ft != NULL,
	                  "the revisit walks the folder's subfolders", __FILE__, __LINE__);

	// The node's own mark, since is_in_collection answers any child of a root from the roots alone.
	const df_validate_folder_result sub_node = df_index_state_validate_folder(&fixture_scratch->index,
	                                                                          fixture_scratch->f.sub, false,
	                                                                          sys_utc_now());
	df_expect_bool_eq(t, true, sub_node.folder != NULL && sub_node.folder->is_in_collection,
	                  "and they join the collection", __FILE__, __LINE__);
	if (sub_node.folder != NULL)
	{
		df_index_folder_release(sub_node.folder);
	}

	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	df_async_set_mode(DF_ASYNC_INLINE);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static bool scan_list_contains(const df_array* listed, dd_string path)
{
	for (size_t i = 0; i < listed->count; ++i)
	{
		const df_folder_scan_item* item = (const df_folder_scan_item*)df_array_at(listed, i);
		uint8_t buf[DF_PATH_CAP];
		const dd_string p = test_combine(item->folder, df_interned_text(item->item.name), dd_slice_of(buf, sizeof buf));
		if (df_text_ieq(p, path))
		{
			return true;
		}
	}
	return false;
}

static void should_list_deferred_folder_in_import_analysis(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
		deferred_folder_fixture f;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	deferred_folder_fixture_init(&fixture_scratch->f, df_cs("deferred-import-analysis"), &fixture_scratch->index, true);
	df_index_set_test_after_validate_folder_snapshot(validate_deferred_fixture_hook, &fixture_scratch->f.hook);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(fixture_scratch->f.root);
	df_array listed;
	df_array_init(&listed, sizeof(df_folder_scan_item));
	df_array unlisted;
	df_array_init(&unlisted, sizeof(dd_string));
	(void)df_index_state_scan_roots(&fixture_scratch->index, &roots, true, true, &df_test_cancel, df_test_cancel_gen,
	                                &listed, &unlisted);
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	df_expect_i32_eq(t, 2, fixture_scratch->f.hook.validations, "the deferred source folder is analysed again",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, scan_list_contains(&listed, fixture_scratch->f.existing_path),
	                  "the deferred source folder's files are listed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, scan_list_contains(&listed, fixture_scratch->f.sub_path),
	                  "the deferred source folder's subfolders are walked", __FILE__, __LINE__);

	df_array_free(&unlisted);
	df_array_free(&listed);
	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	df_async_set_mode(DF_ASYNC_INLINE);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_scan_forced_item_when_folder_validation_defers(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t other_buf[DF_PATH_CAP];
		uint8_t added_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string root = df_test_temps_next_folder(df_cs("deferred-forced-scan"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string photo_path = test_combine(root, df_cs("photo.jpg"),
	                                          dd_slice_of(fixture_scratch->photo_buf,
	                                                      sizeof fixture_scratch->photo_buf));
	const dd_string other_path = test_combine(root, df_cs("other.jpg"),
	                                          dd_slice_of(fixture_scratch->other_buf,
	                                                      sizeof fixture_scratch->other_buf));
	const dd_string added_path = test_combine(root, df_cs("added.jpg"),
	                                          dd_slice_of(fixture_scratch->added_buf,
	                                                      sizeof fixture_scratch->added_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, photo_path);
	test_write_text_file(other_path, df_cs("other"));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	const df_validate_folder_result v = df_index_state_validate_folder(&fixture_scratch->index, root, true,
	                                                                   sys_utc_now());
	// A file the node does not list yet, so every attempt has a change to publish. The writer's stamp
	// alone is not one: it comes from the same coarse clock as the file's modified time and can equal it.
	test_write_text_file(added_path, df_cs("added"));

	validate_hook_ctx hctx = {&fixture_scratch->index, root, other_path, df_string_empty(), 0, true, false, false,
	                          df_string_empty()};
	df_index_set_test_after_validate_folder_snapshot(validate_always_contend_hook, &hctx);

	df_item_set items;
	df_item_set_init(&items);
	const df_index_file* pf = v.folder != NULL ? df_index_folder_find_file(v.folder, df_cs("photo.jpg")) : NULL;
	if (pf != NULL)
	{
		df_item item;
		df_item_init_file(&item, v.folder, pf);
		(void)df_item_set_add(&items, &item);
	}
	const bool refreshed = df_index_state_scan_items(&fixture_scratch->index, &items, false, true, false, false,
	                                                 &df_test_cancel, df_test_cancel_gen, true);
	df_index_set_test_after_validate_folder_snapshot(NULL, NULL);

	df_expect_bool_eq(t, true, df_async_waiting(DF_QUEUE_SCAN_FOLDER) > 0, "the folder's validation deferred", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, refreshed, "the forced rescan still scans the item", __FILE__, __LINE__);

	(void)df_async_drain(1024);
	df_item_set_free(&items);
	if (v.folder != NULL)
	{
		df_index_folder_release(v.folder);
	}
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	df_async_set_mode(DF_ASYNC_INLINE);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_bound_tag_companion_recommendations(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t many_tags_buf[16384];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string root = df_test_temps_next_folder(df_cs("tag-companions"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	df_array items;
	df_array_init(&items, sizeof(df_db_item));
	(void)df_array_reserve(&items, 11052);

	const dd_string many_tags = make_numbered_tags(df_cs("pathological-tag-"), 512,
	                                               dd_slice_of(fixture_scratch->many_tags_buf,
	                                                           sizeof fixture_scratch->many_tags_buf));
	*(df_db_item*)df_array_push(&items) = make_cached_tag_item(df_cs("many.jpg"), many_tags);
	*(df_db_item*)df_array_push(
		&items) = make_cached_tag_item(df_cs("normal.jpg"), df_cs("normal-alpha normal-beta normal-beta normal-gamma"));
	for (int32_t i = 0; i < 11050; ++i)
	{
		char name[32];
		char tags[64];
		(void)snprintf(name, sizeof name, "ordinary-%05" PRId32 ".jpg", i);
		(void)snprintf(tags, sizeof tags, "ordinaryanchor ordinarytag%" PRId32, i);
		*(df_db_item*)df_array_push(&items) = make_cached_tag_item(df_cs(name), df_cs(tags));
	}
	df_index_state_merge_folder(&fixture_scratch->index, root,
	                            (df_db_item_view){(const df_db_item*)items.p, items.count});
	df_index_state_update_summary(&fixture_scratch->index, 0);

	const size_t companion_entry_count = df_index_state_tag_companion_entry_count(&fixture_scratch->index);
	df_expect_bool_eq(t, true, companion_entry_count > 20000u,
	                  "ordinary companion suggestions are not globally truncated", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, companion_entry_count <= 128u * 127u + 11050u * 2u + 6u,
	                  "companion storage is bounded by the per-item recommendation budget", __FILE__, __LINE__);
	const df_file_group_histogram tsum = df_index_state_tag_summary(&fixture_scratch->index,
	                                                                df_cs("pathological-tag-511"));
	df_expect_i32_eq(t, 1, (int32_t)df_file_group_histogram_total_items(&tsum).count,
	                 "authoritative tag counts keep tags beyond the companion budget", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_count_search_results_query(&fixture_scratch->index, df_cs("pathological-tag-511")),
	                 "tag search keeps tags beyond the companion budget", __FILE__, __LINE__);

	const dd_string seed = df_cs("normal-alpha");
	df_array suggestions;
	df_array_init(&suggestions, sizeof(df_auto_complete_word));
	(void)df_index_state_auto_complete_tag_companions(&fixture_scratch->index, (dd_view_string){&seed, 1},
	                                                  df_cs("normal-b"), 8, &suggestions);
	df_expect_i32_eq(t, 1, (int32_t)suggestions.count, "normal companion suggestions stay deterministic", __FILE__,
	                 __LINE__);
	if (suggestions.count > 0)
	{
		const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&suggestions, 0);
		df_expect_text_ieq(t, df_cs("#normal-beta"), df_cs(w->text), "normal companion text", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, w->occurrences, "repeated tags do not multiply recommendation work", __FILE__, __LINE__);
	}

	df_array_free(&suggestions);
	df_array_free(&items);
	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

/* The batch editor offers these beside the genres it knows, so they are the collection's own and nothing else. */
static void should_list_each_genre_the_collection_holds_once(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);
	const dd_string root = df_test_temps_next_folder(df_cs("genres"), dd_slice_of(fixture_scratch->root_buf,
	                                                                              sizeof fixture_scratch->root_buf));
	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_index_state_init_item_index(&fixture_scratch->index);

	df_array genres;
	df_array_init(&genres, sizeof(dd_string));
	(void)df_index_state_distinct_genres(&fixture_scratch->index, &genres);
	df_expect_size_eq(t, 0u, genres.count, "an empty collection holds none", __FILE__, __LINE__);

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	df_db_item items[2] = {make_cached_tag_item(df_cs("one.mp3"), df_string_empty()),
	                       make_cached_tag_item(df_cs("two.mp3"), df_string_empty())};
	df_test_set_detail(&items[0].metadata, genre, df_interned_of(df_cs("Rock; Blues")));
	df_test_set_detail(&items[1].metadata, genre, df_interned_of(df_cs("rock")));
	df_index_state_merge_folder(&fixture_scratch->index, root, (df_db_item_view){items, 2});
	df_index_state_update_summary(&fixture_scratch->index, 0);

	df_array_clear(&genres);
	(void)df_index_state_distinct_genres(&fixture_scratch->index, &genres);
	if (df_expect_size_eq(t, 2u, genres.count, "each once, whatever its case", __FILE__, __LINE__))
	{
		const dd_string* g = (const dd_string*)genres.p;
		const size_t rock = txt_icmp(g[0], df_cs("Rock")) == 0 ? 0u : 1u;
		df_expect_text_ieq(t, df_cs("Rock"), g[rock], "one genre", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Blues"), g[1u - rock], "the other", __FILE__, __LINE__);
	}

	df_array_free(&genres);
	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_publish_coherent_indexing_progress(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t one_buf[DF_PATH_CAP];
		uint8_t two_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string root = df_test_temps_next_folder(df_cs("index-progress"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, test_combine(root, df_cs("one.jpg"),
	                                      dd_slice_of(fixture_scratch->one_buf, sizeof fixture_scratch->one_buf)));
	test_copy_file(test_jpg, test_combine(root, df_cs("two.jpg"),
	                                      dd_slice_of(fixture_scratch->two_buf, sizeof fixture_scratch->two_buf)));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	dd_string* rp = (dd_string*)df_array_push(&roots.folders);
	*rp = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	df_index_progress progress = df_index_state_indexing_progress(&fixture_scratch->index);
	df_expect_i32_eq(t, 0, progress.index_item_count, "progress starts as one coherent empty snapshot", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 0, progress.index_item_remaining, "progress starts with no remaining items", __FILE__,
	                 __LINE__);

	df_index_state_scan_uncached(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen);

	progress = df_index_state_indexing_progress(&fixture_scratch->index);
	df_expect_i32_eq(t, 2, progress.index_item_count, "progress publishes the scan total", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, progress.index_item_remaining, "progress publishes completion with the same snapshot",
	                 __FILE__, __LINE__);

	df_cancel cancel_token = {0};
	const uint32_t cancelled_gen = df_cancel_begin(&cancel_token);
	(void)df_cancel_begin(&cancel_token);
	df_index_state_scan_uncached(&fixture_scratch->index, &cancel_token, cancelled_gen);
	progress = df_index_state_indexing_progress(&fixture_scratch->index);
	df_expect_i32_eq(t, 2, progress.index_item_count, "cancelled restart still publishes a coherent total", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 0, progress.index_item_remaining, "cancelled restart publishes a bounded remaining count",
	                 __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Verifies the pure prefix-range lookup that powers fast typeahead prediction over the
// case-insensitively sorted vocabulary snapshot.
static void should_find_word_prefix_range(dd_test* t)
{
	// Sorted by core::icmp: '#' (0x23) < '@' (0x40) < letters (case-folded).
	const dd_string terms[] = {
		DD_STR("#dog"),   DD_STR("@video"),   DD_STR("Amsterdam"), DD_STR("index"),
		DD_STR("indigo"), DD_STR("industry"), DD_STR("windmill"),  DD_STR("window"),
	};
	const dd_view_string view = {terms, sizeof terms / sizeof terms[0]};

	size_t lo = 0;
	size_t hi = 0;
	df_word_prefix_range(view, df_cs("ind"), &lo, &hi);
	df_expect_size_eq(t, 3u, hi - lo, "three words start with 'ind'", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("index"), terms[lo], "first 'ind' match", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("industry"), terms[hi - 1], "last 'ind' match", __FILE__, __LINE__);

	df_word_prefix_range(view, df_cs("IND"), &lo, &hi);
	df_expect_size_eq(t, 3u, hi - lo, "prefix match is case-insensitive", __FILE__, __LINE__);

	df_word_prefix_range(view, df_cs("dust"), &lo, &hi);
	df_expect_size_eq(t, 0u, hi - lo, "an interior substring is not a prefix", __FILE__, __LINE__);

	df_word_prefix_range(view, df_cs("@vid"), &lo, &hi);
	df_expect_size_eq(t, 1u, hi - lo, "scoped '@vid' prefix", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("@video"), terms[lo], "'@video' matched", __FILE__, __LINE__);

	df_word_prefix_range(view, df_cs("#do"), &lo, &hi);
	df_expect_size_eq(t, 1u, hi - lo, "scoped '#do' prefix", __FILE__, __LINE__);

	df_word_prefix_range(view, df_cs("zzz"), &lo, &hi);
	df_expect_size_eq(t, 0u, hi - lo, "no match returns an empty range", __FILE__, __LINE__);

	df_word_prefix_range(view, df_cs("windmill"), &lo, &hi);
	df_expect_size_eq(t, 1u, hi - lo, "exact word matches itself", __FILE__, __LINE__);

	df_word_prefix_range(view, df_string_empty(), &lo, &hi);
	df_expect_size_eq(t, view.len, hi - lo, "empty query matches all terms", __FILE__, __LINE__);
}

static void collect_posting_id_fn(void* ctx, uint32_t id)
{
	df_array* out = (df_array*)ctx;
	uint32_t* slot = (uint32_t*)df_array_push(out);
	if (slot != NULL)
	{
		*slot = id;
	}
}

static bool u32_array_eq(const df_array* a, const uint32_t* b, size_t b_len)
{
	if (a->count != b_len)
	{
		return false;
	}
	return b_len == 0 || memcmp(a->p, b, b_len * sizeof(uint32_t)) == 0;
}

// Verifies the compressed posting lists (delta + VByte) and the boolean set operations that
// will compose term queries in the search inverted index.
static void should_encode_postings(dd_test* t)
{
	// Round-trips across single-byte, multi-byte and max-width varints and large gaps.
	const uint32_t ids[] = {0u, 1u, 5u, 127u, 128u, 300u, 16383u, 16384u, 1000000u, 4000000000u};
	const size_t ids_len = sizeof ids / sizeof ids[0];
	df_posting_list pl;
	df_posting_list_init(&pl);
	(void)df_posting_list_from_sorted(&pl, (dd_view_u32){ids, ids_len});

	df_array decoded;
	df_array_init(&decoded, sizeof(uint32_t));
	(void)df_posting_list_to_array(&pl, &decoded);
	df_expect_bool_eq(t, true, u32_array_eq(&decoded, ids, ids_len), "postings round-trip", __FILE__, __LINE__);
	df_expect_u32_eq(t, (uint32_t)ids_len, df_posting_list_count(&pl), "posting count", __FILE__, __LINE__);

	df_array via_each;
	df_array_init(&via_each, sizeof(uint32_t));
	df_posting_list_for_each(&pl, collect_posting_id_fn, &via_each);
	df_expect_bool_eq(t, true, u32_array_eq(&via_each, ids, ids_len), "for_each matches to_vector", __FILE__, __LINE__);
	df_array_free(&via_each);
	df_posting_list_free(&pl);

	// Duplicates and out-of-order ids are ignored (a term twice in one item = one posting).
	df_posting_list dedup;
	df_posting_list_init(&dedup);
	(void)df_posting_list_add(&dedup, 10);
	(void)df_posting_list_add(&dedup, 10);
	(void)df_posting_list_add(&dedup, 4);
	(void)df_posting_list_add(&dedup, 11);
	(void)df_posting_list_to_array(&dedup, &decoded);
	const uint32_t expected_dedup[] = {10u, 11u};
	df_expect_bool_eq(t, true, u32_array_eq(&decoded, expected_dedup, 2), "dedup / out-of-order ignored", __FILE__,
	                  __LINE__);
	df_posting_list_free(&dedup);

	// Empty list.
	df_posting_list empty;
	df_posting_list_init(&empty);
	df_expect_bool_eq(t, true, df_posting_list_empty(&empty), "empty posting list", __FILE__, __LINE__);
	(void)df_posting_list_to_array(&empty, &decoded);
	df_expect_bool_eq(t, true, decoded.count == 0, "empty decodes to empty", __FILE__, __LINE__);
	df_posting_list_free(&empty);

	// Compression: a dense contiguous run is ~1 byte per id (all deltas == 1).
	df_array dense;
	df_array_init(&dense, sizeof(uint32_t));
	(void)df_array_reserve(&dense, 1000);
	for (uint32_t i = 0; i < 1000; ++i)
	{
		*(uint32_t*)df_array_push(&dense) = i;
	}
	df_posting_list dense_pl;
	df_posting_list_init(&dense_pl);
	(void)df_posting_list_from_sorted(&dense_pl, (dd_view_u32){(const uint32_t*)dense.p, dense.count});
	df_expect_bool_eq(t, true, df_posting_list_byte_size(&dense_pl) <= dense.count + 4,
	                  "dense run compresses to ~1 byte/id", __FILE__, __LINE__);
	df_posting_list_free(&dense_pl);
	df_array_free(&dense);

	// Boolean set operations (AND / OR / AND-NOT) that compose term queries.
	const uint32_t a[] = {1u, 3u, 5u, 7u, 9u};
	const uint32_t b[] = {2u, 3u, 4u, 7u, 8u};
	const dd_view_u32 va = {a, 5};
	const dd_view_u32 vb = {b, 5};
	const uint32_t exp_and[] = {3u, 7u};
	const uint32_t exp_or[] = {1u, 2u, 3u, 4u, 5u, 7u, 8u, 9u};
	const uint32_t exp_diff[] = {1u, 5u, 9u};

	(void)df_postings_intersect(va, vb, &decoded);
	df_expect_bool_eq(t, true, u32_array_eq(&decoded, exp_and, 2), "intersect (AND)", __FILE__, __LINE__);
	(void)df_postings_union(va, vb, &decoded);
	df_expect_bool_eq(t, true, u32_array_eq(&decoded, exp_or, 8), "union (OR)", __FILE__, __LINE__);
	(void)df_postings_difference(va, vb, &decoded);
	df_expect_bool_eq(t, true, u32_array_eq(&decoded, exp_diff, 3), "difference (AND-NOT)", __FILE__, __LINE__);

	df_array_free(&decoded);
}

// Builds a tiny inverted index and cross-checks its term lookups and boolean composition
// against a brute-force scan of the same corpus - the correctness strategy for replacing the
// per-item search scan with a reverse index.
static void should_query_inverted_index(dd_test* t)
{
	const dd_string d0[] = {DD_STR("beach"), DD_STR("sunset"), DD_STR("hawaii")};
	const dd_string d1[] = {DD_STR("beach"), DD_STR("surf")};
	const dd_string d2[] = {DD_STR("mountain"), DD_STR("sunset")};
	const dd_string d3[] = {DD_STR("beach"), DD_STR("sunset"), DD_STR("surf")};
	const dd_string d4[] = {DD_STR("portrait")};
	const struct
	{
		uint32_t id;
		dd_view_string terms;
	} docs[] = {
		{0, {d0, 3}}, {1, {d1, 2}}, {2, {d2, 2}}, {3, {d3, 3}}, {4, {d4, 1}},
	};

	df_inverted_index index;
	df_inverted_index_init(&index);
	for (size_t i = 0; i < sizeof docs / sizeof docs[0]; ++i)
	{
		(void)df_inverted_index_add_document(&index, docs[i].id, docs[i].terms);
	}

	const char* const queries[] = {"beach", "sunset", "surf", "portrait", "mountain", "missing"};
	df_array got;
	df_array_init(&got, sizeof(uint32_t));
	df_array brute;
	df_array_init(&brute, sizeof(uint32_t));

	for (size_t q = 0; q < sizeof queries / sizeof queries[0]; ++q)
	{
		const dd_string term = df_cs(queries[q]);
		(void)df_inverted_index_find(&index, term, &got);
		df_array_clear(&brute);
		for (size_t i = 0; i < sizeof docs / sizeof docs[0]; ++i)
		{
			for (size_t j = 0; j < docs[i].terms.len; ++j)
			{
				if (df_text_ieq(docs[i].terms.p[j], term))
				{
					*(uint32_t*)df_array_push(&brute) = docs[i].id;
					break;
				}
			}
		}
		df_expect_bool_eq(t, true, u32_array_eq(&got, (const uint32_t*)brute.p, brute.count), queries[q], __FILE__,
		                  __LINE__);
	}

	(void)df_inverted_index_find(&index, df_cs("BEACH"), &got);
	const uint32_t exp_beach[] = {0u, 1u, 3u};
	df_expect_bool_eq(t, true, u32_array_eq(&got, exp_beach, 3), "case-insensitive term lookup", __FILE__, __LINE__);

	df_array beach;
	df_array_init(&beach, sizeof(uint32_t));
	df_array sunset;
	df_array_init(&sunset, sizeof(uint32_t));
	df_array surf;
	df_array_init(&surf, sizeof(uint32_t));
	df_array mountain;
	df_array_init(&mountain, sizeof(uint32_t));
	(void)df_inverted_index_find(&index, df_cs("beach"), &beach);
	(void)df_inverted_index_find(&index, df_cs("sunset"), &sunset);
	(void)df_inverted_index_find(&index, df_cs("surf"), &surf);
	(void)df_inverted_index_find(&index, df_cs("mountain"), &mountain);

	const uint32_t exp_bs[] = {0u, 3u};
	const uint32_t exp_bns[] = {0u};
	const uint32_t exp_sm[] = {0u, 2u, 3u};
	(void)df_postings_intersect((dd_view_u32){(const uint32_t*)beach.p, beach.count},
	                            (dd_view_u32){(const uint32_t*)sunset.p, sunset.count}, &got);
	df_expect_bool_eq(t, true, u32_array_eq(&got, exp_bs, 2), "beach AND sunset", __FILE__, __LINE__);
	(void)df_postings_difference((dd_view_u32){(const uint32_t*)beach.p, beach.count},
	                             (dd_view_u32){(const uint32_t*)surf.p, surf.count}, &got);
	df_expect_bool_eq(t, true, u32_array_eq(&got, exp_bns, 1), "beach AND NOT surf", __FILE__, __LINE__);
	(void)df_postings_union((dd_view_u32){(const uint32_t*)sunset.p, sunset.count},
	                        (dd_view_u32){(const uint32_t*)mountain.p, mountain.count}, &got);
	df_expect_bool_eq(t, true, u32_array_eq(&got, exp_sm, 3), "sunset OR mountain", __FILE__, __LINE__);

	df_array_free(&mountain);
	df_array_free(&surf);
	df_array_free(&sunset);
	df_array_free(&beach);
	df_array_free(&brute);
	df_array_free(&got);
	df_inverted_index_free(&index);
}

static int32_t cmp_u32_asc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint32_t ua = *(const uint32_t*)a;
	const uint32_t ub = *(const uint32_t*)b;
	return ua < ub ? -1 : (ua > ub ? 1 : 0);
}

// Cross-checks the trigram substring accelerator: its candidates must be a superset of the
// true (case-insensitive) substring matches, and verifying those candidates must reproduce the
// brute-force result exactly - the safe "candidate + verify" path for indexed substring search.
static void should_query_trigram_index(dd_test* t)
{
	const dd_string corpus[] = {
		DD_STR("beach sunset"),  // 0
		DD_STR("bulldog puppy"), // 1
		DD_STR("my dog photo"),  // 2
		DD_STR("hotdog stand"),  // 3
		DD_STR("mountain lake"), // 4
		DD_STR("DOGMA"),         // 5 - different case
		// 6 - UTF-8 for the code points U+65E5 U+672C U+8A9E. Written as escapes so the bytes do not
		// depend on the source encoding. Above U+3FFF, so these are the only grams here whose top key
		// bytes are non-zero - the radix passes that an all-Latin corpus lets freeze() skip.
		DD_STR("\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e photo"),
	};
	const size_t corpus_len = sizeof corpus / sizeof corpus[0];

	df_trigram_index index;
	df_trigram_index_init(&index);
	for (uint32_t i = 0; i < (uint32_t)corpus_len; ++i)
	{
		(void)df_trigram_index_add(&index, i, corpus[i]);
	}
	(void)df_trigram_index_freeze(&index);

	const char* const queries[] =
		{"dog", "sunset", "mountain", "og p", "xyz", "DOG", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"};
	df_array cand;
	df_array_init(&cand, sizeof(uint32_t));
	df_array truth;
	df_array_init(&truth, sizeof(uint32_t));
	df_array verified;
	df_array_init(&verified, sizeof(uint32_t));

	for (size_t qi = 0; qi < sizeof queries / sizeof queries[0]; ++qi)
	{
		const dd_string q = df_cs(queries[qi]);
		bool has_cand = false;
		(void)df_trigram_index_candidates(&index, q, &has_cand, &cand);
		df_expect_bool_eq(t, true, has_cand, "produces trigram candidates", __FILE__, __LINE__);

		df_array_clear(&truth);
		for (uint32_t i = 0; i < (uint32_t)corpus_len; ++i)
		{
			if (test_ifind(corpus[i], q))
			{
				*(uint32_t*)df_array_push(&truth) = i;
			}
		}

		// No false negatives: every true match is among the candidates.
		for (size_t ti = 0; ti < truth.count; ++ti)
		{
			const uint32_t id = *(const uint32_t*)df_array_at(&truth, ti);
			bool found = false;
			for (size_t ci = 0; ci < cand.count; ++ci)
			{
				if (*(const uint32_t*)df_array_at(&cand, ci) == id)
				{
					found = true;
					break;
				}
			}
			df_expect_bool_eq(t, true, found, "candidate superset", __FILE__, __LINE__);
		}

		// Verifying candidates reproduces the brute-force substring result exactly.
		df_array_clear(&verified);
		for (size_t ci = 0; ci < cand.count; ++ci)
		{
			const uint32_t id = *(const uint32_t*)df_array_at(&cand, ci);
			if (test_ifind(corpus[id], q))
			{
				*(uint32_t*)df_array_push(&verified) = id;
			}
		}
		(void)df_array_sort(&verified, cmp_u32_asc, NULL);
		df_expect_bool_eq(t, true, u32_array_eq(&verified, (const uint32_t*)truth.p, truth.count),
		                  "verified candidates == brute force", __FILE__, __LINE__);
	}

	// Queries shorter than a trigram cannot use the index.
	bool short_cand = true;
	(void)df_trigram_index_candidates(&index, df_cs("do"), &short_cand, &cand);
	df_expect_bool_eq(t, false, short_cand, "short query requires a scan", __FILE__, __LINE__);

	df_array_free(&verified);
	df_array_free(&truth);
	df_array_free(&cand);
	df_trigram_index_free(&index);
}

static void should_hold_document_sets(dd_test* t)
{
	df_doc_set docs;
	df_doc_set_init(&docs);
	(void)df_doc_set_create(&docs, 130, false);
	df_doc_set_set_range(&docs, 60, 10);
	df_expect_u64_eq(t, 10u, df_doc_set_count(&docs), "a range across a word boundary", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_doc_set_test(&docs, 60) && df_doc_set_test(&docs, 69) && !df_doc_set_test(&docs, 59) &&
	                      !df_doc_set_test(&docs, 70),
	                  "the range's ends", __FILE__, __LINE__);

	df_doc_set_reset_range(&docs, 62, 3);
	df_expect_u64_eq(t, 7u, df_doc_set_count(&docs), "a range cleared inside one", __FILE__, __LINE__);

	df_doc_set inverted;
	df_doc_set_init(&inverted);
	(void)df_doc_set_copy(&inverted, &docs);
	df_doc_set_invert(&inverted);
	df_expect_u64_eq(t, 123u, df_doc_set_count(&inverted), "inverting stays within the set's size", __FILE__, __LINE__);
	df_expect_u64_eq(t, 0u, df_doc_set_count_and(&docs, &inverted), "a set and its inverse share nothing", __FILE__,
	                 __LINE__);

	df_doc_set full;
	df_doc_set_init(&full);
	(void)df_doc_set_create(&full, 130, true);
	df_expect_u64_eq(t, 130u, df_doc_set_count(&full), "a full set holds its size exactly", __FILE__, __LINE__);
	df_doc_set_free(&full);

	df_array visited;
	df_array_init(&visited, sizeof(uint32_t));
	df_doc_set_for_each(&docs, collect_posting_id_fn, &visited, UINT32_MAX);
	const uint32_t expected_visited[] = {60u, 61u, 65u, 66u, 67u, 68u, 69u};
	df_expect_bool_eq(t, true, u32_array_eq(&visited, expected_visited, 7), "documents are visited ascending", __FILE__,
	                  __LINE__);

	df_array_free(&visited);
	df_doc_set_free(&inverted);
	df_doc_set_free(&docs);
}

typedef struct combine_doc_ctx
{
	const df_search_term* terms;
	uint32_t items;
} combine_doc_ctx;

static void combine_doc_leaf(void* raw, const df_search_term* term, void* out_val)
{
	const combine_doc_ctx* c = (const combine_doc_ctx*)raw;
	const uint32_t bit = (uint32_t)(term - c->terms);
	df_doc_set* answers = (df_doc_set*)out_val;
	df_doc_set_init(answers);
	(void)df_doc_set_create(answers, c->items, false);
	for (uint32_t item = 0; item < c->items; ++item)
	{
		if (((item >> bit) & 1u) != 0)
		{
			df_doc_set_set(answers, item);
		}
	}
}

static void combine_doc_and(void* ctx, void* state, const void* val)
{
	(void)ctx;
	df_doc_set_intersect((df_doc_set*)state, (const df_doc_set*)val);
}

static void combine_doc_or(void* ctx, void* state, const void* val)
{
	(void)ctx;
	df_doc_set_unite((df_doc_set*)state, (const df_doc_set*)val);
}

static void combine_doc_identity(void* raw, void* out_val)
{
	const combine_doc_ctx* c = (const combine_doc_ctx*)raw;
	df_doc_set* s = (df_doc_set*)out_val;
	df_doc_set_init(s);
	(void)df_doc_set_create(s, c->items, true);
}

static void combine_doc_init_empty(void* ctx, void* out_val)
{
	(void)ctx;
	df_doc_set_init((df_doc_set*)out_val);
}

static void combine_doc_free(void* ctx, void* val)
{
	(void)ctx;
	df_doc_set_free((df_doc_set*)val);
}

static void combine_doc_move(void* ctx, void* dst, void* src)
{
	(void)ctx;
	*(df_doc_set*)dst = *(df_doc_set*)src;
	df_doc_set_init((df_doc_set*)src);
}

typedef struct combine_bool_ctx
{
	const df_search_term* terms;
	uint32_t item;
} combine_bool_ctx;

static void combine_bool_leaf(void* raw, const df_search_term* term, void* out_val)
{
	const combine_bool_ctx* c = (const combine_bool_ctx*)raw;
	const uint32_t bit = (uint32_t)(term - c->terms);
	*(bool*)out_val = ((c->item >> bit) & 1u) != 0;
}

static void combine_bool_and(void* ctx, void* state, const void* val)
{
	(void)ctx;
	*(bool*)state = *(bool*)state && *(const bool*)val;
}

static void combine_bool_or(void* ctx, void* state, const void* val)
{
	(void)ctx;
	*(bool*)state = *(bool*)state || *(const bool*)val;
}

static void combine_bool_identity(void* ctx, void* out_val)
{
	(void)ctx;
	*(bool*)out_val = true;
}

// The search index folds whole sets through the steps the matcher folds one item's answers through.
// Each assignment of answers to the terms is one item here, so a set that disagreed with the matcher
// about any item - any parse of AND, OR and parentheses - would fail.
static void should_combine_sets_as_the_matcher_combines_answers(dd_test* t)
{
	const char* const queries[] = {
		"a b c",   "a or b c",         "(a or b) c",        "a or (b c)", "((a b) or c", "a (b or (c d))",
		"-a or b", "a or b or c or d", "(a or b) (c or d)", "a b)",       "(((a b",      "a or b) or c",
	};

	for (size_t qi = 0; qi < sizeof queries / sizeof queries[0]; ++qi)
	{
		df_search search;
		df_search_init(&search);
		(void)df_search_parse(df_cs(queries[qi]), &search);
		const uint32_t items = 1u << search.term_count;

		combine_doc_ctx dctx = {search.terms, items};
		const df_combine_ops doc_ops = {combine_doc_leaf,     combine_doc_and,        combine_doc_or,
		                                combine_doc_identity, combine_doc_init_empty, combine_doc_free,
		                                combine_doc_move,     sizeof(df_doc_set),     &dctx};
		df_doc_set sets;
		df_doc_set_init(&sets);
		(void)df_combine_search_terms(search.terms, search.term_count, &doc_ops, &sets);

		for (uint32_t item = 0; item < items; ++item)
		{
			combine_bool_ctx bctx = {search.terms, item};
			const df_combine_ops bool_ops = {combine_bool_leaf,
			                                 combine_bool_and,
			                                 combine_bool_or,
			                                 combine_bool_identity,
			                                 NULL,
			                                 NULL,
			                                 NULL,
			                                 sizeof(bool),
			                                 &bctx};
			bool expected = false;
			(void)df_combine_search_terms(search.terms, search.term_count, &bool_ops, &expected);
			df_expect_bool_eq(t, expected, df_doc_set_test(&sets, item), queries[qi], __FILE__, __LINE__);
		}

		df_doc_set_free(&sets);
	}
}

// Every collection-wide search the search index answers must find what a scan of every item finds -
// the same items, matched the same way - and count what the scan counts, down to the sizes and the
// picture chosen to represent them. The queries cover each kind of term, negation, OR, grouping,
// wildcards, the folder rules of free text, formatted numbers and text that needs NFC.
static void should_answer_searches_from_the_search_index_as_a_scan_does(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_INLINE);
	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_index_state* index = &stc->test_index;

	const df_search_index* si = df_index_state_search_index(index);
	df_expect_bool_eq(t, true, si != NULL, "the shared index has a search index", __FILE__, __LINE__);
	if (si != NULL)
	{
		df_search_index_release(si);
	}

	const uint64_t answers_before = df_query_perf()->index_answers;
	int32_t found_something = 0;

	const char* const queries[] = {"2012-09-14",
	                               "Created:2012-09-14",
	                               "2009-11-15",
	                               "2014 or 2015",
	                               "(2014 or 2015) (May or June)",
	                               "dec-25",
	                               "modified:2020-aug",
	                               "@video",
	                               "@audio",
	                               "@commodore",
	                               "@archive",
	                               "@photo",
	                               "key1",
	                               "Tag:key1",
	                               "#key1",
	                               "Tag:dog Tag:london",
	                               "not_exist",
	                               "Tag:not_exist",
	                               "#ke*",
	                               "ke*",
	                               "KEY1",
	                               "Megapixels:1.6 dog",
	                               "Megapixels:1.6",
	                               "(< Megapixels:1.0 > Megapixels:0.5)",
	                               "Megapixels:2",
	                               "dog",
	                               "-dog",
	                               "dog cat",
	                               "dog or cat",
	                               "dog -cat",
	                               "(dog or cat) @photo",
	                               "-(dog or cat)",
	                               "@photo -@video",
	                               "@photo or @video",
	                               "@duplicates",
	                               "@photo @duplicates",
	                               "@photo -@duplicates",
	                               "with:tag",
	                               "without:tag",
	                               "with:location",
	                               "without:location",
	                               "ext:jpg",
	                               "-ext:jpg",
	                               "jpg",
	                               "test",
	                               "-test",
	                               "Test",
	                               "es",
	                               "e",
	                               "1/250s",
	                               "f/2.8",
	                               "ISO100",
	                               "stereo",
	                               "mono",
	                               "44.1kHz",
	                               "16bit",
	                               "2019",
	                               "rating:5",
	                               "> rating:3",
	                               "rating:-1",
	                               "label:select",
	                               "Jana or Alfie",
	                               "Jana -Alfie",
	                               "-rating:5",
	                               "< rating:2",
	                               "rating:0",
	                               "label:sel*",
	                               "-label:select",
	                               "label:approved",
	                               "label:\"to do\"",
	                               "rating:5 label:select",
	                               "rating:4 or label:review",
	                               "dog -rating:1",
	                               "original:2012-09-14",
	                               "original:2012",
	                               "created:2012",
	                               "-2012",
	                               "> 2013",
	                               "< 2013",
	                               "< created:2014",
	                               "> modified:2019",
	                               "-dec-25",
	                               "@photo 2012",
	                               "dec-25 -@video",
	                               "-(2014 or 2015)",
	                               "age:30",
	                               "age:5000",
	                               "-age:5000",
	                               "modified:2020",
	                               "original:dec-25",
	                               "Bertie or ((Jana or Alfie) or Amalka)",
	                               "genre: Rock",
	                               "-artist: \"Counting Crows\"",
	                               "artist:\"Counting Crows\"",
	                               "@remote",
	                               "@panorama",
	                               "@movie",
	                               "@episode",
	                               "@inprogress",
	                               "size:1mb",
	                               "> size:1mb",
	                               "loc:London",
	                               "place:London",
	                               "country:\"United Kingdom\"",
	                               "#\"tag with space\"",
	                               "\"tag with space\"",
	                               "camera:canon",
	                               "Canon",
	                               "london",
	                               "**test**",
	                               "caf\xc3\xa9",
	                               "\xed\x95\x9c\xea\xb5\xad",
	                               "-\xed\x95\x9c\xea\xb5\xad",
	                               "with:tag or @video",
	                               "person:ja",
	                               "person:\"Jana\"",
	                               "ja",
	                               "-ja",
	                               "with:person",
	                               "lak*",
	                               "*ake",
	                               "-lak*",
	                               "la*e or ke*",
	                               "original:christmas",
	                               "-original:easter",
	                               "taken:\"new year\" or 2019",
	                               "original:christmas -@video"};

	df_array scanned;
	df_array_init(&scanned, 1);
	df_array indexed;
	df_array_init(&indexed, 1);

	for (size_t qi = 0; qi < sizeof queries / sizeof queries[0]; ++qi)
	{
		df_search search;
		df_search_init(&search);
		(void)df_search_parse(df_cs(queries[qi]), &search);

		describe_query_items(index, &search, DF_SEARCH_EXECUTION_SCAN, &scanned);
		describe_query_items(index, &search, DF_SEARCH_EXECUTION_AUTOMATIC, &indexed);
		df_expect_text_eq(t, dd_string_make(scanned.p, scanned.count), dd_string_make(indexed.p, indexed.count),
		                  queries[qi], __FILE__, __LINE__);

		const df_file_group_histogram scan_counts = df_index_state_count_matches(index, &search, &df_test_cancel,
		                                                                         df_test_cancel_gen,
		                                                                         DF_SEARCH_EXECUTION_SCAN);
		const df_file_group_histogram index_counts = df_index_state_count_matches(index, &search, &df_test_cancel,
		                                                                          df_test_cancel_gen,
		                                                                          DF_SEARCH_EXECUTION_AUTOMATIC);
		df_expect_u64_eq(t, df_file_group_histogram_total_items(&scan_counts).count,
		                 df_file_group_histogram_total_items(&index_counts).count, queries[qi], __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_file_group_histogram_eq(&scan_counts, &index_counts), queries[qi], __FILE__,
		                  __LINE__);

		if (scanned.count > 0)
		{
			found_something += 1;
		}
	}

	// The comparison only means something if the index answered and the searches found things.
	df_expect_bool_eq(t, true, df_query_perf()->index_answers > answers_before, "the search index answered", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, found_something > 40, "most of the searches find items", __FILE__, __LINE__);

	// A folder whose name a search matches is listed beside the items, through the search index too.
	df_search retro_search;
	df_search_init(&retro_search);
	(void)df_search_parse(df_cs("retro"), &retro_search);
	describe_query_items(index, &retro_search, DF_SEARCH_EXECUTION_AUTOMATIC, &indexed);
	const dd_string retro_s = dd_string_make(indexed.p, indexed.count);
	df_expect_bool_eq(t, true, test_ifind(retro_s, df_cs("folder ")) && test_ifind(retro_s, df_cs("retro")),
	                  "a folder the search names is listed", __FILE__, __LINE__);

	df_array_free(&indexed);
	df_array_free(&scanned);
}

// Issue #177 - a folder a minus leaves out is answered a folder at a time by the search index, and that answer is a
// scan's: alone, beside other terms, under an OR and naming files by a pattern.
static void should_leave_out_a_folder_through_the_search_index_as_a_scan_does(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t raw_buf[DF_PATH_CAP];
		uint8_t retro_buf[DF_PATH_CAP];
		uint8_t raw_wc_buf[DF_PATH_CAP];
		uint8_t retro_wc_buf[DF_PATH_CAP];
		uint8_t src_jpg_buf[DF_PATH_CAP];
		uint8_t src_wc_buf[DF_PATH_CAP];
		char q0[DF_PATH_CAP + 32];
		char q1[DF_PATH_CAP + 32];
		char q2[DF_PATH_CAP + 32];
		char q3[DF_PATH_CAP + 32];
		char q4[DF_PATH_CAP + 32];
		df_search search;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);
	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_index_state* index = &stc->test_index;

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string raw = test_combine(src_folder, df_cs("raw"),
	                                   dd_slice_of(fixture_scratch->raw_buf, sizeof fixture_scratch->raw_buf));
	const dd_string retro = test_combine(src_folder, df_cs("retro"),
	                                     dd_slice_of(fixture_scratch->retro_buf, sizeof fixture_scratch->retro_buf));
	const uint64_t answers_before = df_query_perf()->index_answers;

	const dd_string raw_wc = test_combine(raw, df_cs("**"),
	                                      dd_slice_of(fixture_scratch->raw_wc_buf, sizeof fixture_scratch->raw_wc_buf));
	const dd_string retro_wc = test_combine(retro, df_cs("**"),
	                                        dd_slice_of(fixture_scratch->retro_wc_buf,
	                                                    sizeof fixture_scratch->retro_wc_buf));
	const dd_string src_jpg = test_combine(src_folder, df_cs("*.jpg"),
	                                       dd_slice_of(fixture_scratch->src_jpg_buf,
	                                                   sizeof fixture_scratch->src_jpg_buf));
	const dd_string src_wc = test_combine(src_folder, df_cs("**"),
	                                      dd_slice_of(fixture_scratch->src_wc_buf, sizeof fixture_scratch->src_wc_buf));

	(void)snprintf(fixture_scratch->q0, sizeof fixture_scratch->q0, "-\"%.*s\"", (int)raw_wc.len,
	               (const char*)raw_wc.p);
	(void)snprintf(fixture_scratch->q1, sizeof fixture_scratch->q1, "@photo -\"%.*s\"", (int)raw.len,
	               (const char*)raw.p);
	(void)snprintf(fixture_scratch->q2, sizeof fixture_scratch->q2, "#key1 or -\"%.*s\"", (int)retro_wc.len,
	               (const char*)retro_wc.p);
	(void)snprintf(fixture_scratch->q3, sizeof fixture_scratch->q3, "-\"%.*s\"", (int)src_jpg.len,
	               (const char*)src_jpg.p);
	(void)snprintf(fixture_scratch->q4, sizeof fixture_scratch->q4, "-\"%.*s\" @photo", (int)src_wc.len,
	               (const char*)src_wc.p);
	const char* const queries[] = {fixture_scratch->q0, fixture_scratch->q1, fixture_scratch->q2, fixture_scratch->q3,
	                               fixture_scratch->q4};

	df_array scanned;
	df_array_init(&scanned, 1);
	df_array indexed;
	df_array_init(&indexed, 1);

	for (size_t qi = 0; qi < sizeof queries / sizeof queries[0]; ++qi)
	{
		df_search_init(&fixture_scratch->search);
		(void)df_search_parse(df_cs(queries[qi]), &fixture_scratch->search);

		describe_query_items(index, &fixture_scratch->search, DF_SEARCH_EXECUTION_SCAN, &scanned);
		describe_query_items(index, &fixture_scratch->search, DF_SEARCH_EXECUTION_AUTOMATIC, &indexed);
		df_expect_text_eq(t, dd_string_make(scanned.p, scanned.count), dd_string_make(indexed.p, indexed.count),
		                  queries[qi], __FILE__, __LINE__);

		const df_file_group_histogram scan_counts = df_index_state_count_matches(index, &fixture_scratch->search,
		                                                                         &df_test_cancel, df_test_cancel_gen,
		                                                                         DF_SEARCH_EXECUTION_SCAN);
		const df_file_group_histogram index_counts = df_index_state_count_matches(index, &fixture_scratch->search,
		                                                                          &df_test_cancel, df_test_cancel_gen,
		                                                                          DF_SEARCH_EXECUTION_AUTOMATIC);
		df_expect_bool_eq(t, true, df_file_group_histogram_eq(&scan_counts, &index_counts), queries[qi], __FILE__,
		                  __LINE__);
	}

	df_expect_bool_eq(t, true, df_query_perf()->index_answers > answers_before, "the search index answered", __FILE__,
	                  __LINE__);

	df_array_free(&indexed);
	df_array_free(&scanned);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The trigram index only suggests which values may hold a term. Every three letters of "ananan" are in
// "banana", which does not hold it, so a suggestion the matcher's own predicate does not confirm would
// be found by the search index and not by a scan.
static void should_confirm_what_the_trigram_index_suggests(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_search s_anana;
		df_search s_ananan;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("search-index-trigrams"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, test_combine(folder, df_cs("banana.jpg"),
	                                      dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf)));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	make_search_index_collection(folder, &fixture_scratch->index);
	df_index_state_update_search_index(&fixture_scratch->index);
	const df_search_index* si = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, si != NULL, "the collection was read into a search index", __FILE__, __LINE__);
	if (si != NULL)
	{
		df_search_index_release(si);
	}

	df_search_init(&fixture_scratch->s_anana);
	df_search_init(&fixture_scratch->s_ananan);
	(void)df_search_parse(df_cs("anana"), &fixture_scratch->s_anana);
	(void)df_search_parse(df_cs("ananan"), &fixture_scratch->s_ananan);

	const uint64_t answers_before = df_query_perf()->index_answers;
	df_file_group_histogram h = df_index_state_count_matches(&fixture_scratch->index, &fixture_scratch->s_anana,
	                                                         &df_test_cancel, df_test_cancel_gen,
	                                                         DF_SEARCH_EXECUTION_AUTOMATIC);
	df_expect_u64_eq(t, 1u, df_file_group_histogram_total_items(&h).count, "what the name holds is found", __FILE__,
	                 __LINE__);

	h = df_index_state_count_matches(&fixture_scratch->index, &fixture_scratch->s_ananan, &df_test_cancel,
	                                 df_test_cancel_gen, DF_SEARCH_EXECUTION_SCAN);
	df_expect_u64_eq(t, 0u, df_file_group_histogram_total_items(&h).count, "a scan finds no item holding the term",
	                 __FILE__, __LINE__);

	h = df_index_state_count_matches(&fixture_scratch->index, &fixture_scratch->s_ananan, &df_test_cancel,
	                                 df_test_cancel_gen, DF_SEARCH_EXECUTION_AUTOMATIC);
	df_expect_u64_eq(t, 0u, df_file_group_histogram_total_items(&h).count,
	                 "nor does the search index, though the name holds each of the term's trigrams", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, df_query_perf()->index_answers > answers_before, "the search index answered", __FILE__,
	                  __LINE__);

	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static df_overview* test_overview_create(void)
{
	return df_overview_create_for_test();
}

static void test_overview_add_person(df_overview* ov, uint32_t id, dd_string name, bool has_suggested)
{
	df_face_person* p = (df_face_person*)df_array_push(&ov->people);
	p->id = id;
	p->name = df_intern(name);
	df_array_init(&p->confirmed, sizeof(df_person_member));
	df_array_init(&p->suggested, sizeof(df_person_member));
	df_array_init(&p->samples, sizeof(uint32_t));
	df_array_init(&p->positive, sizeof(df_face_exemplar));
	df_array_init(&p->negative, sizeof(df_face_exemplar));
	if (has_suggested)
	{
		df_person_member* m = (df_person_member*)df_array_push(&p->suggested);
		m->face = 0;
		m->score = DF_NOT_COMPARED;
		m->kind = DF_MEMBER_SUGGESTED;
	}
}

static void test_overview_add_contradicted(df_overview* ov, dd_string path, dd_string name)
{
	const dd_string ipath = df_intern(path);
	const uint64_t key = df_item_key(ipath);
	const size_t idx = ov->contradicted.count;
	df_contradicted_entry* entry = (df_contradicted_entry*)df_array_push(&ov->contradicted);
	entry->path = ipath;
	df_array_init(&entry->names, sizeof(dd_string));
	*(dd_string*)df_array_push(&entry->names) = df_intern(name);
	(void)df_hash_put(&ov->contradicted_by_path, key, (uint64_t)idx);
}

// docs/faces.md#8-searching: free text and person: find a person the face book names in a picture by the start of any
// word of their name, as they find one its metadata names, and the search index finds them as a scan does.
static void should_find_the_face_books_names_through_the_search_index_as_a_scan_does(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t img1_buf[DF_PATH_CAP];
		uint8_t img2_buf[DF_PATH_CAP];
		uint8_t img3_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_location_cache locations;
		df_index_state index;
		df_search search;
		uint8_t fmt_buf[DF_LINE_CAP];
		df_search roundtrip;
		df_search merged;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("search-index-face-names"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	const dd_string img1 = test_combine(folder, df_cs("IMG_0001.jpg"),
	                                    dd_slice_of(fixture_scratch->img1_buf, sizeof fixture_scratch->img1_buf));
	const dd_string img2 = test_combine(folder, df_cs("IMG_0002.jpg"),
	                                    dd_slice_of(fixture_scratch->img2_buf, sizeof fixture_scratch->img2_buf));
	const dd_string img3 = test_combine(folder, df_cs("IMG_0003.jpg"),
	                                    dd_slice_of(fixture_scratch->img3_buf, sizeof fixture_scratch->img3_buf));
	test_copy_file(test_jpg, img1);
	test_copy_file(test_jpg, img2);
	test_copy_file(test_jpg, img3);

	df_files ff;
	(void)df_files_init(&ff);
	df_metadata_edits_init(&fixture_scratch->edits);
	df_face_name_edit fne;
	memset(&fne, 0, sizeof fne);
	fne.what = DF_FACE_EDIT_NAME;
	fne.has_area = true;
	fne.area = (df_rectd){0.1, 0.1, 0.2, 0.2};
	(void)df_text_copy(dd_slice_of((uint8_t*)fne.name, sizeof fne.name), df_cs("Ronan Quill"));
	*(df_face_name_edit*)df_array_push(&fixture_scratch->edits.faces.edits) = fne;
	fixture_scratch->edits.has_faces = true;
	fixture_scratch->edits.faces.orientation = DD_ORIENTATION_TOP_LEFT;
	df_file_update_result up = df_files_update_in_place(&ff, img3, &fixture_scratch->edits, NULL, NULL, false,
	                                                    df_string_empty(), NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&up.op),
	                  "an explicitly contradicted name is still present in the file", __FILE__, __LINE__);
	df_file_update_result_free(&up);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_files_free(&ff);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	make_search_index_collection(folder, &fixture_scratch->index);
	df_index_state_update_search_index(&fixture_scratch->index);
	const df_search_index* si = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, si != NULL, "the collection was read into a search index", __FILE__, __LINE__);
	if (si != NULL)
	{
		df_search_index_release(si);
	}

	df_overview* overview = test_overview_create();
	test_overview_add_person(overview, 1, df_cs("Ronan Quill"), false);
	test_overview_add_person(overview, 2, df_cs("Ivy Quill"), false);
	df_test_add_picture_person(overview, img1, 0, true);
	df_test_add_picture_person(overview, img2, 0, false);
	df_test_add_picture_person(overview, img2, 1, false);
	test_overview_add_contradicted(overview, img3, df_cs("ronan quill"));

	const df_overview* previous = df_faces_active_overview();
	df_faces_set_active_overview(overview);

	const uint64_t answers_before = df_query_perf()->index_answers;
	const struct
	{
		const char* query;
		uint64_t expected;
	} found_by[] = {
		{"ronan", 2},
		{"quill", 2},
		{"quill!", 1},
		{"!quill", 1},
		{"-quill!", 2},
		{"ivy!", 0},
		{"person:\"Ronan Quill\"!", 1},
		{"\"quill!\"", 0},
		{"ronan quill", 2},
		{"ivy", 1},
		{"-quill", 1},
		{"uill", 0},
		{"person:qui", 2},
		{"person:ronan person:ivy", 1},
		{"person:\"Ronan\"", 0},
		{"person:\"ronan quill\"", 2},
	};

	for (size_t i = 0; i < sizeof found_by / sizeof found_by[0]; ++i)
	{
		df_search_init(&fixture_scratch->search);
		(void)df_search_parse(df_cs(found_by[i].query), &fixture_scratch->search);

		const dd_string fmt = df_search_format_terms(&fixture_scratch->search,
		                                             dd_slice_of(fixture_scratch->fmt_buf,
		                                                         sizeof fixture_scratch->fmt_buf));
		df_search_init(&fixture_scratch->roundtrip);
		(void)df_search_parse(fmt, &fixture_scratch->roundtrip);
		df_expect_size_eq(t, fixture_scratch->search.term_count, fixture_scratch->roundtrip.term_count,
		                  found_by[i].query, __FILE__, __LINE__);
		for (size_t ti = 0; ti < fixture_scratch->search.term_count && ti < fixture_scratch->roundtrip.term_count; ++ti)
		{
			df_expect_bool_eq(t, true,
			                  df_search_term_eq(&fixture_scratch->search.terms[ti],
			                                    &fixture_scratch->roundtrip.terms[ti]),
			                  found_by[i].query, __FILE__, __LINE__);
		}

		const df_file_group_histogram scanned = df_index_state_count_matches(&fixture_scratch->index,
		                                                                     &fixture_scratch->search, &df_test_cancel,
		                                                                     df_test_cancel_gen,
		                                                                     DF_SEARCH_EXECUTION_SCAN);
		const df_file_group_histogram indexed = df_index_state_count_matches(&fixture_scratch->index,
		                                                                     &fixture_scratch->search, &df_test_cancel,
		                                                                     df_test_cancel_gen,
		                                                                     DF_SEARCH_EXECUTION_AUTOMATIC);
		df_expect_u64_eq(t, found_by[i].expected, df_file_group_histogram_total_items(&scanned).count,
		                 found_by[i].query, __FILE__, __LINE__);
		df_expect_u64_eq(t, found_by[i].expected, df_file_group_histogram_total_items(&indexed).count,
		                 found_by[i].query, __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, df_query_perf()->index_answers > answers_before, "the search index answered", __FILE__,
	                  __LINE__);

	df_faces_set_active_overview(NULL);
	df_expect_u64_eq(t, 1u, count_found(&fixture_scratch->index, df_cs("Ronan!")),
	                 "with recognition off the file still names him", __FILE__, __LINE__);

	df_face_book* book = df_face_search_book(fixture_scratch->index.faces);
	df_book_edit edit;
	df_book_edit_init(&edit);
	df_expect_bool_eq(t, true,
	                  df_face_book_combine(book, df_cs("Ronan Quill"), df_cs("Ivy Quill"),
	                                       df_face_book_generation(book), &edit),
	                  "combine locally", __FILE__, __LINE__);
	df_book_edit_free(&edit);

	df_search_init(&fixture_scratch->merged);
	(void)df_search_parse(df_cs("person:\"Ivy Quill\"!"), &fixture_scratch->merged);
	const df_file_group_histogram m_scan = df_index_state_count_matches(&fixture_scratch->index,
	                                                                    &fixture_scratch->merged, &df_test_cancel,
	                                                                    df_test_cancel_gen, DF_SEARCH_EXECUTION_SCAN);
	const df_file_group_histogram m_auto = df_index_state_count_matches(&fixture_scratch->index,
	                                                                    &fixture_scratch->merged, &df_test_cancel,
	                                                                    df_test_cancel_gen,
	                                                                    DF_SEARCH_EXECUTION_AUTOMATIC);
	df_expect_u64_eq(t, 1u, df_file_group_histogram_total_items(&m_scan).count,
	                 "the surviving name finds unchanged file metadata without scanning faces", __FILE__, __LINE__);
	df_expect_u64_eq(t, 1u, df_file_group_histogram_total_items(&m_auto).count,
	                 "the surviving name finds unchanged file metadata without scanning faces", __FILE__, __LINE__);

	df_faces_set_active_overview(previous);
	if (previous != NULL)
	{
		df_overview_release(previous);
	}
	df_overview_release(overview);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// docs/product.md#explore: a person's years mark each item of the collection as their searches list it - theirs where a
// file names them or a face is confirmed as them, apart where face search only suggests them - and gather the people
// held beside them in their items, and a face for each year: a region of a file naming them, where face search found
// none of theirs.
#if defined(__GNUC__) || defined(__clang__)
/* Out of line: its by-value result is large, and inlined into its one caller it would count against that frame. */
#define DF_TEST_NOINLINE __attribute__((noinline))
#else
#define DF_TEST_NOINLINE
#endif
DF_TEST_NOINLINE static void expect_fixture_faces_written(dd_test* t, df_files* files, dd_string path,
                                                          const df_metadata_edits* edits)
{
	df_file_update_result update = df_files_update_in_place(files, path, edits, NULL, NULL, false, df_string_empty(),
	                                                        NULL);
	df_expect_bool_eq(t, true, df_file_op_result_success(&update.op), "a file names them both", __FILE__, __LINE__);
	df_file_update_result_free(&update);
}

static void should_gather_a_persons_years_from_what_their_searches_list(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t img1_buf[DF_PATH_CAP];
		uint8_t img2_buf[DF_PATH_CAP];
		uint8_t img3_buf[DF_PATH_CAP];
		uint8_t img4_buf[DF_PATH_CAP];
		df_metadata_edits edits;
		df_location_cache locations;
		df_index_state index;
		df_search cs;
		df_face_name_edit f1;
		df_face_name_edit f2;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("person-years"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	const dd_string img1 = test_combine(folder, df_cs("IMG_0001.jpg"),
	                                    dd_slice_of(fixture_scratch->img1_buf, sizeof fixture_scratch->img1_buf));
	const dd_string img2 = test_combine(folder, df_cs("IMG_0002.jpg"),
	                                    dd_slice_of(fixture_scratch->img2_buf, sizeof fixture_scratch->img2_buf));
	const dd_string img3 = test_combine(folder, df_cs("IMG_0003.jpg"),
	                                    dd_slice_of(fixture_scratch->img3_buf, sizeof fixture_scratch->img3_buf));
	const dd_string img4 = test_combine(folder, df_cs("IMG_0004.jpg"),
	                                    dd_slice_of(fixture_scratch->img4_buf, sizeof fixture_scratch->img4_buf));
	test_copy_file(test_jpg, img1);
	test_copy_file(test_jpg, img2);
	test_copy_file(test_jpg, img3);
	test_copy_file(test_jpg, img4);

	// The first names Ronan and Ivy in its face regions.
	df_files ff;
	(void)df_files_init(&ff);
	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->f1 = (df_face_name_edit){DF_FACE_EDIT_NAME, true, {0.1, 0.1, 0.3, 0.3}, "Ronan Quill", ""};
	fixture_scratch->f2 = (df_face_name_edit){DF_FACE_EDIT_NAME, true, {0.6, 0.1, 0.2, 0.2}, "Ivy Quill", ""};
	*(df_face_name_edit*)df_array_push(&fixture_scratch->edits.faces.edits) = fixture_scratch->f1;
	*(df_face_name_edit*)df_array_push(&fixture_scratch->edits.faces.edits) = fixture_scratch->f2;
	fixture_scratch->edits.has_faces = true;
	fixture_scratch->edits.faces.orientation = DD_ORIENTATION_TOP_LEFT;
	expect_fixture_faces_written(t, &ff, img1, &fixture_scratch->edits);
	df_metadata_edits_free(&fixture_scratch->edits);
	df_files_free(&ff);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	make_search_index_collection(folder, &fixture_scratch->index);

	// Face search confirms both in the third, and only suggests Ronan in the fourth.
	df_overview* overview = test_overview_create();
	test_overview_add_person(overview, 1, df_cs("Ronan Quill"), true);
	test_overview_add_person(overview, 2, df_cs("Ivy Quill"), false);
	df_test_add_picture_person(overview, img3, 0, true);
	df_test_add_picture_person(overview, img3, 1, true);
	df_test_add_picture_person(overview, img4, 0, false);

	const df_overview* previous = df_faces_active_overview();
	df_faces_set_active_overview(overview);

	df_explore_request request;
	df_explore_request_init(&request);
	request.person = df_intern(df_cs("Ronan Quill"));
	(void)df_index_state_explore_samples(&fixture_scratch->index, &request.samples);
	df_index_state_scope_explore_request(&fixture_scratch->index, &request, &df_test_cancel, df_test_cancel_gen);

	const df_explore_sample* s1 = NULL;
	const df_explore_sample* s2 = NULL;
	const df_explore_sample* s3 = NULL;
	const df_explore_sample* s4 = NULL;
	for (size_t i = 0; i < request.samples.count; ++i)
	{
		const df_explore_sample* s = (const df_explore_sample*)df_array_at(&request.samples, i);
		if (df_text_ieq(s->path, img1))
		{
			s1 = s;
		}
		else if (df_text_ieq(s->path, img2))
		{
			s2 = s;
		}
		else if (df_text_ieq(s->path, img3))
		{
			s3 = s;
		}
		else if (df_text_ieq(s->path, img4))
		{
			s4 = s;
		}
	}

	df_expect_bool_eq(t, true, s1 != NULL && s1->scope == DF_EXPLORE_SCOPE_THEIRS,
	                  "a file naming him makes an item his", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, s3 != NULL && s3->scope == DF_EXPLORE_SCOPE_THEIRS,
	                  "and so does a face confirmed as him", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, s4 != NULL && s4->scope == DF_EXPLORE_SCOPE_SUGGESTED,
	                  "one face search only suggests him in is apart", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, s2 != NULL && s2->scope == DF_EXPLORE_SCOPE_OTHER, "and one naming nobody is not his",
	                  __FILE__, __LINE__);
	df_expect_u32_eq(t, 1u, request.suggested_faces, "the faces suggested as him are those his page in Faces lists",
	                 __FILE__, __LINE__);

	df_expect_size_eq(t, 1u, request.companions.count, "Ivy is with him", __FILE__, __LINE__);
	if (request.companions.count > 0)
	{
		const df_explore_companion* ivy = (const df_explore_companion*)df_array_at(&request.companions, 0);
		df_expect_text_ieq(t, df_cs("Ivy Quill"), ivy->name, "by name", __FILE__, __LINE__);
		df_expect_u32_eq(t, 2u, ivy->items, "in the file naming both and the picture confirming both", __FILE__,
		                 __LINE__);
		fixture_scratch->cs = df_explore_companion_search(df_cs("Ronan Quill"), ivy);
		const df_file_group_histogram ch = df_index_state_count_matches(&fixture_scratch->index, &fixture_scratch->cs,
		                                                                &df_test_cancel, df_test_cancel_gen,
		                                                                DF_SEARCH_EXECUTION_AUTOMATIC);
		df_expect_u64_eq(t, 2u, df_file_group_histogram_total_items(&ch).count, "which is what their search lists",
		                 __FILE__, __LINE__);
	}

	df_expect_size_eq(t, 1u, request.faces.count, "a face for the year of his items", __FILE__, __LINE__);
	if (request.faces.count > 0)
	{
		const df_explore_face* face = (const df_explore_face*)df_array_at(&request.faces, 0);
		df_expect_bool_eq(t, true, df_text_ieq(face->path, img1) && df_explore_face_has_area(face),
		                  "the region of the file naming him, where face search found no face of his", __FILE__,
		                  __LINE__);
	}

	df_explore_request_free(&request);
	df_faces_set_active_overview(previous);
	if (previous != NULL)
	{
		df_overview_release(previous);
	}
	df_overview_release(overview);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static df_index_folder* make_search_test_folder(dd_string path, dd_string file_name)
{
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (folder != NULL)
	{
		folder->path = df_intern(path);
		folder->is_in_collection = true;
		df_index_file* file = df_index_folder_files_to_fill(folder);
		file->name = df_interned_of(file_name);
		file->ft = df_files_file_type_from_name(file_name);
		df_index_file_calc_search_presence(file);
		df_index_folder_recompute_presence_summary(folder);
	}
	return folder;
}

static dd_status collect_duplicate_entries(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)alloc;
	df_index_state* index = ctx;
	df_array result;
	df_array_init(&result, sizeof(df_duplicate_item_entry));
	const dd_status status = df_index_state_duplicate_list(index, 0, &result);
	if (status == DD_OK)
	{
		DD_EXPECT_EQ_U64(t, 10, result.count);
	}
	df_array_free(&result);
	return status;
}

static void should_release_folders_when_collection_is_refused(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}
	df_location_cache* locations = &fixture_scratch->locations;
	df_index_state* index = &fixture_scratch->index;
	df_location_cache_init(locations);
	df_index_state_init(index, locations);

	/* The ninth folder needs a second allocation after the first eight have been retained. */
	bool ready = true;
	for (int32_t i = 0; i < 10; ++i)
	{
		char path[48];
		(void)snprintf(path, sizeof path, "C:\\synthetic\\duplicates\\folder-%" PRId32, i);
		df_index_folder* folder = make_search_test_folder(df_cs(path), df_cs("file.jpg"));
		if (!DD_EXPECT(t, folder != NULL))
		{
			ready = false;
			break;
		}
		df_index_items_replace(&index->items, folder->path, folder);
		df_index_folder_release(folder);
	}
	if (ready)
	{
		dd_test_refuse_each(t, collect_duplicate_entries, index);
	}
	df_index_state_free(index);
	df_location_cache_free(locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void release_search_test_snapshot(df_shared* shared)
{
	df_search_index* index = (df_search_index*)shared;
	const df_search_index_folder_entry* entry = (const df_search_index_folder_entry*)index->folders.p;
	if (entry != NULL)
	{
		df_index_folder_release(entry->node);
	}
	df_array_free(&index->folders);
	df_array_free(&index->files);
	df_hash_free(&index->folder_by_path);
}

/* Construct just the folder and file lookup tables, without reading the system's date-format settings. */
static df_search_index* make_search_test_snapshot(const df_index_folder* folder)
{
	df_search_index* index = (df_search_index*)df_shared_alloc(sizeof *index, DF_SHARED_SEARCH_INDEX,
	                                                           release_search_test_snapshot);
	if (index != NULL)
	{
		df_array_init(&index->folders, sizeof(df_search_index_folder_entry));
		df_array_init(&index->files, sizeof(const df_index_file*));
		df_hash_init(&index->folder_by_path);
		df_search_index_folder_entry* entry = df_array_push(&index->folders);
		const df_index_file** file = df_array_push(&index->files);
		if (entry == NULL || file == NULL ||
		    df_hash_put(&index->folder_by_path, df_hash_string_nocase(folder->path), 0) != DD_OK)
		{
			df_search_index_release(index);
			return NULL;
		}
		*entry = (df_search_index_folder_entry){folder->path, df_index_folder_retain(folder), folder->search_revision,
		                                        0, 1};
		*file = folder->files;
	}
	return index;
}

static bool mark_search_test_folder_read_only(void* ctx, df_index_folder* folder)
{
	(void)ctx;
	folder->is_read_only = true;
	return true;
}

// Issue #87 - A held search index must not answer for a different folder that took the same path.
static void should_not_use_a_search_index_for_a_recreated_folder(dd_test* t)
{
	const dd_string path = df_cs("C:\\synthetic\\collection");
	const dd_string old_name = df_cs("alpha.jpg");
	const dd_string new_name = df_cs("bravo.jpg");
	df_index_items items;
	df_index_items_init(&items);
	df_index_folder* old = make_search_test_folder(path, old_name);
	df_index_folder* replacement = make_search_test_folder(path, new_name);
	DD_EXPECT(t, old != NULL && replacement != NULL);
	if (old != NULL && replacement != NULL)
	{
		const df_index_folder* published = df_index_items_replace_if(&items, path, NULL, 0, old);
		DD_EXPECT(t, published == old);
		df_index_folder_release(published);
		df_search_index* snapshot = make_search_test_snapshot(old);
		DD_EXPECT(t, snapshot != NULL);
		if (snapshot != NULL)
		{
			DD_EXPECT(t, df_index_items_update_folder(&items, path, mark_search_test_folder_read_only, NULL, false));
			const df_index_folder* same = df_index_items_find(&items, path);
			DD_EXPECT(t, same != NULL && same != old && same->search_revision == old->search_revision);
			df_index_folder_release(same);
			df_index_items_erase(&items, (dd_view_string){&path, 1});
			df_index_folder_release(old);
			old = NULL;
			df_index_items_replace(&items, path, replacement);

			const df_search_index_folder_item live = {path, replacement};
			df_search_index_view view;
			const dd_status st = df_search_index_view_init(&view, snapshot, (df_search_index_folder_list){&live, 1});
			DD_EXPECT_OK(t, st);
			if (st == DD_OK)
			{
				const dd_view_u32 unclean = df_search_index_view_unclean_folders(&view);
				DD_EXPECT(t, unclean.len == 1 && unclean.p[0] == 0);
				DD_EXPECT_EQ_U64(t, 2, df_search_index_view_stale_doc_count(&view, snapshot));
				if (unclean.len == 1 && unclean.p[0] == 0)
				{
					DD_EXPECT(t, df_index_folder_find_file(live.node, new_name) != NULL);
					DD_EXPECT(t, df_index_folder_find_file(live.node, old_name) == NULL);
				}
				df_search_index_view_free(&view);
			}
			uint32_t doc = 0;
			DD_EXPECT(t, df_search_index_find_doc(snapshot, 0, old_name, &doc));
			DD_EXPECT(t, !df_search_index_find_doc(snapshot, 0, new_name, &doc));
			df_search_index_release(snapshot);
		}
	}
	df_index_folder_release(old);
	df_index_folder_release(replacement);
	df_index_items_free(&items);
}

enum
{
	SEARCH_LIST_FOLDERS = 10
};

typedef struct search_list_refusal
{
	const dd_allocator* backing;
	size_t list_allocations;
	bool evaluator_attempted;
} search_list_refusal;

static void* refuse_search_list_alloc(void* ctx, size_t size)
{
	search_list_refusal* refusal = ctx;
	if (size == SEARCH_LIST_FOLDERS * sizeof(df_search_index_folder_item) && ++refusal->list_allocations == 2)
	{
		return NULL;
	}
	if (size == sizeof(df_search_index_evaluator))
	{
		/* Even a regression must not let this synthetic snapshot reach the real format probes. */
		refusal->evaluator_attempted = true;
		return NULL;
	}
	return dd_alloc(refusal->backing, size);
}

static void free_search_list_alloc(void* ctx, void* p, size_t size)
{
	const search_list_refusal* refusal = ctx;
	dd_free(refusal->backing, p, size);
}

// Issue #87 - Refusing space for the ninth of ten folders must not shift fallback positions.
static void should_scan_all_folders_when_search_index_setup_is_refused(dd_test* t)
{
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	for (int32_t i = 0; i < SEARCH_LIST_FOLDERS; ++i)
	{
		char buf[48];
		(void)snprintf(buf, sizeof buf, "C:\\synthetic\\collection\\folder-%" PRId32, i);
		df_index_folder* folder = make_search_test_folder(df_cs(buf), df_cs("file.jpg"));
		DD_EXPECT(t, folder != NULL);
		if (folder != NULL)
		{
			df_index_items_replace(&index.items, folder->path, folder);
			if (i == 0)
			{
				index.summary.search_index = make_search_test_snapshot(folder);
			}
			df_index_folder_release(folder);
		}
	}

	DD_EXPECT(t, index.summary.search_index != NULL);
	search_list_refusal refusal = {t->alloc, 0, false};
	const dd_allocator alloc = {refuse_search_list_alloc, free_search_list_alloc, &refusal};
	df_alloc_use(&alloc);
	const uint64_t count = count_found(&index, df_cs("@photo"));
	df_alloc_use(t->alloc);

	DD_EXPECT(t, refusal.list_allocations >= 2);
	DD_EXPECT(t, !refusal.evaluator_attempted);
	DD_EXPECT_EQ_U64(t, SEARCH_LIST_FOLDERS, count);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
}

// A folder that changed after the search index read it is asked item by item, so a search answers with
// what the folder holds now, without the collection being read again for a change this small.
static void should_scan_folders_changed_since_the_search_index_was_read(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t settled_buf[DF_PATH_CAP];
		uint8_t changed_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t echo_buf[DF_PATH_CAP];
		uint8_t bravo_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_search search;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("search-index-changed"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string settled = test_combine(folder, df_cs("settled"),
	                                       dd_slice_of(fixture_scratch->settled_buf,
	                                                   sizeof fixture_scratch->settled_buf));
	const dd_string changed = test_combine(folder, df_cs("changed"),
	                                       dd_slice_of(fixture_scratch->changed_buf,
	                                                   sizeof fixture_scratch->changed_buf));
	(void)sys_dir_create(settled, NULL);
	(void)sys_dir_create(changed, NULL);

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	const char* const settled_names[] = {"alpha.jpg", "charlie.jpg", "delta.jpg"};
	for (size_t i = 0; i < 3; ++i)
	{
		test_copy_file(test_jpg, test_combine(settled, df_cs(settled_names[i]),
		                                      dd_slice_of(fixture_scratch->dst_buf, sizeof fixture_scratch->dst_buf)));
	}
	test_copy_file(test_jpg, test_combine(changed, df_cs("echo.jpg"),
	                                      dd_slice_of(fixture_scratch->echo_buf, sizeof fixture_scratch->echo_buf)));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	make_search_index_collection(folder, &fixture_scratch->index);
	df_index_state_update_search_index(&fixture_scratch->index);

	const df_search_index* read = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, read != NULL, "the collection was read into a search index", __FILE__, __LINE__);
	df_expect_u64_eq(t, 1u, count_found(&fixture_scratch->index, df_cs("alpha")), "a file the index read is found",
	                 __FILE__, __LINE__);
	df_expect_u64_eq(t, 0u, count_found(&fixture_scratch->index, df_cs("bravo")), "a file not copied yet is not",
	                 __FILE__, __LINE__);

	test_copy_file(test_jpg, test_combine(changed, df_cs("bravo.jpg"),
	                                      dd_slice_of(fixture_scratch->bravo_buf, sizeof fixture_scratch->bravo_buf)));
	const df_validate_folder_result v = df_index_state_validate_folder(&fixture_scratch->index, changed, true,
	                                                                   sys_utc_now());
	if (v.folder != NULL)
	{
		df_index_folder_release(v.folder);
	}
	df_index_state_update_search_index(&fixture_scratch->index);

	const uint64_t answers_before = df_query_perf()->index_answers;
	const df_search_index* after = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, after == read, "so small a change is not worth reading the collection again", __FILE__,
	                  __LINE__);
	if (after != NULL)
	{
		df_search_index_release(after);
	}
	if (read != NULL)
	{
		df_search_index_release(read);
	}

	df_expect_u64_eq(t, 1u, count_found(&fixture_scratch->index, df_cs("bravo")),
	                 "a file added since is found in its changed folder", __FILE__, __LINE__);
	df_expect_u64_eq(t, 1u, count_found(&fixture_scratch->index, df_cs("echo")), "and the file already there still is",
	                 __FILE__, __LINE__);
	df_expect_u64_eq(t, 1u, count_found(&fixture_scratch->index, df_cs("alpha")),
	                 "as is one in a folder that did not change", __FILE__, __LINE__);
	df_expect_u64_eq(t, 5u, count_found(&fixture_scratch->index, df_cs("@photo")), "a changed folder is counted once",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_query_perf()->index_answers > answers_before, "the search index answered", __FILE__,
	                  __LINE__);

	df_search_init(&fixture_scratch->search);
	(void)df_search_parse(df_cs("@photo"), &fixture_scratch->search);
	df_array scanned;
	df_array_init(&scanned, 1);
	df_array indexed;
	df_array_init(&indexed, 1);
	describe_query_items(&fixture_scratch->index, &fixture_scratch->search, DF_SEARCH_EXECUTION_SCAN, &scanned);
	describe_query_items(&fixture_scratch->index, &fixture_scratch->search, DF_SEARCH_EXECUTION_AUTOMATIC, &indexed);
	df_expect_text_eq(t, dd_string_make(scanned.p, scanned.count), dd_string_make(indexed.p, indexed.count),
	                  "what a changed folder holds is found as a scan finds it", __FILE__, __LINE__);

	df_array_free(&indexed);
	df_array_free(&scanned);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// The tolerance for change grows with the collection, and in a small one can pass the point where most
// of it has changed. A snapshot no search would use is read again however few items changed, or the
// counts the sidebar and the address box take from it would be gone until the next restart.
static void should_read_the_search_index_again_once_no_search_would_use_it(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t alpha_buf[DF_PATH_CAP];
		uint8_t bravo_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("search-index-reread"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, test_combine(folder, df_cs("alpha.jpg"),
	                                      dd_slice_of(fixture_scratch->alpha_buf, sizeof fixture_scratch->alpha_buf)));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	make_search_index_collection(folder, &fixture_scratch->index);
	df_index_state_update_search_index(&fixture_scratch->index);

	const df_search_index* read = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, read != NULL, "the collection was read into a search index", __FILE__, __LINE__);

	test_copy_file(test_jpg, test_combine(folder, df_cs("bravo.jpg"),
	                                      dd_slice_of(fixture_scratch->bravo_buf, sizeof fixture_scratch->bravo_buf)));
	const df_validate_folder_result v = df_index_state_validate_folder(&fixture_scratch->index, folder, true,
	                                                                   sys_utc_now());
	if (v.folder != NULL)
	{
		df_index_folder_release(v.folder);
	}

	df_search_counter counter1;
	df_search_counter_init(&counter1, &fixture_scratch->index);
	df_expect_bool_eq(t, false, df_search_counter_is_indexed(&counter1),
	                  "no search uses a snapshot of a collection that mostly changed", __FILE__, __LINE__);
	df_search_counter_free(&counter1);

	df_index_state_update_search_index(&fixture_scratch->index);
	const df_search_index* reread = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, reread != read, "so the collection is read again, though only one item changed",
	                  __FILE__, __LINE__);
	if (reread != NULL)
	{
		df_search_index_release(reread);
	}
	if (read != NULL)
	{
		df_search_index_release(read);
	}

	df_search_counter counter2;
	df_search_counter_init(&counter2, &fixture_scratch->index);
	df_expect_bool_eq(t, true, df_search_counter_is_indexed(&counter2),
	                  "and searches are answered from the index again", __FILE__, __LINE__);
	df_search_counter_free(&counter2);
	df_expect_u64_eq(t, 2u, count_found(&fixture_scratch->index, df_cs("@photo")), "with what the collection holds now",
	                 __FILE__, __LINE__);

	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Recording a checksum, a picture hash or a duplicate set changes what is derived from an item's bytes,
// which the search index reads live, so the startup pass that finds every set leaves the collection's
// read current; the folders it touched were being read again after every pass. A change to what an item
// is still makes its folder one the index cannot answer for.
static void should_keep_the_search_index_current_through_derived_changes(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t first_buf[DF_PATH_CAP];
		uint8_t second_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string folder = df_test_temps_next_folder(df_cs("search-index-derived"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	const dd_string first = test_combine(folder, df_cs("first.jpg"),
	                                     dd_slice_of(fixture_scratch->first_buf, sizeof fixture_scratch->first_buf));
	const dd_string second = test_combine(folder, df_cs("second.jpg"),
	                                      dd_slice_of(fixture_scratch->second_buf, sizeof fixture_scratch->second_buf));
	test_copy_file(test_jpg, first);
	test_copy_file(test_jpg, second);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	make_search_index_collection(folder, &fixture_scratch->index);
	df_index_state_update_search_index(&fixture_scratch->index);

	df_search_counter c1;
	df_search_counter_init(&c1, &fixture_scratch->index);
	df_expect_bool_eq(t, true, df_search_counter_is_indexed(&c1), "the collection was read into a search index",
	                  __FILE__, __LINE__);
	df_search_counter_free(&c1);

	df_index_file f1;
	(void)df_index_state_find_item(&fixture_scratch->index, first, &f1);
	df_expect_u32_eq(t, 0u, f1.duplicates.group, "and its copies are not a set yet", __FILE__, __LINE__);

	df_index_state_update_predictions(&fixture_scratch->index);
	(void)df_index_state_find_item(&fixture_scratch->index, first, &f1);
	df_expect_bool_eq(t, true, f1.duplicates.group != 0, "the copies form a set", __FILE__, __LINE__);

	df_search_counter c2;
	df_search_counter_init(&c2, &fixture_scratch->index);
	df_expect_bool_eq(t, true, df_search_counter_is_indexed(&c2), "finding the set leaves the read current", __FILE__,
	                  __LINE__);
	df_search_counter_free(&c2);
	df_expect_u64_eq(t, 2u, count_found(&fixture_scratch->index, df_cs("@duplicates")),
	                 "and the set is found through it", __FILE__, __LINE__);

	df_index_state_save_crc(&fixture_scratch->index, first, df_index_file_revision_of(&f1), 0x1234u);
	const df_phash_rotations declined = {{DF_PHASH_DECLINED, 0, 0, 0}};
	df_index_state_save_phash(&fixture_scratch->index, first, df_index_file_revision_of(&f1), declined, true);
	while (df_async_run_next(DF_QUEUE_WORK))
	{
	}
	(void)df_index_state_find_item(&fixture_scratch->index, first, &f1);
	df_expect_u32_eq(t, 0x1234u, f1.crc32c, "the checksum is recorded", __FILE__, __LINE__);

	df_search_counter c3;
	df_search_counter_init(&c3, &fixture_scratch->index);
	df_expect_bool_eq(t, true, df_search_counter_is_indexed(&c3), "so does recording a checksum or a picture hash",
	                  __FILE__, __LINE__);
	df_search_counter_free(&c3);

	df_index_state_save_media_position(&fixture_scratch->index, first, 12.5);
	df_search_counter c4;
	df_search_counter_init(&c4, &fixture_scratch->index);
	df_expect_bool_eq(t, false, df_search_counter_is_indexed(&c4), "a change to an item's metadata does not", __FILE__,
	                  __LINE__);
	df_search_counter_free(&c4);

	(void)df_async_drain(1024);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	df_async_set_mode(DF_ASYNC_INLINE);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Indexing changes folders faster than a snapshot could follow and needs the CPU a build would take, so
// nothing is read while it runs; searches scan meanwhile, as they always have.
static void should_not_read_the_search_index_while_indexing(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t alpha_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("search-index-indexing"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, test_combine(folder, df_cs("alpha.jpg"),
	                                      dd_slice_of(fixture_scratch->alpha_buf, sizeof fixture_scratch->alpha_buf)));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	make_search_index_collection(folder, &fixture_scratch->index);

	sys_atomic_store_u32(&fixture_scratch->index.indexing, 1);
	df_index_state_update_search_index(&fixture_scratch->index);
	const df_search_index* while_indexing = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, while_indexing == NULL, "nothing is read while indexing runs", __FILE__, __LINE__);
	df_expect_u64_eq(t, 1u, count_found(&fixture_scratch->index, df_cs("alpha")), "searches scan meanwhile", __FILE__,
	                 __LINE__);

	sys_atomic_store_u32(&fixture_scratch->index.indexing, 0);
	df_index_state_update_search_index(&fixture_scratch->index);
	const df_search_index* read = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, read != NULL, "the collection is read once indexing stops", __FILE__, __LINE__);

	df_index_state_update_search_index(&fixture_scratch->index);
	const df_search_index* same = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, same == read, "an unchanged collection is not read again", __FILE__, __LINE__);
	if (same != NULL)
	{
		df_search_index_release(same);
	}
	if (read != NULL)
	{
		df_search_index_release(read);
	}

	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Until the collection is read into a search index the sidebar counts from summaries, and while a read is
// too stale to use it counts by scanning, so every snapshot published asks it to count again and make
// each total what clicking its row finds. Only the counts: a snapshot changes no row, and rebuilding the
// rows would discard every text layout to publish numbers.
static void should_recount_the_sidebar_when_the_search_index_is_read(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t alpha_buf[DF_PATH_CAP];
		uint8_t bravo_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("search-index-recount"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, test_combine(folder, df_cs("alpha.jpg"),
	                                      dd_slice_of(fixture_scratch->alpha_buf, sizeof fixture_scratch->alpha_buf)));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	make_search_index_collection(folder, &fixture_scratch->index);
	const df_search_index* si0 = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, si0 == NULL, "the collection has not been read yet", __FILE__, __LINE__);

	df_view_test_clear_invalidated();
	df_index_state_update_search_index(&fixture_scratch->index);
	const df_search_index* si1 = df_index_state_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, si1 != NULL, "the collection was read into a search index", __FILE__, __LINE__);
	if (si1 != NULL)
	{
		df_search_index_release(si1);
	}
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_SIDEBAR_COUNTS),
	                  "the sidebar counts again from the search index", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_test_was_invalidated(DF_VIEW_INVALID_SIDEBAR), "its rows are not rebuilt",
	                  __FILE__, __LINE__);

	df_view_test_clear_invalidated();
	df_index_state_update_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, false, df_view_test_was_invalidated(DF_VIEW_INVALID_SIDEBAR_COUNTS),
	                  "an unchanged collection asks for nothing", __FILE__, __LINE__);

	// One item of two changed, so no search uses the read until the collection is read again.
	test_copy_file(test_jpg, test_combine(folder, df_cs("bravo.jpg"),
	                                      dd_slice_of(fixture_scratch->bravo_buf, sizeof fixture_scratch->bravo_buf)));
	const df_validate_folder_result v = df_index_state_validate_folder(&fixture_scratch->index, folder, true,
	                                                                   sys_utc_now());
	if (v.folder != NULL)
	{
		df_index_folder_release(v.folder);
	}
	df_view_test_clear_invalidated();
	df_index_state_update_search_index(&fixture_scratch->index);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_SIDEBAR_COUNTS),
	                  "a collection read again asks the sidebar to count again", __FILE__, __LINE__);

	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void collect_photo_paths_cb(void* ctx, df_array* items, bool complete)
{
	(void)complete;
	df_array* photos = (df_array*)ctx;
	for (size_t i = 0; i < items->count; ++i)
	{
		const df_query_item* item = (const df_query_item*)df_array_at(items, i);
		if (item->kind == DF_QUERY_ITEM_FILE)
		{
			*(dd_string*)df_array_push(photos) = item->path;
		}
	}
}

static void collect_found_keys_cb(void* ctx, df_array* items, bool complete)
{
	(void)complete;
	df_hash* found = (df_hash*)ctx;
	for (size_t i = 0; i < items->count; ++i)
	{
		const df_query_item* item = (const df_query_item*)df_array_at(items, i);
		if (item->kind == DF_QUERY_ITEM_FILE)
		{
			(void)df_hash_put(found, df_item_key(item->path), 1);
		}
	}
}

// The sidebar and the address box count many searches at once through one counter, which must count
// what count_matches counts, never scan a tree to predict, and say how many of a current result set
// each search keeps.
static void should_count_searches_with_a_search_counter(dd_test* t)
{
	struct
	{
		df_search indexed_search;
		uint8_t src_buf[DF_PATH_CAP];
		df_search tree;
		df_search repeated_search;
		df_search photo_search;
		df_search kept_search;
		df_search folder_search;
		df_search folder_and_term;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);
	df_test_shared_context* stc = df_test_shared_context_get(t);
	df_index_state* index = &stc->test_index;

	df_search_counter counter;
	df_search_counter_init(&counter, index);
	df_expect_bool_eq(t, true, df_search_counter_is_indexed(&counter), "the counter answers from the search index",
	                  __FILE__, __LINE__);

	const char* const q1[] = {"@photo", "key1", "#key1", "dog or cat", "-@video", "2012-09-14", "rating:-1"};
	for (size_t i = 0; i < sizeof q1 / sizeof q1[0]; ++i)
	{
		df_search_init(&fixture_scratch->indexed_search);
		(void)df_search_parse(df_cs(q1[i]), &fixture_scratch->indexed_search);
		const df_file_group_histogram expected = df_index_state_count_matches(index, &fixture_scratch->indexed_search,
		                                                                      &df_test_cancel, df_test_cancel_gen,
		                                                                      DF_SEARCH_EXECUTION_SCAN);
		const df_file_group_histogram got = df_search_counter_count(&counter, &fixture_scratch->indexed_search,
		                                                            &df_test_cancel, df_test_cancel_gen);
		df_expect_bool_eq(t, true, df_file_group_histogram_eq(&got, &expected), q1[i], __FILE__, __LINE__);

		uint64_t items = 0;
		const bool ok = df_search_counter_try_count_items(&counter, &fixture_scratch->indexed_search, &df_test_cancel,
		                                                  df_test_cancel_gen, &items);
		df_expect_bool_eq(t, true, ok, q1[i], __FILE__, __LINE__);
		df_expect_u64_eq(t, df_file_group_histogram_total_items(&expected).count, items, q1[i], __FILE__, __LINE__);
	}

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	df_search_init(&fixture_scratch->tree);
	const df_item_selector tree_sel = df_item_selector_make(src_folder, true, df_string_empty());
	(void)df_search_add_selector(&fixture_scratch->tree, &tree_sel);
	uint64_t tree_count = 0;
	df_expect_bool_eq(t, false,
	                  df_search_counter_try_count_items(&counter, &fixture_scratch->tree, &df_test_cancel,
	                                                    df_test_cancel_gen, &tree_count),
	                  "a tree is never scanned to predict", __FILE__, __LINE__);

	// One counter answers its searches through one evaluator, which keeps what they share - a term's
	// documents, the documents through a presence requirement - so a search must count what a scan counts
	// whatever was asked before it. The second pass answers from what the first kept.
	const char* const q2[] = {"@duplicates", "@photo",      "@video",       "test",
	                          "**test**",    "-test",       "dog",          "dog cat",
	                          "-dog",        "dog or cat",  "Tag:dog",      "#dog",
	                          "rating:5",    "-rating:5",   "label:select", "rating:5 label:select",
	                          "2012",        "-2012",       "dec-25",       "Created:2012-09-14",
	                          "with:tag",    "without:tag", "@photo dog"};
	for (int32_t pass = 0; pass < 2; ++pass)
	{
		for (size_t i = 0; i < sizeof q2 / sizeof q2[0]; ++i)
		{
			df_search_init(&fixture_scratch->repeated_search);
			(void)df_search_parse(df_cs(q2[i]), &fixture_scratch->repeated_search);
			const df_file_group_histogram expected = df_index_state_count_matches(index,
			                                                                      &fixture_scratch->repeated_search,
			                                                                      &df_test_cancel, df_test_cancel_gen,
			                                                                      DF_SEARCH_EXECUTION_SCAN);
			const df_file_group_histogram got = df_search_counter_count(&counter, &fixture_scratch->repeated_search,
			                                                            &df_test_cancel, df_test_cancel_gen);
			df_expect_bool_eq(t, true, df_file_group_histogram_eq(&got, &expected), q2[i], __FILE__, __LINE__);
		}
	}

	df_array photos;
	df_array_init(&photos, sizeof(dd_string));
	df_search_init(&fixture_scratch->photo_search);
	(void)df_search_parse(df_cs("@photo"), &fixture_scratch->photo_search);
	df_index_state_query_items(index, &fixture_scratch->photo_search, collect_photo_paths_cb, &photos, &df_test_cancel,
	                           df_test_cancel_gen, DF_SEARCH_EXECUTION_AUTOMATIC);

	df_search_kept_items kept = df_search_counter_make_kept_items(&counter, (dd_view_string){(const dd_string*)photos.p,
	                                                                                         photos.count});

	const char* const q3[] = {"key1", "dog", "@video", "-dog", "@photo"};
	for (size_t i = 0; i < sizeof q3 / sizeof q3[0]; ++i)
	{
		df_search_init(&fixture_scratch->kept_search);
		(void)df_search_parse(df_cs(q3[i]), &fixture_scratch->kept_search);

		df_hash found;
		df_hash_init(&found);
		df_index_state_query_items(index, &fixture_scratch->kept_search, collect_found_keys_cb, &found, &df_test_cancel,
		                           df_test_cancel_gen, DF_SEARCH_EXECUTION_SCAN);
		uint64_t expected_kept = 0;
		for (size_t pi = 0; pi < photos.count; ++pi)
		{
			const dd_string p = *(const dd_string*)df_array_at(&photos, pi);
			if (df_hash_get(&found, df_item_key(p), NULL))
			{
				expected_kept += 1;
			}
		}
		df_hash_free(&found);

		uint64_t got_kept = UINT64_MAX;
		const bool ok = df_search_counter_count_kept(&counter, &fixture_scratch->kept_search, &kept, &df_test_cancel,
		                                             df_test_cancel_gen, &got_kept);
		df_expect_bool_eq(t, true, ok, q3[i], __FILE__, __LINE__);
		df_expect_u64_eq(t, expected_kept, got_kept, q3[i], __FILE__, __LINE__);
	}

	// Only walking a folder, reading what of it has not been read, could say what a folder search keeps
	// or how many of a folder's items a term finds, so neither is answered while counting.
	df_search_init(&fixture_scratch->folder_search);
	const df_item_selector folder_sel = df_item_selector_make(src_folder, false, df_string_empty());
	(void)df_search_add_selector(&fixture_scratch->folder_search, &folder_sel);
	uint64_t dummy = 0;
	df_expect_bool_eq(t, false,
	                  df_search_counter_count_kept(&counter, &fixture_scratch->folder_search, &kept, &df_test_cancel,
	                                               df_test_cancel_gen, &dummy),
	                  "a folder search has no kept count", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_search_counter_try_count_items(&counter, &fixture_scratch->folder_search, &df_test_cancel,
	                                                    df_test_cancel_gen, &dummy),
	                  "a folder is predicted from the index", __FILE__, __LINE__);

	fixture_scratch->folder_and_term = fixture_scratch->folder_search;
	(void)df_search_add_prop_text(&fixture_scratch->folder_and_term, DF_PROP_TAG, df_cs("dog"));
	df_expect_bool_eq(t, false,
	                  df_search_counter_try_count_items(&counter, &fixture_scratch->folder_and_term, &df_test_cancel,
	                                                    df_test_cancel_gen, &dummy),
	                  "a folder and a term is not, for it would read the folder's unread files", __FILE__, __LINE__);

	df_search_kept_items_free(&kept);
	df_array_free(&photos);
	df_search_counter_free(&counter);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_materialize_detached_query_item(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_INLINE);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_index_file file;
	memset(&file, 0, sizeof file);
	file.name = df_interned_of(df_cs("detached.jpg"));
	file.ft = df_files_file_type_from_name(df_interned_text(file.name));
	file.size = 1234;
	file.has_metadata = true;
	file.metadata.title = df_interned_of(df_cs("Detached snapshot"));
	file.metadata.width = 4032;
	file.metadata.height = 3024;

	const dd_string path = df_intern(df_cs("c:\\detached.jpg"));
	df_array query_items;
	df_array_init(&query_items, sizeof(df_query_item));
	df_query_item* qi = (df_query_item*)df_array_push(&query_items);
	memset(qi, 0, sizeof *qi);
	qi->kind = DF_QUERY_ITEM_FILE;
	qi->path = path;
	qi->file = file;

	df_item_set items;
	df_item_set_init(&items);
	(void)df_index_state_materialize_query_items(&index, &query_items, NULL, &items);

	df_expect_size_eq(t, 1u, df_item_set_count(&items), "detached query result materialized without an index lookup",
	                  __FILE__, __LINE__);
	if (df_item_set_count(&items) > 0)
	{
		const df_item* item = df_item_set_at(&items, 0);
		df_expect_text_ieq(t, df_cs("Detached snapshot"), df_item_title(item), "detached metadata snapshot retained",
		                   __FILE__, __LINE__);
		df_expect_i64_eq(t, 1234, (int64_t)item->size, "detached file facts retained", __FILE__, __LINE__);
		df_expect_i64_eq(t, 4032, item->layout_width, "a new listing uses the indexed width before thumbnail loading",
		                 __FILE__, __LINE__);
		df_expect_i64_eq(t, 3024, item->layout_height, "a new listing uses the indexed height before thumbnail loading",
		                 __FILE__, __LINE__);
	}

	df_item_set_free(&items);
	df_query_item_array_free(&query_items);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
}

// Bug: a query's new records were zeroed rather than given a new record's defaults, so their thumbnails were never
// asked of the database, their presence read as a real answer, a file without a type had none, and a read-only
// folder was not marked read-only.
static void should_give_materialized_items_new_record_defaults(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_INLINE);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_array query_items;
	df_array_init(&query_items, sizeof(df_query_item));
	df_index_folder* folder = df_index_folder_make(0, 0);
	df_query_item* qi = folder != NULL ? (df_query_item*)df_array_push(&query_items) : NULL;
	if (qi == NULL)
	{
		df_expect_bool_eq(t, true, false, "test setup allocates", __FILE__, __LINE__);
		df_index_folder_release(folder);
		df_query_item_array_free(&query_items);
		df_index_state_free(&index);
		df_location_cache_free(&locations);
		return;
	}
	memset(qi, 0, sizeof *qi);
	qi->kind = DF_QUERY_ITEM_FILE;
	qi->path = df_intern(df_cs("c:\\untyped.jpg"));
	qi->file.name = df_interned_of(df_cs("untyped.jpg"));
	qi->file.size = 10;
	qi->file.duplicates.count = 3;

	folder->path = df_intern(df_cs("c:\\locked"));
	folder->name = df_intern(df_cs("locked"));
	folder->is_read_only = true;
	df_query_item* fqi = (df_query_item*)df_array_push(&query_items);
	if (fqi == NULL)
	{
		df_expect_bool_eq(t, true, false, "test setup allocates", __FILE__, __LINE__);
		df_index_folder_release(folder);
		df_query_item_array_free(&query_items);
		df_index_state_free(&index);
		df_location_cache_free(&locations);
		return;
	}
	memset(fqi, 0, sizeof *fqi);
	fqi->kind = DF_QUERY_ITEM_FOLDER;
	fqi->folder_path = folder->path;
	fqi->folder = folder;

	df_item_set items;
	df_item_set_init(&items);
	(void)df_index_state_materialize_query_items(&index, &query_items, NULL, &items);

	df_expect_size_eq(t, 2u, df_item_set_count(&items), "both query results materialized", __FILE__, __LINE__);
	const df_item* file_item = NULL;
	const df_item* folder_item = NULL;
	for (size_t i = 0; i < df_item_set_count(&items); ++i)
	{
		const df_item* it = df_item_set_at(&items, i);
		if (df_item_is_folder(it))
		{
			folder_item = it;
		}
		else
		{
			file_item = it;
		}
	}
	df_expect_bool_eq(t, true, file_item != NULL && folder_item != NULL, "a file and a folder materialized", __FILE__,
	                  __LINE__);
	if (file_item != NULL && folder_item != NULL)
	{
		df_expect_bool_eq(t, true, (file_item->thumbnail_state & DF_THUMBNAIL_DB_QUERY_PENDING) != 0,
		                  "a new file record asks the database for its thumbnail first", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_UNKNOWN, (int32_t)file_item->presence,
		                 "a new file record's presence is unknown until the presence pass answers", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, file_item->ft != NULL, "a file the index has not typed is typed by its name",
		                  __FILE__, __LINE__);
		df_expect_u64_eq(t, 3u, file_item->duplicates.count, "a new file record takes its duplicates from the index",
		                 __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (folder_item->flags & DF_ITEM_READ_ONLY) != 0,
		                  "a read-only folder's record is read-only", __FILE__, __LINE__);
		df_expect_i32_eq(t, (int32_t)DF_ITEM_PRESENCE_UNKNOWN, (int32_t)folder_item->presence,
		                 "a new folder record's presence is unknown", __FILE__, __LINE__);
	}

	df_item_set_free(&items);
	df_query_item_array_free(&query_items);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
}

static void should_batch_thumbnail_publication(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_index_folder* f1 = df_index_folder_make(1, 0);
	f1->path = df_intern(df_cs("c:\\"));
	f1->name = df_intern(df_cs("c:"));
	df_index_folder_files_to_fill(f1)[0].name = df_interned_of(df_cs("first.jpg"));
	df_index_folder_files_to_fill(f1)[0].ft = df_files_file_type_from_name(df_cs("first.jpg"));
	df_item first;
	df_item_init_file(&first, f1, &f1->files[0]);

	df_index_folder* f2 = df_index_folder_make(1, 0);
	f2->path = df_intern(df_cs("c:\\"));
	f2->name = df_intern(df_cs("c:"));
	df_index_folder_files_to_fill(f2)[0].name = df_interned_of(df_cs("second.jpg"));
	df_index_folder_files_to_fill(f2)[0].ft = df_files_file_type_from_name(df_cs("second.jpg"));
	df_item second;
	df_item_init_file(&second, f2, &f2->files[0]);

	const int64_t timestamp = test_make_date(2026, 7, 28, 0, 0, 0);
	df_array results;
	df_array_init(&results, sizeof(df_thumbnail_result));
	df_thumbnail_result* r1 = (df_thumbnail_result*)df_array_push(&results);
	memset(r1, 0, sizeof *r1);
	r1->item_key = first.key;
	r1->path = df_intern(df_cs("c:\\first.jpg"));
	r1->last_indexed = timestamp;
	df_thumbnail_result* r2 = (df_thumbnail_result*)df_array_push(&results);
	memset(r2, 0, sizeof *r2);
	r2->item_key = second.key;
	r2->path = df_intern(df_cs("c:\\second.jpg"));
	r2->last_indexed = timestamp;

	df_item* live_pair[2] = {&first, &second};
	df_items_set_live_for_test(live_pair, 2);
	df_view_test_clear_invalidated();
	df_index_state_publish_thumbnails(&index, &results, false);
	df_expect_size_eq(t, 1u, df_async_pending_ui_count(), "thumbnail result batch should queue one UI callback",
	                  __FILE__, __LINE__);
	(void)df_async_drain(1024);
	df_items_set_live_for_test(NULL, 0);

	df_expect_date_eq(t, timestamp, first.thumbnail_timestamp, "first batched thumbnail result applied", __FILE__,
	                  __LINE__);
	df_expect_date_eq(t, timestamp, second.thumbnail_timestamp, "second batched thumbnail result applied", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_VIEW_REDRAW),
	                  "thumbnail publication requests redraw", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_test_was_invalidated(DF_VIEW_INVALID_VIEW_LAYOUT),
	                  "unchanged thumbnail geometry does not request full layout", __FILE__, __LINE__);

	df_array_free(&results);
	df_index_folder_release(f1);
	df_index_folder_release(f2);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
}

typedef struct folder_visit_ctx
{
	df_array* visits;
} folder_visit_ctx;

static bool record_folder_visit_fn(void* raw, dd_string folder)
{
	folder_visit_ctx* c = (folder_visit_ctx*)raw;
	*(dd_string*)df_array_push(c->visits) = df_intern(folder);
	return true;
}

typedef struct wide_enum_ctx
{
	size_t budget;
	int32_t enumerations;
} wide_enum_ctx;

static dd_status wide_enum_fn(void* raw, dd_string folder, df_array* out_folders)
{
	wide_enum_ctx* c = (wide_enum_ctx*)raw;
	c->enumerations += 1;
	(void)df_array_reserve(out_folders, c->budget * 2);
	for (size_t i = 0; i < c->budget * 2; ++i)
	{
		char child[64];
		(void)snprintf(child, sizeof child, "child-%zu", i);
		uint8_t buf[DF_PATH_CAP];
		*(dd_string*)df_array_push(out_folders) = df_intern(
			test_combine(folder, df_cs(child), dd_slice_of(buf, sizeof buf)));
	}
	return DD_OK;
}

static dd_status deep_enum_fn(void* raw, dd_string folder, df_array* out_folders)
{
	(void)raw;
	uint8_t buf[DF_PATH_CAP];
	*(dd_string*)df_array_push(out_folders) = df_intern(
		test_combine(folder, df_cs("next"), dd_slice_of(buf, sizeof buf)));
	return DD_OK;
}

static void should_bound_folder_thumbnail_candidate_visits(dd_test* t)
{
	const size_t budget = df_database_test_folder_thumbnail_visit_budget();
	const dd_string root = df_cs("c:\\root");

	df_array wide_visits;
	df_array_init(&wide_visits, sizeof(dd_string));
	folder_visit_ctx wv_ctx = {&wide_visits};
	wide_enum_ctx we_ctx = {budget, 0};
	df_database_test_visit_folder_thumbnail_candidates(root, record_folder_visit_fn, &wv_ctx, wide_enum_fn, &we_ctx);
	df_expect_size_eq(t, budget, wide_visits.count, "wide folder traversal stops at the visit budget", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1, we_ctx.enumerations, "children after the budget are not enumerated", __FILE__, __LINE__);
	df_array_free(&wide_visits);

	df_array deep_visits;
	df_array_init(&deep_visits, sizeof(dd_string));
	folder_visit_ctx dv_ctx = {&deep_visits};
	df_database_test_visit_folder_thumbnail_candidates(root, record_folder_visit_fn, &dv_ctx, deep_enum_fn, NULL);
	df_expect_size_eq(t, budget, deep_visits.count, "deep folder traversal stops at the same visit budget", __FILE__,
	                  __LINE__);
	df_array_free(&deep_visits);
}

static void should_discard_stale_thumbnail_publications(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t image_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string image_path = test_combine(src_folder, df_cs("Test.jpg"),
	                                          dd_slice_of(fixture_scratch->image_buf,
	                                                      sizeof fixture_scratch->image_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_load_result loaded = df_files_load(&ff, image_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, !df_file_load_result_is_empty(&loaded), "thumbnail fixture loaded", __FILE__, __LINE__);
	const df_encoded_image* thumb = loaded.i;

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_folder* f = df_index_folder_make(1, 0);
	f->path = df_intern(df_cs("c:\\"));
	f->name = df_intern(df_cs("c:"));
	df_index_folder_files_to_fill(f)[0].name = df_interned_of(df_cs("stale-thumb.jpg"));
	df_index_folder_files_to_fill(f)[0].ft = df_files_file_type_from_name(df_cs("stale-thumb.jpg"));
	df_item item;
	df_item_init_file(&item, f, &f->files[0]);
	const dd_string ipath = df_intern(df_cs("c:\\stale-thumb.jpg"));

	df_item* live_p = &item;
	df_items_set_live_for_test(&live_p, 1);
	const uint64_t old_gen = df_item_begin_thumbnail_load(&item);
	const uint64_t new_gen = df_item_begin_thumbnail_load(&item);
	df_index_state_publish_thumbnail(&fixture_scratch->index, item.key, ipath, thumb, NULL,
	                                 test_make_date(2026, 8, 1, 0, 0, 0), old_gen, true, true, NULL);
	df_index_state_publish_thumbnail_failure(&fixture_scratch->index, item.key, ipath, old_gen);
	(void)df_async_drain(1024);

	df_expect_bool_eq(t, false, (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0,
	                  "obsolete local thumbnail result is rejected", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_LOAD_FAILED) != 0,
	                  "obsolete local failure is rejected", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (item.thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "obsolete completion does not clear the newer claim", __FILE__, __LINE__);

	df_index_state_publish_thumbnail(&fixture_scratch->index, item.key, ipath, thumb, NULL,
	                                 test_make_date(2026, 8, 2, 0, 0, 0), new_gen, true, true, NULL);
	(void)df_async_drain(1024);

	df_expect_bool_eq(t, true, (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0, "current local thumbnail result is accepted",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "current local result releases its loading claim", __FILE__, __LINE__);

	const uint64_t db_gen = df_item_begin_db_thumbnail_query(&item);
	df_item_set_thumbnail(&item, thumb, NULL, test_make_date(2026, 8, 3, 0, 0, 0));

	df_array results;
	df_array_init(&results, sizeof(df_thumbnail_result));
	df_thumbnail_result* r = (df_thumbnail_result*)df_array_push(&results);
	memset(r, 0, sizeof *r);
	r->item_key = item.key;
	r->path = ipath;
	r->thumb = df_encoded_image_retain(thumb);
	r->last_indexed = test_make_date(2026, 8, 4, 0, 0, 0);
	r->generation = db_gen;
	df_index_state_publish_thumbnails(&fixture_scratch->index, &results, false);
	(void)df_async_drain(1024);
	df_items_set_live_for_test(NULL, 0);

	df_expect_date_eq(t, test_make_date(2026, 8, 3, 0, 0, 0), item.thumbnail_timestamp,
	                  "obsolete database thumbnail does not overwrite newer pixels", __FILE__, __LINE__);

	df_items_set_live_for_test(&live_p, 1);
	const uint64_t failed_gen = df_item_begin_thumbnail_load(&item);
	df_view_test_clear_invalidated();
	df_index_state_publish_thumbnail_failure(&fixture_scratch->index, item.key, ipath, failed_gen);
	(void)df_async_drain(1024);
	df_items_set_live_for_test(NULL, 0);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_VIEW_REDRAW),
	                  "a failed thumbnail redraws its tile", __FILE__, __LINE__);

	df_array_free(&results);
	df_item_clear_thumb_cache_for_tests();
	df_index_folder_release(f);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_build_thumbnail_requests_with_currency(dd_test* t)
{
	df_index_folder* f = df_index_folder_make(1, 0);
	f->path = df_intern(df_cs("c:\\folder"));
	f->name = df_intern(df_cs("folder"));
	df_index_folder_files_to_fill(f)[0].name = df_interned_of(df_cs("request.jpg"));
	df_index_folder_files_to_fill(f)[0].ft = df_files_file_type_from_name(df_cs("request.jpg"));
	df_item file;
	df_item_init_file(&file, f, &f->files[0]);
	const uint64_t file_gen = df_item_begin_db_thumbnail_query(&file);

	// Mirrors the Items view database-thumbnail request construction. Before this regression was
	// fixed, the added generation field shifted the positional aggregate arguments so folders were
	// sent down the file branch and files lost their request currency.
	const df_thumbnail_request file_req = df_database_make_thumbnail_request(&file, file_gen);
	df_expect_u64_eq(t, file_gen, file_req.generation, "file db thumbnail request keeps currency", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, file_req.is_folder, "file db thumbnail request keeps the file/folder kind", __FILE__,
	                  __LINE__);

	df_item folder;
	df_item_init_folder(&folder, f);
	const uint64_t folder_gen = df_item_begin_db_thumbnail_query(&folder);
	const df_thumbnail_request folder_req = df_database_make_thumbnail_request(&folder, folder_gen);
	df_expect_u64_eq(t, folder_gen, folder_req.generation, "folder db thumbnail request keeps currency", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, folder_req.is_folder, "folder db thumbnail request keeps the file/folder kind", __FILE__,
	                  __LINE__);

	df_index_folder_release(f);
}

static void should_release_thumbnail_loading_after_non_owner_install(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t image_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_DEFERRED);

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string image_path = test_combine(src_folder, df_cs("Test.jpg"),
	                                          dd_slice_of(fixture_scratch->image_buf,
	                                                      sizeof fixture_scratch->image_buf));

	df_files ff;
	(void)df_files_init(&ff);
	df_file_load_result loaded = df_files_load(&ff, image_path, false, DF_DECODE_INTENT_DISPLAY);
	df_expect_bool_eq(t, true, !df_file_load_result_is_empty(&loaded), "thumbnail fixture loaded", __FILE__, __LINE__);
	const df_encoded_image* thumb = loaded.i;

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_folder* f = df_index_folder_make(1, 0);
	f->path = df_intern(df_cs("c:\\"));
	f->name = df_intern(df_cs("c:"));
	df_index_folder_files_to_fill(f)[0].name = df_interned_of(df_cs("loading-owner.jpg"));
	df_index_folder_files_to_fill(f)[0].ft = df_files_file_type_from_name(df_cs("loading-owner.jpg"));
	df_item item;
	df_item_init_file(&item, f, &f->files[0]);

	df_item* live_p = &item;
	df_items_set_live_for_test(&live_p, 1);
	const uint64_t owner_gen = df_item_begin_thumbnail_load(&item);
	df_item_set_thumbnail(&item, thumb, NULL, test_make_date(2026, 9, 1, 0, 0, 0));
	df_index_state_publish_thumbnail(&fixture_scratch->index, item.key, df_intern(df_cs("c:\\loading-owner.jpg")),
	                                 thumb, NULL, test_make_date(2026, 9, 2, 0, 0, 0), owner_gen, true, true, NULL);
	(void)df_async_drain(1024);
	df_items_set_live_for_test(NULL, 0);

	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "the owner completion releases loading even after a non-owner thumbnail install", __FILE__,
	                  __LINE__);
	df_expect_date_eq(t, test_make_date(2026, 9, 1, 0, 0, 0), item.thumbnail_timestamp,
	                  "obsolete owner pixels are not installed after a newer non-owner thumbnail", __FILE__, __LINE__);

	df_item_clear_thumb_cache_for_tests();
	df_index_folder_release(f);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	df_file_load_result_free(&loaded);
	df_files_free(&ff);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_keep_folder_presence_summary_add_only(dd_test* t)
{
	df_index_folder* folder = df_index_folder_make(1, 0);
	df_index_file* file = df_index_folder_files_to_fill(folder);
	file->name = df_interned_of(df_cs("presence.jpg"));
	file->ft = df_files_file_type_from_name(df_interned_text(file->name));
	df_search_presence_mask previous = DF_PRESENCE_TAG;
	folder->search_presence_summary = previous;
	df_index_folder_recompute_presence_summary(folder);
	folder->search_presence_summary |= previous;

	df_expect_bool_eq(t, true, (folder->search_presence_summary & previous) == previous,
	                  "folder search-presence summary keeps previously added bits", __FILE__, __LINE__);
	df_index_folder_release(folder);
}

static void should_skip_unneeded_thumbnail_staging(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_index_folder* f = df_index_folder_make(1, 0);
	f->path = df_intern(df_cs("c:\\"));
	f->name = df_intern(df_cs("c:"));
	df_index_folder_files_to_fill(f)[0].name = df_interned_of(df_cs("staging.jpg"));
	df_index_folder_files_to_fill(f)[0].ft = df_files_file_type_from_name(df_cs("staging.jpg"));
	df_item item;
	df_item_init_file(&item, f, &f->files[0]);

	df_item_stage_thumbnail_surface(&item, false);
	df_expect_size_eq(t, 0u, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE), "missing thumbnail should not queue a decode",
	                  __FILE__, __LINE__);
	df_index_folder_release(f);
}

static void should_reuse_cached_thumbnail_surface(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_item item = test_load_item(&fixture_scratch->index, file_path, true);
	df_expect_bool_eq(t, true, (item.thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
	                  "scan fixture populated the thumbnail surface cache", __FILE__, __LINE__);

	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_item_stage_thumbnail_surface(&item, false);
	df_expect_size_eq(t, 0u, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE),
	                  "cached thumbnail surface should not be staged again", __FILE__, __LINE__);

	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	df_async_set_mode(DF_ASYNC_INLINE);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Values read from a name are derived on every load, so the index stores only those the file holds. A number with
// no total - track 3, episode 5 - is still a number, and is stored.
static void should_store_only_values_a_file_holds(dd_test* t)
{
	df_item_metadata md;
	memset(&md, 0, sizeof md);
	md.title = df_interned_of(df_cs("From the name"));
	df_test_set_detail(&md, show, df_interned_of(df_cs("Show")));
	md.year = 2021;
	df_test_set_detail(&md, season, 2);
	df_test_set_detail(&md, episode, (df_xy16){5, 0});
	md.from_name = DF_FROM_NAME_TITLE | DF_FROM_NAME_YEAR | DF_FROM_NAME_EPISODE;
	df_test_set_detail(&md, track, (df_xy16){3, 0});
	df_date_pack_add(&md.dates, DF_DATE_SOURCE_FILE_NAME, test_make_date(2021, 1, 1, 0, 0, 0), DF_DATE_PACK_NO_OFFSET);
	df_date_pack_add_utc(&md.dates, DF_DATE_SOURCE_CONTAINER_CREATED, test_make_date(2023, 4, 5, 6, 0, 0));

	df_metadata_packer packer;
	(void)df_metadata_packer_init(&packer);
	(void)df_metadata_packer_pack(&packer, &md);
	df_item_metadata unpacked;
	memset(&unpacked, 0, sizeof unpacked);
	df_metadata_unpacker unpacker;
	df_metadata_unpacker_init(&unpacker, df_metadata_packer_cdata(&packer));
	df_metadata_unpacker_unpack(&unpacker, &unpacked);
	df_metadata_packer_free(&packer);

	df_expect_bool_eq(t, true, df_interned_text(unpacked.title).len == 0, "a title read from the name is not stored",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)unpacked.year, "nor a year", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_item_details_of(&unpacked)->episode.x == 0 && df_item_details_of(&unpacked)->episode.y == 0,
	                  "nor an episode", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Show"), df_interned_text(df_item_details_of(&unpacked)->show),
	                   "the file's own show is stored", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, (int32_t)df_item_details_of(&unpacked)->season, "and its season", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, (int32_t)df_item_details_of(&unpacked)->track.x, "a track with no total is stored", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, df_date_pack_has_source(&unpacked.dates, DF_DATE_SOURCE_FILE_NAME),
	                  "a date read from the name is not", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_date_pack_has_source(&unpacked.dates, DF_DATE_SOURCE_CONTAINER_CREATED),
	                  "the file's own dates are", __FILE__, __LINE__);

	// A season past 255 takes two bytes; one that fits keeps the single byte every older build reads.
	df_item_metadata wide;
	memset(&wide, 0, sizeof wide);
	df_test_set_detail(&wide, season, 2023);
	df_test_set_detail(&wide, episode, (df_xy16){1001, 0});
	df_metadata_packer wide_packer;
	(void)df_metadata_packer_init(&wide_packer);
	(void)df_metadata_packer_pack(&wide_packer, &wide);
	df_item_metadata wide_unpacked;
	memset(&wide_unpacked, 0, sizeof wide_unpacked);
	df_metadata_unpacker wide_reader;
	df_metadata_unpacker_init(&wide_reader, df_metadata_packer_cdata(&wide_packer));
	df_metadata_unpacker_unpack(&wide_reader, &wide_unpacked);
	df_metadata_packer_free(&wide_packer);
	df_expect_i32_eq(t, 2023, (int32_t)df_item_details_of(&wide_unpacked)->season, "a wide season round trips",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 1001, (int32_t)df_item_details_of(&wide_unpacked)->episode.x, "an episode past 255 round trips",
	                 __FILE__, __LINE__);

	df_metadata_packer one_byte;
	(void)df_metadata_packer_init(&one_byte);
	(void)df_metadata_packer_write_u8(&one_byte, (uint16_t)DF_PROP_SEASON, 7);
	df_item_metadata from_one_byte;
	memset(&from_one_byte, 0, sizeof from_one_byte);
	df_metadata_unpacker one_byte_reader;
	df_metadata_unpacker_init(&one_byte_reader, df_metadata_packer_cdata(&one_byte));
	df_metadata_unpacker_unpack(&one_byte_reader, &from_one_byte);
	df_metadata_packer_free(&one_byte);
	df_expect_i32_eq(t, 7, (int32_t)df_item_details_of(&from_one_byte)->season,
	                 "a season stored in one byte still reads", __FILE__, __LINE__);
}

// A row's name is read as it loads, so a junk container title gives way to the name and a release is a film; and
// when its folder is set to hold the user's own recordings, the loaded item is read again with no rescan.
static void should_derive_names_as_rows_load(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string root = df_test_temps_next_folder(df_cs("names-on-load"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const dd_string name = df_cs("Dont.Look.Up.2021.1080p.NF.WEBRip.x264-GalaxyRG.mp4");

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_db_item film;
	memset(&film, 0, sizeof film);
	film.path = df_intern(name);
	film.has_metadata = true;
	film.metadata.file_name = df_interned_of(film.path);
	film.metadata.title = df_interned_of(df_cs("GalaxyRG - Dont.Look.Up.2021.1080p.NF.WEBRip.x264-GalaxyRG"));
	df_date_pack_add_utc(&film.metadata.dates, DF_DATE_SOURCE_FILE_CREATED, test_make_date(2023, 5, 1, 10, 0, 0));
	film.metadata_scanned = sys_utc_now();
	df_index_state_merge_folder(&fixture_scratch->index, root, (df_db_item_view){&film, 1});

	const dd_string path = test_combine(root, name,
	                                    dd_slice_of(fixture_scratch->path_buf, sizeof fixture_scratch->path_buf));
	df_index_file loaded;
	(void)df_index_state_find_item(&fixture_scratch->index, path, &loaded);
	df_expect_bool_eq(t, true, loaded.has_metadata, "the row loaded", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Dont Look Up"), df_interned_text(loaded.metadata.title),
	                   "a release name in the container title gives way to the name", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, loaded.metadata.kind == DF_MEDIA_KIND_FILM, "a release name is a film", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 2021, txt_date_to_day((txt_date){(uint64_t)df_item_metadata_created(&loaded.metadata)}).year,
	                 "filed under its release year", __FILE__, __LINE__);

	const df_library_type_entry personal_entry = {df_intern(root), DF_LIBRARY_KIND_PERSONAL};
	df_expect_bool_eq(t, true,
	                  df_index_state_library_kinds(&fixture_scratch->index,
	                                               (df_library_type_entry_view){&personal_entry, 1}),
	                  "the folder's kind changed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  df_index_state_rederive_name_values(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen),
	                  "the loaded item is read again", __FILE__, __LINE__);

	df_index_file personal;
	(void)df_index_state_find_item(&fixture_scratch->index, path, &personal);
	df_expect_bool_eq(t, true, personal.metadata.kind == DF_MEDIA_KIND_NONE, "nothing in a personal folder is a film",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 2023, txt_date_to_day((txt_date){(uint64_t)df_item_metadata_created(&personal.metadata)}).year,
	                 "so it files under its own date again", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Dont Look Up"), df_interned_text(personal.metadata.title),
	                   "and keeps the title its name gives", __FILE__, __LINE__);

	// A pass another index update cuts short is made again by the next, not lost.
	df_expect_bool_eq(t, true,
	                  df_index_state_library_kinds(&fixture_scratch->index, (df_library_type_entry_view){NULL, 0}),
	                  "the folder holds what its names say again", __FILE__, __LINE__);
	df_cancel cancel = {0};
	const uint32_t cut_short = df_cancel_begin(&cancel);
	const uint32_t next = df_cancel_begin(&cancel);
	df_expect_bool_eq(t, false, df_index_state_rederive_name_values(&fixture_scratch->index, &cancel, cut_short),
	                  "a pass cut short changes nothing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_index_state_rederive_name_values(&fixture_scratch->index, &cancel, next),
	                  "the next update makes it", __FILE__, __LINE__);
	df_index_file again;
	(void)df_index_state_find_item(&fixture_scratch->index, path, &again);
	df_expect_bool_eq(t, true, again.metadata.kind == DF_MEDIA_KIND_FILM, "a film again", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_index_state_rederive_name_values(&fixture_scratch->index, &cancel, next),
	                  "and a pass made is not made again", __FILE__, __LINE__);

	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Movie.en.srt and Movie.English.forced.srt are the video's subtitles: a language, and whether it is forced,
// follow the video's name. An ASS subtitle is a sidecar too, never a video of its own. Only a language or a flag
// is read that way: another film's subtitle is never this one's, so deleting a film never takes another's with it.
static void should_pair_subtitles_named_by_language(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t p_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string root = df_test_temps_next_folder(df_cs("subtitle-sidecars"),
	                                                 dd_slice_of(fixture_scratch->root_buf,
	                                                             sizeof fixture_scratch->root_buf));
	const char* const files[] = {
		"Movie.mkv",          "Movie.en.srt",       "Movie.English.forced.srt", "Movie.ass",
		"Other.srt",          "Alien.mkv",          "Alien.Resurrection.srt",   "Johnny.mkv",
		"Johnny.English.mkv", "Johnny.English.srt",
	};
	for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i)
	{
		test_write_text_file(test_combine(root, df_cs(files[i]),
		                                  dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf)),
		                     df_cs("1"));
	}

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(root);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	df_index_file movie;
	(void)df_index_state_find_item(&fixture_scratch->index,
	                               test_combine(root, df_cs("Movie.mkv"),
	                                            dd_slice_of(fixture_scratch->p_buf, sizeof fixture_scratch->p_buf)),
	                               &movie);
	df_expect_bool_eq(t, true, movie.has_metadata, "the video records its sidecars", __FILE__, __LINE__);
	const dd_string sidecars = df_interned_text(movie.metadata.sidecars);
	df_expect_bool_eq(t, true, test_ifind(sidecars, df_cs("Movie.en.srt")),
	                  "a subtitle named by language is the video's", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, test_ifind(sidecars, df_cs("Movie.English.forced.srt")), "so is a forced one", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, test_ifind(sidecars, df_cs("Movie.ass")), "an ASS subtitle is a sidecar", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, test_ifind(sidecars, df_cs("Other.srt")), "another video's subtitle is not", __FILE__,
	                  __LINE__);

	df_index_file movie_en;
	(void)df_index_state_find_item(&fixture_scratch->index,
	                               test_combine(root, df_cs("Movie.en.srt"),
	                                            dd_slice_of(fixture_scratch->p_buf, sizeof fixture_scratch->p_buf)),
	                               &movie_en);
	df_expect_bool_eq(t, true, (movie_en.flags & DF_INDEX_ITEM_IS_SIDECAR) != 0, "and travels with it", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true,
	                  df_files_file_type_from_name(df_cs("Movie.ass")) !=
	                      df_files_file_type_from_name(df_cs("Movie.mkv")),
	                  "an ASS file is no video", __FILE__, __LINE__);

	df_index_file alien;
	(void)df_index_state_find_item(&fixture_scratch->index,
	                               test_combine(root, df_cs("Alien.mkv"),
	                                            dd_slice_of(fixture_scratch->p_buf, sizeof fixture_scratch->p_buf)),
	                               &alien);
	df_expect_bool_eq(t, false,
	                  alien.has_metadata &&
	                      test_ifind(df_interned_text(alien.metadata.sidecars), df_cs("Alien.Resurrection.srt")),
	                  "a word of another film's title is no language", __FILE__, __LINE__);

	df_index_file johnny;
	df_index_file johnny_en;
	(void)df_index_state_find_item(&fixture_scratch->index,
	                               test_combine(root, df_cs("Johnny.mkv"),
	                                            dd_slice_of(fixture_scratch->p_buf, sizeof fixture_scratch->p_buf)),
	                               &johnny);
	(void)df_index_state_find_item(&fixture_scratch->index,
	                               test_combine(root, df_cs("Johnny.English.mkv"),
	                                            dd_slice_of(fixture_scratch->p_buf, sizeof fixture_scratch->p_buf)),
	                               &johnny_en);
	df_expect_bool_eq(t, false,
	                  johnny.has_metadata &&
	                      test_ifind(df_interned_text(johnny.metadata.sidecars), df_cs("Johnny.English.srt")),
	                  "a subtitle named for a video is not another's in a language", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  johnny_en.has_metadata &&
	                      test_ifind(df_interned_text(johnny_en.metadata.sidecars), df_cs("Johnny.English.srt")),
	                  "it is that video's", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_not_rescan_unchanged_sidecars_after_reload(dd_test* t)
{
	struct
	{
		uint8_t db_buf[DF_PATH_CAP];
		uint8_t temp_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t xmp_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_index_state reloaded;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string db_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->db_buf,
	                                                                             sizeof fixture_scratch->db_buf));
	const dd_string temp_folder = df_test_temps_next_folder(df_cs("sidecar-reload"),
	                                                        dd_slice_of(fixture_scratch->temp_buf,
	                                                                    sizeof fixture_scratch->temp_buf));
	const dd_string file_path = test_combine(temp_folder, df_cs("item.jpg"),
	                                         dd_slice_of(fixture_scratch->file_buf, sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	const dd_string xmp_path = test_replace_ext(file_path, df_cs(".xmp"),
	                                            dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf));
	test_write_text_file(xmp_path,
	                     df_cs("<?xpacket begin=\"\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
	                           "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description/></rdf:RDF>"
	                           "</x:xmpmeta><?xpacket end=\"w\"?>"));

	const dd_string db_stem = sys_path_file_name(db_path);
	const dd_string db_ext = sys_path_extension(db_stem);
	const dd_string db_name = dd_string_make(db_stem.p, db_stem.len - db_ext.len);

	df_location_cache_init(&fixture_scratch->locations);

	{
		df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
		df_database db;
		df_database_init(&db, &fixture_scratch->index);
		(void)df_database_open(&db, sys_path_folder(db_path), db_name, NULL);
		df_index_roots roots;
		df_index_roots_init(&roots);
		*(dd_string*)df_array_push(&roots.folders) = df_intern(temp_folder);
		df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
		df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
		df_index_state_scan_uncached(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen);
		df_database_perform_writes(&db);
		df_index_roots_free(&roots);
		df_database_destroy(&db);
		df_index_state_free(&fixture_scratch->index);
	}

	df_index_state_init(&fixture_scratch->reloaded, &fixture_scratch->locations);
	df_database db;
	df_database_init(&db, &fixture_scratch->reloaded);
	(void)df_database_open(&db, sys_path_folder(db_path), db_name, NULL);
	(void)df_database_load_index_values(&db, NULL);
	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(temp_folder);
	df_index_state_index_roots(&fixture_scratch->reloaded, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->reloaded, &df_test_cancel, df_test_cancel_gen, true);

	const uint64_t scans_before = df_file_perf()->scans;
	df_index_state_scan_uncached(&fixture_scratch->reloaded, &df_test_cancel, df_test_cancel_gen);
	df_expect_u64_eq(t, scans_before, df_file_perf()->scans, "unchanged sidecars do not rescan after db reload",
	                 __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_database_destroy(&db);
	df_index_state_free(&fixture_scratch->reloaded);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static bool match_single_path_offline(void* ctx, dd_string p)
{
	const dd_string* target = (const dd_string*)ctx;
	return df_item_key(p) == df_item_key(*target);
}

// Simulates a OneDrive Files On-Demand online-only file using df_test_set_offline_predicate,
// which forces a real local file to be reported as an offline placeholder during folder
// enumeration. Verifies: (1) offline placeholders are indexed for metadata via the shell path
// with no content hash, (2) metadata_scanned persists so they are NOT re-indexed on restart,
// and (3) once hydrated (online) they are re-scanned to get a content hash and thumbnail.
static void should_index_offline_placeholder(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		char offline_tags[DF_LINE_CAP];
		df_index_state index2;
		char online_tags[DF_LINE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->idx_buf,
	                                                                                sizeof fixture_scratch->idx_buf));
	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	const dd_string db_stem = sys_path_file_name(index_path);
	const dd_string db_ext = sys_path_extension(db_stem);
	const dd_string db_name = dd_string_make(db_stem.p, db_stem.len - db_ext.len);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_database db;
	df_database_init(&db, &fixture_scratch->index);
	(void)df_database_open(&db, sys_path_folder(index_path), db_name, NULL);

	// --- Phase 1: the file is an online-only cloud placeholder ---
	dd_string target = file_path;
	df_test_set_offline_predicate(match_single_path_offline, &target);

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(sys_path_folder(file_path));
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	df_item offline_item = test_load_item(&fixture_scratch->index, file_path, true);
	const uint8_t offline_status = offline_item.online_status;
	const df_item_metadata* offline_md = df_item_metadata_of(&offline_item);
	const uint32_t offline_crc = offline_item.crc32c;
	const int32_t offline_tag_search = df_count_search_results_query(&fixture_scratch->index, df_cs("key1"));
	df_index_file offline_f;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &offline_f);
	const bool offline_tag_mask = (offline_f.search_presence & DF_PRESENCE_TAG) != 0;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->offline_tags, sizeof fixture_scratch->offline_tags),
	                   offline_md != NULL ? df_interned_text(offline_md->tags) : df_string_empty());
	const bool offline_has_gps = offline_md != NULL && df_gps_is_valid(offline_md->coordinate);
	const bool offline_gps_ok = offline_has_gps && fabs(offline_md->coordinate.latitude - 50.08806) < 0.01 &&
	                            fabs(offline_md->coordinate.longitude - 14.42083) < 0.01;
	const bool offline_needs_scan = df_index_state_needs_scan(&fixture_scratch->index, &offline_item);
	const bool offline_wants_thumb = df_item_should_load_thumbnail(&offline_item,
	                                                               (offline_item.flags & DF_ITEM_HAS_THUMBNAIL) != 0);
	test_free_item(&offline_item);

	df_database_perform_writes(&db);

	uint32_t reloaded_crc = UINT32_MAX;
	bool reloaded_scanned_valid = false;
	{
		df_index_state_init(&fixture_scratch->index2, &fixture_scratch->locations);
		df_database db2;
		df_database_init(&db2, &fixture_scratch->index2);
		(void)df_database_open(&db2, sys_path_folder(index_path), db_name, NULL);
		(void)df_database_load_index_values(&db2, NULL);
		df_index_file reloaded;
		(void)df_index_state_find_item(&fixture_scratch->index2, file_path, &reloaded);
		reloaded_crc = reloaded.crc32c;
		reloaded_scanned_valid = df_date_is_valid(reloaded.metadata_scanned);
		df_database_destroy(&db2);
		df_index_state_free(&fixture_scratch->index2);
	}

	// --- Phase 2: the file has been hydrated (downloaded) and is now online ---
	df_test_set_offline_predicate(NULL, NULL);

	df_item online_item = test_load_item(&fixture_scratch->index, file_path, true);
	const uint8_t online_status = online_item.online_status;
	const uint32_t online_crc = online_item.crc32c;
	const bool online_thumb_valid = (online_item.flags & DF_ITEM_HAS_THUMBNAIL) != 0;
	const df_item_metadata* online_md = df_item_metadata_of(&online_item);
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->online_tags, sizeof fixture_scratch->online_tags),
	                   online_md != NULL ? df_interned_text(online_md->tags) : df_string_empty());
	test_free_item(&online_item);

	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_OFFLINE, (int32_t)offline_status,
	                 "item reported offline while a placeholder", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, offline_md != NULL, "offline item has shell metadata", __FILE__, __LINE__);
	if (sys_environment_facts_now().family == SYS_FAMILY_WINDOWS)
	{
		// A placeholder's bytes are not on disk, so this content can only come from the shell property
		// store answering on the file's behalf. Elsewhere an offline scan has nothing to read.
		df_expect_text_ieq(t, df_cs("key1 key2 key3"), df_cs(fixture_scratch->offline_tags),
		                   "shell keywords extracted for offline placeholder", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, offline_tag_mask, "offline shell metadata refreshes the indexed tag prefilter",
		                  __FILE__, __LINE__);
		df_expect_i32_eq(t, 1, offline_tag_search, "offline shell metadata is immediately searchable", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true, offline_gps_ok, "shell GPS coordinate extracted for offline placeholder", __FILE__,
		                  __LINE__);
	}
	df_expect_u32_eq(t, 0u, offline_crc, "offline item has no content hash", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, offline_needs_scan,
	                  "scanned placeholder does not need re-scan (no re-index on restart)", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, offline_wants_thumb, "placeholder does not repeatedly request a thumbnail", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, reloaded_scanned_valid, "metadata_scanned persisted (no re-index on restart)", __FILE__,
	                  __LINE__);
	df_expect_u32_eq(t, 0u, reloaded_crc, "no content hash persisted for offline item", __FILE__, __LINE__);

	df_expect_text_ieq(t, df_cs("key1 key2 key3"), df_cs(fixture_scratch->online_tags),
	                   "embedded tags extracted into item metadata after hydration", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_DISK, (int32_t)online_status,
	                 "item reported online after hydration", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, online_crc != 0, "content hash computed after hydration", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, online_thumb_valid, "thumbnail loaded after hydration", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_database_destroy(&db);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct surviving_hashes
{
	uint32_t crc;
	bool has_phash;
	uint32_t stored_crc;
	bool has_stored_phash;
} surviving_hashes;

static surviving_hashes run_cached_checksum_validation(dd_test* t, df_location_cache* locations, dd_string file_path,
                                                       int64_t scanned)
{
	uint8_t db_buf[DF_PATH_CAP];
	const dd_string db_name_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(db_buf, sizeof db_buf));
	const dd_string db_stem = sys_path_file_name(db_name_path);
	const dd_string db_ext = sys_path_extension(db_stem);
	const dd_string db_name = dd_string_make(db_stem.p, db_stem.len - db_ext.len);
	const dd_string db_folder = sys_path_folder(db_name_path);

	const uint32_t cached_crc = 0x1234u;
	const df_phash_rotations cached_phash = {{UINT64_C(0x1111), UINT64_C(0x2222), UINT64_C(0x3333), UINT64_C(0x4444)}};

	{
		df_index_state index;
		df_index_state_init(&index, locations);
		df_database db;
		df_database_init(&db, &index);
		(void)df_database_open(&db, db_folder, db_name, NULL);

		df_array writes;
		df_array_init(&writes, sizeof(df_item_db_write));
		df_item_db_write w;
		df_item_db_write_init(&w, file_path);
		w.has_md = true;
		w.has_crc32c = true;
		w.crc32c = cached_crc;
		w.has_phash = true;
		w.phash = cached_phash;
		w.has_metadata_scanned = true;
		w.metadata_scanned = scanned;
		*(df_item_db_write*)df_array_push(&writes) = w;

		df_database_perform_writes_batch(&db, &writes);
		df_array_free(&writes);
		df_database_destroy(&db);
		df_index_state_free(&index);
	}

	surviving_hashes result;
	memset(&result, 0, sizeof result);

	{
		df_index_state index;
		df_index_state_init(&index, locations);
		df_database db;
		df_database_init(&db, &index);
		(void)df_database_open(&db, db_folder, db_name, NULL);
		(void)df_database_load_index_values(&db, NULL);

		df_index_file loaded;
		(void)df_index_state_find_item(&index, file_path, &loaded);
		df_expect_u32_eq(t, cached_crc, loaded.crc32c, "the cached hash was loaded", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, loaded.has_phash, "the cached picture hash was loaded", __FILE__, __LINE__);

		const df_validate_folder_result v = df_index_state_validate_folder(&index, sys_path_folder(file_path), true,
		                                                                   sys_utc_now());
		if (v.folder != NULL)
		{
			df_index_folder_release(v.folder);
		}

		df_index_file item;
		(void)df_index_state_find_item(&index, file_path, &item);
		result.crc = item.crc32c;
		result.has_phash = item.has_phash;

		df_database_perform_writes(&db);
		df_database_destroy(&db);
		df_index_state_free(&index);
	}

	{
		df_index_state reopened;
		df_index_state_init(&reopened, locations);
		df_database db;
		df_database_init(&db, &reopened);
		(void)df_database_open(&db, db_folder, db_name, NULL);
		(void)df_database_load_index_values(&db, NULL);

		df_index_file stored;
		(void)df_index_state_find_item(&reopened, file_path, &stored);
		result.stored_crc = stored.crc32c;
		result.has_stored_phash = stored.has_phash;

		df_database_destroy(&db);
		df_index_state_free(&reopened);
	}

	return result;
}

// A folder brought in from the database has no filesystem stamp on it at all - the cached row
// carries neither a modified time nor a size - so the first validate_folder of every launch cannot
// answer "have the bytes changed?" by comparing stamps. It has to ask the scan timestamp instead,
// which is persisted.
static void should_keep_a_cached_checksum_the_bytes_still_describe(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	sys_file_info fi;
	(void)sys_path_info(file_path, &fi, NULL);
	const int64_t file_modified = fi.modified;
	df_expect_bool_eq(t, true, df_date_is_valid(file_modified), "the fixture has a modified time to reason about",
	                  __FILE__, __LINE__);

	df_location_cache_init(&fixture_scratch->locations);

	// Scanned after the bytes were last written: nothing has happened to the file since we hashed it.
	const int64_t scanned_after = (int64_t)txt_date_add_day((txt_date){(uint64_t)file_modified}, 1).intervals;
	const surviving_hashes kept = run_cached_checksum_validation(t, &fixture_scratch->locations, file_path,
	                                                             scanned_after);
	df_expect_u32_eq(t, 0x1234u, kept.crc,
	                 "a hash of bytes nothing has touched survives the first validation after a launch", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, true, kept.has_phash, "and so does the picture hash", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0x1234u, kept.stored_crc, "and both stay stored for the next launch", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, kept.has_stored_phash, "the picture hash included", __FILE__, __LINE__);

	// Scanned before the bytes were last written: the file was edited while we were not looking.
	const int64_t scanned_before = (int64_t)txt_date_add_day((txt_date){(uint64_t)file_modified}, -1).intervals;
	const surviving_hashes cleared = run_cached_checksum_validation(t, &fixture_scratch->locations, file_path,
	                                                                scanned_before);
	df_expect_u32_eq(t, 0u, cleared.crc, "a hash of bytes that have since been rewritten is cleared", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, cleared.has_phash, "and so is the picture hash", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0u, cleared.stored_crc, "from the stored row too, or the next launch loads it back", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, cleared.has_stored_phash, "the picture hash included", __FILE__, __LINE__);

	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Verifies the item-level half of hydration recovery: an item whose thumbnail could not be
// loaded while it was a cloud placeholder is allowed to load it again once the file transitions
// from offline to online (df_item_update).
static void should_clear_failed_thumbnail_on_hydration(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string file_path = test_combine(src_folder, df_cs("Test.jpg"),
	                                         dd_slice_of(fixture_scratch->file_buf, sizeof fixture_scratch->file_buf));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	const df_validate_folder_result v = df_index_state_validate_folder(&fixture_scratch->index, src_folder, true,
	                                                                   sys_utc_now());
	const df_index_file* info = v.folder != NULL ? df_index_folder_find_file(v.folder, df_cs("Test.jpg")) : NULL;
	df_item item;
	df_item_init_file(&item, v.folder, info);

	df_index_folder* offline_f = df_index_folder_clone(v.folder, v.folder->file_count, v.folder->child_count);
	const size_t idx = df_index_folder_file_index(offline_f, df_cs("Test.jpg"));
	df_index_folder_files_to_fill(offline_f)[idx].flags |= DF_INDEX_ITEM_IS_OFFLINE;
	(void)df_item_update(&item, offline_f, &offline_f->files[idx]);
	df_item_set_thumbnail_state(&item, DF_THUMBNAIL_LOAD_FAILED, true);

	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_OFFLINE, (int32_t)item.online_status, "offline before hydration",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (item.thumbnail_state & DF_THUMBNAIL_LOAD_FAILED) != 0,
	                  "thumbnail marked failed while offline", __FILE__, __LINE__);

	df_index_folder* online_f = df_index_folder_clone(offline_f, offline_f->file_count, offline_f->child_count);
	df_index_folder_files_to_fill(online_f)[idx].flags &= ~(uint32_t)DF_INDEX_ITEM_IS_OFFLINE;
	(void)df_item_update(&item, online_f, &online_f->files[idx]);

	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_DISK, (int32_t)item.online_status, "online after hydration",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_LOAD_FAILED) != 0,
	                  "thumbnail failure cleared after hydration", __FILE__, __LINE__);

	(void)file_path;
	df_index_folder_release(online_f);
	df_index_folder_release(offline_f);
	df_index_folder_release(v.folder);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Reproduces the "summary not refreshed after download" report: the SAME displayed item element
// (not a freshly created one) must have its metadata refreshed after the file is hydrated and
// re-scanned, so the first summary section (camera/tags read from item->metadata()) updates
// without re-selecting the photo.
static void should_refresh_same_item_metadata_after_hydration(dd_test* t)
{
	struct
	{
		uint8_t idx_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		char offline_camera[DF_LINE_CAP];
		char online_tags[DF_LINE_CAP];
		char online_camera[DF_LINE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->idx_buf,
	                                                                                sizeof fixture_scratch->idx_buf));
	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_database db;
	df_database_init(&db, &fixture_scratch->index);
	const dd_string db_stem = sys_path_file_name(index_path);
	const dd_string db_ext = sys_path_extension(db_stem);
	const dd_string db_name = dd_string_make(db_stem.p, db_stem.len - db_ext.len);
	(void)df_database_open(&db, sys_path_folder(index_path), db_name, NULL);

	dd_string target = file_path;
	df_test_set_offline_predicate(match_single_path_offline, &target);

	df_item item = test_load_item(&fixture_scratch->index, file_path, true);
	const df_item_metadata* offline_md = df_item_metadata_of(&item);
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->offline_camera, sizeof fixture_scratch->offline_camera),
	                   offline_md != NULL ? df_interned_text(offline_md->camera_model) : df_string_empty());

	df_test_set_offline_predicate(NULL, NULL);

	df_item_set to_rescan;
	df_item_set_init(&to_rescan);
	(void)df_item_set_add(&to_rescan, &item);
	df_items_set_live_set_for_test(&to_rescan);
	df_index_state_scan_items(&fixture_scratch->index, &to_rescan, true, true, false, false, &df_test_cancel,
	                          df_test_cancel_gen, false);
	df_items_set_live_set_for_test(NULL);

	const df_item* rescanned = df_item_set_at(&to_rescan, 0);
	const df_item_metadata* online_md = df_item_metadata_of(rescanned);
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->online_tags, sizeof fixture_scratch->online_tags),
	                   online_md != NULL ? df_interned_text(online_md->tags) : df_string_empty());
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->online_camera, sizeof fixture_scratch->online_camera),
	                   online_md != NULL ? df_interned_text(online_md->camera_model) : df_string_empty());

	df_expect_bool_eq(t, true, fixture_scratch->offline_camera[0] == '\0',
	                  "offline shell scan provides no camera model before hydration", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("key1 key2 key3"), df_cs(fixture_scratch->online_tags),
	                   "same displayed item metadata refreshed with tags after hydration re-scan", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Canon EOS 7D"), df_cs(fixture_scratch->online_camera),
	                   "same displayed item metadata refreshed with camera after hydration re-scan", __FILE__,
	                   __LINE__);

	df_item_set_free(&to_rescan);
	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_database_destroy(&db);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Verifies the display-trigger timing fix (df_view_state_rescan_hydrated_display_item): a cloud
// placeholder being viewed must not be re-indexed until the FULL-file metadata scan has completed.
static void should_trigger_rescan_only_after_full_metadata_load(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		char camera_before[DF_LINE_CAP];
		char tags_after[DF_LINE_CAP];
		char camera_after[DF_LINE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_view_state* s = dd_alloc(t->alloc, sizeof *s);
	if (!DD_EXPECT(t, s != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_av_player* player = df_make_test_player();
	df_view_state_init(s, &fixture_scratch->index, player);

	dd_string target = file_path;
	df_test_set_offline_predicate(match_single_path_offline, &target);
	df_item item = test_load_item(&fixture_scratch->index, file_path, true);
	df_test_set_offline_predicate(NULL, NULL);

	(void)df_listing_add(&s->listing, &item);
	df_display_state* d = s->display;
	d->item1_key = item.key;
	d->selected_texture1 = df_texture_state_create(&item);
	df_texture_state_load_image(d->selected_texture1, &item);
	const bool texture_loaded = !df_file_load_result_is_empty(&d->selected_texture1->loaded);

	// Phase 2a: the full-file metadata scan has NOT finished.
	d->full_metadata_loaded = false;
	df_view_state_rescan_hydrated_display_item(s);
	df_index_file f_before;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &f_before);
	const df_item_online_status status_before = df_index_file_calc_online_status(&f_before);
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->camera_before, sizeof fixture_scratch->camera_before),
	                   f_before.has_metadata ? df_interned_text(f_before.metadata.camera_model) : df_string_empty());

	// Phase 2b: the full-file metadata scan has completed.
	d->full_metadata_loaded = true;
	df_view_state_rescan_hydrated_display_item(s);
	df_index_file f_after;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &f_after);
	const df_item_online_status status_after = df_index_file_calc_online_status(&f_after);
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->tags_after, sizeof fixture_scratch->tags_after),
	                   f_after.has_metadata ? df_interned_text(f_after.metadata.tags) : df_string_empty());
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->camera_after, sizeof fixture_scratch->camera_after),
	                   f_after.has_metadata ? df_interned_text(f_after.metadata.camera_model) : df_string_empty());

	// Phase 3: one-shot.
	df_view_state_rescan_hydrated_display_item(s);
	df_index_file f_repeat;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &f_repeat);
	const df_item_online_status status_repeat = df_index_file_calc_online_status(&f_repeat);

	df_expect_bool_eq(t, true, texture_loaded, "texture image loaded for display", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_OFFLINE, (int32_t)status_before,
	                 "no premature re-index before full metadata load", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fixture_scratch->camera_before[0] == '\0',
	                  "no camera model before full metadata load (offline shell scan lacks it)", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_DISK, (int32_t)status_after,
	                 "item re-indexed online after full metadata load", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("key1 key2 key3"), df_cs(fixture_scratch->tags_after),
	                   "tags picked up once full metadata load triggers re-index", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("Canon EOS 7D"), df_cs(fixture_scratch->camera_after),
	                   "camera picked up once full metadata load triggers re-index", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_DISK, (int32_t)status_repeat,
	                 "trigger remains one-shot after completing", __FILE__, __LINE__);

	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_view_state_free(s);
	df_av_player_destroy(player);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, s, sizeof *s);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// #275: the panel sets Windows' own fields beside the item's own, so both must describe the file as it is.
static void should_read_a_displayed_still_again_once_its_file_changes(dd_test* t)
{
	struct
	{
		uint8_t temp_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		df_metadata_edits edits;
		uint8_t xmp_buf[DF_PATH_CAP];
		char shown_before[DF_LINE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_view_state* s = dd_alloc(t->alloc, sizeof *s);
	if (!DD_EXPECT(t, s != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string temp_folder = df_test_temps_next_folder(df_cs("display-info"),
	                                                        dd_slice_of(fixture_scratch->temp_buf,
	                                                                    sizeof fixture_scratch->temp_buf));
	const dd_string file_path = test_combine(temp_folder, df_cs("item.jpg"),
	                                         dd_slice_of(fixture_scratch->file_buf, sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_view_state_init(s, &fixture_scratch->index, NULL);

	df_item item = test_load_item(&fixture_scratch->index, file_path, false);
	df_item* listed_item = df_listing_add(&s->listing, &item);
	df_display_state* d = s->display;
	d->item1_key = item.key;
	df_display_state_scan_media_info(d, s);

	df_metadata_edits_init(&fixture_scratch->edits);
	fixture_scratch->edits.has_description = true;
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->edits.description,
	                               sizeof fixture_scratch->edits.description),
	                   df_cs("Written while it was shown"));
	const df_item_scan_request request = df_index_state_make_scan_request(&item, false);
	const dd_string xmp = df_detect_xmp_sidecar(file_path,
	                                            dd_slice_of(fixture_scratch->xmp_buf, sizeof fixture_scratch->xmp_buf));
	df_files ff;
	(void)df_files_init(&ff);
	const df_rescan_spec rescan_spec = df_index_state_make_rescan_spec(&request, xmp, false, false);
	df_file_update_result result = df_files_update_in_place(&ff, file_path, &fixture_scratch->edits, NULL, NULL, false,
	                                                        xmp, &rescan_spec);
	df_expect_bool_eq(t, true, df_file_op_result_success(&result.op), "the description is written", __FILE__, __LINE__);
	DD_EXPECT(t, !df_index_state_apply_write_scan(&fixture_scratch->index, &request, &result, true));

	df_item_set written;
	df_item_set_init(&written);
	if (DD_EXPECT(t, listed_item != NULL && listed_item->folder != item.folder))
	{
		bool retained = false;
		for (size_t i = 0; i < s->listing.folders.count; ++i)
		{
			const df_index_folder* const* owner = df_array_at(&s->listing.folders, i);
			retained |= *owner == listed_item->folder;
		}
		if (DD_EXPECT(t, retained) && DD_EXPECT(t, df_item_set_add(&written, listed_item) == DD_OK))
		{
			df_index_state_scan_items(&fixture_scratch->index, &written, false, true, false, false, &df_test_cancel,
			                          df_test_cancel_gen, false);
		}
	}

	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->shown_before, sizeof fixture_scratch->shown_before),
	                   d->player_media_info.windows.subject);
	df_display_state_refresh_media_info(d, s);

	df_expect_bool_eq(t, false,
	                  dd_string_eq(df_cs(fixture_scratch->shown_before), df_cs(fixture_scratch->edits.description)),
	                  "the display read the file before the write", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(fixture_scratch->edits.description), d->player_media_info.windows.subject,
	                  "and reads Windows' subject again once the item has the write's modified time", __FILE__,
	                  __LINE__);

	df_item_set_free(&written);
	df_file_update_result_free(&result);
	df_files_free(&ff);
	df_metadata_edits_free(&fixture_scratch->edits);
	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_view_state_free(s);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, s, sizeof *s);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A refused scan reads nothing, and the file has not changed, so the refresh must ask again on its own.
static void should_read_a_displayed_item_again_after_its_scan_was_refused(dd_test* t)
{
	struct
	{
		uint8_t temp_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_view_state* s = dd_alloc(t->alloc, sizeof *s);
	if (!DD_EXPECT(t, s != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string temp_folder = df_test_temps_next_folder(df_cs("display-refused"),
	                                                        dd_slice_of(fixture_scratch->temp_buf,
	                                                                    sizeof fixture_scratch->temp_buf));
	const dd_string file_path = test_combine(temp_folder, df_cs("item.jpg"),
	                                         dd_slice_of(fixture_scratch->file_buf, sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_view_state_init(s, &fixture_scratch->index, NULL);

	df_item item = test_load_item(&fixture_scratch->index, file_path, false);
	(void)df_listing_add(&s->listing, &item);
	df_display_state* d = s->display;
	d->item1_key = item.key;

	df_async_refuse_queue_for_tests(DF_QUEUE_LOAD, true);
	df_display_state_scan_media_info(d, s);
	df_async_refuse_queue_for_tests(DF_QUEUE_LOAD, false);
	const bool read_while_refused = d->full_metadata_loaded;
	df_display_state_refresh_media_info(d, s);

	df_expect_bool_eq(t, false, read_while_refused, "a refused scan reads nothing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, d->full_metadata_loaded, "and the next refresh reads the unchanged file", __FILE__,
	                  __LINE__);

	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_view_state_free(s);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, s, sizeof *s);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_retry_after_failed_load(dd_test* t)
{
	struct
	{
		uint8_t good_buf[DF_PATH_CAP];
		uint8_t missing_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string good_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->good_buf,
	                                                                               sizeof fixture_scratch->good_buf));
	const dd_string missing_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                       dd_slice_of(fixture_scratch->missing_buf,
	                                                                   sizeof fixture_scratch->missing_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, good_path);
	test_copy_file(test_jpg, missing_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_item good_item = test_load_item(&fixture_scratch->index, good_path, true);
	df_item missing_item = test_load_item(&fixture_scratch->index, missing_path, true);

	// Indexed while present, then removed, so the load is guaranteed to fail.
	(void)sys_path_delete(missing_path, NULL);

	df_texture_state* failed = df_texture_state_create(&missing_item);
	df_texture_state_load_image(failed, &missing_item);

	df_expect_bool_eq(t, false, failed->photo_loaded, "failed load does not leave the image claimed as loaded",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, failed->load_retry_pending, "failed load arms the retry that arriving on the item uses",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, failed->is_placeholder, "failed load still shows the thumbnail standing in", __FILE__,
	                  __LINE__);

	test_copy_file(test_jpg, missing_path);
	df_texture_state_refresh(failed, &missing_item);

	df_expect_bool_eq(t, true, failed->photo_loaded, "arriving on the item after a failed load loads it", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, failed->is_placeholder, "recovered load replaces the thumbnail with the image",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&failed->loaded), "recovered load holds the decoded image",
	                  __FILE__, __LINE__);
	df_texture_state_release(failed);

	df_texture_state* loaded = df_texture_state_create(&good_item);
	df_texture_state_load_image(loaded, &good_item);

	df_expect_bool_eq(t, true, loaded->photo_loaded, "successful load claims the image so arriving does not reload",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, loaded->is_placeholder, "successful load replaces the thumbnail with the image",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&loaded->loaded),
	                  "successful load holds the decoded image", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, loaded->load_retry_pending, "successful load arms no retry", __FILE__, __LINE__);
	df_texture_state_release(loaded);

	test_free_item(&good_item);
	test_free_item(&missing_item);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// A refused read or decode is no fault of the file's: the photo must not be left claimed, or valid, with nothing
// coming, and its tries are left whole.
static void should_load_a_photo_again_after_its_work_was_refused(dd_test* t)
{
	struct
	{
		uint8_t path_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->path_buf,
	                                                                          sizeof fixture_scratch->path_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_item item = test_load_item(&fixture_scratch->index, path, true);

	df_texture_state* ts = df_texture_state_create(&item);
	df_async_refuse_queue_for_tests(DF_QUEUE_LOAD, true);
	df_texture_state_load_image(ts, &item);
	df_async_refuse_queue_for_tests(DF_QUEUE_LOAD, false);
	const bool claimed_while_refused = ts->photo_loaded;
	const bool retry_while_refused = ts->load_retry_pending;
	const int32_t tries_while_refused = ts->load_retry_count;
	df_texture_state_refresh(ts, &item);

	df_expect_bool_eq(t, false, claimed_while_refused, "a refused read leaves the photo unclaimed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, retry_while_refused, "and arms the retry", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, tries_while_refused, "without spending one of the file's tries", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, ts->photo_loaded, "the next refresh loads the photo", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&ts->loaded), "and holds the decoded image", __FILE__,
	                  __LINE__);

	ts->presentation_extent = (ld_size){256, 256};
	ts->tex_invalid = true;
	df_async_refuse_queue_for_tests(DF_QUEUE_RENDER, true);
	df_async_refuse_queue_for_tests(DF_QUEUE_RENDER_DISPLAY, true);
	df_texture_state_update_decode(ts);
	df_async_refuse_queue_for_tests(DF_QUEUE_RENDER, false);
	df_async_refuse_queue_for_tests(DF_QUEUE_RENDER_DISPLAY, false);
	const bool invalid_while_refused = ts->tex_invalid;
	df_texture_state_update_decode(ts);

	df_expect_bool_eq(t, true, invalid_while_refused, "a refused decode leaves the texture invalid", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, ts->staged_surface != NULL, "and the next frame's ask decodes it", __FILE__, __LINE__);
	df_texture_state_release(ts);

	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static df_image* texture_test_image(int32_t width, int32_t height)
{
	df_image* image = df_image_create(DD_PIXEL_BGRX8, width, height);
	if (image != NULL)
	{
		memset(image->pixels.pixels, 0x7f, (size_t)image->pixels.stride * (size_t)height);
	}
	return image;
}

static df_index_folder* make_texture_test_folder(dd_test* t, dd_string path)
{
	df_image* image = texture_test_image(40, 24);
	df_encoded_image* png = df_save_png(image, NULL, NULL, NULL);
	df_image_release(image);
	const bool written = png != NULL && df_test_write_file(path, df_encoded_image_data(png));
	df_encoded_image_release(png);
	if (!DD_EXPECT(t, written))
	{
		return NULL;
	}
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (!DD_EXPECT(t, folder != NULL))
	{
		return NULL;
	}
	folder->path = df_intern(sys_path_folder(path));
	df_index_file* file = df_index_folder_files_to_fill(folder);
	file->name = df_interned_of(sys_path_file_name(path));
	file->ft = df_files_file_type_from_name(df_interned_text(file->name));
	return folder;
}

static void refuse_texture_worker_delivery(dd_test* t, df_queue queue)
{
	const uint32_t before = df_loading_media_read();
	df_expect_size_eq(t, 1, df_async_waiting(queue), "the worker post was accepted", __FILE__, __LINE__);
	df_async_refuse_ui_for_tests(true);
	const size_t ran = df_async_drain(1);
	df_async_refuse_ui_for_tests(false);
	df_expect_size_eq(t, 1, ran, "the accepted worker ran before its UI delivery was refused", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, df_async_drain_ui(16), "the refused delivery left no UI task", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, before != 0 && df_loading_media_read() == before - 1,
	                  "the refused delivery releases its loading hold immediately", __FILE__, __LINE__);
}

static bool publish_texture_test_image(dd_test* t, df_texture_state* ts, dd_string path, int64_t modified,
                                       int32_t width)
{
	df_file_load_result written;
	df_file_load_result_init(&written);
	written.s = texture_test_image(width, 8);
	written.success = written.s != NULL;
	const bool made = DD_EXPECT(t, written.success);
	if (made)
	{
		df_texture_state_publish_written_image(ts, path, &written, modified);
	}
	df_file_load_result_free(&written);
	return made;
}

static void should_retry_a_texture_load_after_its_delivery_is_refused(dd_test* t)
{
	struct
	{
		uint8_t buf[DF_PATH_CAP];
		df_settings settings;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".png"),
	                                               dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf));
	df_index_folder* folder = make_texture_test_folder(t, path);
	if (folder == NULL)
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_item item;
	df_item_init_file(&item, folder, &folder->files[0]);
	item.modified = 7;
	df_texture_state* ts = df_texture_state_create(&item);
	if (DD_EXPECT(t, ts != NULL))
	{
		memset(&fixture_scratch->settings, 0, sizeof fixture_scratch->settings);
		df_settings_set_test_instance(&fixture_scratch->settings);
		const uint32_t before = df_loading_media_read();

		df_texture_state_load_image(ts, &item);
		refuse_texture_worker_delivery(t, DF_QUEUE_LOAD);
		df_texture_state_refresh(ts, &item);
		df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_LOAD), "the next refresh retries the refused load", __FILE__,
		                  __LINE__);
		(void)df_async_drain(16);
		df_expect_bool_eq(t, true, ts->loaded.success && ts->load_retry_count == 0,
		                  "the retry loads the file without spending a file-failure attempt", __FILE__, __LINE__);

		df_expect_size_eq(t, before, df_loading_media_read(), "no loading holds remain", __FILE__, __LINE__);
		df_texture_state_release(ts);
		df_settings_set_test_instance(NULL);
	}
	df_index_folder_release(folder);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_retry_a_texture_decode_after_its_delivery_is_refused(dd_test* t)
{
	struct
	{
		df_settings settings;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_texture_state* ts = df_texture_state_create(NULL);
	if (!DD_EXPECT(t, ts != NULL))
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}
	memset(&fixture_scratch->settings, 0, sizeof fixture_scratch->settings);
	df_settings_set_test_instance(&fixture_scratch->settings);
	const uint32_t before = df_loading_media_read();
	ts->presentation_extent = (ld_size){64, 64};
	if (publish_texture_test_image(t, ts, ts->path, 7, 21))
	{
		refuse_texture_worker_delivery(t, DF_QUEUE_RENDER_DISPLAY);
		df_view_test_clear_invalidated();
		df_texture_state_refresh(ts, NULL);
		df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_VIEW_REDRAW),
		                  "periodic refresh requests a draw without a completion post", __FILE__, __LINE__);
		df_texture_state_update_decode(ts);
		df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_RENDER_DISPLAY), "the next draw retries the refused decode",
		                  __FILE__, __LINE__);
		(void)df_async_drain(16);
		df_expect_bool_eq(t, true, ts->staged_surface != NULL, "the retry stages the decoded picture", __FILE__,
		                  __LINE__);
	}
	df_expect_size_eq(t, before, df_loading_media_read(), "no loading holds remain", __FILE__, __LINE__);
	df_texture_state_release(ts);
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_ignore_refused_deliveries_from_replaced_texture_work(dd_test* t)
{
	struct
	{
		uint8_t buf[DF_PATH_CAP];
		df_settings settings;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	const dd_string path = df_test_temps_next_path(df_cs(".png"),
	                                               dd_slice_of(fixture_scratch->buf, sizeof fixture_scratch->buf));
	df_index_folder* folder = make_texture_test_folder(t, path);
	if (folder == NULL)
	{
		dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
		return;
	}

	df_item item;
	df_item_init_file(&item, folder, &folder->files[0]);
	item.modified = 7;
	df_texture_state* ts = df_texture_state_create(&item);
	if (DD_EXPECT(t, ts != NULL))
	{
		memset(&fixture_scratch->settings, 0, sizeof fixture_scratch->settings);
		df_settings_set_test_instance(&fixture_scratch->settings);
		const uint32_t before = df_loading_media_read();
		df_texture_state_load_image(ts, &item);
		if (publish_texture_test_image(t, ts, path, item.modified, 11))
		{
			refuse_texture_worker_delivery(t, DF_QUEUE_LOAD);
			df_texture_state_refresh(ts, &item);
			df_expect_size_eq(t, 0, df_async_waiting(DF_QUEUE_LOAD), "a stale refusal cannot reopen the new file",
			                  __FILE__, __LINE__);
			df_expect_i32_eq(t, 11, df_file_load_result_dimensions(&ts->loaded).width,
			                 "the replaced load cannot overwrite the new image", __FILE__, __LINE__);

			ts->presentation_extent = (ld_size){64, 64};
			df_texture_state_update_decode(ts);
			refuse_texture_worker_delivery(t, DF_QUEUE_RENDER_DISPLAY);
			if (publish_texture_test_image(t, ts, path, item.modified, 19))
			{
				df_view_test_clear_invalidated();
				df_texture_state_refresh(ts, &item);
				df_expect_bool_eq(t, false, df_view_test_was_invalidated(DF_VIEW_INVALID_VIEW_REDRAW),
				                  "replacement clears the old decode's pending retry", __FILE__, __LINE__);
				df_texture_state_update_decode(ts);
				df_expect_size_eq(t, 1, df_async_waiting(DF_QUEUE_RENDER_DISPLAY),
				                  "a stale refusal cannot supersede the replacement decode", __FILE__, __LINE__);
				(void)df_async_drain(16);
				if (DD_EXPECT(t, ts->staged_surface != NULL))
				{
					df_expect_i32_eq(t, 19, ts->staged_surface->pixels.width, "only the replacement is staged",
					                 __FILE__, __LINE__);
				}
			}
		}
		(void)df_async_drain(16);
		df_expect_size_eq(t, before, df_loading_media_read(), "no loading holds remain", __FILE__, __LINE__);
		df_texture_state_release(ts);
		df_settings_set_test_instance(NULL);
	}
	df_index_folder_release(folder);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_report_exhausted_image_loads(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t path_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));

	for (int32_t s_idx = 0; s_idx < 2; ++s_idx)
	{
		const bool seeded = s_idx != 0;
		const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->path_buf,
		                                                                          sizeof fixture_scratch->path_buf));
		test_copy_file(test_jpg, path);

		df_location_cache_init(&fixture_scratch->locations);
		df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
		df_item item = test_load_item(&fixture_scratch->index, path, true);
		df_texture_state* texture = df_texture_state_create(&item);
		if (seeded)
		{
			df_texture_state_seed_placeholder(texture, &item);
		}
		df_expect_bool_eq(t, seeded, df_texture_state_has_visual(texture),
		                  "the fixture controls whether a thumbnail is available", __FILE__, __LINE__);

		df_expect_bool_eq(t, true, df_test_write_file(path, dd_view_of((const uint8_t*)"not a JPEG", 10)),
		                  "invalid image fixture written", __FILE__, __LINE__);

		df_texture_state_load_image(texture, &item);
		df_expect_bool_eq(t, true, texture->load_retry_pending, "transient failures still retry", __FILE__, __LINE__);
		df_texture_state_refresh(texture, &item);
		df_texture_state_refresh(texture, &item);
		df_expect_bool_eq(t, false, texture->load_retry_pending, "retries stop after three failures", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, texture->display_problem == DF_DISPLAY_PROBLEM_FAILED,
		                  "an exhausted load publishes its failure", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_texture_state_has_visual(texture),
		                  "a stale thumbnail cannot impersonate the failed image", __FILE__, __LINE__);
		df_texture_state_seed_placeholder(texture, &item);
		df_texture_state_refresh(texture, &item);
		df_expect_bool_eq(t, false, df_texture_state_has_visual(texture),
		                  "refresh cannot cover the terminal error with a thumbnail", __FILE__, __LINE__);

		test_copy_file(test_jpg, path);
		const df_item_scan_request request = df_index_state_make_scan_request(&item, false);
		df_file_scan_result scanned;
		df_file_scan_result_init(&scanned);
		scanned.success = true;
		const int64_t next_day = (int64_t)txt_date_add_day((txt_date){(uint64_t)item.modified}, 1).intervals;
		df_index_state_apply_scan_now(&fixture_scratch->index, &request, &scanned, true, next_day, false);
		df_file_scan_result_free(&scanned);

		const df_index_folder* cur = df_index_items_find(&fixture_scratch->index.items, sys_path_folder(path));
		if (cur != NULL)
		{
			const df_index_file* cur_f = df_index_folder_find_file(cur, sys_path_file_name(path));
			if (cur_f != NULL)
			{
				const df_index_folder* previous = item.folder;
				(void)df_item_update(&item, cur, cur_f);
				df_index_folder_release(previous);
			}
			else
			{
				df_index_folder_release(cur);
			}
		}

		df_texture_state_refresh(texture, &item);
		df_expect_bool_eq(t, true, texture->photo_loaded, "a changed source retries after terminal failure", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, texture->display_problem == DF_DISPLAY_PROBLEM_NONE,
		                  "successful recovery clears the failure", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_file_load_result_is_empty(&texture->loaded), "recovery holds the real image",
		                  __FILE__, __LINE__);

		df_texture_state_release(texture);
		test_free_item(&item);
		df_item_clear_thumb_cache_for_tests();
		df_index_state_free(&fixture_scratch->index);
		df_location_cache_free(&fixture_scratch->locations);
	}
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_seed_placeholder_from_staged_thumbnail(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_item item = test_load_item(&fixture_scratch->index, file_path, true);
	df_expect_bool_eq(t, true, (item.thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
	                  "fixture staged the item's thumbnail surface", __FILE__, __LINE__);

	df_texture_state* tex = df_texture_state_create(&item);
	df_expect_bool_eq(t, false, df_texture_state_has_visual(tex),
	                  "a fresh texture state has nothing to draw before it is seeded", __FILE__, __LINE__);

	df_texture_state_seed_placeholder(tex, &item);
	df_expect_bool_eq(t, true, df_texture_state_has_visual(tex),
	                  "selection draws the staged thumbnail without waiting on a decode", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_texture_state_is_provisional(tex, NULL),
	                  "the thumbnail standing in is still marked provisional", __FILE__, __LINE__);

	// Seeding must never step backwards onto something better.
	df_texture_state_load_image(tex, &item);
	df_expect_bool_eq(t, false, tex->is_placeholder, "load replaced the thumbnail with the image", __FILE__, __LINE__);
	df_texture_state_seed_placeholder(tex, &item);
	df_expect_bool_eq(t, false, tex->is_placeholder, "seeding does not reinstate the thumbnail over a loaded image",
	                  __FILE__, __LINE__);

	df_texture_state_release_decoded_surfaces(tex, NULL);
	df_expect_bool_eq(t, false, df_texture_state_has_visual(tex),
	                  "demotion gives up every representation the entry decoded", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&tex->loaded),
	                  "demotion keeps the loaded image so no file is re-read", __FILE__, __LINE__);

	df_texture_state_seed_placeholder(tex, &item);
	df_expect_bool_eq(t, true, df_texture_state_has_visual(tex),
	                  "returning to a demoted item draws the thumbnail at once", __FILE__, __LINE__);

	df_texture_state_release(tex);
	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void trim_test_fill(df_index_state* index, df_listing* listing, dd_string source, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
		test_copy_file(source, path);
		df_item item = test_load_item(index, path, true);
		df_item* added = df_listing_add(listing, &item);
		if (added != NULL)
		{
			// A view asks the database once an item is first shown.
			(void)df_item_begin_db_thumbnail_query(added);
		}
		test_free_item(&item);
	}
}

static size_t trim_test_held_bytes(const df_listing* listing)
{
	size_t bytes = 0;
	for (size_t i = 0; i < listing->order.count; ++i)
	{
		const df_encoded_image* thumb = df_item_thumbnail(df_listing_at_order(listing, i));
		bytes += thumb != NULL ? sizeof *thumb + thumb->len : 0u;
	}
	return bytes;
}

static bool trim_test_has_thumbnail(const df_listing* listing, size_t position)
{
	const df_item* it = df_listing_at_order(listing, position);
	return (it->flags & DF_ITEM_HAS_THUMBNAIL) != 0 && df_item_thumbnail(it) != NULL;
}

static bool trim_test_has_surface(const df_listing* listing, size_t position)
{
	const df_item* it = df_listing_at_order(listing, position);
	return (it->thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0 && df_item_thumbnail_surface(it) != NULL;
}

// Bug: the thumbnail store only grew - every image and decoded surface the session loaded stayed held until exit,
// so browsing a large library exhausted memory. A trim lets go of what is far from the screen, and an item that
// lost its image asks for it again when it is next shown.
static void should_trim_thumbnails_far_from_the_screen(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);
	df_item_clear_thumb_cache_for_tests();

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_listing listing;
	df_listing_init(&listing);
	trim_test_fill(&fixture_scratch->index, &listing, test_jpg, 4);

	for (size_t i = 0; i < 4; ++i)
	{
		df_expect_bool_eq(t, true, trim_test_has_thumbnail(&listing, i) && trim_test_has_surface(&listing, i),
		                  "the fixture loaded and staged every thumbnail", __FILE__, __LINE__);
	}
	const size_t blobs = df_item_thumbnail_bytes();
	const size_t surfaces = df_item_thumbnail_surface_bytes();
	df_expect_size_eq(t, trim_test_held_bytes(&listing), blobs, "the store counts the images it holds", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, surfaces > 0, "the store counts the surfaces it holds", __FILE__, __LINE__);
	df_expect_size_eq(t, 4u, df_item_thumbnail_entry_count(), "one entry per item", __FILE__, __LINE__);

	const df_thumb_keep near_start = {&listing, 0, 1, {0, 0}};
	df_expect_bool_eq(t, true, df_item_trim_thumbnails(&near_start, (size_t)1 << 30) > 0,
	                  "surfaces far from the window are let go inside the budget", __FILE__, __LINE__);
	df_expect_size_eq(t, blobs, df_item_thumbnail_bytes(), "every image stays inside the budget", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_thumbnail_surface_bytes() < surfaces, "the surfaces let go are uncounted",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, trim_test_has_surface(&listing, 1),
	                  "a surface within a window's length of the window stays", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, trim_test_has_surface(&listing, 3), "a surface further away goes", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, trim_test_has_thumbnail(&listing, 3), "and its image stays to stage it again", __FILE__,
	                  __LINE__);

	df_item* far = df_listing_at_order(&listing, 3);
	const uint32_t w_before = far->width;
	const uint32_t h_before = far->height;
	const df_thumb_keep window = {&listing, 0, 2, {0, 0}};
	df_expect_bool_eq(t, true, df_item_trim_thumbnails(&window, 1) > 0, "over budget releases images", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, trim_test_has_thumbnail(&listing, 0) && trim_test_has_thumbnail(&listing, 1),
	                  "the window keeps its images over budget", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, trim_test_has_thumbnail(&listing, 2) || trim_test_has_thumbnail(&listing, 3),
	                  "images beyond the window go once the budget is full", __FILE__, __LINE__);
	df_expect_size_eq(t, 2u, df_item_thumbnail_entry_count(), "the entries of released items are removed", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, trim_test_held_bytes(&listing), df_item_thumbnail_bytes(),
	                  "the count follows the entries the trim moved", __FILE__, __LINE__);
	df_expect_u32_eq(t, w_before, far->width, "a release does not reflow the layout", __FILE__, __LINE__);
	df_expect_u32_eq(t, h_before, far->height, "a release does not reflow the layout", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_item_begin_db_thumbnail_query(df_listing_at_order(&listing, 0)) != 0,
	                  "a kept item does not ask again", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_begin_db_thumbnail_query(far) != 0,
	                  "a released item asks the database again when shown", __FILE__, __LINE__);

	df_index_state_scan_listed_item(&fixture_scratch->index, far, true, true);
	df_expect_bool_eq(t, true, trim_test_has_thumbnail(&listing, 3), "and, answered with nothing, reads its file",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 3u, df_item_thumbnail_entry_count(), "the reloaded image is held again", __FILE__, __LINE__);
	df_expect_size_eq(t, trim_test_held_bytes(&listing), df_item_thumbnail_bytes(), "and counted again", __FILE__,
	                  __LINE__);

	df_listing_free(&listing);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// Bug: a trim that took what a view shows, what is selected or what the display draws would flash them back to
// placeholders, and one that kept entries no item needs would let the store grow regardless.
static void should_keep_thumbnails_that_are_shown_selected_or_displayed(dd_test* t)
{
	struct
	{
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		uint8_t orphan_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);
	df_item_clear_thumb_cache_for_tests();

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_listing listing;
	df_listing_init(&listing);
	trim_test_fill(&fixture_scratch->index, &listing, test_jpg, 5);

	// An item loaded outside every listing leaves an entry that no live copy needs.
	const dd_string orphan_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                      dd_slice_of(fixture_scratch->orphan_buf,
	                                                                  sizeof fixture_scratch->orphan_buf));
	test_copy_file(test_jpg, orphan_path);
	df_item orphan = test_load_item(&fixture_scratch->index, orphan_path, true);
	df_expect_bool_eq(t, true, (orphan.flags & DF_ITEM_HAS_THUMBNAIL) != 0, "the fixture loaded the orphan", __FILE__,
	                  __LINE__);
	test_free_item(&orphan);
	df_expect_size_eq(t, 6u, df_item_thumbnail_entry_count(), "one entry per item loaded", __FILE__, __LINE__);

	df_item_select(df_listing_at_order(&listing, 2), true);
	df_item_set_visible(df_listing_at_order(&listing, 3), true);
	const df_thumb_keep keep = {&listing, 0, 1, {df_listing_at_order(&listing, 4)->key, 0}};
	df_expect_bool_eq(t, true, df_item_trim_thumbnails(&keep, 1) > 0, "over budget releases something", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, trim_test_has_thumbnail(&listing, 0) && trim_test_has_surface(&listing, 0),
	                  "the window keeps everything", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, trim_test_has_thumbnail(&listing, 1), "an item nothing holds is let go", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, trim_test_has_thumbnail(&listing, 2) && trim_test_has_surface(&listing, 2),
	                  "a selected item keeps everything", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, trim_test_has_thumbnail(&listing, 3) && trim_test_has_surface(&listing, 3),
	                  "an item a view shows keeps everything", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, trim_test_has_thumbnail(&listing, 4) && trim_test_has_surface(&listing, 4),
	                  "an item the display shows keeps everything", __FILE__, __LINE__);
	df_expect_size_eq(t, 4u, df_item_thumbnail_entry_count(), "the orphan's entry and the released one are removed",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, trim_test_held_bytes(&listing), df_item_thumbnail_bytes(),
	                  "the count follows what is still held", __FILE__, __LINE__);

	const size_t kept = df_item_thumbnail_bytes();
	df_expect_bool_eq(t, false, df_item_thumbnails_need_trim(kept), "a store within its budget needs no trim", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_item_thumbnails_need_trim(kept - 1),
	                  "a store held over budget by what it must keep is not trimmed again until it grows", __FILE__,
	                  __LINE__);

	df_item* released = df_listing_at_order(&listing, 1);
	df_expect_bool_eq(t, true, df_item_begin_db_thumbnail_query(released) != 0, "the released item asks again",
	                  __FILE__, __LINE__);
	df_index_state_scan_listed_item(&fixture_scratch->index, released, true, true);
	const size_t grown = df_item_thumbnail_bytes() - kept;
	df_expect_bool_eq(t, true, grown > 0, "the reload is counted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_item_thumbnails_need_trim(grown * 4),
	                  "a store grown by a quarter of its budget since the trim needs another", __FILE__, __LINE__);

	df_listing_free(&listing);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}
static void should_replan_thumbnails_the_thumbnailing_thread_has_not_reached(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}
	df_location_cache* locations = &fixture_scratch->locations;
	df_index_state* index = &fixture_scratch->index;

	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache_init(locations);
	df_index_state_init(index, locations);

	df_item_set items;
	df_item_set_init(&items);
	make_visible_test_jpegs(index, 3, &items);
	for (size_t i = 0; i < df_item_set_count(&items); ++i)
	{
		(void)df_item_begin_db_thumbnail_query(df_array_at(&items.items, i));
	}

	df_item* a = df_array_at(&items.items, 0);
	df_item* b = df_array_at(&items.items, 1);
	df_item* c = df_array_at(&items.items, 2);
	const int32_t owner = 0;

	df_items_set_live_set_for_test(&items);

	df_array plan1;
	df_array_init(&plan1, sizeof(uint64_t));
	*(uint64_t*)df_array_push(&plan1) = a->key;
	*(uint64_t*)df_array_push(&plan1) = b->key;
	df_index_state_plan_visible_thumbnails(index, &owner, &plan1);
	df_expect_bool_eq(t, true,
	                  (a->thumbnail_state & DF_THUMBNAIL_LOADING) != 0 &&
	                      (b->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "the plan claims what it asks for", __FILE__, __LINE__);

	df_array plan2;
	df_array_init(&plan2, sizeof(uint64_t));
	*(uint64_t*)df_array_push(&plan2) = c->key;
	*(uint64_t*)df_array_push(&plan2) = a->key;
	df_index_state_plan_visible_thumbnails(index, &owner, &plan2);
	df_expect_bool_eq(t, false, (b->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "a request the thumbnailing thread had not reached is handed back", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  (a->thumbnail_state & DF_THUMBNAIL_LOADING) != 0 &&
	                      (c->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "the replacement claims what it wants", __FILE__, __LINE__);
	df_expect_size_eq(t, 1u, df_async_waiting(DF_QUEUE_SCAN_DISPLAYED_ITEMS), "one pump serves both plans", __FILE__,
	                  __LINE__);

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_SCAN_DISPLAYED_ITEMS), "the thumbnailing thread reads",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 2u, df_async_waiting(DF_QUEUE_THUMBNAIL_DECODE),
	                  "each still read is handed to a decode thread", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_DECODE), "the first read decodes", __FILE__,
	                  __LINE__);
	(void)df_async_drain_ui(1024);
	df_expect_bool_eq(t, true, (c->flags & DF_ITEM_HAS_THUMBNAIL) != 0 && (a->flags & DF_ITEM_HAS_THUMBNAIL) == 0,
	                  "files are read in the order the new viewport wants", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_DECODE), "the second read decodes", __FILE__,
	                  __LINE__);
	(void)df_async_drain_ui(1024);
	df_expect_bool_eq(t, true, (a->flags & DF_ITEM_HAS_THUMBNAIL) != 0,
	                  "the item kept by the replacement gets its thumbnail", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  (a->thumbnail_state & DF_THUMBNAIL_LOADING) != 0 ||
	                      (c->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "completion releases each claim", __FILE__, __LINE__);
	df_expect_bool_eq(t, false,
	                  (b->flags & DF_ITEM_HAS_THUMBNAIL) != 0 || (b->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "nothing is read for an item no longer wanted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  (a->thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0 &&
	                      (c->thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
	                  "an item takes the surface its thumbnail was encoded from", __FILE__, __LINE__);
	df_expect_size_eq(t, 0u, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE), "so nothing decodes it again", __FILE__,
	                  __LINE__);

	df_items_set_live_set_for_test(NULL);
	df_array_free(&plan2);
	df_array_free(&plan1);
	df_item_set_free(&items);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(index);
	df_location_cache_free(locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
	df_async_set_mode(DF_ASYNC_INLINE);
}

static void should_hold_thumbnail_scans_until_the_database_answers(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_index_folder* f = df_index_folder_make(1, 0);
	f->path = df_intern(df_cs("c:\\"));
	f->name = df_intern(df_cs("c:"));
	df_index_folder_files_to_fill(f)[0].name = df_interned_of(df_cs("held.jpg"));
	df_index_folder_files_to_fill(f)[0].ft = df_files_file_type_from_name(df_cs("held.jpg"));
	df_item item;
	df_item_init_file(&item, f, &f->files[0]);
	const uint64_t generation = df_item_begin_db_thumbnail_query(&item);
	df_item_set_db_thumbnail_query_in_flight(&item, true);
	df_item_set_visible(&item, true);

	// Renamed while its query was in flight, so the answer comes back under the name it was asked by.
	df_index_folder* rf = df_index_folder_make(1, 0);
	rf->path = df_intern(df_cs("c:\\"));
	rf->name = df_intern(df_cs("c:"));
	df_index_folder_files_to_fill(rf)[0].name = df_interned_of(df_cs("renamed.jpg"));
	df_index_folder_files_to_fill(rf)[0].ft = df_files_file_type_from_name(df_cs("renamed.jpg"));
	df_item renamed;
	df_item_init_file(&renamed, rf, &rf->files[0]);
	const uint64_t renamed_generation = df_item_begin_db_thumbnail_query(&renamed);
	df_item_set_db_thumbnail_query_in_flight(&renamed, true);

	df_item* live_items[2] = {&item, &renamed};
	df_items_set_live_for_test(live_items, 2);

	const int32_t owner = 0;
	df_array plan;
	df_array_init(&plan, sizeof(uint64_t));
	*(uint64_t*)df_array_push(&plan) = item.key;
	df_index_state_plan_visible_thumbnails(&index, &owner, &plan);
	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "an item the database has not answered stays out of the plan", __FILE__, __LINE__);
	df_expect_size_eq(t, 0u, df_async_waiting(DF_QUEUE_SCAN_DISPLAYED_ITEMS), "and nothing is read for it", __FILE__,
	                  __LINE__);

	df_array results;
	df_array_init(&results, sizeof(df_thumbnail_result));
	df_thumbnail_result* r = (df_thumbnail_result*)df_array_push(&results);
	memset(r, 0, sizeof *r);
	r->item_key = item.key;
	r->path = df_intern(df_cs("c:\\held.jpg"));
	r->generation = generation;
	df_thumbnail_result* r2 = (df_thumbnail_result*)df_array_push(&results);
	memset(r2, 0, sizeof *r2);
	r2->item_key = renamed.key;
	r2->path = df_intern(df_cs("c:\\before-rename.jpg"));
	r2->generation = renamed_generation;
	df_async_refuse_ui_for_tests(true);
	df_index_state_publish_thumbnails(&index, &results, false);
	df_async_refuse_ui_for_tests(false);
	(void)df_async_drain(1024);

	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_DB_QUERY_IN_FLIGHT) != 0,
	                  "an answer that found nothing releases the item", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (renamed.thumbnail_state & DF_THUMBNAIL_DB_QUERY_IN_FLIGHT) != 0,
	                  "an answer to an item renamed since it asked still releases it", __FILE__, __LINE__);

	df_index_state_extend_visible_thumbnails(&index, &plan);
	df_expect_bool_eq(t, true, (item.thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "an item the database lacks is planned once it has answered", __FILE__, __LINE__);
	df_expect_size_eq(t, 1u, df_async_waiting(DF_QUEUE_SCAN_DISPLAYED_ITEMS), "and read on the thumbnailing thread",
	                  __FILE__, __LINE__);

	const int32_t other = 0;
	df_index_state_clear_visible_thumbnails(&index, &other);
	df_expect_bool_eq(t, true, (item.thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "another view's departure leaves the plan alone", __FILE__, __LINE__);
	df_index_state_clear_visible_thumbnails(&index, &owner);
	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "the owner's departure hands back what was not reached", __FILE__, __LINE__);

	(void)df_async_drain(1024);
	df_items_set_live_for_test(NULL, 0);
	df_array_free(&results);
	df_array_free(&plan);
	df_index_folder_release(rf);
	df_index_folder_release(f);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(DF_ASYNC_INLINE);
}

// A busy collection can fill the UI mailbox while video thumbnails finish.
static void should_deliver_thumbnail_after_mailbox_refusal(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_index_folder* folder = df_index_folder_make(1, 0);
	folder->path = df_intern(df_cs("c:\\"));
	df_index_file* file = df_index_folder_files_to_fill(folder);
	file->name = df_interned_of(df_cs("thumbnail.mp4"));
	file->ft = df_files_file_type_from_name(df_interned_text(file->name));
	df_item item;
	df_item_init_file(&item, folder, file);
	df_item* live[] = {&item};
	df_items_set_live_for_test(live, 1);
	const uint64_t generation = df_item_begin_thumbnail_load(&item);

	df_image* image = texture_test_image(40, 24);
	df_encoded_image* thumbnail = df_save_png(image, NULL, NULL, NULL);
	df_expect_bool_eq(t, true, thumbnail != NULL, "the completion has a thumbnail", __FILE__, __LINE__);
	df_async_refuse_ui_for_tests(true);
	df_index_state_publish_thumbnail(&index, item.key, df_cs("c:\\thumbnail.mp4"), thumbnail, NULL, 1, generation,
	                                 false, false, NULL);
	df_encoded_image_release(thumbnail);
	df_image_release(image);
	df_async_refuse_ui_for_tests(false);
	(void)df_async_drain_ui(1024);

	df_expect_bool_eq(t, true, (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0,
	                  "the completed thumbnail survives a full mailbox", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "delivery releases the loading claim", __FILE__, __LINE__);

	df_items_set_live_for_test(NULL, 0);
	df_item_clear_thumb_cache_for_tests();
	df_index_folder_release(folder);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(DF_ASYNC_INLINE);
}

static void should_plan_answered_thumbnails_in_the_views_order(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	uint8_t idx_buf[DF_PATH_CAP];
	const dd_string index_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(idx_buf, sizeof idx_buf));
	df_database db;
	df_database_init(&db, &index);
	const dd_string db_stem = sys_path_file_name(index_path);
	const dd_string db_ext = sys_path_extension(db_stem);
	const dd_string db_name = dd_string_make(db_stem.p, db_stem.len - db_ext.len);
	(void)df_database_open(&db, sys_path_folder(index_path), db_name, NULL);
	df_async_set_test_database(&db);

	df_item_set items;
	df_item_set_init(&items);
	make_visible_test_jpegs(&index, 2, &items);
	df_item* on_screen = df_array_at(&items.items, 0);
	df_item* off_screen = df_array_at(&items.items, 1);
	(void)df_item_begin_db_thumbnail_query(off_screen);

	df_items_set_live_set_for_test(&items);

	const int32_t owner = 0;
	df_array ordered;
	df_array_init(&ordered, sizeof(uint64_t));
	*(uint64_t*)df_array_push(&ordered) = on_screen->key;
	*(uint64_t*)df_array_push(&ordered) = off_screen->key;
	df_index_state_load_visible_thumbnails(&index, &owner, &ordered);
	df_expect_bool_eq(t, true, (off_screen->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "an answered item is planned at once", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, (on_screen->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "one the database has yet to answer waits for it", __FILE__, __LINE__);

	(void)df_async_run_next(DF_QUEUE_DATABASE);
	(void)df_async_drain_ui(1024);
	df_expect_bool_eq(t, true, (on_screen->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "the answer, nothing cached, plans it", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_SCAN_DISPLAYED_ITEMS), "the thumbnailing thread reads",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_DECODE), "the first read decodes", __FILE__,
	                  __LINE__);
	(void)df_async_drain_ui(1024);
	df_expect_bool_eq(t, true,
	                  (on_screen->flags & DF_ITEM_HAS_THUMBNAIL) != 0 &&
	                      (off_screen->flags & DF_ITEM_HAS_THUMBNAIL) == 0,
	                  "the item on screen is read ahead of the one the plan already held", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_DECODE), "the second read decodes", __FILE__,
	                  __LINE__);
	(void)df_async_drain_ui(1024);
	df_expect_bool_eq(t, true, (off_screen->flags & DF_ITEM_HAS_THUMBNAIL) != 0, "and the other follows", __FILE__,
	                  __LINE__);

	df_items_set_live_set_for_test(NULL);
	df_async_set_test_database(NULL);
	df_array_free(&ordered);
	df_item_set_free(&items);
	df_item_clear_thumb_cache_for_tests();
	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(DF_ASYNC_INLINE);
}

static void should_read_from_source_what_the_database_could_not_be_asked(dd_test* t)
{
	// No test database: the query is lost as it is posted, as one is when the database's queue is full.
	struct
	{
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}
	df_location_cache* locations = &fixture_scratch->locations;
	df_index_state* index = &fixture_scratch->index;

	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache_init(locations);
	df_index_state_init(index, locations);

	df_item_set items;
	df_item_set_init(&items);
	make_visible_test_jpegs(index, 1, &items);
	df_item* item = df_array_at(&items.items, 0);
	df_items_set_live_set_for_test(&items);

	const int32_t owner = 0;
	df_array ordered;
	df_array_init(&ordered, sizeof(uint64_t));
	*(uint64_t*)df_array_push(&ordered) = item->key;
	df_index_state_load_visible_thumbnails(index, &owner, &ordered);
	df_expect_bool_eq(t, false, (item->thumbnail_state & DF_THUMBNAIL_DB_QUERY_IN_FLIGHT) != 0,
	                  "a query the database never took releases its item", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (item->thumbnail_state & DF_THUMBNAIL_LOADING) != 0, "which is planned at once",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 1u, df_async_waiting(DF_QUEUE_SCAN_DISPLAYED_ITEMS), "and read from its file", __FILE__,
	                  __LINE__);

	df_items_set_live_set_for_test(NULL);
	df_array_free(&ordered);
	df_item_set_free(&items);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(index);
	df_location_cache_free(locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
	df_async_set_mode(DF_ASYNC_INLINE);
}

static void should_regroup_once_the_visible_plan_is_done(dd_test* t)
{
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_item_set items;
	df_item_set_init(&items);
	make_visible_test_jpegs(&index, 2, &items);
	df_array ordered;
	df_array_init(&ordered, sizeof(uint64_t));
	for (size_t i = 0; i < df_item_set_count(&items); ++i)
	{
		df_item* it = df_array_at(&items.items, i);
		(void)df_item_begin_db_thumbnail_query(it);
		*(uint64_t*)df_array_push(&ordered) = it->key;
	}

	df_items_set_live_set_for_test(&items);
	const int32_t owner = 0;
	df_index_state_plan_visible_thumbnails(&index, &owner, &ordered);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_SCAN_DISPLAYED_ITEMS), "the thumbnailing thread reads both",
	                  __FILE__, __LINE__);
	df_view_test_clear_invalidated();

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_DECODE), "the first read decodes", __FILE__,
	                  __LINE__);
	(void)df_async_drain_ui(1024);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_INDEX_SUMMARY),
	                  "its scan refreshed the item's metadata", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_test_was_invalidated(DF_VIEW_INVALID_GROUP_LAYOUT),
	                  "but the listing waits for the other", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_DECODE), "the second read decodes", __FILE__,
	                  __LINE__);
	(void)df_async_drain_ui(1024);
	df_expect_bool_eq(t, true, df_view_test_was_invalidated(DF_VIEW_INVALID_GROUP_LAYOUT),
	                  "and regroups once the last is done", __FILE__, __LINE__);

	df_items_set_live_set_for_test(NULL);
	df_array_free(&ordered);
	df_item_set_free(&items);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(DF_ASYNC_INLINE);
}

static void should_retain_undisplayed_images_by_form(dd_test* t)
{
	struct
	{
		df_location_cache locations;
		df_index_state index;
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t jpeg_src_buf[DF_PATH_CAP];
		uint8_t heif_dir_buf[DF_PATH_CAP];
		uint8_t heif_src_buf[DF_PATH_CAP];
		uint8_t jpeg_buf[DF_PATH_CAP];
		uint8_t heif_buf[DF_PATH_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);
	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string jpeg_src = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->jpeg_src_buf,
	                                                    sizeof fixture_scratch->jpeg_src_buf));
	const dd_string heif_dir = test_combine(src_folder, df_cs("excluded1"),
	                                        dd_slice_of(fixture_scratch->heif_dir_buf,
	                                                    sizeof fixture_scratch->heif_dir_buf));
	const dd_string heif_src = test_combine(heif_dir, df_cs("melnik-rotated.heic"),
	                                        dd_slice_of(fixture_scratch->heif_src_buf,
	                                                    sizeof fixture_scratch->heif_src_buf));
	const dd_string jpeg_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->jpeg_buf,
	                                                                               sizeof fixture_scratch->jpeg_buf));
	const dd_string heif_path = df_test_temps_next_path(df_cs(".heic"), dd_slice_of(fixture_scratch->heif_buf,
	                                                                                sizeof fixture_scratch->heif_buf));
	test_copy_file(jpeg_src, jpeg_path);
	test_copy_file(heif_src, heif_path);

	df_item jpeg_item = test_load_item(&fixture_scratch->index, jpeg_path, true);
	df_item heif_item = test_load_item(&fixture_scratch->index, heif_path, true);
	df_texture_state* encoded = df_texture_state_create(&jpeg_item);
	df_texture_state* surface_only = df_texture_state_create(&heif_item);

	df_texture_state_load_image(encoded, &jpeg_item);
	df_texture_state_load_image(surface_only, &heif_item);

	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&encoded->loaded), "jpeg loaded", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&surface_only->loaded), "heif loaded", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)df_texture_state_retained_decoded_bytes(encoded),
	                 "a jpeg holds no decoded pixels before it is drawn", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_texture_state_retained_decoded_bytes(surface_only) > 0,
	                  "a heif decodes straight to a surface, so its pixels are its only representation", __FILE__,
	                  __LINE__);

	df_texture_state_release_decoded_surfaces(encoded, NULL);
	df_texture_state_release_decoded_surfaces(surface_only, NULL);

	df_expect_i32_eq(t, 0, (int32_t)df_texture_state_retained_decoded_bytes(encoded), "the jpeg keeps nothing decoded",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_texture_state_retained_decoded_bytes(surface_only) > 0,
	                  "the heif keeps the surface it cannot cheaply rebuild", __FILE__, __LINE__);

	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&encoded->loaded), "release keeps the jpeg loaded",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_file_load_result_is_empty(&surface_only->loaded), "release keeps the heif loaded",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, encoded->photo_loaded, "release does not re-arm a file load", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, surface_only->photo_loaded, "release does not re-arm a file load", __FILE__, __LINE__);

	df_texture_state_release(encoded);
	df_texture_state_release(surface_only);
	test_free_item(&jpeg_item);
	test_free_item(&heif_item);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_preserve_metadata_when_dehydrated(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
		char online_tags[DF_LINE_CAP];
		char offline_tags[DF_LINE_CAP];
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_item item = test_load_item(&fixture_scratch->index, file_path, true);
	const df_item_metadata* online_md = df_item_metadata_of(&item);
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->online_tags, sizeof fixture_scratch->online_tags),
	                   online_md != NULL ? df_interned_text(online_md->tags) : df_string_empty());
	const uint8_t online_status = item.online_status;
	const bool online_has_crc = item.crc32c != 0;

	dd_string target = file_path;
	df_test_set_offline_predicate(match_single_path_offline, &target);
	df_item_set to_rescan;
	df_item_set_init(&to_rescan);
	(void)df_item_set_add(&to_rescan, &item);
	df_items_set_live_set_for_test(&to_rescan);
	df_index_state_scan_items(&fixture_scratch->index, &to_rescan, true, true, false, false, &df_test_cancel,
	                          df_test_cancel_gen, false);
	df_items_set_live_set_for_test(NULL);
	df_test_set_offline_predicate(NULL, NULL);

	const df_item* dehydrated = df_item_set_at(&to_rescan, 0);
	const df_item_metadata* offline_md = df_item_metadata_of(dehydrated);
	(void)df_text_copy(dd_slice_of((uint8_t*)fixture_scratch->offline_tags, sizeof fixture_scratch->offline_tags),
	                   offline_md != NULL ? df_interned_text(offline_md->tags) : df_string_empty());
	const uint8_t offline_status = dehydrated->online_status;
	const bool offline_has_crc = dehydrated->crc32c != 0;

	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_DISK, (int32_t)online_status, "online after full scan", __FILE__,
	                 __LINE__);
	df_expect_text_ieq(t, df_cs("key1 key2 key3"), df_cs(fixture_scratch->online_tags), "tags read while online",
	                   __FILE__, __LINE__);
	df_expect_bool_eq(t, true, online_has_crc, "content hash computed while online", __FILE__, __LINE__);

	df_expect_i32_eq(t, (int32_t)DF_ITEM_ONLINE_STATUS_OFFLINE, (int32_t)offline_status, "offline after dehydration",
	                 __FILE__, __LINE__);
	if (sys_environment_facts_now().family == SYS_FAMILY_WINDOWS)
	{
		df_expect_text_ieq(t, df_cs("key1 key2 key3"), df_cs(fixture_scratch->offline_tags),
		                   "tags preserved after dehydration (no re-scan)", __FILE__, __LINE__);
	}
	df_expect_bool_eq(t, true, offline_has_crc, "content hash preserved after dehydration", __FILE__, __LINE__);

	df_item_set_free(&to_rescan);
	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

typedef struct two_paths_ctx
{
	dd_string a;
	dd_string b;
} two_paths_ctx;

static bool match_two_paths_offline(void* raw, dd_string p)
{
	const two_paths_ctx* c = (const two_paths_ctx*)raw;
	return df_text_ieq(p, c->a) || df_text_ieq(p, c->b);
}

static void should_fetch_shell_thumbnail_only_for_offline_visible(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t hidden_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string hidden_path = df_test_temps_next_path(df_cs(".jpg"),
	                                                      dd_slice_of(fixture_scratch->hidden_buf,
	                                                                  sizeof fixture_scratch->hidden_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);
	test_copy_file(test_jpg, hidden_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	two_paths_ctx two = {file_path, hidden_path};
	df_test_set_offline_predicate(match_two_paths_offline, &two);
	df_item item = test_load_item(&fixture_scratch->index, file_path, true);
	df_item hidden = test_load_item(&fixture_scratch->index, hidden_path, true);
	(void)df_item_begin_db_thumbnail_query(&item);
	(void)df_item_begin_db_thumbnail_query(&hidden);

	const bool offline_wants_normal = df_item_should_load_thumbnail(&item, (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0);
	const bool offline_wants_shell = df_item_should_load_shell_thumbnail(&item,
	                                                                     (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0);

	df_item_set_visible(&item, true);
	df_item_set_visible(&hidden, false);

	df_item_set to_load;
	df_item_set_init(&to_load);
	(void)df_item_set_add(&to_load, &item);
	(void)df_item_set_add(&to_load, &hidden);
	df_items_set_live_set_for_test(&to_load);
	df_index_state_queue_scan_offline_thumbnails(&fixture_scratch->index, &to_load, true, 0);
	df_items_set_live_set_for_test(NULL);

	const df_item* item_after = df_item_set_at(&to_load, 0);
	const df_item* hidden_after = df_item_set_at(&to_load, 1);
	const bool pending_after = (item_after->thumbnail_state & DF_THUMBNAIL_SHELL_PENDING) != 0;
	const bool has_thumb_after = (item_after->flags & DF_ITEM_HAS_THUMBNAIL) != 0;
	const bool failed_after = (item_after->thumbnail_state & DF_THUMBNAIL_LOAD_FAILED) != 0;
	const bool retry_after = (item_after->thumbnail_state & DF_THUMBNAIL_SHELL_RETRY_PENDING) != 0;
	const bool wants_shell_after = df_item_should_load_shell_thumbnail(item_after, has_thumb_after);
	const bool hidden_pending_after = (hidden_after->thumbnail_state & DF_THUMBNAIL_SHELL_PENDING) != 0;
	const bool hidden_retry_after = (hidden_after->thumbnail_state & DF_THUMBNAIL_SHELL_RETRY_PENDING) != 0;
	const bool hidden_still_eligible = df_item_should_load_shell_thumbnail(hidden_after, (hidden_after->flags &
	                                                                                      DF_ITEM_HAS_THUMBNAIL) != 0);
	const bool hidden_has_thumb = (hidden_after->flags & DF_ITEM_HAS_THUMBNAIL) != 0;

	df_test_set_offline_predicate(NULL, NULL);
	df_item online_item = test_load_item(&fixture_scratch->index, file_path, true);
	(void)df_item_begin_db_thumbnail_query(&online_item);
	const bool online_wants_shell = df_item_should_load_shell_thumbnail(&online_item, (online_item.flags &
	                                                                                   DF_ITEM_HAS_THUMBNAIL) != 0);

	df_expect_bool_eq(t, false, offline_wants_normal, "offline item never uses the hydrating thumbnail scan", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, offline_wants_shell, "offline visible item requests a shell thumbnail", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, pending_after, "shell-thumbnail pending flag cleared after the fetch attempt", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)has_thumb_after + (int32_t)failed_after + (int32_t)retry_after,
	                 "one fetch either publishes, fails conclusively, or schedules a retry", __FILE__, __LINE__);
	df_expect_bool_eq(t, retry_after, wants_shell_after,
	                  "only a provider that is still pending leaves the fetched item eligible", __FILE__, __LINE__);
	df_expect_i32_eq(t, retry_after ? 1 : 0, (int32_t)item_after->shell_retry_count,
	                 "the first pending response spends one retry", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, hidden_pending_after, "off-screen item pending flag cleared (abandoned, not stuck)",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, hidden_retry_after, "off-screen item does not schedule a provider retry", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, hidden_still_eligible,
	                  "off-screen item skipped by the fetcher stays eligible for when it scrolls in", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, hidden_has_thumb, "off-screen item is not fetched", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, online_wants_shell, "hydrated (online) item does not use the shell thumbnail path",
	                  __FILE__, __LINE__);

	df_item_set_free(&to_load);
	test_free_item(&online_item);
	test_free_item(&item);
	test_free_item(&hidden);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_bound_shell_thumbnail_retries(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	dd_string target = file_path;
	df_test_set_offline_predicate(match_single_path_offline, &target);
	df_item item = test_load_item(&fixture_scratch->index, file_path, true);
	df_test_set_offline_predicate(NULL, NULL);
	(void)df_item_begin_db_thumbnail_query(&item);
	df_item_set_visible(&item, true);

	for (int32_t i = 0; i < (int32_t)DF_MAX_SHELL_THUMBNAIL_RETRIES * 2; ++i)
	{
		df_item_set_shell_thumbnail_retry_pending(&item, true, false);
		df_item_set_shell_thumbnail_retry_pending(&item, false, true);
	}

	const bool eligible_after_abandons = df_item_should_load_shell_thumbnail(&item,
	                                                                         (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0);

	int32_t armed = 0;
	int32_t responses = 0;
	while (df_item_should_load_shell_thumbnail(&item, (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0) &&
	       responses < (int32_t)DF_MAX_SHELL_THUMBNAIL_RETRIES * 4)
	{
		responses += 1;
		df_item_set_shell_thumbnail_retry_pending(&item, true, true);
		if ((item.thumbnail_state & DF_THUMBNAIL_SHELL_RETRY_PENDING) != 0)
		{
			armed += 1;
		}
		df_item_set_shell_thumbnail_retry_pending(&item, false, true);
	}

	const bool eligible_after_cap = df_item_should_load_shell_thumbnail(&item,
	                                                                    (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0);
	const bool failed_after_cap = (item.thumbnail_state & DF_THUMBNAIL_LOAD_FAILED) != 0;
	const bool has_thumb = (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0;

	df_expect_bool_eq(t, true, eligible_after_abandons, "abandoned batches re-arm without spending an attempt",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_MAX_SHELL_THUMBNAIL_RETRIES, armed, "provider retries are bounded", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, eligible_after_cap, "item stops asking the provider after the last attempt", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, failed_after_cap, "item settles on its file-type placeholder", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, has_thumb, "no thumbnail was invented for the item", __FILE__, __LINE__);

	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_discard_stale_thumbnail_surface(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string file_path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(fixture_scratch->file_buf,
	                                                                               sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);
	df_item item = test_load_item(&fixture_scratch->index, file_path, true);
	df_expect_bool_eq(t, true, (item.flags & DF_ITEM_HAS_THUMBNAIL) != 0, "scan produced encoded thumbnail", __FILE__,
	                  __LINE__);
	df_item_clear_cached_surface(&item, NULL);
	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
	                  "test reset the decoded surface cache", __FILE__, __LINE__);

	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_item* live_p = &item;
	df_items_set_live_for_test(&live_p, 1);
	df_item_stage_thumbnail_surface(&item, false);

	item.flags &= ~(uint32_t)DF_ITEM_HAS_THUMBNAIL;
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE), "a decode was queued", __FILE__, __LINE__);
	(void)df_async_drain(1024);
	df_items_set_live_for_test(NULL, 0);

	df_expect_bool_eq(t, false, (item.thumbnail_state & DF_THUMBNAIL_SURFACE_CACHED) != 0,
	                  "stale surface was discarded", __FILE__, __LINE__);

	test_free_item(&item);
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	df_async_set_mode(DF_ASYNC_INLINE);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void should_rescan_collection_after_forgetting_cache(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("rebuild"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string file_path = test_combine(folder, df_cs("item.jpg"),
	                                         dd_slice_of(fixture_scratch->file_buf, sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(folder);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen);

	df_index_file scanned;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &scanned);
	df_expect_bool_eq(t, true, df_date_is_valid(scanned.metadata_scanned), "first scan stamped the item", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, scanned.has_metadata, "first scan cached metadata", __FILE__, __LINE__);

	df_index_state_forget_cached_metadata(&fixture_scratch->index);

	df_index_file forgotten;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &forgotten);
	df_expect_bool_eq(t, false, df_date_is_valid(forgotten.metadata_scanned), "reset clears the scan timestamp",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, forgotten.has_metadata, "reset keeps the metadata payload so index-only values survive",
	                  __FILE__, __LINE__);

	df_index_state_scan_uncached(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen);

	df_index_file rescanned;
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &rescanned);
	df_expect_bool_eq(t, true, df_date_is_valid(rescanned.metadata_scanned), "the collection is re-read after a reset",
	                  __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

static void collect_face_candidate_fn(void* ctx, dd_string path, const df_index_file* file, bool video)
{
	(void)file;
	(void)video;
	df_array* photos = (df_array*)ctx;
	*(dd_string*)df_array_push(photos) = path;
}

// An agent asked item_info about a file Convert had just written and was answered from the index's record of it: one
// the index had listed but not yet read, without even the picture's size. A record answers only once it has been read.
static void should_find_a_file_s_record_only_once_it_has_been_read(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t test_jpg_buf[DF_PATH_CAP];
		uint8_t missing_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* fixture_scratch = dd_alloc(t->alloc, sizeof *fixture_scratch);
	if (!DD_EXPECT(t, fixture_scratch != NULL))
	{
		return;
	}

	df_async_set_mode(DF_ASYNC_INLINE);

	const dd_string folder = df_test_temps_next_folder(df_cs("scanned-record"),
	                                                   dd_slice_of(fixture_scratch->folder_buf,
	                                                               sizeof fixture_scratch->folder_buf));
	const dd_string file_path = test_combine(folder, df_cs("item.jpg"),
	                                         dd_slice_of(fixture_scratch->file_buf, sizeof fixture_scratch->file_buf));
	const dd_string src_folder = df_test_files_folder(
		dd_slice_of(fixture_scratch->src_buf, sizeof fixture_scratch->src_buf));
	const dd_string test_jpg = test_combine(src_folder, df_cs("Test.jpg"),
	                                        dd_slice_of(fixture_scratch->test_jpg_buf,
	                                                    sizeof fixture_scratch->test_jpg_buf));
	test_copy_file(test_jpg, file_path);

	df_location_cache_init(&fixture_scratch->locations);
	df_index_state_init(&fixture_scratch->index, &fixture_scratch->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(folder);
	df_index_state_index_roots(&fixture_scratch->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen, true);

	df_index_file listed;
	df_index_file unread;
	memset(&listed, 0, sizeof listed);
	memset(&unread, 0, sizeof unread);
	(void)df_index_state_find_item(&fixture_scratch->index, file_path, &listed);
	(void)df_index_state_find_scanned_item(&fixture_scratch->index, file_path, &unread);

	df_array candidates;
	df_array_init(&candidates, sizeof(dd_string));
	df_index_state_visit_collection_pictures(&fixture_scratch->index, true, true, collect_face_candidate_fn,
	                                         &candidates);

	df_expect_bool_eq(t, true, listed.ft != NULL, "the folder lists the file", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, unread.ft == NULL, "which has not been read", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, candidates.count == 0, "discovery alone does not let face search read it", __FILE__,
	                  __LINE__);

	df_index_state_scan_uncached(&fixture_scratch->index, &df_test_cancel, df_test_cancel_gen);

	df_index_file scanned;
	memset(&scanned, 0, sizeof scanned);
	(void)df_index_state_find_scanned_item(&fixture_scratch->index, file_path, &scanned);
	df_array_clear(&candidates);
	df_index_state_visit_collection_pictures(&fixture_scratch->index, true, true, collect_face_candidate_fn,
	                                         &candidates);

	df_expect_bool_eq(t, true, scanned.ft != NULL, "once it has, its record answers", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, scanned.has_metadata, "with what was read", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  candidates.count == 1 && df_text_ieq(*(const dd_string*)df_array_at(&candidates, 0), file_path),
	                  "the completed metadata makes the photo eligible", __FILE__, __LINE__);

	df_index_file missing;
	memset(&missing, 0, sizeof missing);
	(void)df_index_state_find_scanned_item(&fixture_scratch->index,
	                                       test_combine(folder, df_cs("missing.jpg"),
	                                                    dd_slice_of(fixture_scratch->missing_buf,
	                                                                sizeof fixture_scratch->missing_buf)),
	                                       &missing);
	df_expect_bool_eq(t, true, missing.ft == NULL, "and a file the index does not hold has none", __FILE__, __LINE__);

	df_index_state_forget_cached_metadata(&fixture_scratch->index);
	df_array_clear(&candidates);
	df_index_state_visit_collection_pictures(&fixture_scratch->index, true, true, collect_face_candidate_fn,
	                                         &candidates);
	df_expect_bool_eq(t, true, candidates.count == 0, "face search waits again when the metadata needs rereading",
	                  __FILE__, __LINE__);

	df_array_free(&candidates);
	df_index_roots_free(&roots);
	df_index_state_free(&fixture_scratch->index);
	df_location_cache_free(&fixture_scratch->locations);
	dd_free(t->alloc, fixture_scratch, sizeof *fixture_scratch);
}

// An item taken without a place takes the one taken nearest it in time, before or after it, but only within the gap,
// and the earlier of two as near; those that share one are a group, in the order they were taken.
static void should_suggest_places_from_the_items_taken_nearest_in_time(dd_test* t)
{
	const dd_string pompei = df_intern(df_cs("C:\\a\\pompei.jpg"));
	const dd_string naples = df_intern(df_cs("C:\\a\\naples.jpg"));
	const dd_string first = df_intern(df_cs("C:\\b\\1.jpg"));
	const dd_string second = df_intern(df_cs("C:\\b\\2.jpg"));
	const dd_string third = df_intern(df_cs("C:\\b\\3.jpg"));
	const dd_string between = df_intern(df_cs("C:\\b\\between.jpg"));

	df_array located;
	df_array_init(&located, sizeof(df_dated_location));
	*(df_dated_location*)df_array_push(&located) = (df_dated_location){test_make_date(2019, 7, 3, 10, 0, 0),
	                                                                   df_gps_make(40.75, 14.48), pompei};
	*(df_dated_location*)df_array_push(&located) = (df_dated_location){test_make_date(2019, 7, 3, 12, 0, 0),
	                                                                   df_gps_make(40.85, 14.26), naples};

	df_array unplaced;
	df_array_init(&unplaced, sizeof(df_unplaced_item));
	*(df_unplaced_item*)df_array_push(&unplaced) = (df_unplaced_item){third, test_make_date(2019, 7, 3, 11, 50, 0), 0};
	*(df_unplaced_item*)df_array_push(&unplaced) = (df_unplaced_item){first, test_make_date(2019, 7, 3, 9, 55, 0), 0};
	*(df_unplaced_item*)df_array_push(&unplaced) = (df_unplaced_item){second, test_make_date(2019, 7, 3, 10, 10, 0), 0};
	*(df_unplaced_item*)df_array_push(&unplaced) = (df_unplaced_item){between, test_make_date(2019, 7, 3, 11, 0, 0), 0};

	df_array groups;
	df_array_init(&groups, sizeof(df_location_suggestion));
	(void)df_suggest_locations(&unplaced, &located, 15 * 60, &groups);

	df_expect_size_eq(t, 2u, groups.count, "two items lend their places", __FILE__, __LINE__);
	if (groups.count >= 2)
	{
		const df_location_suggestion* g0 = (const df_location_suggestion*)df_array_at(&groups, 0);
		const df_location_suggestion* g1 = (const df_location_suggestion*)df_array_at(&groups, 1);
		df_expect_text_ieq(t, pompei, g0->located.path, "the first to the items taken nearest it", __FILE__, __LINE__);
		df_expect_size_eq(t, 2u, g0->items.count, "both the earlier and the later item", __FILE__, __LINE__);
		if (g0->items.count >= 2)
		{
			const df_unplaced_item* u0 = (const df_unplaced_item*)df_array_at(&g0->items, 0);
			const df_unplaced_item* u1 = (const df_unplaced_item*)df_array_at(&g0->items, 1);
			df_expect_text_ieq(t, first, u0->path, "the group is in the order they were taken", __FILE__, __LINE__);
			df_expect_i32_eq(t, 300, (int32_t)u0->gap_s, "five minutes after the first", __FILE__, __LINE__);
			df_expect_text_ieq(t, second, u1->path, "second item", __FILE__, __LINE__);
			df_expect_i32_eq(t, -600, (int32_t)u1->gap_s, "and ten minutes before the second", __FILE__, __LINE__);
		}
		df_expect_text_ieq(t, naples, g1->located.path, "and the second to its neighbour", __FILE__, __LINE__);
		df_expect_size_eq(t, 1u, g1->items.count, "an hour from either is too far", __FILE__, __LINE__);
		if (g1->items.count >= 1)
		{
			const df_unplaced_item* u0 = (const df_unplaced_item*)df_array_at(&g1->items, 0);
			df_expect_text_ieq(t, third, u0->path, "ten minutes is near enough", __FILE__, __LINE__);
		}
	}

	for (size_t i = 0; i < groups.count; ++i)
	{
		df_location_suggestion_free((df_location_suggestion*)df_array_at(&groups, i));
	}
	df_array_clear(&groups);

	df_array_clear(&unplaced);
	*(df_unplaced_item*)df_array_push(&unplaced) = (df_unplaced_item){between, test_make_date(2019, 7, 3, 11, 0, 0), 0};
	(void)df_suggest_locations(&unplaced, &located, 60 * 60, &groups);
	df_expect_size_eq(t, 1u, groups.count, "within an hour of both", __FILE__, __LINE__);
	if (groups.count >= 1)
	{
		const df_location_suggestion* g0 = (const df_location_suggestion*)df_array_at(&groups, 0);
		const df_unplaced_item* u0 = (const df_unplaced_item*)df_array_at(&g0->items, 0);
		df_expect_i32_eq(t, -3600, (int32_t)u0->gap_s, "it takes the place taken before it", __FILE__, __LINE__);
	}

	for (size_t i = 0; i < groups.count; ++i)
	{
		df_location_suggestion_free((df_location_suggestion*)df_array_at(&groups, i));
	}
	df_array_free(&groups);
	df_array_free(&unplaced);
	df_array_free(&located);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case df_test_index_2_cases[] = {
	{"Should find word prefix range", should_find_word_prefix_range},
	{"Should encode postings", should_encode_postings},
	{"Should query inverted index", should_query_inverted_index},
	{"Should query trigram index", should_query_trigram_index},
	{"Should hold document sets", should_hold_document_sets},
	{"Should combine sets as the matcher combines answers", should_combine_sets_as_the_matcher_combines_answers},
	{"Should answer searches from the search index as a scan does",
     should_answer_searches_from_the_search_index_as_a_scan_does},
	{"Should leave out a folder through the search index as a scan does",
     should_leave_out_a_folder_through_the_search_index_as_a_scan_does},
	{"Should confirm what the trigram index suggests", should_confirm_what_the_trigram_index_suggests},
	{"Should find the face book's names through the search index as a scan does",
     should_find_the_face_books_names_through_the_search_index_as_a_scan_does},
	{"Should gather a person's years from what their searches list",
     should_gather_a_persons_years_from_what_their_searches_list},
	{"Should not use a search index for a recreated folder", should_not_use_a_search_index_for_a_recreated_folder},
	{"Should release folders when collection is refused", should_release_folders_when_collection_is_refused},
	{"Should scan all folders when search index setup is refused",
     should_scan_all_folders_when_search_index_setup_is_refused},
	{"Should scan folders changed since the search index was read",
     should_scan_folders_changed_since_the_search_index_was_read},
	{"Should read the search index again once no search would use it",
     should_read_the_search_index_again_once_no_search_would_use_it},
	{"Should not read the search index while indexing", should_not_read_the_search_index_while_indexing},
	{"Should keep the search index current through derived changes",
     should_keep_the_search_index_current_through_derived_changes},
	{"Should recount the sidebar when the search index is read",
     should_recount_the_sidebar_when_the_search_index_is_read},
	{"Should count searches with a search counter", should_count_searches_with_a_search_counter},
	{"Should materialize detached query item", should_materialize_detached_query_item},
	{"Should give materialized items new record defaults", should_give_materialized_items_new_record_defaults},
	{"Should suggest places from the items taken nearest in time",
     should_suggest_places_from_the_items_taken_nearest_in_time},
	{"Should batch thumbnail publication", should_batch_thumbnail_publication},
	{"Should bound folder thumbnail candidate visits", should_bound_folder_thumbnail_candidate_visits},
	{"Should discard stale thumbnail publications", should_discard_stale_thumbnail_publications},
	{"Should build thumbnail requests with currency", should_build_thumbnail_requests_with_currency},
	{"Should release thumbnail loading after non-owner install",
     should_release_thumbnail_loading_after_non_owner_install},
	{"Should skip unneeded thumbnail staging", should_skip_unneeded_thumbnail_staging},
	{"Should reuse cached thumbnail surface", should_reuse_cached_thumbnail_surface},
	{"Should bound weak duplicate buckets", should_bound_weak_duplicate_buckets},
	{"Should badge only a duplicated item", should_badge_only_a_duplicated_item},
	{"Should update collection presence", should_update_collection_presence},
	{"Should discard stale presence result", should_discard_stale_presence_result},
	{"Should discard stale scan item update", should_discard_stale_scan_item_update},
	{"Should discard stale CRC result", should_discard_stale_crc_result},
	{"Should continue predictions after terminal phash publication",
     should_continue_predictions_after_terminal_phash_publication},
	{"Should publish a phash without storing it when asked", should_publish_a_phash_without_storing_it_when_asked},
	{"Should compare against the anchor hash it chose", should_compare_against_the_anchor_hash_it_chose},
	{"Should mark oversized capture time as crowded", should_mark_oversized_capture_time_as_crowded},
	{"Should not report presence against crowd declined members",
     should_not_report_presence_against_crowd_declined_members},
	{"Should detect rotation", should_detect_rotation},
	{"Should not rescan unchanged sidecars after reload", should_not_rescan_unchanged_sidecars_after_reload},
	{"Should store only values a file holds", should_store_only_values_a_file_holds},
	{"Should derive names as rows load", should_derive_names_as_rows_load},
	{"Should pair subtitles named by language", should_pair_subtitles_named_by_language},
	{"Should index concurrently", should_index_concurrently},
	{"Should not publish a stale folder rebuild", should_not_publish_a_stale_folder_rebuild},
	{"Should keep index folder rebuild from overwriting in-place content",
     should_not_publish_a_folder_rebuild_over_in_place_content},
	{"Should retry index folder validation from current content", should_retry_folder_validation_from_current_content},
	{"Should defer index folder validation after repeated content changes",
     should_defer_folder_validation_after_repeated_content_changes},
	{"Should keep index validation resets across content retry", should_keep_validation_resets_across_content_retry},
	{"Should keep index parent child current after replacement ordering",
     should_keep_parent_child_current_after_replacement_ordering},
	{"Should retry index parent validation after child publication",
     should_retry_parent_validation_after_child_publication},
	{"Should rescan index folder after deferred folder scan", should_rescan_folder_after_deferred_folder_scan},
	{"Should revisit deferred folder during index walk", should_revisit_deferred_folder_during_index_walk},
	{"Should list deferred index folder in import analysis", should_list_deferred_folder_in_import_analysis},
	{"Should scan forced index item when folder validation defers",
     should_scan_forced_item_when_folder_validation_defers},
	{"Should bound index tag companion recommendations", should_bound_tag_companion_recommendations},
	{"Should list each genre the index collection holds once", should_list_each_genre_the_collection_holds_once},
	{"Should publish coherent indexing progress", should_publish_coherent_indexing_progress},
	{"Should index offline OneDrive placeholder", should_index_offline_placeholder},
	{"Should clear failed thumbnail on hydration", should_clear_failed_thumbnail_on_hydration},
	{"Should keep a cached checksum the bytes still describe", should_keep_a_cached_checksum_the_bytes_still_describe},
	{"Should refresh same item metadata after hydration", should_refresh_same_item_metadata_after_hydration},
	{"Should trigger rescan only after full metadata load", should_trigger_rescan_only_after_full_metadata_load},
	{"Should read a displayed still again once its file changes",
     should_read_a_displayed_still_again_once_its_file_changes},
	{"Should read a displayed item again after its scan was refused",
     should_read_a_displayed_item_again_after_its_scan_was_refused},
	{"Should retry after failed load", should_retry_after_failed_load},
	{"Should load a photo again after its work was refused", should_load_a_photo_again_after_its_work_was_refused},
	{"Should retry a texture load after its delivery is refused",
     should_retry_a_texture_load_after_its_delivery_is_refused},
	{"Should retry a texture decode after its delivery is refused",
     should_retry_a_texture_decode_after_its_delivery_is_refused},
	{"Should ignore refused deliveries from replaced texture work",
     should_ignore_refused_deliveries_from_replaced_texture_work},
	{"Should report exhausted image loads", should_report_exhausted_image_loads},
	{"Should seed placeholder from staged thumbnail", should_seed_placeholder_from_staged_thumbnail},
	{"Should trim thumbnails far from the screen", should_trim_thumbnails_far_from_the_screen},
	{"Should keep thumbnails that are shown, selected or displayed",
     should_keep_thumbnails_that_are_shown_selected_or_displayed},
	{"Should replan thumbnails the thumbnailing thread has not reached",
     should_replan_thumbnails_the_thumbnailing_thread_has_not_reached},
	{"Should hold thumbnail scans until the database answers", should_hold_thumbnail_scans_until_the_database_answers},
	{"Should deliver thumbnail after mailbox refusal", should_deliver_thumbnail_after_mailbox_refusal},
	{"Should plan answered thumbnails in the view's order", should_plan_answered_thumbnails_in_the_views_order},
	{"Should read from source what the database could not be asked",
     should_read_from_source_what_the_database_could_not_be_asked},
	{"Should regroup once the visible plan is done", should_regroup_once_the_visible_plan_is_done},
	{"Should retain undisplayed images by form", should_retain_undisplayed_images_by_form},
	{"Should preserve metadata when dehydrated", should_preserve_metadata_when_dehydrated},
	{"Should keep folder presence summary add only", should_keep_folder_presence_summary_add_only},
	{"Should fetch shell thumbnail only for offline visible", should_fetch_shell_thumbnail_only_for_offline_visible},
	{"Should bound shell thumbnail retries", should_bound_shell_thumbnail_retries},
	{"Should discard stale thumbnail surface", should_discard_stale_thumbnail_surface},
	{"Should rescan collection after forgetting cache", should_rescan_collection_after_forgetting_cache},
	{"Should find a file's record only once it has been read", should_find_a_file_s_record_only_once_it_has_been_read},
};

const dd_test_suite df_test_index_2_suite = {"index_2", df_test_index_2_cases,
                                             sizeof df_test_index_2_cases / sizeof df_test_index_2_cases[0]};
