// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The address box's completions and predictions. Ranks history, recent folders, tags, index vocabulary,
// occasions and scoped values (tag:, with:, original:, ...) on DF_QUEUE_AUTO_COMPLETE, counting what each finds
// through df_search_counter with a cancellation version, before publishing them for UI_Q_COMPLETIONS.

#include "app_search.h"

#include "app.h"
#include "app_match.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_toolbar.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "model.h"
#include "model_db.h"
#include "model_faces.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_property.h"
#include "model_search.h"
#include "ui_controls.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	DF_PREDICTION_COUNT_BUDGET_US = 40000,
	DF_SCOPE_WEIGHT = 20,
	DF_OCCASION_WEIGHT = 25,
	DF_LITERAL_QUERY_WEIGHT = 1000,
	DF_MAX_PORTRAIT_JOBS = 5,
	DF_MAX_PORTRAIT_CACHE = 32
};

typedef struct portrait_entry
{
	uint32_t face;
	const df_image* tile; /* retained */
} portrait_entry;

typedef struct portrait_job
{
	uint32_t face;
	dd_string path; /* interned */
	df_rectd area;
	const df_encoded_image* thumb; /* retained */
	const df_image* tile;          /* retained */
} portrait_job;

typedef struct df_search_auto_complete_state
{
	df_array known;             /* df_string_count */
	uint32_t search_generation; /* atomic */
	df_cancel count_version;
	df_array candidates; /* df_match_candidate */
	dd_arena candidates_arena;
	bool has_candidates;
	const df_overview* portrait_overview; /* retained */
	df_array portraits;                   /* portrait_entry */
	char last_query[DF_PATH_CAP];
	sys_mutex req_lock;
	struct ac_req* queued_req;
	uint32_t deliveries_for_test;
} df_search_auto_complete_state;

static df_search_auto_complete_state state;
static bool state_initialized = false;

static void ensure_init(void)
{
	if (!state_initialized)
	{
		memset(&state, 0, sizeof state);
		df_array_init(&state.known, sizeof(df_string_count));
		df_array_init(&state.candidates, sizeof(df_match_candidate));
		dd_arena_init_growable(&state.candidates_arena, df_alloc(), 16384);
		df_array_init(&state.portraits, sizeof(portrait_entry));
		state_initialized = true;
	}
}

static dd_string arena_dup(dd_arena* arena, dd_string s)
{
	if (s.len == 0)
	{
		return df_string_empty();
	}
	uint8_t* mem = (uint8_t*)dd_arena_alloc(arena, s.len + 1u, 1u);
	if (mem == NULL)
	{
		return df_string_empty();
	}
	memcpy(mem, s.p, s.len);
	mem[s.len] = '\0';
	return (dd_string){mem, s.len};
}

static void add_known_weight(df_array* known, dd_string text, int32_t delta)
{
	for (size_t i = 0; i < known->count; ++i)
	{
		df_string_count* sc = (df_string_count*)df_array_at(known, i);
		if (dd_string_eq(sc->text, text))
		{
			sc->count += delta;
			return;
		}
	}
	df_string_count* added = (df_string_count*)df_array_push(known);
	if (added != NULL)
	{
		added->text = df_intern(text);
		added->count = delta;
	}
}

static int32_t find_known_weight(const df_array* known, dd_string text)
{
	for (size_t i = 0; i < known->count; ++i)
	{
		const df_string_count* sc = (const df_string_count*)df_array_at(known, i);
		if (dd_string_eq(sc->text, text))
		{
			return sc->count;
		}
	}
	return 0;
}

void df_search_auto_complete_init(df_view_state* vs)
{
	ensure_init();
	df_array_clear(&state.known);
	if (vs == NULL)
	{
		return;
	}

	(void)df_history_state_count_strings(&vs->history, &state.known, 1);
	(void)df_recent_state_count_strings(&vs->recent_folders, &state.known, 1, df_string_empty());
	(void)df_recent_state_count_strings(&vs->recent_tags, &state.known, 1, df_string_empty());

	for (size_t i = 0; i < vs->recent_tags.count; ++i)
	{
		const dd_string tag = vs->recent_tags.items[i];
		char hbuf[DF_NAME_CAP];
		snprintf(hbuf, sizeof hbuf, "#%.*s", (int)tag.len, tag.p != NULL ? (const char*)tag.p : "");
		add_known_weight(&state.known, df_cs(hbuf), 1);
	}

	const dd_string wf = df_cs(df_setting()->write_folder);
	if (wf.len > 0)
	{
		add_known_weight(&state.known, wf, 1);
	}

	df_prop_scope scopes[DF_PROP_KEY_COUNT];
	const size_t sc_count = df_key_scopes((df_prop_scope_slice){scopes, DF_PROP_KEY_COUNT});
	for (size_t i = 0; i < sc_count; ++i)
	{
		char wbuf[128];
		snprintf(wbuf, sizeof wbuf, "with:%.*s", (int)scopes[i].scope.len, (const char*)scopes[i].scope.p);
		add_known_weight(&state.known, df_cs(wbuf), 1);
		snprintf(wbuf, sizeof wbuf, "without:%.*s", (int)scopes[i].scope.len, (const char*)scopes[i].scope.p);
		add_known_weight(&state.known, df_cs(wbuf), 1);
	}
}

static void free_ac_req(struct ac_req* req);

void df_search_auto_complete_clear(void)
{
	ensure_init();
	(void)sys_atomic_add_u32(&state.search_generation, 1u);
	(void)df_cancel_begin(&state.count_version);
	sys_mutex_lock_exclusive(&state.req_lock);
	struct ac_req* queued = state.queued_req;
	state.queued_req = NULL;
	sys_mutex_unlock_exclusive(&state.req_lock);
	free_ac_req(queued);
	df_array_clear(&state.known);
	df_array_clear(&state.candidates);
	dd_arena_free(&state.candidates_arena);
	dd_arena_init_growable(&state.candidates_arena, df_alloc(), 16384);
	state.has_candidates = false;
}

static void clear_portraits(void)
{
	for (size_t i = 0; i < state.portraits.count; ++i)
	{
		portrait_entry* e = (portrait_entry*)df_array_at(&state.portraits, i);
		df_image_release(e->tile);
	}
	df_array_clear(&state.portraits);
}

void df_search_auto_complete_reset(void)
{
	if (!state_initialized)
	{
		return;
	}
	df_search_auto_complete_clear();
	clear_portraits();
	df_overview_release(state.portrait_overview);
	state.portrait_overview = NULL;
	df_array_free(&state.known);
	df_array_free(&state.candidates);
	dd_arena_free(&state.candidates_arena);
	df_array_free(&state.portraits);
	state_initialized = false;
}

const df_image* df_search_auto_complete_portrait(uint32_t face)
{
	if (!state_initialized)
	{
		return NULL;
	}
	for (size_t i = 0; i < state.portraits.count; ++i)
	{
		const portrait_entry* e = (const portrait_entry*)df_array_at(&state.portraits, i);
		if (e->face == face)
		{
			return e->tile;
		}
	}
	return NULL;
}

/* ---- Small local helpers ------------------------------------------------------------------------------------- */

static bool starts_with_ci(dd_string text, dd_string prefix)
{
	return prefix.len <= text.len && df_text_ieq((dd_string){text.p, prefix.len}, prefix);
}

static bool is_path_str(dd_string text)
{
	if (text.len == 0)
	{
		return false;
	}
	if (sys_environment_facts_now().family == SYS_FAMILY_WINDOWS)
	{
		if (text.len >= 2 && (text.p[0] == '\\' || text.p[0] == '/') && (text.p[1] == '\\' || text.p[1] == '/'))
		{
			return true;
		}
		if (text.len >= 2 && ((text.p[0] >= 'a' && text.p[0] <= 'z') || (text.p[0] >= 'A' && text.p[0] <= 'Z')) &&
		    text.p[1] == ':')
		{
			return text.len == 2 || text.p[2] == '\\' || text.p[2] == '/';
		}
		return false;
	}
	return text.p[0] == '/';
}

static bool is_network_path(dd_string text)
{
	return text.len >= 2 && (text.p[0] == '\\' || text.p[0] == '/') && text.p[1] == text.p[0];
}

static bool path_exists(dd_string path)
{
	sys_path_state st;
	dd_error err = {0};
	return sys_path_state_get(path, &st, &err) == DD_OK && st.presence == SYS_PRESENCE_FOUND;
}

static const df_face_person* find_overview_person(const df_overview* overview, dd_string name)
{
	if (overview == NULL)
	{
		return NULL;
	}
	for (size_t i = 0; i < overview->people.count; ++i)
	{
		const df_face_person* p = (const df_face_person*)df_array_at(&overview->people, i);
		if (df_text_ieq(p->name, name))
		{
			return p;
		}
	}
	return NULL;
}

/* ---- Candidate builders & ranking ---------------------------------------------------------------------------- */

static int32_t calc_word_weight(const df_auto_complete_word* word, const df_array* known)
{
	const int32_t occ = word->occurrences < 10 ? word->occurrences : 10;
	return 1 + occ + find_known_weight(known, df_cs(word->text));
}

static int32_t calc_folder_weight(const df_auto_complete_folder* path, dd_string query, const df_array* known)
{
	int32_t result = 1 + find_known_weight(known, path->path);
	const dd_string name = sys_path_file_name(path->path);
	if (df_text_ieq(name, query))
	{
		result += 5;
	}
	return result;
}

static void copy_find_parts(const txt_find_part* parts, size_t count, df_match_highlights* out)
{
	memset(out, 0, sizeof *out);
	const size_t n = df_min_size(count, DF_MATCH_MAX_SPANS);
	for (size_t i = 0; i < n; ++i)
	{
		out->spans[i].offset = (uint32_t)parts[i].offset;
		out->spans[i].length = (uint32_t)parts[i].length;
	}
	out->count = n;
}

static df_match_candidate make_text_candidate(dd_arena* arena, dd_string text, dd_string lead,
                                              const df_match_highlights* highlights, int32_t weight, df_icon icon,
                                              bool drop_when_empty)
{
	df_match_candidate c;
	memset(&c, 0, sizeof c);
	c.is_folder = false;
	c.drop_when_empty = drop_when_empty;
	c.text = arena_dup(arena, text);
	c.lead = arena_dup(arena, lead);
	if (highlights != NULL)
	{
		c.highlights = *highlights;
	}
	c.weight = weight;
	c.icon = icon;
	return c;
}

static df_match_candidate make_folder_candidate(dd_arena* arena, dd_string folder, dd_string lead,
                                                const df_match_highlights* highlights, int32_t weight)
{
	df_match_candidate c;
	memset(&c, 0, sizeof c);
	c.is_folder = true;
	c.folder = df_intern(folder);
	c.lead = arena_dup(arena, lead);
	if (highlights != NULL)
	{
		c.highlights = *highlights;
	}
	c.weight = weight;
	c.icon = DF_ICON_FOLDER;
	return c;
}

static bool candidate_prediction_search(const df_match_candidate* match, df_search* out)
{
	df_search_init(out);
	if (match->is_folder && match->lead.len == 0)
	{
		(void)df_search_add_selector_text(out, match->folder);
		return !df_search_is_empty(out);
	}
	char buf[DF_PATH_CAP];
	const dd_string edit = df_auto_complete_edit_text(match->lead, match->is_folder ? match->folder : match->text,
	                                                  match->is_folder, match->raw_edit_text,
	                                                  dd_slice_of((uint8_t*)buf, sizeof buf));
	(void)df_search_parse_without_probing(edit, out);
	return !df_search_is_empty(out);
}

static int32_t count_rank(uint64_t count)
{
	return (int32_t)llround(8.0 * log10(1.0 + (double)count));
}

static int32_t cmp_candidate_weight_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_match_candidate* ca = (const df_match_candidate*)a;
	const df_match_candidate* cb = (const df_match_candidate*)b;
	if (ca->weight > cb->weight)
	{
		return -1;
	}
	if (ca->weight < cb->weight)
	{
		return 1;
	}
	return 0;
}

static bool count_predictions(df_array* found, const uint32_t* current_gen, uint32_t search_gen, bool rank,
                              const df_cancel* cancel, uint32_t cancel_gen, df_search_counter* counter,
                              df_search* search)
{
	(void)df_array_sort(found, cmp_candidate_weight_desc, NULL);

	/* Deduplicate by edit_text (case-insensitive), keeping first (highest weight). */
	df_hash seen;
	df_hash_init(&seen);
	size_t write_idx = 0;
	for (size_t i = 0; i < found->count; ++i)
	{
		const df_match_candidate* c = (const df_match_candidate*)df_array_at(found, i);
		char ebuf[DF_PATH_CAP];
		const dd_string edit = df_auto_complete_edit_text(c->lead, c->is_folder ? c->folder : c->text, c->is_folder,
		                                                  c->raw_edit_text, dd_slice_of((uint8_t*)ebuf, sizeof ebuf));
		const uint64_t h = df_hash_string_nocase(edit);
		if (!df_hash_get(&seen, h, NULL))
		{
			(void)df_hash_put(&seen, h, 1u);
			if (write_idx != i)
			{
				df_match_candidate* dst = (df_match_candidate*)df_array_at(found, write_idx);
				*dst = *c;
			}
			++write_idx;
		}
	}
	found->count = write_idx;
	df_hash_free(&seen);

	const uint64_t deadline_ns = sys_monotonic_ns() + (uint64_t)DF_PREDICTION_COUNT_BUDGET_US * UINT64_C(1000);
	for (size_t i = 0; search != NULL && i < found->count; ++i)
	{
		if (sys_atomic_load_u32(current_gen) != search_gen || df_cancelled(cancel, cancel_gen))
		{
			return false;
		}
		if (sys_monotonic_ns() > deadline_ns)
		{
			break;
		}
		df_match_candidate* match = (df_match_candidate*)df_array_at(found, i);
		if (candidate_prediction_search(match, search))
		{
			uint64_t cnt = 0;
			if (df_search_counter_try_count_items(counter, search, cancel, cancel_gen, &cnt))
			{
				match->has_count = true;
				match->count = cnt;
			}
		}
	}

	if (sys_atomic_load_u32(current_gen) != search_gen || df_cancelled(cancel, cancel_gen))
	{
		return false;
	}

	size_t kept = 0;
	for (size_t i = 0; i < found->count; ++i)
	{
		const df_match_candidate* c = (const df_match_candidate*)df_array_at(found, i);
		if (c->drop_when_empty && c->has_count && c->count == 0)
		{
			continue;
		}
		if (kept != i)
		{
			df_match_candidate* dst = (df_match_candidate*)df_array_at(found, kept);
			*dst = *c;
		}
		++kept;
	}
	found->count = kept;

	if (rank)
	{
		for (size_t i = 0; i < found->count; ++i)
		{
			df_match_candidate* match = (df_match_candidate*)df_array_at(found, i);
			if (match->has_count)
			{
				match->weight += count_rank(match->count);
			}
		}
		(void)df_array_sort(found, cmp_candidate_weight_desc, NULL);
	}

	return true;
}

static void add_person_completions(df_index_state* index, const df_search_scope_completion* scope, df_array* found,
                                   dd_arena* arena, size_t limit)
{
	df_array people;
	df_array_init(&people, sizeof(df_auto_complete_word));
	(void)df_index_state_auto_complete_people(index, scope->value, limit, &people);

	for (size_t i = 0; i < people.count; ++i)
	{
		const df_auto_complete_word* person = (const df_auto_complete_word*)df_array_at(&people, i);
		const dd_string ptext = df_cs(person->text);
		char fbuf[DF_SEARCH_SCOPE_BUF_CAP];
		const dd_string formatted = df_search_scope_format(scope, ptext, dd_slice_of((uint8_t*)fbuf, sizeof fbuf));

		df_match_highlights hl;
		copy_find_parts(person->highlights, person->highlight_count, &hl);
		const uint32_t offset = (uint32_t)sizeof("person:\"") - 1u;
		for (size_t h = 0; h < hl.count; ++h)
		{
			hl.spans[h].offset += offset;
		}

		const int32_t occ = person->occurrences < 20 ? person->occurrences : 20;
		df_match_candidate row = make_text_candidate(arena, formatted, scope->lead, &hl, DF_SCOPE_WEIGHT + occ,
		                                             DF_ICON_PERSON, false);
		row.person_name = arena_dup(arena, ptext);

		if (found->count > 0)
		{
			df_match_candidate* first = (df_match_candidate*)df_array_at(found, 0);
			if (!first->is_folder)
			{
				char b1[DF_PATH_CAP];
				char b2[DF_PATH_CAP];
				const dd_string e1 = df_auto_complete_edit_text(first->lead, first->text, false, first->raw_edit_text,
				                                                dd_slice_of((uint8_t*)b1, sizeof b1));
				const dd_string e2 = df_auto_complete_edit_text(row.lead, row.text, false, row.raw_edit_text,
				                                                dd_slice_of((uint8_t*)b2, sizeof b2));
				if (df_text_ieq(e1, e2))
				{
					first->person_name = row.person_name;
				}
			}
		}

		df_match_candidate* slot = (df_match_candidate*)df_array_push(found);
		if (slot != NULL)
		{
			*slot = row;
		}
	}

	df_array_free(&people);
}

static bool add_scope_completions(df_index_state* index, const df_search_scope_completion* scope, df_array* found,
                                  dd_arena* arena, size_t max_results)
{
	if (scope->kind == DF_SEARCH_SCOPE_NONE)
	{
		return false;
	}

	if (scope->kind == DF_SEARCH_SCOPE_TAG && scope->lead.len > 0)
	{
		df_array ctx_tags;
		df_array_init(&ctx_tags, sizeof(dd_string));
		size_t pos = 0;
		while (pos < scope->lead.len)
		{
			while (pos < scope->lead.len && (scope->lead.p[pos] == ' ' || scope->lead.p[pos] == '\t'))
			{
				++pos;
			}
			const size_t start = pos;
			while (pos < scope->lead.len && scope->lead.p[pos] != ' ' && scope->lead.p[pos] != '\t')
			{
				++pos;
			}
			if (pos > start + 1 && scope->lead.p[start] == '#')
			{
				dd_string* t = (dd_string*)df_array_push(&ctx_tags);
				if (t != NULL)
				{
					*t = (dd_string){scope->lead.p + start + 1, pos - start - 1};
				}
			}
		}
		df_array companions;
		df_array_init(&companions, sizeof(df_auto_complete_word));
		(void)df_index_state_auto_complete_tag_companions(index,
		                                                  (dd_view_string){(const dd_string*)ctx_tags.p,
		                                                                   ctx_tags.count},
		                                                  scope->value, max_results, &companions);
		for (size_t i = 0; i < companions.count; ++i)
		{
			const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&companions, i);
			df_match_highlights hl;
			copy_find_parts(w->highlights, w->highlight_count, &hl);
			const int32_t occ = w->occurrences < 20 ? w->occurrences : 20;
			df_match_candidate* slot = (df_match_candidate*)df_array_push(found);
			if (slot != NULL)
			{
				*slot = make_text_candidate(arena, df_cs(w->text), scope->lead, &hl, DF_SCOPE_WEIGHT + occ, DF_ICON_TAG,
				                            true);
			}
		}
		df_array_free(&companions);
		df_array_free(&ctx_tags);
	}

	if (scope->kind == DF_SEARCH_SCOPE_WITH || scope->kind == DF_SEARCH_SCOPE_WITHOUT)
	{
		df_prop_scope scopes[DF_PROP_KEY_COUNT];
		const size_t sc_count = df_key_scopes((df_prop_scope_slice){scopes, DF_PROP_KEY_COUNT});
		for (size_t i = 0; i < sc_count && found->count < max_results; ++i)
		{
			if (scope->value.len == 0 || starts_with_ci(scopes[i].scope, scope->value))
			{
				char fbuf[DF_SEARCH_SCOPE_BUF_CAP];
				const dd_string formatted = df_search_scope_format(scope, scopes[i].scope,
				                                                   dd_slice_of((uint8_t*)fbuf, sizeof fbuf));
				df_match_candidate* slot = (df_match_candidate*)df_array_push(found);
				if (slot != NULL)
				{
					*slot = make_text_candidate(arena, formatted, scope->lead, NULL, DF_SCOPE_WEIGHT,
					                            df_search_icon(formatted), true);
				}
			}
		}
	}
	else if (scope->kind == DF_SEARCH_SCOPE_LOCATION)
	{
		df_array locs;
		df_array_init(&locs, sizeof(df_auto_complete_word));
		(void)df_index_state_auto_complete_locations(index, scope->value, max_results, scope->level, &locs);
		for (size_t i = 0; i < locs.count && found->count < max_results; ++i)
		{
			const df_auto_complete_word* loc = (const df_auto_complete_word*)df_array_at(&locs, i);
			char fbuf[DF_SEARCH_SCOPE_BUF_CAP];
			const dd_string formatted = df_search_scope_format(scope, df_cs(loc->text),
			                                                   dd_slice_of((uint8_t*)fbuf, sizeof fbuf));
			df_match_highlights hl;
			copy_find_parts(loc->highlights, loc->highlight_count, &hl);
			const int32_t occ = loc->occurrences < 20 ? loc->occurrences : 20;
			df_match_candidate* slot = (df_match_candidate*)df_array_push(found);
			if (slot != NULL)
			{
				*slot = make_text_candidate(arena, formatted, scope->lead, &hl, DF_SCOPE_WEIGHT + occ, DF_ICON_LOCATION,
				                            true);
			}
		}
		df_array_free(&locs);
	}
	else if (scope->kind == DF_SEARCH_SCOPE_PERSON)
	{
		const size_t rem = found->count < max_results ? max_results - found->count : 0;
		add_person_completions(index, scope, found, arena, rem);
	}
	else
	{
		char vbuf[DF_SEARCH_SCOPE_BUF_CAP];
		const dd_string vq = df_search_scope_vocab_query(scope, dd_slice_of((uint8_t*)vbuf, sizeof vbuf));
		df_array words;
		df_array_init(&words, sizeof(df_auto_complete_word));
		(void)df_index_state_auto_complete_words(index, vq, max_results, &words);
		for (size_t i = 0; i < words.count && found->count < max_results; ++i)
		{
			const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&words, i);
			char fbuf[DF_SEARCH_SCOPE_BUF_CAP];
			const dd_string formatted = df_search_scope_format(scope, df_cs(w->text),
			                                                   dd_slice_of((uint8_t*)fbuf, sizeof fbuf));
			df_match_highlights hl;
			copy_find_parts(w->highlights, w->highlight_count, &hl);
			const df_icon icon = scope->kind == DF_SEARCH_SCOPE_TAG ? DF_ICON_TAG : df_search_icon(formatted);
			df_match_candidate* slot = (df_match_candidate*)df_array_push(found);
			if (slot != NULL)
			{
				*slot = make_text_candidate(arena, formatted, scope->lead, &hl, DF_SCOPE_WEIGHT, icon, true);
			}
		}
		df_array_free(&words);
	}

	return found->count > 0;
}

static dd_string occasion_days(df_occasion_type occasion)
{
	switch (occasion)
	{
	case DF_OCCASION_CHRISTMAS: return df_tt(DF_T_OCCASION_CHRISTMAS_DAYS);
	case DF_OCCASION_CHRISTMAS_EVE: return df_tt(DF_T_OCCASION_CHRISTMAS_EVE_DAYS);
	case DF_OCCASION_NEW_YEAR: return df_tt(DF_T_OCCASION_NEW_YEAR_DAYS);
	case DF_OCCASION_EASTER:
	case DF_OCCASION_ORTHODOX_EASTER: return df_tt(DF_T_OCCASION_EASTER_DAYS);
	case DF_OCCASION_NONE: break;
	}
	return df_string_empty();
}

static bool is_plain_occasion_word(dd_string text)
{
	if (text.len < 2 || is_path_str(text))
	{
		return false;
	}
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c == '#' || c == '@' || c == '-' || c == '!' || c == '"' || c == '\'')
		{
			return false;
		}
	}
	return true;
}

static bool add_occasion_completions(dd_string query, dd_string lead, dd_string language, df_array* found,
                                     dd_arena* arena, df_search_counter* counter, const df_cancel* cancel,
                                     uint32_t cancel_gen, df_search* search)
{
	const size_t lead_clamped = df_min_size(lead.len, query.len);
	const dd_string active = {query.p + lead_clamped, query.len - lead_clamped};
	dd_string scope = df_tt(DF_T_QUERY_ORIGINAL);
	dd_string row_lead = lead;
	df_array occasions;
	df_array_init(&occasions, sizeof(df_occasion_name));
	bool date_scoped = false;

	size_t colon = SIZE_MAX;
	for (size_t i = 0; i < active.len; ++i)
	{
		if (active.p[i] == ':')
		{
			colon = i;
			break;
		}
	}

	if (colon != SIZE_MAX)
	{
		const df_prop_key* key = df_prop_from_prefix((dd_string){active.p, colon});
		const bool is_date_scope = key != NULL && (key->id == DF_PROP_CREATED_EXIF || key->id == DF_PROP_CREATED_UTC ||
		                                           key->id == DF_PROP_MODIFIED);
		if (!is_date_scope || is_path_str(active))
		{
			df_array_free(&occasions);
			return false;
		}
		dd_string typed = {active.p + colon + 1, active.len - colon - 1};
		if (typed.len > 0 && (typed.p[0] == '"' || typed.p[0] == '\''))
		{
			++typed.p;
			--typed.len;
		}
		scope = (dd_string){active.p, colon};
		(void)df_occasions_named_from(typed, language, &occasions);
		date_scoped = true;
	}
	else
	{
		if (query.len == 0 || query.p[query.len - 1] == ' ' || query.p[query.len - 1] == '\t')
		{
			df_array_free(&occasions);
			return false;
		}
		const dd_string whole = txt_str_trim(query);
		if (is_plain_occasion_word(whole))
		{
			(void)df_occasions_named_from(whole, language, &occasions);
			if (occasions.count > 0)
			{
				row_lead = df_string_empty();
			}
		}
		if (occasions.count == 0 && lead.len > 0 && is_plain_occasion_word(active))
		{
			(void)df_occasions_named_from(active, language, &occasions);
		}
	}

	for (size_t i = 0; i < occasions.count; ++i)
	{
		if (df_cancelled(cancel, cancel_gen))
		{
			break;
		}
		const df_occasion_name* occ = (const df_occasion_name*)df_array_at(&occasions, i);
		char low_buf[128];
		size_t low_len = 0;
		(void)txt_lower_string(occ->name, dd_slice_of((uint8_t*)low_buf, sizeof low_buf), &low_len);
		const dd_string lowered = {(const uint8_t*)low_buf, low_len};
		char term_buf[256];
		const dd_string term = df_format_occasion_term(scope, lowered,
		                                               dd_slice_of((uint8_t*)term_buf, sizeof term_buf));
		df_match_candidate row = make_text_candidate(arena, term, row_lead, NULL, DF_OCCASION_WEIGHT, DF_ICON_TIME,
		                                             true);

		const dd_string days = occasion_days(occ->occasion);
		char label_buf[DF_LINE_CAP];
		const dd_slice_u8 label = dd_slice_of(label_buf, sizeof label_buf);
		(void)df_text_copy(label, occ->name);
		(void)df_text_append(label, df_cs(" \xC2\xB7 "));
		(void)df_text_append(label, days);

		if (search != NULL && candidate_prediction_search(&row, search))
		{
			uint32_t years = 0;
			if (df_search_counter_try_count_years(counter, search, cancel, cancel_gen, &years) && years > 0)
			{
				char yrs_buf[128];
				const dd_string yrs = df_format_plural(DF_P_OCCASION_YEARS_FMT, (int64_t)years, 0,
				                                       dd_slice_of((uint8_t*)yrs_buf, sizeof yrs_buf));
				(void)df_text_append(label, df_cs(" \xC2\xB7 "));
				(void)df_text_append(label, yrs);
			}
		}

		if (row_lead.len > 0)
		{
			char lbuf[DF_LINE_CAP];
			const dd_string lead_sp = df_auto_complete_lead(row_lead, dd_slice_of((uint8_t*)lbuf, sizeof lbuf));
			char full_lbl[DF_LINE_CAP];
			const dd_slice_u8 full = dd_slice_of(full_lbl, sizeof full_lbl);
			(void)df_text_copy(full, lead_sp);
			row.label = arena_dup(arena, df_text_append(full, df_cs(label_buf)));
		}
		else
		{
			row.label = arena_dup(arena, df_cs(label_buf));
		}

		df_match_candidate* slot = (df_match_candidate*)df_array_push(found);
		if (slot != NULL)
		{
			*slot = row;
		}
	}

	const bool res = date_scoped && occasions.count > 0;
	df_array_free(&occasions);
	return res;
}

static size_t split_whitespace(dd_string text, dd_string* out, size_t cap)
{
	size_t n = 0;
	size_t i = 0;
	while (i < text.len && n < cap)
	{
		while (i < text.len && (text.p[i] == ' ' || text.p[i] == '\t'))
		{
			++i;
		}
		const size_t start = i;
		while (i < text.len && text.p[i] != ' ' && text.p[i] != '\t')
		{
			++i;
		}
		if (i > start)
		{
			out[n++] = (dd_string){text.p + start, i - start};
		}
	}
	return n;
}

static void add_child_folder_completions(dd_string query, dd_view_string query_parts, df_array* out_found,
                                         dd_arena* out_arena)
{
	dd_string folder = query;
	if (!path_exists(folder))
	{
		folder = sys_path_folder(folder);
	}
	if (folder.len == 0 || !path_exists(folder))
	{
		return;
	}

	uint8_t scratch_buf[2048];
	dd_arena scratch = {0};
	dd_arena_init_growable_over(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf), df_alloc(), 4096);
	dd_pack pack = {.alloc = df_alloc()};
	const dd_block* listing = NULL;
	dd_error err = {0};
	const bool show_hidden = df_setting()->show_hidden;
	if (sys_listing_list(folder, show_hidden, &scratch, &pack, &listing, &err) == DD_OK && listing != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0)
			{
				continue;
			}
			const dd_string name = sys_listing_name(listing, &entries[i]);
			char pbuf[DF_PATH_CAP];
			const dd_string joined = df_path_combine(folder, name, dd_slice_of((uint8_t*)pbuf, sizeof pbuf));
			df_match_highlights m;
			if (df_find_auto_complete(query_parts, joined, true, &m))
			{
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_folder_candidate(out_arena, joined, df_string_empty(), &m, 10);
				}
			}
		}
		if (pack.allocated)
		{
			dd_block_free(listing, df_alloc());
		}
	}
	dd_arena_free(&scratch);
}

static void build_candidates(df_index_state* index, dd_string query, dd_string current_search_text,
                             dd_view_string recents, const df_array* known, dd_string language, size_t max_results,
                             const uint32_t* current_gen, uint32_t search_gen, const df_cancel* cancel,
                             uint32_t cancel_gen, df_array* out_found, dd_arena* out_arena)
{
	df_search_counter counter;
	df_search_counter_init(&counter, index);
	const dd_allocator* alloc = df_alloc();
	df_search* const search = dd_alloc(alloc, sizeof *search);
	if (search == NULL)
	{
		df_log(df_cs("search"), df_cs("Could not allocate a workspace for search suggestions"));
	}

	dd_string query_parts[32];
	const size_t qp_count = split_whitespace(query, query_parts, 32);
	const dd_string trimmed_query = txt_str_trim(query);
	bool scoped = false;

	if (query.len > 0)
	{
		df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
		if (slot != NULL)
		{
			*slot = make_text_candidate(out_arena, query, df_string_empty(), NULL, DF_LITERAL_QUERY_WEIGHT,
			                            df_search_icon(query), false);
		}
	}

	const bool showing_recents = qp_count == 0 || df_text_ieq(query, current_search_text);
	if (showing_recents)
	{
		for (size_t i = recents.len; i > 0; --i)
		{
			const dd_string recent = recents.p[i - 1];
			const bool folder_offered = is_path_str(recent) && (is_network_path(recent) || path_exists(recent));
			df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
			if (slot != NULL)
			{
				*slot = folder_offered ? make_folder_candidate(out_arena, recent, df_string_empty(), NULL, 1)
				                       : make_text_candidate(out_arena, recent, df_string_empty(), NULL, 1,
				                                             df_search_icon(recent), false);
			}
		}
	}
	else
	{
		const df_search_scope_completion scope = df_classify_search_scope(query);
		scoped = add_scope_completions(index, &scope, out_found, out_arena, max_results);
		if (!scoped)
		{
			scoped = add_occasion_completions(query, scope.lead, language, out_found, out_arena, &counter, cancel,
			                                  cancel_gen, search);
		}
		if (txt_str_trim(scope.lead).len > 0 && !is_path_str(trimmed_query))
		{
			const dd_string frag = {query.p + scope.lead.len, query.len - scope.lead.len};
			df_array refs;
			df_array_init(&refs, sizeof(df_auto_complete_word));
			if (search != NULL)
			{
				df_search_init(search);
				(void)df_search_parse_without_probing(scope.lead, search);
				(void)df_search_counter_refinements(&counter, search, frag, cancel, cancel_gen, &refs);
			}
			for (size_t i = 0; i < refs.count; ++i)
			{
				const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&refs, i);
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					const dd_string wt = df_cs(w->text);
					*slot = make_text_candidate(out_arena, wt, scope.lead, NULL, 40, df_search_icon(wt), true);
				}
			}
			df_array_free(&refs);

			if (!scoped && frag.len > 0 && frag.p[0] != ' ' && frag.p[0] != '\t')
			{
				bool has_special = false;
				for (size_t i = 0; i < frag.len; ++i)
				{
					const uint8_t c = frag.p[i];
					if (c == ':' || c == '-' || c == '!' || c == '"' || c == '\'')
					{
						has_special = true;
						break;
					}
				}
				if (!has_special)
				{
					df_search_scope_completion person = scope;
					person.kind = DF_SEARCH_SCOPE_PERSON;
					person.value = frag;
					add_person_completions(index, &person, out_found, out_arena, 4);
				}
			}
		}

		if (out_found->count < max_results && is_path_str(trimmed_query))
		{
			add_child_folder_completions(query, (dd_view_string){query_parts, qp_count}, out_found, out_arena);
		}

		if (!scoped && out_found->count < max_results)
		{
			df_array folders;
			df_array_init(&folders, sizeof(df_auto_complete_folder));
			(void)df_index_state_auto_complete_folders(index, query, 6, &folders);
			for (size_t i = 0; i < folders.count; ++i)
			{
				const df_auto_complete_folder* f = (const df_auto_complete_folder*)df_array_at(&folders, i);
				df_match_highlights hl;
				copy_find_parts(f->highlights, f->highlight_count, &hl);
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_folder_candidate(out_arena, f->path, df_string_empty(), &hl,
					                              calc_folder_weight(f, query, known));
				}
			}
			df_array_free(&folders);
		}

		if (!scoped && out_found->count < max_results)
		{
			df_array words;
			df_array_init(&words, sizeof(df_auto_complete_word));
			(void)df_index_state_auto_complete_words(index, query, 12, &words);
			for (size_t i = 0; i < words.count; ++i)
			{
				const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&words, i);
				df_match_highlights hl;
				copy_find_parts(w->highlights, w->highlight_count, &hl);
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_text_candidate(out_arena, df_cs(w->text), df_string_empty(), &hl,
					                            calc_word_weight(w, known), DF_ICON_SEARCH, true);
				}
			}
			df_array_free(&words);
		}

		if (!scoped && qp_count == 1 && trimmed_query.len > 0 && trimmed_query.p[0] != '#' && trimmed_query.p[0] != '@')
		{
			char hq[DF_NAME_CAP];
			snprintf(hq, sizeof hq, "#%.*s", (int)trimmed_query.len, (const char*)trimmed_query.p);
			df_array tags;
			df_array_init(&tags, sizeof(df_auto_complete_word));
			(void)df_index_state_auto_complete_words(index, df_cs(hq), 8, &tags);
			for (size_t i = 0; i < tags.count; ++i)
			{
				const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&tags, i);
				df_match_highlights hl;
				copy_find_parts(w->highlights, w->highlight_count, &hl);
				const int32_t occ = w->occurrences < 10 ? w->occurrences : 10;
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_text_candidate(out_arena, df_cs(w->text), df_string_empty(), &hl, 15 + occ,
					                            DF_ICON_TAG, true);
				}
			}
			df_array_free(&tags);

			if (trimmed_query.len >= 2)
			{
				char aq[DF_NAME_CAP];
				snprintf(aq, sizeof aq, "@%.*s", (int)trimmed_query.len, (const char*)trimmed_query.p);
				df_array atwords;
				df_array_init(&atwords, sizeof(df_auto_complete_word));
				(void)df_index_state_auto_complete_words(index, df_cs(aq), 4, &atwords);
				for (size_t i = 0; i < atwords.count; ++i)
				{
					const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&atwords, i);
					if (w->text[0] != '@')
					{
						continue;
					}
					df_match_highlights hl;
					copy_find_parts(w->highlights, w->highlight_count, &hl);
					const int32_t occ = w->occurrences < 10 ? w->occurrences : 10;
					const dd_string wt = df_cs(w->text);
					df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
					if (slot != NULL)
					{
						*slot = make_text_candidate(out_arena, wt, df_string_empty(), &hl, 15 + occ, df_search_icon(wt),
						                            true);
					}
				}
				df_array_free(&atwords);
			}
		}

		if (!scoped && trimmed_query.len > 0 && trimmed_query.p[0] != '#' && trimmed_query.p[0] != '@' &&
		    !is_path_str(trimmed_query))
		{
			df_search_scope_completion person;
			memset(&person, 0, sizeof person);
			person.kind = DF_SEARCH_SCOPE_PERSON;
			person.value = trimmed_query;
			add_person_completions(index, &person, out_found, out_arena, 5);

			df_array locs;
			df_array_init(&locs, sizeof(df_auto_complete_word));
			(void)df_index_state_auto_complete_locations(index, trimmed_query, 5, DF_LOCATION_LEVEL_ANY, &locs);
			for (size_t i = 0; i < locs.count; ++i)
			{
				const df_auto_complete_word* loc = (const df_auto_complete_word*)df_array_at(&locs, i);
				df_match_highlights hl;
				copy_find_parts(loc->highlights, loc->highlight_count, &hl);
				const int32_t occ = loc->occurrences < 10 ? loc->occurrences : 10;
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_text_candidate(out_arena, df_cs(loc->text), df_string_empty(), &hl, 12 + occ,
					                            DF_ICON_LOCATION, true);
				}
			}
			df_array_free(&locs);
		}
	}

	if (!scoped && out_found->count < max_results && qp_count > 1)
	{
		const dd_string query_back = query_parts[qp_count - 1];
		const size_t back_off = (size_t)(query_back.p - query.p);
		const dd_string lead_text = {query.p, back_off};

		df_array words;
		df_array_init(&words, sizeof(df_auto_complete_word));
		(void)df_index_state_auto_complete_words(index, query_back, max_results, &words);
		for (size_t i = 0; i < words.count; ++i)
		{
			const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&words, i);
			df_match_highlights hl;
			copy_find_parts(w->highlights, w->highlight_count, &hl);
			df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
			if (slot != NULL)
			{
				*slot = make_text_candidate(out_arena, df_cs(w->text), lead_text, &hl, calc_word_weight(w, known),
				                            DF_ICON_SEARCH, true);
			}
		}
		df_array_free(&words);

		if (out_found->count < max_results)
		{
			df_array folders;
			df_array_init(&folders, sizeof(df_auto_complete_folder));
			(void)df_index_state_auto_complete_folders(index, query_back, max_results, &folders);
			for (size_t i = 0; i < folders.count; ++i)
			{
				const df_auto_complete_folder* f = (const df_auto_complete_folder*)df_array_at(&folders, i);
				df_match_highlights hl;
				copy_find_parts(f->highlights, f->highlight_count, &hl);
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_folder_candidate(out_arena, f->path, lead_text, &hl,
					                              calc_folder_weight(f, query, known));
				}
			}
			df_array_free(&folders);
		}
	}

	if (out_found->count < max_results && query.len > 0 &&
	    (query.p[query.len - 1] == ' ' || query.p[query.len - 1] == '\t'))
	{
		df_array ctx_tags;
		df_array_init(&ctx_tags, sizeof(dd_string));
		for (size_t i = 0; i < qp_count; ++i)
		{
			if (query_parts[i].len > 1 && query_parts[i].p[0] == '#')
			{
				dd_string* t = (dd_string*)df_array_push(&ctx_tags);
				if (t != NULL)
				{
					*t = (dd_string){query_parts[i].p + 1, query_parts[i].len - 1};
				}
			}
		}
		df_array companions;
		df_array_init(&companions, sizeof(df_auto_complete_word));
		(void)df_index_state_auto_complete_tag_companions(index,
		                                                  (dd_view_string){(const dd_string*)ctx_tags.p,
		                                                                   ctx_tags.count},
		                                                  df_string_empty(), 8, &companions);
		for (size_t i = 0; i < companions.count; ++i)
		{
			const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&companions, i);
			df_match_highlights hl;
			copy_find_parts(w->highlights, w->highlight_count, &hl);
			const int32_t occ = w->occurrences < 20 ? w->occurrences : 20;
			df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
			if (slot != NULL)
			{
				*slot = make_text_candidate(out_arena, df_cs(w->text), query, &hl, 30 + occ, DF_ICON_TAG, true);
			}
		}
		df_array_free(&companions);
		df_array_free(&ctx_tags);

		if (out_found->count < max_results)
		{
			for (size_t i = 0; i < known->count; ++i)
			{
				const df_string_count* sc = (const df_string_count*)df_array_at(known, i);
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_text_candidate(out_arena, sc->text, query, NULL, sc->count, DF_ICON_SEARCH, false);
				}
			}
		}

		if (out_found->count < max_results)
		{
			df_array groups;
			df_array_init(&groups, sizeof(df_auto_complete_word));
			(void)df_index_state_auto_complete_words(index, df_cs("@"), max_results, &groups);
			for (size_t i = 0; i < groups.count; ++i)
			{
				const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&groups, i);
				df_match_highlights hl;
				copy_find_parts(w->highlights, w->highlight_count, &hl);
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_text_candidate(out_arena, df_cs(w->text), query, &hl, calc_word_weight(w, known),
					                            DF_ICON_SEARCH, true);
				}
			}
			df_array_free(&groups);
		}

		if (out_found->count < max_results)
		{
			df_array tags;
			df_array_init(&tags, sizeof(df_auto_complete_word));
			(void)df_index_state_auto_complete_words(index, df_cs("#"), max_results, &tags);
			for (size_t i = 0; i < tags.count; ++i)
			{
				const df_auto_complete_word* w = (const df_auto_complete_word*)df_array_at(&tags, i);
				df_match_highlights hl;
				copy_find_parts(w->highlights, w->highlight_count, &hl);
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_text_candidate(out_arena, df_cs(w->text), query, &hl, calc_word_weight(w, known),
					                            DF_ICON_TAG, true);
				}
			}
			df_array_free(&tags);
		}
	}

	if (out_found->count < max_results)
	{
		for (size_t i = 0; i < known->count && out_found->count < max_results; ++i)
		{
			const df_string_count* sc = (const df_string_count*)df_array_at(known, i);
			if (starts_with_ci(sc->text, trimmed_query))
			{
				df_match_candidate* slot = (df_match_candidate*)df_array_push(out_found);
				if (slot != NULL)
				{
					*slot = make_text_candidate(out_arena, sc->text, df_string_empty(), NULL, 0, DF_ICON_SEARCH, false);
				}
			}
		}
	}

	if (count_predictions(out_found, current_gen, search_gen, !showing_recents, cancel, cancel_gen, &counter, search))
	{
		if (out_found->count > max_results)
		{
			out_found->count = max_results;
		}
	}
	else
	{
		out_found->count = 0;
	}

	df_search_counter_free(&counter);
	if (search != NULL)
	{
		dd_free(alloc, search, sizeof *search);
	}
}

/* ---- Async request & portrait loading ------------------------------------------------------------------------ */

typedef struct ac_req
{
	df_index_state* index;
	uint32_t search_generation;
	uint32_t cancel_gen;
	char query[DF_PATH_CAP];
	char current_search_text[DF_PATH_CAP];
	char language[32];
	df_array recents; /* dd_string (interned) */
	df_array known;   /* df_string_count (interned) */
} ac_req;

static void free_ac_req(ac_req* req)
{
	if (req != NULL)
	{
		df_array_free(&req->recents);
		df_array_free(&req->known);
		dd_free(df_alloc(), req, sizeof *req);
	}
}

typedef struct ac_res
{
	uint32_t search_generation;
	df_array candidates; /* df_match_candidate */
	dd_arena arena;
	const df_overview* overview; /* retained */
	df_array portrait_jobs;      /* portrait_job */
} ac_res;

typedef struct portrait_batch
{
	uint32_t search_generation;
	uint32_t cancel_gen;
	const df_overview* overview; /* retained */
	df_array jobs;               /* portrait_job */
} portrait_batch;

static void portrait_batch_release(void* block)
{
	portrait_batch* batch = (portrait_batch*)block;
	for (size_t i = 0; i < batch->jobs.count; ++i)
	{
		portrait_job* j = (portrait_job*)df_array_at(&batch->jobs, i);
		df_encoded_image_release(j->thumb);
		df_image_release(j->tile);
	}
	df_array_free(&batch->jobs);
	df_overview_release(batch->overview);
	dd_free(df_alloc(), batch, sizeof *batch);
}

static void portraits_ui_cb(void* block)
{
	portrait_batch* batch = (portrait_batch*)block;

	const df_overview* active = df_faces_active_overview();
	if (sys_atomic_load_u32(&state.search_generation) == batch->search_generation && state.portrait_overview == active)
	{
		bool changed = false;
		for (size_t i = 0; i < batch->jobs.count; ++i)
		{
			const portrait_job* j = (const portrait_job*)df_array_at(&batch->jobs, i);
			if (j->tile == NULL)
			{
				continue;
			}
			if (state.portraits.count >= DF_MAX_PORTRAIT_CACHE)
			{
				portrait_entry* oldest = (portrait_entry*)df_array_at(&state.portraits, 0);
				df_image_release(oldest->tile);
				df_array_remove(&state.portraits, 0);
			}
			portrait_entry* slot = (portrait_entry*)df_array_push(&state.portraits);
			if (slot != NULL)
			{
				slot->face = j->face;
				slot->tile = df_image_retain(j->tile);
				changed = true;
			}
		}
		if (changed)
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
		}
	}
	df_overview_release(active);

	portrait_batch_release(batch);
}

static void portraits_decode_worker(void* block)
{
	portrait_batch* batch = (portrait_batch*)block;

	df_files ff;
	const bool have_files = df_files_init(&ff) == DD_OK;
	for (size_t i = 0; i < batch->jobs.count && have_files; ++i)
	{
		if (df_cancelled(&state.count_version, batch->cancel_gen))
		{
			break;
		}
		portrait_job* j = (portrait_job*)df_array_at(&batch->jobs, i);
		if (df_encoded_image_is_valid(j->thumb))
		{
			const df_image* decoded = df_files_image_to_surface(&ff, j->thumb, (ld_size){256, 256}, false,
			                                                    &state.count_version, batch->cancel_gen,
			                                                    DF_DECODE_INTENT_THUMBNAIL);
			if (decoded != NULL)
			{
				j->tile = df_faces_cut_tile(decoded, j->area, 40);
				df_image_release(decoded);
			}
		}
	}
	if (have_files)
	{
		df_files_free(&ff);
	}

	if (df_cancelled(&state.count_version, batch->cancel_gen))
	{
		portrait_batch_release(batch);
		return;
	}
	/* Refused, the batch is released: its portraits are not shown. */
	(void)df_ui_post_owned(portraits_ui_cb, batch, portrait_batch_release);
}

static void portraits_db_worker(void* block)
{
	portrait_batch* batch = (portrait_batch*)block;

	const df_database* db = df_app_database();
	for (size_t i = 0; i < batch->jobs.count && db != NULL; ++i)
	{
		if (df_cancelled(&state.count_version, batch->cancel_gen))
		{
			break;
		}
		portrait_job* j = (portrait_job*)df_array_at(&batch->jobs, i);
		df_db_thumbnail loaded = df_database_load_thumbnail(db, j->path);
		j->thumb = loaded.thumb;
	}

	if (df_cancelled(&state.count_version, batch->cancel_gen))
	{
		portrait_batch_release(batch);
		return;
	}
	/* Refused, the batch is released: its portraits are not loaded. */
	(void)df_async_post_owned(DF_QUEUE_THUMBNAIL_DECODE, portraits_decode_worker, batch, portrait_batch_release);
}

static void collect_portrait_jobs(const df_overview* overview, const df_array* found, df_array* out_jobs)
{
	if (overview == NULL || overview->store == NULL)
	{
		return;
	}
	for (size_t i = 0; i < found->count && out_jobs->count < DF_MAX_PORTRAIT_JOBS; ++i)
	{
		const df_match_candidate* row = (const df_match_candidate*)df_array_at(found, i);
		if (row->is_folder || row->person_name.len == 0)
		{
			continue;
		}
		const df_face_person* person = find_overview_person(overview, row->person_name);
		if (person == NULL || person->samples.count == 0)
		{
			continue;
		}
		for (size_t s = 0; s < person->samples.count; ++s)
		{
			const uint32_t face = *(const uint32_t*)df_array_at(&person->samples, s);
			const df_picture_run* run = df_face_store_run_of_face(overview->store, face);
			if (run != NULL && !run->video)
			{
				portrait_job* pj = (portrait_job*)df_array_push(out_jobs);
				if (pj != NULL)
				{
					memset(pj, 0, sizeof *pj);
					pj->face = face;
					pj->path = df_interned_text(run->path);
					pj->area = df_face_entry_bounds(df_face_store_entry(overview->store, face));
				}
				break;
			}
		}
	}
}

static void ac_res_release(void* block)
{
	ac_res* res = (ac_res*)block;
	df_array_free(&res->candidates);
	dd_arena_free(&res->arena);
	df_array_free(&res->portrait_jobs);
	df_overview_release(res->overview);
	dd_free(df_alloc(), res, sizeof *res);
}

static void ac_deliver_ui(void* block)
{
	ac_res* res = (ac_res*)block;

	if (sys_atomic_load_u32(&state.search_generation) == res->search_generation)
	{
		++state.deliveries_for_test;
		df_array_free(&state.candidates);
		dd_arena_free(&state.candidates_arena);
		state.candidates = res->candidates;
		state.candidates_arena = res->arena;
		state.has_candidates = true;
		df_array_init(&res->candidates, sizeof(df_match_candidate));
		dd_arena_init_growable(&res->arena, df_alloc(), 0);

		const df_overview* active = df_faces_active_overview();
		if (res->overview != NULL && res->overview == active && res->portrait_jobs.count > 0)
		{
			if (state.portrait_overview != res->overview)
			{
				clear_portraits();
				df_overview_release(state.portrait_overview);
				state.portrait_overview = df_overview_retain(res->overview);
			}
			/* Filter out already-cached faces. */
			size_t keep = 0;
			for (size_t i = 0; i < res->portrait_jobs.count; ++i)
			{
				const portrait_job* pj = (const portrait_job*)df_array_at(&res->portrait_jobs, i);
				if (df_search_auto_complete_portrait(pj->face) == NULL)
				{
					if (keep != i)
					{
						*(portrait_job*)df_array_at(&res->portrait_jobs, keep) = *pj;
					}
					++keep;
				}
			}
			res->portrait_jobs.count = keep;

			if (keep > 0)
			{
				portrait_batch* batch = (portrait_batch*)dd_alloc(df_alloc(), sizeof *batch);
				if (batch != NULL)
				{
					batch->search_generation = res->search_generation;
					batch->cancel_gen = df_cancel_current(&state.count_version);
					batch->overview = df_overview_retain(res->overview);
					batch->jobs = res->portrait_jobs;
					df_array_init(&res->portrait_jobs, sizeof(portrait_job));
					/* Refused, the batch is released: its portraits are not loaded. */
					(void)df_async_post_owned(DF_QUEUE_DATABASE, portraits_db_worker, batch, portrait_batch_release);
				}
			}
		}
		df_overview_release(active);

		df_toolbar_list_completions();
	}

	ac_res_release(res);
}

static void ac_worker(dd_view_u8 payload)
{
	(void)payload;
	sys_mutex_lock_exclusive(&state.req_lock);
	ac_req* req = state.queued_req;
	state.queued_req = NULL;
	sys_mutex_unlock_exclusive(&state.req_lock);
	if (req == NULL)
	{
		return;
	}

	if (sys_atomic_load_u32(&state.search_generation) == req->search_generation &&
	    !df_cancelled(&state.count_version, req->cancel_gen))
	{
		ac_res* res = (ac_res*)dd_alloc(df_alloc(), sizeof *res);
		if (res != NULL)
		{
			memset(res, 0, sizeof *res);
			res->search_generation = req->search_generation;
			df_array_init(&res->candidates, sizeof(df_match_candidate));
			dd_arena_init_growable(&res->arena, df_alloc(), 8192);
			df_array_init(&res->portrait_jobs, sizeof(portrait_job));

			build_candidates(req->index, df_cs(req->query), df_cs(req->current_search_text),
			                 (dd_view_string){(const dd_string*)req->recents.p, req->recents.count}, &req->known,
			                 df_cs(req->language), DF_SEARCH_MAX_PREDICTIONS, &state.search_generation,
			                 req->search_generation, &state.count_version, req->cancel_gen, &res->candidates,
			                 &res->arena);

			res->overview = df_faces_active_overview();
			collect_portrait_jobs(res->overview, &res->candidates, &res->portrait_jobs);

			/* Refused, the result is released: its candidates are not shown. */
			(void)df_ui_post_owned(ac_deliver_ui, res, ac_res_release);
		}
	}

	df_array_free(&req->recents);
	df_array_free(&req->known);
	dd_free(df_alloc(), req, sizeof *req);
}

void df_search_auto_complete_request(df_view_state* vs, dd_string query)
{
	ensure_init();
	if (vs == NULL || vs->item_index == NULL)
	{
		return;
	}

	const uint32_t sgen = sys_atomic_add_u32(&state.search_generation, 1u) + 1u;
	const uint32_t cgen = df_cancel_begin(&state.count_version);
	df_text_copy(dd_slice_of((uint8_t*)state.last_query, sizeof state.last_query), query);

	ac_req* req = (ac_req*)dd_alloc(df_alloc(), sizeof *req);
	if (req == NULL)
	{
		return;
	}
	memset(req, 0, sizeof *req);
	req->index = vs->item_index;
	req->search_generation = sgen;
	req->cancel_gen = cgen;
	df_text_copy(dd_slice_of((uint8_t*)req->query, sizeof req->query), query);
	(void)df_search_text(&vs->search, dd_slice_of((uint8_t*)req->current_search_text, sizeof req->current_search_text));
	df_text_copy(dd_slice_of((uint8_t*)req->language, sizeof req->language), df_cs(df_setting()->language));

	df_array_init(&req->recents, sizeof(dd_string));
	for (size_t i = 0; i < vs->recent_searches.count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&req->recents);
		if (slot != NULL)
		{
			*slot = vs->recent_searches.items[i];
		}
	}
	df_array_init(&req->known, sizeof(df_string_count));
	(void)df_array_copy(&req->known, &state.known);

	sys_mutex_lock_exclusive(&state.req_lock);
	ac_req* prev_req = state.queued_req;
	state.queued_req = req;
	sys_mutex_unlock_exclusive(&state.req_lock);
	if (prev_req != NULL)
	{
		df_array_free(&prev_req->recents);
		df_array_free(&prev_req->known);
		dd_free(df_alloc(), prev_req, sizeof *prev_req);
	}

	if (df_async_post(DF_QUEUE_AUTO_COMPLETE, ac_worker, df_bytes_empty()) != DD_OK)
	{
		sys_mutex_lock_exclusive(&state.req_lock);
		if (state.queued_req == req)
		{
			state.queued_req = NULL;
		}
		else
		{
			req = NULL;
		}
		sys_mutex_unlock_exclusive(&state.req_lock);
		if (req != NULL)
		{
			df_array_free(&req->recents);
			df_array_free(&req->known);
			dd_free(df_alloc(), req, sizeof *req);
		}
	}
}

uint32_t df_search_auto_complete_answer(ui_reply* reply)
{
	ensure_init();
	if (!state.has_candidates || reply == NULL)
	{
		return UI_DEFAULT;
	}
	const df_match_candidate_view view = {(const df_match_candidate*)state.candidates.p, state.candidates.count};
	(void)df_address_box_fill_completions(view, reply);
	return UI_ANSWERED;
}

dd_string df_search_auto_complete_chosen(uint64_t item, dd_string text, dd_slice_u8 out)
{
	if (state_initialized && item > 0 && item <= state.candidates.count)
	{
		const df_match_candidate* const row = (const df_match_candidate*)df_array_at(&state.candidates,
		                                                                             (size_t)item - 1u);
		if (row->label.len > 0 && dd_string_eq(row->label, text))
		{
			return df_auto_complete_edit_text(row->lead, row->is_folder ? row->folder : row->text, row->is_folder,
			                                  row->raw_edit_text, out);
		}
	}
	return text;
}

typedef struct sync_ac_args
{
	df_index_state* index;
	dd_string query;
	dd_string cur;
	dd_view_string recent;
	const df_array* known;
	dd_string lang;
	size_t max_predictions;
	const uint32_t* search_generation;
	uint32_t sgen;
	const df_cancel* count_version;
	uint32_t cgen;
	df_array* out_candidates;
	dd_arena* out_arena;
} sync_ac_args;

static void sync_ac_worker(void* ctx)
{
	const sync_ac_args* a = (const sync_ac_args*)ctx;
	build_candidates(a->index, a->query, a->cur, a->recent, a->known, a->lang, a->max_predictions, a->search_generation,
	                 a->sgen, a->count_version, a->cgen, a->out_candidates, a->out_arena);
}

uint32_t df_search_auto_complete_deliveries_for_test(void)
{
	return state.deliveries_for_test;
}

void df_search_auto_complete_run_sync(df_view_state* vs, dd_string query, df_array* out_candidates, dd_arena* out_arena)
{
	ensure_init();
	if (vs == NULL || vs->item_index == NULL || out_candidates == NULL || out_arena == NULL)
	{
		return;
	}

	const uint32_t sgen = sys_atomic_add_u32(&state.search_generation, 1u) + 1u;
	const uint32_t cgen = df_cancel_begin(&state.count_version);
	char search_buf[DF_PATH_CAP];
	const dd_string cur = df_search_text(&vs->search, dd_slice_of((uint8_t*)search_buf, sizeof search_buf));

	sync_ac_args args = {
		.index = vs->item_index,
		.query = query,
		.cur = cur,
		.recent = {vs->recent_searches.items, vs->recent_searches.count},
		.known = &state.known,
		.lang = df_cs(df_setting()->language),
		.max_predictions = DF_SEARCH_MAX_PREDICTIONS,
		.search_generation = &state.search_generation,
		.sgen = sgen,
		.count_version = &state.count_version,
		.cgen = cgen,
		.out_candidates = out_candidates,
		.out_arena = out_arena,
	};

	if (df_is_ui_thread())
	{
		sys_thread worker;
		if (sys_thread_start(&worker, sync_ac_worker, &args, NULL) == DD_OK)
		{
			sys_thread_join(&worker);
			return;
		}
	}
	sync_ac_worker(&args);
}

/* ---- Destination folder auto-complete ------------------------------------------------------------------------ */

enum
{
	DF_DEST_MAX_PREDICTIONS = 12
};

/* What a completion shares with its completer: retained by each request, so a worker reads it whatever the UI thread
   has destroyed meanwhile. */
typedef struct df_dest_liveness
{
	df_shared shared;
	uint32_t alive;          /* atomic: cleared as the completer is destroyed */
	uint32_t latest_request; /* atomic: the request whose completion is still wanted */
} df_dest_liveness;

struct df_destination_completer
{
	df_view_state* vs;
	df_array folders; /* df_folder_count */
	df_array places;  /* df_folder_count */
	bool places_loaded;
	dd_string recents[DF_DEST_MAX_PREDICTIONS];
	size_t recents_count;
	df_dest_liveness* liveness; /* never null */
	df_dest_list_children_fn list_children;
	void* list_ctx;
	df_dest_read_places_fn places_reader;
	void* places_ctx;
	void (*on_results)(void* ctx);
	void* on_results_ctx;
};

/* A completion. Its worker reads only the request and its liveness, never the completer, which the UI thread may
   destroy while the worker runs; the completer is read back on the UI thread, while it is alive. */
typedef struct df_dest_req
{
	df_destination_completer* completer;
	df_dest_liveness* liveness;
	uint32_t request_id;
	char query[DF_PATH_CAP];
	size_t query_len;
	df_array* out_candidates;
	df_array folders; /* df_folder_count */
	df_array places;  /* df_folder_count */
	bool places_loaded;
	bool show_hidden;
	df_dest_list_children_fn list_children;
	void* list_ctx;
	df_dest_read_places_fn places_reader;
	void* places_ctx;
	df_array found; /* df_match_candidate */
} df_dest_req;

static void dest_liveness_release(const df_dest_liveness* l)
{
	if (l != NULL)
	{
		df_shared_release(&l->shared);
	}
}

/* Its completer is destroyed, or a later request has replaced it. */
static bool dest_req_stale(const df_dest_req* req)
{
	return sys_atomic_load_u32(&req->liveness->alive) == 0 ||
	       sys_atomic_load_u32(&req->liveness->latest_request) != req->request_id;
}

static void dest_req_free(df_dest_req* req)
{
	if (req == NULL)
	{
		return;
	}
	dest_liveness_release(req->liveness);
	df_array_free(&req->folders);
	df_array_free(&req->places);
	df_array_free(&req->found);
	dd_free(df_alloc(), req, sizeof *req);
}

static void dest_add_folder_count(df_array* list, df_hash* map, dd_string folder, int32_t weight, bool sum_existing)
{
	if (folder.len == 0)
	{
		return;
	}
	const uint64_t h = df_hash_string_nocase(folder);
	uint64_t existing = 0;
	if (df_hash_get(map, h, &existing) && (size_t)existing < list->count)
	{
		df_folder_count* fc = (df_folder_count*)df_array_at(list, (size_t)existing);
		if (df_text_ieq(fc->folder, folder))
		{
			if (sum_existing)
			{
				fc->count += weight;
			}
			return;
		}
	}
	const uint64_t idx = (uint64_t)list->count;
	df_folder_count* dst = (df_folder_count*)df_array_push(list);
	if (dst != NULL)
	{
		dst->folder = df_intern(folder);
		dst->count = weight;
		(void)df_hash_put(map, h, idx);
	}
}

static void dest_enumerate_child_folders(dd_string folder, bool show_hidden, df_array* out_folders)
{
	uint8_t scratch_buf[8192];
	dd_arena scratch;
	dd_arena_init_growable_over(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf), df_alloc(), 16384);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const dd_block* listing = NULL;
	dd_error err = {0};
	if (sys_listing_list(folder, show_hidden, &scratch, &pack, &listing, &err) == DD_OK && listing != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0)
			{
				continue;
			}
			const dd_string name = sys_listing_name(listing, &entries[i]);
			if (name.len == 0)
			{
				continue;
			}
			char child_buf[DF_PATH_CAP];
			const dd_string child = df_path_combine(folder, name, dd_slice_of((uint8_t*)child_buf, sizeof child_buf));
			if (child.len > 0)
			{
				dd_string* slot = (dd_string*)df_array_push(out_folders);
				if (slot != NULL)
				{
					*slot = df_intern(child);
				}
			}
		}
	}
	if (listing != NULL)
	{
		dd_block_free(listing, df_alloc());
	}
	dd_arena_free(&scratch);
}

static void dest_read_places(bool show_hidden, df_array* out_places)
{
	static const sys_known_folder known_list[] = {
		SYS_KNOWN_HOME,           SYS_KNOWN_DESKTOP,        SYS_KNOWN_DOCUMENTS, SYS_KNOWN_DOWNLOADS,
		SYS_KNOWN_PICTURES,       SYS_KNOWN_VIDEO,          SYS_KNOWN_MUSIC,     SYS_KNOWN_ONEDRIVE_PICTURES,
		SYS_KNOWN_ONEDRIVE_VIDEO, SYS_KNOWN_ONEDRIVE_MUSIC,
	};

	df_hash seen;
	df_hash_init(&seen);
	df_array unique_places;
	df_array_init(&unique_places, sizeof(dd_string));

	for (size_t i = 0; i < sizeof known_list / sizeof known_list[0]; ++i)
	{
		uint8_t pbuf[DF_PATH_CAP];
		dd_string place = df_string_empty();
		if (sys_known_folder_path(known_list[i], dd_slice_of(pbuf, sizeof pbuf), &place, NULL) == DD_OK &&
		    place.len > 0)
		{
			const dd_string interned = df_intern(place);
			const size_t before = out_places->count;
			dest_add_folder_count(out_places, &seen, interned, 2 << 8, false);
			if (out_places->count > before)
			{
				dd_string* slot = (dd_string*)df_array_push(&unique_places);
				if (slot != NULL)
				{
					*slot = interned;
				}
			}
		}
	}

	df_array children;
	df_array_init(&children, sizeof(dd_string));
	for (size_t i = 0; i < unique_places.count; ++i)
	{
		const dd_string place = *(const dd_string*)df_array_at(&unique_places, i);
		df_array_clear(&children);
		dest_enumerate_child_folders(place, show_hidden, &children);
		for (size_t j = 0; j < children.count; ++j)
		{
			const dd_string child = *(const dd_string*)df_array_at(&children, j);
			dest_add_folder_count(out_places, &seen, child, 1 << 6, false);
		}
	}

	df_array_free(&children);
	df_array_free(&unique_places);
	df_hash_free(&seen);
}

static bool dest_is_alnum(uint8_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static size_t dest_find_last_slash(dd_string s)
{
	for (size_t i = s.len; i > 0; --i)
	{
		if (s.p[i - 1] == '/' || s.p[i - 1] == '\\')
		{
			return i - 1;
		}
	}
	return SIZE_MAX;
}

static dd_string dest_trim_trailing_sep(dd_string s)
{
	while (s.len > 1 && (s.p[s.len - 1] == '/' || s.p[s.len - 1] == '\\'))
	{
		if (s.len == 3 && s.p[1] == ':')
		{
			break;
		}
		s.len -= 1;
	}
	return s;
}

static int32_t dest_name_rank(dd_string query, dd_string folder)
{
	dd_string typed = txt_str_trim(query);
	if (is_path_str(typed))
	{
		const size_t last_slash = dest_find_last_slash(typed);
		if (last_slash == SIZE_MAX)
		{
			return 0;
		}
		const dd_string typed_in = dest_trim_trailing_sep(dd_string_make(typed.p, last_slash == 0 ? 1 : last_slash));
		const dd_string parent = dest_trim_trailing_sep(sys_path_folder(folder));
		if (!df_text_ieq(parent, typed_in))
		{
			return 0;
		}
		typed = dd_string_make(typed.p + last_slash + 1, typed.len - last_slash - 1);
	}
	if (typed.len == 0)
	{
		return 0;
	}

	const dd_string name = sys_path_file_name(folder);
	if (df_text_ieq(name, typed))
	{
		return 4;
	}

	int32_t rank = 0;
	dd_string parts[16];
	size_t part_count = 0;
	(void)txt_str_split(typed, false, NULL, (dd_slice_string){parts, 16}, &part_count);
	for (size_t i = 0; i < part_count; ++i)
	{
		const dd_string word = txt_str_trim(parts[i]);
		if (word.len == 0)
		{
			continue;
		}
		size_t found = 0;
		if (!txt_ifind(name, word, &found))
		{
			continue;
		}
		const bool starts_word = found == 0 || !dest_is_alnum(name.p[found - 1]);
		const int32_t r = found == 0 ? 3 : (starts_word ? 2 : 1);
		if (r > rank)
		{
			rank = r;
		}
	}
	return rank;
}

static void dest_consider_candidate(df_array* candidates, df_hash* cand_map, dd_view_string query_parts,
                                    dd_string folder, int32_t weight)
{
	df_match_highlights m;
	memset(&m, 0, sizeof m);
	if (!df_find_auto_complete(query_parts, folder, true, &m))
	{
		return;
	}
	const uint64_t h = df_hash_string_nocase(folder);
	uint64_t existing = 0;
	if (df_hash_get(cand_map, h, &existing) && (size_t)existing < candidates->count)
	{
		df_match_candidate* c = (df_match_candidate*)df_array_at(candidates, (size_t)existing);
		if (df_text_ieq(c->folder, folder))
		{
			c->weight += weight;
			return;
		}
	}
	const uint64_t idx = (uint64_t)candidates->count;
	df_match_candidate* dst = (df_match_candidate*)df_array_push(candidates);
	if (dst != NULL)
	{
		memset(dst, 0, sizeof *dst);
		dst->is_folder = true;
		dst->raw_edit_text = true;
		dst->folder = folder;
		dst->text = folder;
		dst->highlights = m;
		dst->weight = weight;
		dst->icon = DF_ICON_FOLDER;
		(void)df_hash_put(cand_map, h, idx);
	}
}

static bool dest_candidate_before(const df_match_candidate* l, const df_match_candidate* r)
{
	if (l->weight != r->weight)
	{
		return l->weight > r->weight;
	}
	if (l->folder.len != r->folder.len)
	{
		return l->folder.len < r->folder.len;
	}
	return txt_icmp(l->folder, r->folder) < 0;
}

static void dest_req_release(void* block)
{
	dest_req_free((df_dest_req*)block);
}

static void dest_ui_deliver(void* block)
{
	df_dest_req* req = (df_dest_req*)block;

	if (sys_atomic_load_u32(&req->liveness->alive) != 0)
	{
		df_destination_completer* c = req->completer;
		if (!c->places_loaded && req->places_loaded)
		{
			df_array_free(&c->places);
			c->places = req->places;
			memset(&req->places, 0, sizeof req->places);
			c->places_loaded = true;
		}
		if (sys_atomic_load_u32(&req->liveness->latest_request) == req->request_id && req->out_candidates != NULL)
		{
			df_array_clear(req->out_candidates);
			if (req->found.count > 0)
			{
				(void)df_array_append(req->out_candidates, df_array_bytes(&req->found));
			}
			/* Last: the listener may search again, or destroy the completer, which nothing here reads after it. */
			if (c->on_results != NULL)
			{
				c->on_results(c->on_results_ctx);
			}
		}
	}

	dest_req_release(req);
}

static void dest_worker(void* block)
{
	df_dest_req* req = (df_dest_req*)block;

	if (dest_req_stale(req))
	{
		dest_req_release(req);
		return;
	}

	if (!req->places_loaded)
	{
		if (req->places_reader != NULL)
		{
			req->places_reader(req->places_ctx, req->show_hidden, &req->places);
		}
		else
		{
			dest_read_places(req->show_hidden, &req->places);
		}
		req->places_loaded = true;
	}

	const dd_string query = dd_string_make((const uint8_t*)req->query, req->query_len);
	dd_string qp_buf[16];
	size_t qp_count = 0;
	(void)txt_str_split(query, true, NULL, (dd_slice_string){qp_buf, 16}, &qp_count);
	const dd_view_string query_parts = {qp_buf, qp_count};

	df_hash cand_map;
	df_hash_init(&cand_map);
	df_hash folder_map;
	df_hash_init(&folder_map);

	for (size_t i = 0; i < req->folders.count; ++i)
	{
		const df_folder_count* fc = (const df_folder_count*)df_array_at(&req->folders, i);
		(void)df_hash_put(&folder_map, df_hash_string_nocase(fc->folder), (uint64_t)i);
		dest_consider_candidate(&req->found, &cand_map, query_parts, fc->folder, fc->count);
	}
	for (size_t i = 0; i < req->places.count; ++i)
	{
		const df_folder_count* fc = (const df_folder_count*)df_array_at(&req->places, i);
		dest_consider_candidate(&req->found, &cand_map, query_parts, fc->folder, fc->count);
	}

	if (dest_req_stale(req))
	{
		df_hash_free(&folder_map);
		df_hash_free(&cand_map);
		dest_req_release(req);
		return;
	}

	if (is_path_str(query))
	{
		dd_string listed[2];
		size_t listed_count = 0;
		const dd_string trimmed_q = dest_trim_trailing_sep(query);
		listed[listed_count++] = trimmed_q;

		const dd_string parent = dest_trim_trailing_sep(sys_path_folder(trimmed_q));
		const bool ends_sep = query.len > 0 && (query.p[query.len - 1] == '/' || query.p[query.len - 1] == '\\');
		if (parent.len > 0 && !df_text_ieq(parent, trimmed_q) && !ends_sep)
		{
			listed[listed_count++] = parent;
		}

		df_array children;
		df_array_init(&children, sizeof(dd_string));
		for (size_t li = 0; li < listed_count && !dest_req_stale(req); ++li)
		{
			df_array_clear(&children);
			if (req->list_children != NULL)
			{
				req->list_children(req->list_ctx, listed[li], &children);
			}
			else
			{
				dest_enumerate_child_folders(listed[li], req->show_hidden, &children);
			}
			for (size_t ci = 0; ci < children.count; ++ci)
			{
				const dd_string child = *(const dd_string*)df_array_at(&children, ci);
				const uint64_t h = df_hash_string_nocase(child);
				int32_t known_weight = 0;
				if (!df_hash_get(&cand_map, h, NULL))
				{
					uint64_t kidx = 0;
					if (df_hash_get(&folder_map, h, &kidx) && (size_t)kidx < req->folders.count)
					{
						const df_folder_count* kfc = (const df_folder_count*)df_array_at(&req->folders, (size_t)kidx);
						if (df_text_ieq(kfc->folder, child))
						{
							known_weight = kfc->count;
						}
					}
				}
				dest_consider_candidate(&req->found, &cand_map, query_parts, child, 10 + known_weight);
			}
		}
		df_array_free(&children);
	}

	df_hash_free(&folder_map);
	df_hash_free(&cand_map);

	const int32_t most_weight = (1 << 24) - 1;
	for (size_t i = 0; i < req->found.count; ++i)
	{
		df_match_candidate* c = (df_match_candidate*)df_array_at(&req->found, i);
		const int32_t w = c->weight < most_weight ? c->weight : most_weight;
		c->weight = dest_name_rank(query, c->folder) * (most_weight + 1) + w;
	}

	if (req->found.count > 1)
	{
		df_match_candidate* arr = (df_match_candidate*)req->found.p;
		for (size_t i = 1; i < req->found.count; ++i)
		{
			const df_match_candidate key = arr[i];
			size_t j = i;
			while (j > 0 && dest_candidate_before(&key, &arr[j - 1]))
			{
				arr[j] = arr[j - 1];
				j -= 1;
			}
			arr[j] = key;
		}
	}
	if (req->found.count > DF_DEST_MAX_PREDICTIONS)
	{
		req->found.count = DF_DEST_MAX_PREDICTIONS;
	}

	/* Refused, the request is released: no candidates are filled in. */
	(void)df_ui_post_owned(dest_ui_deliver, req, dest_req_release);
}

static df_destination_completer* dest_completer_make(df_view_state* vs, const df_array* folders,
                                                     df_dest_list_children_fn list_children, void* list_ctx)
{
	df_destination_completer* c = (df_destination_completer*)dd_alloc(df_alloc(), sizeof *c);
	if (c == NULL)
	{
		return NULL;
	}
	memset(c, 0, sizeof *c);
	c->liveness = (df_dest_liveness*)df_shared_alloc(sizeof *c->liveness, DF_SHARED_DEST_LIVENESS, NULL);
	if (c->liveness == NULL)
	{
		dd_free(df_alloc(), c, sizeof *c);
		return NULL;
	}
	c->liveness->alive = 1u;
	c->vs = vs;
	c->list_children = list_children;
	c->list_ctx = list_ctx;
	df_array_init(&c->folders, sizeof(df_folder_count));
	df_array_init(&c->places, sizeof(df_folder_count));

	if (folders != NULL && folders->count > 0)
	{
		(void)df_array_copy(&c->folders, folders);
	}

	if (vs != NULL)
	{
		const size_t n = vs->recent_folders.count;
		for (size_t i = 0; i < n && c->recents_count < DF_DEST_MAX_PREDICTIONS; ++i)
		{
			const dd_string r = vs->recent_folders.items[n - 1u - i];
			if (r.len > 0)
			{
				c->recents[c->recents_count++] = df_intern(r);
			}
		}
	}
	return c;
}

df_destination_completer* df_make_destination_folder_auto_complete_for_test(df_view_state* vs, const df_array* folders,
                                                                            df_dest_list_children_fn list_children,
                                                                            void* list_ctx)
{
	return dest_completer_make(vs, folders, list_children, list_ctx);
}

df_destination_completer* df_destination_completer_create(df_view_state* vs)
{
	df_array folders;
	df_array_init(&folders, sizeof(df_folder_count));
	if (vs != NULL)
	{
		(void)df_view_state_known_folders(vs, &folders);
	}
	df_destination_completer* c = dest_completer_make(vs, &folders, NULL, NULL);
	df_array_free(&folders);
	return c;
}

void df_destination_completer_set_on_results(df_destination_completer* completer, void (*fn)(void* ctx), void* ctx)
{
	if (completer != NULL)
	{
		completer->on_results = fn;
		completer->on_results_ctx = ctx;
	}
}

void df_destination_completer_set_places_reader_for_test(df_destination_completer* completer, df_dest_read_places_fn fn,
                                                         void* ctx)
{
	if (completer != NULL)
	{
		completer->places_reader = fn;
		completer->places_ctx = ctx;
	}
}

bool df_destination_completer_search(df_destination_completer* completer, dd_string query, df_array* out_candidates,
                                     void* unused)
{
	(void)unused;
	if (completer == NULL)
	{
		return false;
	}

	const uint32_t req_id = sys_atomic_add_u32(&completer->liveness->latest_request, 1u) + 1u;

	if (query.len == 0)
	{
		if (out_candidates != NULL)
		{
			df_array_clear(out_candidates);
			for (size_t i = 0; i < completer->recents_count; ++i)
			{
				df_match_candidate* dst = (df_match_candidate*)df_array_push(out_candidates);
				if (dst != NULL)
				{
					memset(dst, 0, sizeof *dst);
					dst->is_folder = true;
					dst->raw_edit_text = true;
					dst->folder = completer->recents[i];
					dst->text = completer->recents[i];
					dst->weight = 1;
					dst->icon = DF_ICON_FOLDER;
				}
			}
		}
		return false;
	}

	df_dest_req* req = (df_dest_req*)dd_alloc(df_alloc(), sizeof *req);
	if (req == NULL)
	{
		return false;
	}
	memset(req, 0, sizeof *req);
	req->completer = completer;
	df_shared_retain(&completer->liveness->shared);
	req->liveness = completer->liveness;
	req->list_children = completer->list_children;
	req->list_ctx = completer->list_ctx;
	req->places_reader = completer->places_reader;
	req->places_ctx = completer->places_ctx;
	req->request_id = req_id;
	const size_t qlen = query.len < sizeof req->query - 1u ? query.len : sizeof req->query - 1u;
	if (qlen > 0)
	{
		memcpy(req->query, query.p, qlen);
	}
	req->query[qlen] = '\0';
	req->query_len = qlen;
	req->out_candidates = out_candidates;
	df_array_init(&req->folders, sizeof(df_folder_count));
	df_array_init(&req->places, sizeof(df_folder_count));
	df_array_init(&req->found, sizeof(df_match_candidate));
	(void)df_array_copy(&req->folders, &completer->folders);
	req->places_loaded = completer->places_loaded;
	if (req->places_loaded)
	{
		(void)df_array_copy(&req->places, &completer->places);
	}
	req->show_hidden = df_setting()->show_hidden;

	/* Refused, the request is released: no candidates are filled in. */
	return df_async_post_owned(DF_QUEUE_WORK, dest_worker, req, dest_req_release) == DD_OK;
}

void df_destination_completer_destroy(df_destination_completer* completer)
{
	if (completer == NULL)
	{
		return;
	}
	sys_atomic_store_u32(&completer->liveness->alive, 0u);
	dest_liveness_release(completer->liveness);
	completer->liveness = NULL;
	df_array_free(&completer->folders);
	df_array_free(&completer->places);
	dd_free(df_alloc(), completer, sizeof *completer);
}
