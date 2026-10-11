// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Resolve file and book evidence per face, compare the unassigned faces with named people, and order Unknown.
// This pass never writes identity, training data or visibility. Owned by docs/faces.md#7-recognizing-people.

#include "model_faces_groups.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "model_dates.h"
#include "model_faces_search.h"
#include "model_items.h"

#include <math.h>

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

void df_picture_evidence_init(df_picture_evidence* ev)
{
	memset(ev, 0, sizeof *ev);
	df_array_init(&ev->regions, sizeof(df_faces_named_region));
}

void df_picture_evidence_free(df_picture_evidence* ev)
{
	df_array_free(&ev->regions);
	memset(ev, 0, sizeof *ev);
}

static void face_person_init(df_face_person* p)
{
	memset(p, 0, sizeof *p);
	df_array_init(&p->confirmed, sizeof(df_person_member));
	df_array_init(&p->suggested, sizeof(df_person_member));
	df_array_init(&p->samples, sizeof(uint32_t));
	df_array_init(&p->positive, sizeof(df_face_exemplar));
	df_array_init(&p->negative, sizeof(df_face_exemplar));
	const dd_allocator* alloc = df_alloc_for(DF_MEMORY_FACES);
	p->confirmed.alloc = alloc;
	p->suggested.alloc = alloc;
	p->samples.alloc = alloc;
	p->positive.alloc = alloc;
	p->negative.alloc = alloc;
}

static void face_person_free(df_face_person* p)
{
	df_array_free(&p->confirmed);
	df_array_free(&p->suggested);
	df_array_free(&p->samples);
	df_array_free(&p->positive);
	df_array_free(&p->negative);
}

static void overview_release_fn(df_shared* s)
{
	df_overview* o = (df_overview*)(void*)s;
	df_face_store_release(o->store);
	df_roster_release(o->roster);
	for (size_t i = 0; i < o->people.count; i++)
	{
		face_person_free((df_face_person*)df_array_at(&o->people, i));
	}
	df_array_free(&o->people);
	df_array_free(&o->unknown);
	df_array_free(&o->hidden);
	df_array_free(&o->not_faces);
	df_array_free(&o->unknown_by_similarity);
	df_array_free(&o->unknown_runs);
	df_array_free(&o->probably_not_faces);
	df_array_free(&o->members);
	for (size_t i = 0; i < o->ruled_out.count; i++)
	{
		df_face_ruled_out* ro = (df_face_ruled_out*)df_array_at(&o->ruled_out, i);
		df_array_free(&ro->person_ids);
	}
	df_array_free(&o->ruled_out);
	df_hash_free(&o->ruled_out_by_face);
	df_array_free(&o->picture_people);
	df_array_free(&o->people_in_pictures);
	for (size_t i = 0; i < o->contradicted.count; i++)
	{
		df_contradicted_entry* ce = (df_contradicted_entry*)df_array_at(&o->contradicted, i);
		df_array_free(&ce->names);
	}
	df_array_free(&o->contradicted);
	df_hash_free(&o->contradicted_by_path);
	df_array_free(&o->count_adjustments);
	df_hash_free(&o->count_adjustments_by_name);
}

const df_overview* df_overview_retain(const df_overview* o)
{
	return (const df_overview*)(const void*)df_shared_retain(o != NULL ? &o->shared : NULL);
}

void df_overview_release(const df_overview* o)
{
	df_shared_release(o != NULL ? &o->shared : NULL);
}

static bool binary_search_u32(const df_array* arr, uint32_t value)
{
	const uint32_t* p = (const uint32_t*)arr->p;
	size_t lo = 0;
	size_t hi = arr->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (p[mid] < value)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return lo < arr->count && p[lo] == value;
}

bool df_overview_is_not_a_face(const df_overview* o, uint32_t face)
{
	return o != NULL && binary_search_u32(&o->not_faces, face);
}

bool df_overview_is_probably_not_a_face(const df_overview* o, uint32_t face)
{
	return o != NULL && binary_search_u32(&o->probably_not_faces, face);
}

const df_face_membership* df_overview_find_membership(const df_overview* o, uint32_t face)
{
	if (o == NULL)
	{
		return NULL;
	}
	const df_face_membership* members = (const df_face_membership*)o->members.p;
	size_t lo = 0;
	size_t hi = o->members.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (members[mid].face <= face)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return lo > 0 && members[lo - 1u].face == face ? &members[lo - 1u] : NULL;
}

const df_array* df_overview_find_ruled_out(const df_overview* o, uint32_t face)
{
	if (o == NULL)
	{
		return NULL;
	}
	uint64_t idx = 0;
	if (!df_hash_get(&o->ruled_out_by_face, (uint64_t)face + 1u, &idx))
	{
		return NULL;
	}
	const df_face_ruled_out* ro = (const df_face_ruled_out*)df_array_at(&o->ruled_out, (size_t)idx);
	return &ro->person_ids;
}

df_picture_people df_overview_picture_people_at(const df_overview* o, size_t entry)
{
	const df_picture_people_entry* entries = (const df_picture_people_entry*)o->picture_people.p;
	const size_t first = entries[entry].first;
	const size_t end = entry + 1u < o->picture_people.count ? entries[entry + 1u].first : o->people_in_pictures.count;
	const df_picture_people result = {(const df_picture_person*)o->people_in_pictures.p + first, end - first};
	return result;
}

df_picture_people df_overview_find_picture_people(const df_overview* o, dd_string path)
{
	const df_picture_people none = {0};
	if (o == NULL || o->picture_people.count == 0)
	{
		return none;
	}
	const uint64_t key = df_item_key(path);
	const df_picture_people_entry* entries = (const df_picture_people_entry*)o->picture_people.p;
	size_t lo = 0;
	size_t hi = o->picture_people.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (entries[mid].key < key)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return lo < o->picture_people.count && entries[lo].key == key ? df_overview_picture_people_at(o, lo) : none;
}

static int32_t cmp_picture_person_fact(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_picture_person_fact* fa = (const df_picture_person_fact*)a;
	const df_picture_person_fact* fb = (const df_picture_person_fact*)b;
	if (fa->key != fb->key)
	{
		return fa->key < fb->key ? -1 : 1;
	}
	if (fa->person != fb->person)
	{
		return fa->person < fb->person ? -1 : 1;
	}
	return (int32_t)fb->confirmed - (int32_t)fa->confirmed;
}

dd_status df_overview_set_picture_people(df_overview* o, df_array* facts)
{
	df_array_clear(&o->picture_people);
	df_array_clear(&o->people_in_pictures);
	dd_status st = df_array_sort(facts, cmp_picture_person_fact, NULL);
	if (st != DD_OK || facts->count == 0)
	{
		return st;
	}

	const df_picture_person_fact* f = (const df_picture_person_fact*)facts->p;
	size_t pictures = 1;
	size_t people = 1;
	for (size_t i = 1; i < facts->count; i++)
	{
		pictures += f[i].key != f[i - 1].key ? 1u : 0u;
		people += f[i].key != f[i - 1].key || f[i].person != f[i - 1].person ? 1u : 0u;
	}
	st = df_array_reserve(&o->picture_people, pictures);
	if (st == DD_OK)
	{
		st = df_array_reserve(&o->people_in_pictures, people);
	}
	if (st != DD_OK)
	{
		return st;
	}

	for (size_t i = 0; i < facts->count; i++)
	{
		const bool new_picture = i == 0 || f[i].key != f[i - 1].key;
		if (new_picture)
		{
			const df_picture_people_entry entry = {f[i].key, f[i].path, (uint32_t)o->people_in_pictures.count};
			*(df_picture_people_entry*)df_array_push(&o->picture_people) = entry;
		}
		if (new_picture || f[i].person != f[i - 1].person)
		{
			const df_picture_person person = {f[i].person, f[i].confirmed};
			*(df_picture_person*)df_array_push(&o->people_in_pictures) = person;
		}
	}
	return DD_OK;
}

bool df_overview_file_name_contradicted(const df_overview* o, dd_string path, dd_string name)
{
	if (o == NULL)
	{
		return false;
	}
	uint64_t idx = 0;
	if (!df_hash_get(&o->contradicted_by_path, df_item_key(path), &idx))
	{
		return false;
	}
	const df_contradicted_entry* ce = (const df_contradicted_entry*)df_array_at(&o->contradicted, (size_t)idx);
	for (size_t i = 0; i < ce->names.count; i++)
	{
		const dd_string n = *(const dd_string*)df_array_at(&ce->names, i);
		if (txt_icmp(n, name) == 0)
		{
			return true;
		}
	}
	return false;
}

/* ---- Internal algorithms ------------------------------------------------------------------------------------- */

static double entry_quality(const df_face_entry* e)
{
	const double eye = (double)e->eye_distance / 70.0;
	return (double)e->confidence / 100.0 * 0.3 + (double)e->frontal / 255.0 * 0.4 + (eye < 1.0 ? eye : 1.0) * 0.3;
}

static dd_status select_exemplars(df_array* faces, size_t limit, df_array* out)
{
	df_array result;
	df_array_init(&result, sizeof(df_face_exemplar));
	if (faces->count <= limit)
	{
		*out = *faces;
		df_array_init(faces, sizeof(df_face_exemplar));
		return DD_OK;
	}

	const size_t max_candidates = 4096u;
	if (faces->count > max_candidates)
	{
		df_face_exemplar* p = (df_face_exemplar*)faces->p;
		for (size_t i = 0; i < max_candidates; i++)
		{
			p[i] = p[i * faces->count / max_candidates];
		}
		faces->count = max_candidates;
	}

	const df_face_exemplar* p = (const df_face_exemplar*)faces->p;
	size_t next = 0;
	for (size_t i = 1u; i < faces->count; i++)
	{
		if (p[i].quality > p[next].quality)
		{
			next = i;
		}
	}

	df_array nearest;
	df_array_init(&nearest, sizeof(float));
	if (df_array_reserve(&nearest, faces->count) != DD_OK)
	{
		df_array_free(&nearest);
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < faces->count; i++)
	{
		float* v = (float*)df_array_push(&nearest);
		*v = DF_NOT_COMPARED;
	}
	float* nearest_p = (float*)nearest.p;
	const size_t take = limit < faces->count ? limit : faces->count;
	for (size_t n = 0; n < take; n++)
	{
		const df_face_exemplar chosen = p[next];
		df_face_exemplar* dst = (df_face_exemplar*)df_array_push(&result);
		if (dst == NULL)
		{
			df_array_free(&nearest);
			df_array_free(&result);
			return DD_NO_MEMORY;
		}
		*dst = chosen;
		nearest_p[next] = 2.0f;
		for (size_t i = 0; i < faces->count; i++)
		{
			if (nearest_p[i] < 2.0f)
			{
				const float s = df_faces_similarity_hash(&chosen.hash, &p[i].hash);
				if (s > nearest_p[i])
				{
					nearest_p[i] = s;
				}
			}
		}
		size_t min_idx = 0;
		for (size_t i = 1u; i < faces->count; i++)
		{
			if (nearest_p[i] < nearest_p[min_idx])
			{
				min_idx = i;
			}
		}
		next = min_idx;
	}
	df_array_free(&nearest);
	df_array_free(out);
	*out = result;
	return DD_OK;
}

static float best_match(df_faces_hash query, uint32_t face, const df_array* exemplars)
{
	float best = DF_NOT_COMPARED;
	const df_face_exemplar* p = (const df_face_exemplar*)exemplars->p;
	for (size_t i = 0; i < exemplars->count; i++)
	{
		if (face != p[i].face)
		{
			const float s = df_faces_similarity_hash(&query, &p[i].hash);
			if (s > best)
			{
				best = s;
			}
		}
	}
	return best;
}

static void choose_samples(df_face_person* p, const df_face_store* store, const int32_t* years)
{
	while (p->samples.count < 3u)
	{
		bool has_best = false;
		uint32_t best = 0;
		double highest = -1.0;
		for (size_t i = 0; i < p->confirmed.count; i++)
		{
			const df_person_member* m = (const df_person_member*)df_array_at(&p->confirmed, i);
			bool already = false;
			for (size_t si = 0; si < p->samples.count; si++)
			{
				if (*(const uint32_t*)df_array_at(&p->samples, si) == m->face)
				{
					already = true;
					break;
				}
			}
			if (already)
			{
				continue;
			}
			const df_face_entry* e = df_face_store_entry(store, m->face);
			double diversity = 1.0;
			for (size_t si = 0; si < p->samples.count; si++)
			{
				const uint32_t sample = *(const uint32_t*)df_array_at(&p->samples, si);
				const df_face_entry* s = df_face_store_entry(store, sample);
				double era = 0.0;
				if (years[e->run] != 0 && years[s->run] != 0)
				{
					const int32_t diff = years[e->run] - years[s->run];
					const double d = (double)(diff < 0 ? -diff : diff) / 10.0;
					era = d < 1.0 ? d : 1.0;
				}
				const int32_t fdiff = (int32_t)e->frontal - (int32_t)s->frontal;
				const double pose = (double)(fdiff < 0 ? -fdiff : fdiff) / 255.0;
				const double div = era * 0.55 + pose * 0.45;
				if (div < diversity)
				{
					diversity = div;
				}
			}
			const double score = diversity + entry_quality(e) * 0.2 + (df_face_entry_is_good(e) ? 0.5 : 0.0) +
			                     (df_face_store_run(store, e->run)->video ? 0.0 : 1.0);
			if (!has_best || score > highest || (score == highest && m->face < best))
			{
				highest = score;
				best = m->face;
				has_best = true;
			}
		}
		if (!has_best)
		{
			break;
		}
		uint32_t* sp = (uint32_t*)df_array_push(&p->samples);
		if (sp == NULL)
		{
			break;
		}
		*sp = best;
	}
}

static bool contains_name(const df_array* names, dd_string name)
{
	for (size_t i = 0; i < names->count; i++)
	{
		const dd_string n = *(const dd_string*)df_array_at(names, i);
		if (txt_icmp(n, name) == 0)
		{
			return true;
		}
	}
	return false;
}

typedef struct df_unknown_neighbour
{
	size_t nearest;
	float score;
} df_unknown_neighbour;

typedef struct df_rot_item
{
	uint64_t rot;
	size_t index;
} df_rot_item;

static int32_t cmp_rot_item(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_rot_item* ra = (const df_rot_item*)a;
	const df_rot_item* rb = (const df_rot_item*)b;
	if (ra->rot != rb->rot)
	{
		return ra->rot < rb->rot ? -1 : 1;
	}
	if (ra->index != rb->index)
	{
		return ra->index < rb->index ? -1 : 1;
	}
	return 0;
}

typedef struct df_order_unknown_ctx
{
	const df_face_store* store;
	const df_array* unknown;
	const df_array* comparable;
	const uint64_t* projections;
	float floor;
	bool exact;
	df_array* found; /* array of df_array of df_unknown_neighbour */
	df_faces_cancel_fn* cancel;
	void* cancel_ctx;
	uint32_t stopped;
} df_order_unknown_ctx;

static void offer_neighbour(df_unknown_neighbour* n, size_t to, float s)
{
	if (s > n->score || (s == n->score && to < n->nearest))
	{
		n->nearest = to;
		n->score = s;
	}
}

static void order_unknown_look(void* task_ctx, size_t begin, size_t end)
{
	df_order_unknown_ctx* ctx = (df_order_unknown_ctx*)task_ctx;
	const size_t nearby = 24u;
	const uint32_t* unk_p = (const uint32_t*)ctx->unknown->p;
	const size_t* comp_p = (const size_t*)ctx->comparable->p;

	for (size_t pass = begin; pass < end && sys_atomic_load_u32(&ctx->stopped) == 0; pass++)
	{
		df_array* matches = &ctx->found[pass];
		df_array_init(matches, sizeof(df_unknown_neighbour));
		if (df_array_reserve(matches, ctx->unknown->count) != DD_OK)
		{
			sys_atomic_store_u32(&ctx->stopped, 1u);
			return;
		}
		for (size_t i = 0; i < ctx->unknown->count; i++)
		{
			df_unknown_neighbour* n = (df_unknown_neighbour*)df_array_push(matches);
			n->nearest = SIZE_MAX;
			n->score = DF_NOT_COMPARED;
		}
		df_unknown_neighbour* matches_p = (df_unknown_neighbour*)matches->p;

		df_array order;
		df_array_init(&order, sizeof(size_t));
		if (df_array_copy(&order, ctx->comparable) != DD_OK)
		{
			sys_atomic_store_u32(&ctx->stopped, 1u);
			return;
		}
		if (!ctx->exact)
		{
			df_array rot_items;
			df_array_init(&rot_items, sizeof(df_rot_item));
			if (df_array_reserve(&rot_items, ctx->comparable->count) != DD_OK)
			{
				df_array_free(&order);
				sys_atomic_store_u32(&ctx->stopped, 1u);
				return;
			}
			const uint32_t shift = (uint32_t)pass * 16u;
			for (size_t i = 0; i < ctx->comparable->count; i++)
			{
				const size_t idx = comp_p[i];
				const uint64_t k = ctx->projections[idx];
				const uint64_t rot = shift == 0 ? k : ((k << shift) | (k >> (64u - shift)));
				df_rot_item* ri = (df_rot_item*)df_array_push(&rot_items);
				ri->rot = rot;
				ri->index = idx;
			}
			(void)df_array_sort(&rot_items, cmp_rot_item, NULL);
			size_t* ord_p = (size_t*)order.p;
			const df_rot_item* rp = (const df_rot_item*)rot_items.p;
			for (size_t i = 0; i < rot_items.count; i++)
			{
				ord_p[i] = rp[i].index;
			}
			df_array_free(&rot_items);
		}

		const size_t* ord_p = (const size_t*)order.p;
		for (size_t a = 0; a < order.count; a++)
		{
			if ((a & 255u) == 0 &&
			    (sys_atomic_load_u32(&ctx->stopped) != 0 || (ctx->cancel != NULL && ctx->cancel(ctx->cancel_ctx))))
			{
				sys_atomic_store_u32(&ctx->stopped, 1u);
				df_array_free(&order);
				return;
			}
			const size_t i = ord_p[a];
			const uint32_t f = unk_p[i];
			const uint32_t run = df_face_store_entry(ctx->store, f)->run;
			const size_t end_at = ctx->exact ? order.count
			                                 : (order.count < a + nearby + 1u ? order.count : a + nearby + 1u);
			const df_faces_hash hf = df_face_store_hash(ctx->store, f);
			for (size_t b = a + 1u; b < end_at; b++)
			{
				const size_t j = ord_p[b];
				const uint32_t fj = unk_p[j];
				if (df_face_store_entry(ctx->store, fj)->run == run)
				{
					continue;
				}
				const df_faces_hash hfj = df_face_store_hash(ctx->store, fj);
				const float score = df_faces_similarity_hash(&hf, &hfj);
				if (score < ctx->floor)
				{
					continue;
				}
				offer_neighbour(&matches_p[i], j, score);
				offer_neighbour(&matches_p[j], i, score);
			}
		}
		df_array_free(&order);
	}
}

typedef struct df_earlier_ctx
{
	const df_face_store* store;
	const df_array* taken; /* int64_t */
} df_earlier_ctx;

static int32_t compare_earlier_face(const df_earlier_ctx* ctx, uint32_t fa, uint32_t fb)
{
	const uint32_t ra = df_face_store_entry(ctx->store, fa)->run;
	const uint32_t rb = df_face_store_entry(ctx->store, fb)->run;
	if (ra != rb)
	{
		const int64_t* tp = (const int64_t*)ctx->taken->p;
		const int64_t da = ra < ctx->taken->count ? tp[ra] : 0;
		const int64_t db = rb < ctx->taken->count ? tp[rb] : 0;
		const bool va = df_date_is_valid(da);
		const bool vb = df_date_is_valid(db);
		if (va != vb)
		{
			return va ? -1 : 1;
		}
		if (da != db)
		{
			return da < db ? -1 : 1;
		}
		const dd_string pa = df_interned_text(df_face_store_run(ctx->store, ra)->path);
		const dd_string pb = df_interned_text(df_face_store_run(ctx->store, rb)->path);
		const int32_t fc = txt_icmp(sys_path_folder(pa), sys_path_folder(pb));
		if (fc != 0)
		{
			return fc < 0 ? -1 : 1;
		}
		const int32_t nc = txt_icmp(sys_path_file_name(pa), sys_path_file_name(pb));
		if (nc != 0)
		{
			return nc < 0 ? -1 : 1;
		}
	}
	if (fa != fb)
	{
		return fa < fb ? -1 : 1;
	}
	return 0;
}

static int32_t cmp_earlier_u32(void* ctx, const void* a, const void* b)
{
	return compare_earlier_face(ctx, *(const uint32_t*)a, *(const uint32_t*)b);
}

typedef struct df_run_sort_ctx
{
	const df_earlier_ctx* earlier;
	const uint32_t* sizes;
	const size_t* first;
	const uint32_t* unk;
} df_run_sort_ctx;

static int32_t cmp_run_root(void* ctx_p, const void* a, const void* b)
{
	const df_run_sort_ctx* ctx = (const df_run_sort_ctx*)ctx_p;
	const size_t ra = *(const size_t*)a;
	const size_t rb = *(const size_t*)b;
	if (ctx->sizes[ra] != ctx->sizes[rb])
	{
		return ctx->sizes[ra] > ctx->sizes[rb] ? -1 : 1;
	}
	return compare_earlier_face(ctx->earlier, ctx->unk[ctx->first[ra]], ctx->unk[ctx->first[rb]]);
}

static size_t dsu_root(size_t* parent, size_t i)
{
	while (parent[i] != i)
	{
		parent[i] = parent[parent[i]];
		i = parent[i];
	}
	return i;
}

static void order_unknown(const df_face_store* store, const df_array* unknown, const df_array* apart,
                          const df_array* taken, float floor, df_faces_cancel_fn* cancel, void* cancel_ctx,
                          df_faces_parallel_fn* parallel, void* parallel_ctx, df_array* out_faces, df_array* out_runs,
                          size_t* out_unclear_from)
{
	const size_t nearby = 24u;
	const size_t exact_limit = nearby * 4u;
	const uint32_t* unk_p = (const uint32_t*)unknown->p;

	df_array projections;
	df_array_init(&projections, sizeof(uint64_t));
	df_array comparable;
	df_array_init(&comparable, sizeof(size_t));
	if (df_array_reserve(&projections, unknown->count) != DD_OK)
	{
		df_array_free(&projections);
		df_array_free(&comparable);
		return;
	}
	for (size_t i = 0; i < unknown->count; i++)
	{
		(void)df_array_push(&projections);
	}
	uint64_t* proj_p = (uint64_t*)projections.p;

	for (size_t i = 0; i < unknown->count; i++)
	{
		if ((i & 255u) == 0 && cancel != NULL && cancel(cancel_ctx))
		{
			df_array_free(&projections);
			df_array_free(&comparable);
			return;
		}
		const df_face_entry* entry = df_face_store_entry(store, unk_p[i]);
		if (!entry->has_hash || !df_face_entry_is_good(entry) || binary_search_u32(apart, unk_p[i]))
		{
			continue;
		}
		size_t* cp = (size_t*)df_array_push(&comparable);
		if (cp == NULL)
		{
			df_array_free(&projections);
			df_array_free(&comparable);
			return;
		}
		*cp = i;
		const int8_t* values = df_face_store_values(store, unk_p[i]);
		uint64_t key = 0;
		for (size_t bit = 0; bit < 64u; bit++)
		{
			if (values[bit] > values[bit + 64u])
			{
				key |= (UINT64_C(1) << bit);
			}
		}
		proj_p[i] = key;
	}

	const bool exact = comparable.count <= exact_limit;
	const size_t found_count = exact ? 1u : 4u;
	df_array found_arr[4];
	memset(found_arr, 0, sizeof found_arr);

	df_order_unknown_ctx lctx;
	memset(&lctx, 0, sizeof lctx);
	lctx.store = store;
	lctx.unknown = unknown;
	lctx.comparable = &comparable;
	lctx.projections = proj_p;
	lctx.floor = floor;
	lctx.exact = exact;
	lctx.found = found_arr;
	lctx.cancel = cancel;
	lctx.cancel_ctx = cancel_ctx;

	if (parallel != NULL)
	{
		parallel(parallel_ctx, found_count, order_unknown_look, &lctx);
	}
	else
	{
		order_unknown_look(&lctx, 0, found_count);
	}

	if (sys_atomic_load_u32(&lctx.stopped) != 0 || (cancel != NULL && cancel(cancel_ctx)))
	{
		for (size_t i = 0; i < found_count; i++)
		{
			df_array_free(&found_arr[i]);
		}
		df_array_free(&projections);
		df_array_free(&comparable);
		return;
	}

	df_unknown_neighbour* matches_p = (df_unknown_neighbour*)found_arr[0].p;
	const size_t* comp_p = (const size_t*)comparable.p;
	for (size_t pass = 1u; pass < found_count; pass++)
	{
		const df_unknown_neighbour* other_p = (const df_unknown_neighbour*)found_arr[pass].p;
		for (size_t ci = 0; ci < comparable.count; ci++)
		{
			const size_t i = comp_p[ci];
			if (other_p[i].nearest != SIZE_MAX)
			{
				offer_neighbour(&matches_p[i], other_p[i].nearest, other_p[i].score);
			}
		}
		df_array_free(&found_arr[pass]);
	}

	df_array parent_arr;
	df_array_init(&parent_arr, sizeof(size_t));
	(void)df_array_reserve(&parent_arr, unknown->count);
	for (size_t i = 0; i < unknown->count; i++)
	{
		size_t* p = (size_t*)df_array_push(&parent_arr);
		*p = i;
	}
	size_t* parent = (size_t*)parent_arr.p;
	for (size_t ci = 0; ci < comparable.count; ci++)
	{
		const size_t i = comp_p[ci];
		if (matches_p[i].nearest == SIZE_MAX)
		{
			continue;
		}
		const size_t a = dsu_root(parent, i);
		const size_t b = dsu_root(parent, matches_p[i].nearest);
		const size_t lo = a < b ? a : b;
		const size_t hi = a > b ? a : b;
		parent[hi] = lo;
	}
	df_array_free(&found_arr[0]);
	df_array_free(&projections);
	df_array_free(&comparable);

	if (cancel != NULL && cancel(cancel_ctx))
	{
		df_array_free(&parent_arr);
		return;
	}

	df_earlier_ctx ectx = {store, taken};
	df_array size_arr;
	df_array_init(&size_arr, sizeof(uint32_t));
	df_array first_arr;
	df_array_init(&first_arr, sizeof(size_t));
	(void)df_array_reserve(&size_arr, unknown->count);
	(void)df_array_reserve(&first_arr, unknown->count);
	for (size_t i = 0; i < unknown->count; i++)
	{
		(void)df_array_push(&size_arr);
		size_t* fp = (size_t*)df_array_push(&first_arr);
		*fp = SIZE_MAX;
	}
	uint32_t* size_p = (uint32_t*)size_arr.p;
	size_t* first_p = (size_t*)first_arr.p;
	for (size_t i = 0; i < unknown->count; i++)
	{
		const size_t r = dsu_root(parent, i);
		size_p[r]++;
		if (first_p[r] == SIZE_MAX || compare_earlier_face(&ectx, unk_p[i], unk_p[first_p[r]]) < 0)
		{
			first_p[r] = i;
		}
	}

	df_array runs;
	df_array_init(&runs, sizeof(size_t));
	df_array clear;
	df_array_init(&clear, sizeof(uint32_t));
	df_array unclear;
	df_array_init(&unclear, sizeof(uint32_t));
	df_array unlike;
	df_array_init(&unlike, sizeof(uint32_t));

	for (size_t i = 0; i < unknown->count; i++)
	{
		if (dsu_root(parent, i) != i)
		{
			continue;
		}
		if (size_p[i] > 1u)
		{
			size_t* rp = (size_t*)df_array_push(&runs);
			*rp = i;
			continue;
		}
		const uint32_t f = unk_p[i];
		const df_face_entry* e = df_face_store_entry(store, f);
		if (binary_search_u32(apart, f))
		{
			*(uint32_t*)df_array_push(&unlike) = f;
		}
		else if (e->has_hash && df_face_entry_is_good(e))
		{
			*(uint32_t*)df_array_push(&clear) = f;
		}
		else
		{
			*(uint32_t*)df_array_push(&unclear) = f;
		}
	}

	df_run_sort_ctx rctx = {&ectx, size_p, first_p, unk_p};
	(void)df_array_sort(&runs, cmp_run_root, &rctx);

	(void)df_array_reserve(out_faces, unknown->count);
	for (size_t i = 0; i < unknown->count; i++)
	{
		(void)df_array_push(out_faces);
	}
	uint32_t* out_p = (uint32_t*)out_faces->p;

	df_array next_arr;
	df_array_init(&next_arr, sizeof(size_t));
	(void)df_array_reserve(&next_arr, unknown->count);
	for (size_t i = 0; i < unknown->count; i++)
	{
		(void)df_array_push(&next_arr);
	}
	size_t* next_p = (size_t*)next_arr.p;
	size_t at = 0;
	for (size_t i = 0; i < runs.count; i++)
	{
		const size_t r = *(const size_t*)df_array_at(&runs, i);
		*(uint32_t*)df_array_push(out_runs) = size_p[r];
		next_p[r] = at;
		at += size_p[r];
	}
	for (size_t i = 0; i < unknown->count; i++)
	{
		const size_t r = dsu_root(parent, i);
		if (size_p[r] > 1u)
		{
			out_p[next_p[r]++] = unk_p[i];
		}
	}

	size_t run_offset = 0;
	for (size_t i = 0; i < out_runs->count; i++)
	{
		const uint32_t len = *(const uint32_t*)df_array_at(out_runs, i);
		df_array slice_arr = {.p = (uint8_t*)(out_p + run_offset),
		                      .count = len,
		                      .capacity = len,
		                      .stride = sizeof(uint32_t),
		                      .alloc = NULL,
		                      .generation = 0};
		(void)df_array_sort(&slice_arr, cmp_earlier_u32, &ectx);
		run_offset += len;
	}

	(void)df_array_sort(&clear, cmp_earlier_u32, &ectx);
	for (size_t i = 0; i < clear.count; i++)
	{
		out_p[at++] = *(const uint32_t*)df_array_at(&clear, i);
	}
	*out_unclear_from = at;
	(void)df_array_sort(&unclear, cmp_earlier_u32, &ectx);
	for (size_t i = 0; i < unclear.count; i++)
	{
		out_p[at++] = *(const uint32_t*)df_array_at(&unclear, i);
	}
	(void)df_array_sort(&unlike, cmp_earlier_u32, &ectx);
	for (size_t i = 0; i < unlike.count; i++)
	{
		out_p[at++] = *(const uint32_t*)df_array_at(&unlike, i);
	}

	df_array_free(&next_arr);
	df_array_free(&runs);
	df_array_free(&clear);
	df_array_free(&unclear);
	df_array_free(&unlike);
	df_array_free(&size_arr);
	df_array_free(&first_arr);
	df_array_free(&parent_arr);
}

/* ---- Overview creation --------------------------------------------------------------------------------------- */

typedef struct df_offer
{
	uint32_t person;
	float score;
	float against;
} df_offer;

static int32_t cmp_offer_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_offer* oa = (const df_offer*)a;
	const df_offer* ob = (const df_offer*)b;
	if (oa->score != ob->score)
	{
		return oa->score > ob->score ? -1 : 1;
	}
	return 0;
}

static int32_t cmp_member_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_person_member* ma = (const df_person_member*)a;
	const df_person_member* mb = (const df_person_member*)b;
	if (ma->score != mb->score)
	{
		return ma->score > mb->score ? -1 : 1;
	}
	if (ma->face != mb->face)
	{
		return ma->face < mb->face ? -1 : 1;
	}
	return 0;
}

static int32_t cmp_face_person_order(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_face_person* pa = (const df_face_person*)a;
	const df_face_person* pb = (const df_face_person*)b;
	if (pa->confirmed_pictures != pb->confirmed_pictures)
	{
		return pa->confirmed_pictures > pb->confirmed_pictures ? -1 : 1;
	}
	if (pa->pictures != pb->pictures)
	{
		return pa->pictures > pb->pictures ? -1 : 1;
	}
	const int32_t c = txt_icmp(pa->name, pb->name);
	return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

static int32_t cmp_dd_string_exact(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string sa = *(const dd_string*)a;
	const dd_string sb = *(const dd_string*)b;
	const size_t min_len = sa.len < sb.len ? sa.len : sb.len;
	if (min_len > 0)
	{
		const int r = memcmp(sa.p, sb.p, min_len);
		if (r != 0)
		{
			return r < 0 ? -1 : 1;
		}
	}
	if (sa.len != sb.len)
	{
		return sa.len < sb.len ? -1 : 1;
	}
	return 0;
}

typedef struct df_score_ctx
{
	const df_face_store* store;
	const df_overview* o;
	const df_array* profiles;    /* df_profile */
	const df_array* unlike;      /* df_face_exemplar */
	const df_array* never_offer; /* df_u32_vec */
	const df_hash* never_by_face;
	const df_array* occupied; /* df_u32_vec */
	const df_hash* occupied_by_run;
	const df_faces_tuning* t;
	df_array* near; /* array of df_array of df_offer */
	uint8_t* like_not_a_face;
	df_faces_cancel_fn* cancel;
	void* cancel_ctx;
	uint32_t stopped;
} df_score_ctx;

typedef struct df_profile_item
{
	uint32_t person;
	df_array positive; /* df_face_exemplar */
	df_array negative; /* df_face_exemplar */
} df_profile_item;

typedef struct df_u32_vec
{
	uint32_t key;
	df_array values; /* uint32_t */
} df_u32_vec;

static const df_array* find_u32_vec(const df_array* vecs, const df_hash* by_key, uint32_t key)
{
	uint64_t idx = 0;
	if (!df_hash_get(by_key, (uint64_t)key + 1u, &idx))
	{
		return NULL;
	}
	return &((const df_u32_vec*)df_array_at(vecs, (size_t)idx))->values;
}

static df_array* ensure_u32_vec(df_array* vecs, df_hash* by_key, uint32_t key)
{
	uint64_t idx = 0;
	if (df_hash_get(by_key, (uint64_t)key + 1u, &idx))
	{
		return &((df_u32_vec*)df_array_at(vecs, (size_t)idx))->values;
	}
	const size_t new_idx = vecs->count;
	df_u32_vec* v = (df_u32_vec*)df_array_push(vecs);
	if (v == NULL)
	{
		return NULL;
	}
	v->key = key;
	df_array_init(&v->values, sizeof(uint32_t));
	(void)df_hash_put(by_key, (uint64_t)key + 1u, (uint64_t)new_idx);
	return &v->values;
}

static bool has_u32_unsorted(const df_array* arr, uint32_t val)
{
	const uint32_t* p = (const uint32_t*)arr->p;
	for (size_t i = 0; i < arr->count; i++)
	{
		if (p[i] == val)
		{
			return true;
		}
	}
	return false;
}

static void score_unknown_task(void* task_ctx, size_t begin, size_t end)
{
	df_score_ctx* ctx = (df_score_ctx*)task_ctx;
	const uint32_t* unk_p = (const uint32_t*)ctx->o->unknown.p;
	for (size_t u = begin; u < end && sys_atomic_load_u32(&ctx->stopped) == 0; u++)
	{
		if (((u - begin) & 63u) == 0 && ctx->cancel != NULL && ctx->cancel(ctx->cancel_ctx))
		{
			sys_atomic_store_u32(&ctx->stopped, 1u);
			break;
		}
		const uint32_t f = unk_p[u];
		const df_face_entry* e = df_face_store_entry(ctx->store, f);
		if (!e->has_hash)
		{
			continue;
		}
		const df_faces_hash query = df_face_store_hash(ctx->store, f);
		if (ctx->unlike->count > 0)
		{
			ctx->like_not_a_face[u] = best_match(query, f, ctx->unlike) >= ctx->t->same_face ? 1u : 0u;
		}
		const df_array* denied = find_u32_vec(ctx->never_offer, ctx->never_by_face, f);
		const df_array* busy = find_u32_vec(ctx->occupied, ctx->occupied_by_run, e->run);
		df_array* offers = &ctx->near[u];
		for (size_t pi = 0; pi < ctx->profiles->count; pi++)
		{
			const df_profile_item* pr = (const df_profile_item*)df_array_at(ctx->profiles, pi);
			if ((denied != NULL && has_u32_unsorted(denied, pr->person)) ||
			    (busy != NULL && has_u32_unsorted(busy, pr->person)))
			{
				continue;
			}
			const float s = best_match(query, f, &pr->positive);
			if (s >= ctx->t->confident - ctx->t->margin)
			{
				df_offer* of = (df_offer*)df_array_push(offers);
				if (of != NULL)
				{
					of->person = pr->person;
					of->score = s;
					of->against = best_match(query, f, &pr->negative);
				}
			}
		}
		(void)df_array_sort(offers, cmp_offer_desc, NULL);
	}
}

static void add_contradicted_name(df_overview* o, dd_string path, dd_string name)
{
	const dd_string ipath = df_intern(path);
	const dd_string iname = df_intern(name);
	const uint64_t pk = df_item_key(ipath);
	uint64_t idx64 = 0;
	df_contradicted_entry* ce = NULL;
	if (df_hash_get(&o->contradicted_by_path, pk, &idx64))
	{
		ce = (df_contradicted_entry*)df_array_at(&o->contradicted, (size_t)idx64);
	}
	else
	{
		const size_t idx = o->contradicted.count;
		ce = (df_contradicted_entry*)df_array_push(&o->contradicted);
		if (ce == NULL)
		{
			return;
		}
		ce->path = ipath;
		df_array_init(&ce->names, sizeof(dd_string));
		(void)df_hash_put(&o->contradicted_by_path, pk, (uint64_t)idx);
	}
	if (contains_name(&ce->names, iname))
	{
		return;
	}
	dd_string* np = (dd_string*)df_array_push(&ce->names);
	if (np != NULL)
	{
		*np = iname;
	}

	const uint64_t nk = df_hash_string_nocase(iname);
	uint64_t aidx64 = 0;
	if (df_hash_get(&o->count_adjustments_by_name, nk, &aidx64))
	{
		df_count_adjustment* ca = (df_count_adjustment*)df_array_at(&o->count_adjustments, (size_t)aidx64);
		ca->delta--;
	}
	else
	{
		const size_t idx = o->count_adjustments.count;
		df_count_adjustment* ca = (df_count_adjustment*)df_array_push(&o->count_adjustments);
		if (ca != NULL)
		{
			ca->name = iname;
			ca->delta = -1;
			(void)df_hash_put(&o->count_adjustments_by_name, nk, (uint64_t)idx);
		}
	}
}

static bool mark_overrides_file_name(const df_overview* o, const df_hash* by_name, const df_hash* by_id,
                                     const df_face_mark* mark, dd_string raw_name)
{
	if (mark == NULL)
	{
		return false;
	}
	if (mark->visibility != DF_FACE_VISIBILITY_VISIBLE)
	{
		return true;
	}
	const dd_string canonical = df_roster_canonical_name(o->roster, raw_name);
	uint64_t p_idx64 = 0;
	if (df_hash_get(by_name, df_hash_string_nocase(canonical), &p_idx64))
	{
		const df_face_person* fp = (const df_face_person*)df_array_at(&o->people, (size_t)p_idx64);
		if (binary_search_u32(&mark->rejected, fp->id))
		{
			return true;
		}
	}
	if (mark->person != 0)
	{
		uint64_t assigned_idx64 = 0;
		if (!df_hash_get(by_id, (uint64_t)mark->person + 1u, &assigned_idx64))
		{
			return true;
		}
		const df_face_person* assigned = (const df_face_person*)df_array_at(&o->people, (size_t)assigned_idx64);
		if (txt_icmp(assigned->name, canonical) != 0)
		{
			return true;
		}
	}
	return false;
}

static int32_t cmp_membership_face(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_face_membership* ma = (const df_face_membership*)a;
	const df_face_membership* mb = (const df_face_membership*)b;
	if (ma->face != mb->face)
	{
		return ma->face < mb->face ? -1 : 1;
	}
	if (ma->person != mb->person)
	{
		return ma->person < mb->person ? -1 : 1;
	}
	return (int32_t)mb->confirmed - (int32_t)ma->confirmed;
}

/* Gives back the room a published array grew into. Keeps the array as it is when memory is refused. */
static void fit_array(df_array* a)
{
	if (a->count == 0 || a->count == a->capacity)
	{
		return;
	}
	df_array fitted;
	df_array_init(&fitted, a->stride);
	fitted.alloc = a->alloc;
	if (df_array_reserve(&fitted, a->count) != DD_OK || df_array_append(&fitted, df_array_bytes(a)) != DD_OK)
	{
		df_array_free(&fitted);
		return;
	}
	df_array_free(a);
	*a = fitted;
}

typedef struct df_spelling_count
{
	dd_string name;
	int32_t count;
} df_spelling_count;

df_overview* df_overview_create_for_test(void)
{
	df_overview* o = (df_overview*)(void*)df_shared_alloc(sizeof(df_overview), DF_SHARED_FACE_OVERVIEW,
	                                                      overview_release_fn);
	if (o == NULL)
	{
		return NULL;
	}
	df_array_init(&o->people, sizeof(df_face_person));
	df_array_init(&o->unknown, sizeof(uint32_t));
	df_array_init(&o->hidden, sizeof(uint32_t));
	df_array_init(&o->not_faces, sizeof(uint32_t));
	df_array_init(&o->unknown_by_similarity, sizeof(uint32_t));
	df_array_init(&o->unknown_runs, sizeof(uint32_t));
	df_array_init(&o->probably_not_faces, sizeof(uint32_t));
	df_array_init(&o->members, sizeof(df_face_membership));
	df_array_init(&o->ruled_out, sizeof(df_face_ruled_out));
	df_hash_init(&o->ruled_out_by_face);
	df_array_init(&o->picture_people, sizeof(df_picture_people_entry));
	df_array_init(&o->people_in_pictures, sizeof(df_picture_person));
	df_array_init(&o->contradicted, sizeof(df_contradicted_entry));
	df_hash_init(&o->contradicted_by_path);
	df_array_init(&o->count_adjustments, sizeof(df_count_adjustment));
	df_hash_init(&o->count_adjustments_by_name);
	return o;
}

const df_overview* df_faces_make_overview(const struct df_face_store* store, df_faces_regions_fn* regions,
                                          void* regions_ctx, df_face_book* book, df_faces_cancel_fn* cancel,
                                          void* cancel_ctx, const df_faces_tuning* t, df_faces_parallel_fn* parallel,
                                          void* parallel_ctx)
{
	if (store == NULL || (cancel != NULL && cancel(cancel_ctx)))
	{
		return NULL;
	}
	if (t == NULL)
	{
		t = df_faces_defaults();
	}

	df_overview* o = (df_overview*)(void*)df_shared_alloc(sizeof(df_overview), DF_SHARED_FACE_OVERVIEW,
	                                                      overview_release_fn);
	if (o == NULL)
	{
		return NULL;
	}
	o->store = df_face_store_retain(store);
	o->generation = df_face_store_generation(store);
	o->book_generation = df_face_book_generation(book);
	o->roster = df_face_book_people(book);

	df_array_init(&o->people, sizeof(df_face_person));
	df_array_init(&o->unknown, sizeof(uint32_t));
	df_array_init(&o->hidden, sizeof(uint32_t));
	df_array_init(&o->not_faces, sizeof(uint32_t));
	df_array_init(&o->unknown_by_similarity, sizeof(uint32_t));
	df_array_init(&o->unknown_runs, sizeof(uint32_t));
	df_array_init(&o->probably_not_faces, sizeof(uint32_t));
	df_array_init(&o->members, sizeof(df_face_membership));
	df_array_init(&o->ruled_out, sizeof(df_face_ruled_out));
	df_hash_init(&o->ruled_out_by_face);
	df_array_init(&o->picture_people, sizeof(df_picture_people_entry));
	df_array_init(&o->people_in_pictures, sizeof(df_picture_person));
	df_array_init(&o->contradicted, sizeof(df_contradicted_entry));
	df_hash_init(&o->contradicted_by_path);
	df_array_init(&o->count_adjustments, sizeof(df_count_adjustment));
	df_hash_init(&o->count_adjustments_by_name);
	const dd_allocator* alloc = o->shared.alloc;
	o->people.alloc = alloc;
	o->unknown.alloc = alloc;
	o->unknown_by_similarity.alloc = alloc;
	o->unknown_runs.alloc = alloc;
	o->members.alloc = alloc;
	o->ruled_out.alloc = alloc;
	o->ruled_out_by_face.alloc = alloc;
	o->picture_people.alloc = alloc;
	o->people_in_pictures.alloc = alloc;

	df_array marks;
	df_array_init(&marks, sizeof(df_picture_marks));
	df_hash marks_by_path;
	df_hash_init(&marks_by_path);
	df_array signatures;
	df_array_init(&signatures, sizeof(df_signature_mark_entry));
	(void)df_face_book_all_marks(book, &marks);
	for (size_t i = 0; i < marks.count; i++)
	{
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&marks, i);
		(void)df_hash_put(&marks_by_path, df_item_key(pm->path), (uint64_t)i);
	}
	(void)df_face_book_all_signatures(book, &signatures);

	const uint32_t runs = df_face_store_run_count(store);
	const uint32_t model = df_faces_model_id();

	df_hash by_name;
	df_hash_init(&by_name);
	df_hash by_id;
	df_hash_init(&by_id);
	df_array spellings; /* df_array of df_spelling_count */
	df_array_init(&spellings, sizeof(df_array));

	for (size_t i = 0; i < o->roster->people.count; i++)
	{
		const df_kept_person* kp = (const df_kept_person*)df_array_at(&o->roster->people, i);
		if (kp->name.len == 0)
		{
			continue;
		}
		const uint64_t nk = df_hash_string_nocase(kp->name);
		uint64_t pidx64 = 0;
		if (!df_hash_get(&by_name, nk, &pidx64))
		{
			pidx64 = (uint64_t)o->people.count;
			df_face_person* fp = (df_face_person*)df_array_push(&o->people);
			face_person_init(fp);
			fp->id = kp->id;
			fp->name = kp->name;
			df_array* sp = (df_array*)df_array_push(&spellings);
			df_array_init(sp, sizeof(df_spelling_count));
			(void)df_hash_put(&by_name, nk, pidx64);
		}
		(void)df_hash_put(&by_id, (uint64_t)kp->id + 1u, pidx64);
	}

	df_array years;
	df_array_init(&years, sizeof(int32_t));
	df_array taken_on;
	df_array_init(&taken_on, sizeof(int64_t));
	df_array file_names;
	df_array_init(&file_names, sizeof(dd_string));
	(void)df_array_reserve(&years, runs);
	(void)df_array_reserve(&taken_on, runs);
	(void)df_array_reserve(&file_names, runs);
	for (uint32_t r = 0; r < runs; r++)
	{
		(void)df_array_push(&years);
		(void)df_array_push(&taken_on);
		(void)df_array_push(&file_names);
	}
	int32_t* years_p = (int32_t*)years.p;
	int64_t* taken_p = (int64_t*)taken_on.p;
	dd_string* fnames_p = (dd_string*)file_names.p;

	df_array negatives;
	df_array_init(&negatives, sizeof(df_array));
	df_array positives;
	df_array_init(&positives, sizeof(df_array));
	for (size_t i = 0; i < o->people.count; i++)
	{
		df_array_init((df_array*)df_array_push(&negatives), sizeof(df_face_exemplar));
		df_array_init((df_array*)df_array_push(&positives), sizeof(df_face_exemplar));
	}

	df_array unlike;
	df_array_init(&unlike, sizeof(df_face_exemplar));
	df_array never_offer;
	df_array_init(&never_offer, sizeof(df_u32_vec));
	df_hash never_by_face;
	df_hash_init(&never_by_face);
	df_array represented; /* df_face_signature, sorted or linear? Let's use df_array sorted/binary search */
	df_array_init(&represented, sizeof(df_face_signature));
	df_array occupied;
	df_array_init(&occupied, sizeof(df_u32_vec));
	df_hash occupied_by_run;
	df_hash_init(&occupied_by_run);
	df_array named_offers_face;
	df_array_init(&named_offers_face, sizeof(uint32_t));
	df_array named_offers_person;
	df_array_init(&named_offers_person, sizeof(uint32_t));
	df_hash visited_marked_paths;
	df_hash_init(&visited_marked_paths);

	bool cancelled = false;
	for (uint32_t r = 0; r < runs; r++)
	{
		if ((r & 255u) == 0 && cancel != NULL && cancel(cancel_ctx))
		{
			cancelled = true;
			break;
		}
		const df_picture_run* run = df_face_store_run(store, r);
		if (!df_picture_run_is_current(run) || run->model != model || run->count == 0)
		{
			continue;
		}
		df_picture_evidence info;
		df_picture_evidence_init(&info);
		regions(regions_ctx, df_interned_text(run->path), &info);
		years_p[r] = info.year;
		taken_p[r] = info.taken;
		fnames_p[r] = info.names;

		df_array found;
		df_array_init(&found, sizeof(df_faces_found_face));
		df_array boxes;
		df_array_init(&boxes, sizeof(df_rectd));
		(void)df_array_reserve(&found, run->count);
		(void)df_array_reserve(&boxes, run->count);
		for (uint32_t i = 0; i < run->count; i++)
		{
			df_faces_found_face* ff = (df_faces_found_face*)df_array_push(&found);
			df_faces_found_face_init(ff);
			const df_rectd b = df_face_entry_bounds(df_face_store_entry(store, run->first + i));
			ff->box = b;
			*(df_rectd*)df_array_push(&boxes) = b;
		}

		df_array matched;
		df_array_init(&matched, sizeof(int32_t));
		(void)df_faces_match_regions((df_faces_named_region_view){(const df_faces_named_region*)info.regions.p,
		                                                          info.regions.count},
		                             (df_faces_found_face_view){(const df_faces_found_face*)found.p, found.count},
		                             &matched);

		df_array name_of;
		df_array_init(&name_of, sizeof(dd_string));
		for (uint32_t i = 0; i < run->count; i++)
		{
			*(dd_string*)df_array_push(&name_of) = df_string_empty();
		}
		dd_string* name_of_p = (dd_string*)name_of.p;

		df_array retained;
		df_array_init(&retained, sizeof(dd_string));
		df_array overridden;
		df_array_init(&overridden, sizeof(dd_string));

		uint64_t pic_idx64 = 0;
		const df_picture_marks* picture = NULL;
		if (df_hash_get(&marks_by_path, df_item_key(df_interned_text(run->path)), &pic_idx64))
		{
			picture = (const df_picture_marks*)df_array_at(&marks, (size_t)pic_idx64);
			(void)df_hash_put(&visited_marked_paths, df_item_key(df_interned_text(run->path)), 1u);
		}

		const int32_t* matched_p = (const int32_t*)matched.p;
		for (size_t k = 0; k < matched.count; k++)
		{
			const df_faces_named_region* reg = (const df_faces_named_region*)df_array_at(&info.regions, k);
			if (reg->name.len == 0)
			{
				continue;
			}
			if (matched_p[k] >= 0)
			{
				name_of_p[matched_p[k]] = reg->name;
			}
			else
			{
				const df_face_mark* mark = (picture != NULL && df_faces_named_region_has_area(reg))
				                               ? df_faces_find_mark((df_face_mark_view){(const df_face_mark*)
				                                                                            picture->marks.p,
				                                                                        picture->marks.count},
				                                                    reg->area, 0)
				                               : NULL;
				if (mark_overrides_file_name(o, &by_name, &by_id, mark, reg->name))
				{
					*(dd_string*)df_array_push(&overridden) = reg->name;
				}
				else
				{
					*(dd_string*)df_array_push(&retained) = reg->name;
				}
			}
		}

		df_array mark_of;
		df_array_init(&mark_of, sizeof(const df_face_mark*));
		for (uint32_t i = 0; i < run->count; i++)
		{
			*(const df_face_mark**)df_array_push(&mark_of) = NULL;
		}
		const df_face_mark** mark_of_p = (const df_face_mark**)mark_of.p;
		if (picture != NULL)
		{
			df_array matched_marks;
			df_array_init(&matched_marks, sizeof(int32_t));
			(void)df_faces_match_marks((df_face_mark_view){(const df_face_mark*)picture->marks.p, picture->marks.count},
			                           (df_rectd_view){(const df_rectd*)boxes.p, boxes.count}, &matched_marks);
			const int32_t* mm_p = (const int32_t*)matched_marks.p;
			for (size_t k = 0; k < matched_marks.count; k++)
			{
				if (mm_p[k] >= 0)
				{
					mark_of_p[mm_p[k]] = (const df_face_mark*)df_array_at(&picture->marks, k);
				}
			}
			df_array_free(&matched_marks);
		}

		for (uint32_t i = 0; i < run->count; i++)
		{
			const uint32_t f = run->first + i;
			const df_face_entry* entry = df_face_store_entry(store, f);
			const df_face_mark* mark = mark_of_p[i];
			const bool has_hash = entry->has_hash;
			df_face_signature signature;
			memset(&signature, 0, sizeof signature);
			if (has_hash)
			{
				signature = df_face_store_signature(store, f);
			}
			if (mark != NULL && mark->has_signature &&
			    (!has_hash || !df_face_signature_eq(&mark->signature, &signature)))
			{
				mark = NULL;
			}
			bool train = has_hash;
			if (has_hash)
			{
				const df_signature_mark_entry* sig_p = (const df_signature_mark_entry*)signatures.p;
				size_t lo = 0;
				size_t hi = signatures.count;
				while (lo < hi)
				{
					const size_t mid = lo + (hi - lo) / 2u;
					if (df_face_signature_cmp(&sig_p[mid].key, &signature) < 0)
					{
						lo = mid + 1u;
					}
					else
					{
						hi = mid;
					}
				}
				if (lo < signatures.count && df_face_signature_eq(&sig_p[lo].key, &signature) && sig_p[lo].has_mark)
				{
					mark = &sig_p[lo].mark;
					bool seen_sig = false;
					for (size_t ri = 0; ri < represented.count; ri++)
					{
						if (df_face_signature_eq((const df_face_signature*)df_array_at(&represented, ri), &signature))
						{
							seen_sig = true;
							break;
						}
					}
					if (!seen_sig)
					{
						*(df_face_signature*)df_array_push(&represented) = signature;
						train = true;
					}
					else
					{
						train = false;
					}
				}
			}

			const dd_string name = name_of_p[i];
			const df_face_visibility vis = mark != NULL ? mark->visibility
			                                            : (df_face_entry_is_hidden(entry) ? DF_FACE_VISIBILITY_HIDDEN
			                                                                              : DF_FACE_VISIBILITY_VISIBLE);
			const bool is_hidden = (vis != DF_FACE_VISIBILITY_VISIBLE);
			bool has_placed = false;
			uint32_t placed = 0;
			df_member_kind kind = DF_MEMBER_CONFIRMED;

			if (mark != NULL)
			{
				uint64_t p_idx64 = 0;
				if (mark->person != 0 && df_hash_get(&by_id, (uint64_t)mark->person + 1u, &p_idx64))
				{
					has_placed = true;
					placed = (uint32_t)p_idx64;
				}
				if (mark->rejected.count > 0)
				{
					const size_t ro_idx = o->ruled_out.count;
					df_face_ruled_out* ro = (df_face_ruled_out*)df_array_push(&o->ruled_out);
					ro->face = f;
					df_array_init(&ro->person_ids, sizeof(uint32_t));
					ro->person_ids.alloc = o->shared.alloc;
					(void)df_array_copy(&ro->person_ids, &mark->rejected);
					(void)df_hash_put(&o->ruled_out_by_face, (uint64_t)f + 1u, (uint64_t)ro_idx);
				}
				for (size_t ri = 0; ri < mark->rejected.count; ri++)
				{
					const uint32_t rid = *(const uint32_t*)df_array_at(&mark->rejected, ri);
					uint64_t r_idx64 = 0;
					if (df_hash_get(&by_id, (uint64_t)rid + 1u, &r_idx64))
					{
						const uint32_t rp = (uint32_t)r_idx64;
						df_array* no = ensure_u32_vec(&never_offer, &never_by_face, f);
						*(uint32_t*)df_array_push(no) = rp;
						if (train && !is_hidden)
						{
							df_array* neg = (df_array*)df_array_at(&negatives, rp);
							df_face_exemplar* ex = (df_face_exemplar*)df_array_push(neg);
							ex->face = f;
							ex->hash = signature.hash;
							ex->quality = entry_quality(entry);
						}
					}
				}
			}

			if (name.len > 0)
			{
				const dd_string canonical = df_roster_canonical_name(o->roster, name);
				uint64_t p_idx64 = 0;
				bool rejected = false;
				if (mark != NULL && df_hash_get(&by_name, df_hash_string_nocase(canonical), &p_idx64))
				{
					const df_face_person* fp = (const df_face_person*)df_array_at(&o->people, (size_t)p_idx64);
					rejected = binary_search_u32(&mark->rejected, fp->id);
				}
				const df_face_person* placed_p = has_placed ? (const df_face_person*)df_array_at(&o->people, placed)
				                                            : NULL;
				if (is_hidden || rejected || (has_placed && txt_icmp(placed_p->name, canonical) != 0))
				{
					*(dd_string*)df_array_push(&overridden) = name;
				}
				else
				{
					*(dd_string*)df_array_push(&retained) = name;
					if (!has_placed)
					{
						uint64_t np_idx64 = 0;
						if (!df_hash_get(&by_name, df_hash_string_nocase(canonical), &np_idx64))
						{
							np_idx64 = (uint64_t)o->people.count;
							df_face_person* fp = (df_face_person*)df_array_push(&o->people);
							face_person_init(fp);
							fp->id = 0;
							fp->name = df_intern(canonical);
							df_array_init((df_array*)df_array_push(&spellings), sizeof(df_spelling_count));
							df_array_init((df_array*)df_array_push(&negatives), sizeof(df_face_exemplar));
							df_array_init((df_array*)df_array_push(&positives), sizeof(df_face_exemplar));
							(void)df_hash_put(&by_name, df_hash_string_nocase(fp->name), np_idx64);
						}
						placed = (uint32_t)np_idx64;
						has_placed = true;
						kind = DF_MEMBER_NAMED;
					}
				}
			}

			if (is_hidden)
			{
				*(uint32_t*)df_array_push(&o->hidden) = f;
				if (vis == DF_FACE_VISIBILITY_NOT_A_FACE)
				{
					*(uint32_t*)df_array_push(&o->not_faces) = f;
					if (train)
					{
						df_face_exemplar* ex = (df_face_exemplar*)df_array_push(&unlike);
						ex->face = f;
						ex->hash = signature.hash;
						ex->quality = entry_quality(entry);
					}
				}
			}
			else if (has_placed)
			{
				df_face_person* fp = (df_face_person*)df_array_at(&o->people, placed);
				df_person_member* pm = (df_person_member*)df_array_push(&fp->confirmed);
				pm->face = f;
				pm->score = DF_NOT_COMPARED;
				pm->kind = kind;
				if (train)
				{
					df_array* pos = (df_array*)df_array_at(&positives, placed);
					df_face_exemplar* ex = (df_face_exemplar*)df_array_push(pos);
					ex->face = f;
					ex->hash = signature.hash;
					ex->quality = entry_quality(entry);
				}
				df_array* occ = ensure_u32_vec(&occupied, &occupied_by_run, r);
				*(uint32_t*)df_array_push(occ) = placed;
			}
			else
			{
				*(uint32_t*)df_array_push(&o->unknown) = f;
			}
		}

		bool has_region_area = false;
		for (size_t k = 0; k < info.regions.count; k++)
		{
			if (df_faces_named_region_has_area((const df_faces_named_region*)df_array_at(&info.regions, k)))
			{
				has_region_area = true;
				break;
			}
		}
		if (run->count == 1u && o->unknown.count > 0 && *(const uint32_t*)df_array_last(&o->unknown) == run->first &&
		    !has_region_area && info.names.len > 0)
		{
			const size_t part_count = txt_str_split_count(info.names, true, NULL);
			if (part_count > 0)
			{
				df_array parts;
				df_array_init(&parts, sizeof(dd_string));
				(void)df_array_reserve(&parts, part_count);
				for (size_t pi = 0; pi < part_count; pi++)
				{
					(void)df_array_push(&parts);
				}
				size_t got = 0;
				(void)txt_str_split(info.names, true, NULL, (dd_slice_string){(dd_string*)parts.p, part_count}, &got);
				dd_string only = df_string_empty();
				int32_t named = 0;
				for (size_t pi = 0; pi < got; pi++)
				{
					const dd_string raw = txt_str_trim(((const dd_string*)parts.p)[pi]);
					if (raw.len == 0)
					{
						continue;
					}
					const dd_string canonical = df_roster_canonical_name(o->roster, raw);
					if (named == 0 || txt_icmp(only, canonical) != 0)
					{
						named++;
						only = canonical;
					}
				}
				df_array_free(&parts);
				if (named == 1 && !contains_name(&overridden, only))
				{
					uint64_t p_idx64 = 0;
					if (!df_hash_get(&by_name, df_hash_string_nocase(only), &p_idx64))
					{
						p_idx64 = (uint64_t)o->people.count;
						df_face_person* fp = (df_face_person*)df_array_push(&o->people);
						face_person_init(fp);
						fp->id = 0;
						fp->name = df_intern(only);
						df_array_init((df_array*)df_array_push(&spellings), sizeof(df_spelling_count));
						df_array_init((df_array*)df_array_push(&negatives), sizeof(df_face_exemplar));
						df_array_init((df_array*)df_array_push(&positives), sizeof(df_face_exemplar));
						(void)df_hash_put(&by_name, df_hash_string_nocase(fp->name), p_idx64);
					}
					const df_array* denied = find_u32_vec(&never_offer, &never_by_face, run->first);
					if (denied == NULL || !has_u32_unsorted(denied, (uint32_t)p_idx64))
					{
						*(uint32_t*)df_array_push(&named_offers_face) = run->first;
						*(uint32_t*)df_array_push(&named_offers_person) = (uint32_t)p_idx64;
					}
				}
			}
		}

		for (size_t oi = 0; oi < overridden.count; oi++)
		{
			const dd_string n = *(const dd_string*)df_array_at(&overridden, oi);
			if (!contains_name(&retained, n))
			{
				add_contradicted_name(o, df_interned_text(run->path), n);
			}
		}
		(void)df_array_sort(&retained, cmp_dd_string_exact, NULL);
		for (size_t ri = 0; ri < retained.count; ri++)
		{
			const dd_string n = *(const dd_string*)df_array_at(&retained, ri);
			if (ri > 0 && dd_string_eq(n, *(const dd_string*)df_array_at(&retained, ri - 1u)))
			{
				continue;
			}
			uint64_t p_idx64 = 0;
			if (df_hash_get(&by_name, df_hash_string_nocase(n), &p_idx64))
			{
				const df_face_person* fp = (const df_face_person*)df_array_at(&o->people, (size_t)p_idx64);
				if (fp->id == 0)
				{
					df_array* sp_arr = (df_array*)df_array_at(&spellings, (size_t)p_idx64);
					bool found_sp = false;
					for (size_t si = 0; si < sp_arr->count; si++)
					{
						df_spelling_count* sc = (df_spelling_count*)df_array_at(sp_arr, si);
						if (dd_string_eq(sc->name, n))
						{
							sc->count++;
							found_sp = true;
							break;
						}
					}
					if (!found_sp)
					{
						df_spelling_count* sc = (df_spelling_count*)df_array_push(sp_arr);
						sc->name = df_intern(n);
						sc->count = 1;
					}
				}
			}
		}

		df_array_free(&retained);
		df_array_free(&overridden);
		df_array_free(&mark_of);
		df_array_free(&name_of);
		df_array_free(&matched);
		for (size_t fi = 0; fi < found.count; fi++)
		{
			df_faces_found_face_free((df_faces_found_face*)df_array_at(&found, fi));
		}
		df_array_free(&found);
		df_array_free(&boxes);
		df_picture_evidence_free(&info);
	}

	for (size_t mi = 0; !cancelled && mi < marks.count; mi++)
	{
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&marks, mi);
		if (df_hash_get(&visited_marked_paths, df_item_key(pm->path), NULL))
		{
			continue;
		}
		if (cancel != NULL && cancel(cancel_ctx))
		{
			cancelled = true;
			break;
		}
		df_picture_evidence info;
		df_picture_evidence_init(&info);
		regions(regions_ctx, pm->path, &info);
		if (info.regions.count > 0)
		{
			df_array retained;
			df_array_init(&retained, sizeof(dd_string));
			df_array overridden;
			df_array_init(&overridden, sizeof(dd_string));
			const df_face_mark_view pm_view = {(const df_face_mark*)pm->marks.p, pm->marks.count};
			for (size_t ri = 0; ri < info.regions.count; ri++)
			{
				const df_faces_named_region* reg = (const df_faces_named_region*)df_array_at(&info.regions, ri);
				if (reg->name.len == 0 || !df_faces_named_region_has_area(reg))
				{
					continue;
				}
				const df_face_mark* mark = df_faces_find_mark(pm_view, reg->area, 0);
				if (mark_overrides_file_name(o, &by_name, &by_id, mark, reg->name))
				{
					*(dd_string*)df_array_push(&overridden) = reg->name;
				}
				else
				{
					*(dd_string*)df_array_push(&retained) = reg->name;
				}
			}
			for (size_t oi = 0; oi < overridden.count; oi++)
			{
				const dd_string n = *(const dd_string*)df_array_at(&overridden, oi);
				if (!contains_name(&retained, n))
				{
					add_contradicted_name(o, pm->path, n);
				}
			}
			df_array_free(&retained);
			df_array_free(&overridden);
		}
		df_picture_evidence_free(&info);
	}

	for (size_t i = 0; i < marks.count; i++)
	{
		df_picture_marks* pm = (df_picture_marks*)df_array_at(&marks, i);
		for (size_t j = 0; j < pm->marks.count; j++)
		{
			df_face_mark_free((df_face_mark*)df_array_at(&pm->marks, j));
		}
		df_array_free(&pm->marks);
	}
	df_array_free(&marks);
	df_hash_free(&marks_by_path);
	df_hash_free(&visited_marked_paths);

	const size_t limit = (size_t)(t->exemplars > 1 ? t->exemplars : 1);
	for (size_t si = 0; !cancelled && si < signatures.count; si++)
	{
		const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&signatures, si);
		if (!se->has_mark || se->key.model != model)
		{
			continue;
		}
		bool seen_sig = false;
		for (size_t ri = 0; ri < represented.count; ri++)
		{
			if (df_face_signature_eq((const df_face_signature*)df_array_at(&represented, ri), &se->key))
			{
				seen_sig = true;
				break;
			}
		}
		if (seen_sig)
		{
			continue;
		}
		const df_face_exemplar ref = {UINT32_MAX, se->key.hash, 0.0};
		if (se->mark.visibility == DF_FACE_VISIBILITY_NOT_A_FACE)
		{
			*(df_face_exemplar*)df_array_push(&unlike) = ref;
		}
		if (df_face_mark_is_hidden(&se->mark))
		{
			continue;
		}
		uint64_t p_idx64 = 0;
		if (se->mark.person != 0 && df_hash_get(&by_id, (uint64_t)se->mark.person + 1u, &p_idx64))
		{
			df_array* pos = (df_array*)df_array_at(&positives, (size_t)p_idx64);
			*(df_face_exemplar*)df_array_push(pos) = ref;
		}
		for (size_t ri = 0; ri < se->mark.rejected.count; ri++)
		{
			const uint32_t rid = *(const uint32_t*)df_array_at(&se->mark.rejected, ri);
			uint64_t r_idx64 = 0;
			if (df_hash_get(&by_id, (uint64_t)rid + 1u, &r_idx64))
			{
				df_array* neg = (df_array*)df_array_at(&negatives, (size_t)r_idx64);
				*(df_face_exemplar*)df_array_push(neg) = ref;
			}
		}
	}
	for (size_t i = 0; i < signatures.count; i++)
	{
		df_face_mark_free(&((df_signature_mark_entry*)df_array_at(&signatures, i))->mark);
	}
	df_array_free(&signatures);
	df_array_free(&represented);
	df_hash_free(&by_name);
	df_hash_free(&by_id);

	if (!cancelled)
	{
		df_array unlike_limited;
		df_array_init(&unlike_limited, sizeof(df_face_exemplar));
		(void)select_exemplars(&unlike, limit, &unlike_limited);
		df_array_free(&unlike);
		unlike = unlike_limited;
	}

	df_array profiles;
	df_array_init(&profiles, sizeof(df_profile_item));
	for (size_t p = 0; !cancelled && p < o->people.count; p++)
	{
		if (cancel != NULL && cancel(cancel_ctx))
		{
			cancelled = true;
			break;
		}
		df_face_person* who = (df_face_person*)df_array_at(&o->people, p);
		df_array* sp_arr = (df_array*)df_array_at(&spellings, p);
		if (sp_arr->count > 0)
		{
			const df_spelling_count* best_sp = (const df_spelling_count*)df_array_at(sp_arr, 0);
			for (size_t si = 1u; si < sp_arr->count; si++)
			{
				const df_spelling_count* cand = (const df_spelling_count*)df_array_at(sp_arr, si);
				if (cand->count > best_sp->count ||
				    (cand->count == best_sp->count && cmp_dd_string_exact(NULL, &cand->name, &best_sp->name) < 0))
				{
					best_sp = cand;
				}
			}
			who->name = best_sp->name;
		}

		df_array* pos_raw = (df_array*)df_array_at(&positives, p);
		df_array* neg_raw = (df_array*)df_array_at(&negatives, p);
		df_array pos_lim;
		df_array_init(&pos_lim, sizeof(df_face_exemplar));
		(void)select_exemplars(pos_raw, limit, &pos_lim);
		if (pos_lim.count > 0)
		{
			for (size_t mi = 0; mi < who->confirmed.count; mi++)
			{
				df_person_member* m = (df_person_member*)df_array_at(&who->confirmed, mi);
				if (df_face_store_entry(store, m->face)->has_hash)
				{
					m->score = best_match(df_face_store_hash(store, m->face), m->face, &pos_lim);
				}
			}
			df_profile_item* pr = (df_profile_item*)df_array_push(&profiles);
			pr->person = (uint32_t)p;
			pr->positive = pos_lim;
			df_array_init(&pr->negative, sizeof(df_face_exemplar));
			(void)select_exemplars(neg_raw, limit, &pr->negative);
		}
		else
		{
			df_array_free(&pos_lim);
		}
		choose_samples(who, store, years_p);
	}

	for (size_t i = 0; i < spellings.count; i++)
	{
		df_array_free((df_array*)df_array_at(&spellings, i));
	}
	df_array_free(&spellings);
	for (size_t i = 0; i < positives.count; i++)
	{
		df_array_free((df_array*)df_array_at(&positives, i));
		df_array_free((df_array*)df_array_at(&negatives, i));
	}
	df_array_free(&positives);
	df_array_free(&negatives);
	df_array_free(&years);

	df_array near;
	df_array_init(&near, sizeof(df_array));
	df_array like_not_a_face;
	df_array_init(&like_not_a_face, sizeof(uint8_t));
	if (!cancelled && o->unknown.count > 0)
	{
		(void)df_array_reserve(&near, o->unknown.count);
		(void)df_array_reserve(&like_not_a_face, o->unknown.count);
		for (size_t i = 0; i < o->unknown.count; i++)
		{
			df_array_init((df_array*)df_array_push(&near), sizeof(df_offer));
			(void)df_array_push(&like_not_a_face);
		}
		if (profiles.count > 0 || unlike.count > 0)
		{
			df_score_ctx sctx;
			memset(&sctx, 0, sizeof sctx);
			sctx.store = store;
			sctx.o = o;
			sctx.profiles = &profiles;
			sctx.unlike = &unlike;
			sctx.never_offer = &never_offer;
			sctx.never_by_face = &never_by_face;
			sctx.occupied = &occupied;
			sctx.occupied_by_run = &occupied_by_run;
			sctx.t = t;
			sctx.near = (df_array*)near.p;
			sctx.like_not_a_face = (uint8_t*)like_not_a_face.p;
			sctx.cancel = cancel;
			sctx.cancel_ctx = cancel_ctx;
			if (parallel != NULL)
			{
				parallel(parallel_ctx, o->unknown.count, score_unknown_task, &sctx);
			}
			else
			{
				score_unknown_task(&sctx, 0, o->unknown.count);
			}
			if (sys_atomic_load_u32(&sctx.stopped) != 0 || (cancel != NULL && cancel(cancel_ctx)))
			{
				cancelled = true;
			}
		}
	}
	df_array_free(&unlike);
	for (size_t i = 0; i < never_offer.count; i++)
	{
		df_array_free(&((df_u32_vec*)df_array_at(&never_offer, i))->values);
	}
	df_array_free(&never_offer);
	df_hash_free(&never_by_face);

	for (size_t i = 0; i < profiles.count; i++)
	{
		df_profile_item* pr = (df_profile_item*)df_array_at(&profiles, i);
		df_face_person* fp = (df_face_person*)df_array_at(&o->people, pr->person);
		fp->positive = pr->positive;
		fp->negative = pr->negative;
	}
	df_array_free(&profiles);

	typedef struct df_candidate
	{
		size_t at;
		bool offered;
	} df_candidate;

	const uint32_t* unk_p = (const uint32_t*)o->unknown.p;
	df_array* near_p = (df_array*)near.p;
	for (size_t u = 0; !cancelled && u < o->unknown.count;)
	{
		if ((u & 255u) == 0 && cancel != NULL && cancel(cancel_ctx))
		{
			cancelled = true;
			break;
		}
		const uint32_t r = df_face_store_entry(store, unk_p[u])->run;
		df_array candidates;
		df_array_init(&candidates, sizeof(df_candidate));
		df_array taken;
		df_array_init(&taken, sizeof(uint32_t));
		const df_array* occ = find_u32_vec(&occupied, &occupied_by_run, r);
		if (occ != NULL)
		{
			(void)df_array_copy(&taken, occ);
		}
		const size_t first_face = u;
		for (; u < o->unknown.count && df_face_store_entry(store, unk_p[u])->run == r; u++)
		{
			if (near_p[u].count > 0)
			{
				df_candidate* c = (df_candidate*)df_array_push(&candidates);
				c->at = u;
				c->offered = false;
			}
		}

		bool offered_any = false;
		for (;;)
		{
			df_candidate* winner = NULL;
			df_offer best = {0, 0.0f, 0.0f};
			for (size_t ci = 0; ci < candidates.count; ci++)
			{
				df_candidate* c = (df_candidate*)df_array_at(&candidates, ci);
				if (c->offered)
				{
					continue;
				}
				const df_offer* first = NULL;
				float rival = DF_NOT_COMPARED;
				const df_array* offs = &near_p[c->at];
				for (size_t li = 0; li < offs->count; li++)
				{
					const df_offer* l = (const df_offer*)df_array_at(offs, li);
					if (has_u32_unsorted(&taken, l->person))
					{
						continue;
					}
					if (first == NULL)
					{
						first = l;
					}
					else
					{
						rival = l->score;
						break;
					}
				}
				const float barrier = first != NULL ? (rival > first->against ? rival : first->against) : 0.0f;
				if (first != NULL && first->score >= t->confident && first->score - barrier >= t->margin &&
				    (winner == NULL || first->score > best.score))
				{
					winner = c;
					best = *first;
				}
			}
			if (winner == NULL)
			{
				break;
			}
			df_face_person* fp = (df_face_person*)df_array_at(&o->people, best.person);
			df_person_member* pm = (df_person_member*)df_array_push(&fp->suggested);
			pm->face = unk_p[winner->at];
			pm->score = best.score;
			pm->kind = DF_MEMBER_SUGGESTED;
			winner->offered = true;
			offered_any = true;
			*(uint32_t*)df_array_push(&taken) = best.person;
		}

		if (!offered_any)
		{
			for (size_t ni = 0; ni < named_offers_face.count; ni++)
			{
				if (*(const uint32_t*)df_array_at(&named_offers_face, ni) == unk_p[first_face])
				{
					const uint32_t np = *(const uint32_t*)df_array_at(&named_offers_person, ni);
					float s = DF_NOT_COMPARED;
					const df_array* offs = &near_p[first_face];
					for (size_t li = 0; li < offs->count; li++)
					{
						const df_offer* l = (const df_offer*)df_array_at(offs, li);
						if (l->person == np)
						{
							s = l->score;
							break;
						}
					}
					df_face_person* fp = (df_face_person*)df_array_at(&o->people, np);
					df_person_member* pm = (df_person_member*)df_array_push(&fp->suggested);
					pm->face = unk_p[first_face];
					pm->score = s;
					pm->kind = DF_MEMBER_SUGGESTED;
					break;
				}
			}
		}

		df_array_free(&candidates);
		df_array_free(&taken);
	}

	for (size_t i = 0; i < near.count; i++)
	{
		df_array_free(&near_p[i]);
	}
	df_array_free(&near);
	for (size_t i = 0; i < occupied.count; i++)
	{
		df_array_free(&((df_u32_vec*)df_array_at(&occupied, i))->values);
	}
	df_array_free(&occupied);
	df_hash_free(&occupied_by_run);
	df_array_free(&named_offers_face);
	df_array_free(&named_offers_person);

	if (cancelled)
	{
		df_array_free(&like_not_a_face);
		df_array_free(&taken_on);
		df_array_free(&file_names);
		df_overview_release(o);
		return NULL;
	}

	for (size_t pi = 0; pi < o->people.count; pi++)
	{
		df_face_person* p = (df_face_person*)df_array_at(&o->people, pi);
		df_array pics;
		df_array_init(&pics, sizeof(uint32_t));
		df_hash pic_set;
		df_hash_init(&pic_set);

		for (size_t mi = 0; mi < p->confirmed.count; mi++)
		{
			const uint32_t prun =
				df_face_store_entry(store, ((const df_person_member*)df_array_at(&p->confirmed, mi))->face)->run;
			if (!df_hash_get(&pic_set, (uint64_t)prun + 1u, NULL))
			{
				(void)df_hash_put(&pic_set, (uint64_t)prun + 1u, 1u);
				*(uint32_t*)df_array_push(&pics) = prun;
			}
		}
		(void)df_array_sort(&p->confirmed, cmp_member_desc, NULL);
		p->confirmed_pictures = (uint32_t)pics.count;

		for (size_t mi = 0; mi < p->suggested.count; mi++)
		{
			const uint32_t prun =
				df_face_store_entry(store, ((const df_person_member*)df_array_at(&p->suggested, mi))->face)->run;
			if (!df_hash_get(&pic_set, (uint64_t)prun + 1u, NULL))
			{
				(void)df_hash_put(&pic_set, (uint64_t)prun + 1u, 1u);
				*(uint32_t*)df_array_push(&pics) = prun;
			}
		}
		(void)df_array_sort(&p->suggested, cmp_member_desc, NULL);
		p->pictures = (uint32_t)pics.count;

		for (size_t ri = 0; ri < pics.count; ri++)
		{
			const uint32_t r = *(const uint32_t*)df_array_at(&pics, ri);
			bool in_file = false;
			if (fnames_p[r].len > 0)
			{
				const size_t part_count = txt_str_split_count(fnames_p[r], true, NULL);
				if (part_count > 0)
				{
					df_array parts;
					df_array_init(&parts, sizeof(dd_string));
					(void)df_array_reserve(&parts, part_count);
					for (size_t k = 0; k < part_count; k++)
					{
						(void)df_array_push(&parts);
					}
					size_t got = 0;
					(void)txt_str_split(fnames_p[r], true, NULL, (dd_slice_string){(dd_string*)parts.p, part_count},
					                    &got);
					const dd_string rpath = df_interned_text(df_face_store_run(store, r)->path);
					for (size_t k = 0; k < got; k++)
					{
						const dd_string raw = txt_str_trim(((const dd_string*)parts.p)[k]);
						if (txt_icmp(df_roster_canonical_name(o->roster, raw), p->name) == 0 &&
						    !df_overview_file_name_contradicted(o, rpath, raw))
						{
							in_file = true;
							break;
						}
					}
					df_array_free(&parts);
				}
			}
			if (!in_file)
			{
				const uint64_t nk = df_hash_string_nocase(p->name);
				uint64_t aidx64 = 0;
				if (df_hash_get(&o->count_adjustments_by_name, nk, &aidx64))
				{
					((df_count_adjustment*)df_array_at(&o->count_adjustments, (size_t)aidx64))->delta++;
				}
				else
				{
					const size_t aidx = o->count_adjustments.count;
					df_count_adjustment* ca = (df_count_adjustment*)df_array_push(&o->count_adjustments);
					ca->name = p->name;
					ca->delta = 1;
					(void)df_hash_put(&o->count_adjustments_by_name, nk, (uint64_t)aidx);
				}
			}
		}

		df_array_free(&pics);
		df_hash_free(&pic_set);
	}
	df_array_free(&file_names);

	(void)df_array_sort(&o->people, cmp_face_person_order, NULL);

	size_t member_count = 0;
	for (size_t p = 0; p < o->people.count; p++)
	{
		df_face_person* fp = (df_face_person*)df_array_at(&o->people, p);
		fit_array(&fp->confirmed);
		fit_array(&fp->suggested);
		member_count += fp->confirmed.count + fp->suggested.count;
	}

	df_array picture_facts;
	df_array_init(&picture_facts, sizeof(df_picture_person_fact));
	picture_facts.alloc = o->shared.alloc;
	bool gathered = df_array_reserve(&o->members, member_count) == DD_OK &&
	                df_array_reserve(&picture_facts, member_count) == DD_OK;
	for (uint32_t p = 0; gathered && p < (uint32_t)o->people.count; p++)
	{
		const df_face_person* fp = (const df_face_person*)df_array_at(&o->people, p);
		for (int pass = 0; pass < 2; pass++)
		{
			const bool confirmed = (pass == 0);
			const df_array* section = confirmed ? &fp->confirmed : &fp->suggested;
			for (uint32_t i = 0; i < (uint32_t)section->count; i++)
			{
				const uint32_t f = ((const df_person_member*)df_array_at(section, i))->face;
				const df_face_membership member = {f, p, i, confirmed};
				*(df_face_membership*)df_array_push(&o->members) = member;

				const df_interned path = df_face_store_run_of_face(store, f)->path;
				const df_picture_person_fact fact = {df_item_key(df_interned_text(path)), path, p, confirmed};
				*(df_picture_person_fact*)df_array_push(&picture_facts) = fact;
			}
		}
	}
	gathered = gathered && df_array_sort(&o->members, cmp_membership_face, NULL) == DD_OK &&
	           df_overview_set_picture_people(o, &picture_facts) == DD_OK;
	df_array_free(&picture_facts);
	if (!gathered)
	{
		df_array_free(&like_not_a_face);
		df_array_free(&taken_on);
		df_overview_release(o);
		return NULL;
	}

	const uint8_t* lnaf_p = (const uint8_t*)like_not_a_face.p;
	size_t write_idx = 0;
	for (size_t u = 0; u < o->unknown.count; u++)
	{
		const uint32_t f = unk_p[u];
		const bool is_member = df_overview_find_membership(o, f) != NULL;
		if (lnaf_p[u] != 0 && !is_member)
		{
			*(uint32_t*)df_array_push(&o->probably_not_faces) = f;
		}
		if (!is_member)
		{
			((uint32_t*)o->unknown.p)[write_idx++] = f;
		}
	}
	o->unknown.count = write_idx;
	df_array_free(&like_not_a_face);

	order_unknown(store, &o->unknown, &o->probably_not_faces, &taken_on, t->confident, cancel, cancel_ctx, parallel,
	              parallel_ctx, &o->unknown_by_similarity, &o->unknown_runs, &o->unclear_from);
	df_array_free(&taken_on);
	fit_array(&o->unknown);
	fit_array(&o->unknown_by_similarity);

	if (cancel != NULL && cancel(cancel_ctx))
	{
		df_overview_release(o);
		return NULL;
	}
	return o;
}

/* ---- Likely people ------------------------------------------------------------------------------------------- */

typedef struct df_likely_query
{
	uint32_t face;
	df_faces_hash hash;
	df_array beside;           /* uint32_t */
	const df_array* ruled_out; /* uint32_t, sorted */
} df_likely_query;

typedef struct df_likely_ranked
{
	uint32_t person;
	float score;
} df_likely_ranked;

typedef struct df_likely_sort_ctx
{
	const df_overview* o;
} df_likely_sort_ctx;

static int32_t cmp_likely_ranked(void* ctx_p, const void* a, const void* b)
{
	const df_likely_sort_ctx* ctx = (const df_likely_sort_ctx*)ctx_p;
	const df_likely_ranked* ra = (const df_likely_ranked*)a;
	const df_likely_ranked* rb = (const df_likely_ranked*)b;
	if (ra->score != rb->score)
	{
		return ra->score > rb->score ? -1 : 1;
	}
	const dd_string na = ((const df_face_person*)df_array_at(&ctx->o->people, ra->person))->name;
	const dd_string nb = ((const df_face_person*)df_array_at(&ctx->o->people, rb->person))->name;
	const int32_t c = txt_icmp(na, nb);
	return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

dd_status df_faces_likely_people(const df_overview* o, dd_view_u32 faces, dd_view_string leave_out,
                                 const df_faces_tuning* t, df_array* out_likely)
{
	const size_t most = 3u;
	const size_t compared = 64u;
	df_array_clear(out_likely);
	if (o == NULL || o->store == NULL)
	{
		return DD_OK;
	}
	if (t == NULL)
	{
		t = df_faces_defaults();
	}

	const df_face_store* store = o->store;
	const uint32_t face_count = df_face_store_face_count(store);
	df_array hashed;
	df_array_init(&hashed, sizeof(uint32_t));
	for (size_t i = 0; i < faces.len; i++)
	{
		const uint32_t f = faces.p[i];
		if (f < face_count && df_face_store_entry(store, f)->has_hash)
		{
			*(uint32_t*)df_array_push(&hashed) = f;
		}
	}

	df_array queries;
	df_array_init(&queries, sizeof(df_likely_query));
	const size_t count = compared < hashed.count ? compared : hashed.count;
	const uint32_t* hashed_p = (const uint32_t*)hashed.p;
	for (size_t i = 0; i < count; i++)
	{
		df_likely_query* q = (df_likely_query*)df_array_push(&queries);
		q->face = hashed_p[i * hashed.count / count];
		q->hash = df_face_store_hash(store, q->face);
		df_array_init(&q->beside, sizeof(uint32_t));
		const df_picture_run* run = df_face_store_run(store, df_face_store_entry(store, q->face)->run);
		for (uint32_t k = 0; k < run->count; k++)
		{
			const uint32_t other = run->first + k;
			if (other != q->face)
			{
				const df_face_membership* m = df_overview_find_membership(o, other);
				if (m != NULL && m->confirmed)
				{
					*(uint32_t*)df_array_push(&q->beside) = m->person;
				}
			}
		}
		q->ruled_out = df_overview_find_ruled_out(o, q->face);
	}
	df_array_free(&hashed);

	df_array ranking;
	df_array_init(&ranking, sizeof(df_likely_ranked));
	for (uint32_t p = 0; p < (uint32_t)o->people.count; p++)
	{
		const df_face_person* who = (const df_face_person*)df_array_at(&o->people, p);
		if (who->positive.count == 0 || who->name.len == 0)
		{
			continue;
		}
		bool left_out = false;
		for (size_t li = 0; li < leave_out.len; li++)
		{
			const dd_string n = o->roster != NULL ? df_roster_canonical_name(o->roster, leave_out.p[li])
			                                      : leave_out.p[li];
			if (txt_icmp(n, who->name) == 0)
			{
				left_out = true;
				break;
			}
		}
		if (left_out)
		{
			continue;
		}

		double likeness = 0.0;
		double against = 0.0;
		size_t compared_with = 0;
		size_t against_with = 0;
		for (size_t qi = 0; qi < queries.count; qi++)
		{
			const df_likely_query* q = (const df_likely_query*)df_array_at(&queries, qi);
			if (has_u32_unsorted(&q->beside, p) ||
			    (who->id != 0 && q->ruled_out != NULL && binary_search_u32(q->ruled_out, who->id)))
			{
				continue;
			}
			const float s = best_match(q->hash, q->face, &who->positive);
			if (s == DF_NOT_COMPARED)
			{
				continue;
			}
			likeness += (double)s;
			compared_with++;
			const float a = best_match(q->hash, q->face, &who->negative);
			if (a != DF_NOT_COMPARED)
			{
				against += (double)a;
				against_with++;
			}
		}
		if (compared_with == 0)
		{
			continue;
		}
		const float score = (float)(likeness / (double)compared_with);
		if (score < t->similar || (against_with > 0 && against / (double)against_with >= (double)score))
		{
			continue;
		}
		df_likely_ranked* r = (df_likely_ranked*)df_array_push(&ranking);
		r->person = p;
		r->score = score;
	}

	for (size_t qi = 0; qi < queries.count; qi++)
	{
		df_array_free(&((df_likely_query*)df_array_at(&queries, qi))->beside);
	}
	df_array_free(&queries);

	df_likely_sort_ctx sctx = {o};
	(void)df_array_sort(&ranking, cmp_likely_ranked, &sctx);

	float first_score = 0.0f;
	for (size_t i = 0; i < ranking.count; i++)
	{
		const df_likely_ranked* r = (const df_likely_ranked*)df_array_at(&ranking, i);
		if (out_likely->count == most || (out_likely->count > 0 && first_score - r->score >= t->margin))
		{
			break;
		}
		if (out_likely->count == 0)
		{
			first_score = r->score;
		}
		df_likely_person* lp = (df_likely_person*)df_array_push(out_likely);
		lp->name = ((const df_face_person*)df_array_at(&o->people, r->person))->name;
		lp->score = r->score;
	}

	df_array_free(&ranking);
	return DD_OK;
}
