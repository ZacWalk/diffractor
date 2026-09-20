// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: docs/locations.md#visits -- the visit derivation. Filter, tally places, cluster, name, segment,
// score, classify, select, publish. Every step is bounded by the result count and none of it
// touches UI state.

#include "model_visits.h"

#include "app_text.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "model_locations.h"

#include <math.h>
#include <stdio.h>

/* ---- Shared timeline lifecycle ------------------------------------------------------------------------------- */

static void visit_timeline_release_fn(df_shared* s)
{
	df_visit_timeline* t = (df_visit_timeline*)(void*)s;
	df_array_free(&t->nodes);
	df_array_free(&t->places);
}

static df_visit_timeline* visit_timeline_create(void)
{
	df_visit_timeline* t = (df_visit_timeline*)(void*)df_shared_alloc(sizeof(df_visit_timeline),
	                                                                  DF_SHARED_VISIT_TIMELINE,
	                                                                  visit_timeline_release_fn);
	if (t == NULL)
	{
		return NULL;
	}
	df_array_init(&t->nodes, sizeof(df_visit_node));
	df_array_init(&t->places, sizeof(df_visit_place_tally));
	return t;
}

const df_visit_timeline* df_visit_timeline_retain(const df_visit_timeline* t)
{
	return (const df_visit_timeline*)(const void*)df_shared_retain(t != NULL ? &t->shared : NULL);
}

void df_visit_timeline_release(const df_visit_timeline* t)
{
	df_shared_release(t != NULL ? &t->shared : NULL);
}

void df_visit_request_init(df_visit_request* request, const df_cancel* cancel, uint32_t cancel_gen)
{
	memset(request, 0, sizeof *request);
	df_array_init(&request->samples, sizeof(df_visit_sample));
	request->cancel = cancel;
	request->cancel_gen = cancel_gen;
}

void df_visit_request_free(df_visit_request* request)
{
	df_array_free(&request->samples);
	memset(request, 0, sizeof *request);
}

static bool request_is_cancelled(const df_visit_request* request)
{
	return request->cancel != NULL && df_cancelled(request->cancel, request->cancel_gen);
}

/* ---- Internal types & helpers -------------------------------------------------------------------------------- */

/* A running spherical mean. Unit vectors have no seam across the antimeridian or near the poles. */
typedef struct coordinate_sum
{
	double x;
	double y;
	double z;
} coordinate_sum;

static void coordinate_sum_add(coordinate_sum* sum, df_gps c)
{
	const double lat = df_deg2rad(c.latitude);
	const double lon = df_deg2rad(c.longitude);
	const double cos_lat = cos(lat);
	sum->x += cos_lat * cos(lon);
	sum->y += cos_lat * sin(lon);
	sum->z += sin(lat);
}

static void coordinate_sum_merge(coordinate_sum* sum, const coordinate_sum* other)
{
	sum->x += other->x;
	sum->y += other->y;
	sum->z += other->z;
}

static df_gps coordinate_sum_mean(const coordinate_sum* sum, df_gps fallback)
{
	const double hypotenuse = sqrt(sum->x * sum->x + sum->y * sum->y);

	if (hypotenuse < 1e-12 && fabs(sum->z) < 1e-12)
	{
		return fallback;
	}

	const double lat = atan2(sum->z, hypotenuse);
	const double lon = (hypotenuse < 1e-12) ? 0.0 : atan2(sum->y, sum->x);

	double lon_deg = df_rad2deg(lon);
	if (lon_deg >= 180.0)
	{
		lon_deg = nextafter(180.0, 0.0);
	}
	else if (lon_deg <= -180.0)
	{
		lon_deg = nextafter(-180.0, 0.0);
	}

	return df_gps_make(df_rad2deg(lat), lon_deg);
}

typedef struct visit_cluster
{
	coordinate_sum coordinates;
	uint32_t coord_count;
	df_array members; /* size_t */
	df_gps centre;
	char name[DF_NAME_CAP];
	bool named;
	df_gps anchor;
} visit_cluster;

static void visit_cluster_init(visit_cluster* c)
{
	memset(c, 0, sizeof *c);
	df_array_init(&c->members, sizeof(size_t));
	c->centre = df_gps_empty();
	c->anchor = df_gps_empty();
}

static void visit_cluster_free(visit_cluster* c)
{
	df_array_free(&c->members);
}

typedef struct resolved_name
{
	char name[DF_NAME_CAP];
	df_gps anchor;
} resolved_name;

typedef struct name_memo_entry
{
	dd_string key; /* in arena */
	resolved_name value;
} name_memo_entry;

static uint64_t place_identity_hash(dd_string place, dd_string state, dd_string country)
{
	uint64_t h = df_hash_string_nocase(place);
	h = df_hash_combine(h, df_hash_string_nocase(state));
	h = df_hash_combine(h, df_hash_string_nocase(country));
	return h;
}

static uint32_t place_mask_of(const df_visit_place_tally* t)
{
	return (t->place.len == 0 ? 0u : 1u) | (t->state.len == 0 ? 0u : 2u) | (t->country.len == 0 ? 0u : 4u);
}

static uint64_t place_subset_hash(const df_visit_place_tally* t, uint32_t mask)
{
	const dd_string p = (mask & 1u) != 0 ? t->place : df_string_empty();
	const dd_string s = (mask & 2u) != 0 ? t->state : df_string_empty();
	const dd_string c = (mask & 4u) != 0 ? t->country : df_string_empty();
	return place_identity_hash(p, s, c);
}

static dd_string format_place_subset_key(const df_visit_place_tally* t, uint32_t mask, dd_slice_u8 out)
{
	const dd_string p = (mask & 1u) != 0 ? t->place : df_string_empty();
	const dd_string s = (mask & 2u) != 0 ? t->state : df_string_empty();
	const dd_string c = (mask & 4u) != 0 ? t->country : df_string_empty();
	const int n = snprintf((char*)out.p, out.len, "%.*s\x1f%.*s\x1f%.*s", (int)p.len, (const char*)p.p, (int)s.len,
	                       (const char*)s.p, (int)c.len, (const char*)c.p);
	if (n < 0)
	{
		return df_string_empty();
	}
	const size_t len = (size_t)n < out.len ? (size_t)n : (out.len > 0 ? out.len - 1 : 0);
	return dd_string_make(out.p, len);
}

static resolved_name resolve_stored_name(const df_visit_sample* s, df_location_cache* locations, df_array* memo_entries,
                                         df_hash* memo_hash, dd_arena* arena)
{
	char query_buf[DF_LINE_CAP];
	dd_slice_u8 query_slice = dd_slice_of(query_buf, sizeof query_buf);
	query_buf[0] = 0;

	const dd_string parts[3] = {s->place, s->state, s->country};
	bool first = true;
	for (size_t i = 0; i < 3; ++i)
	{
		if (parts[i].len == 0)
		{
			continue;
		}
		if (!first)
		{
			df_text_append(query_slice, df_cs(", "));
		}
		df_text_append(query_slice, parts[i]);
		first = false;
	}

	const dd_string query = df_text_of(dd_view_of(query_buf, sizeof query_buf));
	const uint64_t key_hash = df_hash_string_nocase(query);
	uint64_t idx = 0;
	if (df_hash_get(memo_hash, key_hash, &idx))
	{
		const name_memo_entry* e = (const name_memo_entry*)df_array_at(memo_entries, (size_t)idx);
		if (df_text_ieq(e->key, query))
		{
			return e->value;
		}
	}

	resolved_name result;
	memset(&result, 0, sizeof result);
	result.anchor = df_gps_empty();

	df_location fallback = df_location_empty();
	fallback.place = s->place;
	fallback.state = s->state;
	fallback.country = s->country;
	df_qualified_name(&fallback, dd_slice_of(result.name, sizeof result.name));

	if (locations != NULL && df_location_cache_is_index_loaded(locations))
	{
		const df_location record = df_location_cache_find_by_name(locations, query);
		if (df_location_has_gps(&record))
		{
			df_qualified_name(&record, dd_slice_of(result.name, sizeof result.name));
			result.anchor = record.position;
		}
	}

	uint8_t* copy = (uint8_t*)dd_arena_alloc(arena, query.len + 1, 1);
	if (copy != NULL)
	{
		if (query.len > 0)
		{
			memcpy(copy, query.p, query.len);
		}
		copy[query.len] = 0;
		name_memo_entry* added = (name_memo_entry*)df_array_push(memo_entries);
		if (added != NULL)
		{
			added->key = dd_string_make(copy, query.len);
			added->value = result;
			(void)df_hash_put(memo_hash, key_hash, (uint64_t)(memo_entries->count - 1));
		}
	}

	return result;
}

/* Iterative union-find with path halving (avoids unbounded recursion). */
static size_t uf_find(size_t* parent, size_t i)
{
	while (parent[i] != i)
	{
		parent[i] = parent[parent[i]];
		i = parent[i];
	}
	return i;
}

static bool uf_unite(size_t* parent, size_t l, size_t r)
{
	const size_t lr = uf_find(parent, l);
	const size_t rr = uf_find(parent, r);
	if (lr == rr)
	{
		return false;
	}
	parent[rr] = lr;
	return true;
}

typedef struct subset_entry
{
	uint64_t hash;
	df_array indices; /* size_t */
} subset_entry;

typedef struct collapse_candidate
{
	size_t index;
	char key[DF_LINE_CAP];
	size_t subset_idx;
	uint32_t count;
} collapse_candidate;

static int32_t cmp_collapse_candidate(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const collapse_candidate* l = (const collapse_candidate*)a;
	const collapse_candidate* r = (const collapse_candidate*)b;
	if (l->count != r->count)
	{
		return l->count > r->count ? -1 : 1;
	}
	return strcmp(l->key, r->key);
}

static size_t subset_map_get_or_add(df_array* subsets, df_hash* subset_hash, uint64_t hash)
{
	uint64_t idx = 0;
	if (df_hash_get(subset_hash, hash, &idx))
	{
		return (size_t)idx;
	}
	subset_entry* e = (subset_entry*)df_array_push(subsets);
	if (e == NULL)
	{
		return SIZE_MAX;
	}
	e->hash = hash;
	df_array_init(&e->indices, sizeof(size_t));
	const size_t new_idx = subsets->count - 1;
	if (df_hash_put(subset_hash, hash, (uint64_t)new_idx) != DD_OK)
	{
		return SIZE_MAX;
	}
	return new_idx;
}

static bool collapse_subsumed_places(df_array* tallies, const df_visit_request* request)
{
	if (tallies->count < 2)
	{
		return true;
	}

	const size_t n = tallies->count;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	size_t* parent = (size_t*)dd_arena_alloc(&scratch, n * sizeof(size_t), _Alignof(size_t));
	if (parent == NULL)
	{
		dd_arena_free(&scratch);
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		parent[i] = i;
	}

	df_array subsets;
	df_array_init(&subsets, sizeof(subset_entry));
	df_hash subset_hash;
	df_hash_init(&subset_hash);

	const df_visit_place_tally* t_arr = (const df_visit_place_tally*)tallies->p;
	for (size_t i = 0; i < n; ++i)
	{
		if ((i & 0xffu) == 0 && request_is_cancelled(request))
		{
			for (size_t s = 0; s < subsets.count; ++s)
			{
				df_array_free(&((subset_entry*)df_array_at(&subsets, s))->indices);
			}
			df_array_free(&subsets);
			df_hash_free(&subset_hash);
			dd_arena_free(&scratch);
			return false;
		}
		const uint32_t mask = place_mask_of(&t_arr[i]);
		for (uint32_t subset = 1u; subset < 8u; ++subset)
		{
			if ((subset & mask) == subset)
			{
				const uint64_t h = place_subset_hash(&t_arr[i], subset);
				const size_t s_idx = subset_map_get_or_add(&subsets, &subset_hash, h);
				if (s_idx != SIZE_MAX)
				{
					subset_entry* se = (subset_entry*)df_array_at(&subsets, s_idx);
					size_t* pushed = (size_t*)df_array_push(&se->indices);
					if (pushed != NULL)
					{
						*pushed = i;
					}
				}
			}
		}
	}

	for (size_t i = 0; i < n; ++i)
	{
		if ((i & 0xffu) == 0 && request_is_cancelled(request))
		{
			for (size_t s = 0; s < subsets.count; ++s)
			{
				df_array_free(&((subset_entry*)df_array_at(&subsets, s))->indices);
			}
			df_array_free(&subsets);
			df_hash_free(&subset_hash);
			dd_arena_free(&scratch);
			return false;
		}
		const uint32_t mask = place_mask_of(&t_arr[i]);
		const uint64_t h = place_subset_hash(&t_arr[i], mask);
		uint64_t s_idx = 0;
		if (df_hash_get(&subset_hash, h, &s_idx))
		{
			const subset_entry* se = (const subset_entry*)df_array_at(&subsets, (size_t)s_idx);
			const size_t* idx_p = (const size_t*)se->indices.p;
			for (size_t k = 0; k < se->indices.count; ++k)
			{
				if (request->counters != NULL)
				{
					++request->counters->place_predicate_unions;
				}
				uf_unite(parent, i, idx_p[k]);
			}
		}
	}

	df_array group_members;
	df_array_init(&group_members, sizeof(size_t));
	df_hash processed;
	df_hash_init(&processed);

	bool changed = true;
	while (changed)
	{
		changed = false;
		df_hash_clear(&processed);

		for (size_t root = 0; root < n; ++root)
		{
			if (uf_find(parent, root) != root)
			{
				continue;
			}
			if (request_is_cancelled(request))
			{
				df_array_free(&group_members);
				df_hash_free(&processed);
				for (size_t s = 0; s < subsets.count; ++s)
				{
					df_array_free(&((subset_entry*)df_array_at(&subsets, s))->indices);
				}
				df_array_free(&subsets);
				df_hash_free(&subset_hash);
				dd_arena_free(&scratch);
				return false;
			}

			df_array_clear(&group_members);
			for (size_t i = 0; i < n; ++i)
			{
				if (uf_find(parent, i) == root)
				{
					size_t* p = (size_t*)df_array_push(&group_members);
					if (p != NULL)
					{
						*p = i;
					}
				}
			}

			const size_t* gm = (const size_t*)group_members.p;
			df_visit_place_tally predicate;
			memset(&predicate, 0, sizeof predicate);
			uint32_t mask = 7u;

			dd_string val_p = t_arr[gm[0]].place;
			for (size_t k = 0; k < group_members.count; ++k)
			{
				const dd_string cur = t_arr[gm[k]].place;
				if (val_p.len == 0 || cur.len == 0 || txt_icmp(val_p, cur) != 0)
				{
					val_p = df_string_empty();
					mask &= ~1u;
					break;
				}
			}
			predicate.place = val_p;

			dd_string val_s = t_arr[gm[0]].state;
			for (size_t k = 0; k < group_members.count; ++k)
			{
				const dd_string cur = t_arr[gm[k]].state;
				if (val_s.len == 0 || cur.len == 0 || txt_icmp(val_s, cur) != 0)
				{
					val_s = df_string_empty();
					mask &= ~2u;
					break;
				}
			}
			predicate.state = val_s;

			dd_string val_c = t_arr[gm[0]].country;
			for (size_t k = 0; k < group_members.count; ++k)
			{
				const dd_string cur = t_arr[gm[k]].country;
				if (val_c.len == 0 || cur.len == 0 || txt_icmp(val_c, cur) != 0)
				{
					val_c = df_string_empty();
					mask &= ~4u;
					break;
				}
			}
			predicate.country = val_c;

			if (mask != 0)
			{
				const uint64_t ph = place_subset_hash(&predicate, mask);
				if (!df_hash_get(&processed, ph, NULL))
				{
					(void)df_hash_put(&processed, ph, 1);
					uint64_t s_idx = 0;
					if (df_hash_get(&subset_hash, ph, &s_idx))
					{
						const subset_entry* se = (const subset_entry*)df_array_at(&subsets, (size_t)s_idx);
						const size_t* idx_p = (const size_t*)se->indices.p;
						for (size_t k = 0; k < se->indices.count; ++k)
						{
							if (request->counters != NULL)
							{
								++request->counters->place_predicate_unions;
							}
							if (uf_unite(parent, root, idx_p[k]))
							{
								changed = true;
							}
						}
					}
				}
			}
		}
	}

	df_array collapsed;
	df_array_init(&collapsed, sizeof(df_visit_place_tally));
	bool* covered = (bool*)dd_arena_alloc(&scratch, n * sizeof(bool), _Alignof(bool));
	df_array candidates;
	df_array_init(&candidates, sizeof(collapse_candidate));

	for (size_t root = 0; root < n; ++root)
	{
		if (uf_find(parent, root) != root)
		{
			continue;
		}

		df_array_clear(&group_members);
		for (size_t i = 0; i < n; ++i)
		{
			if (uf_find(parent, i) == root)
			{
				size_t* p = (size_t*)df_array_push(&group_members);
				if (p != NULL)
				{
					*p = i;
				}
			}
		}

		const size_t* gm = (const size_t*)group_members.p;
		df_visit_place_tally merged;
		memset(&merged, 0, sizeof merged);
		for (size_t k = 0; k < group_members.count; ++k)
		{
			merged.count += t_arr[gm[k]].count;
		}
		uint32_t mask = 7u;

		dd_string val_p = t_arr[gm[0]].place;
		for (size_t k = 0; k < group_members.count; ++k)
		{
			const dd_string cur = t_arr[gm[k]].place;
			if (val_p.len == 0 || cur.len == 0 || txt_icmp(val_p, cur) != 0)
			{
				val_p = df_string_empty();
				mask &= ~1u;
				break;
			}
		}
		merged.place = val_p;

		dd_string val_s = t_arr[gm[0]].state;
		for (size_t k = 0; k < group_members.count; ++k)
		{
			const dd_string cur = t_arr[gm[k]].state;
			if (val_s.len == 0 || cur.len == 0 || txt_icmp(val_s, cur) != 0)
			{
				val_s = df_string_empty();
				mask &= ~2u;
				break;
			}
		}
		merged.state = val_s;

		dd_string val_c = t_arr[gm[0]].country;
		for (size_t k = 0; k < group_members.count; ++k)
		{
			const dd_string cur = t_arr[gm[k]].country;
			if (val_c.len == 0 || cur.len == 0 || txt_icmp(val_c, cur) != 0)
			{
				val_c = df_string_empty();
				mask &= ~4u;
				break;
			}
		}
		merged.country = val_c;

		if (mask == 0)
		{
			df_array_clear(&candidates);
			for (size_t k = 0; k < group_members.count; ++k)
			{
				const size_t gi = gm[k];
				const uint32_t gmask = place_mask_of(&t_arr[gi]);
				const uint64_t exact_h = place_subset_hash(&t_arr[gi], gmask);
				uint64_t s_idx = 0;
				if (df_hash_get(&subset_hash, exact_h, &s_idx))
				{
					collapse_candidate* cand = (collapse_candidate*)df_array_push(&candidates);
					if (cand != NULL)
					{
						memset(cand, 0, sizeof *cand);
						cand->index = gi;
						cand->subset_idx = (size_t)s_idx;
						format_place_subset_key(&t_arr[gi], gmask, dd_slice_of(cand->key, sizeof cand->key));
						const subset_entry* se = (const subset_entry*)df_array_at(&subsets, (size_t)s_idx);
						const size_t* idx_p = (const size_t*)se->indices.p;
						for (size_t m = 0; m < se->indices.count; ++m)
						{
							cand->count += t_arr[idx_p[m]].count;
						}
					}
				}
			}

			(void)df_array_sort(&candidates, cmp_collapse_candidate, NULL);
			if (covered != NULL)
			{
				memset(covered, 0, n * sizeof(bool));
			}

			for (size_t c = 0; c < candidates.count; ++c)
			{
				const collapse_candidate* cand = (const collapse_candidate*)df_array_at(&candidates, c);
				const subset_entry* se = (const subset_entry*)df_array_at(&subsets, cand->subset_idx);
				const size_t* idx_p = (const size_t*)se->indices.p;
				bool overlaps = false;

				if (covered != NULL)
				{
					for (size_t m = 0; m < se->indices.count; ++m)
					{
						if (covered[idx_p[m]])
						{
							overlaps = true;
							break;
						}
					}
				}
				if (overlaps)
				{
					continue;
				}
				if (covered != NULL)
				{
					for (size_t m = 0; m < se->indices.count; ++m)
					{
						covered[idx_p[m]] = true;
					}
				}

				df_visit_place_tally* pushed = (df_visit_place_tally*)df_array_push(&collapsed);
				if (pushed != NULL)
				{
					*pushed = t_arr[cand->index];
					pushed->count = cand->count;
				}
			}
			continue;
		}

		df_visit_place_tally* pushed = (df_visit_place_tally*)df_array_push(&collapsed);
		if (pushed != NULL)
		{
			*pushed = merged;
		}
	}

	df_array_free(&candidates);
	df_array_free(&group_members);
	df_hash_free(&processed);
	for (size_t s = 0; s < subsets.count; ++s)
	{
		df_array_free(&((subset_entry*)df_array_at(&subsets, s))->indices);
	}
	df_array_free(&subsets);
	df_hash_free(&subset_hash);
	dd_arena_free(&scratch);

	df_array_free(tallies);
	*tallies = collapsed;
	return true;
}

static dd_string place_label(const df_visit_place_tally* t, df_location_qualification level, dd_slice_u8 out)
{
	df_location loc = df_location_empty();
	loc.place = t->place;
	loc.state = t->state;
	loc.country = t->country;
	loc.flags = (uint32_t)level;
	return df_qualified_name(&loc, out);
}

static void qualify_place_names(df_array* tallies)
{
	static const df_location_qualification levels[3] = {
		DF_LOCATION_QUAL_NAME,
		DF_LOCATION_QUAL_NAME_COUNTRY,
		DF_LOCATION_QUAL_NAME_REGION_COUNTRY,
	};

	df_visit_place_tally* arr = (df_visit_place_tally*)tallies->p;
	char label_buf[DF_NAME_CAP];
	char other_buf[DF_NAME_CAP];

	for (size_t i = 0; i < tallies->count; ++i)
	{
		df_visit_place_tally* tally = &arr[i];
		place_label(tally, levels[2], dd_slice_of(tally->name, sizeof tally->name));

		for (size_t lv = 0; lv < 3; ++lv)
		{
			const dd_string label = place_label(tally, levels[lv], dd_slice_of(label_buf, sizeof label_buf));
			bool collides = false;

			for (size_t j = 0; j < tallies->count; ++j)
			{
				if (j == i)
				{
					continue;
				}
				const dd_string other = place_label(&arr[j], levels[lv], dd_slice_of(other_buf, sizeof other_buf));
				if (txt_icmp(label, other) == 0)
				{
					collides = true;
					break;
				}
			}

			if (!collides)
			{
				df_text_copy(dd_slice_of(tally->name, sizeof tally->name), label);
				break;
			}
		}
	}
}

typedef struct bucket_entry
{
	int32_t lat;
	int32_t lon;
	df_array members; /* size_t */
} bucket_entry;

static uint64_t bucket_hash(int32_t lat, int32_t lon)
{
	const uint64_t k = ((uint64_t)(uint32_t)lat << 32) | (uint64_t)(uint32_t)lon;
	return k == 0 ? UINT64_C(0x9e3779b97f4a7c15) : k;
}

static int32_t cmp_bucket_desc(void* ctx, const void* a, const void* b)
{
	const df_array* buckets = (const df_array*)ctx;
	const size_t ia = *(const size_t*)a;
	const size_t ib = *(const size_t*)b;
	const bucket_entry* ba = (const bucket_entry*)df_array_at(buckets, ia);
	const bucket_entry* bb = (const bucket_entry*)df_array_at(buckets, ib);
	if (ba->members.count != bb->members.count)
	{
		return ba->members.count > bb->members.count ? -1 : 1;
	}
	if (ba->lat != bb->lat)
	{
		return ba->lat < bb->lat ? -1 : 1;
	}
	if (ba->lon != bb->lon)
	{
		return ba->lon < bb->lon ? -1 : 1;
	}
	return 0;
}

static int32_t cmp_u32_asc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint32_t l = *(const uint32_t*)a;
	const uint32_t r = *(const uint32_t*)b;
	return l < r ? -1 : (l > r ? 1 : 0);
}

static int32_t cmp_tally_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_visit_place_tally* l = (const df_visit_place_tally*)a;
	const df_visit_place_tally* r = (const df_visit_place_tally*)b;
	return l->count > r->count ? -1 : (l->count < r->count ? 1 : 0);
}

enum
{
	DF_AVERAGE_DAYS_PER_MONTH = 30
};

static int32_t median_gap_days(const df_array* sorted_days)
{
	if (sorted_days->count < 2)
	{
		return 0;
	}

	df_array gaps;
	df_array_init(&gaps, sizeof(uint32_t));
	(void)df_array_reserve(&gaps, sorted_days->count - 1);

	const uint32_t* d = (const uint32_t*)sorted_days->p;
	for (size_t i = 1; i < sorted_days->count; ++i)
	{
		uint32_t* g = (uint32_t*)df_array_push(&gaps);
		if (g != NULL)
		{
			*g = d[i] - d[i - 1];
		}
	}

	(void)df_array_sort(&gaps, cmp_u32_asc, NULL);
	const int32_t res = gaps.count > 0 ? (int32_t)*(const uint32_t*)df_array_at(&gaps, gaps.count / 2) : 0;
	df_array_free(&gaps);
	return res;
}

typedef struct visit_candidate
{
	int32_t cluster;
	size_t begin;
	size_t end;
	uint32_t first_days;
	uint32_t last_days;
	uint32_t count;
	uint32_t active_days;
	uint32_t active_months;
	uint32_t gap_before;
	uint32_t gap_after;
	int32_t gap_threshold;
	double score;
	bool is_era;
} visit_candidate;

static int32_t cmp_candidate_score_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const visit_candidate* l = (const visit_candidate*)a;
	const visit_candidate* r = (const visit_candidate*)b;
	return l->score > r->score ? -1 : (l->score < r->score ? 1 : 0);
}

static int32_t cmp_candidate_chrono(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const visit_candidate* l = (const visit_candidate*)a;
	const visit_candidate* r = (const visit_candidate*)b;
	if (l->first_days != r->first_days)
	{
		return l->first_days < r->first_days ? -1 : 1;
	}
	return l->last_days < r->last_days ? -1 : (l->last_days > r->last_days ? 1 : 0);
}

typedef struct attr_cache_entry
{
	df_attribution_cell cell;
	df_located_place resolved;
} attr_cache_entry;

/* ---- Public API ---------------------------------------------------------------------------------------------- */

const df_visit_timeline* df_compute_visits(const df_visit_request* request, df_location_cache* locations)
{
	df_visit_timeline* result = visit_timeline_create();
	if (result == NULL)
	{
		return NULL;
	}

	const df_visit_sample* samples = (const df_visit_sample*)request->samples.p;
	const size_t sample_count = request->samples.count;
	result->sample_count = (uint32_t)sample_count;

	df_array usable;
	df_array_init(&usable, sizeof(size_t));
	(void)df_array_reserve(&usable, sample_count);

	dd_arena memo_arena;
	dd_arena_init_growable(&memo_arena, df_alloc(), 4096);
	df_array memo_entries;
	df_array_init(&memo_entries, sizeof(name_memo_entry));
	df_hash memo_hash;
	df_hash_init(&memo_hash);

	for (size_t i = 0; i < sample_count; ++i)
	{
		if ((i & 0xffu) == 0 && request_is_cancelled(request))
		{
			df_array_free(&usable);
			df_array_free(&memo_entries);
			df_hash_free(&memo_hash);
			dd_arena_free(&memo_arena);
			return result;
		}
		const df_visit_sample* s = &samples[i];
		const bool has_location = df_gps_is_valid(s->coordinate) || s->place.len != 0 || s->state.len != 0 ||
		                          s->country.len != 0;

		if (s->days == 0)
		{
			++result->undated_count;
		}
		else if (!has_location)
		{
			++result->unlocated_count;
		}
		else
		{
			++result->located_count;
		}

		if (has_location)
		{
			size_t* p = (size_t*)df_array_push(&usable);
			if (p != NULL)
			{
				*p = i;
			}
		}
	}

	/* Place breakdown */
	{
		df_hash keys;
		df_hash_init(&keys);
		df_array attr_entries;
		df_array_init(&attr_entries, sizeof(attr_cache_entry));
		df_hash attr_hash;
		df_hash_init(&attr_hash);

		const size_t* usable_p = (const size_t*)usable.p;
		for (size_t ui = 0; ui < usable.count; ++ui)
		{
			if ((ui & 0xffu) == 0 && request_is_cancelled(request))
			{
				df_hash_free(&keys);
				df_array_free(&attr_entries);
				df_hash_free(&attr_hash);
				df_array_free(&usable);
				df_array_free(&memo_entries);
				df_hash_free(&memo_hash);
				dd_arena_free(&memo_arena);
				return result;
			}

			const df_visit_sample* s = &samples[usable_p[ui]];
			dd_string place = s->place;
			dd_string state = s->state;
			dd_string country = s->country;

			if (df_gps_is_valid(s->coordinate) && (place.len == 0 || state.len == 0 || country.len == 0))
			{
				const df_attribution_cell cell = df_attribution_cell_from_gps(s->coordinate);
				const uint64_t ch = df_hash_combine((uint64_t)(uint32_t)cell.lat + 1, (uint64_t)(uint32_t)cell.lon + 1);
				uint64_t a_idx = 0;
				df_located_place resolved = {0};
				bool found_attr = false;
				if (df_hash_get(&attr_hash, ch, &a_idx))
				{
					const attr_cache_entry* ae = (const attr_cache_entry*)df_array_at(&attr_entries, (size_t)a_idx);
					if (df_attribution_cell_cmp(ae->cell, cell) == 0)
					{
						resolved = ae->resolved;
						found_attr = true;
					}
				}
				if (!found_attr)
				{
					resolved = df_location_cache_find_attributed(locations, s->coordinate.latitude,
					                                             s->coordinate.longitude, NULL);
					if (locations != NULL && df_location_cache_is_index_loaded(locations))
					{
						attr_cache_entry* ae = (attr_cache_entry*)df_array_push(&attr_entries);
						if (ae != NULL)
						{
							ae->cell = cell;
							ae->resolved = resolved;
							(void)df_hash_put(&attr_hash, ch, (uint64_t)(attr_entries.count - 1));
						}
					}
				}

				if (place.len == 0)
				{
					place = resolved.place.place;
				}
				if (state.len == 0)
				{
					state = resolved.place.state;
				}
				if (country.len == 0)
				{
					country = resolved.place.country;
				}
			}

			if (place.len == 0 && state.len == 0 && country.len == 0)
			{
				continue;
			}

			const uint64_t key = place_identity_hash(place, state, country);
			uint64_t t_idx = 0;
			if (df_hash_get(&keys, key, &t_idx))
			{
				df_visit_place_tally* existing = (df_visit_place_tally*)df_array_at(&result->places, (size_t)t_idx);
				++existing->count;
				continue;
			}

			df_visit_place_tally* tally = (df_visit_place_tally*)df_array_push(&result->places);
			if (tally != NULL)
			{
				memset(tally, 0, sizeof *tally);
				tally->place = place;
				tally->state = state;
				tally->country = country;
				tally->count = 1;
				(void)df_hash_put(&keys, key, (uint64_t)(result->places.count - 1));
			}
		}

		df_hash_free(&keys);
		df_array_free(&attr_entries);
		df_hash_free(&attr_hash);

		if (!collapse_subsumed_places(&result->places, request))
		{
			df_array_free(&usable);
			df_array_free(&memo_entries);
			df_hash_free(&memo_hash);
			dd_arena_free(&memo_arena);
			return result;
		}

		(void)df_array_sort(&result->places, cmp_tally_desc, NULL);
		if (result->places.count > DF_VISIT_MAX_PLACES)
		{
			result->places.count = DF_VISIT_MAX_PLACES;
		}
		qualify_place_names(&result->places);
	}

	if (usable.count < DF_VISIT_MIN_NODE_ITEMS)
	{
		df_array_free(&usable);
		df_array_free(&memo_entries);
		df_hash_free(&memo_hash);
		dd_arena_free(&memo_arena);
		return result;
	}

	/* 2. Cluster */
	df_array clusters;
	df_array_init(&clusters, sizeof(visit_cluster));
	df_array buckets;
	df_array_init(&buckets, sizeof(bucket_entry));
	df_hash bucket_map;
	df_hash_init(&bucket_map);
	df_hash text_clusters;
	df_hash_init(&text_clusters);

	const size_t* usable_p = (const size_t*)usable.p;
	for (size_t ui = 0; ui < usable.count; ++ui)
	{
		const size_t i = usable_p[ui];
		const df_visit_sample* s = &samples[i];

		if (df_gps_is_valid(s->coordinate))
		{
			const int32_t lat = (int32_t)llround(s->coordinate.latitude / DF_VISIT_BUCKET_DEGREES);
			const int32_t lon = (int32_t)llround(s->coordinate.longitude / DF_VISIT_BUCKET_DEGREES);
			const uint64_t bh = bucket_hash(lat, lon);
			uint64_t b_idx = 0;
			bucket_entry* be = NULL;
			if (df_hash_get(&bucket_map, bh, &b_idx))
			{
				be = (bucket_entry*)df_array_at(&buckets, (size_t)b_idx);
			}
			else
			{
				be = (bucket_entry*)df_array_push(&buckets);
				if (be != NULL)
				{
					be->lat = lat;
					be->lon = lon;
					df_array_init(&be->members, sizeof(size_t));
					(void)df_hash_put(&bucket_map, bh, (uint64_t)(buckets.count - 1));
				}
			}
			if (be != NULL)
			{
				size_t* mp = (size_t*)df_array_push(&be->members);
				if (mp != NULL)
				{
					*mp = i;
				}
			}
		}
		else
		{
			const uint64_t key = place_identity_hash(s->place, s->state, s->country);
			uint64_t c_idx = 0;
			if (df_hash_get(&text_clusters, key, &c_idx))
			{
				visit_cluster* c = (visit_cluster*)df_array_at(&clusters, (size_t)c_idx);
				size_t* mp = (size_t*)df_array_push(&c->members);
				if (mp != NULL)
				{
					*mp = i;
				}
			}
			else
			{
				visit_cluster* c = (visit_cluster*)df_array_push(&clusters);
				if (c != NULL)
				{
					visit_cluster_init(c);
					const resolved_name resolved = resolve_stored_name(s, locations, &memo_entries, &memo_hash,
					                                                   &memo_arena);
					df_text_copy(dd_slice_of(c->name, sizeof c->name), df_cs(resolved.name));
					c->named = c->name[0] != 0;
					size_t* mp = (size_t*)df_array_push(&c->members);
					if (mp != NULL)
					{
						*mp = i;
					}
					(void)df_hash_put(&text_clusters, key, (uint64_t)(clusters.count - 1));
				}
			}
		}
	}

	df_array ordered_buckets;
	df_array_init(&ordered_buckets, sizeof(size_t));
	(void)df_array_reserve(&ordered_buckets, buckets.count);
	for (size_t i = 0; i < buckets.count; ++i)
	{
		size_t* p = (size_t*)df_array_push(&ordered_buckets);
		if (p != NULL)
		{
			*p = i;
		}
	}
	(void)df_array_sort(&ordered_buckets, cmp_bucket_desc, &buckets);

	const size_t first_coord_cluster = clusters.count;
	const size_t* ob_p = (const size_t*)ordered_buckets.p;

	for (size_t oi = 0; oi < ordered_buckets.count; ++oi)
	{
		const bucket_entry* b = (const bucket_entry*)df_array_at(&buckets, ob_p[oi]);
		const size_t* bm = (const size_t*)b->members.p;
		coordinate_sum bucket_coordinates;
		memset(&bucket_coordinates, 0, sizeof bucket_coordinates);

		for (size_t k = 0; k < b->members.count; ++k)
		{
			coordinate_sum_add(&bucket_coordinates, samples[bm[k]].coordinate);
		}

		const df_gps centre = coordinate_sum_mean(&bucket_coordinates, samples[bm[0]].coordinate);
		bool merged = false;

		for (size_t c = first_coord_cluster; c < clusters.count; ++c)
		{
			visit_cluster* cl = (visit_cluster*)df_array_at(&clusters, c);
			if (df_gps_distance_km(cl->centre, centre) <= DF_VISIT_CLUSTER_MERGE_KM)
			{
				coordinate_sum_merge(&cl->coordinates, &bucket_coordinates);
				cl->coord_count += (uint32_t)b->members.count;
				cl->centre = coordinate_sum_mean(&cl->coordinates, cl->centre);
				(void)df_array_append(&cl->members, df_array_bytes(&b->members));
				merged = true;
				break;
			}
		}

		if (merged || clusters.count >= DF_VISIT_MAX_CLUSTERS)
		{
			continue;
		}

		visit_cluster* nc = (visit_cluster*)df_array_push(&clusters);
		if (nc != NULL)
		{
			visit_cluster_init(nc);
			nc->coordinates = bucket_coordinates;
			nc->coord_count = (uint32_t)b->members.count;
			nc->centre = centre;
			(void)df_array_append(&nc->members, df_array_bytes(&b->members));
		}
	}

	df_array_free(&ordered_buckets);
	for (size_t i = 0; i < buckets.count; ++i)
	{
		df_array_free(&((bucket_entry*)df_array_at(&buckets, i))->members);
	}
	df_array_free(&buckets);
	df_hash_free(&bucket_map);
	df_hash_free(&text_clusters);

	/* Name each coordinate cluster once */
	for (size_t c = first_coord_cluster; c < clusters.count; ++c)
	{
		visit_cluster* cluster = (visit_cluster*)df_array_at(&clusters, c);
		if (!df_gps_is_valid(cluster->centre))
		{
			continue;
		}

		const size_t* cm = (const size_t*)cluster->members.p;
		for (size_t k = 0; k < cluster->members.count; ++k)
		{
			const size_t idx = cm[k];
			if (samples[idx].place.len != 0)
			{
				const resolved_name resolved = resolve_stored_name(&samples[idx], locations, &memo_entries, &memo_hash,
				                                                   &memo_arena);
				df_text_copy(dd_slice_of(cluster->name, sizeof cluster->name), df_cs(resolved.name));
				cluster->named = cluster->name[0] != 0;
				cluster->anchor = resolved.anchor;
				break;
			}
		}

		if (!cluster->named && locations != NULL && df_location_cache_is_index_loaded(locations))
		{
			const df_located_place resolved = df_location_cache_find_attributed(locations, cluster->centre.latitude,
			                                                                    cluster->centre.longitude, NULL);
			if (df_located_place_is_located(&resolved) && resolved.distance_km <= DF_VISIT_CLUSTER_MERGE_KM)
			{
				df_qualified_name(&resolved.place, dd_slice_of(cluster->name, sizeof cluster->name));
				cluster->named = cluster->name[0] != 0;
				cluster->anchor = resolved.place.position;
			}
		}

		if (!cluster->named)
		{
			df_text_copy(dd_slice_of(cluster->name, sizeof cluster->name), df_tt(DF_T_LOCATION_REMOTE));
		}
	}

	/* 3. Segment and 5. classify eras */
	df_array candidates;
	df_array_init(&candidates, sizeof(visit_candidate));
	df_array cluster_day_counts;
	df_array_init(&cluster_day_counts, sizeof(size_t));
	(void)df_array_reserve(&cluster_day_counts, clusters.count);

	df_array days;
	df_array_init(&days, sizeof(uint32_t));
	const double located = (double)result->located_count;
	const dd_string intent_place = df_text_of(dd_view_of(request->intent_place, sizeof request->intent_place));

	for (size_t c = 0; c < clusters.count; ++c)
	{
		const visit_cluster* cluster = (const visit_cluster*)df_array_at(&clusters, c);
		df_array_clear(&days);
		const size_t* cm = (const size_t*)cluster->members.p;
		for (size_t k = 0; k < cluster->members.count; ++k)
		{
			const uint32_t d = samples[cm[k]].days;
			if (d != 0)
			{
				uint32_t* dp = (uint32_t*)df_array_push(&days);
				if (dp != NULL)
				{
					*dp = d;
				}
			}
		}
		(void)df_array_sort(&days, cmp_u32_asc, NULL);

		size_t* cdc = (size_t*)df_array_push(&cluster_day_counts);
		if (cdc != NULL)
		{
			*cdc = days.count;
		}

		if (days.count == 0)
		{
			continue;
		}

		const uint32_t* d_arr = (const uint32_t*)days.p;
		const int32_t threshold = df_clamp_i32(3 * median_gap_days(&days), DF_VISIT_GAP_MIN_DAYS,
		                                       DF_VISIT_GAP_MAX_DAYS);

		const double cluster_span = (double)(d_arr[days.count - 1] - d_arr[0]);
		const double cluster_share = (double)days.count / (located > 1.0 ? located : 1.0);
		uint32_t cluster_months = 1u;

		for (size_t d = 1; d < days.count; ++d)
		{
			if (d_arr[d] / DF_AVERAGE_DAYS_PER_MONTH != d_arr[d - 1] / DF_AVERAGE_DAYS_PER_MONTH)
			{
				++cluster_months;
			}
		}

		const double span_months = cluster_span / (double)DF_AVERAGE_DAYS_PER_MONTH;
		const bool is_era = cluster_span > (double)DF_VISIT_ERA_MIN_SPAN_DAYS &&
		                    ((double)cluster_months / (span_months > 1.0 ? span_months : 1.0)) >
		                        DF_VISIT_ERA_MONTH_OCCUPANCY &&
		                    cluster_share > DF_VISIT_ERA_COLLECTION_SHARE;

		if (is_era)
		{
			if (intent_place.len == 0 || txt_icmp(df_cs(cluster->name), intent_place) != 0)
			{
				continue;
			}

			visit_candidate era;
			memset(&era, 0, sizeof era);
			era.cluster = (int32_t)c;
			era.first_days = d_arr[0];
			era.last_days = d_arr[days.count - 1];
			era.count = (uint32_t)days.count;
			era.active_months = cluster_months;
			era.gap_threshold = threshold;
			era.active_days = 1;

			for (size_t d = 1; d < days.count; ++d)
			{
				if (d_arr[d] != d_arr[d - 1])
				{
					++era.active_days;
				}
			}

			era.is_era = true;
			visit_candidate* pushed = (visit_candidate*)df_array_push(&candidates);
			if (pushed != NULL)
			{
				*pushed = era;
			}
			continue;
		}

		size_t run_begin = 0;
		const size_t first_candidate = candidates.count;

		for (size_t i = 1; i <= days.count; ++i)
		{
			const bool split = i == days.count || (int32_t)(d_arr[i] - d_arr[i - 1]) > threshold;
			if (!split)
			{
				continue;
			}

			visit_candidate cand;
			memset(&cand, 0, sizeof cand);
			cand.cluster = (int32_t)c;
			cand.begin = run_begin;
			cand.end = i;
			cand.first_days = d_arr[run_begin];
			cand.last_days = d_arr[i - 1];
			cand.count = (uint32_t)(i - run_begin);
			cand.gap_threshold = threshold;
			cand.active_days = 1;
			cand.active_months = 1;

			for (size_t d = run_begin + 1; d < i; ++d)
			{
				if (d_arr[d] != d_arr[d - 1])
				{
					++cand.active_days;
				}
				if (d_arr[d] / DF_AVERAGE_DAYS_PER_MONTH != d_arr[d - 1] / DF_AVERAGE_DAYS_PER_MONTH)
				{
					++cand.active_months;
				}
			}

			if (candidates.count > first_candidate)
			{
				visit_candidate* prev = (visit_candidate*)df_array_last(&candidates);
				const uint32_t gap = cand.first_days - prev->last_days;
				prev->gap_after = gap;
				cand.gap_before = gap;
			}

			visit_candidate* pushed = (visit_candidate*)df_array_push(&candidates);
			if (pushed != NULL)
			{
				*pushed = cand;
			}
			run_begin = i;
		}
	}

	df_array_free(&days);

	if (candidates.count == 0)
	{
		df_array_free(&candidates);
		df_array_free(&cluster_day_counts);
		for (size_t c = 0; c < clusters.count; ++c)
		{
			visit_cluster_free((visit_cluster*)df_array_at(&clusters, c));
		}
		df_array_free(&clusters);
		df_array_free(&usable);
		df_array_free(&memo_entries);
		df_hash_free(&memo_hash);
		dd_arena_free(&memo_arena);
		return result;
	}

	/* 4. Score */
	for (size_t i = 0; i < candidates.count; ++i)
	{
		visit_candidate* cand = (visit_candidate*)df_array_at(&candidates, i);
		const double span_days = (double)(cand->last_days - cand->first_days);
		const double cluster_count = (double)*(const size_t*)df_array_at(&cluster_day_counts, (size_t)cand->cluster);
		const double threshold = (double)df_max_i32(1, cand->gap_threshold);

		const double density = (double)cand->count / (double)(cand->active_days > 1u ? cand->active_days : 1u);
		const uint32_t neighbour = cand->gap_before == 0 ? cand->gap_after
		                                                 : (cand->gap_after == 0 ? cand->gap_before
		                                                                         : (cand->gap_before < cand->gap_after
		                                                                                ? cand->gap_before
		                                                                                : cand->gap_after));
		const double sep_raw = (double)neighbour / (threshold * 4.0);
		const double separation = neighbour == 0 ? 1.0 : (sep_raw < 1.0 ? sep_raw : 1.0);
		const double rarity_raw = cluster_count / (located > 1.0 ? located : 1.0);
		const double rarity = 1.0 - (rarity_raw < 1.0 ? rarity_raw : 1.0);

		cand->score = DF_VISIT_WEIGHT_ITEMS * log(1.0 + (double)cand->count) +
		              DF_VISIT_WEIGHT_SPAN * log(1.0 + span_days) + DF_VISIT_WEIGHT_DENSITY * density +
		              DF_VISIT_WEIGHT_SEPARATION * separation + DF_VISIT_WEIGHT_RARITY * rarity;
	}

	/* 7. Select */
	(void)df_array_sort(&candidates, cmp_candidate_score_desc, NULL);

	const uint32_t share_min = (uint32_t)(located * DF_VISIT_MIN_NODE_SHARE);
	const uint32_t min_items = share_min > DF_VISIT_MIN_NODE_ITEMS ? share_min : DF_VISIT_MIN_NODE_ITEMS;

	df_array selected;
	df_array_init(&selected, sizeof(visit_candidate));
	(void)df_array_reserve(&selected, DF_VISIT_MAX_NODES);

	for (size_t i = 0; i < candidates.count; ++i)
	{
		if (selected.count >= DF_VISIT_MAX_NODES)
		{
			break;
		}
		const visit_candidate* cand = (const visit_candidate*)df_array_at(&candidates, i);
		if (cand->count < min_items)
		{
			continue;
		}
		visit_candidate* pushed = (visit_candidate*)df_array_push(&selected);
		if (pushed != NULL)
		{
			*pushed = *cand;
		}
	}

	if (selected.count < 3)
	{
		df_array_clear(&selected);
		for (size_t i = 0; i < candidates.count; ++i)
		{
			if (selected.count >= DF_VISIT_MAX_NODES)
			{
				break;
			}
			const visit_candidate* cand = (const visit_candidate*)df_array_at(&candidates, i);
			visit_candidate* pushed = (visit_candidate*)df_array_push(&selected);
			if (pushed != NULL)
			{
				*pushed = *cand;
			}
		}
	}

	(void)df_array_sort(&selected, cmp_candidate_chrono, NULL);

	for (size_t i = 1; i < selected.count;)
	{
		visit_candidate* prev = (visit_candidate*)df_array_at(&selected, i - 1);
		const visit_candidate* cur = (const visit_candidate*)df_array_at(&selected, i);

		if (prev->cluster == cur->cluster && (int32_t)(cur->first_days - prev->last_days) < prev->gap_threshold)
		{
			const uint32_t shared_day = cur->first_days == prev->last_days ? 1u : 0u;
			const uint32_t shared_month = (cur->first_days / DF_AVERAGE_DAYS_PER_MONTH ==
			                               prev->last_days / DF_AVERAGE_DAYS_PER_MONTH)
			                                  ? 1u
			                                  : 0u;

			if (cur->last_days > prev->last_days)
			{
				prev->last_days = cur->last_days;
			}
			prev->count += cur->count;
			prev->active_days += cur->active_days - shared_day;
			prev->active_months += cur->active_months - shared_month;
			if (cur->score > prev->score)
			{
				prev->score = cur->score;
			}
			df_array_remove(&selected, i);
		}
		else
		{
			++i;
		}
	}

	/* 8. Publish */
	uint32_t covered = 0;
	for (size_t i = 0; i < selected.count; ++i)
	{
		covered += ((const visit_candidate*)df_array_at(&selected, i))->count;
	}

	(void)df_array_reserve(&result->nodes, selected.count);

	for (size_t i = 0; i < selected.count; ++i)
	{
		const visit_candidate* cand = (const visit_candidate*)df_array_at(&selected, i);
		const visit_cluster* cluster = (const visit_cluster*)df_array_at(&clusters, (size_t)cand->cluster);

		df_visit_node* node = (df_visit_node*)df_array_push(&result->nodes);
		if (node == NULL)
		{
			continue;
		}
		memset(node, 0, sizeof *node);
		df_text_copy(dd_slice_of(node->name, sizeof node->name), df_cs(cluster->name));
		node->first = (int64_t)txt_date_from_days(cand->first_days).intervals;
		node->last = (int64_t)txt_date_from_days(cand->last_days).intervals;
		node->count = cand->count;
		node->active_days = cand->active_days;
		node->centre = df_gps_is_valid(cluster->anchor) ? cluster->anchor : cluster->centre;
		node->named = cluster->named;
		node->score = cand->score;
		node->cluster = cand->cluster;
		node->kind = cand->is_era ? DF_VISIT_KIND_ERA : DF_VISIT_KIND_VISIT;

		double furthest = 0.0;
		bool any_gps = false;
		const size_t* cm = (const size_t*)cluster->members.p;

		for (size_t k = 0; k < cluster->members.count; ++k)
		{
			const df_visit_sample* s = &samples[cm[k]];
			if (s->days < cand->first_days || s->days > cand->last_days)
			{
				continue;
			}
			if (!df_gps_is_valid(s->coordinate) || !df_gps_is_valid(node->centre))
			{
				continue;
			}
			any_gps = true;
			const double d = df_gps_distance_km(node->centre, s->coordinate);
			if (d > furthest)
			{
				furthest = d;
			}
		}

		if (any_gps)
		{
			const double detent = df_location_distance_at_detent(df_location_distance_detent_at_least(furthest));
			node->radius_km = furthest > detent ? furthest : detent;
		}
		else
		{
			node->radius_km = 0.0;
		}
	}

	result->publish = result->nodes.count >= 2 && (double)covered >= located * DF_VISIT_PUBLISH_COVERAGE;

	df_array_free(&selected);
	df_array_free(&candidates);
	df_array_free(&cluster_day_counts);
	for (size_t c = 0; c < clusters.count; ++c)
	{
		visit_cluster_free((visit_cluster*)df_array_at(&clusters, c));
	}
	df_array_free(&clusters);
	df_array_free(&usable);
	df_array_free(&memo_entries);
	df_hash_free(&memo_hash);
	dd_arena_free(&memo_arena);
	return result;
}

dd_string df_visit_node_dates(const df_visit_node* node, dd_slice_u8 out)
{
	const txt_date first_dt = {(uint64_t)node->first};
	const txt_date last_dt = {(uint64_t)node->last};
	const txt_day first = txt_date_to_day(first_dt);
	const txt_day last = txt_date_to_day(last_dt);
	char buf[64];

	if (first.year != last.year)
	{
		snprintf(buf, sizeof buf, "%" PRId32 "-%" PRId32, first.year, last.year);
		return df_text_copy(out, df_cs(buf));
	}

	if (first.month == last.month)
	{
		const dd_string mon = txt_month_short_name(txt_words_english(), first.month, false);
		snprintf(buf, sizeof buf, "%.*s %" PRId32, (int)mon.len, (const char*)mon.p, first.year);
		return df_text_copy(out, df_cs(buf));
	}

	snprintf(buf, sizeof buf, "%" PRId32, first.year);
	return df_text_copy(out, df_cs(buf));
}

static void apply_visit_location(df_search* search, df_gps centre, dd_string name, bool named, double radius_km)
{
	df_search_clear_term_type(search, DF_SEARCH_TERM_LOCATION);
	df_search_clear_term_type(search, DF_SEARCH_TERM_AREA);

	if (named && name.len != 0)
	{
		(void)df_search_add_location_name(search, name, DF_LOCATION_LEVEL_ANY);
		df_search_set_place_distance(search, radius_km);
	}
	else if (df_gps_is_valid(centre))
	{
		(void)df_search_add_location_coord(search, centre, radius_km);
	}
}

df_search df_visit_node_search(const df_search* current, const df_visit_node* node)
{
	df_search search = *current;
	const dd_string name = df_text_of(dd_view_of(node->name, sizeof node->name));
	apply_visit_location(&search, node->centre, name, node->named, node->radius_km);

	df_search_clear_term_type(&search, DF_SEARCH_TERM_DATE);
	const txt_date first_dt = {(uint64_t)node->first};
	const txt_date last_dt = {(uint64_t)node->last};
	(void)df_search_add_date_range(&search, txt_date_to_day(first_dt), txt_date_to_day(last_dt),
	                               DF_DATE_PARTS_ORIGINAL);
	return search;
}

df_search df_visit_place_search(const df_search* current, const df_visit_place_tally* place)
{
	df_search search = *current;
	df_search_clear_term_type(&search, DF_SEARCH_TERM_LOCATION);
	df_search_clear_term_type(&search, DF_SEARCH_TERM_AREA);

	if (place->place.len != 0)
	{
		(void)df_search_add_location_name(&search, place->place, DF_LOCATION_LEVEL_PLACE);
	}
	if (place->state.len != 0)
	{
		(void)df_search_add_location_name(&search, place->state, DF_LOCATION_LEVEL_STATE);
	}
	if (place->country.len != 0)
	{
		(void)df_search_add_location_name(&search, place->country, DF_LOCATION_LEVEL_COUNTRY);
	}
	return search;
}

dd_string df_visit_place_detail(const df_visit_place_tally* place, dd_slice_u8 out)
{
	df_location loc = df_location_empty();
	loc.place = place->place;
	loc.state = place->state;
	loc.country = place->country;
	loc.flags = (uint32_t)DF_LOCATION_QUAL_NAME_REGION_COUNTRY;
	return df_qualified_name(&loc, out);
}

bool df_is_visit_node_selected(const df_search* current, const df_visit_node* node)
{
	int32_t dates = 0;
	bool place = false;
	const txt_date first_dt = {(uint64_t)node->first};
	const txt_date last_dt = {(uint64_t)node->last};
	const txt_day first_day = txt_date_to_day(first_dt);
	const txt_day last_day = txt_date_to_day(last_dt);
	const dd_string node_name = df_text_of(dd_view_of(node->name, sizeof node->name));

	for (size_t i = 0; i < current->term_count; ++i)
	{
		const df_search_term* t = &current->terms[i];
		if (t->type == DF_SEARCH_TERM_DATE && t->date_val.target == DF_DATE_PARTS_ORIGINAL)
		{
			const txt_day bound = t->modifiers.greater_than ? first_day : last_day;
			if (t->date_val.year == bound.year && t->date_val.month == bound.month && t->date_val.day == bound.day)
			{
				++dates;
			}
		}
		else if (t->type == DF_SEARCH_TERM_LOCATION)
		{
			if (node->named)
			{
				place = txt_icmp(t->text, node_name) == 0;
			}
			else
			{
				place = df_gps_is_valid(t->coord_val) && df_gps_equal(t->coord_val, node->centre);
			}
		}
	}

	return place && dates == 2;
}
