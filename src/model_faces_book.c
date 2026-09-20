// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The face book - the named people and face evidence the user keeps, handed to the face database
// as each change is made, and written to and read from a CSV file. Owned by docs/faces.md#6-the-face-book.

#include "model_faces_book.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "model_items.h"

#include <math.h>
#include <stdio.h>

enum
{
	DF_CSV_VERSION = 5,
	DF_CSV_COLUMNS_COUNT = 9,
	DF_CSV_LEGACY_COLUMNS_COUNT = 12
};

static const double DF_LEAST_SHARE = 0.5;

static const dd_string DF_CSV_FORMAT = DD_STR("Diffractor faces");
static const dd_string DF_CSV_COLUMNS[DF_CSV_COLUMNS_COUNT] = {DD_STR("type"),       DD_STR("person"),
                                                               DD_STR("name"),       DD_STR("model"),
                                                               DD_STR("scale_bits"), DD_STR("values"),
                                                               DD_STR("confirmed"),  DD_STR("hidden"),
                                                               DD_STR("rejected")};
static const dd_string DF_CSV_LEGACY_COLUMNS[DF_CSV_LEGACY_COLUMNS_COUNT] = {DD_STR("type"),     DD_STR("person"),
                                                                             DD_STR("name"),     DD_STR("file"),
                                                                             DD_STR("x"),        DD_STR("y"),
                                                                             DD_STR("width"),    DD_STR("height"),
                                                                             DD_STR("position"), DD_STR("confirmed"),
                                                                             DD_STR("hidden"),   DD_STR("rejected")};

typedef struct df_picture_unsigned
{
	dd_string path;
	size_t count;
} df_picture_unsigned;

/* ---- Signature ----------------------------------------------------------------------------------------------- */

bool df_face_signature_valid(const df_face_signature* s)
{
	uint32_t bits = 0;
	memcpy(&bits, &s->hash.scale, sizeof bits);
	return s->model != 0 && bits > 0 && bits < 0x7f800000u;
}

int32_t df_face_signature_cmp(const df_face_signature* a, const df_face_signature* b)
{
	if (a->model != b->model)
	{
		return a->model < b->model ? -1 : 1;
	}
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; i++)
	{
		if (a->hash.values[i] != b->hash.values[i])
		{
			return a->hash.values[i] < b->hash.values[i] ? -1 : 1;
		}
	}
	uint32_t sa = 0;
	uint32_t sb = 0;
	memcpy(&sa, &a->hash.scale, sizeof sa);
	memcpy(&sb, &b->hash.scale, sizeof sb);
	if (sa != sb)
	{
		return sa < sb ? -1 : 1;
	}
	return 0;
}

bool df_face_signature_eq(const df_face_signature* a, const df_face_signature* b)
{
	return df_face_signature_cmp(a, b) == 0;
}

/* ---- Face mark ----------------------------------------------------------------------------------------------- */

void df_face_mark_init(df_face_mark* m)
{
	memset(m, 0, sizeof *m);
	m->visibility = DF_FACE_VISIBILITY_VISIBLE;
	df_array_init(&m->rejected, sizeof(uint32_t));
}

void df_face_mark_free(df_face_mark* m)
{
	df_array_free(&m->rejected);
	memset(m, 0, sizeof *m);
}

dd_status df_face_mark_copy(df_face_mark* dst, const df_face_mark* src)
{
	const dd_status st = df_array_copy(&dst->rejected, &src->rejected);
	if (st != DD_OK)
	{
		return st;
	}
	dst->box = src->box;
	dst->position = src->position;
	dst->person = src->person;
	dst->visibility = src->visibility;
	dst->has_signature = src->has_signature;
	dst->signature = src->signature;
	return DD_OK;
}

bool df_face_mark_eq(const df_face_mark* a, const df_face_mark* b)
{
	if (a->box.x != b->box.x || a->box.y != b->box.y || a->box.width != b->box.width ||
	    a->box.height != b->box.height || a->position != b->position || a->person != b->person ||
	    a->visibility != b->visibility || a->has_signature != b->has_signature)
	{
		return false;
	}
	if (a->has_signature && !df_face_signature_eq(&a->signature, &b->signature))
	{
		return false;
	}
	if (a->rejected.count != b->rejected.count)
	{
		return false;
	}
	if (a->rejected.count > 0 && memcmp(a->rejected.p, b->rejected.p, a->rejected.count * sizeof(uint32_t)) != 0)
	{
		return false;
	}
	return true;
}

static bool face_marks_array_eq(const df_array* a, const df_array* b)
{
	if (a->count != b->count)
	{
		return false;
	}
	for (size_t i = 0; i < a->count; i++)
	{
		const df_face_mark* ma = (const df_face_mark*)df_array_at(a, i);
		const df_face_mark* mb = (const df_face_mark*)df_array_at(b, i);
		if (!df_face_mark_eq(ma, mb))
		{
			return false;
		}
	}
	return true;
}

static void face_marks_array_free(df_array* marks)
{
	for (size_t i = 0; i < marks->count; i++)
	{
		df_face_mark_free((df_face_mark*)df_array_at(marks, i));
	}
	df_array_free(marks);
}

static dd_status face_marks_array_copy(df_array* dst, const df_array* src)
{
	df_array tmp;
	df_array_init(&tmp, sizeof(df_face_mark));
	if (src->count > 0)
	{
		const dd_status st = df_array_reserve(&tmp, src->count);
		if (st != DD_OK)
		{
			return st;
		}
		for (size_t i = 0; i < src->count; i++)
		{
			df_face_mark* m = (df_face_mark*)df_array_push(&tmp);
			if (m == NULL)
			{
				face_marks_array_free(&tmp);
				return DD_NO_MEMORY;
			}
			df_face_mark_init(m);
			if (df_face_mark_copy(m, (const df_face_mark*)df_array_at(src, i)) != DD_OK)
			{
				face_marks_array_free(&tmp);
				return DD_NO_MEMORY;
			}
		}
	}
	face_marks_array_free(dst);
	*dst = tmp;
	return DD_OK;
}

static void picture_marks_free(df_picture_marks* pm)
{
	face_marks_array_free(&pm->marks);
	pm->path = df_string_empty();
}

static void picture_marks_array_free(df_array* pictures)
{
	for (size_t i = 0; i < pictures->count; i++)
	{
		picture_marks_free((df_picture_marks*)df_array_at(pictures, i));
	}
	df_array_free(pictures);
}

static void signature_entries_array_free(df_array* sigs)
{
	for (size_t i = 0; i < sigs->count; i++)
	{
		df_signature_mark_entry* e = (df_signature_mark_entry*)df_array_at(sigs, i);
		df_face_mark_free(&e->mark);
	}
	df_array_free(sigs);
}

static bool has_u32_sorted(const df_array* arr, uint32_t value)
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

static dd_status add_rejection(df_face_mark* mark, uint32_t id)
{
	const uint32_t* p = (const uint32_t*)mark->rejected.p;
	size_t lo = 0;
	size_t hi = mark->rejected.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (p[mid] < id)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo < mark->rejected.count && p[lo] == id)
	{
		return DD_OK;
	}
	uint32_t* slot = (uint32_t*)df_array_insert(&mark->rejected, lo);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = id;
	return DD_OK;
}

static void erase_rejection(df_face_mark* mark, uint32_t id)
{
	const uint32_t* p = (const uint32_t*)mark->rejected.p;
	size_t lo = 0;
	size_t hi = mark->rejected.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (p[mid] < id)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo < mark->rejected.count && p[lo] == id)
	{
		df_array_remove(&mark->rejected, lo);
	}
}

/* ---- Roster -------------------------------------------------------------------------------------------------- */

static int32_t cmp_kept_person_id(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_kept_person* pa = (const df_kept_person*)a;
	const df_kept_person* pb = (const df_kept_person*)b;
	if (pa->id < pb->id)
	{
		return -1;
	}
	return pa->id > pb->id ? 1 : 0;
}

static int32_t cmp_alias_name(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_face_alias* aa = (const df_face_alias*)a;
	const df_face_alias* ab = (const df_face_alias*)b;
	return txt_icmp(aa->name, ab->name);
}

static void roster_release_fn(df_shared* s)
{
	df_roster* r = (df_roster*)(void*)s;
	df_array_free(&r->people);
	df_array_free(&r->aliases);
}

static df_roster* roster_alloc(void)
{
	df_roster* r = (df_roster*)(void*)df_shared_alloc(sizeof(df_roster), DF_SHARED_FACE_ROSTER, roster_release_fn);
	if (r != NULL)
	{
		df_array_init(&r->people, sizeof(df_kept_person));
		df_array_init(&r->aliases, sizeof(df_face_alias));
	}
	return r;
}

static df_roster* roster_clone(const df_roster* src)
{
	df_roster* r = roster_alloc();
	if (r == NULL)
	{
		return NULL;
	}
	r->loaded_at = src->loaded_at;
	if (df_array_copy(&r->people, &src->people) != DD_OK || df_array_copy(&r->aliases, &src->aliases) != DD_OK)
	{
		df_roster_release(r);
		return NULL;
	}
	return r;
}

const df_roster* df_roster_retain(const df_roster* r)
{
	return (const df_roster*)(const void*)df_shared_retain(r != NULL ? &r->shared : NULL);
}

void df_roster_release(const df_roster* r)
{
	df_shared_release(r != NULL ? &r->shared : NULL);
}

const df_kept_person* df_roster_person(const df_roster* r, uint32_t id)
{
	if (r == NULL)
	{
		return NULL;
	}
	const df_kept_person* p = (const df_kept_person*)r->people.p;
	size_t lo = 0;
	size_t hi = r->people.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		if (p[mid].id < id)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return (lo < r->people.count && p[lo].id == id) ? &p[lo] : NULL;
}

static const df_face_alias* roster_find_alias(const df_roster* r, dd_string name)
{
	if (r == NULL || r->aliases.count == 0)
	{
		return NULL;
	}
	const df_face_alias* a = (const df_face_alias*)r->aliases.p;
	size_t lo = 0;
	size_t hi = r->aliases.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const int32_t c = txt_icmp(a[mid].name, name);
		if (c < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return (lo < r->aliases.count && txt_icmp(a[lo].name, name) == 0) ? &a[lo] : NULL;
}

static dd_status roster_set_alias(df_roster* r, dd_string name, uint32_t person)
{
	const dd_string interned = df_intern(name);
	df_face_alias* a = (df_face_alias*)r->aliases.p;
	size_t lo = 0;
	size_t hi = r->aliases.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const int32_t c = txt_icmp(a[mid].name, interned);
		if (c < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo < r->aliases.count && txt_icmp(a[lo].name, interned) == 0)
	{
		a[lo].name = interned;
		a[lo].person = person;
		return DD_OK;
	}
	df_face_alias* slot = (df_face_alias*)df_array_insert(&r->aliases, lo);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	slot->name = interned;
	slot->person = person;
	return DD_OK;
}

static void roster_erase_alias(df_roster* r, dd_string name)
{
	const df_face_alias* a = (const df_face_alias*)r->aliases.p;
	size_t lo = 0;
	size_t hi = r->aliases.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const int32_t c = txt_icmp(a[mid].name, name);
		if (c < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo < r->aliases.count && txt_icmp(a[lo].name, name) == 0)
	{
		df_array_remove(&r->aliases, lo);
	}
}

dd_string df_roster_canonical_name(const df_roster* r, dd_string name)
{
	if (r == NULL || r->aliases.count == 0)
	{
		return name;
	}
	const df_face_alias* found = roster_find_alias(r, txt_str_trim(name));
	if (found != NULL)
	{
		const df_kept_person* kept = df_roster_person(r, found->person);
		if (kept != NULL)
		{
			return kept->name;
		}
	}
	return name;
}

const df_kept_person* df_roster_named(const df_roster* r, dd_string name)
{
	const dd_string trimmed = txt_str_trim(name);
	if (r == NULL || trimmed.len == 0)
	{
		return NULL;
	}
	const df_face_alias* alias = roster_find_alias(r, trimmed);
	if (alias != NULL)
	{
		return df_roster_person(r, alias->person);
	}
	for (size_t i = 0; i < r->people.count; i++)
	{
		const df_kept_person* p = (const df_kept_person*)df_array_at(&r->people, i);
		if (txt_icmp(p->name, trimmed) == 0)
		{
			return p;
		}
	}
	return NULL;
}

/* ---- Box overlap & matching ---------------------------------------------------------------------------------- */

static double box_union_share(df_rectd a, df_rectd b)
{
	const double a_right = a.x + a.width;
	const double b_right = b.x + b.width;
	const double a_bottom = a.y + a.height;
	const double b_bottom = b.y + b.height;
	const double width = (a_right < b_right ? a_right : b_right) - (a.x > b.x ? a.x : b.x);
	const double height = (a_bottom < b_bottom ? a_bottom : b_bottom) - (a.y > b.y ? a.y : b.y);
	if (width <= 0.0 || height <= 0.0)
	{
		return 0.0;
	}
	const double intersection = width * height;
	const double total = a.width * a.height + b.width * b.height - intersection;
	return total > 0.0 ? intersection / total : 0.0;
}

const df_face_mark* df_faces_find_mark(df_face_mark_view marks, df_rectd box, int32_t position)
{
	size_t best = SIZE_MAX;
	double best_share = DF_LEAST_SHARE;
	for (size_t i = 0; i < marks.len; i++)
	{
		const double share = box_union_share(marks.p[i].box, box);
		if (share < DF_LEAST_SHARE)
		{
			continue;
		}
		if (best == SIZE_MAX || share > best_share || (share == best_share && marks.p[i].position == position))
		{
			best = i;
			best_share = share;
		}
	}
	return best != SIZE_MAX ? &marks.p[best] : NULL;
}

typedef struct df_match_pair
{
	double share;
	int32_t mark;
	int32_t face;
} df_match_pair;

static int32_t cmp_match_pair(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_match_pair* pa = (const df_match_pair*)a;
	const df_match_pair* pb = (const df_match_pair*)b;
	if (pa->share != pb->share)
	{
		return pa->share > pb->share ? -1 : 1;
	}
	if (pa->mark != pb->mark)
	{
		return pa->mark < pb->mark ? -1 : 1;
	}
	if (pa->face != pb->face)
	{
		return pa->face < pb->face ? -1 : 1;
	}
	return 0;
}

typedef struct df_opt_sig_view
{
	const bool* has;
	const df_face_signature* sig;
	size_t len;
} df_opt_sig_view;

static dd_status match_positions(df_face_mark_view marks, df_rectd_view boxes, dd_view_i32 positions,
                                 df_opt_sig_view signatures, df_array* out_indices)
{
	df_array pairs;
	df_array_init(&pairs, sizeof(df_match_pair));
	for (size_t m = 0; m < marks.len; m++)
	{
		for (size_t f = 0; f < boxes.len; f++)
		{
			if (signatures.len > 0 && marks.p[m].has_signature)
			{
				if (!signatures.has[f] || !df_face_signature_eq(&marks.p[m].signature, &signatures.sig[f]))
				{
					continue;
				}
			}
			const double share = box_union_share(marks.p[m].box, boxes.p[f]);
			const int32_t pos = positions.len == 0 ? (int32_t)f : positions.p[f];
			if (share >= DF_LEAST_SHARE)
			{
				df_match_pair* pair = (df_match_pair*)df_array_push(&pairs);
				if (pair == NULL)
				{
					df_array_free(&pairs);
					return DD_NO_MEMORY;
				}
				pair->share = share + (marks.p[m].position == pos ? 1e-6 : 0.0);
				pair->mark = (int32_t)m;
				pair->face = (int32_t)f;
			}
		}
	}
	if (df_array_sort(&pairs, cmp_match_pair, NULL) != DD_OK)
	{
		df_array_free(&pairs);
		return DD_NO_MEMORY;
	}

	df_array result;
	df_array_init(&result, sizeof(int32_t));
	df_array taken;
	df_array_init(&taken, sizeof(uint8_t));
	if (df_array_reserve(&result, marks.len) != DD_OK || df_array_reserve(&taken, boxes.len) != DD_OK)
	{
		df_array_free(&pairs);
		df_array_free(&result);
		df_array_free(&taken);
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < marks.len; i++)
	{
		int32_t* v = (int32_t*)df_array_push(&result);
		*v = -1;
	}
	for (size_t i = 0; i < boxes.len; i++)
	{
		(void)df_array_push(&taken);
	}

	int32_t* res_p = (int32_t*)result.p;
	uint8_t* taken_p = (uint8_t*)taken.p;
	for (size_t i = 0; i < pairs.count; i++)
	{
		const df_match_pair* p = (const df_match_pair*)df_array_at(&pairs, i);
		if (res_p[p->mark] >= 0 || taken_p[p->face] != 0)
		{
			continue;
		}
		res_p[p->mark] = p->face;
		taken_p[p->face] = 1;
	}

	df_array_free(&pairs);
	df_array_free(&taken);
	df_array_free(out_indices);
	*out_indices = result;
	return DD_OK;
}

dd_status df_faces_match_marks(df_face_mark_view marks, df_rectd_view boxes, df_array* out_indices)
{
	const dd_view_i32 no_pos = {NULL, 0};
	const df_opt_sig_view no_sigs = {NULL, NULL, 0};
	return match_positions(marks, boxes, no_pos, no_sigs, out_indices);
}

/* ---- Book write / edit / placed_faces ------------------------------------------------------------------------ */

void df_book_write_init(df_book_write* w)
{
	memset(w, 0, sizeof *w);
	df_array_init(&w->people, sizeof(df_kept_person));
	df_array_init(&w->people_removed, sizeof(uint32_t));
	df_array_init(&w->aliases, sizeof(df_face_alias));
	df_array_init(&w->pictures, sizeof(df_picture_marks));
	df_array_init(&w->signatures, sizeof(df_signature_mark_entry));
}

void df_book_write_free(df_book_write* w)
{
	df_array_free(&w->people);
	df_array_free(&w->people_removed);
	df_array_free(&w->aliases);
	picture_marks_array_free(&w->pictures);
	signature_entries_array_free(&w->signatures);
	memset(w, 0, sizeof *w);
}

bool df_book_write_empty(const df_book_write* w)
{
	return !w->clear && w->people.count == 0 && w->people_removed.count == 0 && w->aliases.count == 0 &&
	       w->pictures.count == 0 && w->signatures.count == 0;
}

dd_status df_book_write_copy(df_book_write* dst, const df_book_write* src)
{
	df_book_write tmp;
	df_book_write_init(&tmp);
	tmp.generation = src->generation;
	tmp.clear = src->clear;
	if (df_array_copy(&tmp.people, &src->people) != DD_OK ||
	    df_array_copy(&tmp.people_removed, &src->people_removed) != DD_OK ||
	    df_array_copy(&tmp.aliases, &src->aliases) != DD_OK)
	{
		df_book_write_free(&tmp);
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < src->pictures.count; i++)
	{
		const df_picture_marks* spm = (const df_picture_marks*)df_array_at(&src->pictures, i);
		df_picture_marks* dpm = (df_picture_marks*)df_array_push(&tmp.pictures);
		if (dpm == NULL)
		{
			df_book_write_free(&tmp);
			return DD_NO_MEMORY;
		}
		dpm->path = spm->path;
		df_array_init(&dpm->marks, sizeof(df_face_mark));
		if (face_marks_array_copy(&dpm->marks, &spm->marks) != DD_OK)
		{
			df_book_write_free(&tmp);
			return DD_NO_MEMORY;
		}
	}
	for (size_t i = 0; i < src->signatures.count; i++)
	{
		const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&src->signatures, i);
		df_signature_mark_entry* de = (df_signature_mark_entry*)df_array_push(&tmp.signatures);
		if (de == NULL)
		{
			df_book_write_free(&tmp);
			return DD_NO_MEMORY;
		}
		de->key = se->key;
		de->has_mark = se->has_mark;
		df_face_mark_init(&de->mark);
		if (se->has_mark && df_face_mark_copy(&de->mark, &se->mark) != DD_OK)
		{
			df_book_write_free(&tmp);
			return DD_NO_MEMORY;
		}
	}
	df_book_write_free(dst);
	*dst = tmp;
	return DD_OK;
}

void df_book_edit_init(df_book_edit* e)
{
	memset(e, 0, sizeof *e);
	df_book_write_init(&e->reverse);
}

void df_book_edit_free(df_book_edit* e)
{
	df_roster_release(e->before);
	df_roster_release(e->after);
	df_book_write_free(&e->reverse);
	memset(e, 0, sizeof *e);
}

void df_placed_faces_init(df_placed_faces* p)
{
	df_book_edit_init(&p->edit);
	df_array_init(&p->people, sizeof(uint32_t));
}

void df_placed_faces_free(df_placed_faces* p)
{
	df_book_edit_free(&p->edit);
	df_array_free(&p->people);
}

/* ---- Signature sorted array helpers -------------------------------------------------------------------------- */

static size_t sig_find_index(const df_array* sigs, const df_face_signature* key, bool* found)
{
	const df_signature_mark_entry* p = (const df_signature_mark_entry*)sigs->p;
	size_t lo = 0;
	size_t hi = sigs->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const int32_t c = df_face_signature_cmp(&p[mid].key, key);
		if (c < 0)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	if (found != NULL)
	{
		*found = (lo < sigs->count && df_face_signature_eq(&p[lo].key, key));
	}
	return lo;
}

static const df_signature_mark_entry* sig_find(const df_array* sigs, const df_face_signature* key)
{
	bool found = false;
	const size_t idx = sig_find_index(sigs, key, &found);
	return found ? (const df_signature_mark_entry*)df_array_at(sigs, idx) : NULL;
}

static dd_status sig_set(df_array* sigs, const df_face_signature* key, bool has_mark, const df_face_mark* mark)
{
	bool found = false;
	const size_t idx = sig_find_index(sigs, key, &found);
	if (found)
	{
		df_signature_mark_entry* e = (df_signature_mark_entry*)df_array_at(sigs, idx);
		e->has_mark = has_mark;
		if (has_mark)
		{
			return df_face_mark_copy(&e->mark, mark);
		}
		df_face_mark_free(&e->mark);
		df_face_mark_init(&e->mark);
		return DD_OK;
	}
	df_signature_mark_entry* e = (df_signature_mark_entry*)df_array_insert(sigs, idx);
	if (e == NULL)
	{
		return DD_NO_MEMORY;
	}
	e->key = *key;
	e->has_mark = has_mark;
	df_face_mark_init(&e->mark);
	if (has_mark && df_face_mark_copy(&e->mark, mark) != DD_OK)
	{
		df_face_mark_free(&e->mark);
		df_array_remove(sigs, idx);
		return DD_NO_MEMORY;
	}
	return DD_OK;
}

static void sig_erase(df_array* sigs, const df_face_signature* key)
{
	bool found = false;
	const size_t idx = sig_find_index(sigs, key, &found);
	if (found)
	{
		df_signature_mark_entry* e = (df_signature_mark_entry*)df_array_at(sigs, idx);
		df_face_mark_free(&e->mark);
		df_array_remove(sigs, idx);
	}
}

/* ---- Marks by path helpers ----------------------------------------------------------------------------------- */

static df_picture_marks* marks_find_mut(df_face_book* book, dd_string path)
{
	uint64_t idx = 0;
	if (!df_hash_get(&book->marks_by_path, df_item_key(path), &idx))
	{
		return NULL;
	}
	return (df_picture_marks*)df_array_at(&book->marks, (size_t)idx);
}

static const df_picture_marks* marks_find(const df_face_book* book, dd_string path)
{
	uint64_t idx = 0;
	if (!df_hash_get(&book->marks_by_path, df_item_key(path), &idx))
	{
		return NULL;
	}
	return (const df_picture_marks*)df_array_at(&book->marks, (size_t)idx);
}

static dd_status marks_set_picture(df_face_book* book, dd_string path, const df_array* new_marks)
{
	const dd_string interned = df_intern(path);
	const uint64_t key = df_item_key(interned);
	uint64_t idx = 0;
	if (df_hash_get(&book->marks_by_path, key, &idx))
	{
		df_picture_marks* pm = (df_picture_marks*)df_array_at(&book->marks, (size_t)idx);
		return face_marks_array_copy(&pm->marks, new_marks);
	}
	const size_t new_idx = book->marks.count;
	df_picture_marks* pm = (df_picture_marks*)df_array_push(&book->marks);
	if (pm == NULL)
	{
		return DD_NO_MEMORY;
	}
	pm->path = interned;
	df_array_init(&pm->marks, sizeof(df_face_mark));
	if (face_marks_array_copy(&pm->marks, new_marks) != DD_OK)
	{
		df_array_remove(&book->marks, new_idx);
		return DD_NO_MEMORY;
	}
	if (df_hash_put(&book->marks_by_path, key, (uint64_t)new_idx) != DD_OK)
	{
		picture_marks_free(pm);
		df_array_remove(&book->marks, new_idx);
		return DD_NO_MEMORY;
	}
	return DD_OK;
}

static void marks_erase_picture(df_face_book* book, dd_string path)
{
	const uint64_t key = df_item_key(path);
	uint64_t idx64 = 0;
	if (!df_hash_get(&book->marks_by_path, key, &idx64))
	{
		return;
	}
	const size_t idx = (size_t)idx64;
	const size_t last = book->marks.count - 1u;
	df_picture_marks* pm = (df_picture_marks*)df_array_at(&book->marks, idx);
	picture_marks_free(pm);
	(void)df_hash_remove(&book->marks_by_path, key);
	if (idx != last)
	{
		df_picture_marks* tail = (df_picture_marks*)df_array_at(&book->marks, last);
		*pm = *tail;
		(void)df_hash_put(&book->marks_by_path, df_item_key(pm->path), (uint64_t)idx);
	}
	df_array_remove(&book->marks, last);
}

static void count_unsigned(df_face_book* book, dd_string path, const df_array* marks)
{
	size_t count = 0;
	for (size_t i = 0; i < marks->count; i++)
	{
		const df_face_mark* m = (const df_face_mark*)df_array_at(marks, i);
		if (!m->has_signature)
		{
			count++;
		}
	}
	const uint64_t key = df_item_key(path);
	uint64_t idx64 = 0;
	if (df_hash_get(&book->unsigned_by_path, key, &idx64))
	{
		const size_t idx = (size_t)idx64;
		df_picture_unsigned* u = (df_picture_unsigned*)df_array_at(&book->unsigned_counts, idx);
		book->unportable -= u->count;
		if (count > 0)
		{
			u->count = count;
			book->unportable += count;
		}
		else
		{
			const size_t last = book->unsigned_counts.count - 1u;
			(void)df_hash_remove(&book->unsigned_by_path, key);
			if (idx != last)
			{
				df_picture_unsigned* tail = (df_picture_unsigned*)df_array_at(&book->unsigned_counts, last);
				*u = *tail;
				(void)df_hash_put(&book->unsigned_by_path, df_item_key(u->path), (uint64_t)idx);
			}
			df_array_remove(&book->unsigned_counts, last);
		}
	}
	else if (count > 0)
	{
		const size_t new_idx = book->unsigned_counts.count;
		df_picture_unsigned* u = (df_picture_unsigned*)df_array_push(&book->unsigned_counts);
		if (u != NULL)
		{
			u->path = df_intern(path);
			u->count = count;
			(void)df_hash_put(&book->unsigned_by_path, key, (uint64_t)new_idx);
			book->unportable += count;
		}
	}
}

/* ---- Book lifecycle & publish -------------------------------------------------------------------------------- */

void df_face_book_init(df_face_book* book)
{
	memset(book, 0, sizeof *book);
	book->roster = roster_alloc();
	df_array_init(&book->marks, sizeof(df_picture_marks));
	df_hash_init(&book->marks_by_path);
	df_array_init(&book->signatures, sizeof(df_signature_mark_entry));
	df_array_init(&book->unsigned_counts, sizeof(df_picture_unsigned));
	df_hash_init(&book->unsigned_by_path);
	book->next_id = 1;
	book->generation = 1;
	df_array_init(&book->pending, sizeof(df_book_write));
}

void df_face_book_free(df_face_book* book)
{
	df_roster_release(book->roster);
	picture_marks_array_free(&book->marks);
	df_hash_free(&book->marks_by_path);
	signature_entries_array_free(&book->signatures);
	df_array_free(&book->unsigned_counts);
	df_hash_free(&book->unsigned_by_path);
	for (size_t i = 0; i < book->pending.count; i++)
	{
		df_book_write_free((df_book_write*)df_array_at(&book->pending, i));
	}
	df_array_free(&book->pending);
	memset(book, 0, sizeof *book);
}

void df_face_book_persist_to(df_face_book* book, df_book_persist_fn* persist, void* ctx)
{
	sys_mutex_lock_exclusive(&book->rw);
	book->persist = persist;
	book->persist_ctx = ctx;
	sys_mutex_unlock_exclusive(&book->rw);
}

/* Must be called with book->rw held exclusively. Takes ownership of write's arrays.
   Unlocks and relocks book->rw while calling persist. */
static void book_publish_locked(df_face_book* book, df_book_write* write)
{
	if (write->clear)
	{
		df_array_clear(&book->unsigned_counts);
		df_hash_clear(&book->unsigned_by_path);
		book->unportable = 0;
	}
	for (size_t i = 0; i < write->pictures.count; i++)
	{
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&write->pictures, i);
		count_unsigned(book, pm->path, &pm->marks);
	}
	book->generation++;
	write->generation = book->generation;
	if (book->persist == NULL || df_book_write_empty(write))
	{
		df_book_write_free(write);
		return;
	}
	df_book_write* slot = (df_book_write*)df_array_push(&book->pending);
	if (slot == NULL)
	{
		df_book_write_free(write);
		return;
	}
	*slot = *write;
	memset(write, 0, sizeof *write);

	if (book->publishing)
	{
		return;
	}
	book->publishing = true;
	while (book->pending.count > 0)
	{
		df_book_write next = *(df_book_write*)df_array_at(&book->pending, 0);
		df_array_remove(&book->pending, 0);
		df_book_persist_fn* persist = book->persist;
		void* ctx = book->persist_ctx;
		sys_mutex_unlock_exclusive(&book->rw);
		persist(ctx, &next);
		sys_mutex_lock_exclusive(&book->rw);
	}
	book->publishing = false;
}

static uint32_t take_id(df_face_book* book)
{
	return book->next_id <= UINT32_MAX ? (uint32_t)(book->next_id++) : 0;
}

dd_status df_face_book_load(df_face_book* book, df_array* people, df_array* aliases, df_array* marks,
                            df_array* signatures)
{
	df_roster* new_roster = roster_alloc();
	if (new_roster == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (df_array_copy(&new_roster->people, people) != DD_OK || df_array_copy(&new_roster->aliases, aliases) != DD_OK ||
	    df_array_sort(&new_roster->people, cmp_kept_person_id, NULL) != DD_OK ||
	    df_array_sort(&new_roster->aliases, cmp_alias_name, NULL) != DD_OK)
	{
		df_roster_release(new_roster);
		return DD_NO_MEMORY;
	}

	uint64_t next = 1;
	if (new_roster->people.count > 0)
	{
		const df_kept_person* last = (const df_kept_person*)df_array_last(&new_roster->people);
		next = (uint64_t)last->id + 1u;
	}

	df_array clean_sigs;
	df_array_init(&clean_sigs, sizeof(df_signature_mark_entry));
	for (size_t i = 0; i < signatures->count; i++)
	{
		df_signature_mark_entry* e = (df_signature_mark_entry*)df_array_at(signatures, i);
		if (!df_face_signature_valid(&e->key) || !e->has_mark)
		{
			continue;
		}
		df_face_mark cleaned = e->mark;
		cleaned.box = (df_rectd){0.0, 0.0, 0.0, 0.0};
		cleaned.position = 0;
		cleaned.has_signature = false;
		cleaned.signature = (df_face_signature){0};
		if (sig_set(&clean_sigs, &e->key, true, &cleaned) != DD_OK)
		{
			signature_entries_array_free(&clean_sigs);
			df_roster_release(new_roster);
			return DD_NO_MEMORY;
		}
	}

	for (size_t i = 0; i < marks->count; i++)
	{
		df_picture_marks* pm = (df_picture_marks*)df_array_at(marks, i);
		for (size_t j = 0; j < pm->marks.count; j++)
		{
			df_face_mark* m = (df_face_mark*)df_array_at(&pm->marks, j);
			if (m->has_signature && sig_find(&clean_sigs, &m->signature) == NULL)
			{
				m->has_signature = false;
				m->signature = (df_face_signature){0};
			}
		}
	}

	df_hash new_marks_by_path;
	df_hash_init(&new_marks_by_path);
	for (size_t i = 0; i < marks->count; i++)
	{
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(marks, i);
		if (df_hash_put(&new_marks_by_path, df_item_key(pm->path), (uint64_t)i) != DD_OK)
		{
			df_hash_free(&new_marks_by_path);
			signature_entries_array_free(&clean_sigs);
			df_roster_release(new_roster);
			return DD_NO_MEMORY;
		}
	}

	sys_mutex_lock_exclusive(&book->rw);
	book->generation++;
	new_roster->loaded_at = book->generation;
	df_roster_release(book->roster);
	book->roster = new_roster;

	picture_marks_array_free(&book->marks);
	book->marks = *marks;
	df_array_init(marks, sizeof(df_picture_marks));

	df_hash_free(&book->marks_by_path);
	book->marks_by_path = new_marks_by_path;

	signature_entries_array_free(&book->signatures);
	book->signatures = clean_sigs;

	df_array_clear(&book->unsigned_counts);
	df_hash_clear(&book->unsigned_by_path);
	book->unportable = 0;
	for (size_t i = 0; i < book->marks.count; i++)
	{
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&book->marks, i);
		count_unsigned(book, pm->path, &pm->marks);
	}
	book->next_id = next;
	sys_mutex_unlock_exclusive(&book->rw);

	df_array_free(people);
	df_array_free(aliases);
	signature_entries_array_free(signatures);
	return DD_OK;
}

void df_face_book_set_read_only(df_face_book* book, bool read_only)
{
	sys_atomic_store_u32(&book->read_only, read_only ? 1u : 0u);
}

bool df_face_book_is_read_only(const df_face_book* book)
{
	return sys_atomic_load_u32(&book->read_only) != 0;
}

uint64_t df_face_book_generation(df_face_book* book)
{
	sys_mutex_lock_shared(&book->rw);
	const uint64_t gen = book->generation;
	sys_mutex_unlock_shared(&book->rw);
	return gen;
}

const df_roster* df_face_book_people(df_face_book* book)
{
	sys_mutex_lock_shared(&book->rw);
	const df_roster* r = df_roster_retain(book->roster);
	sys_mutex_unlock_shared(&book->rw);
	return r;
}

dd_status df_face_book_whole(df_face_book* book, df_book_write* out)
{
	df_book_write tmp;
	df_book_write_init(&tmp);
	sys_mutex_lock_shared(&book->rw);
	tmp.generation = book->generation;
	tmp.clear = true;
	dd_status st = df_array_copy(&tmp.people, &book->roster->people);
	if (st == DD_OK)
	{
		st = df_array_copy(&tmp.aliases, &book->roster->aliases);
	}
	for (size_t i = 0; st == DD_OK && i < book->signatures.count; i++)
	{
		const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&book->signatures, i);
		st = sig_set(&tmp.signatures, &se->key, se->has_mark, &se->mark);
	}
	for (size_t i = 0; st == DD_OK && i < book->marks.count; i++)
	{
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&book->marks, i);
		if (pm->marks.count == 0)
		{
			continue;
		}
		df_picture_marks* dpm = (df_picture_marks*)df_array_push(&tmp.pictures);
		if (dpm == NULL)
		{
			st = DD_NO_MEMORY;
			break;
		}
		dpm->path = pm->path;
		df_array_init(&dpm->marks, sizeof(df_face_mark));
		st = face_marks_array_copy(&dpm->marks, &pm->marks);
	}
	sys_mutex_unlock_shared(&book->rw);
	if (st != DD_OK)
	{
		df_book_write_free(&tmp);
		return st;
	}
	df_book_write_free(out);
	*out = tmp;
	return DD_OK;
}

static dd_status project_mark(df_face_mark* mark, const df_face_mark* exact)
{
	mark->person = exact->person;
	mark->visibility = exact->visibility;
	return df_array_copy(&mark->rejected, &exact->rejected);
}

static dd_status project_marks_array(df_array* marks, const df_array* signatures)
{
	for (size_t i = 0; i < marks->count; i++)
	{
		df_face_mark* m = (df_face_mark*)df_array_at(marks, i);
		if (m->has_signature)
		{
			const df_signature_mark_entry* e = sig_find(signatures, &m->signature);
			if (e != NULL && e->has_mark)
			{
				const dd_status st = project_mark(m, &e->mark);
				if (st != DD_OK)
				{
					return st;
				}
			}
		}
	}
	return DD_OK;
}

dd_status df_face_book_marks(df_face_book* book, dd_string path, df_array* out_marks)
{
	df_array tmp;
	df_array_init(&tmp, sizeof(df_face_mark));
	sys_mutex_lock_shared(&book->rw);
	const df_picture_marks* pm = marks_find(book, path);
	dd_status st = DD_OK;
	if (pm != NULL)
	{
		st = face_marks_array_copy(&tmp, &pm->marks);
		if (st == DD_OK)
		{
			st = project_marks_array(&tmp, &book->signatures);
		}
	}
	sys_mutex_unlock_shared(&book->rw);
	if (st != DD_OK)
	{
		face_marks_array_free(&tmp);
		return st;
	}
	face_marks_array_free(out_marks);
	*out_marks = tmp;
	return DD_OK;
}

dd_status df_face_book_all_marks(df_face_book* book, df_array* out_pictures)
{
	df_array tmp;
	df_array_init(&tmp, sizeof(df_picture_marks));
	sys_mutex_lock_shared(&book->rw);
	dd_status st = df_array_reserve(&tmp, book->marks.count);
	for (size_t i = 0; st == DD_OK && i < book->marks.count; i++)
	{
		const df_picture_marks* spm = (const df_picture_marks*)df_array_at(&book->marks, i);
		df_picture_marks* dpm = (df_picture_marks*)df_array_push(&tmp);
		if (dpm == NULL)
		{
			st = DD_NO_MEMORY;
			break;
		}
		dpm->path = spm->path;
		df_array_init(&dpm->marks, sizeof(df_face_mark));
		st = face_marks_array_copy(&dpm->marks, &spm->marks);
		if (st == DD_OK)
		{
			st = project_marks_array(&dpm->marks, &book->signatures);
		}
	}
	sys_mutex_unlock_shared(&book->rw);
	if (st != DD_OK)
	{
		picture_marks_array_free(&tmp);
		return st;
	}
	picture_marks_array_free(out_pictures);
	*out_pictures = tmp;
	return DD_OK;
}

dd_status df_face_book_all_signatures(df_face_book* book, df_array* out_signatures)
{
	df_array tmp;
	df_array_init(&tmp, sizeof(df_signature_mark_entry));
	sys_mutex_lock_shared(&book->rw);
	dd_status st = df_array_reserve(&tmp, book->signatures.count);
	for (size_t i = 0; st == DD_OK && i < book->signatures.count; i++)
	{
		const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&book->signatures, i);
		df_signature_mark_entry* de = (df_signature_mark_entry*)df_array_push(&tmp);
		if (de == NULL)
		{
			st = DD_NO_MEMORY;
			break;
		}
		de->key = se->key;
		de->has_mark = se->has_mark;
		df_face_mark_init(&de->mark);
		if (se->has_mark)
		{
			st = df_face_mark_copy(&de->mark, &se->mark);
		}
	}
	sys_mutex_unlock_shared(&book->rw);
	if (st != DD_OK)
	{
		signature_entries_array_free(&tmp);
		return st;
	}
	signature_entries_array_free(out_signatures);
	*out_signatures = tmp;
	return DD_OK;
}

bool df_face_book_signature_mark(df_face_book* book, const df_face_signature* key, df_face_mark* out)
{
	sys_mutex_lock_shared(&book->rw);
	const df_signature_mark_entry* e = sig_find(&book->signatures, key);
	bool ok = false;
	if (e != NULL && e->has_mark)
	{
		ok = (df_face_mark_copy(out, &e->mark) == DD_OK);
	}
	sys_mutex_unlock_shared(&book->rw);
	return ok;
}

size_t df_face_book_unportable_count(df_face_book* book)
{
	sys_mutex_lock_shared(&book->rw);
	const size_t c = book->unportable;
	sys_mutex_unlock_shared(&book->rw);
	return c;
}

size_t df_face_book_mark_count(df_face_book* book)
{
	sys_mutex_lock_shared(&book->rw);
	const size_t c = book->unportable + book->signatures.count;
	sys_mutex_unlock_shared(&book->rw);
	return c;
}

/* ---- Mutations ----------------------------------------------------------------------------------------------- */

uint32_t df_face_book_create(df_face_book* book, dd_string name)
{
	const dd_string trimmed = txt_str_trim(name);
	if (trimmed.len == 0 || df_face_book_is_read_only(book))
	{
		return 0;
	}
	sys_mutex_lock_exclusive(&book->rw);
	const df_kept_person* known = df_roster_named(book->roster, trimmed);
	if (known != NULL)
	{
		const uint32_t id = known->id;
		sys_mutex_unlock_exclusive(&book->rw);
		return id;
	}
	df_roster* changed = roster_clone(book->roster);
	if (changed == NULL)
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return 0;
	}
	const uint32_t id = take_id(book);
	if (id == 0)
	{
		df_roster_release(changed);
		sys_mutex_unlock_exclusive(&book->rw);
		return 0;
	}
	const df_kept_person person = {id, df_intern(trimmed)};
	df_kept_person* pushed = (df_kept_person*)df_array_push(&changed->people);
	if (pushed == NULL)
	{
		df_roster_release(changed);
		sys_mutex_unlock_exclusive(&book->rw);
		return 0;
	}
	*pushed = person;
	df_roster_release(book->roster);
	book->roster = changed;

	df_book_write write;
	df_book_write_init(&write);
	df_kept_person* wp = (df_kept_person*)df_array_push(&write.people);
	if (wp != NULL)
	{
		*wp = person;
		book_publish_locked(book, &write);
	}
	else
	{
		df_book_write_free(&write);
	}
	sys_mutex_unlock_exclusive(&book->rw);
	return id;
}

bool df_face_book_rename(df_face_book* book, uint32_t person, dd_string name, bool keep_former_name)
{
	const dd_string trimmed = txt_str_trim(name);
	sys_mutex_lock_exclusive(&book->rw);
	const df_kept_person* was = df_roster_person(book->roster, person);
	if (was == NULL || trimmed.len == 0 || df_face_book_is_read_only(book))
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	const df_kept_person* other = df_roster_named(book->roster, trimmed);
	if (other != NULL && other->id != person)
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	if (dd_string_eq(was->name, trimmed))
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return true;
	}
	const dd_string former = was->name;
	const size_t idx = (size_t)(was - (const df_kept_person*)book->roster->people.p);
	df_roster* changed = roster_clone(book->roster);
	if (changed == NULL)
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	df_kept_person* renamed = (df_kept_person*)df_array_at(&changed->people, idx);
	renamed->name = df_intern(trimmed);

	df_book_write write;
	df_book_write_init(&write);
	const df_face_alias* existing_alias = roster_find_alias(changed, trimmed);
	if (existing_alias != NULL)
	{
		df_face_alias* wa = (df_face_alias*)df_array_push(&write.aliases);
		if (wa != NULL)
		{
			wa->name = existing_alias->name;
			wa->person = 0;
		}
		roster_erase_alias(changed, trimmed);
	}
	if (keep_former_name && txt_icmp(former, trimmed) != 0)
	{
		if (roster_set_alias(changed, former, person) == DD_OK)
		{
			df_face_alias* wa = (df_face_alias*)df_array_push(&write.aliases);
			if (wa != NULL)
			{
				wa->name = former;
				wa->person = person;
			}
		}
	}
	df_kept_person* wp = (df_kept_person*)df_array_push(&write.people);
	if (wp != NULL)
	{
		*wp = *renamed;
	}
	df_roster_release(book->roster);
	book->roster = changed;
	book_publish_locked(book, &write);
	sys_mutex_unlock_exclusive(&book->rw);
	return true;
}

static bool join_legacy(df_face_mark* merged, const df_face_mark* other)
{
	if ((merged->person != 0 && other->person != 0 && merged->person != other->person) ||
	    (other->person != 0 && has_u32_sorted(&merged->rejected, other->person)) ||
	    (merged->person != 0 && has_u32_sorted(&other->rejected, merged->person)))
	{
		return false;
	}
	if (merged->person == 0)
	{
		merged->person = other->person;
	}
	if (other->visibility > merged->visibility)
	{
		merged->visibility = other->visibility;
	}
	for (size_t i = 0; i < other->rejected.count; i++)
	{
		const uint32_t id = *(const uint32_t*)df_array_at(&other->rejected, i);
		(void)add_rejection(merged, id);
	}
	return true;
}

bool df_face_book_bind_signatures(df_face_book* book, df_face_binding_view bindings, uint64_t expected_generation)
{
	typedef struct df_bind_mark_ref
	{
		dd_string path;
		df_face_mark* mark;
	} df_bind_mark_ref;

	typedef struct df_bind_group
	{
		df_face_signature key;
		df_face_mark merged;
		bool conflict;
		df_array marks; /* df_bind_mark_ref */
	} df_bind_group;

	typedef struct df_claimed_mark
	{
		df_face_mark* mark;
		df_face_signature sig;
	} df_claimed_mark;

	sys_mutex_lock_exclusive(&book->rw);
	if (book->generation != expected_generation || df_face_book_is_read_only(book))
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}

	df_array groups;
	df_array_init(&groups, sizeof(df_bind_group));
	df_array claimed;
	df_array_init(&claimed, sizeof(df_claimed_mark));

	for (size_t i = 0; i < bindings.len; i++)
	{
		const df_face_binding* b = &bindings.p[i];
		if (b->was.has_signature || !b->ref.has_signature || !df_face_signature_valid(&b->ref.signature))
		{
			continue;
		}
		df_picture_marks* pic = marks_find_mut(book, b->ref.path);
		if (pic == NULL)
		{
			continue;
		}
		size_t found_idx = SIZE_MAX;
		for (size_t m = 0; m < pic->marks.count; m++)
		{
			if (df_face_mark_eq((const df_face_mark*)df_array_at(&pic->marks, m), &b->was))
			{
				found_idx = m;
				break;
			}
		}
		if (found_idx == SIZE_MAX)
		{
			continue;
		}
		df_face_mark* mark_ptr = (df_face_mark*)df_array_at(&pic->marks, found_idx);

		df_bind_group* g = NULL;
		for (size_t gi = 0; gi < groups.count; gi++)
		{
			df_bind_group* cand = (df_bind_group*)df_array_at(&groups, gi);
			if (df_face_signature_eq(&cand->key, &b->ref.signature))
			{
				g = cand;
				break;
			}
		}
		if (g == NULL)
		{
			g = (df_bind_group*)df_array_push(&groups);
			if (g == NULL)
			{
				continue;
			}
			g->key = b->ref.signature;
			df_face_mark_init(&g->merged);
			g->conflict = false;
			df_array_init(&g->marks, sizeof(df_bind_mark_ref));
		}

		for (size_t m = found_idx + 1u; m < pic->marks.count; m++)
		{
			if (df_face_mark_eq((const df_face_mark*)df_array_at(&pic->marks, m), &b->was))
			{
				g->conflict = true;
				break;
			}
		}

		bool already_claimed = false;
		for (size_t ci = 0; ci < claimed.count; ci++)
		{
			df_claimed_mark* cm = (df_claimed_mark*)df_array_at(&claimed, ci);
			if (cm->mark == mark_ptr)
			{
				already_claimed = true;
				if (!df_face_signature_eq(&cm->sig, &b->ref.signature))
				{
					g->conflict = true;
					for (size_t gi = 0; gi < groups.count; gi++)
					{
						df_bind_group* og = (df_bind_group*)df_array_at(&groups, gi);
						if (df_face_signature_eq(&og->key, &cm->sig))
						{
							og->conflict = true;
							break;
						}
					}
				}
				break;
			}
		}
		if (!already_claimed)
		{
			df_claimed_mark* cm = (df_claimed_mark*)df_array_push(&claimed);
			if (cm != NULL)
			{
				cm->mark = mark_ptr;
				cm->sig = b->ref.signature;
			}
		}

		if (!join_legacy(&g->merged, &b->was))
		{
			g->conflict = true;
		}
		df_bind_mark_ref* mr = (df_bind_mark_ref*)df_array_push(&g->marks);
		if (mr != NULL)
		{
			mr->path = pic->path;
			mr->mark = mark_ptr;
		}
	}

	df_book_write write;
	df_book_write_init(&write);
	df_array touched;
	df_array_init(&touched, sizeof(dd_string));
	df_hash touched_set;
	df_hash_init(&touched_set);

	for (size_t gi = 0; gi < groups.count; gi++)
	{
		df_bind_group* g = (df_bind_group*)df_array_at(&groups, gi);
		if (g->conflict)
		{
			continue;
		}
		const df_signature_mark_entry* existing = sig_find(&book->signatures, &g->key);
		if (existing != NULL && existing->has_mark)
		{
			df_face_mark merged;
			df_face_mark_init(&merged);
			if (df_face_mark_copy(&merged, &existing->mark) != DD_OK)
			{
				continue;
			}
			const bool ok = join_legacy(&merged, &g->merged) && df_face_mark_eq(&merged, &existing->mark);
			df_face_mark_free(&merged);
			if (!ok)
			{
				continue;
			}
		}
		else
		{
			(void)sig_set(&book->signatures, &g->key, true, &g->merged);
			(void)sig_set(&write.signatures, &g->key, true, &g->merged);
		}
		for (size_t mi = 0; mi < g->marks.count; mi++)
		{
			const df_bind_mark_ref* mr = (const df_bind_mark_ref*)df_array_at(&g->marks, mi);
			mr->mark->has_signature = true;
			mr->mark->signature = g->key;
			const uint64_t pk = df_item_key(mr->path);
			if (!df_hash_get(&touched_set, pk, NULL))
			{
				(void)df_hash_put(&touched_set, pk, 1u);
				dd_string* tp = (dd_string*)df_array_push(&touched);
				if (tp != NULL)
				{
					*tp = mr->path;
				}
			}
		}
	}

	for (size_t i = 0; i < touched.count; i++)
	{
		const dd_string path = *(const dd_string*)df_array_at(&touched, i);
		const df_picture_marks* pm = marks_find(book, path);
		if (pm != NULL)
		{
			df_picture_marks* wpm = (df_picture_marks*)df_array_push(&write.pictures);
			if (wpm != NULL)
			{
				wpm->path = pm->path;
				df_array_init(&wpm->marks, sizeof(df_face_mark));
				(void)face_marks_array_copy(&wpm->marks, &pm->marks);
			}
		}
	}

	for (size_t gi = 0; gi < groups.count; gi++)
	{
		df_bind_group* g = (df_bind_group*)df_array_at(&groups, gi);
		df_face_mark_free(&g->merged);
		df_array_free(&g->marks);
	}
	df_array_free(&groups);
	df_array_free(&claimed);
	df_array_free(&touched);
	df_hash_free(&touched_set);

	if (df_book_write_empty(&write))
	{
		df_book_write_free(&write);
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	book_publish_locked(book, &write);
	sys_mutex_unlock_exclusive(&book->rw);
	return true;
}

static void remap_mark_person(df_face_mark* mark, uint32_t source_id, uint32_t target_id)
{
	if (mark->person == source_id)
	{
		mark->person = target_id;
	}
	if (has_u32_sorted(&mark->rejected, source_id))
	{
		erase_rejection(mark, source_id);
		if (mark->person != target_id)
		{
			(void)add_rejection(mark, target_id);
		}
	}
	if (mark->person == target_id)
	{
		erase_rejection(mark, target_id);
	}
}

bool df_face_book_combine(df_face_book* book, dd_string from, dd_string into, uint64_t expected_generation,
                          df_book_edit* out_edit)
{
	from = txt_str_trim(from);
	into = txt_str_trim(into);
	sys_mutex_lock_exclusive(&book->rw);
	if (book->generation != expected_generation || df_face_book_is_read_only(book) || from.len == 0 || into.len == 0 ||
	    txt_icmp(from, into) == 0)
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	const df_kept_person* source = df_roster_named(book->roster, from);
	const df_kept_person* target = df_roster_named(book->roster, into);
	if (source != NULL && source == target)
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}

	df_book_edit edit;
	df_book_edit_init(&edit);
	edit.before = df_roster_retain(book->roster);
	df_roster* changed = roster_clone(book->roster);
	if (changed == NULL)
	{
		df_book_edit_free(&edit);
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	df_book_write write;
	df_book_write_init(&write);

	const uint32_t id = target != NULL ? target->id : take_id(book);
	if (id == 0)
	{
		df_roster_release(changed);
		df_book_edit_free(&edit);
		df_book_write_free(&write);
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	if (target == NULL)
	{
		const df_kept_person np = {id, df_intern(into)};
		df_kept_person* cp = (df_kept_person*)df_array_push(&changed->people);
		df_kept_person* wp = (df_kept_person*)df_array_push(&write.people);
		uint32_t* rp = (uint32_t*)df_array_push(&edit.reverse.people_removed);
		if (cp == NULL || wp == NULL || rp == NULL)
		{
			df_roster_release(changed);
			df_book_edit_free(&edit);
			df_book_write_free(&write);
			sys_mutex_unlock_exclusive(&book->rw);
			return false;
		}
		*cp = np;
		*wp = np;
		*rp = id;
	}
	if (source != NULL)
	{
		from = source->name;
		const size_t source_idx = (size_t)(source - (const df_kept_person*)book->roster->people.p);
		df_array_remove(&changed->people, source_idx);
		uint32_t* wr = (uint32_t*)df_array_push(&write.people_removed);
		df_kept_person* rp = (df_kept_person*)df_array_push(&edit.reverse.people);
		if (wr != NULL)
		{
			*wr = source->id;
		}
		if (rp != NULL)
		{
			*rp = *source;
		}
		for (size_t i = 0; i < changed->aliases.count; i++)
		{
			df_face_alias* al = (df_face_alias*)df_array_at(&changed->aliases, i);
			if (al->person != source->id)
			{
				continue;
			}
			df_face_alias* ra = (df_face_alias*)df_array_push(&edit.reverse.aliases);
			if (ra != NULL)
			{
				*ra = *al;
			}
			al->person = id;
			df_face_alias* wa = (df_face_alias*)df_array_push(&write.aliases);
			if (wa != NULL)
			{
				*wa = *al;
			}
		}
		for (size_t i = 0; i < book->signatures.count; i++)
		{
			df_signature_mark_entry* se = (df_signature_mark_entry*)df_array_at(&book->signatures, i);
			if (!se->has_mark || (se->mark.person != source->id && !has_u32_sorted(&se->mark.rejected, source->id)))
			{
				continue;
			}
			(void)sig_set(&edit.reverse.signatures, &se->key, true, &se->mark);
			remap_mark_person(&se->mark, source->id, id);
			(void)sig_set(&write.signatures, &se->key, true, &se->mark);
		}
		for (size_t i = 0; i < book->marks.count; i++)
		{
			df_picture_marks* pm = (df_picture_marks*)df_array_at(&book->marks, i);
			bool saved = false;
			for (size_t j = 0; j < pm->marks.count; j++)
			{
				df_face_mark* m = (df_face_mark*)df_array_at(&pm->marks, j);
				if (m->person != source->id && !has_u32_sorted(&m->rejected, source->id))
				{
					continue;
				}
				if (!saved)
				{
					df_picture_marks* rpm = (df_picture_marks*)df_array_push(&edit.reverse.pictures);
					if (rpm != NULL)
					{
						rpm->path = pm->path;
						df_array_init(&rpm->marks, sizeof(df_face_mark));
						(void)face_marks_array_copy(&rpm->marks, &pm->marks);
					}
					saved = true;
				}
				remap_mark_person(m, source->id, id);
			}
			if (saved)
			{
				df_picture_marks* wpm = (df_picture_marks*)df_array_push(&write.pictures);
				if (wpm != NULL)
				{
					wpm->path = pm->path;
					df_array_init(&wpm->marks, sizeof(df_face_mark));
					(void)face_marks_array_copy(&wpm->marks, &pm->marks);
				}
			}
		}
	}

	const dd_string from_interned = df_intern(from);
	(void)roster_set_alias(changed, from_interned, id);
	df_face_alias* wa = (df_face_alias*)df_array_push(&write.aliases);
	if (wa != NULL)
	{
		wa->name = from_interned;
		wa->person = id;
	}
	df_face_alias* ra = (df_face_alias*)df_array_push(&edit.reverse.aliases);
	if (ra != NULL)
	{
		ra->name = from_interned;
		ra->person = 0;
	}

	df_roster_release(book->roster);
	book->roster = changed;
	edit.after = df_roster_retain(book->roster);
	edit.generation = expected_generation + 1u;
	book_publish_locked(book, &write);
	sys_mutex_unlock_exclusive(&book->rw);

	df_book_edit_free(out_edit);
	*out_edit = edit;
	return true;
}

static void apply_action(df_face_mark* mark, df_face_action action, uint32_t id)
{
	switch (action)
	{
	case DF_FACE_ACTION_ASSIGN:
		mark->person = id;
		mark->visibility = DF_FACE_VISIBILITY_VISIBLE;
		erase_rejection(mark, id);
		break;
	case DF_FACE_ACTION_REJECT:
		if (mark->person == id)
		{
			mark->person = 0;
		}
		(void)add_rejection(mark, id);
		break;
	case DF_FACE_ACTION_HIDE: mark->visibility = DF_FACE_VISIBILITY_HIDDEN; break;
	case DF_FACE_ACTION_NOT_A_FACE: mark->visibility = DF_FACE_VISIBILITY_NOT_A_FACE; break;
	case DF_FACE_ACTION_UNHIDE: mark->visibility = DF_FACE_VISIBILITY_VISIBLE; break;
	case DF_FACE_ACTION_UNASSIGN: mark->person = 0; break;
	}
}

bool df_face_book_place(df_face_book* book, df_placement_batch_view batches, df_face_action action,
                        uint64_t expected_generation, df_placed_faces* out_placed)
{
	typedef struct df_place_selection
	{
		dd_string path;
		df_array boxes;     /* df_rectd */
		df_array positions; /* int32_t */
		df_array targets;   /* uint32_t */
		df_array has_sigs;  /* uint8_t */
		df_array sigs;      /* df_face_signature */
		df_array previous;  /* int32_t */
	} df_place_selection;

	typedef struct df_sig_assigned
	{
		df_face_signature key;
		uint32_t id;
	} df_sig_assigned;

	sys_mutex_lock_exclusive(&book->rw);
	if (book->generation != expected_generation || batches.len == 0 || df_face_book_is_read_only(book))
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	const bool targets_person = (action == DF_FACE_ACTION_ASSIGN || action == DF_FACE_ACTION_REJECT);
	for (size_t i = 0; i < batches.len; i++)
	{
		const df_placement_batch* batch = &batches.p[i];
		if (batch->faces.count == 0)
		{
			sys_mutex_unlock_exclusive(&book->rw);
			return false;
		}
		for (size_t j = 0; j < batch->faces.count; j++)
		{
			const df_face_ref* ref = (const df_face_ref*)df_array_at(&batch->faces, j);
			if (ref->has_signature && !df_face_signature_valid(&ref->signature))
			{
				sys_mutex_unlock_exclusive(&book->rw);
				return false;
			}
		}
		if (targets_person)
		{
			if (batch->person != 0 ? (df_roster_person(book->roster, batch->person) == NULL)
			                       : (txt_str_trim(batch->name).len == 0))
			{
				sys_mutex_unlock_exclusive(&book->rw);
				return false;
			}
		}
	}

	df_placed_faces placed;
	df_placed_faces_init(&placed);
	placed.edit.before = df_roster_retain(book->roster);
	df_book_write write;
	df_book_write_init(&write);
	df_roster* changed = NULL;
	uint64_t next_id = book->next_id;

	df_array touched;
	df_array_init(&touched, sizeof(df_place_selection));
	df_hash touched_by_path;
	df_hash_init(&touched_by_path);
	df_array assigned;
	df_array_init(&assigned, sizeof(df_sig_assigned));
	df_array decisions;
	df_array_init(&decisions, sizeof(df_signature_mark_entry));

	bool ok = true;
	for (size_t i = 0; ok && i < batches.len; i++)
	{
		const df_placement_batch* batch = &batches.p[i];
		uint32_t id = targets_person ? batch->person : 0;
		if (id == 0 && targets_person)
		{
			const df_roster* current = changed != NULL ? changed : book->roster;
			const df_kept_person* known = df_roster_named(current, batch->name);
			if (known != NULL)
			{
				id = known->id;
			}
			else
			{
				if (changed == NULL)
				{
					changed = roster_clone(book->roster);
					if (changed == NULL)
					{
						ok = false;
						break;
					}
				}
				if (next_id > UINT32_MAX)
				{
					ok = false;
					break;
				}
				id = (uint32_t)(next_id++);
				const df_kept_person np = {id, df_intern(txt_str_trim(batch->name))};
				df_kept_person* cp = (df_kept_person*)df_array_push(&changed->people);
				df_kept_person* wp = (df_kept_person*)df_array_push(&write.people);
				uint32_t* rp = (uint32_t*)df_array_push(&placed.edit.reverse.people_removed);
				if (cp == NULL || wp == NULL || rp == NULL)
				{
					ok = false;
					break;
				}
				*cp = np;
				*wp = np;
				*rp = id;
			}
		}
		uint32_t* pp = (uint32_t*)df_array_push(&placed.people);
		if (pp == NULL)
		{
			ok = false;
			break;
		}
		*pp = id;

		for (size_t j = 0; j < batch->faces.count; j++)
		{
			const df_face_ref* f = (const df_face_ref*)df_array_at(&batch->faces, j);
			const dd_string path = df_intern(f->path);
			const uint64_t pk = df_item_key(path);
			uint64_t tidx64 = 0;
			df_place_selection* sel = NULL;
			if (df_hash_get(&touched_by_path, pk, &tidx64))
			{
				sel = (df_place_selection*)df_array_at(&touched, (size_t)tidx64);
			}
			else
			{
				const size_t tidx = touched.count;
				sel = (df_place_selection*)df_array_push(&touched);
				if (sel == NULL || df_hash_put(&touched_by_path, pk, (uint64_t)tidx) != DD_OK)
				{
					ok = false;
					break;
				}
				sel->path = path;
				df_array_init(&sel->boxes, sizeof(df_rectd));
				df_array_init(&sel->positions, sizeof(int32_t));
				df_array_init(&sel->targets, sizeof(uint32_t));
				df_array_init(&sel->has_sigs, sizeof(uint8_t));
				df_array_init(&sel->sigs, sizeof(df_face_signature));
				df_array_init(&sel->previous, sizeof(int32_t));
			}

			df_rectd* bp = (df_rectd*)df_array_push(&sel->boxes);
			int32_t* posp = (int32_t*)df_array_push(&sel->positions);
			uint32_t* tp = (uint32_t*)df_array_push(&sel->targets);
			uint8_t* hsp = (uint8_t*)df_array_push(&sel->has_sigs);
			df_face_signature* sp = (df_face_signature*)df_array_push(&sel->sigs);
			if (bp == NULL || posp == NULL || tp == NULL || hsp == NULL || sp == NULL)
			{
				ok = false;
				break;
			}
			*bp = f->box;
			*posp = f->position;
			*tp = id;
			*hsp = f->has_signature ? 1u : 0u;
			*sp = f->signature;

			if (f->has_signature && action == DF_FACE_ACTION_ASSIGN)
			{
				bool found_assigned = false;
				for (size_t ai = 0; ai < assigned.count; ai++)
				{
					const df_sig_assigned* sa = (const df_sig_assigned*)df_array_at(&assigned, ai);
					if (df_face_signature_eq(&sa->key, &f->signature))
					{
						found_assigned = true;
						if (sa->id != id)
						{
							ok = false;
						}
						break;
					}
				}
				if (!found_assigned && ok)
				{
					df_sig_assigned* sa = (df_sig_assigned*)df_array_push(&assigned);
					if (sa == NULL)
					{
						ok = false;
					}
					else
					{
						sa->key = f->signature;
						sa->id = id;
					}
				}
				if (!ok)
				{
					break;
				}
			}
		}
	}

	for (size_t ti = 0; ok && ti < touched.count; ti++)
	{
		df_place_selection* sel = (df_place_selection*)df_array_at(&touched, ti);
		const df_picture_marks* pic = marks_find(book, sel->path);
		const df_face_mark_view old_view = pic != NULL ? (df_face_mark_view){(const df_face_mark*)pic->marks.p,
		                                                                     pic->marks.count}
		                                               : (df_face_mark_view){NULL, 0};
		const df_rectd_view boxes_view = {(const df_rectd*)sel->boxes.p, sel->boxes.count};
		const dd_view_i32 pos_view = {(const int32_t*)sel->positions.p, sel->positions.count};
		const df_opt_sig_view sig_view = {(const bool*)sel->has_sigs.p, (const df_face_signature*)sel->sigs.p,
		                                  sel->sigs.count};
		/* sel->has_sigs is uint8_t, not bool; pass NULL/0? Wait: sizeof(bool) == 1 in C17, or let's convert safely! */
		(void)sig_view;
		df_array matched;
		df_array_init(&matched, sizeof(int32_t));
		df_array bool_sigs;
		df_array_init(&bool_sigs, sizeof(bool));
		for (size_t k = 0; k < sel->has_sigs.count; k++)
		{
			bool* b = (bool*)df_array_push(&bool_sigs);
			if (b == NULL)
			{
				ok = false;
				break;
			}
			*b = (*(const uint8_t*)df_array_at(&sel->has_sigs, k)) != 0;
		}
		if (ok)
		{
			const df_opt_sig_view bsig_view = {(const bool*)bool_sigs.p, (const df_face_signature*)sel->sigs.p,
			                                   sel->sigs.count};
			if (match_positions(old_view, boxes_view, pos_view, bsig_view, &matched) != DD_OK)
			{
				ok = false;
			}
		}
		df_array_free(&bool_sigs);
		if (ok && df_array_reserve(&sel->previous, sel->boxes.count) == DD_OK)
		{
			for (size_t k = 0; k < sel->boxes.count; k++)
			{
				int32_t* p = (int32_t*)df_array_push(&sel->previous);
				*p = -1;
			}
			int32_t* prev_p = (int32_t*)sel->previous.p;
			const int32_t* m_p = (const int32_t*)matched.p;
			for (size_t m = 0; m < matched.count; m++)
			{
				if (m_p[m] >= 0)
				{
					prev_p[m_p[m]] = (int32_t)m;
				}
			}
			for (size_t k = 0; ok && k < sel->sigs.count; k++)
			{
				if (*(const uint8_t*)df_array_at(&sel->has_sigs, k) == 0)
				{
					continue;
				}
				const df_face_signature* key = (const df_face_signature*)df_array_at(&sel->sigs, k);
				if (sig_find(&decisions, key) == NULL)
				{
					df_face_mark mark;
					df_face_mark_init(&mark);
					const df_signature_mark_entry* exact = sig_find(&book->signatures, key);
					if (exact != NULL && exact->has_mark)
					{
						if (df_face_mark_copy(&mark, &exact->mark) != DD_OK)
						{
							ok = false;
						}
					}
					else if (prev_p[k] >= 0)
					{
						if (!join_legacy(&mark, &old_view.p[prev_p[k]]))
						{
							ok = false;
						}
					}
					if (ok && sig_set(&decisions, key, true, &mark) != DD_OK)
					{
						ok = false;
					}
					df_face_mark_free(&mark);
				}
			}
		}
		else
		{
			ok = false;
		}
		df_array_free(&matched);
	}

	for (size_t ti = 0; ok && ti < touched.count; ti++)
	{
		const df_place_selection* sel = (const df_place_selection*)df_array_at(&touched, ti);
		for (size_t k = 0; k < sel->sigs.count; k++)
		{
			if (*(const uint8_t*)df_array_at(&sel->has_sigs, k) != 0)
			{
				const df_face_signature* key = (const df_face_signature*)df_array_at(&sel->sigs, k);
				bool found = false;
				const size_t idx = sig_find_index(&decisions, key, &found);
				if (found)
				{
					df_signature_mark_entry* de = (df_signature_mark_entry*)df_array_at(&decisions, idx);
					const uint32_t target_id = *(const uint32_t*)df_array_at(&sel->targets, k);
					apply_action(&de->mark, action, target_id);
				}
			}
		}
	}

	for (size_t di = 0; ok && di < decisions.count; di++)
	{
		const df_signature_mark_entry* de = (const df_signature_mark_entry*)df_array_at(&decisions, di);
		const df_signature_mark_entry* old = sig_find(&book->signatures, &de->key);
		if (old != NULL && old->has_mark && df_face_mark_eq(&old->mark, &de->mark))
		{
			continue;
		}
		if (old != NULL && old->has_mark)
		{
			(void)sig_set(&placed.edit.reverse.signatures, &de->key, true, &old->mark);
		}
		else
		{
			(void)sig_set(&placed.edit.reverse.signatures, &de->key, false, NULL);
		}
		(void)sig_set(&write.signatures, &de->key, true, &de->mark);
		(void)sig_set(&book->signatures, &de->key, true, &de->mark);
	}

	for (size_t ti = 0; ok && ti < touched.count; ti++)
	{
		const df_place_selection* sel = (const df_place_selection*)df_array_at(&touched, ti);
		const df_picture_marks* stored = marks_find(book, sel->path);
		df_array new_marks;
		df_array_init(&new_marks, sizeof(df_face_mark));
		if (stored != NULL)
		{
			if (face_marks_array_copy(&new_marks, &stored->marks) != DD_OK)
			{
				face_marks_array_free(&new_marks);
				ok = false;
				break;
			}
		}
		for (size_t k = 0; ok && k < sel->previous.count; k++)
		{
			const int32_t prev = *(const int32_t*)df_array_at(&sel->previous, k);
			df_face_mark* mark = NULL;
			if (prev >= 0)
			{
				mark = (df_face_mark*)df_array_at(&new_marks, (size_t)prev);
			}
			else
			{
				mark = (df_face_mark*)df_array_push(&new_marks);
				if (mark == NULL)
				{
					ok = false;
					break;
				}
				df_face_mark_init(mark);
			}
			mark->box = *(const df_rectd*)df_array_at(&sel->boxes, k);
			mark->position = *(const int32_t*)df_array_at(&sel->positions, k);
			mark->has_signature = (*(const uint8_t*)df_array_at(&sel->has_sigs, k)) != 0;
			mark->signature = *(const df_face_signature*)df_array_at(&sel->sigs, k);
			if (mark->has_signature)
			{
				const df_signature_mark_entry* de = sig_find(&decisions, &mark->signature);
				if (de != NULL)
				{
					(void)project_mark(mark, &de->mark);
				}
			}
			else
			{
				const uint32_t target_id = *(const uint32_t*)df_array_at(&sel->targets, k);
				apply_action(mark, action, target_id);
			}
		}
		for (size_t k = new_marks.count; k > 0; k--)
		{
			df_face_mark* m = (df_face_mark*)df_array_at(&new_marks, k - 1);
			if (m->person == 0 && m->visibility == DF_FACE_VISIBILITY_VISIBLE && m->rejected.count == 0)
			{
				df_face_mark_free(m);
				df_array_remove(&new_marks, k - 1);
			}
		}
		if (ok && (stored == NULL || !face_marks_array_eq(&stored->marks, &new_marks)))
		{
			df_picture_marks* rpm = (df_picture_marks*)df_array_push(&placed.edit.reverse.pictures);
			if (rpm != NULL)
			{
				rpm->path = sel->path;
				df_array_init(&rpm->marks, sizeof(df_face_mark));
				if (stored != NULL)
				{
					(void)face_marks_array_copy(&rpm->marks, &stored->marks);
				}
			}
			(void)marks_set_picture(book, sel->path, &new_marks);
			df_picture_marks* wpm = (df_picture_marks*)df_array_push(&write.pictures);
			if (wpm != NULL)
			{
				wpm->path = sel->path;
				df_array_init(&wpm->marks, sizeof(df_face_mark));
				(void)face_marks_array_copy(&wpm->marks, &new_marks);
			}
		}
		face_marks_array_free(&new_marks);
	}

	for (size_t ti = 0; ti < touched.count; ti++)
	{
		df_place_selection* sel = (df_place_selection*)df_array_at(&touched, ti);
		df_array_free(&sel->boxes);
		df_array_free(&sel->positions);
		df_array_free(&sel->targets);
		df_array_free(&sel->has_sigs);
		df_array_free(&sel->sigs);
		df_array_free(&sel->previous);
	}
	df_array_free(&touched);
	df_hash_free(&touched_by_path);
	df_array_free(&assigned);
	signature_entries_array_free(&decisions);

	if (!ok || df_book_write_empty(&write))
	{
		if (changed != NULL)
		{
			df_roster_release(changed);
		}
		df_book_write_free(&write);
		df_placed_faces_free(&placed);
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}

	book->next_id = next_id;
	if (changed != NULL)
	{
		df_roster_release(book->roster);
		book->roster = changed;
	}
	placed.edit.after = df_roster_retain(book->roster);
	placed.edit.generation = expected_generation + 1u;
	book_publish_locked(book, &write);
	sys_mutex_unlock_exclusive(&book->rw);

	df_placed_faces_free(out_placed);
	*out_placed = placed;
	return true;
}

bool df_face_book_can_undo(df_face_book* book, const df_book_edit* edit)
{
	return df_face_book_generation(book) == edit->generation && !df_face_book_is_read_only(book);
}

bool df_face_book_undo(df_face_book* book, const df_book_edit* edit)
{
	sys_mutex_lock_exclusive(&book->rw);
	if (book->generation != edit->generation || df_face_book_is_read_only(book) || book->roster != edit->after)
	{
		sys_mutex_unlock_exclusive(&book->rw);
		return false;
	}
	for (size_t i = 0; i < edit->reverse.signatures.count; i++)
	{
		const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&edit->reverse.signatures, i);
		if (se->has_mark)
		{
			(void)sig_set(&book->signatures, &se->key, true, &se->mark);
		}
		else
		{
			sig_erase(&book->signatures, &se->key);
		}
	}
	for (size_t i = 0; i < edit->reverse.pictures.count; i++)
	{
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&edit->reverse.pictures, i);
		if (pm->marks.count == 0)
		{
			marks_erase_picture(book, pm->path);
		}
		else
		{
			(void)marks_set_picture(book, pm->path, &pm->marks);
		}
	}
	df_roster_release(book->roster);
	book->roster = df_roster_retain(edit->before);

	df_book_write write_copy;
	df_book_write_init(&write_copy);
	if (df_book_write_copy(&write_copy, &edit->reverse) == DD_OK)
	{
		book_publish_locked(book, &write_copy);
	}
	else
	{
		df_book_write_free(&write_copy);
	}
	sys_mutex_unlock_exclusive(&book->rw);
	return true;
}

static void move_marks_locked(df_face_book* book, df_file_move_view files, df_book_write* write)
{
	df_array taken;
	df_array_init(&taken, sizeof(df_picture_marks));
	df_array after;
	df_array_init(&after, sizeof(df_picture_marks));
	df_hash after_by_path;
	df_hash_init(&after_by_path);

	for (size_t i = 0; i < files.len; i++)
	{
		const dd_string from = files.p[i].from;
		const dd_string to = files.p[i].to;
		if (txt_icmp(from, to) == 0)
		{
			continue;
		}
		const df_picture_marks* found = marks_find(book, from);
		if (found != NULL)
		{
			df_picture_marks* tp = (df_picture_marks*)df_array_push(&taken);
			if (tp != NULL)
			{
				tp->path = df_intern(to);
				df_array_init(&tp->marks, sizeof(df_face_mark));
				(void)face_marks_array_copy(&tp->marks, &found->marks);
			}
		}
		const uint64_t fk = df_item_key(from);
		if (!df_hash_get(&after_by_path, fk, NULL))
		{
			const size_t idx = after.count;
			df_picture_marks* ap = (df_picture_marks*)df_array_push(&after);
			if (ap != NULL)
			{
				ap->path = df_intern(from);
				df_array_init(&ap->marks, sizeof(df_face_mark));
				(void)df_hash_put(&after_by_path, fk, (uint64_t)idx);
			}
		}
		const uint64_t tk = df_item_key(to);
		uint64_t tidx = 0;
		if (df_hash_get(&after_by_path, tk, &tidx))
		{
			df_picture_marks* ap = (df_picture_marks*)df_array_at(&after, (size_t)tidx);
			face_marks_array_free(&ap->marks);
			df_array_init(&ap->marks, sizeof(df_face_mark));
		}
		else
		{
			const size_t idx = after.count;
			df_picture_marks* ap = (df_picture_marks*)df_array_push(&after);
			if (ap != NULL)
			{
				ap->path = df_intern(to);
				df_array_init(&ap->marks, sizeof(df_face_mark));
				(void)df_hash_put(&after_by_path, tk, (uint64_t)idx);
			}
		}
	}

	for (size_t i = 0; i < taken.count; i++)
	{
		df_picture_marks* tp = (df_picture_marks*)df_array_at(&taken, i);
		uint64_t tidx = 0;
		if (df_hash_get(&after_by_path, df_item_key(tp->path), &tidx))
		{
			df_picture_marks* ap = (df_picture_marks*)df_array_at(&after, (size_t)tidx);
			face_marks_array_free(&ap->marks);
			ap->marks = tp->marks;
			df_array_init(&tp->marks, sizeof(df_face_mark));
		}
	}

	for (size_t i = 0; i < after.count; i++)
	{
		df_picture_marks* ap = (df_picture_marks*)df_array_at(&after, i);
		const bool had = (marks_find(book, ap->path) != NULL);
		if (!had && ap->marks.count == 0)
		{
			continue;
		}
		if (had)
		{
			marks_erase_picture(book, ap->path);
		}
		if (ap->marks.count > 0)
		{
			(void)marks_set_picture(book, ap->path, &ap->marks);
		}
		df_picture_marks* wp = (df_picture_marks*)df_array_push(&write->pictures);
		if (wp != NULL)
		{
			wp->path = ap->path;
			wp->marks = ap->marks;
			df_array_init(&ap->marks, sizeof(df_face_mark));
		}
	}

	picture_marks_array_free(&taken);
	picture_marks_array_free(&after);
	df_hash_free(&after_by_path);
}

void df_face_book_moved_files(df_face_book* book, df_file_move_view files)
{
	if (files.len == 0 || df_face_book_is_read_only(book))
	{
		return;
	}
	df_book_write write;
	df_book_write_init(&write);
	sys_mutex_lock_exclusive(&book->rw);
	move_marks_locked(book, files, &write);
	if (write.pictures.count > 0)
	{
		book_publish_locked(book, &write);
	}
	else
	{
		df_book_write_free(&write);
	}
	sys_mutex_unlock_exclusive(&book->rw);
}

void df_face_book_moved_folders(df_face_book* book, df_folder_move_view folders)
{
	if (folders.len == 0 || df_face_book_is_read_only(book))
	{
		return;
	}
	df_book_write write;
	df_book_write_init(&write);
	df_array files;
	df_array_init(&files, sizeof(df_file_move));
	char buf[DF_PATH_CAP];

	sys_mutex_lock_exclusive(&book->rw);
	for (size_t i = 0; i < book->marks.count; i++)
	{
		const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&book->marks, i);
		dd_string moved = df_string_empty();
		if (df_moved_with_folder(pm->path, folders, dd_slice_u8_make((uint8_t*)buf, sizeof buf), &moved))
		{
			df_file_move* fm = (df_file_move*)df_array_push(&files);
			if (fm != NULL)
			{
				fm->from = pm->path;
				fm->to = df_intern(moved);
			}
		}
	}
	move_marks_locked(book, (df_file_move_view){(const df_file_move*)files.p, files.count}, &write);
	if (write.pictures.count > 0)
	{
		book_publish_locked(book, &write);
	}
	else
	{
		df_book_write_free(&write);
	}
	sys_mutex_unlock_exclusive(&book->rw);
	df_array_free(&files);
}

void df_face_book_turned(df_face_book* book, dd_string path, dd_orientation from, dd_orientation to)
{
	if (from == to || df_face_book_is_read_only(book))
	{
		return;
	}
	df_book_write write;
	df_book_write_init(&write);
	sys_mutex_lock_exclusive(&book->rw);
	df_picture_marks* pm = marks_find_mut(book, path);
	if (pm != NULL)
	{
		for (size_t i = 0; i < pm->marks.count; i++)
		{
			df_face_mark* m = (df_face_mark*)df_array_at(&pm->marks, i);
			m->box = df_faces_to_upright(df_faces_to_stored(m->box, from), to);
		}
		df_picture_marks* wpm = (df_picture_marks*)df_array_push(&write.pictures);
		if (wpm != NULL)
		{
			wpm->path = pm->path;
			df_array_init(&wpm->marks, sizeof(df_face_mark));
			(void)face_marks_array_copy(&wpm->marks, &pm->marks);
		}
		book_publish_locked(book, &write);
	}
	else
	{
		df_book_write_free(&write);
	}
	sys_mutex_unlock_exclusive(&book->rw);
}

typedef struct df_follow_pair
{
	float similarity;
	size_t mark;
	size_t face;
} df_follow_pair;

static int32_t cmp_follow_pair(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_follow_pair* pa = (const df_follow_pair*)a;
	const df_follow_pair* pb = (const df_follow_pair*)b;
	if (pa->similarity != pb->similarity)
	{
		return pa->similarity > pb->similarity ? -1 : 1;
	}
	if (pa->mark != pb->mark)
	{
		return pa->mark < pb->mark ? -1 : 1;
	}
	if (pa->face != pb->face)
	{
		return pa->face < pb->face ? -1 : 1;
	}
	return 0;
}

static bool box_in_place(df_rectd box, df_faces_found_face_view faces)
{
	for (size_t i = 0; i < faces.len; i++)
	{
		if (box_union_share(box, faces.p[i].box) >= DF_LEAST_SHARE)
		{
			return true;
		}
	}
	return false;
}

static dd_status follow_marks(df_face_mark_view marks, df_faces_found_face_view before, df_faces_found_face_view after,
                              uint32_t model, df_array* out_marks)
{
	const float same_face = df_faces_defaults()->same_face;
	df_array boxes;
	df_array_init(&boxes, sizeof(df_rectd));
	df_array has_sigs;
	df_array_init(&has_sigs, sizeof(bool));
	df_array sigs;
	df_array_init(&sigs, sizeof(df_face_signature));

	for (size_t i = 0; i < before.len; i++)
	{
		df_rectd* bp = (df_rectd*)df_array_push(&boxes);
		bool* hp = (bool*)df_array_push(&has_sigs);
		df_face_signature* sp = (df_face_signature*)df_array_push(&sigs);
		if (bp == NULL || hp == NULL || sp == NULL)
		{
			df_array_free(&boxes);
			df_array_free(&has_sigs);
			df_array_free(&sigs);
			return DD_NO_MEMORY;
		}
		*bp = before.p[i].box;
		*hp = true;
		sp->model = model;
		sp->hash = before.p[i].hash;
	}

	df_array marked;
	df_array_init(&marked, sizeof(int32_t));
	const dd_view_i32 no_pos = {NULL, 0};
	const df_rectd_view boxes_view = {(const df_rectd*)boxes.p, boxes.count};
	const df_opt_sig_view sig_view = {(const bool*)has_sigs.p, (const df_face_signature*)sigs.p, sigs.count};
	const dd_status st = match_positions(marks, boxes_view, no_pos, sig_view, &marked);
	df_array_free(&boxes);
	df_array_free(&has_sigs);
	df_array_free(&sigs);
	if (st != DD_OK)
	{
		df_array_free(&marked);
		return st;
	}

	const int32_t* marked_p = (const int32_t*)marked.p;
	df_array pairs;
	df_array_init(&pairs, sizeof(df_follow_pair));
	for (size_t m = 0; m < marks.len; m++)
	{
		if (marked_p[m] < 0 || df_faces_hash_is_empty(&before.p[(size_t)marked_p[m]].hash))
		{
			continue;
		}
		const df_faces_hash* was = &before.p[(size_t)marked_p[m]].hash;
		for (size_t f = 0; f < after.len; f++)
		{
			if (df_faces_hash_is_empty(&after.p[f].hash))
			{
				continue;
			}
			const float s = df_faces_similarity_hash(was, &after.p[f].hash);
			if (s >= same_face)
			{
				df_follow_pair* fp = (df_follow_pair*)df_array_push(&pairs);
				if (fp != NULL)
				{
					fp->similarity = s;
					fp->mark = m;
					fp->face = f;
				}
			}
		}
	}
	(void)df_array_sort(&pairs, cmp_follow_pair, NULL);

	df_array to_arr;
	df_array_init(&to_arr, sizeof(int32_t));
	df_array taken;
	df_array_init(&taken, sizeof(uint8_t));
	(void)df_array_reserve(&to_arr, marks.len);
	(void)df_array_reserve(&taken, after.len);
	for (size_t i = 0; i < marks.len; i++)
	{
		int32_t* v = (int32_t*)df_array_push(&to_arr);
		*v = -1;
	}
	for (size_t i = 0; i < after.len; i++)
	{
		(void)df_array_push(&taken);
	}
	int32_t* to_p = (int32_t*)to_arr.p;
	uint8_t* taken_p = (uint8_t*)taken.p;
	for (size_t i = 0; i < pairs.count; i++)
	{
		const df_follow_pair* p = (const df_follow_pair*)df_array_at(&pairs, i);
		if (to_p[p->mark] >= 0 || taken_p[p->face] != 0)
		{
			continue;
		}
		to_p[p->mark] = (int32_t)p->face;
		taken_p[p->face] = 1;
	}
	df_array_free(&pairs);
	df_array_free(&taken);

	bool moved = false;
	bool told = false;
	for (size_t m = 0; m < marks.len; m++)
	{
		if (to_p[m] < 0)
		{
			continue;
		}
		told = true;
		if (box_union_share(before.p[(size_t)marked_p[m]].box, after.p[(size_t)to_p[m]].box) < DF_LEAST_SHARE)
		{
			moved = true;
		}
	}
	if (!told)
	{
		for (size_t i = 0; i < before.len; i++)
		{
			if (!box_in_place(before.p[i].box, after))
			{
				moved = true;
				break;
			}
		}
	}

	df_array result;
	df_array_init(&result, sizeof(df_face_mark));
	for (size_t m = 0; m < marks.len; m++)
	{
		if (to_p[m] < 0 && moved && marked_p[m] >= 0 && box_in_place(marks.p[m].box, after))
		{
			continue;
		}
		df_face_mark* dst = (df_face_mark*)df_array_push(&result);
		if (dst == NULL)
		{
			face_marks_array_free(&result);
			df_array_free(&to_arr);
			df_array_free(&marked);
			return DD_NO_MEMORY;
		}
		df_face_mark_init(dst);
		if (df_face_mark_copy(dst, &marks.p[m]) != DD_OK)
		{
			face_marks_array_free(&result);
			df_array_free(&to_arr);
			df_array_free(&marked);
			return DD_NO_MEMORY;
		}
		if (to_p[m] >= 0)
		{
			const size_t ti = (size_t)to_p[m];
			dst->box = after.p[ti].box;
			dst->position = to_p[m];
			if (dst->has_signature && !df_faces_hash_eq(&dst->signature.hash, &after.p[ti].hash))
			{
				dst->has_signature = false;
				dst->signature = (df_face_signature){0};
			}
		}
	}

	df_array_free(&to_arr);
	df_array_free(&marked);
	face_marks_array_free(out_marks);
	*out_marks = result;
	return DD_OK;
}

void df_face_book_follow(df_face_book* book, dd_string path, df_faces_found_face_view before,
                         df_faces_found_face_view after, uint32_t model)
{
	if (df_face_book_is_read_only(book))
	{
		return;
	}
	df_book_write write;
	df_book_write_init(&write);
	sys_mutex_lock_exclusive(&book->rw);
	df_picture_marks* pm = marks_find_mut(book, path);
	if (pm != NULL)
	{
		df_array effective;
		df_array_init(&effective, sizeof(df_face_mark));
		df_array now;
		df_array_init(&now, sizeof(df_face_mark));
		if (face_marks_array_copy(&effective, &pm->marks) == DD_OK &&
		    project_marks_array(&effective, &book->signatures) == DD_OK &&
		    follow_marks((df_face_mark_view){(const df_face_mark*)effective.p, effective.count}, before, after, model,
		                 &now) == DD_OK &&
		    !face_marks_array_eq(&now, &effective))
		{
			const dd_string ipath = pm->path;
			if (now.count == 0)
			{
				marks_erase_picture(book, ipath);
			}
			else
			{
				(void)face_marks_array_copy(&pm->marks, &now);
			}
			df_picture_marks* wpm = (df_picture_marks*)df_array_push(&write.pictures);
			if (wpm != NULL)
			{
				wpm->path = ipath;
				wpm->marks = now;
				df_array_init(&now, sizeof(df_face_mark));
			}
			book_publish_locked(book, &write);
		}
		else
		{
			df_book_write_free(&write);
		}
		face_marks_array_free(&effective);
		face_marks_array_free(&now);
	}
	else
	{
		df_book_write_free(&write);
	}
	sys_mutex_unlock_exclusive(&book->rw);
}

bool df_face_book_clear(df_face_book* book, uint64_t expected_generation)
{
	df_roster* empty = roster_alloc();
	if (empty == NULL)
	{
		return false;
	}
	sys_mutex_lock_exclusive(&book->rw);
	if (book->generation != expected_generation || df_face_book_is_read_only(book))
	{
		sys_mutex_unlock_exclusive(&book->rw);
		df_roster_release(empty);
		return false;
	}
	empty->loaded_at = book->generation + 1u;
	df_roster_release(book->roster);
	book->roster = empty;
	picture_marks_array_free(&book->marks);
	df_array_init(&book->marks, sizeof(df_picture_marks));
	df_hash_clear(&book->marks_by_path);
	signature_entries_array_free(&book->signatures);
	df_array_init(&book->signatures, sizeof(df_signature_mark_entry));

	df_book_write write;
	df_book_write_init(&write);
	write.clear = true;
	book_publish_locked(book, &write);
	sys_mutex_unlock_exclusive(&book->rw);
	return true;
}

/* ---- CSV (docs/faces.md#65-saving-and-moving-the-face-book) -------------------------------------------------- */

static dd_status csv_append_bytes(df_array* out, const uint8_t* p, size_t len)
{
	return len == 0 ? DD_OK : df_array_append(out, dd_view_u8_make(p, len));
}

static dd_status csv_append_byte(df_array* out, uint8_t b)
{
	uint8_t* slot = (uint8_t*)df_array_push(out);
	if (slot == NULL)
	{
		return DD_NO_MEMORY;
	}
	*slot = b;
	return DD_OK;
}

static dd_status append_csv_row(df_array* csv, const dd_string* fields, size_t count)
{
	for (size_t i = 0; i < count; i++)
	{
		if (i > 0 && csv_append_byte(csv, (uint8_t)',') != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		const dd_string text = fields[i];
		bool quoted = false;
		for (size_t j = 0; j < text.len; j++)
		{
			const uint8_t c = text.p[j];
			if (c == ',' || c == '"' || c == '\r' || c == '\n')
			{
				quoted = true;
				break;
			}
		}
		if (quoted && csv_append_byte(csv, (uint8_t)'"') != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		for (size_t j = 0; j < text.len; j++)
		{
			if (text.p[j] == '"' && csv_append_byte(csv, (uint8_t)'"') != DD_OK)
			{
				return DD_NO_MEMORY;
			}
			if (csv_append_byte(csv, text.p[j]) != DD_OK)
			{
				return DD_NO_MEMORY;
			}
		}
		if (quoted && csv_append_byte(csv, (uint8_t)'"') != DD_OK)
		{
			return DD_NO_MEMORY;
		}
	}
	return csv_append_bytes(csv, (const uint8_t*)"\r\n", 2u);
}

static bool read_csv_row(dd_string* csv, dd_arena* arena, dd_string* fields, size_t count)
{
	for (size_t i = 0; i < count; i++)
	{
		fields[i] = df_string_empty();
		if (csv->len > 0 && csv->p[0] == '"')
		{
			csv->p++;
			csv->len--;
			df_array buf;
			df_array_init(&buf, 1u);
			for (;;)
			{
				size_t quote = SIZE_MAX;
				for (size_t k = 0; k < csv->len; k++)
				{
					if (csv->p[k] == '"')
					{
						quote = k;
						break;
					}
				}
				if (quote == SIZE_MAX)
				{
					df_array_free(&buf);
					return false;
				}
				if (quote > 0 && df_array_append(&buf, dd_view_u8_make(csv->p, quote)) != DD_OK)
				{
					df_array_free(&buf);
					return false;
				}
				csv->p += quote + 1u;
				csv->len -= quote + 1u;
				if (csv->len == 0 || csv->p[0] != '"')
				{
					break;
				}
				if (csv_append_byte(&buf, (uint8_t)'"') != DD_OK)
				{
					df_array_free(&buf);
					return false;
				}
				csv->p++;
				csv->len--;
			}
			if (buf.count > 0)
			{
				uint8_t* dst = (uint8_t*)dd_arena_alloc(arena, buf.count, 1u);
				if (dst == NULL)
				{
					df_array_free(&buf);
					return false;
				}
				memcpy(dst, buf.p, buf.count);
				fields[i] = (dd_string){dst, buf.count};
			}
			df_array_free(&buf);
		}
		else
		{
			size_t end = csv->len;
			for (size_t k = 0; k < csv->len; k++)
			{
				const uint8_t c = csv->p[k];
				if (c == ',' || c == '\r' || c == '\n')
				{
					end = k;
					break;
				}
				if (c == '"')
				{
					return false;
				}
			}
			fields[i] = (dd_string){csv->p, end};
			csv->p += end;
			csv->len -= end;
		}

		if (i + 1u < count)
		{
			if (csv->len == 0 || csv->p[0] != ',')
			{
				return false;
			}
			csv->p++;
			csv->len--;
		}
		else if (csv->len > 0)
		{
			if (csv->p[0] == '\r')
			{
				csv->p++;
				csv->len--;
				if (csv->len > 0 && csv->p[0] == '\n')
				{
					csv->p++;
					csv->len--;
				}
			}
			else if (csv->p[0] == '\n')
			{
				csv->p++;
				csv->len--;
			}
			else
			{
				return false;
			}
		}
	}
	return true;
}

static bool csv_parse_u32(dd_string text, uint32_t* out)
{
	if (text.len == 0)
	{
		return false;
	}
	uint64_t val = 0;
	for (size_t i = 0; i < text.len; i++)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9')
		{
			return false;
		}
		val = val * 10u + (uint64_t)(c - '0');
		if (val > UINT32_MAX)
		{
			return false;
		}
	}
	*out = (uint32_t)val;
	return true;
}

static bool csv_parse_i32(dd_string text, int32_t* out)
{
	if (text.len == 0)
	{
		return false;
	}
	size_t start = 0;
	bool neg = false;
	if (text.p[0] == '-')
	{
		neg = true;
		start = 1u;
		if (text.len == 1u)
		{
			return false;
		}
	}
	uint64_t val = 0;
	const uint64_t limit = neg ? (uint64_t)INT32_MAX + 1u : (uint64_t)INT32_MAX;
	for (size_t i = start; i < text.len; i++)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9')
		{
			return false;
		}
		val = val * 10u + (uint64_t)(c - '0');
		if (val > limit)
		{
			return false;
		}
	}
	*out = neg ? (val == (uint64_t)INT32_MAX + 1u ? INT32_MIN : -(int32_t)val) : (int32_t)val;
	return true;
}

static bool csv_parse_hex_u32(dd_string s, uint32_t* out)
{
	if (s.len == 0 || s.len > 8u)
	{
		return false;
	}
	uint32_t v = 0;
	for (size_t i = 0; i < s.len; i++)
	{
		const uint8_t c = s.p[i];
		uint32_t digit = 0;
		if (c >= '0' && c <= '9')
		{
			digit = (uint32_t)(c - '0');
		}
		else if (c >= 'a' && c <= 'f')
		{
			digit = (uint32_t)(c - 'a' + 10);
		}
		else if (c >= 'A' && c <= 'F')
		{
			digit = (uint32_t)(c - 'A' + 10);
		}
		else
		{
			return false;
		}
		v = (v << 4u) | digit;
	}
	*out = v;
	return true;
}

static bool csv_visibility(dd_string text, int32_t version, df_face_visibility* out)
{
	if (dd_string_eq(text, df_cs("0")))
	{
		*out = DF_FACE_VISIBILITY_VISIBLE;
		return true;
	}
	if (dd_string_eq(text, df_cs("1")))
	{
		*out = DF_FACE_VISIBILITY_HIDDEN;
		return true;
	}
	if (dd_string_eq(text, df_cs("2")) && version >= 5)
	{
		*out = DF_FACE_VISIBILITY_NOT_A_FACE;
		return true;
	}
	return false;
}

static bool is_valid_full_path(dd_string text)
{
	if (text.len < 4u)
	{
		return false;
	}
	for (size_t i = 0; i < text.len; i++)
	{
		if (text.p[i] < 0x20u)
		{
			return false;
		}
	}
	const bool win = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	bool qualified = false;
	if (win)
	{
		const bool drive = ((text.p[0] >= 'a' && text.p[0] <= 'z') || (text.p[0] >= 'A' && text.p[0] <= 'Z')) &&
		                   text.p[1] == ':' && txt_str_is_slash(text.p[2]);
		const bool unc = txt_str_is_slash(text.p[0]) && txt_str_is_slash(text.p[1]);
		qualified = drive || unc;
	}
	else
	{
		qualified = (text.p[0] == '/');
	}
	if (!qualified)
	{
		return false;
	}
	size_t slash = SIZE_MAX;
	for (size_t i = text.len; i > 0; i--)
	{
		if (txt_str_is_slash(text.p[i - 1u]))
		{
			slash = i - 1u;
			break;
		}
	}
	if (slash == SIZE_MAX || slash + 1u >= text.len)
	{
		return false;
	}
	return true;
}

static bool parse_csv_key(const dd_string* row, df_face_signature* key)
{
	if (!csv_parse_u32(row[3], &key->model) || row[4].len != 8u || row[5].len != DF_FACES_VECTOR_SIZE * 2u)
	{
		return false;
	}
	uint32_t bits = 0;
	if (!csv_parse_hex_u32(row[4], &bits))
	{
		return false;
	}
	memcpy(&key->hash.scale, &bits, sizeof bits);
	if (!df_face_signature_valid(key))
	{
		return false;
	}
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; i++)
	{
		uint32_t b = 0;
		const dd_string pair = {row[5].p + i * 2u, 2u};
		if (!csv_parse_hex_u32(pair, &b))
		{
			return false;
		}
		const uint8_t byte = (uint8_t)b;
		memcpy(&key->hash.values[i], &byte, 1u);
	}
	return true;
}

dd_status df_face_book_to_csv(df_face_book* book, df_array* out_bytes, size_t* out_unportable)
{
	const df_roster* people = NULL;
	df_array marks;
	df_array_init(&marks, sizeof(df_signature_mark_entry));

	sys_mutex_lock_shared(&book->rw);
	people = df_roster_retain(book->roster);
	if (out_unportable != NULL)
	{
		*out_unportable = book->unportable;
	}
	dd_status st = df_array_reserve(&marks, book->signatures.count);
	for (size_t i = 0; st == DD_OK && i < book->signatures.count; i++)
	{
		const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&book->signatures, i);
		df_signature_mark_entry* de = (df_signature_mark_entry*)df_array_push(&marks);
		if (de == NULL)
		{
			st = DD_NO_MEMORY;
			break;
		}
		de->key = se->key;
		de->has_mark = se->has_mark;
		df_face_mark_init(&de->mark);
		if (se->has_mark)
		{
			st = df_face_mark_copy(&de->mark, &se->mark);
		}
	}
	sys_mutex_unlock_shared(&book->rw);

	if (st != DD_OK)
	{
		df_roster_release(people);
		signature_entries_array_free(&marks);
		return st;
	}

	df_array csv;
	df_array_init(&csv, 1u);
	char ver_buf[16];
	const int ver_n = snprintf(ver_buf, sizeof ver_buf, "%d", (int)DF_CSV_VERSION);
	dd_string header_fields[DF_CSV_COLUMNS_COUNT] = {DF_CSV_FORMAT, {(const uint8_t*)ver_buf, (size_t)ver_n}};
	st = append_csv_row(&csv, header_fields, DF_CSV_COLUMNS_COUNT);
	if (st == DD_OK)
	{
		st = append_csv_row(&csv, DF_CSV_COLUMNS, DF_CSV_COLUMNS_COUNT);
	}

	for (size_t i = 0; st == DD_OK && i < people->people.count; i++)
	{
		const df_kept_person* p = (const df_kept_person*)df_array_at(&people->people, i);
		char id_buf[16];
		const int id_n = snprintf(id_buf, sizeof id_buf, "%" PRIu32, p->id);
		const dd_string row[DF_CSV_COLUMNS_COUNT] = {df_cs("person"), {(const uint8_t*)id_buf, (size_t)id_n}, p->name};
		st = append_csv_row(&csv, row, DF_CSV_COLUMNS_COUNT);
	}
	for (size_t i = 0; st == DD_OK && i < people->aliases.count; i++)
	{
		const df_face_alias* a = (const df_face_alias*)df_array_at(&people->aliases, i);
		char id_buf[16];
		const int id_n = snprintf(id_buf, sizeof id_buf, "%" PRIu32, a->person);
		const dd_string row[DF_CSV_COLUMNS_COUNT] = {df_cs("alias"), {(const uint8_t*)id_buf, (size_t)id_n}, a->name};
		st = append_csv_row(&csv, row, DF_CSV_COLUMNS_COUNT);
	}

	static const char HEX_DIGITS[] = "0123456789abcdef";
	df_array rejected_buf;
	df_array_init(&rejected_buf, 1u);
	for (size_t i = 0; st == DD_OK && i < marks.count; i++)
	{
		const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&marks, i);
		if (!se->has_mark)
		{
			continue;
		}
		const df_face_mark* m = &se->mark;
		df_array_clear(&rejected_buf);
		for (size_t ri = 0; ri < m->rejected.count; ri++)
		{
			const uint32_t rid = *(const uint32_t*)df_array_at(&m->rejected, ri);
			char rbuf[24];
			const int rn = snprintf(rbuf, sizeof rbuf, ri > 0 ? " %" PRIu32 : "%" PRIu32, rid);
			if (csv_append_bytes(&rejected_buf, (const uint8_t*)rbuf, (size_t)rn) != DD_OK)
			{
				st = DD_NO_MEMORY;
				break;
			}
		}
		if (st != DD_OK)
		{
			break;
		}

		char model_buf[16];
		const int model_n = snprintf(model_buf, sizeof model_buf, "%" PRIu32, se->key.model);
		uint32_t scale_bits = 0;
		memcpy(&scale_bits, &se->key.hash.scale, sizeof scale_bits);
		char scale_buf[16];
		const int scale_n = snprintf(scale_buf, sizeof scale_buf, "%08" PRIx32, scale_bits);
		char hex_buf[DF_FACES_VECTOR_SIZE * 2];
		for (size_t k = 0; k < DF_FACES_VECTOR_SIZE; k++)
		{
			const uint8_t byte = (uint8_t)se->key.hash.values[k];
			hex_buf[k * 2u] = HEX_DIGITS[byte >> 4u];
			hex_buf[k * 2u + 1u] = HEX_DIGITS[byte & 15u];
		}
		char person_buf[16];
		int person_n = 0;
		if (m->person != 0)
		{
			person_n = snprintf(person_buf, sizeof person_buf, "%" PRIu32, m->person);
		}
		char vis_buf[8];
		const int vis_n = snprintf(vis_buf, sizeof vis_buf, "%d", (int)m->visibility);

		const dd_string row[DF_CSV_COLUMNS_COUNT] = {df_cs("signature"),
		                                             df_string_empty(),
		                                             df_string_empty(),
		                                             {(const uint8_t*)model_buf, (size_t)model_n},
		                                             {(const uint8_t*)scale_buf, (size_t)scale_n},
		                                             {(const uint8_t*)hex_buf, sizeof hex_buf},
		                                             {(const uint8_t*)person_buf, (size_t)person_n},
		                                             {(const uint8_t*)vis_buf, (size_t)vis_n},
		                                             {rejected_buf.p, rejected_buf.count}};
		st = append_csv_row(&csv, row, DF_CSV_COLUMNS_COUNT);
	}
	df_array_free(&rejected_buf);
	df_roster_release(people);
	signature_entries_array_free(&marks);

	if (st != DD_OK)
	{
		df_array_free(&csv);
		return st;
	}
	df_array_free(out_bytes);
	*out_bytes = csv;
	return DD_OK;
}

static int32_t cmp_u32_val(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint32_t va = *(const uint32_t*)a;
	const uint32_t vb = *(const uint32_t*)b;
	if (va < vb)
	{
		return -1;
	}
	return va > vb ? 1 : 0;
}

df_face_import_result df_face_book_import_csv(df_face_book* book, dd_string csv)
{
	df_face_import_result result;
	memset(&result, 0, sizeof result);
	if (df_face_book_is_read_only(book))
	{
		(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
		                   df_cs("the face book is being changed in another Diffractor window"));
		return result;
	}

	if (csv.len >= 3u && csv.p[0] == 0xefu && csv.p[1] == 0xbbu && csv.p[2] == 0xbfu)
	{
		csv.p += 3u;
		csv.len -= 3u;
	}

	size_t width = 1u;
	for (size_t i = 0; i < csv.len && csv.p[i] != '\r' && csv.p[i] != '\n'; i++)
	{
		if (csv.p[i] == ',')
		{
			width++;
		}
	}
	if (width != DF_CSV_COLUMNS_COUNT && width != DF_CSV_LEGACY_COLUMNS_COUNT)
	{
		(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
		                   df_cs("invalid face data header"));
		return result;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 4096u);
	dd_string row[DF_CSV_LEGACY_COLUMNS_COUNT];
	if (!read_csv_row(&csv, &arena, row, width) || !dd_string_eq(row[0], DF_CSV_FORMAT))
	{
		dd_arena_free(&arena);
		(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
		                   df_cs("not a Diffractor faces CSV file"));
		return result;
	}
	for (size_t i = 2u; i < width; i++)
	{
		if (row[i].len != 0)
		{
			dd_arena_free(&arena);
			(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
			                   df_cs("not a Diffractor faces CSV file"));
			return result;
		}
	}

	int32_t version = 0;
	if (!csv_parse_i32(row[1], &version) || version < 2 || version > DF_CSV_VERSION)
	{
		dd_arena_free(&arena);
		(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
		                   df_cs("unsupported face data version"));
		return result;
	}
	const bool portable = (version >= 4);
	if (!read_csv_row(&csv, &arena, row, width))
	{
		dd_arena_free(&arena);
		(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
		                   df_cs("invalid face data columns"));
		return result;
	}
	const dd_string* expected_cols = portable ? DF_CSV_COLUMNS : DF_CSV_LEGACY_COLUMNS;
	for (size_t i = 0; i < width; i++)
	{
		if (!dd_string_eq(row[i], expected_cols[i]))
		{
			dd_arena_free(&arena);
			(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
			                   df_cs("invalid face data columns"));
			return result;
		}
	}

	df_array imported;
	df_array_init(&imported, sizeof(df_kept_person));
	df_array incoming;
	df_array_init(&incoming, sizeof(df_picture_marks));
	df_hash incoming_by_path;
	df_hash_init(&incoming_by_path);
	df_array exact;
	df_array_init(&exact, sizeof(df_signature_mark_entry));
	df_hash ids;
	df_hash_init(&ids);
	df_array names; /* df_face_alias */
	df_array_init(&names, sizeof(df_face_alias));
	df_hash names_set;
	df_hash_init(&names_set);

	size_t record = 2u;
	bool valid = true;
	while (csv.len > 0)
	{
		record++;
		valid = read_csv_row(&csv, &arena, row, width);
		if (valid && (dd_string_eq(row[0], df_cs("person")) || (version >= 3 && dd_string_eq(row[0], df_cs("alias")))))
		{
			df_kept_person p;
			p.name = df_intern(txt_str_trim(row[2]));
			valid = csv_parse_u32(row[1], &p.id) && p.id != 0 && p.name.len != 0;
			if (valid)
			{
				const uint64_t nk = df_hash_string_nocase(p.name);
				if (df_hash_get(&names_set, nk, NULL))
				{
					valid = false;
				}
				else
				{
					(void)df_hash_put(&names_set, nk, 1u);
					df_face_alias* al = (df_face_alias*)df_array_push(&names);
					if (al == NULL)
					{
						valid = false;
					}
					else
					{
						al->name = p.name;
						al->person = p.id;
					}
				}
			}
			for (size_t i = 3u; valid && i < width; i++)
			{
				if (row[i].len != 0)
				{
					valid = false;
				}
			}
			if (valid && dd_string_eq(row[0], df_cs("person")))
			{
				if (df_hash_get(&ids, (uint64_t)p.id, NULL))
				{
					valid = false;
				}
				else
				{
					(void)df_hash_put(&ids, (uint64_t)p.id, 1u);
					df_kept_person* ip = (df_kept_person*)df_array_push(&imported);
					if (ip == NULL)
					{
						valid = false;
					}
					else
					{
						*ip = p;
					}
				}
			}
		}
		else if (valid && dd_string_eq(row[0], portable ? df_cs("signature") : df_cs("face")))
		{
			dd_string path = df_string_empty();
			df_face_signature key;
			memset(&key, 0, sizeof key);
			df_face_mark m;
			df_face_mark_init(&m);
			valid = (row[1].len == 0 && row[2].len == 0);
			if (portable)
			{
				valid = valid && parse_csv_key(row, &key);
			}
			else
			{
				valid = valid && is_valid_full_path(row[3]);
				if (valid)
				{
					path = df_intern(row[3]);
					valid = txt_number_parse_double(row[4], &m.box.x) && isfinite(m.box.x) &&
					        txt_number_parse_double(row[5], &m.box.y) && isfinite(m.box.y) &&
					        txt_number_parse_double(row[6], &m.box.width) && m.box.width > 0.0 && m.box.width <= 2.0 &&
					        txt_number_parse_double(row[7], &m.box.height) && m.box.height > 0.0 &&
					        m.box.height <= 2.0 && csv_parse_i32(row[8], &m.position) && m.position >= 0 &&
					        m.position <= 255;
				}
			}
			const dd_string* state = &row[width - 3u];
			df_face_visibility vis = DF_FACE_VISIBILITY_VISIBLE;
			valid = valid && (state[0].len == 0 || (csv_parse_u32(state[0], &m.person) && m.person != 0)) &&
			        csv_visibility(state[1], version, &vis);
			m.visibility = vis;

			dd_string rejected = state[2];
			while (valid && rejected.len > 0)
			{
				size_t end = rejected.len;
				for (size_t k = 0; k < rejected.len; k++)
				{
					if (rejected.p[k] == ' ')
					{
						end = k;
						break;
					}
				}
				uint32_t rid = 0;
				valid = csv_parse_u32((dd_string){rejected.p, end}, &rid) && rid != 0 && rid != m.person;
				if (valid)
				{
					uint32_t* rp = (uint32_t*)df_array_push(&m.rejected);
					if (rp == NULL)
					{
						valid = false;
					}
					else
					{
						*rp = rid;
					}
				}
				if (end == rejected.len)
				{
					break;
				}
				rejected.p += end + 1u;
				rejected.len -= end + 1u;
				if (rejected.len == 0)
				{
					valid = false;
				}
			}
			if (valid)
			{
				(void)df_array_sort(&m.rejected, cmp_u32_val, NULL);
				for (size_t k = 1u; k < m.rejected.count; k++)
				{
					if (*(const uint32_t*)df_array_at(&m.rejected, k - 1u) ==
					    *(const uint32_t*)df_array_at(&m.rejected, k))
					{
						valid = false;
						break;
					}
				}
			}
			if (valid && portable)
			{
				if (sig_find(&exact, &key) != NULL || sig_set(&exact, &key, true, &m) != DD_OK)
				{
					valid = false;
				}
			}
			else if (valid)
			{
				const uint64_t pk = df_item_key(path);
				uint64_t idx64 = 0;
				df_picture_marks* pm = NULL;
				if (df_hash_get(&incoming_by_path, pk, &idx64))
				{
					pm = (df_picture_marks*)df_array_at(&incoming, (size_t)idx64);
				}
				else
				{
					const size_t idx = incoming.count;
					pm = (df_picture_marks*)df_array_push(&incoming);
					if (pm == NULL || df_hash_put(&incoming_by_path, pk, (uint64_t)idx) != DD_OK)
					{
						valid = false;
					}
					else
					{
						pm->path = path;
						df_array_init(&pm->marks, sizeof(df_face_mark));
					}
				}
				if (valid)
				{
					for (size_t k = 0; k < pm->marks.count; k++)
					{
						const df_face_mark* old = (const df_face_mark*)df_array_at(&pm->marks, k);
						if (old->position == m.position && box_union_share(old->box, m.box) >= DF_LEAST_SHARE)
						{
							valid = false;
							break;
						}
					}
				}
				if (valid)
				{
					df_face_mark* mp = (df_face_mark*)df_array_push(&pm->marks);
					if (mp == NULL)
					{
						valid = false;
					}
					else
					{
						*mp = m;
						df_array_init(&m.rejected, sizeof(uint32_t));
					}
				}
			}
			df_face_mark_free(&m);
		}
		else
		{
			valid = false;
		}

		if (!valid)
		{
			snprintf(result.error, sizeof result.error, "invalid face data at CSV record %zu", record);
			break;
		}
	}

	if (valid)
	{
		for (size_t i = 0; i < names.count; i++)
		{
			const df_face_alias* al = (const df_face_alias*)df_array_at(&names, i);
			if (!df_hash_get(&ids, (uint64_t)al->person, NULL))
			{
				(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
				                   df_cs("a former name refers to a person not in the file"));
				valid = false;
				break;
			}
		}
	}
	if (valid)
	{
		for (size_t i = 0; i < exact.count && valid; i++)
		{
			const df_signature_mark_entry* se = (const df_signature_mark_entry*)df_array_at(&exact, i);
			if (se->mark.person != 0 && !df_hash_get(&ids, (uint64_t)se->mark.person, NULL))
			{
				valid = false;
			}
			for (size_t ri = 0; valid && ri < se->mark.rejected.count; ri++)
			{
				if (!df_hash_get(&ids, (uint64_t)*(const uint32_t*)df_array_at(&se->mark.rejected, ri), NULL))
				{
					valid = false;
				}
			}
		}
		for (size_t i = 0; i < incoming.count && valid; i++)
		{
			const df_picture_marks* pm = (const df_picture_marks*)df_array_at(&incoming, i);
			for (size_t j = 0; j < pm->marks.count && valid; j++)
			{
				const df_face_mark* m = (const df_face_mark*)df_array_at(&pm->marks, j);
				if (m->person != 0 && !df_hash_get(&ids, (uint64_t)m->person, NULL))
				{
					valid = false;
				}
				for (size_t ri = 0; valid && ri < m->rejected.count; ri++)
				{
					if (!df_hash_get(&ids, (uint64_t)*(const uint32_t*)df_array_at(&m->rejected, ri), NULL))
					{
						valid = false;
					}
				}
			}
		}
		if (!valid)
		{
			(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
			                   df_cs("a face refers to a person not in the file"));
		}
	}

	if (!valid)
	{
		dd_arena_free(&arena);
		df_array_free(&imported);
		picture_marks_array_free(&incoming);
		df_hash_free(&incoming_by_path);
		signature_entries_array_free(&exact);
		df_hash_free(&ids);
		df_array_free(&names);
		df_hash_free(&names_set);
		return result;
	}

	sys_mutex_lock_exclusive(&book->rw);
	df_hash local_ids;
	df_hash_init(&local_ids);
	df_book_write write;
	df_book_write_init(&write);
	df_roster* changed = roster_clone(book->roster);
	df_hash known;
	df_hash_init(&known);
	for (size_t i = 0; i < book->roster->people.count; i++)
	{
		const df_kept_person* p = (const df_kept_person*)df_array_at(&book->roster->people, i);
		(void)df_hash_put(&known, df_hash_string_nocase(p->name), (uint64_t)p->id);
	}
	for (size_t i = 0; i < book->roster->aliases.count; i++)
	{
		const df_face_alias* al = (const df_face_alias*)df_array_at(&book->roster->aliases, i);
		(void)df_hash_put(&known, df_hash_string_nocase(al->name), (uint64_t)al->person);
	}

	bool conflict = false;
	for (size_t i = 0; i < names.count; i++)
	{
		const df_face_alias* al = (const df_face_alias*)df_array_at(&names, i);
		uint64_t local_id = 0;
		if (!df_hash_get(&known, df_hash_string_nocase(al->name), &local_id))
		{
			continue;
		}
		uint64_t prev_id = 0;
		if (df_hash_get(&local_ids, (uint64_t)al->person, &prev_id))
		{
			if (prev_id != local_id)
			{
				(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
				                   df_cs("the names of an imported person belong to different local people"));
				conflict = true;
				break;
			}
		}
		else
		{
			(void)df_hash_put(&local_ids, (uint64_t)al->person, local_id);
		}
	}
	if (!conflict && imported.count - local_ids.count > (uint64_t)UINT32_MAX + 1u - book->next_id)
	{
		(void)df_text_copy(dd_slice_u8_make((uint8_t*)result.error, sizeof result.error),
		                   df_cs("no more person IDs available"));
		conflict = true;
	}
	if (conflict || changed == NULL)
	{
		sys_mutex_unlock_exclusive(&book->rw);
		if (changed != NULL)
		{
			df_roster_release(changed);
		}
		df_hash_free(&local_ids);
		df_book_write_free(&write);
		df_hash_free(&known);
		dd_arena_free(&arena);
		df_array_free(&imported);
		picture_marks_array_free(&incoming);
		df_hash_free(&incoming_by_path);
		signature_entries_array_free(&exact);
		df_hash_free(&ids);
		df_array_free(&names);
		df_hash_free(&names_set);
		return result;
	}

	result.people_joined = local_ids.count;
	for (size_t i = 0; i < imported.count; i++)
	{
		const df_kept_person* p = (const df_kept_person*)df_array_at(&imported, i);
		if (df_hash_get(&local_ids, (uint64_t)p->id, NULL))
		{
			continue;
		}
		const uint32_t id = take_id(book);
		(void)df_hash_put(&local_ids, (uint64_t)p->id, (uint64_t)id);
		const df_kept_person np = {id, p->name};
		df_kept_person* cp = (df_kept_person*)df_array_push(&changed->people);
		df_kept_person* wp = (df_kept_person*)df_array_push(&write.people);
		if (cp != NULL)
		{
			*cp = np;
		}
		if (wp != NULL)
		{
			*wp = np;
		}
		result.people_added++;
	}

	for (size_t i = 0; i < names.count; i++)
	{
		const df_face_alias* al = (const df_face_alias*)df_array_at(&names, i);
		if (df_hash_get(&known, df_hash_string_nocase(al->name), NULL))
		{
			continue;
		}
		uint64_t id64 = 0;
		(void)df_hash_get(&local_ids, (uint64_t)al->person, &id64);
		const uint32_t id = (uint32_t)id64;
		const df_kept_person* kp = df_roster_person(changed, id);
		if (kp != NULL && txt_icmp(al->name, kp->name) == 0)
		{
			continue;
		}
		(void)roster_set_alias(changed, al->name, id);
		df_face_alias* wa = (df_face_alias*)df_array_push(&write.aliases);
		if (wa != NULL)
		{
			wa->name = al->name;
			wa->person = id;
		}
	}

	for (size_t i = 0; i < exact.count; i++)
	{
		df_signature_mark_entry* se = (df_signature_mark_entry*)df_array_at(&exact, i);
		df_face_mark* m = &se->mark;
		if (m->person != 0)
		{
			uint64_t id64 = 0;
			(void)df_hash_get(&local_ids, (uint64_t)m->person, &id64);
			m->person = (uint32_t)id64;
		}
		for (size_t ri = 0; ri < m->rejected.count; ri++)
		{
			uint32_t* r = (uint32_t*)df_array_at(&m->rejected, ri);
			uint64_t id64 = 0;
			(void)df_hash_get(&local_ids, (uint64_t)*r, &id64);
			*r = (uint32_t)id64;
		}
		(void)df_array_sort(&m->rejected, cmp_u32_val, NULL);
		for (size_t ri = 1u; ri < m->rejected.count;)
		{
			if (*(const uint32_t*)df_array_at(&m->rejected, ri - 1u) == *(const uint32_t*)df_array_at(&m->rejected, ri))
			{
				df_array_remove(&m->rejected, ri);
			}
			else
			{
				ri++;
			}
		}
		if (m->person != 0 && has_u32_sorted(&m->rejected, m->person))
		{
			m->person = 0;
		}

		result.faces++;
		const df_signature_mark_entry* it = sig_find(&book->signatures, &se->key);
		if (it != NULL && it->has_mark)
		{
			const df_face_mark* old = &it->mark;
			if (old->person != 0)
			{
				m->person = old->person;
			}
			if (old->visibility > m->visibility)
			{
				m->visibility = old->visibility;
			}
			for (size_t ri = 0; ri < old->rejected.count; ri++)
			{
				(void)add_rejection(m, *(const uint32_t*)df_array_at(&old->rejected, ri));
			}
			if (old->person != 0)
			{
				erase_rejection(m, old->person);
			}
			else if (m->person != 0 && has_u32_sorted(&m->rejected, m->person))
			{
				m->person = 0;
			}
			if (df_face_mark_eq(m, old))
			{
				continue;
			}
		}
		(void)sig_set(&book->signatures, &se->key, true, m);
		(void)sig_set(&write.signatures, &se->key, true, m);
	}

	for (size_t i = 0; i < incoming.count; i++)
	{
		df_picture_marks* pm = (df_picture_marks*)df_array_at(&incoming, i);
		df_picture_marks* stored = marks_find_mut(book, pm->path);
		if (stored == NULL)
		{
			df_array empty_arr;
			df_array_init(&empty_arr, sizeof(df_face_mark));
			(void)marks_set_picture(book, pm->path, &empty_arr);
			df_array_free(&empty_arr);
			stored = marks_find_mut(book, pm->path);
		}
		df_array* local = &stored->marks;
		df_array boxes;
		df_array_init(&boxes, sizeof(df_rectd));
		df_array positions;
		df_array_init(&positions, sizeof(int32_t));
		df_array unsigned_rows;
		df_array_init(&unsigned_rows, sizeof(size_t));
		for (size_t li = 0; li < local->count; li++)
		{
			const df_face_mark* lm = (const df_face_mark*)df_array_at(local, li);
			if (lm->has_signature)
			{
				continue;
			}
			df_rectd* bp = (df_rectd*)df_array_push(&boxes);
			int32_t* pp = (int32_t*)df_array_push(&positions);
			size_t* up = (size_t*)df_array_push(&unsigned_rows);
			if (bp != NULL && pp != NULL && up != NULL)
			{
				*bp = lm->box;
				*pp = lm->position;
				*up = li;
			}
		}

		df_array matches;
		df_array_init(&matches, sizeof(int32_t));
		const df_face_mark_view pm_view = {(const df_face_mark*)pm->marks.p, pm->marks.count};
		const df_rectd_view boxes_view = {(const df_rectd*)boxes.p, boxes.count};
		const dd_view_i32 pos_view = {(const int32_t*)positions.p, positions.count};
		const df_opt_sig_view no_sigs = {NULL, NULL, 0};
		(void)match_positions(pm_view, boxes_view, pos_view, no_sigs, &matches);

		bool updated = false;
		const int32_t* match_p = (const int32_t*)matches.p;
		for (size_t mi = 0; mi < pm->marks.count; mi++)
		{
			df_face_mark* m = (df_face_mark*)df_array_at(&pm->marks, mi);
			if (m->person != 0)
			{
				uint64_t id64 = 0;
				(void)df_hash_get(&local_ids, (uint64_t)m->person, &id64);
				m->person = (uint32_t)id64;
			}
			for (size_t ri = 0; ri < m->rejected.count; ri++)
			{
				uint32_t* r = (uint32_t*)df_array_at(&m->rejected, ri);
				uint64_t id64 = 0;
				(void)df_hash_get(&local_ids, (uint64_t)*r, &id64);
				*r = (uint32_t)id64;
			}
			(void)df_array_sort(&m->rejected, cmp_u32_val, NULL);
			for (size_t ri = 1u; ri < m->rejected.count;)
			{
				if (*(const uint32_t*)df_array_at(&m->rejected, ri - 1u) ==
				    *(const uint32_t*)df_array_at(&m->rejected, ri))
				{
					df_array_remove(&m->rejected, ri);
				}
				else
				{
					ri++;
				}
			}
			if (m->person != 0 && has_u32_sorted(&m->rejected, m->person))
			{
				m->person = 0;
			}

			if (match_p[mi] >= 0)
			{
				const size_t row_idx = *(const size_t*)df_array_at(&unsigned_rows, (size_t)match_p[mi]);
				df_face_mark* old = (df_face_mark*)df_array_at(local, row_idx);
				if (old->person != 0)
				{
					m->person = old->person;
				}
				if (old->visibility > m->visibility)
				{
					m->visibility = old->visibility;
				}
				for (size_t ri = 0; ri < old->rejected.count; ri++)
				{
					(void)add_rejection(m, *(const uint32_t*)df_array_at(&old->rejected, ri));
				}
				if (old->person != 0)
				{
					erase_rejection(m, old->person);
				}
				else if (m->person != 0 && has_u32_sorted(&m->rejected, m->person))
				{
					m->person = 0;
				}
				if (df_face_mark_eq(m, old))
				{
					continue;
				}
				(void)df_face_mark_copy(old, m);
			}
			else
			{
				const df_face_mark_view local_view = {(const df_face_mark*)local->p, local->count};
				const df_face_mark* old = df_faces_find_mark(local_view, m->box, m->position);
				if (old != NULL && old->has_signature)
				{
					const df_signature_mark_entry* ex = sig_find(&book->signatures, &old->signature);
					if (ex != NULL && ex->has_mark)
					{
						df_face_mark joined;
						df_face_mark_init(&joined);
						if (df_face_mark_copy(&joined, &ex->mark) == DD_OK)
						{
							const bool same = join_legacy(&joined, m) && df_face_mark_eq(&joined, &ex->mark);
							df_face_mark_free(&joined);
							if (same)
							{
								continue;
							}
						}
					}
				}
				df_face_mark* dst = (df_face_mark*)df_array_push(local);
				if (dst != NULL)
				{
					df_face_mark_init(dst);
					(void)df_face_mark_copy(dst, m);
				}
			}
			updated = true;
		}

		result.faces += pm->marks.count;
		if (updated)
		{
			df_picture_marks* wpm = (df_picture_marks*)df_array_push(&write.pictures);
			if (wpm != NULL)
			{
				wpm->path = stored->path;
				df_array_init(&wpm->marks, sizeof(df_face_mark));
				(void)face_marks_array_copy(&wpm->marks, local);
			}
		}

		df_array_free(&boxes);
		df_array_free(&positions);
		df_array_free(&unsigned_rows);
		df_array_free(&matches);
	}

	if (write.people.count > 0 || write.aliases.count > 0)
	{
		df_roster_release(book->roster);
		book->roster = changed;
	}
	else
	{
		df_roster_release(changed);
	}
	if (!df_book_write_empty(&write))
	{
		book_publish_locked(book, &write);
	}
	else
	{
		df_book_write_free(&write);
	}
	sys_mutex_unlock_exclusive(&book->rw);

	df_hash_free(&local_ids);
	df_hash_free(&known);
	dd_arena_free(&arena);
	df_array_free(&imported);
	picture_marks_array_free(&incoming);
	df_hash_free(&incoming_by_path);
	signature_entries_array_free(&exact);
	df_hash_free(&ids);
	df_array_free(&names);
	df_hash_free(&names_set);

	result.ok = true;
	return result;
}
