// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Builds what the Explore view shows from a detached copy of the collection - the timeline's
// days, weeks, months and years, back to its oldest dated item with the older years apart, the trips
// found in it and the places they were to, the calendar's dates and the years they come back in, and
// the globe's clusters - and the searches each part opens, made from the predicates that counted it.
// Also names a map area and makes its search, for the sidebar globe and Explore's alike.

#include "model_explore.h"

#include "files.h"
#include "libdesktop/text/compare.h"
#include "model_items.h"
#include "model_locations.h"

#include <math.h>

/* ---- Representatives and dates ------------------------------------------------------------------------------- */

void df_explore_representative_consider(df_explore_representative* self, dd_string candidate, uint8_t candidate_rank)
{
	if (df_should_replace_thumbnail_representative(candidate, candidate_rank, self->path, self->rank))
	{
		self->path = df_intern(candidate);
		self->rank = candidate_rank;
	}
}

uint32_t df_explore_day(int32_t year, int32_t month, int32_t day)
{
	txt_day d;
	memset(&d, 0, sizeof d);
	d.year = year;
	d.month = month;
	d.day = day;
	return txt_date_to_days(txt_date_from_day(d));
}

txt_day df_explore_date(uint32_t day)
{
	return txt_date_to_day(txt_date_from_days(day));
}

bool df_explore_sample_of(const struct df_index_file* file, dd_string path, df_explore_sample* out)
{
	if (file == NULL || file->ft == NULL)
	{
		return false;
	}

	const df_item_metadata* md = file->has_metadata ? &file->metadata : NULL;
	const int64_t taken = df_date_term_keys_of(DF_DATE_PARTS_ORIGINAL, file, md).original;
	const txt_date taken_dt = {(uint64_t)taken};

	memset(out, 0, sizeof *out);
	out->day = df_date_is_valid(taken) ? txt_date_to_days(taken_dt) : 0;
	if (file->ft->group == &df_file_group_photo)
	{
		out->kind = DF_EXPLORE_KIND_PHOTO;
	}
	else if (file->ft->group == &df_file_group_video)
	{
		out->kind = DF_EXPLORE_KIND_VIDEO;
	}
	else
	{
		out->kind = DF_EXPLORE_KIND_OTHER;
	}
	out->rank = df_thumbnail_representative_rank(file, md);
	out->path = df_intern(path);
	out->coordinate = df_gps_empty();
	out->scope = DF_EXPLORE_SCOPE_THEIRS;

	if (md != NULL)
	{
		out->coordinate = md->coordinate;
		out->place = df_interned_text(md->location_place);
		out->state = df_interned_text(md->location_state);
		out->country = df_interned_text(md->location_country);
	}

	return true;
}

bool df_explore_place_same(const df_explore_place* a, const df_explore_place* b)
{
	return a->level == b->level && txt_icmp(a->state, b->state) == 0 && txt_icmp(a->country, b->country) == 0;
}

bool df_explore_face_eq(const df_explore_face* a, const df_explore_face* b)
{
	return a->year == b->year && dd_string_eq(a->path, b->path) && a->area.x == b->area.x && a->area.y == b->area.y &&
	       a->area.width == b->area.width && a->area.height == b->area.height && a->has_frame_ms == b->has_frame_ms &&
	       a->frame_ms == b->frame_ms;
}

/* ---- Companions ---------------------------------------------------------------------------------------------- */

void df_explore_companion_init(df_explore_companion* c)
{
	memset(c, 0, sizeof *c);
	df_array_init(&c->days, sizeof(uint32_t));
}

void df_explore_companion_free(df_explore_companion* c)
{
	df_array_free(&c->days);
	memset(c, 0, sizeof *c);
}

dd_status df_explore_companion_copy(df_explore_companion* dst, const df_explore_companion* src)
{
	dst->name = src->name;
	dst->items = src->items;
	return df_array_copy(&dst->days, &src->days);
}

static int32_t cmp_companion(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_explore_companion* l = (const df_explore_companion*)a;
	const df_explore_companion* r = (const df_explore_companion*)b;
	if (l->items != r->items)
	{
		return l->items > r->items ? -1 : 1;
	}
	return txt_icmp(l->name, r->name);
}

static int32_t cmp_u32(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint32_t l = *(const uint32_t*)a;
	const uint32_t r = *(const uint32_t*)b;
	return l < r ? -1 : (l > r ? 1 : 0);
}

dd_status df_explore_companions(df_explore_held_people_view items, dd_string person, size_t most, df_array* out)
{
	df_hash index_map;
	df_hash_init(&index_map);
	df_hash counted;
	df_hash_init(&counted);

	for (size_t i = 0; i < items.len; ++i)
	{
		const uint32_t day = items.p[i].day;
		df_hash_clear(&counted);

		for (size_t j = 0; j < items.p[i].people.len; ++j)
		{
			const dd_string name = items.p[i].people.p[j];
			if (name.len == 0 || txt_icmp(name, person) == 0)
			{
				continue;
			}
			const uint64_t nh = df_hash_string_nocase(name);
			if (df_hash_get(&counted, nh, NULL))
			{
				continue;
			}
			(void)df_hash_put(&counted, nh, 1);

			uint64_t idx = 0;
			if (!df_hash_get(&index_map, nh, &idx))
			{
				df_explore_companion* c = (df_explore_companion*)df_array_push(out);
				if (c == NULL)
				{
					df_hash_free(&counted);
					df_hash_free(&index_map);
					return DD_NO_MEMORY;
				}
				df_explore_companion_init(c);
				c->name = df_intern(name);
				idx = (uint64_t)(out->count - 1);
				(void)df_hash_put(&index_map, nh, idx);
			}

			df_explore_companion* comp = (df_explore_companion*)df_array_at(out, (size_t)idx);
			++comp->items;
			if (day != 0)
			{
				const uint32_t* last = (const uint32_t*)df_array_last(&comp->days);
				if (last == NULL || *last != day)
				{
					uint32_t* dp = (uint32_t*)df_array_push(&comp->days);
					if (dp != NULL)
					{
						*dp = day;
					}
				}
			}
		}
	}

	df_hash_free(&counted);
	df_hash_free(&index_map);

	(void)df_array_sort(out, cmp_companion, NULL);
	if (out->count > most)
	{
		for (size_t i = most; i < out->count; ++i)
		{
			df_explore_companion_free((df_explore_companion*)df_array_at(out, i));
		}
		out->count = most;
	}

	for (size_t i = 0; i < out->count; ++i)
	{
		df_explore_companion* c = (df_explore_companion*)df_array_at(out, i);
		(void)df_array_sort(&c->days, cmp_u32, NULL);
		if (c->days.count > 1)
		{
			uint32_t* dp = (uint32_t*)c->days.p;
			size_t write_idx = 1;
			for (size_t read_idx = 1; read_idx < c->days.count; ++read_idx)
			{
				if (dp[read_idx] != dp[write_idx - 1])
				{
					dp[write_idx++] = dp[read_idx];
				}
			}
			c->days.count = write_idx;
		}
	}

	return DD_OK;
}

/* ---- Explore model lifecycle & accessors --------------------------------------------------------------------- */

static void explore_model_release_fn(df_shared* s)
{
	df_explore_model* m = (df_explore_model*)(void*)s;
	df_array_free(&m->days);
	df_array_free(&m->day_pictures);
	df_array_free(&m->years);
	df_array_free(&m->months);
	df_array_free(&m->weeks);
	df_array_free(&m->trips);
	df_array_free(&m->year_places);
	df_array_free(&m->located);
	df_array_free(&m->places);
	df_array_free(&m->suggested_days);
	df_array_free(&m->faces);
	for (size_t i = 0; i < m->companions.count; ++i)
	{
		df_explore_companion_free((df_explore_companion*)df_array_at(&m->companions, i));
	}
	df_array_free(&m->companions);
}

static df_explore_model* explore_model_create(void)
{
	df_explore_model* m = (df_explore_model*)(void*)df_shared_alloc(sizeof(df_explore_model), DF_SHARED_EXPLORE_MODEL,
	                                                                explore_model_release_fn);
	if (m == NULL)
	{
		return NULL;
	}
	df_array_init(&m->days, sizeof(df_explore_counts));
	df_array_init(&m->day_pictures, sizeof(df_explore_representative));
	df_array_init(&m->years, sizeof(df_explore_year));
	df_array_init(&m->months, sizeof(df_explore_month));
	df_array_init(&m->weeks, sizeof(df_explore_week));
	df_array_init(&m->trips, sizeof(df_explore_trip));
	df_array_init(&m->year_places, sizeof(df_explore_year_place));
	df_array_init(&m->located, sizeof(df_explore_located));
	df_array_init(&m->places, sizeof(dd_string));
	df_array_init(&m->suggested_days, sizeof(uint32_t));
	df_array_init(&m->faces, sizeof(df_explore_face));
	df_array_init(&m->companions, sizeof(df_explore_companion));
	return m;
}

const df_explore_model* df_explore_model_retain(const df_explore_model* m)
{
	return (const df_explore_model*)(const void*)df_shared_retain(m != NULL ? &m->shared : NULL);
}

void df_explore_model_release(const df_explore_model* m)
{
	df_shared_release(m != NULL ? &m->shared : NULL);
}

df_explore_counts df_explore_model_day_counts(const df_explore_model* m, uint32_t day)
{
	if (day >= m->first_day && day <= m->today && (size_t)(day - m->first_day) < m->days.count)
	{
		return *(const df_explore_counts*)df_array_at(&m->days, (size_t)(day - m->first_day));
	}
	df_explore_counts none = {0, 0, 0};
	return none;
}

df_explore_representative df_explore_model_day_picture(const df_explore_model* m, uint32_t day)
{
	if (day >= m->first_day && day <= m->today && (size_t)(day - m->first_day) < m->day_pictures.count)
	{
		return *(const df_explore_representative*)df_array_at(&m->day_pictures, (size_t)(day - m->first_day));
	}
	df_explore_representative none;
	memset(&none, 0, sizeof none);
	return none;
}

df_explore_counts df_explore_model_span_counts(const df_explore_model* m, uint32_t first, uint32_t last)
{
	df_explore_counts result = {0, 0, 0};
	const uint32_t lo = first > m->first_day ? first : m->first_day;
	const uint32_t hi = last < m->today ? last : m->today;
	for (uint32_t day = lo; day <= hi; ++day)
	{
		const df_explore_counts* dc = (const df_explore_counts*)df_array_at(&m->days, (size_t)(day - m->first_day));
		df_explore_counts_add_counts(&result, dc);
	}
	return result;
}

uint32_t df_explore_model_day_suggested(const df_explore_model* m, uint32_t day)
{
	if (day >= m->first_day && day <= m->today && (size_t)(day - m->first_day) < m->suggested_days.count)
	{
		return *(const uint32_t*)df_array_at(&m->suggested_days, (size_t)(day - m->first_day));
	}
	return 0;
}

uint32_t df_explore_model_span_suggested(const df_explore_model* m, uint32_t first, uint32_t last)
{
	uint32_t result = 0;
	if (m->suggested_days.count == 0)
	{
		return result;
	}
	const uint32_t lo = first > m->first_day ? first : m->first_day;
	const uint32_t hi = last < m->today ? last : m->today;
	for (uint32_t day = lo; day <= hi; ++day)
	{
		result += *(const uint32_t*)df_array_at(&m->suggested_days, (size_t)(day - m->first_day));
	}
	return result;
}

void df_explore_model_located_between(const df_explore_model* m, uint32_t first, uint32_t last, size_t* out_begin,
                                      size_t* out_end)
{
	const df_explore_located* loc = (const df_explore_located*)m->located.p;
	const size_t n = m->located.count;

	size_t lo = 0;
	size_t hi = n;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (loc[mid].day < first)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	const size_t begin = lo;

	lo = begin;
	hi = n;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (loc[mid].day <= last)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	*out_begin = begin;
	*out_end = lo > begin ? lo : begin;
}

void df_explore_request_init(df_explore_request* req)
{
	memset(req, 0, sizeof *req);
	df_array_init(&req->samples, sizeof(df_explore_sample));
	df_array_init(&req->faces, sizeof(df_explore_face));
	df_array_init(&req->companions, sizeof(df_explore_companion));
}

void df_explore_request_free(df_explore_request* req)
{
	df_array_free(&req->samples);
	df_array_free(&req->faces);
	for (size_t i = 0; i < req->companions.count; ++i)
	{
		df_explore_companion_free((df_explore_companion*)df_array_at(&req->companions, i));
	}
	df_array_free(&req->companions);
	memset(req, 0, sizeof *req);
}

/* ---- Build helpers ------------------------------------------------------------------------------------------- */

static int32_t cmp_explore_sample(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_explore_sample* l = (const df_explore_sample*)a;
	const df_explore_sample* r = (const df_explore_sample*)b;
	if (l->day != r->day)
	{
		return l->day < r->day ? -1 : 1;
	}
	return txt_icmp(l->path, r->path);
}

static uint32_t place_name_id(df_array* names, df_hash* ids, dd_string name)
{
	if (name.len == 0)
	{
		return DF_EXPLORE_NO_PLACE;
	}
	const uint64_t h = df_hash_string_nocase(name);
	uint64_t idx = 0;
	if (df_hash_get(ids, h, &idx))
	{
		return (uint32_t)idx;
	}
	const uint32_t id = (uint32_t)names->count;
	dd_string* pushed = (dd_string*)df_array_push(names);
	if (pushed != NULL)
	{
		*pushed = df_intern(name);
		(void)df_hash_put(ids, h, (uint64_t)id);
	}
	return id;
}

typedef struct sample_place
{
	uint32_t state;
	uint32_t country;
} sample_place;

typedef struct attributed_cell_entry
{
	df_attribution_cell cell;
	dd_string state;
	dd_string country;
	char country_name[DF_NAME_CAP];
} attributed_cell_entry;

typedef struct day_label
{
	df_location_level level;
	uint32_t state;
	uint32_t country;
} day_label;

static bool day_label_is_away(const day_label* l)
{
	return l->level != DF_LOCATION_LEVEL_ANY;
}

static bool day_label_eq(const day_label* a, const day_label* b)
{
	return a->level == b->level && a->state == b->state && a->country == b->country;
}

static uint32_t most_counted_id(const df_hash* counts)
{
	uint32_t best = DF_EXPLORE_NO_PLACE;
	uint32_t best_count = 0;
	size_t cursor = 0;
	uint64_t k = 0;
	uint64_t v = 0;

	while (df_hash_next(counts, &cursor, &k, &v))
	{
		const uint32_t id = (uint32_t)(k - 1);
		const uint32_t count = (uint32_t)v;
		if (count > best_count || (count == best_count && id < best))
		{
			best = id;
			best_count = count;
		}
	}
	return best;
}

static void hash_inc_id(df_hash* h, uint32_t id, uint32_t delta)
{
	const uint64_t key = (uint64_t)id + 1;
	uint64_t cur = 0;
	(void)df_hash_get(h, key, &cur);
	(void)df_hash_put(h, key, cur + delta);
}

typedef struct year_place_counts
{
	int32_t year;
	df_hash counts; /* (id + 1) -> day count */
} year_place_counts;

static size_t find_year(const df_array* by_year, int32_t year)
{
	const year_place_counts* arr = (const year_place_counts*)by_year->p;
	for (size_t i = 0; i < by_year->count; ++i)
	{
		if (arr[i].year == year)
		{
			return i;
		}
	}
	return by_year->count;
}

static void inc_year_count(df_array* by_year, int32_t year, uint32_t id)
{
	const size_t index = find_year(by_year, year);
	year_place_counts* yp;
	if (index == by_year->count)
	{
		yp = df_array_push(by_year);
		if (yp == NULL)
		{
			return;
		}
		yp->year = year;
		df_hash_init(&yp->counts);
	}
	else
	{
		yp = df_array_at(by_year, index);
	}
	hash_inc_id(&yp->counts, id, 1);
}

static void home_of(const df_array* days_by_year, int32_t year, df_hash* out_home)
{
	df_hash_clear(out_home);
	df_hash window;
	df_hash_init(&window);
	uint32_t total = 0;

	for (int32_t y = year - 1; y <= year + 1; ++y)
	{
		const size_t index = find_year(days_by_year, y);
		if (index == days_by_year->count)
		{
			continue;
		}
		const year_place_counts* yp = df_array_at(days_by_year, index);
		size_t cursor = 0;
		uint64_t k = 0;
		uint64_t v = 0;
		while (df_hash_next(&yp->counts, &cursor, &k, &v))
		{
			hash_inc_id(&window, (uint32_t)(k - 1), (uint32_t)v);
			total += (uint32_t)v;
		}
	}

	if (total == 0)
	{
		df_hash_free(&window);
		return;
	}

	const uint32_t top = most_counted_id(&window);
	if (top != DF_EXPLORE_NO_PLACE)
	{
		(void)df_hash_put(out_home, (uint64_t)top + 1, 1);
	}

	size_t cursor = 0;
	uint64_t k = 0;
	uint64_t v = 0;
	while (df_hash_next(&window, &cursor, &k, &v))
	{
		if ((double)v >= (double)total * DF_EXPLORE_HOME_SHARE)
		{
			(void)df_hash_put(out_home, k, 1);
		}
	}

	df_hash_free(&window);
}

static void home_near(const df_array* days_by_year, int32_t year, df_hash* out_home)
{
	for (int32_t distance = 0; distance < DF_MAX_HISTORY_YEARS; ++distance)
	{
		const int32_t ys[2] = {year - distance, year + distance};
		for (size_t i = 0; i < 2; ++i)
		{
			home_of(days_by_year, ys[i], out_home);
			if (out_home->count > 0)
			{
				return;
			}
		}
	}
	df_hash_clear(out_home);
}

static void add_unit_vector(double* x, double* y, double* z, df_gps coordinate)
{
	const double latitude = df_deg2rad(coordinate.latitude);
	const double longitude = df_deg2rad(coordinate.longitude);
	*x += cos(latitude) * sin(longitude);
	*y += sin(latitude);
	*z += cos(latitude) * cos(longitude);
}

static df_gps unit_vector_centre(double x, double y, double z, df_gps fallback)
{
	const double length = sqrt(x * x + y * y + z * z);
	if (length < 1e-9)
	{
		return fallback;
	}

	double longitude = df_rad2deg(atan2(x, z));
	if (longitude >= 180.0)
	{
		longitude = nextafter(180.0, 0.0);
	}
	if (longitude <= -180.0)
	{
		longitude = nextafter(-180.0, 0.0);
	}
	return df_gps_make(df_rad2deg(asin(df_clamp_f64(y / length, -1.0, 1.0))), longitude);
}

typedef struct year_places_bucket
{
	int32_t year;
	df_array places; /* df_explore_year_place */
} year_places_bucket;

static int32_t cmp_year_bucket_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const year_places_bucket* l = (const year_places_bucket*)a;
	const year_places_bucket* r = (const year_places_bucket*)b;
	return l->year > r->year ? -1 : (l->year < r->year ? 1 : 0);
}

static int32_t cmp_year_place_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_explore_year_place* l = (const df_explore_year_place*)a;
	const df_explore_year_place* r = (const df_explore_year_place*)b;
	return l->count > r->count ? -1 : (l->count < r->count ? 1 : 0);
}

typedef struct year_home_entry
{
	int32_t year;
	df_hash countries;
	df_hash states;
} year_home_entry;

/* ---- Public build -------------------------------------------------------------------------------------------- */

static const df_explore_model* abandon_calendar(df_explore_model* model, dd_arena* scratch, dd_status status)
{
	df_log(df_cs("Explore calendar"), dd_status_name(status));
	dd_arena_free(scratch);
	df_explore_model_release(model);
	return NULL;
}

const df_explore_model* df_build_explore_model(df_explore_request* request, df_location_cache* locations)
{
	df_explore_model* model = explore_model_create();
	if (model == NULL)
	{
		return NULL;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 8192);
	dd_status status = df_array_sort(&request->samples, cmp_explore_sample, NULL);
	if (status != DD_OK)
	{
		return abandon_calendar(model, &scratch, status);
	}
	const df_explore_sample* samples = (const df_explore_sample*)request->samples.p;
	const size_t sample_count = request->samples.count;

	uint32_t today = request->today;
	if (sample_count > 0 && samples[sample_count - 1].day > today)
	{
		today = samples[sample_count - 1].day;
	}

	const txt_day today_date = df_explore_date(today);
	const int32_t current_year = today_date.year;

	df_history_range offered;
	if (request->start_year > 0)
	{
		offered = df_history_range_from_start_year(request->start_year, current_year);
	}
	else
	{
		df_date_histogram* histogram = (df_date_histogram*)df_alloc()->alloc(df_alloc()->ctx,
		                                                                     sizeof(df_date_histogram));
		if (histogram != NULL)
		{
			memset(histogram, 0, sizeof *histogram);
			for (size_t i = 0; i < sample_count; ++i)
			{
				const df_explore_sample* s = &samples[i];
				if (s->day == 0 || s->scope == DF_EXPLORE_SCOPE_OTHER)
				{
					continue;
				}
				const txt_day taken = df_explore_date(s->day);
				const int32_t offset = current_year - taken.year;
				if (offset >= 0 && offset < DF_MAX_HISTORY_YEARS)
				{
					histogram->dates[(size_t)offset * 12 + (size_t)(taken.month - 1)].created += 1;
				}
			}
			offered = df_history_auto_range(histogram, current_year);
			df_alloc()->free(df_alloc()->ctx, histogram, sizeof(df_date_histogram));
		}
		else
		{
			offered = df_history_range_from_start_year(current_year, current_year);
		}
	}

	int32_t busy_first_year = current_year;
	for (size_t i = 0; i < sample_count; ++i)
	{
		const df_explore_sample* s = &samples[i];
		if (s->day != 0 && s->scope != DF_EXPLORE_SCOPE_OTHER)
		{
			const int32_t sy = df_explore_date(s->day).year;
			if (sy >= offered.first_year)
			{
				busy_first_year = sy < current_year ? sy : current_year;
				break;
			}
		}
	}

	int32_t first_year = busy_first_year;
	for (size_t i = 0; i < sample_count; ++i)
	{
		const df_explore_sample* s = &samples[i];
		if (s->day != 0 && s->scope != DF_EXPLORE_SCOPE_OTHER)
		{
			const int32_t sy = df_explore_date(s->day).year;
			if (sy < first_year)
			{
				first_year = sy;
			}
			break;
		}
	}

	model->first_year = first_year;
	model->last_year = current_year;
	model->tail_last_year = first_year < busy_first_year ? busy_first_year - 1 : 0;
	model->first_day = df_explore_day(first_year, 1, 1);
	model->today = today;
	model->person = df_intern(request->person);

	const size_t day_span = (size_t)(today - model->first_day + 1);
	status = df_array_reserve(&model->days, day_span);
	if (status != DD_OK)
	{
		return abandon_calendar(model, &scratch, status);
	}
	model->days.count = day_span;
	memset(model->days.p, 0, day_span * sizeof(df_explore_counts));

	for (size_t i = 0; i < sample_count; ++i)
	{
		const df_explore_sample* s = &samples[i];
		if (s->scope == DF_EXPLORE_SCOPE_OTHER)
		{
			continue;
		}
		if (s->day < model->first_day || s->day > model->today)
		{
			if (s->scope == DF_EXPLORE_SCOPE_THEIRS)
			{
				++model->outside;
			}
			continue;
		}
		if (s->scope == DF_EXPLORE_SCOPE_THEIRS)
		{
			df_explore_counts* dc = (df_explore_counts*)df_array_at(&model->days, (size_t)(s->day - model->first_day));
			df_explore_counts_add(dc, s->kind, 1);
			df_explore_counts_add(&model->total, s->kind, 1);
			continue;
		}

		if (model->suggested_days.count == 0)
		{
			status = df_array_reserve(&model->suggested_days, day_span);
			if (status != DD_OK)
			{
				return abandon_calendar(model, &scratch, status);
			}
			model->suggested_days.count = day_span;
			memset(model->suggested_days.p, 0, day_span * sizeof(uint32_t));
		}
		uint32_t* sd = (uint32_t*)df_array_at(&model->suggested_days, (size_t)(s->day - model->first_day));
		++(*sd);
		++model->suggested;
	}

	if (df_explore_model_has_tail(model))
	{
		model->tail = df_explore_model_span_counts(model, model->first_day,
		                                           df_explore_day(model->tail_last_year, 12, 31));
	}

	uint32_t* month_of_day = (uint32_t*)dd_arena_alloc(&scratch, day_span * sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* week_of_day = (uint32_t*)dd_arena_alloc(&scratch, day_span * sizeof(uint32_t), _Alignof(uint32_t));
	if (month_of_day == NULL || week_of_day == NULL)
	{
		return abandon_calendar(model, &scratch, DD_NO_MEMORY);
	}

	for (int32_t year = current_year; year >= first_year; --year)
	{
		const uint32_t year_first = df_explore_day(year, 1, 1);
		const uint32_t year_last_raw = df_explore_day(year, 12, 31);
		const uint32_t year_last = today < year_last_raw ? today : year_last_raw;

		df_explore_year* y = (df_explore_year*)df_array_push(&model->years);
		if (y == NULL)
		{
			return abandon_calendar(model, &scratch, DD_NO_MEMORY);
		}
		y->year = year;
		y->first_day = year_first;
		y->last_day = year_last;
		y->counts = df_explore_model_span_counts(model, year_first, year_last);
		y->suggested = df_explore_model_span_suggested(model, year_first, year_last);

		const int32_t last_month = year == current_year ? today_date.month : 12;
		for (int32_t month = last_month; month >= 1; --month)
		{
			const uint32_t month_first = df_explore_day(year, month, 1);
			const uint32_t next_month_first = month == 12 ? year_last : df_explore_day(year, month + 1, 1) - 1;
			const uint32_t month_last = today < next_month_first ? today : next_month_first;
			const uint32_t index = (uint32_t)model->months.count;

			df_explore_month* m = (df_explore_month*)df_array_push(&model->months);
			if (m == NULL)
			{
				return abandon_calendar(model, &scratch, DD_NO_MEMORY);
			}
			memset(m, 0, sizeof *m);
			m->year = year;
			m->month = month;
			m->first_day = month_first;
			m->last_day = month_last;
			m->counts = df_explore_model_span_counts(model, month_first, month_last);
			m->suggested = df_explore_model_span_suggested(model, month_first, month_last);
			for (uint32_t day = month_first; day <= month_last; ++day)
			{
				month_of_day[day - model->first_day] = index;
			}
		}

		for (uint32_t week_last = year_last; week_last >= year_first;)
		{
			const uint32_t wf_raw = week_last - (week_last % 7);
			const uint32_t week_first = wf_raw > year_first ? wf_raw : year_first;
			const uint32_t index = (uint32_t)model->weeks.count;

			df_explore_week* w = (df_explore_week*)df_array_push(&model->weeks);
			if (w == NULL)
			{
				return abandon_calendar(model, &scratch, DD_NO_MEMORY);
			}
			memset(w, 0, sizeof *w);
			w->first_day = week_first;
			w->last_day = week_last;
			w->counts = df_explore_model_span_counts(model, week_first, week_last);
			w->suggested = df_explore_model_span_suggested(model, week_first, week_last);
			for (uint32_t day = week_first; day <= week_last; ++day)
			{
				week_of_day[day - model->first_day] = index;
			}

			if (week_first == 0)
			{
				break;
			}
			week_last = week_first - 1;
		}
	}

	status = df_array_reserve(&model->day_pictures, day_span);
	if (status != DD_OK)
	{
		return abandon_calendar(model, &scratch, status);
	}
	model->day_pictures.count = day_span;
	memset(model->day_pictures.p, 0, day_span * sizeof(df_explore_representative));

	for (size_t i = 0; i < sample_count; ++i)
	{
		const df_explore_sample* s = &samples[i];
		if (s->day < model->first_day || s->day > model->today || s->scope != DF_EXPLORE_SCOPE_THEIRS)
		{
			continue;
		}
		df_explore_month* m = (df_explore_month*)df_array_at(&model->months, month_of_day[s->day - model->first_day]);
		df_explore_representative_consider(&m->representative, s->path, s->rank);
		df_explore_year* y = df_array_at(&model->years, (size_t)(current_year - m->year));
		df_explore_representative_consider(&y->representative, s->path, s->rank);
		if (m->year <= model->tail_last_year)
		{
			df_explore_representative_consider(&model->tail_picture, s->path, s->rank);
		}
		df_explore_week* w = (df_explore_week*)df_array_at(&model->weeks, week_of_day[s->day - model->first_day]);
		df_explore_representative_consider(&w->representative, s->path, s->rank);
		df_explore_representative* dp = (df_explore_representative*)df_array_at(&model->day_pictures,
		                                                                        (size_t)(s->day - model->first_day));
		df_explore_representative_consider(dp, s->path, s->rank);
	}

	/* Where each sample is */
	df_hash place_ids;
	df_hash_init(&place_ids);
	sample_place* sample_places = (sample_place*)dd_arena_alloc(&scratch, sample_count * sizeof(sample_place),
	                                                            _Alignof(sample_place));

	df_array attr_entries;
	df_array_init(&attr_entries, sizeof(attributed_cell_entry));
	df_hash attr_hash;
	df_hash_init(&attr_hash);

	df_array country_names_arr;
	df_array_init(&country_names_arr, sizeof(dd_string));
	df_hash country_names_map;
	df_hash_init(&country_names_map);

	for (size_t i = 0; i < sample_count; ++i)
	{
		const df_explore_sample* s = &samples[i];
		dd_string state = s->state;
		dd_string country = s->country;
		dd_string country_name = s->country;

		if (locations != NULL && df_gps_is_valid(s->coordinate) &&
		    (s->place.len == 0 || state.len == 0 || country.len == 0))
		{
			const df_attribution_cell cell = df_attribution_cell_from_gps(s->coordinate);
			const uint64_t ch = df_hash_combine((uint64_t)(uint32_t)cell.lat + 1, (uint64_t)(uint32_t)cell.lon + 1);
			uint64_t a_idx = 0;
			attributed_cell_entry entry = {0};
			bool found = false;
			if (df_hash_get(&attr_hash, ch, &a_idx))
			{
				const attributed_cell_entry* existing = (const attributed_cell_entry*)df_array_at(&attr_entries,
				                                                                                  (size_t)a_idx);
				if (df_attribution_cell_cmp(existing->cell, cell) == 0)
				{
					entry = *existing;
					found = true;
				}
			}
			if (!found)
			{
				df_country_loc canonical = df_country_loc_empty();
				const df_located_place resolved = df_location_cache_find_attributed(locations, s->coordinate.latitude,
				                                                                    s->coordinate.longitude,
				                                                                    &canonical);
				entry.cell = cell;
				entry.state = resolved.place.state;
				entry.country = canonical.name.len != 0 ? canonical.name : resolved.place.country;
				const dd_string cn = resolved.place.country.len != 0 ? resolved.place.country : entry.country;
				df_text_copy(dd_slice_of(entry.country_name, sizeof entry.country_name), cn);
				attributed_cell_entry* pushed = (attributed_cell_entry*)df_array_push(&attr_entries);
				if (pushed != NULL)
				{
					*pushed = entry;
					(void)df_hash_put(&attr_hash, ch, (uint64_t)(attr_entries.count - 1));
				}
			}

			if (state.len == 0)
			{
				state = entry.state;
			}
			if (country.len == 0)
			{
				country = entry.country;
				country_name = df_intern(df_cs(entry.country_name));
			}
		}

		const uint32_t sid = place_name_id(&model->places, &place_ids, state);
		const uint32_t cid = place_name_id(&model->places, &place_ids, country);
		if (sample_places != NULL)
		{
			sample_places[i].state = sid;
			sample_places[i].country = cid;
		}
		if (cid != DF_EXPLORE_NO_PLACE && !df_hash_get(&country_names_map, (uint64_t)cid + 1, NULL))
		{
			dd_string* cnp = (dd_string*)df_array_push(&country_names_arr);
			if (cnp != NULL)
			{
				*cnp = df_intern(country_name);
				(void)df_hash_put(&country_names_map, (uint64_t)cid + 1, (uint64_t)(country_names_arr.count - 1));
			}
		}
	}

	df_hash_free(&place_ids);
	df_array_free(&attr_entries);
	df_hash_free(&attr_hash);

	/* Each day's place */
	df_array labels;
	df_array_init(&labels, sizeof(day_label));
	df_array labelled_days;
	df_array_init(&labelled_days, sizeof(uint32_t));
	df_array country_days;
	df_array_init(&country_days, sizeof(year_place_counts));
	df_array state_days;
	df_array_init(&state_days, sizeof(year_place_counts));

	df_hash day_countries;
	df_hash_init(&day_countries);
	df_hash day_states;
	df_hash_init(&day_states);

	for (size_t i = 0; i < sample_count;)
	{
		const uint32_t day = samples[i].day;
		df_hash_clear(&day_countries);
		size_t j = i;

		for (; j < sample_count && samples[j].day == day; ++j)
		{
			if (sample_places != NULL && sample_places[j].country != DF_EXPLORE_NO_PLACE)
			{
				hash_inc_id(&day_countries, sample_places[j].country, 1);
			}
		}

		if (day >= model->first_day && day <= model->today && day_countries.count > 0)
		{
			day_label label;
			label.level = DF_LOCATION_LEVEL_ANY;
			label.country = most_counted_id(&day_countries);
			label.state = DF_EXPLORE_NO_PLACE;

			df_hash_clear(&day_states);
			for (size_t k = i; k < j; ++k)
			{
				if (sample_places[k].country == label.country && sample_places[k].state != DF_EXPLORE_NO_PLACE)
				{
					hash_inc_id(&day_states, sample_places[k].state, 1);
				}
			}
			label.state = most_counted_id(&day_states);

			const int32_t year = df_explore_date(day).year;
			inc_year_count(&country_days, year, label.country);
			if (label.state != DF_EXPLORE_NO_PLACE)
			{
				inc_year_count(&state_days, year, label.state);
			}

			day_label* lp = (day_label*)df_array_push(&labels);
			uint32_t* ldp = (uint32_t*)df_array_push(&labelled_days);
			if (lp != NULL)
			{
				*lp = label;
			}
			if (ldp != NULL)
			{
				*ldp = day;
			}
		}

		i = j;
	}

	df_hash_free(&day_countries);
	df_hash_free(&day_states);

	/* Away from home */
	df_array homes;
	df_array_init(&homes, sizeof(year_home_entry));
	df_hash homes_by_year;
	df_hash_init(&homes_by_year);

	for (size_t i = 0; i < labels.count; ++i)
	{
		const uint32_t ld = *(const uint32_t*)df_array_at(&labelled_days, i);
		const int32_t year = df_explore_date(ld).year;
		const uint64_t yh_key = (uint64_t)(uint32_t)year + 100000;
		uint64_t h_idx = 0;
		if (!df_hash_get(&homes_by_year, yh_key, &h_idx))
		{
			year_home_entry* he = (year_home_entry*)df_array_push(&homes);
			if (he != NULL)
			{
				he->year = year;
				df_hash_init(&he->countries);
				df_hash_init(&he->states);
				home_near(&country_days, year, &he->countries);
				home_near(&state_days, year, &he->states);
				h_idx = (uint64_t)(homes.count - 1);
				(void)df_hash_put(&homes_by_year, yh_key, h_idx);
			}
		}

		const year_home_entry* he = (const year_home_entry*)df_array_at(&homes, (size_t)h_idx);
		day_label* label = (day_label*)df_array_at(&labels, i);

		if (!df_hash_get(&he->countries, (uint64_t)label->country + 1, NULL))
		{
			label->level = DF_LOCATION_LEVEL_COUNTRY;
			label->state = DF_EXPLORE_NO_PLACE;
		}
		else if (label->state != DF_EXPLORE_NO_PLACE && !df_hash_get(&he->states, (uint64_t)label->state + 1, NULL))
		{
			label->level = DF_LOCATION_LEVEL_STATE;
		}
		else
		{
			label->level = DF_LOCATION_LEVEL_ANY;
			label->state = DF_EXPLORE_NO_PLACE;
			label->country = DF_EXPLORE_NO_PLACE;
		}
	}

	for (size_t i = 0; i < homes.count; ++i)
	{
		year_home_entry* he = (year_home_entry*)df_array_at(&homes, i);
		df_hash_free(&he->countries);
		df_hash_free(&he->states);
	}
	df_array_free(&homes);
	df_hash_free(&homes_by_year);

	for (size_t i = 0; i < country_days.count; ++i)
	{
		df_hash_free(&((year_place_counts*)df_array_at(&country_days, i))->counts);
	}
	df_array_free(&country_days);
	for (size_t i = 0; i < state_days.count; ++i)
	{
		df_hash_free(&((year_place_counts*)df_array_at(&state_days, i))->counts);
	}
	df_array_free(&state_days);

	/* Trips */
	day_label current_label = {DF_LOCATION_LEVEL_ANY, DF_EXPLORE_NO_PLACE, DF_EXPLORE_NO_PLACE};
	uint32_t trip_first = 0;
	uint32_t trip_last = 0;

	for (size_t i = 0; i <= labels.count; ++i)
	{
		const bool at_end = i == labels.count;
		const day_label label = at_end ? (day_label){DF_LOCATION_LEVEL_ANY, DF_EXPLORE_NO_PLACE, DF_EXPLORE_NO_PLACE}
		                               : *(const day_label*)df_array_at(&labels, i);
		const uint32_t day = at_end ? 0 : *(const uint32_t*)df_array_at(&labelled_days, i);
		const bool continues = !at_end && day_label_is_away(&current_label) && day_label_eq(&label, &current_label) &&
		                       day - trip_last <= DF_EXPLORE_TRIP_MAX_GAP_DAYS + 1;

		if (continues)
		{
			trip_last = day;
			continue;
		}

		if (day_label_is_away(&current_label))
		{
			df_explore_trip trip;
			memset(&trip, 0, sizeof trip);
			trip.place.level = current_label.level;
			trip.place.country = *(const dd_string*)df_array_at(&model->places, current_label.country);
			if (current_label.level == DF_LOCATION_LEVEL_STATE)
			{
				trip.place.state = *(const dd_string*)df_array_at(&model->places, current_label.state);
				df_text_copy(dd_slice_of(trip.place.name, sizeof trip.place.name), trip.place.state);
			}
			else
			{
				uint64_t cn_idx = 0;
				dd_string cname = trip.place.country;
				if (df_hash_get(&country_names_map, (uint64_t)current_label.country + 1, &cn_idx))
				{
					const dd_string found_cn = *(const dd_string*)df_array_at(&country_names_arr, (size_t)cn_idx);
					if (found_cn.len != 0)
					{
						cname = found_cn;
					}
				}
				df_text_copy(dd_slice_of(trip.place.name, sizeof trip.place.name), cname);
			}
			trip.first_day = trip_first;
			trip.last_day = trip_last;

			double x = 0.0;
			double y = 0.0;
			double z = 0.0;
			uint32_t everyone = 0;

			size_t lo = 0;
			size_t hi = sample_count;
			while (lo < hi)
			{
				const size_t mid = lo + (hi - lo) / 2;
				if (samples[mid].day < trip_first)
				{
					lo = mid + 1;
				}
				else
				{
					hi = mid;
				}
			}

			for (size_t si = lo; si < sample_count && samples[si].day <= trip_last; ++si)
			{
				if (sample_places[si].country != current_label.country)
				{
					continue;
				}
				if (current_label.level == DF_LOCATION_LEVEL_STATE && sample_places[si].state != current_label.state)
				{
					continue;
				}
				++everyone;
				if (samples[si].scope != DF_EXPLORE_SCOPE_THEIRS)
				{
					continue;
				}
				++trip.count;
				df_explore_representative_consider(&trip.representative, samples[si].path, samples[si].rank);
				if (df_gps_is_valid(samples[si].coordinate))
				{
					add_unit_vector(&x, &y, &z, samples[si].coordinate);
				}
			}

			trip.centre = unit_vector_centre(x, y, z, df_gps_empty());
			if (everyone >= DF_EXPLORE_TRIP_MIN_ITEMS && trip.count > 0)
			{
				df_explore_trip* tp = (df_explore_trip*)df_array_push(&model->trips);
				if (tp != NULL)
				{
					*tp = trip;
				}
			}
		}

		current_label = label;
		trip_first = day;
		trip_last = day;
	}

	df_array_free(&labels);
	df_array_free(&labelled_days);
	df_array_free(&country_names_arr);
	df_hash_free(&country_names_map);

	/* Reverse trips so newest is first */
	if (model->trips.count > 1)
	{
		df_explore_trip* tp = (df_explore_trip*)model->trips.p;
		for (size_t l = 0, r = model->trips.count - 1; l < r; ++l, --r)
		{
			const df_explore_trip tmp = tp[l];
			tp[l] = tp[r];
			tp[r] = tmp;
		}
	}

	/* Year places */
	df_array by_year;
	df_array_init(&by_year, sizeof(year_places_bucket));
	df_hash by_year_map;
	df_hash_init(&by_year_map);

	const df_explore_trip* trips_p = (const df_explore_trip*)model->trips.p;
	for (size_t ti = 0; ti < model->trips.count; ++ti)
	{
		const df_explore_trip* trip = &trips_p[ti];
		const int32_t y_first = df_explore_date(trip->first_day).year;
		const int32_t y_last = df_explore_date(trip->last_day).year;

		for (int32_t year = y_first; year <= y_last; ++year)
		{
			const uint64_t yk = (uint64_t)(uint32_t)year + 100000;
			uint64_t b_idx = 0;
			if (!df_hash_get(&by_year_map, yk, &b_idx))
			{
				year_places_bucket* b = (year_places_bucket*)df_array_push(&by_year);
				if (b != NULL)
				{
					b->year = year;
					df_array_init(&b->places, sizeof(df_explore_year_place));
					b_idx = (uint64_t)(by_year.count - 1);
					(void)df_hash_put(&by_year_map, yk, b_idx);
				}
			}
			year_places_bucket* bucket = (year_places_bucket*)df_array_at(&by_year, (size_t)b_idx);
			bool exists = false;
			for (size_t pi = 0; pi < bucket->places.count; ++pi)
			{
				const df_explore_year_place* yp = (const df_explore_year_place*)df_array_at(&bucket->places, pi);
				if (df_explore_place_same(&yp->place, &trip->place))
				{
					exists = true;
					break;
				}
			}
			if (!exists)
			{
				df_explore_year_place* yp = (df_explore_year_place*)df_array_push(&bucket->places);
				if (yp != NULL)
				{
					yp->year = year;
					yp->place = trip->place;
					yp->count = 0;
				}
			}
		}
	}

	df_hash_free(&by_year_map);
	(void)df_array_sort(&by_year, cmp_year_bucket_desc, NULL);

	for (size_t bi = 0; bi < by_year.count; ++bi)
	{
		year_places_bucket* bucket = (year_places_bucket*)df_array_at(&by_year, bi);
		const uint32_t year_first = df_explore_day(bucket->year, 1, 1);
		const uint32_t year_last = df_explore_day(bucket->year, 12, 31);

		size_t lo = 0;
		size_t hi = sample_count;
		while (lo < hi)
		{
			const size_t mid = lo + (hi - lo) / 2;
			if (samples[mid].day < year_first)
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}

		for (size_t si = lo; si < sample_count && samples[si].day <= year_last; ++si)
		{
			if (samples[si].scope != DF_EXPLORE_SCOPE_THEIRS)
			{
				continue;
			}
			for (size_t pi = 0; pi < bucket->places.count; ++pi)
			{
				df_explore_year_place* yp = (df_explore_year_place*)df_array_at(&bucket->places, pi);
				const df_explore_place* p = &yp->place;
				const bool state_matches = p->level != DF_LOCATION_LEVEL_STATE ||
				                           (sample_places[si].state != DF_EXPLORE_NO_PLACE &&
				                            txt_icmp(*(const dd_string*)df_array_at(&model->places,
				                                                                    sample_places[si].state),
				                                     p->state) == 0);
				if (sample_places[si].country != DF_EXPLORE_NO_PLACE && state_matches &&
				    txt_icmp(*(const dd_string*)df_array_at(&model->places, sample_places[si].country), p->country) ==
				        0)
				{
					++yp->count;
					df_explore_representative_consider(&yp->representative, samples[si].path, samples[si].rank);
				}
			}
		}

		for (size_t pi = 0; pi < bucket->places.count;)
		{
			const df_explore_year_place* yp = (const df_explore_year_place*)df_array_at(&bucket->places, pi);
			if (yp->count == 0)
			{
				df_array_remove(&bucket->places, pi);
			}
			else
			{
				++pi;
			}
		}

		(void)df_array_sort(&bucket->places, cmp_year_place_desc, NULL);
		if (bucket->places.count > DF_EXPLORE_MAX_PLACES_PER_YEAR)
		{
			bucket->places.count = DF_EXPLORE_MAX_PLACES_PER_YEAR;
		}
		for (size_t pi = 0; pi < bucket->places.count; ++pi)
		{
			df_explore_year_place* dst = (df_explore_year_place*)df_array_push(&model->year_places);
			if (dst != NULL)
			{
				*dst = *(const df_explore_year_place*)df_array_at(&bucket->places, pi);
			}
		}
		df_array_free(&bucket->places);
	}
	df_array_free(&by_year);

	/* Located items for the globe */
	for (size_t i = 0; i < sample_count; ++i)
	{
		const df_explore_sample* s = &samples[i];
		if (!df_gps_is_valid(s->coordinate) || s->scope != DF_EXPLORE_SCOPE_THEIRS)
		{
			continue;
		}
		df_explore_located* loc = (df_explore_located*)df_array_push(&model->located);
		if (loc != NULL)
		{
			loc->day = s->day;
			loc->coordinate = s->coordinate;
			loc->rank = s->rank;
			loc->path = s->path;
			loc->country = sample_places != NULL ? sample_places[i].country : DF_EXPLORE_NO_PLACE;
			loc->state = sample_places != NULL ? sample_places[i].state : DF_EXPLORE_NO_PLACE;
		}
	}

	/* Person's years */
	if (model->person.len != 0)
	{
		model->suggested_faces = request->suggested_faces;
		model->companions = request->companions;
		df_array_init(&request->companions, sizeof(df_explore_companion));

		const df_explore_face* req_faces = (const df_explore_face*)request->faces.p;
		for (size_t yi = 0; yi < model->years.count; ++yi)
		{
			const df_explore_year* year = (const df_explore_year*)df_array_at(&model->years, yi);
			if (df_explore_counts_is_empty(&year->counts))
			{
				continue;
			}
			bool found_face = false;
			for (size_t fi = 0; fi < request->faces.count; ++fi)
			{
				if (req_faces[fi].year == year->year)
				{
					df_explore_face* fp = (df_explore_face*)df_array_push(&model->faces);
					if (fp != NULL)
					{
						*fp = req_faces[fi];
					}
					found_face = true;
					break;
				}
			}
			if (found_face)
			{
				continue;
			}

			df_explore_face whole;
			memset(&whole, 0, sizeof whole);
			whole.year = year->year;
			uint32_t busiest = 0;

			for (size_t mi = 0; mi < model->months.count; ++mi)
			{
				const df_explore_month* month = (const df_explore_month*)df_array_at(&model->months, mi);
				const uint32_t mt = df_explore_counts_total(&month->counts);
				if (month->year == year->year && mt > busiest && month->representative.path.len != 0)
				{
					busiest = mt;
					whole.path = month->representative.path;
				}
			}
			if (whole.path.len != 0)
			{
				df_explore_face* fp = (df_explore_face*)df_array_push(&model->faces);
				if (fp != NULL)
				{
					*fp = whole;
				}
			}
		}
	}

	dd_arena_free(&scratch);
	return model;
}

/* ---- Globe clustering ---------------------------------------------------------------------------------------- */

int32_t df_explore_cluster_level(double globe_radius_px)
{
	const double ratio = 3.14159265358979323846 * globe_radius_px / DF_EXPLORE_CLUSTER_PX;
	const double level = log2(ratio > 1.0 ? ratio : 1.0);
	return df_clamp_i32((int32_t)llround(level), 0, DF_EXPLORE_MAX_CLUSTER_LEVEL);
}

void df_explore_clusters_init(df_explore_clusters* c)
{
	memset(c, 0, sizeof *c);
	c->level = -1;
	df_array_init(&c->clusters, sizeof(df_explore_cluster));
	df_array_init(&c->of_located, sizeof(uint32_t));
}

void df_explore_clusters_free(df_explore_clusters* c)
{
	df_array_free(&c->clusters);
	df_array_free(&c->of_located);
	memset(c, 0, sizeof *c);
	c->level = -1;
}

static uint64_t cluster_cell_of(double cell_degrees, int64_t bands, double latitude, double longitude)
{
	const double clamped_lat = df_clamp_f64(latitude, -90.0, 90.0);
	int64_t band = (int64_t)((clamped_lat + 90.0) / cell_degrees);
	if (band < 0)
	{
		band = 0;
	}
	if (band >= bands)
	{
		band = bands - 1;
	}

	const double band_latitude = -90.0 + ((double)band + 0.5) * cell_degrees;
	int64_t columns = llround(360.0 * cos(df_deg2rad(band_latitude)) / cell_degrees);
	if (columns < 1)
	{
		columns = 1;
	}

	double wrapped = fmod(longitude + 180.0, 360.0);
	if (wrapped < 0.0)
	{
		wrapped += 360.0;
	}
	int64_t column = (int64_t)(wrapped / 360.0 * (double)columns);
	if (column < 0)
	{
		column = 0;
	}
	if (column >= columns)
	{
		column = columns - 1;
	}

	const uint64_t key = ((uint64_t)band << 32) | (uint64_t)column;
	return key == 0 ? UINT64_C(0x8000000000000000) : key;
}

typedef struct cluster_sum
{
	double x;
	double y;
	double z;
} cluster_sum;

static int32_t cmp_cluster_order_desc(void* ctx, const void* a, const void* b)
{
	const df_array* cells = (const df_array*)ctx;
	const uint32_t ia = *(const uint32_t*)a;
	const uint32_t ib = *(const uint32_t*)b;
	const df_explore_cluster* ca = (const df_explore_cluster*)df_array_at(cells, ia);
	const df_explore_cluster* cb = (const df_explore_cluster*)df_array_at(cells, ib);
	return ca->count > cb->count ? -1 : (ca->count < cb->count ? 1 : 0);
}

dd_status df_cluster_explore_model(const df_explore_model* model, int32_t level, df_explore_clusters* out)
{
	df_array_clear(&out->clusters);
	df_array_clear(&out->of_located);
	out->level = df_clamp_i32(level, 0, DF_EXPLORE_MAX_CLUSTER_LEVEL);

	const size_t n = model->located.count;
	if (n == 0)
	{
		return DD_OK;
	}

	if (df_array_reserve(&out->of_located, n) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	out->of_located.count = n;

	const int64_t bands = (int64_t)(UINT64_C(1) << (uint32_t)out->level);
	const double cell_degrees = 180.0 / (double)bands;

	df_array cells;
	df_array_init(&cells, sizeof(df_explore_cluster));
	df_array centres;
	df_array_init(&centres, sizeof(cluster_sum));
	df_hash cell_index;
	df_hash_init(&cell_index);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	uint32_t* cell_of_located = (uint32_t*)dd_arena_alloc(&scratch, n * sizeof(uint32_t), _Alignof(uint32_t));
	if (cell_of_located == NULL)
	{
		df_array_free(&cells);
		df_array_free(&centres);
		df_hash_free(&cell_index);
		dd_arena_free(&scratch);
		return DD_NO_MEMORY;
	}

	const df_explore_located* located = (const df_explore_located*)model->located.p;
	for (size_t i = 0; i < n; ++i)
	{
		const df_explore_located* loc = &located[i];
		const uint64_t key = cluster_cell_of(cell_degrees, bands, loc->coordinate.latitude, loc->coordinate.longitude);
		uint64_t idx = 0;
		if (!df_hash_get(&cell_index, key, &idx))
		{
			df_explore_cluster* cl = (df_explore_cluster*)df_array_push(&cells);
			cluster_sum* cs = (cluster_sum*)df_array_push(&centres);
			idx = (uint64_t)(cells.count - 1);
			if (cl == NULL || cs == NULL || df_hash_put(&cell_index, key, idx) != DD_OK)
			{
				df_array_free(&cells);
				df_array_free(&centres);
				df_hash_free(&cell_index);
				dd_arena_free(&scratch);
				return DD_NO_MEMORY;
			}
			memset(cl, 0, sizeof *cl);
			memset(cs, 0, sizeof *cs);
			cl->min_latitude = loc->coordinate.latitude;
			cl->max_latitude = loc->coordinate.latitude;
			cl->min_longitude = loc->coordinate.longitude;
			cl->max_longitude = loc->coordinate.longitude;
		}

		df_explore_cluster* cluster = (df_explore_cluster*)df_array_at(&cells, (size_t)idx);
		cluster_sum* cs = (cluster_sum*)df_array_at(&centres, (size_t)idx);
		cluster->count += 1;
		if (loc->coordinate.latitude < cluster->min_latitude)
		{
			cluster->min_latitude = loc->coordinate.latitude;
		}
		if (loc->coordinate.latitude > cluster->max_latitude)
		{
			cluster->max_latitude = loc->coordinate.latitude;
		}
		if (loc->coordinate.longitude < cluster->min_longitude)
		{
			cluster->min_longitude = loc->coordinate.longitude;
		}
		if (loc->coordinate.longitude > cluster->max_longitude)
		{
			cluster->max_longitude = loc->coordinate.longitude;
		}
		df_explore_representative_consider(&cluster->representative, loc->path, loc->rank);
		add_unit_vector(&cs->x, &cs->y, &cs->z, loc->coordinate);
		cell_of_located[i] = (uint32_t)idx;
	}

	for (size_t i = 0; i < cells.count; ++i)
	{
		df_explore_cluster* cl = (df_explore_cluster*)df_array_at(&cells, i);
		const cluster_sum* cs = (const cluster_sum*)df_array_at(&centres, i);
		cl->centre = unit_vector_centre(cs->x, cs->y, cs->z, df_gps_make(cl->min_latitude, cl->min_longitude));
	}

	df_array order;
	df_array_init(&order, sizeof(uint32_t));
	dd_status status = df_array_reserve(&order, cells.count);
	if (status == DD_OK)
	{
		order.count = cells.count;
		for (uint32_t i = 0; i < (uint32_t)cells.count; ++i)
		{
			((uint32_t*)order.p)[i] = i;
		}
		status = df_array_sort(&order, cmp_cluster_order_desc, &cells);
	}
	if (status == DD_OK)
	{
		status = df_array_reserve(&out->clusters, cells.count);
	}

	const uint32_t no_cluster = UINT32_MAX;
	const double merge_km = df_deg2rad(cell_degrees) * 0.75 * 6371.0;
	uint32_t* merged_into = (uint32_t*)dd_arena_alloc(&scratch, cells.count * sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* renumbered = (uint32_t*)dd_arena_alloc(&scratch, cells.count * sizeof(uint32_t), _Alignof(uint32_t));
	if (status != DD_OK || merged_into == NULL || renumbered == NULL)
	{
		df_array_free(&order);
		df_array_free(&cells);
		df_array_free(&centres);
		df_hash_free(&cell_index);
		dd_arena_free(&scratch);
		return status != DD_OK ? status : DD_NO_MEMORY;
	}
	for (size_t i = 0; i < cells.count; ++i)
	{
		merged_into[i] = no_cluster;
		renumbered[i] = no_cluster;
	}

	const uint32_t* order_p = (const uint32_t*)order.p;
	for (size_t oi = 0; oi < order.count; ++oi)
	{
		const uint32_t i = order_p[oi];
		if (merged_into[i] != no_cluster)
		{
			continue;
		}
		merged_into[i] = i;

		df_explore_cluster* into = (df_explore_cluster*)df_array_at(&cells, i);
		cluster_sum* into_sum = (cluster_sum*)df_array_at(&centres, i);
		const df_gps centre = into->centre;
		const double cos_lat_raw = cos(df_deg2rad(centre.latitude));
		const double cos_latitude = cos_lat_raw > 0.05 ? cos_lat_raw : 0.05;

		for (int32_t dy = -1; dy <= 1; ++dy)
		{
			for (int32_t dx = -1; dx <= 1; ++dx)
			{
				const uint64_t key = cluster_cell_of(cell_degrees, bands, centre.latitude + (double)dy * cell_degrees,
				                                     centre.longitude + (double)dx * cell_degrees / cos_latitude);
				uint64_t j_val = 0;
				if (!df_hash_get(&cell_index, key, &j_val))
				{
					continue;
				}
				const uint32_t j = (uint32_t)j_val;
				const df_explore_cluster* from = (const df_explore_cluster*)df_array_at(&cells, j);
				if (merged_into[j] != no_cluster || df_gps_distance_km(from->centre, centre) > merge_km)
				{
					continue;
				}

				merged_into[j] = i;
				into->count += from->count;
				if (from->min_latitude < into->min_latitude)
				{
					into->min_latitude = from->min_latitude;
				}
				if (from->max_latitude > into->max_latitude)
				{
					into->max_latitude = from->max_latitude;
				}
				if (from->min_longitude < into->min_longitude)
				{
					into->min_longitude = from->min_longitude;
				}
				if (from->max_longitude > into->max_longitude)
				{
					into->max_longitude = from->max_longitude;
				}
				df_explore_representative_consider(&into->representative, from->representative.path,
				                                   from->representative.rank);
				const cluster_sum* from_sum = (const cluster_sum*)df_array_at(&centres, j);
				into_sum->x += from_sum->x;
				into_sum->y += from_sum->y;
				into_sum->z += from_sum->z;
			}
		}

		into->centre = unit_vector_centre(into_sum->x, into_sum->y, into_sum->z, centre);
	}

	for (uint32_t i = 0; i < (uint32_t)cells.count; ++i)
	{
		if (merged_into[i] != i)
		{
			continue;
		}
		renumbered[i] = (uint32_t)out->clusters.count;
		df_explore_cluster* dst = (df_explore_cluster*)df_array_push(&out->clusters);
		if (dst != NULL)
		{
			*dst = *(const df_explore_cluster*)df_array_at(&cells, i);
		}
	}

	uint32_t* of_loc_p = (uint32_t*)out->of_located.p;
	for (size_t i = 0; i < n; ++i)
	{
		of_loc_p[i] = renumbered[merged_into[cell_of_located[i]]];
		df_explore_cluster* cluster = df_array_at(&out->clusters, of_loc_p[i]);
		const uint32_t day = located[i].day;
		if (day != 0 && (cluster->first_day == 0 || day < cluster->first_day))
		{
			cluster->first_day = day;
		}
		if (day > cluster->last_day)
		{
			cluster->last_day = day;
		}
	}

	df_array_free(&order);
	df_array_free(&cells);
	df_array_free(&centres);
	df_hash_free(&cell_index);
	dd_arena_free(&scratch);
	return DD_OK;
}

/* ---- Searches ------------------------------------------------------------------------------------------------ */

static void add_place_terms(df_search* search, const df_explore_place* place)
{
	if (place->level == DF_LOCATION_LEVEL_STATE)
	{
		(void)df_search_add_location_name(search, place->state, DF_LOCATION_LEVEL_STATE);
	}
	(void)df_search_add_location_name(search, place->country, DF_LOCATION_LEVEL_COUNTRY);
}

df_search df_explore_days_search(uint32_t first_day, uint32_t last_day)
{
	df_search s;
	df_search_init(&s);
	(void)df_search_add_date_range(&s, df_explore_date(first_day), df_explore_date(last_day), DF_DATE_PARTS_ORIGINAL);
	return s;
}

df_search df_explore_month_search(const df_explore_month* month)
{
	df_search s;
	df_search_init(&s);
	(void)df_search_add_day(&s, 0, month->month, month->year, DF_DATE_PARTS_ORIGINAL);
	return s;
}

df_search df_explore_year_search(int32_t year)
{
	df_search s;
	df_search_init(&s);
	(void)df_search_add_year(&s, year, DF_DATE_PARTS_ORIGINAL);
	return s;
}

df_search df_explore_trip_search(const df_explore_trip* trip)
{
	df_search s;
	df_search_init(&s);
	add_place_terms(&s, &trip->place);
	(void)df_search_add_date_range(&s, df_explore_date(trip->first_day), df_explore_date(trip->last_day),
	                               DF_DATE_PARTS_ORIGINAL);
	return s;
}

df_search df_explore_year_place_search(const df_explore_year_place* place)
{
	df_search s;
	df_search_init(&s);
	add_place_terms(&s, &place->place);
	(void)df_search_add_year(&s, place->year, DF_DATE_PARTS_ORIGINAL);
	return s;
}

df_search df_explore_tail_search(const df_explore_model* model)
{
	return df_explore_days_search(model->first_day, df_explore_day(model->tail_last_year, 12, 31));
}

static void add_person_term(df_search* search, dd_string person, bool with_suggested)
{
	df_search_term term = df_search_term_make_prop_text(DF_PROP_PERSON, person, df_search_term_modifier_make(true));
	term.confirmed_person = !with_suggested;
	(void)df_search_add_term(search, &term);
}

df_search df_explore_person_search(dd_string person, bool with_suggested)
{
	df_search s;
	df_search_init(&s);
	add_person_term(&s, person, with_suggested);
	return s;
}

df_search df_explore_scoped_search(dd_string person, const df_search* search)
{
	if (person.len == 0)
	{
		return *search;
	}
	df_search result = df_explore_person_search(person, false);
	for (size_t i = 0; i < search->term_count; ++i)
	{
		(void)df_search_add_term(&result, &search->terms[i]);
	}
	return result;
}

df_search df_explore_companion_search(dd_string person, const df_explore_companion* companion)
{
	df_search result;
	df_search_init(&result);
	if (person.len > 0)
	{
		add_person_term(&result, person, false);
	}
	add_person_term(&result, companion->name, false);
	return result;
}

dd_string df_explore_person_of(const df_search* search)
{
	for (size_t i = 0; i < search->term_count; ++i)
	{
		if (search->terms[i].key == DF_PROP_PERSON)
		{
			return search->terms[i].text;
		}
	}
	return df_string_empty();
}

/* ---- Calendar columns ---------------------------------------------------------------------------------------- */

static const int32_t COLUMN_OF_MONTH[13] = {0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366};
enum
{
	DF_LEAP_DAY_COLUMN = 59
};

static bool is_leap_year(int32_t year)
{
	return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int32_t df_explore_column_of(int32_t month, int32_t day)
{
	const int32_t m = df_clamp_i32(month, 1, 12);
	const int32_t d = df_clamp_i32(day, 1, 31);
	return COLUMN_OF_MONTH[m - 1] + d - 1;
}

void df_explore_column_date(int32_t column, int32_t* out_month, int32_t* out_day)
{
	const int32_t c = df_clamp_i32(column, 0, DF_EXPLORE_CALENDAR_COLUMNS - 1);
	int32_t month = 1;
	while (month < 13 && COLUMN_OF_MONTH[month] <= c)
	{
		++month;
	}
	*out_month = month;
	*out_day = c - COLUMN_OF_MONTH[month - 1] + 1;
}

bool df_explore_column_day(int32_t year, int32_t column, uint32_t* out_day)
{
	if (column < 0 || column >= DF_EXPLORE_CALENDAR_COLUMNS || (column == DF_LEAP_DAY_COLUMN && !is_leap_year(year)))
	{
		return false;
	}
	int32_t month = 0;
	int32_t day = 0;
	df_explore_column_date(column, &month, &day);
	*out_day = df_explore_day(year, month, day);
	return true;
}

dd_status df_explore_columns(const df_explore_model* model, int32_t first_year, df_array* out)
{
	df_array_clear(out);
	if (df_array_reserve(out, DF_EXPLORE_CALENDAR_COLUMNS) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	out->count = DF_EXPLORE_CALENDAR_COLUMNS;
	memset(out->p, 0, DF_EXPLORE_CALENDAR_COLUMNS * sizeof(df_explore_column));
	df_explore_column* cols = (df_explore_column*)out->p;

	for (int32_t year = model->first_year; year <= model->last_year; ++year)
	{
		const bool shown = year >= first_year;
		const bool leap = is_leap_year(year);
		uint32_t day = df_explore_day(year, 1, 1);

		for (int32_t column = 0; column < DF_EXPLORE_CALENDAR_COLUMNS && day <= model->today; ++column)
		{
			if (column == DF_LEAP_DAY_COLUMN && !leap)
			{
				continue;
			}
			const df_explore_representative picture = df_explore_model_day_picture(model, day);
			df_explore_representative_consider(&cols[column].representative, picture.path, picture.rank);
			const df_explore_counts dc = df_explore_model_day_counts(model, day++);
			const uint32_t n = df_explore_counts_total(&dc);
			cols[column].items += n;
			if (!shown)
			{
				continue;
			}
			++cols[column].possible;
			if (n > 0)
			{
				++cols[column].years;
			}
		}
	}

	return DD_OK;
}

df_search df_explore_column_search(int32_t column)
{
	int32_t month = 0;
	int32_t day = 0;
	df_explore_column_date(column, &month, &day);
	df_search s;
	df_search_init(&s);
	(void)df_search_add_day(&s, day, month, 0, DF_DATE_PARTS_ORIGINAL);
	return s;
}

df_search df_map_area_search(const df_map_location_area* area)
{
	df_search s;
	df_search_init(&s);
	const double km = df_map_location_area_search_radius_km(area);
	const dd_string name = df_text_of(dd_view_of(area->name, sizeof area->name));

	if (df_gps_is_valid(area->place_position) && name.len != 0)
	{
		(void)df_search_add_location_name(&s, name, DF_LOCATION_LEVEL_ANY);
		df_search_set_place_distance(&s, km);
	}
	else if (df_gps_is_valid(area->position))
	{
		(void)df_search_add_location_coord(&s, area->position, km);
	}
	return s;
}

df_location df_name_map_area(df_location_cache* locations, const df_map_location_area* area)
{
	df_location selected = df_location_cache_find_largest(locations, area->min_latitude, area->min_longitude,
	                                                      area->max_latitude, area->max_longitude);
	if (selected.id == 0)
	{
		selected = df_location_cache_find_closest(locations, area->position.latitude, area->position.longitude, NULL);
	}

	if (selected.id != 0 && df_gps_is_valid(selected.position) && df_gps_is_valid(area->position) &&
	    df_gps_distance_km(selected.position, area->position) >
	        df_location_attribution_radius_km(selected.population) * 3.0)
	{
		return df_location_empty();
	}

	return selected;
}
