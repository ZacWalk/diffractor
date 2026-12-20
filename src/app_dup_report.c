// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The duplicate_report tool (app_dup_report.h). Measures, over a real library, what the
// perceptual-hash stage of index_state::update_predictions would group together: capture-time bucket
// sizes, accepted edge distances, and - the part a pairwise threshold does not constrain - the size
// and Hamming diameter of the transitively closed components a union produces. Read-only: it opens
// no database, writes no file except the report, and changes no application behaviour.

#include "app_dup_report.h"

#include "files.h"
#include "model_dates.h"
#include "model_property.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/date.h"

#include <stdio.h>
#include <string.h>

enum
{
	/* Mirrors model_index so the report measures the shipped rule rather than a restatement of it. */
	DF_DUP_SHIPPED_THRESHOLD = 6,
	/* The report sweeps the threshold so the group-size curve is visible, not just the one point. */
	DF_DUP_MAX_SWEPT_THRESHOLD = 12,
	/* A picture that matches more than this many others under one timestamp is a burst frame. */
	DF_DUP_MAX_SIMILAR_AT_CAPTURE_TIME = 2,
	/* Past this a capture time is not compared at all. */
	DF_DUP_MAX_PHOTOS_SHARING_CAPTURE_TIME = 8,
	/* A capture second shared by more than this many photos is counted and reported instead of hashed. */
	DF_DUP_MAX_BUCKET_FOR_PAIRS = 512,
	DF_DUP_MAX_REPORT_FILE_BYTES = 128u * 1024u * 1024u
};

typedef struct df_dup_photo_entry
{
	dd_string path;
	uint64_t created_key;
	int64_t created;
	bool created_from_exif;
	df_phash_rotations phash;
} df_dup_photo_entry;

typedef struct df_dup_bucket_item
{
	uint64_t key;
	size_t photo_index;
} df_dup_bucket_item;

typedef struct df_dup_bucket_span
{
	uint64_t key;
	size_t start;
	size_t count;
} df_dup_bucket_span;

typedef struct df_dup_candidate_pair
{
	size_t left;
	size_t right;
	int32_t distance;
	size_t bucket_size;
} df_dup_candidate_pair;

typedef struct df_dup_hist_entry
{
	int64_t key;
	size_t count;
} df_dup_hist_entry;

typedef struct df_dup_report_writer
{
	sys_file file;
	uint64_t file_offset;
	bool has_file;
	bool write_failed;
	df_dup_report_print_fn* print;
	void* ctx;
} df_dup_report_writer;

static void report_print(df_dup_report_writer* w, dd_string text)
{
	if (w->print != NULL)
	{
		w->print(w->ctx, text);
	}
}

static void report_line(df_dup_report_writer* w, dd_string text)
{
	report_print(w, text);
	if (w->has_file && !w->write_failed)
	{
		size_t done = 0;
		if (text.len > 0)
		{
			if (sys_file_write_at(&w->file, w->file_offset, (dd_view_u8){text.p, text.len}, &done, NULL) != DD_OK ||
			    done != text.len)
			{
				w->write_failed = true;
				return;
			}
			w->file_offset += done;
		}
		const uint8_t nl = '\n';
		if (sys_file_write_at(&w->file, w->file_offset, (dd_view_u8){&nl, 1}, &done, NULL) != DD_OK || done != 1)
		{
			w->write_failed = true;
			return;
		}
		w->file_offset += 1;
	}
}

static void report_line_cstr(df_dup_report_writer* w, const char* s)
{
	report_line(w, dd_string_cstr(s));
}

static int32_t cmp_dd_string_bytes(dd_string a, dd_string b)
{
	const size_t min_len = df_min_size(a.len, b.len);
	if (min_len > 0)
	{
		const int c = memcmp(a.p, b.p, min_len);
		if (c != 0)
		{
			return c < 0 ? -1 : 1;
		}
	}
	if (a.len < b.len)
	{
		return -1;
	}
	if (a.len > b.len)
	{
		return 1;
	}
	return 0;
}

static int32_t cmp_bucket_item(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_dup_bucket_item* ba = (const df_dup_bucket_item*)a;
	const df_dup_bucket_item* bb = (const df_dup_bucket_item*)b;
	if (ba->key < bb->key)
	{
		return -1;
	}
	if (ba->key > bb->key)
	{
		return 1;
	}
	if (ba->photo_index < bb->photo_index)
	{
		return -1;
	}
	if (ba->photo_index > bb->photo_index)
	{
		return 1;
	}
	return 0;
}

static int32_t cmp_hist_entry(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_dup_hist_entry* ha = (const df_dup_hist_entry*)a;
	const df_dup_hist_entry* hb = (const df_dup_hist_entry*)b;
	if (ha->key < hb->key)
	{
		return -1;
	}
	if (ha->key > hb->key)
	{
		return 1;
	}
	return 0;
}

static void hist_inc(df_array* hist, int64_t key)
{
	for (size_t i = 0; i < hist->count; i++)
	{
		df_dup_hist_entry* e = (df_dup_hist_entry*)df_array_at(hist, i);
		if (e->key == key)
		{
			e->count += 1;
			return;
		}
	}
	df_dup_hist_entry* added = (df_dup_hist_entry*)df_array_push(hist);
	if (added != NULL)
	{
		added->key = key;
		added->count = 1;
	}
}

static void emit_histogram(df_dup_report_writer* out, df_array* hist, const char* key_label)
{
	(void)df_array_sort(hist, cmp_hist_entry, NULL);
	char line[256];
	for (size_t i = 0; i < hist->count; i++)
	{
		const df_dup_hist_entry* e = (const df_dup_hist_entry*)df_array_at(hist, i);
		const int n = snprintf(line, sizeof line, "      %s %-6" PRId64 " : %zu", key_label, e->key, e->count);
		if (n > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)line, (size_t)n});
		}
	}
}

static void format_date_str(int64_t utc_100ns, dd_slice_u8 out, dd_string* view)
{
	const txt_day d = txt_date_to_day((txt_date){(uint64_t)utc_100ns});
	const int n = snprintf((char*)out.p, out.len, "%04d-%02d-%02d %02d:%02d:%02d", d.year, d.month, d.day, d.hour,
	                       d.minute, d.second);
	if (n > 0 && (size_t)n < out.len)
	{
		*view = (dd_string){out.p, (size_t)n};
	}
	else
	{
		*view = df_cs("");
	}
}

static dd_string combine_path_arena(dd_string folder, dd_string name, dd_arena* arena)
{
	const bool has_sep = folder.len > 0 && (folder.p[folder.len - 1] == '\\' || folder.p[folder.len - 1] == '/');
	const size_t total = folder.len + (has_sep ? 0 : 1) + name.len;
	uint8_t* dst = (uint8_t*)dd_arena_alloc(arena, total + 1, 1);
	if (dst == NULL)
	{
		return (dd_string){NULL, 0};
	}
	memcpy(dst, folder.p, folder.len);
	size_t pos = folder.len;
	if (!has_sep)
	{
		dst[pos++] = df_path_separator();
	}
	memcpy(dst + pos, name.p, name.len);
	dst[total] = '\0';
	return (dd_string){dst, total};
}

static void collect_photos(dd_string root_folder, dd_arena* arena, df_array* out_paths, const df_cancel* cancel,
                           uint32_t cancel_gen, char names_buf[DF_MESSAGE_CAP])
{
	df_array stack;
	df_array_init(&stack, sizeof(dd_string));
	dd_string* first = (dd_string*)df_array_push(&stack);
	if (first != NULL)
	{
		*first = root_folder;
	}

	sys_dir_entry entries[64];
	while (stack.count > 0 && !df_cancelled(cancel, cancel_gen))
	{
		const dd_string folder = *(const dd_string*)df_array_last(&stack);
		df_array_remove(&stack, stack.count - 1);

		sys_dir_iter it = {0};
		if (sys_dir_open(folder, &it, NULL) != DD_OK)
		{
			continue;
		}

		while (!df_cancelled(cancel, cancel_gen))
		{
			size_t count = 0;
			const dd_status st = sys_dir_next(&it, (sys_dir_entries){entries, 64},
			                                  dd_slice_of(names_buf, DF_MESSAGE_CAP), &count, NULL);
			if (st != DD_OK || count == 0)
			{
				break;
			}

			for (size_t i = 0; i < count; i++)
			{
				const sys_dir_entry* e = &entries[i];
				if ((e->info.attributes & SYS_ATTR_HIDDEN) != 0)
				{
					continue;
				}
				if (e->info.kind == SYS_KIND_DIRECTORY)
				{
					const dd_string sub = combine_path_arena(folder, e->name, arena);
					if (sub.len > 0)
					{
						dd_string* slot = (dd_string*)df_array_push(&stack);
						if (slot != NULL)
						{
							*slot = sub;
						}
					}
				}
				else if (e->info.kind == SYS_KIND_FILE)
				{
					df_file_type_ref ft = df_files_file_type_from_name(e->name);
					if (ft != NULL && df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP))
					{
						const dd_string full = combine_path_arena(folder, e->name, arena);
						if (full.len > 0)
						{
							dd_string* slot = (dd_string*)df_array_push(out_paths);
							if (slot != NULL)
							{
								*slot = full;
							}
						}
					}
				}
			}
		}

		sys_dir_close(&it);
	}

	df_array_free(&stack);
}

/* ---- Union-Find ---------------------------------------------------------------------------------------------- */

typedef struct df_union_find
{
	df_array parents; /* size_t */
	df_array ranks;   /* uint8_t */
} df_union_find;

static void uf_init(df_union_find* uf, size_t n)
{
	df_array_init(&uf->parents, sizeof(size_t));
	df_array_init(&uf->ranks, sizeof(uint8_t));
	(void)df_array_reserve(&uf->parents, n);
	(void)df_array_reserve(&uf->ranks, n);
	for (size_t i = 0; i < n; i++)
	{
		size_t* p = (size_t*)df_array_push(&uf->parents);
		uint8_t* r = (uint8_t*)df_array_push(&uf->ranks);
		if (p != NULL)
		{
			*p = i;
		}
		if (r != NULL)
		{
			*r = 0;
		}
	}
}

static void uf_free(df_union_find* uf)
{
	df_array_free(&uf->parents);
	df_array_free(&uf->ranks);
}

static size_t uf_root(df_union_find* uf, size_t item)
{
	size_t* parents = (size_t*)uf->parents.p;
	while (parents[item] != item)
	{
		parents[item] = parents[parents[item]];
		item = parents[item];
	}
	return item;
}

static void uf_unite(df_union_find* uf, size_t left, size_t right)
{
	size_t left_root = uf_root(uf, left);
	size_t right_root = uf_root(uf, right);
	if (left_root == right_root)
	{
		return;
	}
	uint8_t* ranks = (uint8_t*)uf->ranks.p;
	if (ranks[left_root] < ranks[right_root])
	{
		const size_t tmp = left_root;
		left_root = right_root;
		right_root = tmp;
	}
	size_t* parents = (size_t*)uf->parents.p;
	parents[right_root] = left_root;
	if (ranks[left_root] == ranks[right_root])
	{
		ranks[left_root] += 1;
	}
}

/* ---- Anchor stats -------------------------------------------------------------------------------------------- */

typedef struct df_anchor_stats_full
{
	size_t sets;
	size_t grouped_photos;
	size_t largest;
	int32_t worst_diameter;
	size_t declined_capture_times;
	size_t declined_photos;
	df_array size_histogram; /* df_dup_hist_entry */
} df_anchor_stats_full;

static df_anchor_stats_full calc_anchor_stats(const df_array* photos, const df_array* bucket_items,
                                              const df_array* bucket_spans)
{
	df_anchor_stats_full result;
	memset(&result, 0, sizeof result);
	df_array_init(&result.size_histogram, sizeof(df_dup_hist_entry));

	df_array matched;
	df_array_init(&matched, sizeof(size_t));

	for (size_t s = 0; s < bucket_spans->count; s++)
	{
		const df_dup_bucket_span* span = (const df_dup_bucket_span*)df_array_at(bucket_spans, s);
		if (span->count < 2 || span->count > DF_DUP_MAX_PHOTOS_SHARING_CAPTURE_TIME)
		{
			continue;
		}

		bool has_anchor = false;
		size_t anchor = 0;

		for (size_t k = 0; k < span->count; k++)
		{
			const size_t m = ((const df_dup_bucket_item*)df_array_at(bucket_items, span->start + k))->photo_index;
			const df_dup_photo_entry* pm = (const df_dup_photo_entry*)df_array_at(photos, m);
			if (!df_phash_is_usable(pm->phash.h[0]))
			{
				continue;
			}
			const df_dup_photo_entry* pa = has_anchor ? (const df_dup_photo_entry*)df_array_at(photos, anchor) : NULL;
			if (!has_anchor || cmp_dd_string_bytes(pm->path, pa->path) < 0)
			{
				anchor = m;
				has_anchor = true;
			}
		}

		if (!has_anchor)
		{
			continue;
		}

		df_array_clear(&matched);
		size_t same_orientation_matches = 0;
		const df_dup_photo_entry* pa = (const df_dup_photo_entry*)df_array_at(photos, anchor);

		for (size_t k = 0; k < span->count; k++)
		{
			const size_t m = ((const df_dup_bucket_item*)df_array_at(bucket_items, span->start + k))->photo_index;
			if (m == anchor)
			{
				continue;
			}
			const df_dup_photo_entry* pm = (const df_dup_photo_entry*)df_array_at(photos, m);
			if (!df_phash_is_usable(pm->phash.h[0]))
			{
				continue;
			}
			if (df_phash_rotations_distance(pa->phash.h[0], pm->phash) <= DF_DUP_SHIPPED_THRESHOLD)
			{
				size_t* slot = (size_t*)df_array_push(&matched);
				if (slot != NULL)
				{
					*slot = m;
				}
				if (df_phash_distance(pa->phash.h[0], pm->phash.h[0]) <= DF_DUP_SHIPPED_THRESHOLD)
				{
					same_orientation_matches += 1;
				}
			}
		}

		if (matched.count == 0)
		{
			continue;
		}

		if (same_orientation_matches > DF_DUP_MAX_SIMILAR_AT_CAPTURE_TIME)
		{
			result.declined_capture_times += 1;
			result.declined_photos += matched.count + 1;
			continue;
		}

		result.sets += 1;
		const size_t set_size = matched.count + 1;
		result.grouped_photos += set_size;
		if (set_size > result.largest)
		{
			result.largest = set_size;
		}
		hist_inc(&result.size_histogram, (int64_t)set_size);

		size_t* anchor_slot = (size_t*)df_array_push(&matched);
		if (anchor_slot != NULL)
		{
			*anchor_slot = anchor;
		}

		for (size_t a = 0; a < matched.count; a++)
		{
			const size_t ia = *(const size_t*)df_array_at(&matched, a);
			const df_dup_photo_entry* p_a = (const df_dup_photo_entry*)df_array_at(photos, ia);
			for (size_t b = a + 1; b < matched.count; b++)
			{
				const size_t ib = *(const size_t*)df_array_at(&matched, b);
				const df_dup_photo_entry* p_b = (const df_dup_photo_entry*)df_array_at(photos, ib);
				const int32_t d = df_phash_rotations_distance(p_a->phash.h[0], p_b->phash);
				if (d > result.worst_diameter)
				{
					result.worst_diameter = d;
				}
			}
		}
	}

	df_array_free(&matched);
	return result;
}

static void build_buckets(const df_array* photos, df_array* bucket_items, df_array* bucket_spans)
{
	df_array_clear(bucket_items);
	df_array_clear(bucket_spans);

	for (size_t i = 0; i < photos->count; i++)
	{
		const df_dup_photo_entry* p = (const df_dup_photo_entry*)df_array_at(photos, i);
		df_dup_bucket_item* item = (df_dup_bucket_item*)df_array_push(bucket_items);
		if (item != NULL)
		{
			item->key = p->created_key;
			item->photo_index = i;
		}
	}

	(void)df_array_sort(bucket_items, cmp_bucket_item, NULL);

	size_t i = 0;
	while (i < bucket_items->count)
	{
		const uint64_t key = ((const df_dup_bucket_item*)df_array_at(bucket_items, i))->key;
		size_t j = i + 1;
		while (j < bucket_items->count && ((const df_dup_bucket_item*)df_array_at(bucket_items, j))->key == key)
		{
			j += 1;
		}
		df_dup_bucket_span* span = (df_dup_bucket_span*)df_array_push(bucket_spans);
		if (span != NULL)
		{
			span->key = key;
			span->start = i;
			span->count = j - i;
		}
		i = j;
	}
}

df_duplicate_report_anchor_stats df_calc_duplicate_report_anchor_stats_for_tests(
	df_duplicate_report_test_photo_view test_photos)
{
	df_array photos;
	df_array_init(&photos, sizeof(df_dup_photo_entry));
	(void)df_array_reserve(&photos, test_photos.len);

	for (size_t i = 0; i < test_photos.len; i++)
	{
		df_dup_photo_entry* p = (df_dup_photo_entry*)df_array_push(&photos);
		if (p != NULL)
		{
			p->path = test_photos.p[i].path;
			p->created_key = test_photos.p[i].created_key;
			p->phash = test_photos.p[i].phash;
		}
	}

	df_array bucket_items;
	df_array_init(&bucket_items, sizeof(df_dup_bucket_item));
	df_array bucket_spans;
	df_array_init(&bucket_spans, sizeof(df_dup_bucket_span));
	build_buckets(&photos, &bucket_items, &bucket_spans);

	df_anchor_stats_full stats = calc_anchor_stats(&photos, &bucket_items, &bucket_spans);
	df_duplicate_report_anchor_stats out = {stats.sets, stats.grouped_photos, stats.declined_capture_times};

	df_array_free(&stats.size_histogram);
	df_array_free(&bucket_spans);
	df_array_free(&bucket_items);
	df_array_free(&photos);
	return out;
}

static void summarize_components(const df_array* photos, df_union_find* uf, size_t* out_groups,
                                 size_t* out_grouped_photos, size_t* out_largest, int32_t* out_worst_diameter,
                                 df_array* opt_size_hist, df_dup_report_writer* opt_out, int32_t list_threshold,
                                 char line[DF_MESSAGE_CAP])
{
	df_array comp_items;
	df_array_init(&comp_items, sizeof(df_dup_bucket_item));

	for (size_t i = 0; i < photos->count; i++)
	{
		const df_dup_photo_entry* p = (const df_dup_photo_entry*)df_array_at(photos, i);
		if (p->phash.h[0] == 0)
		{
			continue;
		}
		df_dup_bucket_item* item = (df_dup_bucket_item*)df_array_push(&comp_items);
		if (item != NULL)
		{
			item->key = (uint64_t)uf_root(uf, i);
			item->photo_index = i;
		}
	}

	(void)df_array_sort(&comp_items, cmp_bucket_item, NULL);

	size_t groups = 0;
	size_t grouped_photos = 0;
	size_t largest = 0;
	int32_t worst_diameter = 0;

	size_t i = 0;
	while (i < comp_items.count)
	{
		const uint64_t root = ((const df_dup_bucket_item*)df_array_at(&comp_items, i))->key;
		size_t j = i + 1;
		while (j < comp_items.count && ((const df_dup_bucket_item*)df_array_at(&comp_items, j))->key == root)
		{
			j += 1;
		}
		const size_t comp_size = j - i;
		if (comp_size >= 2)
		{
			groups += 1;
			grouped_photos += comp_size;
			if (comp_size > largest)
			{
				largest = comp_size;
			}
			if (opt_size_hist != NULL)
			{
				hist_inc(opt_size_hist, (int64_t)comp_size);
			}

			for (size_t a = i; a < j; a++)
			{
				const size_t ia = ((const df_dup_bucket_item*)df_array_at(&comp_items, a))->photo_index;
				const df_dup_photo_entry* pa = (const df_dup_photo_entry*)df_array_at(photos, ia);
				for (size_t b = a + 1; b < j; b++)
				{
					const size_t ib = ((const df_dup_bucket_item*)df_array_at(&comp_items, b))->photo_index;
					const df_dup_photo_entry* pb = (const df_dup_photo_entry*)df_array_at(photos, ib);
					const int32_t d = df_phash_rotations_distance(pa->phash.h[0], pb->phash);
					if (d > worst_diameter)
					{
						worst_diameter = d;
					}
				}
			}
		}
		i = j;
	}

	*out_groups = groups;
	*out_grouped_photos = grouped_photos;
	*out_largest = largest;
	*out_worst_diameter = worst_diameter;

	if (opt_out != NULL)
	{
		int32_t listed = 0;
		i = 0;
		while (i < comp_items.count)
		{
			const uint64_t root = ((const df_dup_bucket_item*)df_array_at(&comp_items, i))->key;
			size_t j = i + 1;
			while (j < comp_items.count && ((const df_dup_bucket_item*)df_array_at(&comp_items, j))->key == root)
			{
				j += 1;
			}
			const size_t comp_size = j - i;
			if (comp_size >= 2)
			{
				int32_t diameter = 0;
				for (size_t a = i; a < j; a++)
				{
					const size_t ia = ((const df_dup_bucket_item*)df_array_at(&comp_items, a))->photo_index;
					const df_dup_photo_entry* pa = (const df_dup_photo_entry*)df_array_at(photos, ia);
					for (size_t b = a + 1; b < j; b++)
					{
						const size_t ib = ((const df_dup_bucket_item*)df_array_at(&comp_items, b))->photo_index;
						const df_dup_photo_entry* pb = (const df_dup_photo_entry*)df_array_at(photos, ib);
						const int32_t d = df_phash_rotations_distance(pa->phash.h[0], pb->phash);
						if (d > diameter)
						{
							diameter = d;
						}
					}
				}
				if (diameter > list_threshold)
				{
					listed += 1;
					if (listed > 40)
					{
						break;
					}
					const size_t first_idx = ((const df_dup_bucket_item*)df_array_at(&comp_items, i))->photo_index;
					const df_dup_photo_entry* pf = (const df_dup_photo_entry*)df_array_at(photos, first_idx);
					char date_buf[64];
					dd_string date_s = {NULL, 0};
					format_date_str(pf->created, dd_slice_of(date_buf, sizeof date_buf), &date_s);
					const int n = snprintf(line, DF_MESSAGE_CAP, "        %zu photos, diameter %d, captured %.*s",
					                       comp_size, diameter, (int)date_s.len, (const char*)date_s.p);
					if (n > 0)
					{
						report_line(opt_out, (dd_string){(const uint8_t*)line, (size_t)n});
					}
					for (size_t k = i; k < j; k++)
					{
						const size_t idx = ((const df_dup_bucket_item*)df_array_at(&comp_items, k))->photo_index;
						const df_dup_photo_entry* pm = (const df_dup_photo_entry*)df_array_at(photos, idx);
						const int pn = snprintf(line, DF_MESSAGE_CAP, "          %.*s", (int)pm->path.len,
						                        (const char*)pm->path.p);
						if (pn > 0)
						{
							report_line(opt_out, dd_string_cstr(line));
						}
					}
				}
			}
			i = j;
		}
		if (listed == 0)
		{
			report_line_cstr(opt_out, "        none");
		}
		report_line_cstr(opt_out, "");
	}

	df_array_free(&comp_items);
}

/* What the gathering found: its counts, and the photos with their capture-time buckets. */
typedef struct df_dup_census
{
	size_t photos_found;
	size_t unreadable;
	size_t no_capture_time;
	size_t exif_dated;
	size_t hashed;
	size_t declined;
	size_t hash_failed;
	const df_array* photos;          /* df_dup_photo_entry */
	const df_array* bucket_items;    /* df_dup_bucket_item */
	const df_array* bucket_spans;    /* df_dup_bucket_span */
	const df_array* oversized_spans; /* df_dup_bucket_span */
	df_array* bucket_histogram;      /* df_dup_hist_entry, sorted as it is written */
} df_dup_census;

/* Pairs the hashed photos within each capture time, and writes the report on what the census found. */
static void write_report(df_dup_report_writer* out, const df_dup_census* census, char line[DF_MESSAGE_CAP])
{
	char msg[256];
	df_array pairs;
	df_array_init(&pairs, sizeof(df_dup_candidate_pair));
	df_array distance_histogram;
	df_array_init(&distance_histogram, sizeof(df_dup_hist_entry));

	for (size_t s = 0; s < census->bucket_spans->count; s++)
	{
		const df_dup_bucket_span* span = (const df_dup_bucket_span*)df_array_at(census->bucket_spans, s);
		if (span->count < 2 || span->count > DF_DUP_MAX_BUCKET_FOR_PAIRS)
		{
			continue;
		}

		for (size_t a = 0; a < span->count; a++)
		{
			const size_t ia = ((const df_dup_bucket_item*)df_array_at(census->bucket_items, span->start + a))
			                      ->photo_index;
			const df_dup_photo_entry* left = (const df_dup_photo_entry*)df_array_at(census->photos, ia);
			if (!df_phash_is_usable(left->phash.h[0]))
			{
				continue;
			}

			for (size_t b = a + 1; b < span->count; b++)
			{
				const size_t ib = ((const df_dup_bucket_item*)df_array_at(census->bucket_items, span->start + b))
				                      ->photo_index;
				const df_dup_photo_entry* right = (const df_dup_photo_entry*)df_array_at(census->photos, ib);
				if (!df_phash_is_usable(right->phash.h[0]))
				{
					continue;
				}

				const int32_t distance = df_phash_rotations_distance(left->phash.h[0], right->phash);
				hist_inc(&distance_histogram, (int64_t)distance);

				if (distance <= DF_DUP_MAX_SWEPT_THRESHOLD)
				{
					df_dup_candidate_pair* p = (df_dup_candidate_pair*)df_array_push(&pairs);
					if (p != NULL)
					{
						p->left = ia;
						p->right = ib;
						p->distance = distance;
						p->bucket_size = span->count;
					}
				}
			}
		}
	}

	report_line_cstr(out, "Population");
	{
		const struct
		{
			const char* label;
			size_t val;
		} rows[] = {
			{"  photos found            ", census->photos_found},
			{"  unreadable / no props   ", census->unreadable},
			{"  no capture time         ", census->no_capture_time},
			{"  with capture time       ", census->photos->count},
			{"    from EXIF original    ", census->exif_dated},
			{"    from file/container   ", census->photos->count - census->exif_dated},
			{"  distinct capture times  ", census->bucket_spans->count},
			{"  hashed                  ", census->hashed},
			{"    declined (low detail) ", census->declined},
			{"    unreadable at hash    ", census->hash_failed},
		};
		for (size_t r = 0; r < sizeof(rows) / sizeof(rows[0]); r++)
		{
			const int n = snprintf(msg, sizeof msg, "%s: %zu", rows[r].label, rows[r].val);
			if (n > 0 && (size_t)n < sizeof msg)
			{
				report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
			}
		}
		const int n = snprintf(msg, sizeof msg, "  buckets over %d photos : %zu", DF_DUP_MAX_BUCKET_FOR_PAIRS,
		                       census->oversized_spans->count);
		if (n > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}
	report_line_cstr(out, "");

	report_line_cstr(out, "Photos sharing one exact capture time");
	report_line_cstr(out, "  (a bucket above 2 is a burst, not a re-encode - this is what the gate selects)");
	emit_histogram(out, census->bucket_histogram, "photos");
	report_line_cstr(out, "");

	report_line_cstr(out, "Pairwise distances among photos sharing a capture time");
	{
		(void)df_array_sort(&distance_histogram, cmp_hist_entry, NULL);
		size_t at_or_under = 0;
		for (size_t i = 0; i < distance_histogram.count; i++)
		{
			const df_dup_hist_entry* e = (const df_dup_hist_entry*)df_array_at(&distance_histogram, i);
			if (e->key <= DF_DUP_SHIPPED_THRESHOLD)
			{
				at_or_under += e->count;
			}
			const int n = snprintf(msg, sizeof msg, "      distance %-3" PRId64 " : %zu", e->key, e->count);
			if (n > 0)
			{
				report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
			}
		}
		const int n = snprintf(msg, sizeof msg, "  pairs at or under the shipped threshold : %zu", at_or_under);
		if (n > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
		report_line_cstr(out, "");
	}

	report_line_cstr(out, "Transitive closure by threshold");
	report_line_cstr(out, "  groups = components of size > 1; diameter = largest true distance inside a component");
	report_line_cstr(out, "");

	for (int32_t threshold = 0; threshold <= DF_DUP_MAX_SWEPT_THRESHOLD; threshold++)
	{
		df_union_find uf;
		uf_init(&uf, census->photos->count);

		for (size_t i = 0; i < pairs.count; i++)
		{
			const df_dup_candidate_pair* p = (const df_dup_candidate_pair*)df_array_at(&pairs, i);
			if (p->distance <= threshold)
			{
				uf_unite(&uf, p->left, p->right);
			}
		}

		df_array size_hist;
		df_array_init(&size_hist, sizeof(df_dup_hist_entry));
		size_t groups = 0;
		size_t grouped_photos = 0;
		size_t largest = 0;
		int32_t worst_diameter = 0;

		summarize_components(census->photos, &uf, &groups, &grouped_photos, &largest, &worst_diameter,
		                     threshold == DF_DUP_SHIPPED_THRESHOLD ? &size_hist : NULL, NULL, threshold, NULL);

		const char* marker = threshold == DF_DUP_SHIPPED_THRESHOLD ? "  <== shipped" : "";
		const int n = snprintf(msg, sizeof msg,
		                       "  threshold %-2d : %zu groups, %zu photos, largest %zu, worst in-group distance %d%s",
		                       threshold, groups, grouped_photos, largest, worst_diameter, marker);
		if (n > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}

		if (threshold == DF_DUP_SHIPPED_THRESHOLD)
		{
			report_line_cstr(out, "      group sizes:");
			emit_histogram(out, &size_hist, "size");
			report_line_cstr(out, "      components whose diameter exceeds the threshold:");
			summarize_components(census->photos, &uf, &groups, &grouped_photos, &largest, &worst_diameter, NULL, out,
			                     threshold, line);
		}

		df_array_free(&size_hist);
		uf_free(&uf);
	}

	if (census->oversized_spans->count > 0)
	{
		report_line_cstr(out, "");
		const int n = snprintf(msg, sizeof msg, "Skipped %zu capture times holding more than %d photos each:",
		                       census->oversized_spans->count, DF_DUP_MAX_BUCKET_FOR_PAIRS);
		if (n > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
		for (size_t s = 0; s < census->oversized_spans->count; s++)
		{
			const df_dup_bucket_span* span = (const df_dup_bucket_span*)df_array_at(census->oversized_spans, s);
			const size_t first_idx = ((const df_dup_bucket_item*)df_array_at(census->bucket_items, span->start))
			                             ->photo_index;
			const df_dup_photo_entry* pf = (const df_dup_photo_entry*)df_array_at(census->photos, first_idx);
			char date_buf[64];
			dd_string date_s = {NULL, 0};
			format_date_str(pf->created, dd_slice_of(date_buf, sizeof date_buf), &date_s);
			const int ln = snprintf(msg, sizeof msg, "  %zu photos at %.*s", span->count, (int)date_s.len,
			                        (const char*)date_s.p);
			if (ln > 0)
			{
				report_line(out, (dd_string){(const uint8_t*)msg, (size_t)ln});
			}
		}
	}

	report_line_cstr(out, "");
	{
		const int n = snprintf(msg, sizeof msg, "Effect of a bucket-size gate at threshold %d",
		                       DF_DUP_SHIPPED_THRESHOLD);
		if (n > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}

	const size_t caps[] = {2, 3, 4, 6, 8, 16, SIZE_MAX};
	for (size_t c = 0; c < sizeof(caps) / sizeof(caps[0]); c++)
	{
		const size_t cap = caps[c];
		df_union_find uf;
		uf_init(&uf, census->photos->count);

		for (size_t i = 0; i < pairs.count; i++)
		{
			const df_dup_candidate_pair* p = (const df_dup_candidate_pair*)df_array_at(&pairs, i);
			if (p->distance <= DF_DUP_SHIPPED_THRESHOLD && p->bucket_size <= cap)
			{
				uf_unite(&uf, p->left, p->right);
			}
		}

		size_t groups = 0;
		size_t grouped_photos = 0;
		size_t largest = 0;
		int32_t worst_diameter = 0;
		summarize_components(census->photos, &uf, &groups, &grouped_photos, &largest, &worst_diameter, NULL, NULL, 0,
		                     NULL);

		char cap_label[32];
		if (cap == SIZE_MAX)
		{
			snprintf(cap_label, sizeof cap_label, "none");
		}
		else
		{
			snprintf(cap_label, sizeof cap_label, "%zu", cap);
		}
		const int n = snprintf(msg, sizeof msg,
		                       "  max photos per capture time %-5s : %zu groups, %zu photos, largest %zu, "
		                       "worst in-group distance %d",
		                       cap_label, groups, grouped_photos, largest, worst_diameter);
		if (n > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
		uf_free(&uf);
	}

	report_line_cstr(out, "");
	{
		const int n = snprintf(msg, sizeof msg, "Anchored sets with the crowd rule (threshold %d, crowd limit %d)",
		                       DF_DUP_SHIPPED_THRESHOLD, DF_DUP_MAX_SIMILAR_AT_CAPTURE_TIME);
		if (n > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}

	{
		df_anchor_stats_full stats = calc_anchor_stats(census->photos, census->bucket_items, census->bucket_spans);
		const int n1 = snprintf(msg, sizeof msg, "  sets                         : %zu", stats.sets);
		if (n1 > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n1});
		}
		const int n2 = snprintf(msg, sizeof msg, "  photos in a set              : %zu", stats.grouped_photos);
		if (n2 > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n2});
		}
		const int n3 = snprintf(msg, sizeof msg, "  largest set                  : %zu", stats.largest);
		if (n3 > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n3});
		}
		const int n4 = snprintf(msg, sizeof msg, "  worst in-set distance        : %d", stats.worst_diameter);
		if (n4 > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n4});
		}
		const int n5 = snprintf(msg, sizeof msg, "  capture times declined       : %zu", stats.declined_capture_times);
		if (n5 > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n5});
		}
		const int n6 = snprintf(msg, sizeof msg, "  photos those would have held : %zu", stats.declined_photos);
		if (n6 > 0)
		{
			report_line(out, (dd_string){(const uint8_t*)msg, (size_t)n6});
		}
		report_line_cstr(out, "      set sizes:");
		emit_histogram(out, &stats.size_histogram, "size");
		df_array_free(&stats.size_histogram);
	}

	df_array_free(&distance_histogram);
	df_array_free(&pairs);
}

int32_t df_run_duplicate_report(dd_string folder_text, dd_string output_text, df_dup_report_print_fn* print, void* ctx,
                                const df_cancel* cancel, uint32_t cancel_gen)
{
	df_load_file_types();

	char msg[DF_MESSAGE_CAP];
	if (!df_path_is_folder(folder_text))
	{
		const int n = snprintf(msg, sizeof msg, "duplicate_report: folder not found: %.*s", (int)folder_text.len,
		                       (const char*)folder_text.p);
		if (n > 0 && print != NULL)
		{
			print(ctx, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
		return 1;
	}

	df_dup_report_writer out;
	memset(&out, 0, sizeof out);
	out.print = print;
	out.ctx = ctx;

	if (output_text.len > 0)
	{
		const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_READ, 0, false};
		if (sys_file_open(output_text, mode, &out.file, NULL) != DD_OK)
		{
			const int n = snprintf(msg, sizeof msg, "duplicate_report: could not open output file: %.*s",
			                       (int)output_text.len, (const char*)output_text.p);
			if (n > 0 && print != NULL)
			{
				print(ctx, (dd_string){(const uint8_t*)msg, (size_t)n});
			}
			return 1;
		}
		out.has_file = true;
	}

	report_line_cstr(&out, "Duplicate grouping report");
	{
		const int n = snprintf(msg, sizeof msg, "  folder            : %.*s", (int)folder_text.len,
		                       (const char*)folder_text.p);
		if (n > 0)
		{
			report_line(&out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}
	{
		const int n = snprintf(msg, sizeof msg, "  shipped threshold : %d", DF_DUP_SHIPPED_THRESHOLD);
		if (n > 0)
		{
			report_line(&out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}
	report_line_cstr(&out, "");

	report_print(&out, df_cs("Enumerating photos..."));
	dd_arena path_arena;
	dd_arena_init_growable(&path_arena, df_alloc(), 65536);
	df_array paths;
	df_array_init(&paths, sizeof(dd_string));
	collect_photos(folder_text, &path_arena, &paths, cancel, cancel_gen, msg);
	{
		const int n = snprintf(msg, sizeof msg, "  %zu photos found", paths.count);
		if (n > 0)
		{
			report_print(&out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}

	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		if (out.has_file)
		{
			sys_file_close(&out.file);
		}
		df_array_free(&paths);
		dd_arena_free(&path_arena);
		return 1;
	}

	df_array photos;
	df_array_init(&photos, sizeof(df_dup_photo_entry));
	(void)df_array_reserve(&photos, paths.count);

	size_t unreadable = 0;
	size_t no_capture_time = 0;
	const ld_size zero_size = {0, 0};

	for (size_t i = 0; i < paths.count && !df_cancelled(cancel, cancel_gen); i++)
	{
		if ((i % 500) == 0)
		{
			const int n = snprintf(msg, sizeof msg, "  scanning %zu / %zu", i, paths.count);
			if (n > 0)
			{
				report_print(&out, (dd_string){(const uint8_t*)msg, (size_t)n});
			}
		}

		const dd_string path = *(const dd_string*)df_array_at(&paths, i);
		df_file_type_ref ft = df_files_file_type_from_name(path);
		df_file_scan_result scan = df_files_scan_file(&ff, path, false, ft, (dd_string){NULL, 0}, zero_size,
		                                              LF_SCAN_INTENT_INDEX, false);

		if (!scan.success)
		{
			unreadable += 1;
			df_file_scan_result_free(&scan);
			continue;
		}

		df_item_metadata md = df_item_metadata_empty();
		df_file_scan_result_to_props(&scan, &md);
		df_file_scan_result_free(&scan);

		const int64_t created = df_item_metadata_created(&md);
		if (created == 0 || created == SYS_TIME_UNSET)
		{
			no_capture_time += 1;
			continue;
		}

		df_dup_photo_entry* entry = (df_dup_photo_entry*)df_array_push(&photos);
		if (entry != NULL)
		{
			entry->path = path;
			entry->created = created;
			entry->created_key = (uint64_t)created;
			entry->created_from_exif = df_date_pack_has_source(&md.dates, DF_DATE_SOURCE_EXIF_ORIGINAL);
			memset(&entry->phash, 0, sizeof entry->phash);
		}
	}

	report_print(&out, df_cs("  scanning complete"));

	df_array bucket_items;
	df_array_init(&bucket_items, sizeof(df_dup_bucket_item));
	df_array bucket_spans;
	df_array_init(&bucket_spans, sizeof(df_dup_bucket_span));
	build_buckets(&photos, &bucket_items, &bucket_spans);

	df_array bucket_histogram;
	df_array_init(&bucket_histogram, sizeof(df_dup_hist_entry));
	df_array to_hash;
	df_array_init(&to_hash, sizeof(size_t));
	df_array oversized_spans;
	df_array_init(&oversized_spans, sizeof(df_dup_bucket_span));

	size_t exif_dated = 0;
	for (size_t i = 0; i < photos.count; i++)
	{
		if (((const df_dup_photo_entry*)df_array_at(&photos, i))->created_from_exif)
		{
			exif_dated += 1;
		}
	}

	for (size_t s = 0; s < bucket_spans.count; s++)
	{
		const df_dup_bucket_span* span = (const df_dup_bucket_span*)df_array_at(&bucket_spans, s);
		hist_inc(&bucket_histogram, (int64_t)span->count);

		if (span->count < 2)
		{
			continue;
		}
		if (span->count > DF_DUP_MAX_BUCKET_FOR_PAIRS)
		{
			df_dup_bucket_span* ov = (df_dup_bucket_span*)df_array_push(&oversized_spans);
			if (ov != NULL)
			{
				*ov = *span;
			}
			continue;
		}

		for (size_t k = 0; k < span->count; k++)
		{
			const size_t idx = ((const df_dup_bucket_item*)df_array_at(&bucket_items, span->start + k))->photo_index;
			size_t* slot = (size_t*)df_array_push(&to_hash);
			if (slot != NULL)
			{
				*slot = idx;
			}
		}
	}

	{
		const int n = snprintf(msg, sizeof msg, "Hashing %zu candidates...", to_hash.count);
		if (n > 0)
		{
			report_print(&out, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}

	size_t declined = 0;
	size_t hash_failed = 0;
	df_array file_buf;
	df_array_init(&file_buf, 1);

	for (size_t i = 0; i < to_hash.count && !df_cancelled(cancel, cancel_gen); i++)
	{
		if ((i % 200) == 0)
		{
			const int n = snprintf(msg, sizeof msg, "  hashing %zu / %zu", i, to_hash.count);
			if (n > 0)
			{
				report_print(&out, (dd_string){(const uint8_t*)msg, (size_t)n});
			}
		}

		const size_t photo_idx = *(const size_t*)df_array_at(&to_hash, i);
		df_dup_photo_entry* entry = (df_dup_photo_entry*)df_array_at(&photos, photo_idx);

		sys_file_info finfo;
		if (sys_path_info(entry->path, &finfo, NULL) == DD_OK && finfo.kind == SYS_KIND_FILE && finfo.size > 0 &&
		    finfo.size <= DF_DUP_MAX_REPORT_FILE_BYTES)
		{
			size_t needed = 0;
			if (sys_file_read_all(entry->path, (dd_slice_u8){NULL, 0}, &needed, NULL) == DD_TOO_SMALL && needed > 0 &&
			    df_array_reserve(&file_buf, needed) == DD_OK)
			{
				size_t got = 0;
				if (sys_file_read_all(entry->path, (dd_slice_u8){file_buf.p, needed}, &got, NULL) == DD_OK)
				{
					entry->phash = df_files_calc_perceptual_hash_rotations(&ff, (dd_view_u8){file_buf.p, got});
				}
			}
		}

		if (entry->phash.h[0] == 0)
		{
			hash_failed += 1;
		}
		else if (!df_phash_is_usable(entry->phash.h[0]))
		{
			declined += 1;
		}
	}

	df_array_free(&file_buf);
	report_print(&out, df_cs("  hashing complete"));
	report_print(&out, df_cs(""));

	/* A cancelled run stops at its next file, and its report says so rather than measuring part of the folder. */
	const bool stopped = df_cancelled(cancel, cancel_gen);
	if (stopped)
	{
		report_line_cstr(&out, "Stopped: the report was cancelled before it was complete");
	}
	else
	{
		const df_dup_census census = {
			.photos_found = paths.count,
			.unreadable = unreadable,
			.no_capture_time = no_capture_time,
			.exif_dated = exif_dated,
			.hashed = to_hash.count,
			.declined = declined,
			.hash_failed = hash_failed,
			.photos = &photos,
			.bucket_items = &bucket_items,
			.bucket_spans = &bucket_spans,
			.oversized_spans = &oversized_spans,
			.bucket_histogram = &bucket_histogram,
		};
		write_report(&out, &census, msg);
	}

	if (out.has_file)
	{
		if (sys_file_flush(&out.file, NULL) != DD_OK)
		{
			out.write_failed = true;
		}
		sys_file_close(&out.file);
	}

	const bool failed = out.write_failed;
	if (failed)
	{
		const int n = snprintf(msg, sizeof msg, "duplicate_report: could not write output file: %.*s",
		                       (int)output_text.len, (const char*)output_text.p);
		if (n > 0 && print != NULL)
		{
			print(ctx, (dd_string){(const uint8_t*)msg, (size_t)n});
		}
	}

	df_array_free(&oversized_spans);
	df_array_free(&to_hash);
	df_array_free(&bucket_histogram);
	df_array_free(&bucket_spans);
	df_array_free(&bucket_items);
	df_array_free(&photos);
	df_files_free(&ff);
	df_array_free(&paths);
	dd_arena_free(&path_arena);

	return failed || stopped ? 1 : 0;
}
