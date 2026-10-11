// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Duplicate prediction and presence. Groups the index by identity - byte-identical CRC, then
// perceptual hash within capture time and picture shape - to predict duplicate sets, asks for the
// hashes a set still needs, and answers whether an item is already present in the collection.

#include "model_index_duplicates.h"

#include "app_perf.h"
#include "crypto.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "app.h"
#include "model.h"
#include "model_index.h"
#include "model_index_internal.h"
#include "model_search_index.h"
#include "ui_view.h"
#include "util_crash_files_db.h"
#include "util_interfaces.h"

#include <math.h>
#include <stdio.h>

enum
{
	/* A picture worth this much I/O to identify. Beyond it the read costs more than the answer is worth. */
	DF_MAX_PHASH_FILE_BYTES = 128u * 1024u * 1024u,
	DF_PHASH_PUBLISH_GROUP = 32
};

static sys_mutex g_dup_perf_lock;

static inline void dup_perf_add_u64(uint64_t* slot, uint64_t delta)
{
	sys_mutex_lock_exclusive(&g_dup_perf_lock);
	*slot += delta;
	sys_mutex_unlock_exclusive(&g_dup_perf_lock);
}

/* ---- Test hook & group counter ------------------------------------------------------------------------------- */

static df_duplicate_anchor_hook_fn* g_anchor_hook_fn = NULL;
static void* g_anchor_hook_ctx = NULL;
static uint32_t g_next_dup_group = 1000u;

void df_index_state_set_test_after_duplicate_anchor_hook(df_duplicate_anchor_hook_fn* fn, void* ctx)
{
	g_anchor_hook_fn = fn;
	g_anchor_hook_ctx = ctx;
}

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

static dd_string combine_file_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

static dd_string path_name_part(dd_string path)
{
	size_t i = path.len;
	while (i > 0)
	{
		--i;
		if (txt_str_is_slash(path.p[i]))
		{
			return dd_string_make(path.p + i + 1u, path.len - (i + 1u));
		}
	}
	return path;
}

static dd_string path_folder_part(dd_string path)
{
	size_t i = path.len;
	while (i > 0)
	{
		--i;
		if (txt_str_is_slash(path.p[i]))
		{
			return dd_string_make(path.p, i);
		}
	}
	return df_string_empty();
}

static void release_folder_items(df_array* folders)
{
	const df_search_index_folder_item* items = (const df_search_index_folder_item*)folders->p;
	for (size_t i = 0; i < folders->count; ++i)
	{
		df_index_folder_release(items[i].node);
	}
	df_array_free(folders);
}

static uint32_t x64to32(uint64_t n)
{
	const uint64_t fnv_prime = UINT64_C(1099511628211);
	const uint64_t fnv_offset_basis = UINT64_C(14695981039346656037);
	return (uint32_t)((fnv_offset_basis ^ n) * fnv_prime);
}

/* ---- Duplicate list ------------------------------------------------------------------------------------------ */

dd_status df_index_state_duplicate_list(df_index_state* self, uint32_t group, df_array* out)
{
	df_array folders;
	df_array_init(&folders, sizeof(df_search_index_folder_item));
	const dd_status st = df_index_state_all_folders(self, &folders);
	if (st != DD_OK)
	{
		release_folder_items(&folders);
		return st;
	}

	const df_search_index_folder_item* fitems = (const df_search_index_folder_item*)folders.p;
	for (size_t fi = 0; fi < folders.count; ++fi)
	{
		const df_index_folder* folder_item = fitems[fi].node;
		if (folder_item == NULL || !folder_item->is_in_collection)
		{
			continue;
		}
		for (size_t i = 0; i < folder_item->file_count; ++i)
		{
			const df_index_file* file = &folder_item->files[i];
			if (file->duplicates.group == group)
			{
				char pbuf[DF_PATH_CAP];
				df_duplicate_item_entry* entry = (df_duplicate_item_entry*)df_array_push(out);
				if (entry == NULL)
				{
					release_folder_items(&folders);
					return DD_NO_MEMORY;
				}
				entry->path = df_intern(combine_file_path(fitems[fi].path, df_interned_text(file->name),
				                                          dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
				entry->file = *file;
			}
		}
	}

	release_folder_items(&folders);
	return DD_OK;
}

/* ---- Union-Find & group id assignment ------------------------------------------------------------------------ */

static size_t uf_find_root(size_t* parents, size_t item)
{
	while (parents[item] != item)
	{
		parents[item] = parents[parents[item]];
		item = parents[item];
	}
	return item;
}

static void uf_unite(size_t* parents, uint8_t* ranks, size_t left, size_t right)
{
	size_t left_root = uf_find_root(parents, left);
	size_t right_root = uf_find_root(parents, right);
	if (left_root == right_root)
	{
		return;
	}
	if (ranks[left_root] < ranks[right_root])
	{
		const size_t tmp = left_root;
		left_root = right_root;
		right_root = tmp;
	}
	parents[right_root] = left_root;
	if (ranks[left_root] == ranks[right_root])
	{
		++ranks[left_root];
	}
}

typedef struct dup_candidate
{
	const df_index_folder* folder;
	const df_index_file* file;
	dd_string folder_path;
	dd_string full_path;
} dup_candidate;

typedef enum dup_evidence_kind
{
	DUP_EVIDENCE_CRC = 0,
	DUP_EVIDENCE_AV_NAME_SIZE = 1,
	DUP_EVIDENCE_NAME_CREATED = 2
} dup_evidence_kind;

typedef struct dup_evidence
{
	dup_evidence_kind kind;
	dd_string name; /* interned lower/original for txt_icmp */
	uint64_t first;
	uint64_t second;
	size_t index;
	df_copy_grade grade;
} dup_evidence;

static int32_t cmp_dup_evidence(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dup_evidence* l = (const dup_evidence*)a;
	const dup_evidence* r = (const dup_evidence*)b;
	if (l->kind != r->kind)
	{
		return l->kind < r->kind ? -1 : 1;
	}
	const int32_t nc = txt_icmp(l->name, r->name);
	if (nc != 0)
	{
		return nc;
	}
	if (l->first != r->first)
	{
		return l->first < r->first ? -1 : 1;
	}
	if (l->second != r->second)
	{
		return l->second < r->second ? -1 : 1;
	}
	return 0;
}

static bool dup_evidence_eq(const dup_evidence* l, const dup_evidence* r)
{
	return l->kind == r->kind && l->first == r->first && l->second == r->second && txt_icmp(l->name, r->name) == 0;
}

static void assign_group_ids(size_t file_count, size_t* parents, const dup_candidate* files, bool use_exact,
                             const df_hash* counts, df_hash* out_ids)
{
	df_hash claimed;
	df_hash_init(&claimed);

	for (size_t i = 0; i < file_count; ++i)
	{
		const size_t root = uf_find_root(parents, i);
		const uint64_t rkey = (uint64_t)root + 1u;
		uint64_t cnt = 0;
		if (!df_hash_get(counts, rkey, &cnt) || cnt < 2u || df_hash_get(out_ids, rkey, NULL))
		{
			continue;
		}
		const uint32_t previous = use_exact ? files[i].file->exact_duplicate_group : files[i].file->duplicates.group;
		if (previous != 0u && !df_hash_get(&claimed, (uint64_t)previous, NULL))
		{
			(void)df_hash_put(&claimed, (uint64_t)previous, 1u);
			(void)df_hash_put(out_ids, rkey, (uint64_t)previous);
		}
	}

	df_hash_free(&claimed);

	size_t cursor = 0;
	uint64_t rkey = 0;
	uint64_t cnt = 0;
	while (df_hash_next(counts, &cursor, &rkey, &cnt))
	{
		if (cnt > 1u && !df_hash_get(out_ids, rkey, NULL))
		{
			const uint32_t new_id = sys_atomic_add_u32(&g_next_dup_group, 1) + 1u;
			(void)df_hash_put(out_ids, rkey, (uint64_t)new_id);
		}
	}
}

typedef struct capture_bucket
{
	uint64_t created;
	df_array members; /* size_t */
} capture_bucket;

typedef struct phash_request_rec
{
	dd_string path; /* interned */
	int64_t modified;
	uint64_t size;
} phash_request_rec;

typedef struct phash_result_rec
{
	dd_string path; /* interned */
	int64_t modified;
	uint64_t size;
	df_phash_rotations rotations;
	bool persist;
} phash_result_rec;

static void update_predictions_work(struct df_index_state* self, const df_array* folders, df_array* files,
                                    df_array* dups)
{
	const uint64_t start_ms = df_now_ms();
	const size_t folder_count = folders->count;

	size_t indexed_file_count = 0;
	const df_search_index_folder_item* fitems = (const df_search_index_folder_item*)folders->p;
	for (size_t fi = 0; fi < folders->count; ++fi)
	{
		if (fitems[fi].node != NULL && fitems[fi].node->is_in_collection)
		{
			indexed_file_count += fitems[fi].node->file_count;
		}
	}
	(void)df_array_reserve(files, indexed_file_count);
	(void)df_array_reserve(dups, indexed_file_count * 3u);

	int32_t indexed_crc_count = 0;

	for (size_t fi = 0; fi < folders->count; ++fi)
	{
		const df_index_folder* folder_item = fitems[fi].node;
		if (folder_item == NULL)
		{
			continue;
		}
		if (folder_item->is_in_collection)
		{
			for (size_t i = 0; i < folder_item->file_count; ++i)
			{
				if (df_app_is_closing())
				{
					return;
				}
				const df_index_file* file = &folder_item->files[i];
				const size_t file_index = files->count;
				dup_candidate* cand = (dup_candidate*)df_array_push(files);
				if (cand == NULL)
				{
					return;
				}
				char pbuf[DF_PATH_CAP];
				cand->folder = folder_item;
				cand->file = file;
				cand->folder_path = fitems[fi].path;
				cand->full_path = df_intern(combine_file_path(fitems[fi].path, df_interned_text(file->name),
				                                              dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));

				if (file->crc32c != 0u)
				{
					dup_evidence* e = (dup_evidence*)df_array_push(dups);
					if (e != NULL)
					{
						e->kind = DUP_EVIDENCE_CRC;
						e->name = df_string_empty();
						e->first = (uint64_t)file->crc32c;
						e->second = file->size;
						e->index = file_index;
						e->grade = DF_COPY_GRADE_IDENTICAL;
						++indexed_crc_count;
					}
				}

				if (df_file_type_has_trait(file->ft, DF_FILE_TRAIT_AV) && file->size != 0u)
				{
					dup_evidence* e = (dup_evidence*)df_array_push(dups);
					if (e != NULL)
					{
						e->kind = DUP_EVIDENCE_AV_NAME_SIZE;
						e->name = df_interned_text(file->name);
						e->first = file->size;
						e->second = 0u;
						e->index = file_index;
						e->grade = DF_COPY_GRADE_SAME_FILE;
					}
				}

				const int64_t created = df_index_file_created(file);
				if (df_date_is_valid(created))
				{
					dup_evidence* e = (dup_evidence*)df_array_push(dups);
					if (e != NULL)
					{
						e->kind = DUP_EVIDENCE_NAME_CREATED;
						e->name = df_interned_text(file->name);
						e->first = (uint64_t)created;
						e->second = 0u;
						e->index = file_index;
						e->grade = DF_COPY_GRADE_SAME_FILE;
					}
				}
			}
		}
		else
		{
			for (size_t i = 0; i < folder_item->file_count; ++i)
			{
				if (folder_item->files[i].exact_duplicate_group != 0u)
				{
					char pbuf[DF_PATH_CAP];
					const dd_string path = df_intern(combine_file_path(fitems[fi].path,
					                                                   df_interned_text(folder_item->files[i].name),
					                                                   dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
					(void)df_index_state_set_exact_duplicate_group(self, path, 0u);
				}
			}
		}
	}

	if (df_array_sort(dups, cmp_dup_evidence, NULL) != DD_OK)
	{
		return;
	}

	const size_t file_count = files->count;
	const dup_candidate* file_arr = (const dup_candidate*)files->p;

	df_array parents_arr;
	df_array_init(&parents_arr, sizeof(size_t));
	df_array ranks_arr;
	df_array_init(&ranks_arr, sizeof(uint8_t));
	df_array grades_arr;
	df_array_init(&grades_arr, sizeof(df_copy_grade));
	df_array crowded_arr;
	df_array_init(&crowded_arr, sizeof(uint8_t));

	if (file_count > 0)
	{
		if (df_array_reserve(&parents_arr, file_count) != DD_OK || df_array_reserve(&ranks_arr, file_count) != DD_OK ||
		    df_array_reserve(&grades_arr, file_count) != DD_OK || df_array_reserve(&crowded_arr, file_count) != DD_OK)
		{
			df_array_free(&parents_arr);
			df_array_free(&ranks_arr);
			df_array_free(&grades_arr);
			df_array_free(&crowded_arr);
			return;
		}
		parents_arr.count = file_count;
		ranks_arr.count = file_count;
		grades_arr.count = file_count;
		crowded_arr.count = file_count;
		memset(ranks_arr.p, 0, file_count);
		memset(crowded_arr.p, 0, file_count);
		size_t* p_init = (size_t*)parents_arr.p;
		df_copy_grade* g_init = (df_copy_grade*)grades_arr.p;
		for (size_t i = 0; i < file_count; ++i)
		{
			p_init[i] = i;
			g_init[i] = DF_COPY_GRADE_NONE;
		}
	}

	size_t* parents = (size_t*)parents_arr.p;
	uint8_t* ranks = (uint8_t*)ranks_arr.p;
	df_copy_grade* grades = (df_copy_grade*)grades_arr.p;
	uint8_t* crowded = (uint8_t*)crowded_arr.p;

	int32_t max_compare_count = 0;
	const dup_evidence* dup_arr = (const dup_evidence*)dups->p;
	const size_t dup_size = dups->count;

	for (size_t i = 0; i < dup_size; ++i)
	{
		if (df_app_is_closing())
		{
			df_array_free(&parents_arr);
			df_array_free(&ranks_arr);
			df_array_free(&grades_arr);
			df_array_free(&crowded_arr);
			return;
		}
		size_t hi = i + 1u;
		while (hi < dup_size && dup_evidence_eq(&dup_arr[hi], &dup_arr[i]))
		{
			++hi;
		}
		const int32_t bucket_size = (int32_t)(hi - i);
		max_compare_count = df_max_i32(max_compare_count, bucket_size);

		if (bucket_size > 1)
		{
			const size_t first = dup_arr[i].index;
			for (size_t member = i; member < hi; ++member)
			{
				if (df_app_is_closing())
				{
					df_array_free(&parents_arr);
					df_array_free(&ranks_arr);
					df_array_free(&grades_arr);
					df_array_free(&crowded_arr);
					return;
				}
				uf_unite(parents, ranks, first, dup_arr[member].index);
				grades[dup_arr[member].index] = df_strongest_copy_grade(grades[dup_arr[member].index],
				                                                        dup_arr[member].grade);
			}
		}
		i = hi - 1u;
	}

	df_hash exact_counts;
	df_hash_init(&exact_counts);
	for (size_t i = 0; i < file_count; ++i)
	{
		const uint64_t rkey = (uint64_t)uf_find_root(parents, i) + 1u;
		uint64_t cnt = 0;
		(void)df_hash_get(&exact_counts, rkey, &cnt);
		(void)df_hash_put(&exact_counts, rkey, cnt + 1u);
	}

	df_hash exact_groups;
	df_hash_init(&exact_groups);
	assign_group_ids(file_count, parents, file_arr, true, &exact_counts, &exact_groups);

	for (size_t i = 0; i < file_count; ++i)
	{
		const uint64_t rkey = (uint64_t)uf_find_root(parents, i) + 1u;
		uint64_t grp64 = 0;
		const uint32_t group = df_hash_get(&exact_groups, rkey, &grp64) ? (uint32_t)grp64 : 0u;
		if (file_arr[i].file->exact_duplicate_group != group)
		{
			(void)df_index_state_set_exact_duplicate_group(self, file_arr[i].full_path, group);
		}
	}
	df_hash_free(&exact_counts);
	df_hash_free(&exact_groups);

	/* Perceptual stage */
	df_array phash_wanted;
	df_array_init(&phash_wanted, sizeof(phash_request_rec));

	{
		df_array buckets;
		df_array_init(&buckets, sizeof(capture_bucket));
		df_hash bucket_map;
		df_hash_init(&bucket_map);
		uint32_t dated_pictures = 0;

		for (size_t i = 0; i < file_count; ++i)
		{
			const df_index_file* file = file_arr[i].file;
			if (!df_file_type_has_trait(file->ft, DF_FILE_TRAIT_BITMAP) || !file->has_metadata)
			{
				continue;
			}
			const int64_t created = df_item_metadata_created(&file->metadata);
			if (!df_date_is_valid(created))
			{
				continue;
			}
			const uint64_t ckey = (uint64_t)created;
			uint64_t bidx = 0;
			capture_bucket* cb = NULL;
			if (df_hash_get(&bucket_map, ckey, &bidx))
			{
				cb = &((capture_bucket*)buckets.p)[bidx];
			}
			else
			{
				bidx = (uint64_t)buckets.count;
				cb = (capture_bucket*)df_array_push(&buckets);
				if (cb == NULL)
				{
					continue;
				}
				cb->created = ckey;
				df_array_init(&cb->members, sizeof(size_t));
				(void)df_hash_put(&bucket_map, ckey, bidx);
			}
			size_t* mslot = (size_t*)df_array_push(&cb->members);
			if (mslot != NULL)
			{
				*mslot = i;
			}
			++dated_pictures;
		}
		df_hash_free(&bucket_map);

		df_array is_candidate;
		df_array_init(&is_candidate, sizeof(uint8_t));
		if (file_count > 0 && df_array_reserve(&is_candidate, file_count) == DD_OK)
		{
			is_candidate.count = file_count;
			memset(is_candidate.p, 0, file_count);
		}
		uint8_t* cand_flags = (uint8_t*)is_candidate.p;

		uint32_t candidate_count = 0;
		uint32_t wanted_count = 0;
		uint32_t matched_count = 0;
		uint32_t crowded_count = 0;
		uint32_t dims_unknown = 0;
		uint32_t aspect_solo = 0;
		uint32_t aspect_solo_swap = 0;
		uint32_t matched_cross_aspect = 0;

		const capture_bucket* bucket_arr = (const capture_bucket*)buckets.p;
		for (size_t bi = 0; bi < buckets.count; ++bi)
		{
			if (df_app_is_closing())
			{
				break;
			}
			const size_t* members = (const size_t*)bucket_arr[bi].members.p;
			const size_t member_count = bucket_arr[bi].members.count;

			if (member_count < 2u)
			{
				continue;
			}
			if (member_count > DF_MAX_PHOTOS_SHARING_CAPTURE_TIME)
			{
				for (size_t mi = 0; mi < member_count; ++mi)
				{
					crowded[members[mi]] = 1u;
				}
				continue;
			}

			df_array shaped;
			df_array_init(&shaped, sizeof(size_t));

			for (size_t mi = 0; mi < member_count; ++mi)
			{
				const size_t member = members[mi];
				const ld_size member_dims = file_arr[member].file->has_metadata
				                                ? df_item_metadata_dimensions(&file_arr[member].file->metadata)
				                                : (ld_size){0, 0};

				if (member_dims.width <= 0 || member_dims.height <= 0)
				{
					++dims_unknown;
					size_t* s = (size_t*)df_array_push(&shaped);
					if (s != NULL)
					{
						*s = member;
					}
					continue;
				}

				bool has_peer = false;
				bool has_peer_with_swap = false;

				for (size_t oi = 0; oi < member_count; ++oi)
				{
					const size_t other = members[oi];
					if (other == member)
					{
						continue;
					}
					const ld_size other_dims = file_arr[other].file->has_metadata
					                               ? df_item_metadata_dimensions(&file_arr[other].file->metadata)
					                               : (ld_size){0, 0};
					if (df_same_picture_shape(member_dims, other_dims, false))
					{
						has_peer = true;
					}
					if (df_same_picture_shape(member_dims, other_dims, true))
					{
						has_peer_with_swap = true;
					}
					if (has_peer && has_peer_with_swap)
					{
						break;
					}
				}

				if (!has_peer)
				{
					++aspect_solo;
				}
				if (!has_peer_with_swap)
				{
					++aspect_solo_swap;
				}
				if (has_peer_with_swap)
				{
					size_t* s = (size_t*)df_array_push(&shaped);
					if (s != NULL)
					{
						*s = member;
					}
				}
			}

			if (shaped.count < 2u)
			{
				df_array_free(&shaped);
				continue;
			}

			const size_t* shaped_arr = (const size_t*)shaped.p;
			candidate_count += (uint32_t)shaped.count;
			if (cand_flags != NULL)
			{
				for (size_t si = 0; si < shaped.count; ++si)
				{
					cand_flags[shaped_arr[si]] = 1u;
				}
			}

			bool evidence_complete = true;
			for (size_t si = 0; si < shaped.count; ++si)
			{
				const size_t member = shaped_arr[si];
				if (file_arr[member].file->has_phash)
				{
					continue;
				}
				evidence_complete = false;
				++wanted_count;
				if (phash_wanted.count < DF_MAX_PHASH_REQUESTS_PER_PASS)
				{
					phash_request_rec* req = (phash_request_rec*)df_array_push(&phash_wanted);
					if (req != NULL)
					{
						req->path = file_arr[member].full_path;
						req->modified = file_arr[member].file->file_modified;
						req->size = file_arr[member].file->size;
					}
				}
			}

			if (!evidence_complete)
			{
				df_array_free(&shaped);
				continue;
			}

			size_t anchor = file_count;
			df_phash_rotations anchor_hashes;
			memset(&anchor_hashes, 0, sizeof anchor_hashes);

			for (size_t si = 0; si < shaped.count; ++si)
			{
				const size_t member = shaped_arr[si];
				const df_index_file* mf = file_arr[member].file;
				const df_phash_rotations hashes = df_index_file_phash(mf);
				if (!mf->has_phash || !df_phash_is_usable(hashes.h[0]))
				{
					continue;
				}
				if (anchor == file_count || txt_icmp(file_arr[member].full_path, file_arr[anchor].full_path) < 0)
				{
					anchor = member;
					anchor_hashes = hashes;
				}
			}

			if (anchor == file_count)
			{
				df_array_free(&shaped);
				continue;
			}

			if (g_anchor_hook_fn != NULL)
			{
				g_anchor_hook_fn(g_anchor_hook_ctx, file_arr[anchor].file);
			}

			const uint64_t anchor_hash = anchor_hashes.h[0];
			df_array matched;
			df_array_init(&matched, sizeof(size_t));
			size_t same_orientation_matches = 0;

			for (size_t si = 0; si < shaped.count; ++si)
			{
				const size_t member = shaped_arr[si];
				if (member == anchor)
				{
					continue;
				}
				const df_index_file* mf = file_arr[member].file;
				const df_phash_rotations hashes = df_index_file_phash(mf);
				if (!mf->has_phash || !df_phash_is_usable(hashes.h[0]))
				{
					continue;
				}
				if (df_phash_rotations_distance(anchor_hash, hashes) > DF_MAX_DUPLICATE_PHASH_DISTANCE)
				{
					continue;
				}
				size_t* mslot = (size_t*)df_array_push(&matched);
				if (mslot != NULL)
				{
					*mslot = member;
				}
				if (df_phash_distance(anchor_hash, hashes.h[0]) <= DF_MAX_DUPLICATE_PHASH_DISTANCE)
				{
					++same_orientation_matches;
				}
			}

			if (same_orientation_matches > DF_MAX_SIMILAR_PICTURES_AT_ONE_CAPTURE_TIME)
			{
				for (size_t si = 0; si < shaped.count; ++si)
				{
					crowded[shaped_arr[si]] = 1u;
				}
				++crowded_count;
				df_array_free(&matched);
				df_array_free(&shaped);
				continue;
			}

			const ld_size anchor_dims = file_arr[anchor].file->has_metadata
			                                ? df_item_metadata_dimensions(&file_arr[anchor].file->metadata)
			                                : (ld_size){0, 0};
			const size_t* matched_arr = (const size_t*)matched.p;
			for (size_t mi = 0; mi < matched.count; ++mi)
			{
				const size_t member = matched_arr[mi];
				uf_unite(parents, ranks, anchor, member);
				grades[anchor] = df_strongest_copy_grade(grades[anchor], DF_COPY_GRADE_SAME_PICTURE);
				grades[member] = df_strongest_copy_grade(grades[member], DF_COPY_GRADE_SAME_PICTURE);
				const ld_size mdims = file_arr[member].file->has_metadata
				                          ? df_item_metadata_dimensions(&file_arr[member].file->metadata)
				                          : (ld_size){0, 0};
				if (!df_same_picture_shape(anchor_dims, mdims, true))
				{
					++matched_cross_aspect;
				}
			}

			matched_count += (uint32_t)matched.count;
			df_array_free(&matched);
			df_array_free(&shaped);
		}

		for (size_t bi = 0; bi < buckets.count; ++bi)
		{
			df_array_free(&((capture_bucket*)buckets.p)[bi].members);
		}
		df_array_free(&buckets);

		uint32_t usable_held = 0;
		uint32_t declined_held = 0;
		uint32_t uninvited = 0;
		for (size_t i = 0; i < file_count; ++i)
		{
			if (!file_arr[i].file->has_phash)
			{
				continue;
			}
			const df_phash_rotations hashes = df_index_file_phash(file_arr[i].file);
			if (df_phash_is_usable(hashes.h[0]))
			{
				++usable_held;
			}
			else
			{
				++declined_held;
			}
			if (cand_flags != NULL && cand_flags[i] == 0u)
			{
				++uninvited;
			}
		}
		df_array_free(&is_candidate);

		df_index_counters* perf = df_index_perf();
		sys_atomic_store_u32(&perf->pass_pictures, dated_pictures);
		sys_atomic_store_u32(&perf->pass_buckets, (uint32_t)buckets.count);
		sys_atomic_store_u32(&perf->pass_candidates, candidate_count);
		sys_atomic_store_u32(&perf->pass_wanted, wanted_count);
		sys_atomic_store_u32(&perf->pass_matched, matched_count);
		sys_atomic_store_u32(&perf->pass_crowded, crowded_count);
		sys_atomic_store_u32(&perf->pass_usable_held, usable_held);
		sys_atomic_store_u32(&perf->pass_declined_held, declined_held);
		sys_atomic_store_u32(&perf->pass_uninvited, uninvited);
		sys_atomic_store_u32(&perf->pass_dims_unknown, dims_unknown);
		sys_atomic_store_u32(&perf->pass_aspect_solo, aspect_solo);
		sys_atomic_store_u32(&perf->pass_aspect_solo_swap, aspect_solo_swap);
		sys_atomic_store_u32(&perf->pass_matched_cross_aspect, matched_cross_aspect);

		self->stats.indexed_phash_count = (int32_t)usable_held;
		self->stats.indexed_phash_declined_count = (int32_t)declined_held;
		self->stats.indexed_phash_uninvited_count = (int32_t)uninvited;
	}

	df_hash component_counts;
	df_hash_init(&component_counts);
	for (size_t i = 0; i < file_count; ++i)
	{
		const uint64_t rkey = (uint64_t)uf_find_root(parents, i) + 1u;
		uint64_t cnt = 0;
		(void)df_hash_get(&component_counts, rkey, &cnt);
		(void)df_hash_put(&component_counts, rkey, cnt + 1u);
	}

	df_hash component_groups;
	df_hash_init(&component_groups);
	assign_group_ids(file_count, parents, file_arr, false, &component_counts, &component_groups);

	bool duplicates_changed = false;
	for (size_t i = 0; i < file_count; ++i)
	{
		if (df_app_is_closing())
		{
			break;
		}
		const uint64_t rkey = (uint64_t)uf_find_root(parents, i) + 1u;
		uint64_t cnt64 = 0;
		(void)df_hash_get(&component_counts, rkey, &cnt64);
		uint64_t grp64 = 0;
		const uint32_t group = df_hash_get(&component_groups, rkey, &grp64) ? (uint32_t)grp64 : 0u;
		const df_copy_grade grade = group == 0u ? DF_COPY_GRADE_NONE : grades[i];

		df_duplicate_info dup_info;
		memset(&dup_info, 0, sizeof dup_info);
		dup_info.group = group;
		dup_info.count = (uint32_t)cnt64;
		dup_info.same_picture_crowded = crowded[i];
		dup_info.grade = (uint8_t)grade;

		if (!df_duplicate_info_eq(file_arr[i].file->duplicates, dup_info))
		{
			if (df_index_state_set_duplicate_info(self, file_arr[i].full_path, dup_info))
			{
				duplicates_changed = true;
			}
		}
	}

	self->stats.indexed_dup_folder_count = (int32_t)component_groups.count;
	self->stats.indexed_crc_count = indexed_crc_count;
	self->stats.indexed_max_compare_count = max_compare_count;
	self->stats.predictions_ms = (int32_t)(df_now_ms() - start_ms);

	df_index_counters* perf = df_index_perf();
	sys_atomic_store_u32(&perf->pass_files, (uint32_t)file_count);
	sys_atomic_store_u32(&perf->pass_crc_held, (uint32_t)indexed_crc_count);
	sys_atomic_store_u32(&perf->pass_dup_groups, (uint32_t)component_groups.count);

	df_hash_free(&component_counts);
	df_hash_free(&component_groups);
	df_array_free(&parents_arr);
	df_array_free(&ranks_arr);
	df_array_free(&grades_arr);
	df_array_free(&crowded_arr);

	char lbuf[128];
	const int ln = snprintf(lbuf, sizeof lbuf, "Index update predictions: %zu folders in %d ms", folder_count,
	                        self->stats.predictions_ms);
	if (ln > 0)
	{
		df_log(df_cs("index"), dd_string_make((const uint8_t*)lbuf, (size_t)ln));
	}

	if (duplicates_changed)
	{
		self->duplicates_changed = true;
		df_index_state_invalidate_view(self, DF_VIEW_INVALID_PRESENCE);
	}

	if (phash_wanted.count > 0 && !df_app_is_closing())
	{
		df_index_state_queue_calc_perceptual_hashes(self, &phash_wanted);
	}
	df_array_free(&phash_wanted);
}

void df_index_state_update_predictions(struct df_index_state* self)
{
	df_array folders;
	df_array_init(&folders, sizeof(df_search_index_folder_item));
	if (df_index_state_all_folders(self, &folders) != DD_OK)
	{
		release_folder_items(&folders);
		return;
	}

	df_array files;
	df_array_init(&files, sizeof(dup_candidate));
	df_array dups;
	df_array_init(&dups, sizeof(dup_evidence));

	update_predictions_work(self, &folders, &files, &dups);

	df_array_free(&dups);
	df_array_free(&files);
	release_folder_items(&folders);
}

/* ---- Perceptual hash worker ---------------------------------------------------------------------------------- */

typedef struct phash_task_ctx
{
	struct df_index_state* index;
	df_array requests; /* phash_request_rec */
} phash_task_ctx;

static bool read_file_whole(dd_string path, uint64_t max_bytes, df_array* out_bytes, uint64_t* out_size)
{
	sys_file f;
	memset(&f, 0, sizeof f);
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
	if (sys_file_open(path, mode, &f, NULL) != DD_OK)
	{
		return false;
	}
	uint64_t fsize = 0;
	if (sys_file_size(&f, &fsize, NULL) != DD_OK)
	{
		sys_file_close(&f);
		return false;
	}
	*out_size = fsize;
	if (fsize == 0 || fsize > max_bytes)
	{
		sys_file_close(&f);
		return false;
	}
	if (df_array_reserve(out_bytes, (size_t)fsize) != DD_OK)
	{
		sys_file_close(&f);
		return false;
	}
	out_bytes->count = (size_t)fsize;
	size_t got = 0;
	const dd_status st = sys_file_read_at(&f, 0, dd_slice_of(out_bytes->p, (size_t)fsize), &got, NULL);
	sys_file_close(&f);
	if (st != DD_OK || got != (size_t)fsize)
	{
		df_array_clear(out_bytes);
		return false;
	}
	return true;
}

static void phash_task_ctx_free(phash_task_ctx* ctx)
{
	df_array_free(&ctx->requests);
	dd_free(df_alloc(), ctx, sizeof *ctx);
}

/* A batch that will not be hashed: it is ended all the same, so predictions do not wait on it. */
static void phash_task_ctx_release(void* block)
{
	phash_task_ctx* ctx = (phash_task_ctx*)block;
	sys_atomic_add_u32(&ctx->index->phash_batches, 0u - 1u);
	phash_task_ctx_free(ctx);
}

static void phash_task_fn(void* block)
{
	phash_task_ctx* ctx = (phash_task_ctx*)block;
	struct df_index_state* self = ctx->index;

	if (!df_index_state_scan_io_start(self))
	{
		phash_task_ctx_release(ctx);
		return;
	}

	df_files ff;
	const bool ff_ok = df_files_init(&ff) == DD_OK;
	df_array blob;
	df_array_init(&blob, 1);
	df_array hashed;
	df_array_init(&hashed, sizeof(df_phash_result));
	(void)df_array_reserve(&hashed, DF_PHASH_PUBLISH_GROUP);

	bool published_any = false;
	const phash_request_rec* reqs = (const phash_request_rec*)ctx->requests.p;

	for (size_t i = 0; i < ctx->requests.count; ++i)
	{
		if (df_app_is_closing())
		{
			break;
		}
		const phash_request_rec* req = &reqs[i];
		df_phash_rotations hash;
		memset(&hash, 0, sizeof hash);
		bool readable = false;
		const bool known_crash = df_crash_files_is_known(df_crash_files(), req->path);

		if (!known_crash && ff_ok)
		{
			df_loading_media_inc();
			const uint64_t t0 = sys_monotonic_ns();
			df_index_counters* perf = df_index_perf();
			dup_perf_add_u64(&perf->phash_computed, 1);
			const uint64_t open_id = df_crash_files_add_open(df_crash_files(), req->path,
			                                                 df_cs("queue_calc_perceptual_hashes"));

			uint64_t fsize = 0;
			df_array_clear(&blob);
			if (read_file_whole(req->path, DF_MAX_PHASH_FILE_BYTES, &blob, &fsize))
			{
				readable = true;
				dup_perf_add_u64(&perf->phash_bytes, fsize);
				hash = df_files_calc_perceptual_hash_rotations(&ff, df_array_bytes(&blob));
			}
			else
			{
				dup_perf_add_u64(&perf->phash_unreadable, 1);
			}

			df_crash_files_remove_open(df_crash_files(), open_id);
			const uint64_t dt_us = (sys_monotonic_ns() - t0) / 1000u;
			dup_perf_add_u64(&perf->phash_us, dt_us);
			df_perf_max_u32(&perf->phash_max_us, (uint32_t)dt_us);
			df_loading_media_dec();
		}

		df_phash_result* res = (df_phash_result*)df_array_push(&hashed);
		if (res != NULL)
		{
			res->path = req->path;
			res->revision.modified = req->modified;
			res->revision.size = req->size;
			if (df_phash_is_usable(hash.h[0]))
			{
				res->rotations = hash;
				res->persist = true;
				dup_perf_add_u64(&df_index_perf()->phash_usable, 1);
			}
			else
			{
				res->rotations = (df_phash_rotations){{DF_PHASH_DECLINED, 0, 0, 0}};
				res->persist = !known_crash;
				if (readable)
				{
					dup_perf_add_u64(&df_index_perf()->phash_declined, 1);
				}
			}
		}

		if (hashed.count >= DF_PHASH_PUBLISH_GROUP)
		{
			published_any = true;
			df_index_state_save_phashes(self, &hashed, false, false);
			df_array_clear(&hashed);
		}
	}

	published_any = published_any || hashed.count > 0;
	df_index_state_save_phashes(self, &hashed, published_any, true);

	df_array_free(&hashed);
	df_array_free(&blob);
	if (ff_ok)
	{
		df_files_free(&ff);
	}
	df_index_state_scan_io_end(self);
	phash_task_ctx_free(ctx);
}

void df_index_state_queue_calc_perceptual_hashes(struct df_index_state* self, df_array* requests)
{
	phash_task_ctx* ctx = (phash_task_ctx*)dd_alloc(df_alloc(), sizeof *ctx);
	if (ctx == NULL)
	{
		df_array_free(requests);
		return;
	}
	ctx->index = self;
	ctx->requests = *requests;
	df_array_init(requests, sizeof(phash_request_rec));

	sys_atomic_add_u32(&self->phash_batches, 1);
	/* Refused, the batch is released and ended. */
	(void)df_async_post_owned(DF_QUEUE_CRC, phash_task_fn, ctx, phash_task_ctx_release);
}

/* ---- Presence ------------------------------------------------------------------------------------------------ */

typedef struct presence_match
{
	df_item_presence state;
	df_duplicate_info duplicates;
} presence_match;

typedef struct presence_request
{
	uint64_t key;
	dd_string path; /* interned */
	uint64_t size;
	int64_t file_modified;
	int64_t media_created;
	uint32_t crc32c;
	bool is_folder;
	bool is_bitmap;
	ld_size dimensions;
	df_item_presence prev_presence;
	df_duplicate_info prev_duplicates;
} presence_request;

typedef struct presence_result
{
	presence_request source;
	presence_match match;
} presence_result;

typedef struct hash_req_pair
{
	uint32_t hash;
	size_t index;
} hash_req_pair;

typedef struct presence_similar_candidate
{
	size_t request_index;
	dd_string path; /* interned */
	df_phash_rotations phash;
	int64_t file_modified;
	uint64_t size;
	df_duplicate_info duplicates;
	ld_size dimensions;
} presence_similar_candidate;

static int32_t presence_rank(df_item_presence presence)
{
	switch (presence)
	{
	case DF_ITEM_PRESENCE_NEWER_IN: return 3;
	case DF_ITEM_PRESENCE_SIMILAR_IN: return 2;
	case DF_ITEM_PRESENCE_OLDER_IN: return 1;
	case DF_ITEM_PRESENCE_THIS_IN:
	case DF_ITEM_PRESENCE_NOT_IN:
	case DF_ITEM_PRESENCE_UNKNOWN: return 0;
	}
	return 0;
}

static bool prefer_duplicate_info(df_duplicate_info candidate, df_duplicate_info current)
{
	if (current.group == 0u)
	{
		return candidate.group != 0u;
	}
	if (candidate.group == 0u)
	{
		return false;
	}
	if (candidate.group != current.group)
	{
		return candidate.group < current.group;
	}
	return candidate.count > current.count;
}

static df_copy_grade dup_match_grade_req(const df_index_file* file, const presence_request* other)
{
	if (file->crc32c != 0u && file->size == other->size && file->crc32c == other->crc32c)
	{
		return DF_COPY_GRADE_IDENTICAL;
	}
	const bool name_match = txt_icmp(df_interned_text(file->name), path_name_part(other->path)) == 0;
	if (name_match && df_file_type_has_trait(file->ft, DF_FILE_TRAIT_AV) && file->size != 0u && other->size != 0u &&
	    file->size == other->size)
	{
		return DF_COPY_GRADE_SAME_FILE;
	}
	const int64_t created = df_index_file_created(file);
	return (name_match && df_date_is_valid(created) && created == other->media_created) ? DF_COPY_GRADE_SAME_FILE
	                                                                                    : DF_COPY_GRADE_NONE;
}

static int32_t cmp_hash_req_pair(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const hash_req_pair* l = (const hash_req_pair*)a;
	const hash_req_pair* r = (const hash_req_pair*)b;
	if (l->hash != r->hash)
	{
		return l->hash < r->hash ? -1 : 1;
	}
	return 0;
}

static int32_t cmp_similar_candidate(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const presence_similar_candidate* l = (const presence_similar_candidate*)a;
	const presence_similar_candidate* r = (const presence_similar_candidate*)b;
	if (l->request_index != r->request_index)
	{
		return l->request_index < r->request_index ? -1 : 1;
	}
	return 0;
}

static void items_possible_hashes_contains(presence_match* matches, const df_array* possible,
                                           const presence_request* requests, const df_index_file* indexed_file,
                                           uint32_t hash)
{
	const hash_req_pair* arr = (const hash_req_pair*)possible->p;
	size_t lo = 0;
	size_t hi = possible->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (arr[mid].hash < hash)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}

	while (lo < possible->count && arr[lo].hash == hash)
	{
		const size_t request_index = arr[lo].index;
		const presence_request* request = &requests[request_index];
		const df_copy_grade grade = dup_match_grade_req(indexed_file, request);

		if (grade != DF_COPY_GRADE_NONE)
		{
			df_item_presence candidate = DF_ITEM_PRESENCE_UNKNOWN;
			if (indexed_file->file_modified == request->file_modified ||
			    (indexed_file->crc32c != 0u && indexed_file->crc32c == request->crc32c))
			{
				candidate = DF_ITEM_PRESENCE_SIMILAR_IN;
			}
			else if (indexed_file->file_modified < request->file_modified)
			{
				candidate = DF_ITEM_PRESENCE_OLDER_IN;
			}
			else if (indexed_file->file_modified > request->file_modified)
			{
				candidate = DF_ITEM_PRESENCE_NEWER_IN;
			}

			df_duplicate_info duplicates = indexed_file->duplicates;
			duplicates.grade = (uint8_t)grade;
			presence_match* current = &matches[request_index];

			if (presence_rank(candidate) > presence_rank(current->state) ||
			    (candidate == current->state && prefer_duplicate_info(duplicates, current->duplicates)))
			{
				current->state = candidate;
				current->duplicates = duplicates;
			}
		}
		++lo;
	}
}

static df_phash_rotations presence_hash_of(df_files* decoder, bool decoder_ok, struct df_index_state* index,
                                           dd_string path, int64_t modified, uint64_t size, df_phash_rotations known,
                                           df_array* blob)
{
	if (known.h[0] != 0u)
	{
		return known;
	}

	if (df_crash_files_is_known(df_crash_files(), path))
	{
		const df_phash_rotations declined = {{DF_PHASH_DECLINED, 0, 0, 0}};
		df_index_state_save_phash(index, path, (df_index_file_revision){modified, size}, declined, false);
		return declined;
	}

	df_phash_rotations hash;
	memset(&hash, 0, sizeof hash);

	if (decoder_ok)
	{
		df_loading_media_inc();
		const uint64_t t0 = sys_monotonic_ns();
		df_index_counters* perf = df_index_perf();
		dup_perf_add_u64(&perf->phash_computed, 1);
		dup_perf_add_u64(&perf->phash_presence, 1);
		const uint64_t open_id = df_crash_files_add_open(df_crash_files(), path, df_cs("resolve_similar_presence"));

		uint64_t fsize = 0;
		df_array_clear(blob);
		if (read_file_whole(path, DF_MAX_PHASH_FILE_BYTES, blob, &fsize))
		{
			dup_perf_add_u64(&perf->phash_bytes, fsize);
			hash = df_files_calc_perceptual_hash_rotations(decoder, df_array_bytes(blob));
			if (df_phash_is_usable(hash.h[0]))
			{
				dup_perf_add_u64(&perf->phash_usable, 1);
			}
			else
			{
				dup_perf_add_u64(&perf->phash_declined, 1);
			}
		}
		else
		{
			dup_perf_add_u64(&perf->phash_unreadable, 1);
		}

		df_crash_files_remove_open(df_crash_files(), open_id);
		const uint64_t dt_us = (sys_monotonic_ns() - t0) / 1000u;
		dup_perf_add_u64(&perf->phash_us, dt_us);
		df_perf_max_u32(&perf->phash_max_us, (uint32_t)dt_us);
		df_loading_media_dec();
	}

	if (!df_phash_is_usable(hash.h[0]))
	{
		hash = (df_phash_rotations){{DF_PHASH_DECLINED, 0, 0, 0}};
	}

	df_index_state_save_phash(index, path, (df_index_file_revision){modified, size}, hash, true);
	return hash;
}

static void resolve_similar_presence(struct df_index_state* index, const presence_request* requests,
                                     presence_match* matches, df_array* candidates)
{
	if (candidates->count == 0)
	{
		return;
	}
	(void)df_array_sort(candidates, cmp_similar_candidate, NULL);

	df_files decoder;
	const bool decoder_ok = df_files_init(&decoder) == DD_OK;
	df_array blob;
	df_array_init(&blob, 1);

	const presence_similar_candidate* carr = (const presence_similar_candidate*)candidates->p;

	for (size_t i = 0; i < candidates->count;)
	{
		if (df_app_is_closing())
		{
			break;
		}
		size_t group_end = i;
		while (group_end < candidates->count && carr[group_end].request_index == carr[i].request_index)
		{
			++group_end;
		}
		const size_t member_count = group_end - i;
		const size_t request_index = carr[i].request_index;
		const presence_request* request = &requests[request_index];
		const bool already_matched = matches[request_index].state != DF_ITEM_PRESENCE_UNKNOWN;

		if (!already_matched && member_count <= DF_MAX_PHOTOS_SHARING_CAPTURE_TIME)
		{
			const df_phash_rotations empty_rot = {{0, 0, 0, 0}};
			const df_phash_rotations probe_hash = presence_hash_of(&decoder, decoder_ok, index, request->path,
			                                                       request->file_modified, request->size, empty_rot,
			                                                       &blob);

			if (df_phash_is_usable(probe_hash.h[0]))
			{
				const presence_similar_candidate* matched[DF_MAX_PHOTOS_SHARING_CAPTURE_TIME];
				size_t matched_count = 0;
				size_t same_orientation_matches = 0;

				for (size_t ci = i; ci < group_end; ++ci)
				{
					const presence_similar_candidate* cand = &carr[ci];
					if (cand->duplicates.same_picture_crowded != 0u)
					{
						continue;
					}
					if (!df_same_picture_shape(request->dimensions, cand->dimensions, true))
					{
						continue;
					}
					const df_phash_rotations cand_hash = presence_hash_of(&decoder, decoder_ok, index, cand->path,
					                                                      cand->file_modified, cand->size, cand->phash,
					                                                      &blob);
					if (!df_phash_is_usable(cand_hash.h[0]))
					{
						continue;
					}
					if (df_phash_rotations_distance(probe_hash.h[0], cand_hash) > DF_MAX_DUPLICATE_PHASH_DISTANCE)
					{
						continue;
					}
					matched[matched_count++] = cand;
					if (df_phash_distance(probe_hash.h[0], cand_hash.h[0]) <= DF_MAX_DUPLICATE_PHASH_DISTANCE)
					{
						++same_orientation_matches;
					}
				}

				if (same_orientation_matches <= DF_MAX_SIMILAR_PICTURES_AT_ONE_CAPTURE_TIME)
				{
					for (size_t mi = 0; mi < matched_count; ++mi)
					{
						const presence_similar_candidate* cand = matched[mi];
						df_item_presence state = DF_ITEM_PRESENCE_SIMILAR_IN;
						if (cand->file_modified < request->file_modified)
						{
							state = DF_ITEM_PRESENCE_OLDER_IN;
						}
						else if (cand->file_modified > request->file_modified)
						{
							state = DF_ITEM_PRESENCE_NEWER_IN;
						}

						df_duplicate_info duplicates = cand->duplicates;
						duplicates.grade = (uint8_t)DF_COPY_GRADE_SAME_PICTURE;
						presence_match* current = &matches[request_index];
						if (presence_rank(state) > presence_rank(current->state))
						{
							current->state = state;
							current->duplicates = duplicates;
						}
					}
				}
			}
		}
		i = group_end;
	}

	df_array_free(&blob);
	if (decoder_ok)
	{
		df_files_free(&decoder);
	}
}

typedef struct presence_task_ctx
{
	df_array requests; /* presence_request */
} presence_task_ctx;

typedef struct presence_ui_ctx
{
	struct df_index_state* index;
	df_array results; /* presence_result */
} presence_ui_ctx;

static df_item_set* g_test_presence_target = NULL;

void df_index_state_set_test_presence_target(df_item_set* items)
{
	g_test_presence_target = items;
}

static void apply_presence_results(struct df_index_state* index, const df_array* results)
{
	if (results->count == 0)
	{
		return;
	}
	df_view_state* vs = df_view_state_instance();

	bool changed = false;
	bool counts_changed = false;
	bool stale = false;
	for (size_t i = 0; i < results->count; ++i)
	{
		const presence_result* result = (const presence_result*)df_array_at(results, i);
		if (g_test_presence_target != NULL)
		{
			for (size_t ti = 0; ti < g_test_presence_target->items.count; ++ti)
			{
				df_item* titem = (df_item*)df_array_at(&g_test_presence_target->items, ti);
				if (titem->key == result->source.key)
				{
					df_item_set_presence(titem, result->match.state);
					titem->duplicates = result->match.duplicates;
				}
			}
		}
		df_item* item = vs != NULL ? df_listing_find(&vs->listing, result->source.key) : NULL;
		if (item != NULL)
		{
			if (item->size != result->source.size || item->modified != result->source.file_modified ||
			    item->media_created != result->source.media_created || item->crc32c != result->source.crc32c)
			{
				stale = true;
				continue;
			}
			if ((df_item_presence)item->presence == result->match.state &&
			    df_duplicate_info_eq(item->duplicates, result->match.duplicates))
			{
				continue;
			}
			if (item->duplicates.count != result->match.duplicates.count)
			{
				counts_changed = true;
			}
			df_item_set_presence(item, result->match.state);
			item->duplicates = result->match.duplicates;
			changed = true;
		}
		else if (result->source.prev_presence != result->match.state ||
		         !df_duplicate_info_eq(result->source.prev_duplicates, result->match.duplicates))
		{
			if (result->source.prev_duplicates.count != result->match.duplicates.count)
			{
				counts_changed = true;
			}
			changed = true;
		}
	}

	if (stale && index != NULL)
	{
		df_index_state_invalidate_view(index, DF_VIEW_INVALID_PRESENCE);
	}
	if (changed && index != NULL)
	{
		df_index_state_invalidate_view(index, DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT |
		                                          (counts_changed ? DF_VIEW_INVALID_DUPLICATE_COUNTS : 0u));
	}
}

static void presence_ui_ctx_release(void* block)
{
	presence_ui_ctx* uctx = (presence_ui_ctx*)block;
	df_array_free(&uctx->results);
	dd_free(df_alloc(), uctx, sizeof *uctx);
}

static void presence_ui_fn(void* block)
{
	presence_ui_ctx* uctx = (presence_ui_ctx*)block;
	apply_presence_results(uctx->index, &uctx->results);
	presence_ui_ctx_release(uctx);
}

static void presence_task_ctx_free(void* block)
{
	presence_task_ctx* ctx = (presence_task_ctx*)block;
	df_array_free(&ctx->requests);
	dd_free(df_alloc(), ctx, sizeof *ctx);
}

void df_index_state_clear_presence(struct df_index_state* self)
{
	df_latest_clear(&self->presence_request, presence_task_ctx_free);
}

static void presence_task_fn(dd_view_u8 payload)
{
	struct df_index_state* self = NULL;
	memcpy(&self, payload.p, sizeof self);
	presence_task_ctx* ctx = (presence_task_ctx*)df_latest_take(&self->presence_request);
	if (ctx == NULL)
	{
		return; /* an earlier task took the newest request */
	}

	const uint64_t start_ms = df_now_ms();
	const size_t req_count = ctx->requests.count;
	const presence_request* requests = (const presence_request*)ctx->requests.p;

	df_array matches_arr;
	df_array_init(&matches_arr, sizeof(presence_match));
	if (df_array_reserve(&matches_arr, req_count) != DD_OK)
	{
		presence_task_ctx_free(ctx);
		return;
	}
	matches_arr.count = req_count;
	memset(matches_arr.p, 0, req_count * sizeof(presence_match));
	presence_match* matches = (presence_match*)matches_arr.p;
	for (size_t i = 0; i < req_count; ++i)
	{
		matches[i].state = DF_ITEM_PRESENCE_UNKNOWN;
	}

	df_array possible;
	df_array_init(&possible, sizeof(hash_req_pair));
	df_array time_reqs;
	df_array_init(&time_reqs, sizeof(size_t));
	df_hash time_req_map; /* created -> 1 */
	df_hash_init(&time_req_map);

	for (size_t index = 0; index < req_count; ++index)
	{
		const presence_request* req = &requests[index];
		if (req->is_folder)
		{
			continue;
		}
		const dd_string folder_path = path_folder_part(req->path);
		const df_index_folder* folder = df_index_state_find_folder(self, folder_path);
		if (folder != NULL && folder->is_in_collection)
		{
			matches[index].state = DF_ITEM_PRESENCE_THIS_IN;
			const df_index_file* file = df_index_folder_find_file(folder, path_name_part(req->path));
			if (file != NULL)
			{
				matches[index].duplicates = file->duplicates;
			}
			df_index_folder_release(folder);
			continue;
		}
		if (folder != NULL)
		{
			df_index_folder_release(folder);
		}

		if (req->crc32c != 0u)
		{
			hash_req_pair* p = (hash_req_pair*)df_array_push(&possible);
			if (p != NULL)
			{
				p->hash = req->crc32c;
				p->index = index;
			}
		}
		if (df_date_is_valid(req->media_created))
		{
			hash_req_pair* p = (hash_req_pair*)df_array_push(&possible);
			if (p != NULL)
			{
				p->hash = x64to32((uint64_t)req->media_created);
				p->index = index;
			}
			if (req->is_bitmap)
			{
				(void)df_hash_put(&time_req_map, (uint64_t)req->media_created, 1u);
			}
		}
		{
			hash_req_pair* p = (hash_req_pair*)df_array_push(&possible);
			if (p != NULL)
			{
				p->hash = txt_fnv1a_i(path_name_part(req->path));
				p->index = index;
			}
		}
	}

	df_array similar_candidates;
	df_array_init(&similar_candidates, sizeof(presence_similar_candidate));

	if (possible.count > 0)
	{
		(void)df_array_sort(&possible, cmp_hash_req_pair, NULL);

		df_array folders;
		df_array_init(&folders, sizeof(df_search_index_folder_item));
		if (df_index_state_all_folders(self, &folders) == DD_OK)
		{
			const df_search_index_folder_item* fitems = (const df_search_index_folder_item*)folders.p;
			for (size_t fi = 0; fi < folders.count; ++fi)
			{
				const df_index_folder* folder_item = fitems[fi].node;
				if (folder_item == NULL || !folder_item->is_in_collection)
				{
					continue;
				}
				for (size_t i = 0; i < folder_item->file_count; ++i)
				{
					const df_index_file* file = &folder_item->files[i];
					if (file->crc32c != 0u)
					{
						items_possible_hashes_contains(matches, &possible, requests, file, file->crc32c);
					}
					const int64_t created_date = df_index_file_created(file);
					if (df_date_is_valid(created_date))
					{
						items_possible_hashes_contains(matches, &possible, requests, file,
						                               x64to32((uint64_t)created_date));
						if (df_hash_get(&time_req_map, (uint64_t)created_date, NULL) &&
						    df_file_type_has_trait(file->ft, DF_FILE_TRAIT_BITMAP))
						{
							char pbuf[DF_PATH_CAP];
							const dd_string fpath = df_intern(
								combine_file_path(fitems[fi].path, df_interned_text(file->name),
							                      dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
							const ld_size file_dims = file->has_metadata ? df_item_metadata_dimensions(&file->metadata)
							                                             : (ld_size){0, 0};
							for (size_t ri = 0; ri < req_count; ++ri)
							{
								if (!requests[ri].is_folder && requests[ri].is_bitmap &&
								    requests[ri].media_created == created_date)
								{
									presence_similar_candidate* sc = (presence_similar_candidate*)df_array_push(
										&similar_candidates);
									if (sc != NULL)
									{
										sc->request_index = ri;
										sc->path = fpath;
										sc->phash = df_index_file_phash(file);
										sc->file_modified = file->file_modified;
										sc->size = file->size;
										sc->duplicates = file->duplicates;
										sc->dimensions = file_dims;
									}
								}
							}
						}
					}
					items_possible_hashes_contains(matches, &possible, requests, file,
					                               txt_fnv1a_i(df_interned_text(file->name)));
				}
			}
		}
		release_folder_items(&folders);
	}

	resolve_similar_presence(self, requests, matches, &similar_candidates);
	df_array_free(&similar_candidates);
	df_hash_free(&time_req_map);
	df_array_free(&time_reqs);
	df_array_free(&possible);

	for (size_t index = 0; index < req_count; ++index)
	{
		presence_match* match = &matches[index];
		const presence_request* req = &requests[index];
		if (req->is_folder)
		{
			match->state = DF_ITEM_PRESENCE_UNKNOWN;
			memset(&match->duplicates, 0, sizeof match->duplicates);
			continue;
		}
		if (match->state == DF_ITEM_PRESENCE_UNKNOWN)
		{
			bool evidence_complete = false;
			if (self->fully_loaded)
			{
				const df_index_folder* folder = df_index_state_find_folder(self, path_folder_part(req->path));
				if (folder != NULL)
				{
					const df_index_file* file = df_index_folder_find_file(folder, path_name_part(req->path));
					evidence_complete = file != NULL && !df_needs_scan_impl(folder, file, false, false);
					df_index_folder_release(folder);
				}
			}
			match->state = evidence_complete ? DF_ITEM_PRESENCE_NOT_IN : DF_ITEM_PRESENCE_UNKNOWN;
			memset(&match->duplicates, 0, sizeof match->duplicates);
		}
	}

	presence_ui_ctx* uctx = (presence_ui_ctx*)dd_alloc(df_alloc(), sizeof *uctx);
	if (uctx != NULL)
	{
		uctx->index = self;
		df_array_init(&uctx->results, sizeof(presence_result));
		if (df_array_reserve(&uctx->results, req_count) == DD_OK)
		{
			for (size_t i = 0; i < req_count; ++i)
			{
				presence_result* pr = (presence_result*)df_array_push(&uctx->results);
				if (pr != NULL)
				{
					pr->source = requests[i];
					pr->match = matches[i];
				}
			}
			/* Refused, the results are released unapplied: presence stays as it was. */
			(void)df_ui_post_owned(presence_ui_fn, uctx, presence_ui_ctx_release);
		}
		else
		{
			dd_free(df_alloc(), uctx, sizeof *uctx);
		}
	}

	self->stats.update_presence_ms = (int32_t)(df_now_ms() - start_ms);
	char lbuf[128];
	const int ln = snprintf(lbuf, sizeof lbuf, "Index update presence %zu items in %d ms", req_count,
	                        self->stats.update_presence_ms);
	if (ln > 0)
	{
		df_log(df_cs("index"), dd_string_make((const uint8_t*)lbuf, (size_t)ln));
	}

	df_array_free(&matches_arr);
	presence_task_ctx_free(ctx);
}

void df_index_state_queue_update_presence(struct df_index_state* self, const df_item_set* items)
{
	LD_CHECK(df_is_ui_thread());
	if (items == NULL || df_item_set_is_empty(items))
	{
		return;
	}

	presence_task_ctx* ctx = (presence_task_ctx*)dd_alloc(df_alloc(), sizeof *ctx);
	if (ctx == NULL)
	{
		return;
	}
	df_array_init(&ctx->requests, sizeof(presence_request));

	const size_t count = df_item_set_count(items);
	if (df_array_reserve(&ctx->requests, count) != DD_OK)
	{
		presence_task_ctx_free(ctx);
		return;
	}

	for (size_t i = 0; i < count; ++i)
	{
		const df_item* item = df_item_set_at(items, i);
		char pbuf[DF_PATH_CAP];
		const dd_string path = df_intern(df_item_path(item, dd_slice_of((uint8_t*)pbuf, sizeof pbuf)));
		const df_item_metadata* md = df_item_metadata_of(item);

		presence_request* req = (presence_request*)df_array_push(&ctx->requests);
		if (req == NULL)
		{
			continue;
		}
		req->key = item->key;
		req->path = path;
		req->size = item->size;
		req->file_modified = item->modified;
		req->media_created = item->media_created;
		req->crc32c = item->crc32c;
		req->is_folder = df_item_is_folder(item);
		req->is_bitmap = item->ft != NULL && df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP);
		req->dimensions = md != NULL ? df_item_metadata_dimensions(md) : (ld_size){0, 0};
		req->prev_presence = (df_item_presence)item->presence;
		req->prev_duplicates = item->duplicates;
	}

	/* The newest request waits in the index's slot: a replaced task's payload names only the index. On failure the
	   request is freed and presence stays as it was. */
	(void)df_async_post_latest(DF_QUEUE_INDEX_PRESENCE_SINGLE, &self->presence_request, ctx, presence_task_ctx_free,
	                           presence_task_fn, DF_PAYLOAD(self));
}

/* ---- Identical files ----------------------------------------------------------------------------------------- */

static bool index_file_is_current(dd_string path, const df_index_file* file)
{
	sys_file_info info;
	return sys_path_info(path, &info, NULL) == DD_OK && info.kind == SYS_KIND_FILE && info.size == file->size &&
	       info.modified == file->file_modified;
}

static void match_identical(df_identical_request* requests, uint32_t first, dd_string folder, const df_index_file* file,
                            const df_cancel* cancel, uint32_t cancel_gen)
{
	char path_buf[DF_PATH_CAP];
	const dd_string path = combine_file_path(folder, df_interned_text(file->name),
	                                         dd_slice_of(path_buf, sizeof path_buf));
	uint32_t file_crc = file->crc32c;
	bool current = false;

	for (uint32_t at = first; at != 0; at = requests[at - 1u].next)
	{
		df_identical_request* req = &requests[at - 1u];
		if (req->copy.len > 0 || (req->crc_tried && !req->crc_known) || df_text_ieq(req->path, path))
		{
			continue;
		}
		if (file_crc == 0 && ((file->flags & DF_INDEX_ITEM_IS_OFFLINE) != 0 ||
		                      !df_file_crc32c_checked(path, cancel, cancel_gen, &file_crc) || file_crc == 0))
		{
			return;
		}
		if (!req->crc_tried)
		{
			req->crc_tried = true;
			req->crc_known = df_file_crc32c_checked(req->path, cancel, cancel_gen, &req->crc32c);
		}
		if (!req->crc_known || req->crc32c != file_crc)
		{
			continue;
		}
		if (!current && !index_file_is_current(path, file))
		{
			return; /* changed or gone since it was indexed */
		}
		current = true;
		req->copy = df_intern(path);
	}
}

dd_status df_index_state_find_identical(df_index_state* self, df_identical_request* requests, size_t count,
                                        const df_cancel* cancel, uint32_t cancel_gen)
{
	df_hash by_size; /* size -> 1-based first request */
	df_hash_init(&by_size);
	dd_status st = DD_OK;
	for (size_t i = 0; i < count && st == DD_OK; ++i)
	{
		if (requests[i].size == 0)
		{
			continue; /* every empty file is alike: that says nothing */
		}
		uint64_t first = 0;
		(void)df_hash_get(&by_size, requests[i].size, &first);
		requests[i].next = (uint32_t)first;
		st = df_hash_put(&by_size, requests[i].size, (uint64_t)i + 1u);
	}

	df_array folders;
	df_array_init(&folders, sizeof(df_search_index_folder_item));
	if (st == DD_OK && by_size.count > 0)
	{
		st = df_index_state_all_folders(self, &folders);
	}
	const df_search_index_folder_item* fitems = (const df_search_index_folder_item*)folders.p;
	for (size_t fi = 0; st == DD_OK && fi < folders.count; ++fi)
	{
		if (cancel != NULL && df_cancelled(cancel, cancel_gen))
		{
			break;
		}
		const df_index_folder* folder = fitems[fi].node;
		if (folder == NULL || !folder->is_in_collection)
		{
			continue;
		}
		for (size_t i = 0; i < folder->file_count; ++i)
		{
			uint64_t first = 0;
			if (folder->files[i].size != 0 && df_hash_get(&by_size, folder->files[i].size, &first))
			{
				match_identical(requests, (uint32_t)first, fitems[fi].path, &folder->files[i], cancel, cancel_gen);
			}
		}
	}
	release_folder_items(&folders);
	df_hash_free(&by_size);
	return st;
}
