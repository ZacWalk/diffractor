// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application view state management. Coordinates display state, media playback,
// selection handling, navigation history, and view mode transitions.

#include "model.h"
#include "model_internal.h"

#include "app.h"
#include "app_command_line.h"
#include "app_command_status.h"
#include "app_perf.h"
#include "app_util.h"
#include "av_format.h"
#include "av_player.h"
#include "av_sid.h"
#include "av_tracker.h"
#include "av_visualizer.h"
#include "files.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "libdesktop/ui/types.h"
#include "lib64/roms.h"
#include "metadata.h"
#include "model_bulk_change.h"
#include "model_display.h"
#include "model_document.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_items.h"
#include "view_items.h"
#include "view_list.h"

#include <math.h>
#include <stdio.h>

/* A hovered thumbnail tells the user what the video contains, not where they are in it, so a frame
   anywhere within this fraction of the duration answers the hover. The scrubber has no such slack:
   it promises the frame playback will jump to. */
static const double DF_HOVER_THUMBNAIL_TOLERANCE = 0.02;

/* ---- Grading vocabulary -------------------------------------------------------------------------------------- */

const df_rate_label_def df_rate_label_defs[DF_RATE_LABEL_DEF_COUNT] = {
	{DD_STR(""), UINT32_C(0xFF2B1CE0), DF_ICON_CANCEL},
	{DD_STR("select"), UINT32_C(0xFF6064FD), DF_ICON_FLAG},
	{DD_STR("second"), UINT32_C(0xFF51CCF2), DF_ICON_BULLET},
	{DD_STR("approved"), UINT32_C(0xFF58C96F), DF_ICON_CHECK},
	{DD_STR("review"), UINT32_C(0xFFF2B752), DF_ICON_QUESTION},
	{DD_STR("to do"), UINT32_C(0xFFE08CD0), DF_ICON_TIME},
};

const df_rate_label_def* df_find_rate_label_def(dd_string label)
{
	if (label.len == 0)
	{
		return NULL;
	}
	for (size_t i = 0; i < DF_RATE_LABEL_DEF_COUNT; ++i)
	{
		if (df_rate_label_defs[i].key.len > 0 && df_text_ieq(df_rate_label_defs[i].key, label))
		{
			return &df_rate_label_defs[i];
		}
	}
	return NULL;
}

bool df_av_can_use_hw(void)
{
	const df_settings* s = df_setting();
	return s->use_d3d11va && !df_command_line_get()->no_gpu && s->use_gpu &&
	       !sys_guard_suppressed(SYS_GUARD_GPU_RENDER);
}

/* ---- Work progress reports ----------------------------------------------------------------------------------- */

void df_work_progress_reports_init(df_work_progress_reports* self)
{
	LD_CHECK(df_is_ui_thread());
	memset(self, 0, sizeof *self);
}

void df_work_progress_reports_update(df_work_progress_reports* self, const void* source, int64_t done, int64_t total)
{
	LD_CHECK(df_is_ui_thread());
	df_work_progress_reports_finish(self, source);
	if (self->count < DF_MAX_WORK_PROGRESS_REPORTS)
	{
		self->items[self->count].source = source;
		self->items[self->count].done = done;
		self->items[self->count].total = total;
		++self->count;
	}
	else
	{
		memmove(&self->items[0], &self->items[1], (DF_MAX_WORK_PROGRESS_REPORTS - 1) * sizeof self->items[0]);
		self->items[DF_MAX_WORK_PROGRESS_REPORTS - 1].source = source;
		self->items[DF_MAX_WORK_PROGRESS_REPORTS - 1].done = done;
		self->items[DF_MAX_WORK_PROGRESS_REPORTS - 1].total = total;
	}
}

bool df_work_progress_reports_finish(df_work_progress_reports* self, const void* source)
{
	LD_CHECK(df_is_ui_thread());
	bool removed = false;
	size_t write = 0;
	for (size_t i = 0; i < self->count; ++i)
	{
		if (self->items[i].source == source)
		{
			removed = true;
		}
		else
		{
			self->items[write++] = self->items[i];
		}
	}
	self->count = write;
	return removed;
}

bool df_work_progress_reports_latest(const df_work_progress_reports* self, df_work_progress_report* out)
{
	if (self->count == 0)
	{
		return false;
	}
	*out = self->items[self->count - 1];
	return true;
}

/* ---- Recent state -------------------------------------------------------------------------------------------- */

void df_recent_state_init(df_recent_state* self)
{
	memset(self, 0, sizeof *self);
}

void df_recent_state_add(df_recent_state* self, dd_string v)
{
	for (size_t i = 0; i < self->count; ++i)
	{
		if (df_text_ieq(self->items[i], v))
		{
			if (i + 1 < self->count)
			{
				memmove(&self->items[i], &self->items[i + 1], (self->count - i - 1) * sizeof self->items[0]);
			}
			--self->count;
			break;
		}
	}

	if (self->count >= DF_RECENT_MAX_SIZE)
	{
		memmove(&self->items[0], &self->items[1], (DF_RECENT_MAX_SIZE - 1) * sizeof self->items[0]);
		self->count = DF_RECENT_MAX_SIZE - 1;
	}

	self->items[self->count++] = df_intern(v);
}

bool df_recent_state_is_damaged_entry(dd_string entry)
{
	size_t first_text = 0;
	while (first_text < entry.len && (entry.p[first_text] == '"' || entry.p[first_text] == '\''))
	{
		++first_text;
	}
	if (first_text >= entry.len)
	{
		return false;
	}
	const dd_string sub = dd_string_make(entry.p + first_text, entry.len - first_text);
	if (!df_is_path(sub))
	{
		return false;
	}
	size_t at = 0;
	return txt_ifind(entry, df_cs("\"'"), &at) || txt_ifind(entry, df_cs("'\""), &at);
}

void df_recent_state_read(df_recent_state* self, dd_string section, dd_string key, const sys_settings* properties)
{
	if (properties == NULL)
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_view_string list = {NULL, 0};
	if (sys_settings_get_list(properties, section, key, &scratch, &list) == DD_OK)
	{
		for (size_t i = 0; i < list.len && self->count < DF_RECENT_MAX_SIZE; ++i)
		{
			if (!df_recent_state_is_damaged_entry(list.p[i]))
			{
				self->items[self->count++] = df_intern(list.p[i]);
			}
		}
	}
	else
	{
		char text_buf[4096];
		dd_string raw = df_string_empty();
		if (sys_settings_get_text(properties, section, key, dd_slice_of(text_buf, sizeof text_buf), &raw, NULL) ==
		        DD_OK &&
		    raw.len > 0)
		{
			size_t pos = 0;
			while (pos < raw.len && self->count < DF_RECENT_MAX_SIZE)
			{
				while (pos < raw.len && (raw.p[pos] == ' ' || raw.p[pos] == '\t'))
				{
					++pos;
				}
				if (pos >= raw.len)
				{
					break;
				}
				dd_string item = df_string_empty();
				if (raw.p[pos] == '"')
				{
					++pos;
					const size_t start = pos;
					while (pos < raw.len && raw.p[pos] != '"')
					{
						++pos;
					}
					item = dd_string_make(raw.p + start, pos - start);
					if (pos < raw.len && raw.p[pos] == '"')
					{
						++pos;
					}
				}
				else
				{
					const size_t start = pos;
					while (pos < raw.len && raw.p[pos] != ' ' && raw.p[pos] != '\t')
					{
						++pos;
					}
					item = dd_string_make(raw.p + start, pos - start);
				}
				if (item.len > 0 && !df_recent_state_is_damaged_entry(item))
				{
					self->items[self->count++] = df_intern(item);
				}
			}
		}
	}
	dd_arena_free(&scratch);
}

void df_recent_state_write(const df_recent_state* self, dd_string section, dd_string key, sys_settings* properties)
{
	if (properties == NULL)
	{
		return;
	}
	dd_view_string list = {self->items, self->count};
	(void)sys_settings_set_list(properties, section, key, list);
}

dd_status df_recent_state_count_strings(const df_recent_state* self, df_array* results, int32_t weight,
                                        dd_string prefix)
{
	for (size_t i = 0; i < self->count; ++i)
	{
		dd_string key_text = self->items[i];
		if (prefix.len > 0)
		{
			char buf[DF_LINE_CAP];
			dd_slice_u8 slice = dd_slice_of(buf, sizeof buf);
			df_text_copy(slice, prefix);
			key_text = df_intern(df_text_append(slice, self->items[i]));
		}
		bool found = false;
		for (size_t j = 0; j < results->count; ++j)
		{
			df_string_count* sc = (df_string_count*)df_array_at(results, j);
			if (df_text_ieq(sc->text, key_text))
			{
				sc->count += weight;
				found = true;
				break;
			}
		}
		if (!found)
		{
			df_string_count* sc = (df_string_count*)df_array_push(results);
			if (sc == NULL)
			{
				return DD_NO_MEMORY;
			}
			sc->text = key_text;
			sc->count = weight;
		}
	}
	return DD_OK;
}

/* ---- History state ------------------------------------------------------------------------------------------- */

static void history_entry_init(df_history_entry* e)
{
	memset(e, 0, sizeof *e);
	df_search_init(&e->search);
	df_array_init(&e->selected, sizeof(dd_string));
	e->view = DF_VIEW_TYPE_ITEMS;
}

static void history_entry_free(df_history_entry* e)
{
	df_array_free(&e->selected);
	e->around_count = 0;
}

static void history_entry_set_paths(df_array* dst, dd_view_string src)
{
	df_array_clear(dst);
	for (size_t i = 0; i < src.len; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(dst);
		if (slot == NULL)
		{
			break;
		}
		*slot = df_intern(src.p[i]);
	}
}

static void history_entry_set_around(df_history_entry* e, dd_view_string around)
{
	const size_t n = df_min_size(around.len, (size_t)DF_HISTORY_AROUND_MAX);
	for (size_t i = 0; i < n; ++i)
	{
		e->around[i] = df_intern(around.p[i]);
	}
	e->around_count = n;
}

static void history_state_push(df_history_state* self, const df_search* search, df_view_type view,
                               dd_view_string selected, dd_view_string around)
{
	const bool is_view = view != DF_VIEW_TYPE_ITEMS;
	if (self->pos != -1 && (size_t)self->pos < self->count)
	{
		df_history_entry* current = &self->entries[self->pos];
		if (current->view == view && (is_view || df_search_eq(&current->search, search)))
		{
			return;
		}
		if (!df_history_entry_is_view(current))
		{
			history_entry_set_paths(&current->selected, selected);
			history_entry_set_around(current, around);
		}
		for (size_t i = (size_t)self->pos + 1; i < self->count; ++i)
		{
			history_entry_free(&self->entries[i]);
		}
		self->count = (size_t)self->pos + 1;
	}

	if (self->count >= DF_HISTORY_MAX_SIZE)
	{
		history_entry_free(&self->entries[0]);
		memmove(&self->entries[0], &self->entries[1], (DF_HISTORY_MAX_SIZE - 1) * sizeof self->entries[0]);
		self->count = DF_HISTORY_MAX_SIZE - 1;
	}

	df_history_entry* entry = &self->entries[self->count];
	history_entry_init(entry);
	if (search != NULL)
	{
		entry->search = *search;
	}
	entry->view = view;
	++self->count;
	self->pos = (ptrdiff_t)self->count - 1;
}

void df_history_state_init(df_history_state* self)
{
	memset(self, 0, sizeof *self);
	self->pos = -1;
}

void df_history_state_free(df_history_state* self)
{
	for (size_t i = 0; i < self->count; ++i)
	{
		history_entry_free(&self->entries[i]);
	}
	self->count = 0;
	self->pos = -1;
}

const df_history_entry* df_history_state_back_entry(const df_history_state* self)
{
	LD_CHECK(self->pos > 0 && (size_t)self->pos < self->count);
	return &self->entries[self->pos - 1];
}

const df_history_entry* df_history_state_forward_entry(const df_history_state* self)
{
	LD_CHECK(self->pos >= 0 && (size_t)(self->pos + 1) < self->count);
	return &self->entries[self->pos + 1];
}

bool df_history_state_move_pos(df_history_state* self, int32_t n, dd_view_string selected, df_history_entry* out)
{
	const ptrdiff_t i = self->pos + (ptrdiff_t)n;
	if (i < 0 || (size_t)i >= self->count)
	{
		return false;
	}
	if (self->pos >= 0 && (size_t)self->pos < self->count)
	{
		history_entry_set_paths(&self->entries[self->pos].selected, selected);
	}
	self->pos = i;
	if (out != NULL)
	{
		out->search = self->entries[i].search;
		out->view = self->entries[i].view;
		if (out->selected.stride == 0)
		{
			df_array_init(&out->selected, sizeof(dd_string));
		}
		(void)df_array_copy(&out->selected, &self->entries[i].selected);
		memcpy(out->around, self->entries[i].around, sizeof out->around);
		out->around_count = self->entries[i].around_count;
	}
	return true;
}

bool df_history_state_entry_at(const df_history_state* self, int32_t n, const df_history_entry** out)
{
	const ptrdiff_t i = self->pos + (ptrdiff_t)n;
	if (i < 0 || (size_t)i >= self->count)
	{
		return false;
	}
	*out = &self->entries[i];
	return true;
}

void df_history_state_commit_pos(df_history_state* self, int32_t n, dd_view_string selected, dd_view_string around)
{
	const ptrdiff_t i = self->pos + (ptrdiff_t)n;
	LD_CHECK(i >= 0 && (size_t)i < self->count);
	if (self->pos >= 0 && (size_t)self->pos < self->count)
	{
		history_entry_set_paths(&self->entries[self->pos].selected, selected);
		history_entry_set_around(&self->entries[self->pos], around);
	}
	self->pos = i;
}

void df_history_state_replace_current_search(df_history_state* self, const df_search* expected,
                                             const df_search* replacement)
{
	if (self->pos >= 0 && (size_t)self->pos < self->count && !df_history_entry_is_view(&self->entries[self->pos]) &&
	    df_search_eq(&self->entries[self->pos].search, expected))
	{
		self->entries[self->pos].search = *replacement;
	}
}

void df_history_state_add(df_history_state* self, const df_search* link, dd_view_string selected, dd_view_string around)
{
	history_state_push(self, link, DF_VIEW_TYPE_ITEMS, selected, around);
}

void df_history_state_add_view(df_history_state* self, df_view_type v, dd_view_string selected, const df_search* scope,
                               dd_view_string around)
{
	history_state_push(self, scope, v, selected, around);
}

df_view_type df_history_state_current_view(const df_history_state* self)
{
	if (self->pos >= 0 && (size_t)self->pos < self->count)
	{
		return self->entries[self->pos].view;
	}
	return DF_VIEW_TYPE_ITEMS;
}

void df_history_state_return_to_items(df_history_state* self, const df_search* search, dd_view_string selected,
                                      dd_view_string around)
{
	if (df_history_state_current_view(self) == DF_VIEW_TYPE_ITEMS)
	{
		return;
	}
	static const int32_t steps[2] = {1, -1};
	for (size_t s = 0; s < 2; ++s)
	{
		const ptrdiff_t i = self->pos + (ptrdiff_t)steps[s];
		if (i >= 0 && (size_t)i < self->count && !df_history_entry_is_view(&self->entries[i]) &&
		    df_search_eq(&self->entries[i].search, search))
		{
			self->pos = i;
			return;
		}
	}
	df_history_state_add(self, search, selected, around);
}

dd_status df_history_state_count_strings(const df_history_state* self, df_array* results, int32_t weight)
{
	for (size_t h = 0; h < self->count; ++h)
	{
		const df_history_entry* entry = &self->entries[h];
		for (size_t s = 0; s < entry->search.selector_count; ++s)
		{
			char buf[DF_PATH_CAP];
			const dd_string sel_str = df_item_selector_str(&entry->search.selectors[s], dd_slice_of(buf, sizeof buf));
			const dd_string strs[2] = {df_intern(sel_str), entry->search.selectors[s].folder};
			for (size_t k = 0; k < 2; ++k)
			{
				bool found = false;
				for (size_t j = 0; j < results->count; ++j)
				{
					df_string_count* sc = (df_string_count*)df_array_at(results, j);
					if (df_text_ieq(sc->text, strs[k]))
					{
						sc->count += weight;
						found = true;
						break;
					}
				}
				if (!found)
				{
					df_string_count* sc = (df_string_count*)df_array_push(results);
					if (sc == NULL)
					{
						return DD_NO_MEMORY;
					}
					sc->text = strs[k];
					sc->count = weight;
				}
			}
		}
		for (size_t t = 0; t < entry->search.term_count; ++t)
		{
			char buf[DF_LINE_CAP];
			const dd_string term_str = df_intern(df_format_term(&entry->search.terms[t], dd_slice_of(buf, sizeof buf)));
			bool found = false;
			for (size_t j = 0; j < results->count; ++j)
			{
				df_string_count* sc = (df_string_count*)df_array_at(results, j);
				if (df_text_ieq(sc->text, term_str))
				{
					sc->count += weight;
					found = true;
					break;
				}
			}
			if (!found)
			{
				df_string_count* sc = (df_string_count*)df_array_push(results);
				if (sc == NULL)
				{
					return DD_NO_MEMORY;
				}
				sc->text = term_str;
				sc->count = weight;
			}
		}
	}
	return DD_OK;
}

/* ---- Retained texture eviction ------------------------------------------------------------------------------- */

dd_status df_retained_texture_eviction_indexes(df_retained_texture_budget_entry_view entries, size_t budget,
                                               df_array* out_indexes)
{
	size_t decoded = 0;
	for (size_t i = 0; i < entries.len; ++i)
	{
		if (!entries.p[i].displayed)
		{
			decoded += entries.p[i].decoded_bytes;
		}
	}

	while (decoded > budget)
	{
		bool found = false;
		for (size_t i = entries.len; i > 0; --i)
		{
			const size_t index = i - 1;
			const df_retained_texture_budget_entry* entry = &entries.p[index];
			if (entry->displayed)
			{
				continue;
			}
			bool already = false;
			for (size_t j = 0; j < out_indexes->count; ++j)
			{
				if (*(const size_t*)df_array_at(out_indexes, j) == index)
				{
					already = true;
					break;
				}
			}
			if (already)
			{
				continue;
			}
			decoded = entry->decoded_bytes < decoded ? decoded - entry->decoded_bytes : 0;
			size_t* slot = (size_t*)df_array_push(out_indexes);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = index;
			found = true;
			break;
		}
		if (!found)
		{
			break;
		}
	}
	return DD_OK;
}

/* ---- Common display state ------------------------------------------------------------------------------------ */

void df_common_display_state_init(df_common_display_state* self)
{
	memset(self, 0, sizeof *self);
	df_zoom_view_state_init(&self->zoom);
	df_zoom_view_state_init(&self->other_zoom);
	df_panorama_view_init(&self->panorama.view);
}

void df_common_display_state_free(df_common_display_state* self)
{
	df_common_display_state_clear_retained_textures(self);
}

void df_common_display_state_retain_texture(df_common_display_state* self, dd_string path, df_texture_state* texture)
{
	if (texture == NULL)
	{
		return;
	}
	for (size_t i = 0; i < self->recent_texture_count; ++i)
	{
		if (df_text_ieq(self->recent_textures[i].path, path))
		{
			df_texture_state_release(self->recent_textures[i].texture);
			if (i + 1 < self->recent_texture_count)
			{
				memmove(&self->recent_textures[i], &self->recent_textures[i + 1],
				        (self->recent_texture_count - i - 1) * sizeof self->recent_textures[0]);
			}
			--self->recent_texture_count;
			break;
		}
	}
	if (self->recent_texture_count >= DF_MAX_RECENT_TEXTURES)
	{
		df_texture_state_release(self->recent_textures[DF_MAX_RECENT_TEXTURES - 1].texture);
		self->recent_texture_count = DF_MAX_RECENT_TEXTURES - 1;
	}
	if (self->recent_texture_count > 0)
	{
		memmove(&self->recent_textures[1], &self->recent_textures[0],
		        self->recent_texture_count * sizeof self->recent_textures[0]);
	}
	df_texture_state_retain(texture);
	self->recent_textures[0].path = df_intern(path);
	self->recent_textures[0].texture = texture;
	++self->recent_texture_count;
}

void df_common_display_state_release_undisplayed(df_common_display_state* self, df_texture_state* displayed1,
                                                 df_texture_state* displayed2, draw_textures* textures)
{
	df_retained_texture_budget_entry entries[DF_MAX_RECENT_TEXTURES];
	for (size_t i = 0; i < self->recent_texture_count; ++i)
	{
		df_texture_state* tex = self->recent_textures[i].texture;
		const bool displayed = tex == displayed1 || tex == displayed2;
		if (!displayed)
		{
			df_texture_state_release_decoded_surfaces(tex, textures);
		}
		entries[i].displayed = displayed;
		entries[i].decoded_bytes = displayed ? 0 : df_texture_state_retained_decoded_bytes(tex);
	}

	df_array evict;
	df_array_init(&evict, sizeof(size_t));
	const df_retained_texture_budget_entry_view view = {entries, self->recent_texture_count};
	const size_t budget = (size_t)DF_MAX_TEXTURE_BYTES;
	(void)df_retained_texture_eviction_indexes(view, budget, &evict);

	for (size_t i = 0; i < evict.count; ++i)
	{
		const size_t idx = *(const size_t*)df_array_at(&evict, i);
		if (idx < self->recent_texture_count)
		{
			df_texture_state_release(self->recent_textures[idx].texture);
			self->recent_textures[idx].texture = NULL;
		}
	}
	df_array_free(&evict);

	size_t write = 0;
	for (size_t i = 0; i < self->recent_texture_count; ++i)
	{
		if (self->recent_textures[i].texture != NULL)
		{
			self->recent_textures[write++] = self->recent_textures[i];
		}
	}
	self->recent_texture_count = write;
}

void df_common_display_state_clear_retained_textures(df_common_display_state* self)
{
	for (size_t i = 0; i < self->recent_texture_count; ++i)
	{
		df_texture_state_release(self->recent_textures[i].texture);
		self->recent_textures[i].texture = NULL;
	}
	self->recent_texture_count = 0;
}

/* ---- Filter -------------------------------------------------------------------------------------------------- */

void df_filter_init(df_filter* self)
{
	memset(self, 0, sizeof *self);
}

bool df_filter_match_group(const df_filter* self, df_file_group_ref group)
{
	if (self->group_count == 0)
	{
		return true;
	}
	return df_filter_has_group(self, group);
}

bool df_filter_has_group(const df_filter* self, df_file_group_ref group)
{
	for (size_t i = 0; i < self->group_count; ++i)
	{
		if (self->groups[i] == group)
		{
			return true;
		}
	}
	return false;
}

void df_filter_add_group(df_filter* self, df_file_group_ref group)
{
	if (group != NULL && !df_filter_has_group(self, group) && self->group_count < DF_FILTER_MAX_GROUPS)
	{
		self->groups[self->group_count++] = group;
	}
}

bool df_filter_match_text(const df_filter* self, dd_string text)
{
	const dd_string pattern = df_text_of(dd_view_of((const uint8_t*)self->text, sizeof self->text));
	if (pattern.len == 0)
	{
		return true;
	}
	if (pattern.len == 1 && pattern.p[0] != '*' && pattern.p[0] != '?')
	{
		return text.len >= pattern.len && df_text_ieq(dd_string_make(text.p, pattern.len), pattern);
	}
	return txt_wildcard_icmp(text, pattern);
}

bool df_filter_match(const df_filter* self, const df_item* item)
{
	return df_filter_match_text(self, item->name) && df_filter_match_group(self, item->ft->group);
}

void df_filter_toggle(df_filter* self, df_file_group_ref g)
{
	for (size_t i = 0; i < self->group_count; ++i)
	{
		if (self->groups[i] == g)
		{
			if (i + 1 < self->group_count)
			{
				memmove(&self->groups[i], &self->groups[i + 1], (self->group_count - i - 1) * sizeof self->groups[0]);
			}
			--self->group_count;
			return;
		}
	}
	df_filter_add_group(self, g);
}

void df_filter_clear(df_filter* self)
{
	self->group_count = 0;
	self->text[0] = '\0';
	self->input_text[0] = '\0';
}

void df_filter_wildcard(df_filter* self, dd_string text)
{
	df_text_copy(dd_slice_of(self->input_text, sizeof self->input_text), text);
	if (text.len > 1)
	{
		dd_slice_u8 s = dd_slice_of(self->text, sizeof self->text);
		df_text_copy(s, df_cs("*"));
		df_text_append(s, text);
		df_text_append(s, df_cs("*"));
	}
	else
	{
		df_text_copy(dd_slice_of(self->text, sizeof self->text), text);
	}
}

dd_string df_filter_text(const df_filter* self)
{
	return df_text_of(dd_view_of((const uint8_t*)self->input_text, sizeof self->input_text));
}

bool df_filter_is_empty(const df_filter* self)
{
	return self->text[0] == '\0' && self->group_count == 0;
}

dd_string df_media_filter_to_string(const df_filter* filter, dd_slice_u8 out)
{
	if (out.len > 0)
	{
		out.p[0] = '\0';
	}
	dd_string result = df_string_empty();
	for (size_t i = 0; i < filter->group_count; ++i)
	{
		if (i > 0)
		{
			result = df_text_append(out, df_cs(","));
		}
		result = df_text_append(out, filter->groups[i]->name);
	}
	return result;
}

df_filter df_media_filter_from_string(dd_string text)
{
	df_filter result;
	df_filter_init(&result);
	size_t start = 0;
	for (size_t i = 0; i <= text.len; ++i)
	{
		if (i == text.len || text.p[i] == ',')
		{
			if (i > start)
			{
				const dd_string part = dd_string_make(text.p + start, i - start);
				df_file_group_ref group = df_parse_file_group(part);
				if (group != NULL)
				{
					df_filter_add_group(&result, group);
				}
			}
			start = i + 1;
		}
	}
	return result;
}

/* ---- Item edits, Movie & Edit view state --------------------------------------------------------------------- */

void df_item_edits_init(df_item_edits* self)
{
	memset(self, 0, sizeof *self);
	df_metadata_edits_init(&self->metadata);
	df_image_edits_init(&self->image);
}

void df_item_edits_free(df_item_edits* self)
{
	df_metadata_edits_free(&self->metadata);
}

void df_movie_view_state_init(df_movie_view_state* self)
{
	LD_CHECK(df_is_ui_thread());
	memset(self, 0, sizeof *self);
	df_array_init(&self->built_from, sizeof(dd_string));
	self->hold_tenths = 40;
	(void)df_movie_project_create(&self->project);
}

void df_movie_view_state_free(df_movie_view_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self->project != NULL)
	{
		df_movie_project_destroy(self->project);
		self->project = NULL;
	}
	df_array_free(&self->built_from);
}

void df_edit_view_state_init(df_edit_view_state* self, df_view_state* s)
{
	memset(self, 0, sizeof *self);
	self->state = s;
	df_image_edits_init(&self->edits);
	df_image_edits_init(&self->original_edits);
}

bool df_edit_view_state_has_av_changes(const df_edit_view_state* self)
{
	return self->trim_start > 0.0 || self->trim_end > 0.0 || self->remove_sound || (self->quarter_turns % 4) != 0;
}

void df_edit_view_state_clear_av(df_edit_view_state* self)
{
	self->trim_start = 0.0;
	self->trim_end = 0.0;
	self->remove_sound = false;
	self->quarter_turns = 0;
}

void df_edit_view_state_color_reset(df_edit_view_state* self)
{
	self->vibrance = 0.0;
	self->darks = 0.0;
	self->midtones = 0.0;
	self->lights = 0.0;
	self->contrast = 0.0;
	self->brightness = 0.0;
	self->saturation = 0.0;
	self->temperature = 0.0;
	self->tint = 0.0;
}

bool df_edit_view_state_has_pixel_changes(const df_edit_view_state* self)
{
	return !df_image_edits_eq(&self->edits, &self->original_edits);
}

df_quadd df_edit_view_state_initial_crop(ld_size dimensions, dd_orientation orientation)
{
	const draw_simple_transform t = draw_orientation_transform(orientation);
	/* Inverse transform of orientation. */
	draw_simple_transform inv = t;
	if (t == DRAW_SIMPLE_ROT_90)
	{
		inv = DRAW_SIMPLE_ROT_270;
	}
	else if (t == DRAW_SIMPLE_ROT_270)
	{
		inv = DRAW_SIMPLE_ROT_90;
	}
	return df_quadd_transform(df_quadd_from_size(dimensions), inv);
}

void df_edit_view_state_save_metadata_edits(df_metadata_edits* out, bool has_pixel_changes,
                                            dd_orientation stored_orientation)
{
	df_metadata_edits_init(out);
	if (has_pixel_changes && stored_orientation != DD_ORIENTATION_TOP_LEFT && stored_orientation != DD_ORIENTATION_NONE)
	{
		out->has_orientation = true;
		out->orientation = DD_ORIENTATION_TOP_LEFT;
	}
}

static df_pointd to_stored_point(dd_orientation orientation, double width, double height, df_pointd p)
{
	df_pointd out = p;
	switch (orientation)
	{
	case DD_ORIENTATION_TOP_RIGHT:
		out.x = width - p.x;
		out.y = p.y;
		break;
	case DD_ORIENTATION_BOTTOM_RIGHT:
		out.x = width - p.x;
		out.y = height - p.y;
		break;
	case DD_ORIENTATION_BOTTOM_LEFT:
		out.x = p.x;
		out.y = height - p.y;
		break;
	case DD_ORIENTATION_LEFT_TOP:
		out.x = p.y;
		out.y = p.x;
		break;
	case DD_ORIENTATION_RIGHT_TOP:
		out.x = p.y;
		out.y = width - p.x;
		break;
	case DD_ORIENTATION_RIGHT_BOTTOM:
		out.x = height - p.y;
		out.y = width - p.x;
		break;
	case DD_ORIENTATION_LEFT_BOTTOM:
		out.x = height - p.y;
		out.y = p.x;
		break;
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT:
	default: break;
	}
	return out;
}

df_quadd df_edit_view_state_crop_from_displayed_rect(df_rectd normalised, ld_size dimensions,
                                                     dd_orientation orientation, bool was_rotated)
{
	const bool flips = was_rotated && dd_orientation_swaps_axes(orientation);
	const double width = (double)(flips ? dimensions.height : dimensions.width);
	const double height = (double)(flips ? dimensions.width : dimensions.height);

	const df_rectd displayed = {normalised.x * width, normalised.y * height, normalised.width * width,
	                            normalised.height * height};
	df_rectd stored = displayed;

	if (was_rotated && orientation != DD_ORIENTATION_TOP_LEFT && orientation != DD_ORIENTATION_NONE)
	{
		const df_pointd a = to_stored_point(orientation, width, height, (df_pointd){displayed.x, displayed.y});
		const df_pointd b = to_stored_point(orientation, width, height,
		                                    (df_pointd){displayed.x + displayed.width, displayed.y + displayed.height});
		stored.x = a.x < b.x ? a.x : b.x;
		stored.y = a.y < b.y ? a.y : b.y;
		stored.width = fabs(b.x - a.x);
		stored.height = fabs(b.y - a.y);
	}

	df_quadd q;
	q.points[0] = (df_pointd){stored.x, stored.y};
	q.points[1] = (df_pointd){stored.x + stored.width, stored.y};
	q.points[2] = (df_pointd){stored.x + stored.width, stored.y + stored.height};
	q.points[3] = (df_pointd){stored.x, stored.y + stored.height};

	const draw_simple_transform t = draw_orientation_transform(orientation);
	draw_simple_transform inv = t;
	if (t == DRAW_SIMPLE_ROT_90)
	{
		inv = DRAW_SIMPLE_ROT_270;
	}
	else if (t == DRAW_SIMPLE_ROT_270)
	{
		inv = DRAW_SIMPLE_ROT_90;
	}
	return df_quadd_transform(q, inv);
}

double df_edit_view_state_calc_straighten(double a)
{
	double s = fmod(a, 90.0);
	if (s > 45.0)
	{
		s -= 90.0;
	}
	if (s < -45.0)
	{
		s += 90.0;
	}
	return s;
}

void df_edit_view_state_changed(df_edit_view_state* self, ld_size extent, bool straighten_tracking)
{
	(void)extent;
	const df_item* edit_item = self->state->edit_item_key != 0
	                               ? df_listing_find(&self->state->listing, self->state->edit_item_key)
	                               : NULL;
	if (edit_item != NULL && df_file_type_has_trait(edit_item->ft, DF_FILE_TRAIT_BITMAP))
	{
		const df_quadd selection = self->edits.crop;
		const double current = df_quadd_angle(selection);
		const double current_straighten = df_edit_view_state_calc_straighten(current);

		self->edits.crop = df_quadd_rotate(selection, self->straighten - current_straighten,
		                                   df_quadd_center_point(selection));
		self->grid_alpha_target = straighten_tracking ? 0.6f : 0.0f;

		self->edits.perspective_horizontal = self->perspective_horizontal;
		self->edits.perspective_vertical = self->perspective_vertical;
		self->edits.vibrance = self->vibrance;
		self->edits.darks = self->darks;
		self->edits.midtones = self->midtones;
		self->edits.lights = self->lights;
		self->edits.contrast = self->contrast;
		self->edits.brightness = self->brightness;
		self->edits.saturation = self->saturation;
		self->edits.temperature = self->temperature;
		self->edits.tint = self->tint;
	}
}

/* ---- Single static view_state instance ----------------------------------------------------------------------- */

static df_view_state g_view_state;
static bool g_view_state_initialized = false;
static df_view_state* g_test_view_state = NULL;

static void view_state_init(df_view_state* self, struct df_index_state* item_index, struct df_av_player* player,
                            const dd_allocator* alloc);

void df_view_state_set_test_instance(df_view_state* vs)
{
	g_test_view_state = vs;
}

df_view_state* df_view_state_instance(void)
{
	if (g_test_view_state != NULL)
	{
		return g_test_view_state;
	}
	if (!g_view_state_initialized)
	{
		view_state_init(&g_view_state, NULL, NULL, df_alloc_process());
		g_view_state_initialized = true;
	}
	return &g_view_state;
}

void df_view_state_reset(void)
{
	LD_CHECK(df_is_ui_thread());
	if (g_view_state_initialized)
	{
		df_view_state_free(&g_view_state);
		g_view_state_initialized = false;
	}
	view_state_init(&g_view_state, NULL, NULL, df_alloc_process());
	g_view_state_initialized = true;
}

static void view_state_init(df_view_state* self, struct df_index_state* item_index, struct df_av_player* player,
                            const dd_allocator* alloc)
{
	memset(self, 0, sizeof *self);
	self->item_index = item_index;
	self->player = player;

	df_listing_init(&self->listing);
	df_item_set_init(&self->search_items);
	df_item_set_init(&self->display_items);
	df_item_set_init(&self->selected);
	self->selection_generation = 1;

	df_search_init(&self->search);
	df_array_init(&self->map_locations, sizeof(df_map_location_area));
	df_filter_init(&self->filter);
	df_common_display_state_init(&self->common_display_state);

	self->group_order = DF_GROUP_BY_FILE_TYPE;
	self->sort_order = DF_SORT_BY_DEF;
	self->view_mode = DF_VIEW_TYPE_NONE;

	df_array_init(&self->detail_choices, sizeof(df_detail_choice_entry));
	self->group_title_generation = 1;

	df_array_init(&self->resolved_places, sizeof(df_resolved_place_entry));
	df_array_init(&self->resolving_places, sizeof(df_gps));
	self->resolved_places_language = -1;
	self->resolved_places_generation = 1;

	df_array_init(&self->day_counts, sizeof(df_day_count_entry));
	df_array_init(&self->counting_days, sizeof(uint32_t));
	self->day_counts_generation = 1;

	df_array_init(&self->on_this_day, sizeof(df_on_this_day_answer));
	df_array_init(&self->counting_on_this_day, sizeof(uint32_t));
	self->on_this_day_generation = 1;
	self->on_this_day_index_generation = 1;

	self->playback_end_last_position = -1.0;

	df_history_state_init(&self->history);
	df_array_init(&self->changed_this_session, sizeof(dd_string));
	df_recent_state_init(&self->recent_folders);
	df_recent_state_init(&self->recent_searches);
	df_recent_state_init(&self->recent_apps);
	df_recent_state_init(&self->recent_tags);
	df_recent_state_init(&self->recent_locations);

	df_array_init(&self->unpublished_open.selection, sizeof(dd_string));
	df_array_init(&self->pending_history_move.selected, sizeof(dd_string));

	self->display = df_display_state_create_in(alloc, &self->common_display_state);
}

void df_view_state_init(df_view_state* self, struct df_index_state* item_index, struct df_av_player* player)
{
	view_state_init(self, item_index, player, df_alloc());
}

void df_view_state_bind(df_view_state* self, struct df_index_state* item_index, struct df_av_player* player)
{
	LD_CHECK(df_is_ui_thread());
	self->item_index = item_index;
	self->player = player;
}

void df_view_state_free(df_view_state* self)
{
	df_frame_forget_view_state(self);
	df_texture_state_clear_pending_raw();
	if (self->display != NULL)
	{
		df_display_state_release(self->display);
		self->display = NULL;
	}
	df_view_state_set_edit_item(self, NULL);
	df_listing_free(&self->listing);
	df_item_set_free(&self->search_items);
	df_item_set_free(&self->display_items);
	df_item_set_free(&self->selected);
	self->focus_key = 0;

	df_array_free(&self->map_locations);
	df_common_display_state_free(&self->common_display_state);
	df_array_free(&self->detail_choices);
	df_array_free(&self->resolved_places);
	df_array_free(&self->resolving_places);
	df_array_free(&self->day_counts);
	df_array_free(&self->counting_days);
	for (size_t i = 0; i < self->on_this_day.count; ++i)
	{
		df_on_this_day_answer* a = (df_on_this_day_answer*)df_array_at(&self->on_this_day, i);
		df_array_free(&a->years);
	}
	df_array_free(&self->on_this_day);
	df_array_free(&self->counting_on_this_day);
	df_view_state_clear_visits(self);

	df_history_state_free(&self->history);
	for (size_t i = 0; i < self->session_change_count; ++i)
	{
		df_array_free(&self->session_changes[i].paths);
	}
	self->session_change_count = 0;
	df_array_free(&self->changed_this_session);
	if (self->bulk_change != NULL)
	{
		df_bulk_change_release(self->bulk_change);
		self->bulk_change = NULL;
	}
	df_array_free(&self->unpublished_open.selection);
	df_array_free(&self->pending_history_move.selected);
	if (self->has_detached_display_handle)
	{
		sys_file_close(&self->detached_display_handle);
		self->has_detached_display_handle = false;
	}
}

/* ---- Core view_state methods (model.cpp lines 1-3251) -------------------------------------------------------- */

dd_string df_view_state_save_path(const df_view_state* self, dd_slice_u8 out)
{
	if (self->search.selector_count == 0)
	{
		if (sys_folder_path(SYS_FOLDER_HOME, out, NULL, NULL) == DD_OK)
		{
			return df_text_of(dd_view_of(out.p, out.len));
		}
		return df_string_empty();
	}
	return df_text_copy(out, self->search.selectors[0].folder);
}

int32_t df_view_state_displayed_rating(const df_view_state* self)
{
	for (size_t i = 0; i < self->selected.items.count; ++i)
	{
		const df_item* item = df_item_set_at(&self->selected, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		if (md != NULL && md->rating != 0)
		{
			return md->rating;
		}
	}
	return 0;
}

/* ---- Media preview & display state async helpers ------------------------------------------------------------- */

bool df_media_preview_state_open1(df_media_preview_state* self, dd_string file_path)
{
	const bool new_path = self->decoder1 == NULL || !df_text_ieq(df_av_format_decoder_path(self->decoder1), file_path);
	if (new_path)
	{
		df_av_format_decoder* new_decoder = df_av_format_decoder_create();
		if (new_decoder != NULL && df_av_format_decoder_open_path(new_decoder, file_path, DF_MEDIA_INTENT_THUMBNAIL))
		{
			df_av_format_decoder_init_streams(new_decoder, -1, -1, false, true, true);
			if (self->decoder1 != NULL)
			{
				df_av_format_decoder_destroy(self->decoder1);
			}
			self->decoder1 = new_decoder;
		}
		else
		{
			if (new_decoder != NULL)
			{
				df_av_format_decoder_destroy(new_decoder);
			}
			if (self->decoder1 != NULL)
			{
				df_av_format_decoder_destroy(self->decoder1);
				self->decoder1 = NULL;
			}
		}
	}
	return self->decoder1 != NULL;
}

bool df_media_preview_state_open2(df_media_preview_state* self, dd_string file_path)
{
	const bool new_path = self->decoder2 == NULL || !df_text_ieq(df_av_format_decoder_path(self->decoder2), file_path);
	if (new_path)
	{
		df_av_format_decoder* new_decoder = df_av_format_decoder_create();
		if (new_decoder != NULL && df_av_format_decoder_open_path(new_decoder, file_path, DF_MEDIA_INTENT_THUMBNAIL))
		{
			df_av_format_decoder_init_streams(new_decoder, -1, -1, false, true, true);
			if (self->decoder2 != NULL)
			{
				df_av_format_decoder_destroy(self->decoder2);
			}
			self->decoder2 = new_decoder;
		}
		else
		{
			if (new_decoder != NULL)
			{
				df_av_format_decoder_destroy(new_decoder);
			}
			if (self->decoder2 != NULL)
			{
				df_av_format_decoder_destroy(self->decoder2);
				self->decoder2 = NULL;
			}
		}
	}
	return self->decoder2 != NULL;
}

void df_media_preview_state_init(df_media_preview_state* self)
{
	memset(self, 0, sizeof *self);
}

void df_media_preview_state_close(df_media_preview_state* self)
{
	if (self->decoder1 != NULL)
	{
		df_av_format_decoder_destroy(self->decoder1);
		self->decoder1 = NULL;
	}
	if (self->decoder2 != NULL)
	{
		df_av_format_decoder_destroy(self->decoder2);
		self->decoder2 = NULL;
	}
	if (self->has_encoder)
	{
		df_files_free(&self->encoder);
		self->has_encoder = false;
	}
}

void df_media_preview_state_free(df_media_preview_state* self)
{
	df_media_preview_state_close(self);
}

/* ---- Hover thumbnail & hydration rescan ---------------------------------------------------------------------- */

typedef struct hover_thumb_task
{
	df_view_state* state;
	uint64_t item_key;
	dd_string path;
	int64_t modified;
	uint64_t generation;
	double pos_numerator;
	double pos_denominator;
	const df_image* surface;
	const df_encoded_image* thumbnail;
	const df_encoded_image* cover_art;
	uint32_t epoch;
	bool skipped;        /* superseded before it decoded */
	df_ui_parcel parcel; /* the delivery that settles hover_thumbnail_pending */
} hover_thumb_task;

static void queue_hover_thumbnail(df_view_state* self);

static void hover_thumb_ui_fn(df_ui_parcel* parcel)
{
	hover_thumb_task* msg = (hover_thumb_task*)((uint8_t*)parcel - offsetof(hover_thumb_task, parcel));
	df_view_state* s = msg->state;
	s->hover_thumbnail_pending = false;
	const bool newer = msg->generation != s->hover_thumbnail_generation;
	const bool superseded = msg->skipped || df_media_preview_superseded(msg->epoch);

	if (superseded && !newer)
	{
		/* Nothing was decoded for the latest request: forget it, so the next hover asks again. */
		memset(&s->hover_thumbnail_request, 0, sizeof s->hover_thumbnail_request);
		df_view_items_show_hover_frame(s, 0, 0, NULL, false);
	}
	else if (!superseded && msg->generation > s->hover_thumbnail_cancelled && msg->surface != NULL)
	{
		df_item* current = df_listing_find(&s->listing, msg->item_key);
		char path_buf[DF_PATH_CAP];
		if (current != NULL && dd_string_eq(df_item_path(current, dd_slice_of(path_buf, sizeof path_buf)), msg->path) &&
		    current->modified == msg->modified)
		{
			const bool save = !newer && df_encoded_image_is_valid(msg->thumbnail);
			if (save)
			{
				df_item_set_thumbnail(current, msg->thumbnail, msg->cover_art, msg->modified);
				if (draw_pixel_is_packed(msg->surface->pixels.format))
				{
					(void)df_item_adopt_thumbnail_surface(current, msg->surface);
				}
				df_index_state_save_thumbnail(s->item_index, msg->path, msg->thumbnail, msg->cover_art, msg->modified);
			}
			df_view_items_show_hover_frame(s, current->key, current->modified, msg->surface, save);
		}
	}

	df_image_release(msg->surface);
	df_encoded_image_release(msg->thumbnail);
	df_encoded_image_release(msg->cover_art);
	dd_free(df_alloc(), msg, sizeof *msg);
	if (newer)
	{
		queue_hover_thumbnail(s);
	}
}

static void hover_thumb_worker_fn(dd_view_u8 payload)
{
	hover_thumb_task* task = NULL;
	memcpy(&task, payload.p, sizeof task);
	df_media_preview_state* decoder = df_media_preview_instance();

	task->skipped = df_media_preview_superseded(task->epoch);
	if (!task->skipped && decoder != NULL && df_media_preview_state_open1(decoder, task->path))
	{
		df_image* surface = NULL;
		const double start = df_av_format_decoder_start_time(decoder->decoder1);
		const double duration = df_av_format_decoder_end_time(decoder->decoder1) - start;
		const double target = start + duration * task->pos_numerator / task->pos_denominator;
		(void)df_av_format_decoder_extract_frame_at(decoder->decoder1, &surface, DF_VIDEO_PREVIEW_SIZE, target,
		                                            duration * DF_HOVER_THUMBNAIL_TOLERANCE, decoder->superseded,
		                                            decoder->superseded_gen);
		task->surface = surface;
		if (surface != NULL && !df_media_preview_superseded(task->epoch))
		{
			if (!decoder->has_encoder)
			{
				const dd_status status = df_files_init(&decoder->encoder);
				decoder->has_encoder = status == DD_OK;
				if (status != DD_OK)
				{
					df_log(df_cs("video thumbnail encoder"), dd_status_name(status));
				}
			}
			if (decoder->has_encoder)
			{
				task->thumbnail = df_files_surface_to_thumbnail(&decoder->encoder, surface);
				const df_image* cover = df_av_format_decoder_cover_art(decoder->decoder1);
				task->cover_art = df_files_surface_to_thumbnail(&decoder->encoder, cover);
			}
		}
	}

	/* A parcel, never refused and never dropped with its results: only its delivery clears hover_thumbnail_pending. */
	df_ui_post_parcel(&task->parcel, hover_thumb_ui_fn);
}

static void discard_hover_thumb(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	hover_thumb_task* task;
	memcpy(&task, payload.p, sizeof task);
	dd_free(df_alloc(), task, sizeof *task);
}

static void queue_hover_thumbnail(df_view_state* self)
{
	const df_hover_thumbnail_request* wanted = &self->hover_thumbnail_request;
	if (self->hover_thumbnail_pending || wanted->item_key == 0)
	{
		return;
	}
	hover_thumb_task* task = dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		df_log(df_cs("video thumbnail preview"), dd_status_name(DD_NO_MEMORY));
		return;
	}
	*task = (hover_thumb_task){.state = self,
	                           .item_key = wanted->item_key,
	                           .path = wanted->path,
	                           .modified = wanted->modified,
	                           .generation = self->hover_thumbnail_generation,
	                           .pos_numerator = wanted->pos_numerator,
	                           .pos_denominator = wanted->pos_denominator,
	                           .epoch = df_media_preview_epoch()};
	self->hover_thumbnail_pending = true;
	const dd_status status = df_async_post_with_discard(DF_QUEUE_MEDIA_PREVIEW, hover_thumb_worker_fn, DF_PAYLOAD(task),
	                                                    discard_hover_thumb);
	if (status != DD_OK)
	{
		self->hover_thumbnail_pending = false;
		dd_free(df_alloc(), task, sizeof *task);
		df_log(df_cs("video thumbnail preview"), dd_status_name(status));
	}
}

void df_view_state_load_hover_thumb(df_view_state* self, const df_item* item, double pos_numerator,
                                    double pos_denominator)
{
	LD_CHECK(df_is_ui_thread());

	if (item != NULL && df_file_group_has_trait(item->ft->group, DF_FILE_TRAIT_PREVIEW_VIDEO) &&
	    item->online_status == DF_ITEM_ONLINE_STATUS_DISK && df_file_handles_detached_read() == 0)
	{
		char path_buf[DF_PATH_CAP];
		const dd_string path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
		const int64_t modified = item->modified;
		const df_hover_thumbnail_request* last = &self->hover_thumbnail_request;

		if (last->item_key == item->key && dd_string_eq(last->path, path) && last->modified == modified &&
		    fabs(last->pos_numerator - pos_numerator) < 1e-9 && fabs(last->pos_denominator - pos_denominator) < 1e-9)
		{
			return;
		}

		if (last->item_key != 0 &&
		    (last->item_key != item->key || !dd_string_eq(last->path, path) || last->modified != modified))
		{
			self->hover_thumbnail_cancelled = self->hover_thumbnail_generation;
			df_view_items_show_hover_frame(self, 0, 0, NULL, false);
		}
		self->hover_thumbnail_request.item_key = item->key;
		self->hover_thumbnail_request.path = path;
		self->hover_thumbnail_request.modified = modified;
		self->hover_thumbnail_request.pos_numerator = pos_numerator;
		self->hover_thumbnail_request.pos_denominator = pos_denominator;
		++self->hover_thumbnail_generation;
		queue_hover_thumbnail(self);
	}
}

static void clear_hover_codec_fn(dd_view_u8 payload)
{
	(void)payload;
	df_media_preview_state* decoder = df_media_preview_instance();
	if (decoder != NULL)
	{
		df_media_preview_state_close(decoder);
	}
}

void df_view_state_clear_hover_codec(df_view_state* self)
{
	LD_CHECK(df_is_ui_thread());
	self->hover_thumbnail_cancelled = self->hover_thumbnail_generation;
	memset(&self->hover_thumbnail_request, 0, sizeof self->hover_thumbnail_request);
	df_view_items_show_hover_frame(self, 0, 0, NULL, false);
	/* Unchecked: if the queue refuses it, the decoders stay open until the view closes. */
	(void)df_async_post(DF_QUEUE_MEDIA_PREVIEW, clear_hover_codec_fn, df_bytes_empty());
}

typedef struct rescan_hydrated_task
{
	df_view_state* state;
	df_file_load_result loaded;
	uint64_t item_key;
	dd_string path;
	int64_t modified;
} rescan_hydrated_task;

typedef struct rescan_hydrated_ui
{
	df_view_state* state;
	uint64_t item_key;
	dd_string path;
	int64_t modified;
	const df_encoded_image* thumb_image;
} rescan_hydrated_ui;

static void rescan_hydrated_ui_release(void* block)
{
	rescan_hydrated_ui* msg = (rescan_hydrated_ui*)block;
	df_encoded_image_release(msg->thumb_image);
	dd_free(df_alloc(), msg, sizeof *msg);
}

static void rescan_hydrated_ui_fn(void* block)
{
	rescan_hydrated_ui* msg = (rescan_hydrated_ui*)block;
	df_view_state* s = msg->state;
	df_item* current = df_listing_find(&s->listing, msg->item_key);
	char path_buf[DF_PATH_CAP];
	if (current != NULL && dd_string_eq(df_item_path(current, dd_slice_of(path_buf, sizeof path_buf)), msg->path) &&
	    current->modified == msg->modified)
	{
		df_item_set_thumbnail(current, msg->thumb_image, NULL, msg->modified);
		df_index_state_save_thumbnail(s->item_index, msg->path, msg->thumb_image, NULL, msg->modified);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_VIEW_LAYOUT);
	}
	rescan_hydrated_ui_release(msg);
}

static void rescan_hydrated_task_release(void* block)
{
	rescan_hydrated_task* task = (rescan_hydrated_task*)block;
	df_file_load_result_free(&task->loaded);
	dd_free(df_alloc(), task, sizeof *task);
}

static void rescan_hydrated_worker_fn(void* block)
{
	rescan_hydrated_task* task = (rescan_hydrated_task*)block;
	const df_settings* s = df_setting();
	const df_image* thumb_surface = df_file_load_result_to_surface(&task->loaded, s->thumbnail_max_dimension, false,
	                                                               NULL, 0, DF_DECODE_INTENT_THUMBNAIL);
	if (thumb_surface != NULL)
	{
		df_files ff;
		if (df_files_init(&ff) == DD_OK)
		{
			const df_encoded_image* thumb_image = df_files_surface_to_thumbnail(&ff, thumb_surface);
			if (df_encoded_image_is_valid(thumb_image) && thumb_image->len < (size_t)256 * 1024)
			{
				rescan_hydrated_ui* ui = (rescan_hydrated_ui*)df_alloc()->alloc(df_alloc()->ctx, sizeof *ui);
				if (ui != NULL)
				{
					ui->state = task->state;
					ui->item_key = task->item_key;
					ui->path = task->path;
					ui->modified = task->modified;
					ui->thumb_image = thumb_image;
					/* Refused, the thumbnail is released: the item keeps the one it has. */
					(void)df_ui_post_owned(rescan_hydrated_ui_fn, ui, rescan_hydrated_ui_release);
					thumb_image = NULL;
				}
			}
			if (thumb_image != NULL)
			{
				df_encoded_image_release(thumb_image);
			}
			df_files_free(&ff);
		}
		df_image_release(thumb_surface);
	}
	rescan_hydrated_task_release(task);
}

void df_view_state_rescan_hydrated_display_item(df_view_state* self)
{
	const struct df_display_state* d = self->display;
	if (d == NULL || d->item1_key == 0 || d->selected_texture1 == NULL)
	{
		return;
	}
	const df_item* item = df_listing_find(&self->listing, d->item1_key);
	if (item == NULL)
	{
		return;
	}

	char path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));

	if (item->online_status != DF_ITEM_ONLINE_STATUS_OFFLINE || !d->full_metadata_loaded ||
	    df_file_load_result_is_empty(&d->selected_texture1->loaded) || dd_string_eq(self->hydration_rescan_done, path))
	{
		return;
	}

	self->hydration_rescan_done = path;

	rescan_hydrated_task* task = (rescan_hydrated_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *task);
	if (task != NULL)
	{
		task->state = self;
		df_file_load_result_init(&task->loaded);
		(void)df_file_load_result_copy(&task->loaded, &d->selected_texture1->loaded);
		task->item_key = item->key;
		task->path = path;
		task->modified = item->modified;
		/* Refused, the rescan is released: the item keeps the thumbnail it has. */
		(void)df_async_post_owned(DF_QUEUE_LOAD, rescan_hydrated_worker_fn, task, rescan_hydrated_task_release);
	}

	df_item_set to_rescan;
	df_item_set_init(&to_rescan);
	if (df_item_set_add(&to_rescan, item) == DD_OK)
	{
		df_index_state_queue_scan_modified_items(self->item_index, &to_rescan, false);
	}
	df_item_set_free(&to_rescan);
}

/* ---- Detach file handles ------------------------------------------------------------------------------------- */

typedef struct teardown_signal
{
	uint32_t refs;      /* atomic */
	uint32_t remaining; /* atomic */
	sys_event done;
} teardown_signal;

static teardown_signal* teardown_signal_create(uint32_t owners)
{
	teardown_signal* sig = (teardown_signal*)df_alloc()->alloc(df_alloc()->ctx, sizeof *sig);
	if (sig == NULL)
	{
		return NULL;
	}
	memset(sig, 0, sizeof *sig);
	sig->refs = 1 + owners;
	sig->remaining = owners;
	if (sys_event_init(&sig->done, true, false, NULL) != DD_OK)
	{
		dd_free(df_alloc(), sig, sizeof *sig);
		return NULL;
	}
	return sig;
}

static void teardown_signal_release(teardown_signal* sig)
{
	if (sig == NULL)
	{
		return;
	}
	if (sys_atomic_add_u32(&sig->refs, UINT32_MAX) == 1)
	{
		sys_event_destroy(&sig->done);
		dd_free(df_alloc(), sig, sizeof *sig);
	}
}

static void teardown_signal_complete(void* ctx)
{
	teardown_signal* sig = (teardown_signal*)ctx;
	if (sig == NULL)
	{
		return;
	}
	if (sys_atomic_add_u32(&sig->remaining, UINT32_MAX) == 1)
	{
		sys_event_set(&sig->done);
	}
	teardown_signal_release(sig);
}

static void teardown_media_preview_fn(dd_view_u8 payload)
{
	teardown_signal* sig = NULL;
	memcpy(&sig, payload.p, sizeof sig);
	df_media_preview_state* decoder = df_media_preview_instance();
	if (decoder != NULL)
	{
		df_media_preview_state_close(decoder);
	}
	teardown_signal_complete(sig);
}

static void discard_teardown_signal(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	teardown_signal* signal;
	memcpy(&signal, payload.p, sizeof signal);
	teardown_signal_complete(signal);
}

static void (*g_during_detach_file_handles_hook)(void) = NULL;

void df_set_during_detach_file_handles_for_test(void (*fn)(void))
{
	g_during_detach_file_handles_hook = fn;
}

void df_detach_file_handles_begin(df_detach_file_handles* self, df_view_state* s)
{
	self->state = s;
	self->reopen_display = true;
	df_file_handles_detached_inc();

	if (++s->file_handle_detach_count > 1)
	{
		return;
	}

	s->detached_display_item_key = 0;
	s->detached_display_item_path = df_string_empty();
	s->detached_display_is_playable = false;
	s->detached_display_is_playing = false;
	s->detached_display_should_reopen = true;
	s->detached_display_video_track = -1;
	s->detached_display_audio_track = -1;
	if (s->has_detached_display_handle)
	{
		sys_file_close(&s->detached_display_handle);
		s->has_detached_display_handle = false;
	}

	struct df_display_state* d = s->display;
	if (d != NULL)
	{
		++d->av_generation;
		s->detached_display_item_key = d->item1_key;
		const df_item* item1 = d->item1_key != 0 ? df_listing_find(&s->listing, d->item1_key) : NULL;
		if (item1 != NULL)
		{
			char buf[DF_PATH_CAP];
			s->detached_display_item_path = df_intern(df_item_path(item1, dd_slice_of(buf, sizeof buf)));
		}
		s->detached_display_is_playable = df_display_state_can_play_media(d);
		s->detached_display_is_playing = df_display_state_is_playing_media(d);

		if (d->session != NULL)
		{
			s->detached_display_video_track = df_av_session_video_stream_id(d->session);
			s->detached_display_audio_track = df_av_session_audio_stream_id(d->session);
		}

		if (s->detached_display_is_playable)
		{
			/* Both closes run on threads of their own and signal from there: this thread waits, and nothing reaching
			   it through its mailbox could arrive in time. With no signal they still go, unwaited. */
			const uint32_t owners = d->session != NULL ? 2u : 1u;
			teardown_signal* teardown = teardown_signal_create(owners);
			if (d->hover_surface != NULL)
			{
				df_image_release(d->hover_surface);
				d->hover_surface = NULL;
			}
			if (d->session != NULL)
			{
				df_av_player_close(s->player, d->session, teardown_signal_complete, teardown);
				df_av_session_release(d->session);
				d->session = NULL;
			}
			if (df_async_post_with_discard(DF_QUEUE_MEDIA_PREVIEW, teardown_media_preview_fn, DF_PAYLOAD(teardown),
			                               discard_teardown_signal) != DD_OK)
			{
				teardown_signal_complete(teardown);
			}
			if (teardown != NULL)
			{
				(void)sys_event_wait(&teardown->done, 10000);
				teardown_signal_release(teardown);
			}
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_SCREEN_SAVER |
			                         DF_VIEW_INVALID_APP_LAYOUT | DF_VIEW_INVALID_MEDIA_ELEMENTS |
			                         DF_VIEW_INVALID_COMMAND_STATE);
		}

		df_display_state_stop_slideshow(d);
	}

	df_view_state_clear_hover_codec(s);

	if (g_during_detach_file_handles_hook != NULL)
	{
		g_during_detach_file_handles_hook();
	}
}

typedef struct release_detached_msg
{
	df_view_state* state;
	bool reopen_display;
} release_detached_msg;

static void release_detached_ui_fn(dd_view_u8 payload)
{
	release_detached_msg msg;
	memcpy(&msg, payload.p, sizeof msg);
	df_view_state_release_detached_file_handles(msg.state, msg.reopen_display);
}

void df_detach_file_handles_end(df_detach_file_handles* self)
{
	df_file_handles_detached_dec();

	if (df_is_ui_thread())
	{
		df_view_state_release_detached_file_handles(self->state, self->reopen_display);
	}
	else
	{
		release_detached_msg msg = {self->state, self->reopen_display};
		const dd_status status = df_ui_post(release_detached_ui_fn, DF_PAYLOAD(msg));
		if (status != DD_OK && !df_app_is_closing())
		{
			/* Plain data, undelivered only with the window gone or memory refused: the handles stay detached. */
			df_log(df_cs("reattach file handles"), dd_status_name(status));
		}
	}
}

void df_view_state_release_detached_file_handles(df_view_state* self, bool reopen_display)
{
	LD_CHECK(df_is_ui_thread());

	if (!reopen_display)
	{
		self->detached_display_should_reopen = false;
	}
	if (--self->file_handle_detach_count != 0)
	{
		return;
	}

	struct df_display_state* d = self->display;
	const df_item* reopen_item = NULL;
	if (self->detached_display_should_reopen && d != NULL && self->detached_display_item_key != 0 &&
	    self->detached_display_item_key == d->item1_key)
	{
		const df_item* item = df_listing_find(&self->listing, self->detached_display_item_key);
		sys_file_info info;
		if (item != NULL && sys_path_info(self->detached_display_item_path, &info, NULL) == DD_OK)
		{
			if (self->detached_display_is_playable)
			{
				reopen_item = item;
			}
		}
		else
		{
			df_view_state_select_nothing(self);
			df_view_state_close(self);
		}
	}

	sys_file file = {0};
	if (self->has_detached_display_handle)
	{
		if (reopen_item != NULL)
		{
			file = self->detached_display_handle;
			self->detached_display_handle = (sys_file){0};
		}
		else
		{
			sys_file_close(&self->detached_display_handle);
		}
		self->has_detached_display_handle = false;
	}
	self->detached_display_item_key = 0;
	self->detached_display_item_path = df_string_empty();
	if (reopen_item != NULL)
	{
		df_view_state_open_av_session(self, d, reopen_item, self->detached_display_is_playing,
		                              self->detached_display_video_track, self->detached_display_audio_track, true,
		                              file.native != 0 ? &file : NULL, false, 0.0);
	}
	df_index_state_queue_scan_modified_items(self->item_index, &self->selected, false);
}

/* ---- Written image / handle publication ---------------------------------------------------------------------- */

void df_view_state_publish_written_image(const df_view_state* self, dd_string path, df_file_load_result* loaded,
                                         int64_t modified)
{
	LD_CHECK(df_is_ui_thread());
	const struct df_display_state* d = self->display;
	if (d == NULL)
	{
		return;
	}
	char buf[DF_PATH_CAP];
	const df_item* item1 = d->item1_key != 0 ? df_listing_find(&self->listing, d->item1_key) : NULL;
	const df_item* item2 = d->item2_key != 0 ? df_listing_find(&self->listing, d->item2_key) : NULL;
	if (d->selected_texture1 != NULL && item1 != NULL &&
	    df_text_ieq(df_item_path(item1, dd_slice_of(buf, sizeof buf)), path))
	{
		df_texture_state_publish_written_image(d->selected_texture1, path, loaded, modified);
	}
	else if (d->selected_texture2 != NULL && item2 != NULL &&
	         df_text_ieq(df_item_path(item2, dd_slice_of(buf, sizeof buf)), path))
	{
		df_texture_state_publish_written_image(d->selected_texture2, path, loaded, modified);
	}
}

dd_status df_view_state_displayed_photo_paths(const df_view_state* self, df_array* out_paths)
{
	LD_CHECK(df_is_ui_thread());
	const struct df_display_state* d = self->display;
	if (d == NULL)
	{
		return DD_OK;
	}
	const uint64_t keys[2] = {d->item1_key, d->item2_key};
	for (size_t i = 0; i < 2; ++i)
	{
		if (keys[i] != 0)
		{
			const df_item* item = df_listing_find(&self->listing, keys[i]);
			if (item != NULL)
			{
				char buf[DF_PATH_CAP];
				dd_string* slot = (dd_string*)df_array_push(out_paths);
				if (slot == NULL)
				{
					return DD_NO_MEMORY;
				}
				*slot = df_intern(df_item_path(item, dd_slice_of(buf, sizeof buf)));
			}
		}
	}
	return DD_OK;
}

void df_view_state_publish_written_handle(df_view_state* self, dd_string path, sys_file file)
{
	LD_CHECK(df_is_ui_thread());
	if (file.native == 0 || self->detached_display_item_key == 0 ||
	    !df_text_ieq(self->detached_display_item_path, path))
	{
		sys_file_close(&file);
		return;
	}
	if (self->has_detached_display_handle)
	{
		sys_file_close(&self->detached_display_handle);
	}
	self->detached_display_handle = file;
	self->has_detached_display_handle = true;
}

dd_string df_view_state_detached_display_av_path(const df_view_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self->detached_display_is_playable && self->detached_display_should_reopen &&
	    self->detached_display_item_key != 0)
	{
		return self->detached_display_item_path;
	}
	return df_string_empty();
}

/* ---- History navigation -------------------------------------------------------------------------------------- */

static void browse_history(df_view_state* self, int32_t direction)
{
	if (!df_view_state_can_browse_history(self))
	{
		return;
	}

	const df_history_entry* e = NULL;
	if (!df_history_state_entry_at(&self->history, direction, &e))
	{
		return;
	}

	dd_string around[DF_HISTORY_AROUND_MAX];
	size_t around_count = 0;
	df_view_state_selection_surroundings(self, around, &around_count);

	df_array selected_paths;
	df_array_init(&selected_paths, sizeof(dd_string));
	for (size_t i = 0; i < self->selected.items.count; ++i)
	{
		char buf[DF_PATH_CAP];
		const df_item* item = df_item_set_at(&self->selected, i);
		dd_string* slot = (dd_string*)df_array_push(&selected_paths);
		if (slot != NULL)
		{
			*slot = df_intern(df_item_path(item, dd_slice_of(buf, sizeof buf)));
		}
	}

	const dd_view_string sel_view = {(const dd_string*)selected_paths.p, selected_paths.count};
	const dd_view_string around_view = {around, around_count};

	if (df_history_entry_is_view(e))
	{
		df_history_state_commit_pos(&self->history, direction, sel_view, around_view);
		df_view_state_set_view_mode(self, e->view);
		df_array_free(&selected_paths);
		return;
	}

	const bool leaving_view = !df_view_state_is_items_or_media_view(self);
	if (leaving_view && df_search_eq(&e->search, &self->search))
	{
		df_history_state_commit_pos(&self->history, direction, sel_view, around_view);
		df_view_state_set_view_mode(self, DF_VIEW_TYPE_ITEMS);
		df_array_free(&selected_paths);
		return;
	}

	self->has_pending_history_move = true;
	self->pending_history_move.search = e->search;
	self->pending_history_move.direction = direction;
	df_array_copy(&self->pending_history_move.selected, &selected_paths);
	for (size_t i = 0; i < around_count; ++i)
	{
		self->pending_history_move.around[i] = around[i];
	}
	self->pending_history_move.around_count = around_count;

	self->has_history_landing = true;
	self->history_landing.search = e->search;
	for (size_t i = 0; i < e->around_count; ++i)
	{
		self->history_landing.around[i] = e->around[i];
	}
	self->history_landing.around_count = e->around_count;

	const dd_view_string entry_sel = {(const dd_string*)e->selected.p, e->selected.count};
	if (!df_view_state_open(self, &e->search, entry_sel))
	{
		self->has_pending_history_move = false;
		self->has_history_landing = false;
		df_array_free(&selected_paths);
		return;
	}

	if (leaving_view)
	{
		df_view_state_set_view_mode(self, DF_VIEW_TYPE_ITEMS);
	}
	df_array_free(&selected_paths);
}

void df_view_state_browse_forward(df_view_state* self)
{
	browse_history(self, 1);
}

void df_view_state_browse_back(df_view_state* self)
{
	browse_history(self, -1);
}

void df_view_state_selection_surroundings(const df_view_state* self, dd_string out[DF_HISTORY_AROUND_MAX],
                                          size_t* out_count)
{
	*out_count = 0;
	const size_t n = self->listing.order.count;
	if (n == 0)
	{
		return;
	}

	size_t first = SIZE_MAX;
	size_t last = 0;
	for (size_t pos = 0; pos < n; ++pos)
	{
		const df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL && (item->ui_state & UI_ITEM_SELECTED) != 0)
		{
			if (first == SIZE_MAX)
			{
				first = pos;
			}
			last = pos + 1;
		}
	}

	if (first == SIZE_MAX)
	{
		return;
	}

	for (size_t pos = last; pos < n && *out_count < DF_HISTORY_AROUND_MAX; ++pos)
	{
		const df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL && (item->ui_state & UI_ITEM_SELECTED) == 0 && !df_item_is_folder(item))
		{
			char buf[DF_PATH_CAP];
			out[(*out_count)++] = df_intern(df_item_path(item, dd_slice_of(buf, sizeof buf)));
		}
	}

	for (size_t pos = first; pos > 0 && *out_count < DF_HISTORY_AROUND_MAX; --pos)
	{
		const df_item* item = df_listing_at_order(&self->listing, pos - 1);
		if (item != NULL && (item->ui_state & UI_ITEM_SELECTED) == 0 && !df_item_is_folder(item))
		{
			char buf[DF_PATH_CAP];
			out[(*out_count)++] = df_intern(df_item_path(item, dd_slice_of(buf, sizeof buf)));
		}
	}
}

void df_view_state_land_after_history(df_view_state* self, const df_search* search)
{
	if (!self->has_history_landing || !df_search_eq(&self->history_landing.search, search))
	{
		return;
	}

	dd_string around[DF_HISTORY_AROUND_MAX];
	const size_t count = self->history_landing.around_count;
	for (size_t i = 0; i < count; ++i)
	{
		around[i] = self->history_landing.around[i];
	}
	self->has_history_landing = false;

	if (!df_item_set_is_empty(&self->selected))
	{
		return;
	}

	for (size_t i = 0; i < count; ++i)
	{
		const df_item* item = df_view_state_find_displayed_item_by_path(self, around[i]);
		if (item != NULL)
		{
			df_view_state_select_item(self, item->key, false, false, false);
			df_view_state_update_selection(self);
			df_frame_invalidate_view(DF_VIEW_INVALID_FOCUS_ITEM_VISIBLE);
			return;
		}
	}
}

void df_view_state_open_in_history(df_view_state* self, df_view_type v, const df_search* scope)
{
	if (self->view_mode == v)
	{
		return;
	}

	dd_string around[DF_HISTORY_AROUND_MAX];
	size_t around_count = 0;
	df_view_state_selection_surroundings(self, around, &around_count);

	df_array selected_paths;
	df_array_init(&selected_paths, sizeof(dd_string));
	for (size_t i = 0; i < self->selected.items.count; ++i)
	{
		char buf[DF_PATH_CAP];
		const df_item* item = df_item_set_at(&self->selected, i);
		dd_string* slot = (dd_string*)df_array_push(&selected_paths);
		if (slot != NULL)
		{
			*slot = df_intern(df_item_path(item, dd_slice_of(buf, sizeof buf)));
		}
	}

	const dd_view_string sel_view = {(const dd_string*)selected_paths.p, selected_paths.count};
	const dd_view_string around_view = {around, around_count};
	df_history_state_add_view(&self->history, v, sel_view, scope, around_view);
	df_array_free(&selected_paths);
	df_view_state_set_view_mode(self, v);
}

/* ---- Session changes ----------------------------------------------------------------------------------------- */

void df_view_state_keep_bulk_change(df_view_state* self, const struct df_bulk_change* change)
{
	if (self->bulk_change != NULL)
	{
		df_bulk_change_release(self->bulk_change);
	}
	self->bulk_change = change != NULL ? df_bulk_change_retain(change) : NULL;
}

static bool changed_contains(const df_view_state* self, dd_string path)
{
	for (size_t i = 0; i < self->changed_this_session.count; ++i)
	{
		const dd_string* p = (const dd_string*)df_array_at(&self->changed_this_session, i);
		if (df_text_ieq(*p, path))
		{
			return true;
		}
	}
	return false;
}

static void changed_add(df_view_state* self, dd_string path)
{
	if (!changed_contains(self, path))
	{
		dd_string* slot = (dd_string*)df_array_push(&self->changed_this_session);
		if (slot != NULL)
		{
			*slot = df_intern(path);
		}
	}
}

static void changed_remove(df_view_state* self, dd_string path)
{
	for (size_t i = 0; i < self->changed_this_session.count; ++i)
	{
		const dd_string* p = (const dd_string*)df_array_at(&self->changed_this_session, i);
		if (df_text_ieq(*p, path))
		{
			df_array_remove(&self->changed_this_session, i);
			return;
		}
	}
}

void df_view_state_record_change(df_view_state* self, df_icon icon, dd_string what, dd_view_string paths)
{
	if (paths.len == 0)
	{
		return;
	}

	for (size_t i = 0; i < paths.len; ++i)
	{
		changed_add(self, paths.p[i]);
	}

	if (self->session_change_count > 0)
	{
		const df_session_change* front = &self->session_changes[0];
		const dd_string front_what = df_text_of(dd_view_of((const uint8_t*)front->what, sizeof front->what));
		if (dd_string_eq(front_what, what) && front->paths.count == paths.len)
		{
			bool same = true;
			for (size_t i = 0; i < paths.len; ++i)
			{
				const dd_string* fp = (const dd_string*)df_array_at(&front->paths, i);
				if (!df_text_ieq(*fp, paths.p[i]))
				{
					same = false;
					break;
				}
			}
			if (same)
			{
				return;
			}
		}
	}

	if (self->session_change_count >= DF_MAX_SESSION_CHANGES)
	{
		df_array_free(&self->session_changes[DF_MAX_SESSION_CHANGES - 1].paths);
		self->session_change_count = DF_MAX_SESSION_CHANGES - 1;
	}

	if (self->session_change_count > 0)
	{
		memmove(&self->session_changes[1], &self->session_changes[0],
		        self->session_change_count * sizeof self->session_changes[0]);
	}

	df_session_change* c = &self->session_changes[0];
	memset(c, 0, sizeof *c);
	c->icon = icon;
	df_text_copy(dd_slice_of(c->what, sizeof c->what), what);
	df_array_init(&c->paths, sizeof(dd_string));
	for (size_t i = 0; i < paths.len; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&c->paths);
		if (slot != NULL)
		{
			*slot = df_intern(paths.p[i]);
		}
	}
	++self->session_change_count;
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_VIEW_REDRAW);
}

void df_view_state_move_changed_files(df_view_state* self, dd_view_string from_paths, dd_view_string to_paths)
{
	if (self->changed_this_session.count == 0 || from_paths.len == 0 || from_paths.len != to_paths.len)
	{
		return;
	}

	df_array marked;
	df_array_init(&marked, sizeof(dd_string));

	for (size_t i = 0; i < from_paths.len; ++i)
	{
		if (changed_contains(self, from_paths.p[i]))
		{
			dd_string* slot = (dd_string*)df_array_push(&marked);
			if (slot != NULL)
			{
				*slot = df_intern(to_paths.p[i]);
			}
		}
	}

	for (size_t i = 0; i < from_paths.len; ++i)
	{
		changed_remove(self, from_paths.p[i]);
	}
	for (size_t i = 0; i < marked.count; ++i)
	{
		changed_add(self, *(const dd_string*)df_array_at(&marked, i));
	}
	df_array_free(&marked);

	for (size_t c = 0; c < self->session_change_count; ++c)
	{
		df_session_change* ch = &self->session_changes[c];
		for (size_t j = 0; j < ch->paths.count; ++j)
		{
			dd_string* p = (dd_string*)df_array_at(&ch->paths, j);
			for (size_t k = 0; k < from_paths.len; ++k)
			{
				if (df_text_ieq(*p, from_paths.p[k]))
				{
					*p = df_intern(to_paths.p[k]);
					break;
				}
			}
		}
	}

	if (self->bulk_change != NULL)
	{
		const struct df_bulk_change* moved = df_bulk_change_moved(self->bulk_change, from_paths, to_paths);
		df_view_state_keep_bulk_change(self, moved);
		if (moved != NULL)
		{
			df_bulk_change_release(moved);
		}
	}
}

void df_view_state_move_changed_folders(df_view_state* self, df_folder_move_view folder_moves)
{
	if (self->changed_this_session.count == 0 || folder_moves.len == 0)
	{
		return;
	}

	df_array from_list;
	df_array to_list;
	df_array_init(&from_list, sizeof(dd_string));
	df_array_init(&to_list, sizeof(dd_string));

	for (size_t i = 0; i < self->changed_this_session.count; ++i)
	{
		const dd_string p = *(const dd_string*)df_array_at(&self->changed_this_session, i);
		char buf[DF_PATH_CAP];
		dd_string moved = df_string_empty();
		if (df_moved_with_folder(p, folder_moves, dd_slice_of(buf, sizeof buf), &moved))
		{
			dd_string* fs = (dd_string*)df_array_push(&from_list);
			dd_string* ts = (dd_string*)df_array_push(&to_list);
			if (fs != NULL && ts != NULL)
			{
				*fs = p;
				*ts = df_intern(moved);
			}
		}
	}

	df_view_state_move_changed_files(self, (dd_view_string){(const dd_string*)from_list.p, from_list.count},
	                                 (dd_view_string){(const dd_string*)to_list.p, to_list.count});
	df_array_free(&from_list);
	df_array_free(&to_list);
}

bool df_view_state_changed_this_session(const df_view_state* self, dd_string path)
{
	return self->changed_this_session.count > 0 && changed_contains(self, path);
}

bool df_view_state_open_changed(df_view_state* self, dd_view_string paths)
{
	if (paths.len == 0)
	{
		return false;
	}

	enum
	{
		MAX_FOLDERS = 16
	};

	df_search search;
	df_search_init(&search);
	dd_string folders[MAX_FOLDERS];
	size_t folder_count = 0;

	for (size_t i = 0; i < paths.len; ++i)
	{
		const dd_string folder = sys_path_folder(paths.p[i]);
		if (folder_count < MAX_FOLDERS)
		{
			bool seen = false;
			for (size_t f = 0; f < folder_count; ++f)
			{
				if (df_text_ieq(folders[f], folder))
				{
					seen = true;
					break;
				}
			}
			if (!seen)
			{
				folders[folder_count++] = df_intern(folder);
				const df_item_selector sel = df_item_selector_make(folder, false, df_string_empty());
				(void)df_search_add_selector(&search, &sel);
			}
		}
	}

	return df_view_state_open(self, &search, paths);
}

/* ---- Capture display ----------------------------------------------------------------------------------------- */

typedef struct capture_ctx
{
	const df_view_state* state;
	uint64_t generation;
	df_capture_display_fn* fn;
	void* user_ctx;
} capture_ctx;

static void capture_deliver(void* raw_ctx, const df_file_load_result* lr)
{
	capture_ctx* c = (capture_ctx*)raw_ctx;
	if (c->generation == c->state->capture_generation && c->fn != NULL)
	{
		c->fn(c->user_ctx, lr);
	}
	dd_free(df_alloc(), c, sizeof *c);
}

void df_view_state_capture_display(df_view_state* self, df_capture_display_fn* fn, void* ctx)
{
	const struct df_display_state* d = self->display;
	if (d == NULL || fn == NULL)
	{
		return;
	}

	const uint64_t generation = ++self->capture_generation;

	if (df_display_state_player_has_video(d) && d->session != NULL)
	{
		capture_ctx* c = (capture_ctx*)df_alloc()->alloc(df_alloc()->ctx, sizeof *c);
		if (c == NULL)
		{
			/* Nothing can be brought back without it: fn hears now that nothing was captured. */
			df_file_load_result empty;
			df_file_load_result_init(&empty);
			fn(ctx, &empty);
			df_file_load_result_free(&empty);
		}
		else
		{
			c->state = self;
			c->generation = generation;
			c->fn = fn;
			c->user_ctx = ctx;
			df_av_player_capture(self->player, d->session, capture_deliver, c);
		}
	}
	else if (d->selected_texture1 != NULL)
	{
		df_file_load_result copy;
		df_file_load_result_init(&copy);
		(void)df_file_load_result_copy(&copy, &d->selected_texture1->loaded);
		fn(ctx, &copy);
		df_file_load_result_free(&copy);
	}
	else
	{
		df_file_load_result empty;
		df_file_load_result_init(&empty);
		fn(ctx, &empty);
		df_file_load_result_free(&empty);
	}
}

/* ---- View mode, Play / Pause / Seek, Slideshow, Stop --------------------------------------------------------- */

void df_view_state_set_view_mode(df_view_state* self, df_view_type m)
{
	if (self->view_mode == m)
	{
		return;
	}

	if ((m == DF_VIEW_TYPE_ITEMS || m == DF_VIEW_TYPE_MEDIA) && !df_view_state_is_items_or_media_view(self))
	{
		dd_string around[DF_HISTORY_AROUND_MAX];
		size_t around_count = 0;
		df_view_state_selection_surroundings(self, around, &around_count);

		df_array selected_paths;
		df_array_init(&selected_paths, sizeof(dd_string));
		for (size_t i = 0; i < self->selected.items.count; ++i)
		{
			char buf[DF_PATH_CAP];
			const df_item* item = df_item_set_at(&self->selected, i);
			dd_string* slot = (dd_string*)df_array_push(&selected_paths);
			if (slot != NULL)
			{
				*slot = df_intern(df_item_path(item, dd_slice_of(buf, sizeof buf)));
			}
		}
		const dd_view_string sel_view = {(const dd_string*)selected_paths.p, selected_paths.count};
		const dd_view_string around_view = {around, around_count};
		df_history_state_return_to_items(&self->history, &self->search, sel_view, around_view);
		df_array_free(&selected_paths);

		if (df_search_reads_faces(&self->search))
		{
			df_frame_invalidate_view(DF_VIEW_INVALID_REFRESH_ITEMS);
		}
	}

	if (m != DF_VIEW_TYPE_ITEMS && m != DF_VIEW_TYPE_MEDIA)
	{
		df_view_state_stop_c64(self);
		df_view_state_stop(self);
	}

	self->view_mode = m;
	df_frame_view_changed(self->view_mode);

	if (self->is_full_screen && m != DF_VIEW_TYPE_MEDIA)
	{
		df_frame_toggle_full_screen();
	}
}

void df_view_state_play(df_view_state* self)
{
	const struct df_display_state* d = self->display;
	if (d == NULL)
	{
		return;
	}

	if (df_display_state_is_playing(d))
	{
		df_view_state_pause(self);
	}
	else if (df_display_state_can_play_media(d))
	{
		df_setting()->auto_play = true;
		df_av_player_play(self->player, d->session);
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	}
}

void df_view_state_pause(df_view_state* self)
{
	const struct df_display_state* d = self->display;
	if (d != NULL && df_display_state_is_playing_media(d))
	{
		df_setting()->auto_play = false;
	}
	df_view_state_stop(self);
}

bool df_view_state_can_seek_steps(const df_view_state* self)
{
	const struct df_display_state* d = self->display;
	return d != NULL && df_display_state_can_seek_steps(d);
}

void df_view_state_seek_steps(const df_view_state* self, int32_t steps)
{
	const struct df_display_state* d = self->display;
	if (d == NULL || !df_display_state_can_seek_steps(d) || steps == 0)
	{
		return;
	}
	const double now_s = (double)df_now_ms() / 1000.0;
	df_av_player_seek(self->player, d->session, df_display_state_seek_steps_target(d, steps, now_s), false);
}

static void append_joined(dd_slice_u8 out, dd_string part, dd_string sep)
{
	if (part.len == 0)
	{
		return;
	}
	const dd_string cur = df_text_of(dd_view_of(out.p, out.len));
	if (cur.len > 0)
	{
		df_text_append(out, sep);
	}
	df_text_append(out, part);
}

dd_string df_view_state_other_screen_caption(df_view_state* self, dd_slice_u8 out)
{
	if (out.len > 0)
	{
		out.p[0] = '\0';
	}
	if (!df_setting()->other_screen_captions)
	{
		return df_string_empty();
	}
	const struct df_display_state* d = self->display;
	if (d == NULL || !d->is_one || d->item1_key == 0)
	{
		return df_string_empty();
	}
	const df_item* item = df_listing_find(&self->listing, d->item1_key);
	if (item == NULL)
	{
		return df_string_empty();
	}
	const df_item_metadata* md = df_item_metadata_of(item);

	if (item->media_created > 0)
	{
		const txt_day day = txt_date_to_day((txt_date){(uint64_t)item->media_created});
		const dd_string mon = txt_month_name(NULL, day.month, true);
		char date_buf[128];
		snprintf(date_buf, sizeof date_buf, "%d %.*s %d", (int)day.day, (int)mon.len, (const char*)mon.p,
		         (int)day.year);
		append_joined(out, df_cs(date_buf), df_cs(" \xC2\xB7 "));
	}

	if (md != NULL)
	{
		char place_buf[DF_LINE_CAP];
		place_buf[0] = '\0';
		if (df_interned_text(md->location_place).len > 0)
		{
			df_text_copy(dd_slice_of(place_buf, sizeof place_buf), df_interned_text(md->location_place));
		}
		else if (df_interned_text(md->location_state).len > 0)
		{
			df_text_copy(dd_slice_of(place_buf, sizeof place_buf), df_interned_text(md->location_state));
		}
		else if (df_interned_text(md->location_country).len > 0)
		{
			df_text_copy(dd_slice_of(place_buf, sizeof place_buf), df_interned_text(md->location_country));
		}
		else
		{
			const df_located_place* derived = df_view_state_derived_location(self, md->coordinate);
			if (derived != NULL && df_located_place_is_located(derived))
			{
				const dd_string p = derived->place.place.len > 0 ? derived->place.place : derived->place.country;
				df_text_copy(dd_slice_of(place_buf, sizeof place_buf), p);
			}
		}
		append_joined(out, df_text_of(dd_view_of((const uint8_t*)place_buf, sizeof place_buf)), df_cs(" \xC2\xB7 "));
	}

	char path_buf[DF_PATH_CAP];
	const dd_string item_path = df_item_path(item, dd_slice_of(path_buf, sizeof path_buf));

	enum
	{
		MAX_PEOPLE_COLLECT = 32,
		MOST_PEOPLE = 6
	};
	dd_string people[MAX_PEOPLE_COLLECT];
	size_t people_count = 0;

	const df_overview* overview = df_faces_active_overview();
	if (md != NULL && df_interned_text(md->people).len > 0)
	{
		size_t start = 0;
		for (size_t i = 0; i <= df_interned_text(md->people).len; ++i)
		{
			if (i == df_interned_text(md->people).len || df_interned_text(md->people).p[i] == ';' ||
			    df_interned_text(md->people).p[i] == ',')
			{
				dd_string name = txt_str_trim(dd_string_make(df_interned_text(md->people).p + start, i - start));
				if (name.len > 0 &&
				    (overview == NULL || !df_overview_file_name_contradicted(overview, item_path, name)))
				{
					bool dup = false;
					for (size_t j = 0; j < people_count; ++j)
					{
						if (df_text_ieq(people[j], name))
						{
							dup = true;
							break;
						}
					}
					if (!dup && people_count < MAX_PEOPLE_COLLECT)
					{
						people[people_count++] = df_intern(name);
					}
				}
				start = i + 1;
			}
		}
	}

	df_array face_people;
	df_array_init(&face_people, sizeof(dd_string));
	(void)df_faces_people_in(item_path, &face_people);
	for (size_t i = 0; i < face_people.count; ++i)
	{
		const dd_string name = *(const dd_string*)df_array_at(&face_people, i);
		if (name.len > 0)
		{
			bool dup = false;
			for (size_t j = 0; j < people_count; ++j)
			{
				if (df_text_ieq(people[j], name))
				{
					dup = true;
					break;
				}
			}
			if (!dup && people_count < MAX_PEOPLE_COLLECT)
			{
				people[people_count++] = df_intern(name);
			}
		}
	}
	df_array_free(&face_people);

	if (people_count > 0)
	{
		char names_buf[DF_LINE_CAP];
		names_buf[0] = '\0';
		const dd_slice_u8 names_slice = dd_slice_of(names_buf, sizeof names_buf);
		const size_t shown = people_count < MOST_PEOPLE ? people_count : MOST_PEOPLE;
		for (size_t i = 0; i < shown; ++i)
		{
			append_joined(names_slice, people[i], df_cs(", "));
		}
		if (people_count > MOST_PEOPLE)
		{
			char more_buf[32];
			snprintf(more_buf, sizeof more_buf, "+%zu", people_count - MOST_PEOPLE);
			append_joined(names_slice, df_cs(more_buf), df_cs(" "));
		}
		append_joined(out, df_text_of(dd_view_of((const uint8_t*)names_buf, sizeof names_buf)), df_cs(" \xC2\xB7 "));
	}

	return df_text_of(dd_view_of(out.p, out.len));
}

bool df_view_state_other_screen_caption_shown(const df_view_state* self)
{
	if (self->display != NULL && df_display_state_can_play_media(self->display) &&
	    !df_display_state_is_playing_media(self->display))
	{
		return true;
	}
	return pf_idle_seconds() < 5.0;
}

void df_view_state_toggle_slideshow(df_view_state* self)
{
	const struct df_display_state* d = self->display;
	if (d == NULL)
	{
		return;
	}

	if (df_display_state_is_slideshow(d))
	{
		df_view_state_stop(self);
		return;
	}

	if (!df_view_state_can_slideshow(self))
	{
		return;
	}

	const df_item* displayed = d->is_one && d->item1_key != 0 ? df_listing_find(&self->listing, d->item1_key) : NULL;
	const df_item* start = (displayed != NULL && df_file_type_is_media(displayed->ft))
	                           ? displayed
	                           : df_view_state_next_media_item(self, true, true);
	if (start == NULL)
	{
		return;
	}

	self->common_display_state.is_slideshow = true;

	if (start != displayed)
	{
		df_view_state_select_item(self, start->key, false, false, true);
	}
	else if (df_display_state_can_play_media(d) && !df_display_state_is_playing_media(d))
	{
		df_av_player_play(self->player, d->session);
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_VIEW_REDRAW |
	                         DF_VIEW_INVALID_SCREEN_SAVER);
}

void df_view_state_stop(df_view_state* self)
{
	struct df_display_state* d = self->display;
	self->play_next_on_open = false;

	if (d != NULL)
	{
		df_display_state_stop_slideshow(d);
		if (df_display_state_is_playing_media(d) && d->session != NULL)
		{
			df_av_player_pause(self->player, d->session);
		}
	}

	self->common_display_state.is_slideshow = false;
	df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_SCREEN_SAVER);
}

/* ---- AV session, SID, Tracker, C64 --------------------------------------------------------------------------- */

typedef struct sid_length_task
{
	struct df_index_state* index;
	df_av_sid_render* render; /* retained */
	uint64_t item_key;
	dd_string path;
	int64_t modified;
	uint64_t size;
} sid_length_task;

static void sid_length_task_release(void* block)
{
	sid_length_task* task = (sid_length_task*)block;
	df_av_sid_render_release(task->render);
	dd_free(df_alloc(), task, sizeof *task);
}

static void sid_length_worker_fn(void* block)
{
	sid_length_task* task = (sid_length_task*)block;
	if (df_finish_sid_length(task->render, NULL, 0))
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
		c64_sid_render* handle = df_av_sid_render_handle(task->render);
		const df_index_file_revision rev = {task->modified, task->size};
		/* The app constructor keeps the requested song in [0, INT32_MAX]. */
		df_index_state_save_sid_tune_length(task->index, task->item_key, task->path, rev,
		                                    (int32_t)c64_sid_render_requested_song(handle),
		                                    c64_sid_render_end_seconds(handle));
	}
	sid_length_task_release(task);
}

typedef struct open_av_cb_ctx
{
	struct df_display_state* display; /* retained */
	struct df_av_player* player;
	uint32_t generation;
} open_av_cb_ctx;

static void open_av_session_cb(void* raw_ctx, struct df_av_session* ses)
{
	open_av_cb_ctx* ctx = (open_av_cb_ctx*)raw_ctx;
	if (!df_display_state_publish_av_session(ctx->display, ses, ctx->generation) && ses != NULL)
	{
		df_av_player_close(ctx->player, ses, NULL, NULL);
	}
	df_display_state_release(ctx->display);
	dd_free(df_alloc(), ctx, sizeof *ctx);
}

void df_view_state_open_av_session(const df_view_state* self, struct df_display_state* d, const df_item* item,
                                   bool auto_play, int32_t video_track, int32_t audio_track, bool use_last_played_pos,
                                   sys_file* file, bool has_start_at, double start_at)
{
	const uint32_t generation = ++d->av_generation;
	bool resume = use_last_played_pos;
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));

	df_rendered_audio_stream* rendered_stream = NULL;

	if (file == NULL && df_file_type_has_trait(item->ft, DF_FILE_TRAIT_SID_TUNE))
	{
		df_av_sid_render* sid = df_own_sid_render(path, d->sid_song, C64_SID_STREAM_SECONDS);
		if (sid == NULL)
		{
			df_log(df_cs("df_view_state_open_av_session"), df_cs("Could not create the SID render"));
			(void)df_display_state_publish_av_session(d, NULL, generation);
			return;
		}
		if (d->sid != NULL)
		{
			df_av_sid_render_release(d->sid);
		}
		d->sid = sid;
		c64_sid_render_mix(df_av_sid_render_handle(sid), d->sid_mix);
		rendered_stream = df_open_sid_audio_stream(sid);
		resume = false;

		sid_length_task* task = (sid_length_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *task);
		if (task != NULL)
		{
			task->index = self->item_index;
			(void)df_av_sid_render_retain(sid);
			task->render = sid;
			task->item_key = item->key;
			task->path = path;
			task->modified = item->modified;
			task->size = item->size;
			/* Refused, the tune's length is not saved: the index keeps the length it has. */
			(void)df_async_post_owned(DF_QUEUE_WORK, sid_length_worker_fn, task, sid_length_task_release);
		}
	}
	else if (file == NULL && df_is_tracker_extension(sys_path_extension(path)))
	{
		df_tracker_tune_render* tr = df_tracker_tune_render_create(path, NULL);
		if (tr != NULL)
		{
			if (d->tracker != NULL)
			{
				df_tracker_tune_render_release(d->tracker);
			}
			d->tracker = tr;
			df_tracker_tune_render_mix(tr, &d->tracker_mix);
			rendered_stream = df_open_tracker_audio_stream(tr);
		}
	}

	const df_settings* s = df_setting();
	df_subtitle_request subtitles;
	memset(&subtitles, 0, sizeof subtitles);
	subtitles.has_chosen = d->has_subtitle_choice;
	subtitles.chosen = d->has_subtitle_choice ? d->subtitle_choice : df_subtitle_choice_none();
	df_array_init(&subtitles.sidecars, sizeof(df_subtitle_offer));
	if (item->file != NULL && item->file->has_metadata)
	{
		df_sidecar_subtitle_offers(path, df_interned_text(item->file->metadata.sidecars), &subtitles.sidecars);
	}
	subtitles.mode = s->subtitles;
	subtitles.language = df_intern(s->subtitle_language[0] != '\0' ? df_cs(s->subtitle_language) : df_cs(s->language));

	open_av_cb_ctx* ctx = (open_av_cb_ctx*)df_alloc()->alloc(df_alloc()->ctx, sizeof *ctx);
	if (ctx == NULL)
	{
		/* Without its context the open could never be heard of: the display hears now that it has no session, as it
		   would of an open that failed, and the stream it would have played is let go. */
		if (file != NULL)
		{
			sys_file_close(file);
		}
		if (rendered_stream != NULL)
		{
			df_rendered_audio_stream_destroy(rendered_stream);
		}
		(void)df_display_state_publish_av_session(d, NULL, generation);
	}
	else
	{
		df_display_state_retain(d);
		ctx->display = d;
		ctx->player = self->player;
		ctx->generation = generation;
		df_av_player_open(self->player, item, auto_play && !has_start_at, video_track, audio_track, df_av_can_use_hw(),
		                  resume, open_av_session_cb, ctx, file, rendered_stream, &subtitles, has_start_at, start_at);
	}
	df_array_free(&subtitles.sidecars);
}

void df_view_state_select_sid_song(const df_view_state* self, int32_t song)
{
	struct df_display_state* d = self->display;
	if (d == NULL || d->item1_key == 0 || d->sid == NULL)
	{
		return;
	}
	const df_item* item1 = df_listing_find(&self->listing, d->item1_key);
	if (item1 == NULL)
	{
		return;
	}

	const bool auto_play = d->session != NULL ? df_av_session_is_playing(d->session) : df_setting()->auto_play;
	d->sid_song = song;

	if (d->session != NULL)
	{
		df_av_player_close(self->player, d->session, NULL, NULL);
		df_av_session_release(d->session);
		d->session = NULL;
	}

	df_view_state_open_av_session(self, d, item1, auto_play, -1, -1, false, NULL, false, 0.0);
}

void df_view_state_mix_sid_voices(const df_view_state* self, const c64_sid_voice_mix* mix)
{
	struct df_display_state* d = self->display;
	if (d == NULL || mix == NULL)
	{
		return;
	}
	d->sid_mix = *mix;
	if (d->sid != NULL)
	{
		c64_sid_render_mix(df_av_sid_render_handle(d->sid), *mix);
	}
}

void df_view_state_mix_tracker_channels(const df_view_state* self, const df_tracker_channel_mix* mix)
{
	struct df_display_state* d = self->display;
	if (d == NULL || mix == NULL)
	{
		return;
	}
	(void)df_tracker_channel_mix_copy(&d->tracker_mix, mix);
	if (d->tracker != NULL)
	{
		df_tracker_tune_render_mix(d->tracker, mix);
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
}

static void c64_picture_ready_cb(void* ctx)
{
	(void)ctx;
	df_frame_invalidate_view(DF_VIEW_INVALID_ANIMATIONS);
}

void df_view_state_start_c64(const df_view_state* self, size_t row)
{
	LD_CHECK(df_is_ui_thread());
	static uint64_t c64_generation; /* UI thread; a successor may reuse the session's address. */
	struct df_display_state* d = self->display;
	if (d == NULL || !d->is_one || d->item1_key == 0 || d->c64 != NULL)
	{
		return;
	}
	const df_item* item1 = df_listing_find(&self->listing, d->item1_key);
	if (item1 == NULL ||
	    (d->c64_media == DF_C64_MEDIA_NONE && !df_file_type_has_trait(item1->ft, DF_FILE_TRAIT_COMMODORE)))
	{
		return;
	}

	const dd_view_u8 data = df_array_bytes(&d->selected_item_data);
	// Listing uses this only during the UI call; the rows and names are copied into the pack.
	static uint8_t scratch_buf[16384];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make(scratch_buf, sizeof scratch_buf));
	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();
	const c64_listing* listing = NULL;
	const dd_status list_st = c64_list_media(data, &scratch, &pack, &listing);
	const c64_listing_row_list rows = (list_st == DD_OK && listing != NULL) ? c64_listing_rows(listing)
	                                                                        : (c64_listing_row_list){NULL, 0};
	if (row >= rows.len)
	{
		if (listing != NULL && pack.allocated)
		{
			dd_block_free(&listing->block, df_alloc());
		}
		return;
	}

	const c64_listing_row* entry = &rows.p[row];
	if (entry->runs == 0)
	{
		if (listing != NULL && pack.allocated)
		{
			dd_block_free(&listing->block, df_alloc());
		}
		return;
	}

	const dd_view_u8 entry_name = c64_listing_row_name(listing, entry);
	char path_buf[DF_PATH_CAP];
	const dd_string path = df_item_path(item1, dd_slice_of(path_buf, sizeof path_buf));

	memset(&d->c64_keyboard, 0, sizeof d->c64_keyboard);

	const df_settings* s = df_setting();
	c64_session_config cfg;
	memset(&cfg, 0, sizeof cfg);
	cfg.path = path;
	cfg.file = data; /* what was listed: the file may be packed, or in an archive */
	cfg.entry = entry_name;
	cfg.roms = c64_roms_builtin();
	cfg.audio = true;
	cfg.audio_device = df_cs(s->sound_device);
	cfg.alloc = df_alloc();
	cfg.picture_ready = c64_picture_ready_cb;

	if (c64_session_create(&cfg, df_alloc(), &d->c64) == DD_OK && d->c64 != NULL)
	{
		d->c64_generation = ++c64_generation;
		const double vol = (double)df_clamp_i32(s->media_volume, 0, 1000) / 1000.0;
		c64_session_set_volume(d->c64, vol);
		(void)c64_session_start(d->c64);
	}

	if (listing != NULL && pack.allocated)
	{
		dd_block_free(&listing->block, df_alloc());
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_LAYOUT |
	                         DF_VIEW_INVALID_SCREEN_SAVER | DF_VIEW_INVALID_COMMAND_STATE);
}

void df_view_state_stop_c64(const df_view_state* self)
{
	struct df_display_state* d = self->display;
	if (d == NULL || d->c64 == NULL)
	{
		return;
	}
	c64_host_keys_release_all(&d->c64_keyboard, d->c64);
	c64_session_destroy(d->c64, df_alloc());
	d->c64 = NULL;

	df_frame_invalidate_view(DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_VIEW_LAYOUT |
	                         DF_VIEW_INVALID_SCREEN_SAVER | DF_VIEW_INVALID_COMMAND_STATE);
}

bool df_view_state_c64_key_down(const df_view_state* self, uint16_t key, uint16_t mods)
{
	struct df_display_state* d = self->display;
	if (d == NULL || d->c64 == NULL || (mods & PF_MOD_ALT) != 0)
	{
		return false;
	}
	if (key == PF_KEY_ESCAPE)
	{
		df_view_state_stop_c64(self);
		return true;
	}
	if (c64_session_state(d->c64) == C64_SESSION_FAILED)
	{
		return false;
	}
	return c64_host_keys_press(&d->c64_keyboard, d->c64, key, (mods & PF_MOD_REPEAT) != 0);
}

void df_view_state_c64_joystick_port(const df_view_state* self, int32_t port)
{
	struct df_display_state* d = self->display;
	if (d == NULL || d->c64 == NULL)
	{
		return;
	}
	c64_host_keys_release_all(&d->c64_keyboard, d->c64);
	c64_session_set_joystick_port(d->c64, (uint32_t)port);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
}

void df_view_state_change_tracks(const df_view_state* self, int32_t video_track, int32_t audio_track)
{
	struct df_display_state* d = self->display;
	if (d == NULL || d->session == NULL || d->item1_key == 0)
	{
		return;
	}
	const df_item* item1 = df_listing_find(&self->listing, d->item1_key);
	if (item1 == NULL)
	{
		return;
	}

	const bool auto_play = df_av_session_is_playing(d->session);
	const double position = df_av_session_pos(d->session, (double)df_now_ms() / 1000.0);
	for (size_t i = 0; i < d->player_media_info.streams.count; ++i)
	{
		const df_av_stream_info* track = df_array_at(&d->player_media_info.streams, i);
		if (track->is_playing)
		{
			if (track->type == DF_AV_STREAM_VIDEO && video_track < 0)
			{
				video_track = track->index;
			}
			else if (track->type == DF_AV_STREAM_AUDIO && audio_track < 0)
			{
				audio_track = track->index;
			}
		}
	}
	df_av_player_close(self->player, d->session, NULL, NULL);
	df_av_session_release(d->session);
	d->session = NULL;

	df_view_state_open_av_session(self, d, item1, auto_play, video_track, audio_track, false, NULL, true, position);
}

void df_view_state_change_subtitles(const df_view_state* self, const df_subtitle_choice* choice)
{
	struct df_display_state* d = self->display;
	if (d == NULL || d->session == NULL || choice == NULL)
	{
		return;
	}
	d->has_subtitle_choice = true;
	d->subtitle_choice = *choice;

	df_view_state_change_tracks(self, -1, -1);
}

void df_view_state_change_audio_device(const df_view_state* self, dd_string id)
{
	if (self->player != NULL)
	{
		df_av_player_set_audio_device_id(self->player, id);
	}
}

/* ---- Grouping and sorting ------------------------------------------------------------------------------------ */

void df_view_state_toggle_group_order(df_view_state* self)
{
	static const df_group_by options[] = {
		DF_GROUP_BY_FILE_TYPE,    DF_GROUP_BY_SIZE,          DF_GROUP_BY_EXTENSION,    DF_GROUP_BY_LOCATION,
		DF_GROUP_BY_RATING_LABEL, DF_GROUP_BY_DATE_ORIGINAL, DF_GROUP_BY_DATE_CREATED, DF_GROUP_BY_DATE_MODIFIED,
		DF_GROUP_BY_CAMERA,       DF_GROUP_BY_RESOLUTION,    DF_GROUP_BY_ASPECT_RATIO, DF_GROUP_BY_ALBUM_SHOW,
		DF_GROUP_BY_YEAR,         DF_GROUP_BY_ARTIST,        DF_GROUP_BY_GENRE,        DF_GROUP_BY_FOLDER,
		DF_GROUP_BY_PRESENCE,
	};
	const size_t count = sizeof options / sizeof options[0];
	for (size_t i = 0; i < count; ++i)
	{
		if (self->group_order == options[i])
		{
			df_view_state_set_group_order(self, true, options[(i + 1) % count], true, self->sort_order);
			return;
		}
	}
	df_view_state_set_group_order(self, true, DF_GROUP_BY_FILE_TYPE, true, self->sort_order);
}

void df_view_state_set_group_order(df_view_state* self, bool has_group, df_group_by group, bool has_order,
                                   df_sort_by order)
{
	bool changed = false;
	const bool is_currently_shuffle = self->group_order == DF_GROUP_BY_SHUFFLE;

	if (has_order)
	{
		for (size_t i = 0; i < self->detail_choices.count; ++i)
		{
			df_detail_choice_entry* e = (df_detail_choice_entry*)df_array_at(&self->detail_choices, i);
			if (e->choice.sort_column >= 0)
			{
				e->choice.sort_column = -1;
				changed = true;
			}
		}
	}

	if (has_order && (self->sort_order != order || is_currently_shuffle))
	{
		self->sort_order = order;
		if (is_currently_shuffle)
		{
			self->group_order = DF_GROUP_BY_FILE_TYPE;
		}
		changed = true;
	}

	if (has_group && self->group_order != group)
	{
		self->group_order = group;
		changed = true;
	}

	if (changed)
	{
		++self->group_title_generation;
		if (has_group && group == DF_GROUP_BY_SHUFFLE)
		{
			df_item_set_shuffle(&self->search_items);
		}
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT |
		                         DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_APP_LAYOUT);
	}
}

static size_t find_detail_choice_index(const df_view_state* self, const df_group_key* key, df_group_by grouping)
{
	for (size_t i = 0; i < self->detail_choices.count; ++i)
	{
		const df_detail_choice_entry* e = df_array_at(&self->detail_choices, i);
		if (e->grouping == grouping && df_group_key_cmp(&e->key, key) == 0)
		{
			return i;
		}
	}
	return self->detail_choices.count;
}

static df_detail_choice_entry* find_or_add_detail_choice(df_view_state* self, const df_group_key* key)
{
	const df_group_by grouping = df_view_state_effective_group_order(self);
	const size_t i = find_detail_choice_index(self, key, grouping);
	if (i < self->detail_choices.count)
	{
		return df_array_at(&self->detail_choices, i);
	}
	df_detail_choice_entry* e = (df_detail_choice_entry*)df_array_push(&self->detail_choices);
	if (e != NULL)
	{
		e->key = *key;
		e->grouping = grouping;
		e->choice.sort_column = -1;
		e->choice.ascending = true;
	}
	return e;
}

const df_detail_group_choice* df_view_state_detail_choice(const df_view_state* self, const df_group_key* key)
{
	const size_t i = find_detail_choice_index(self, key, df_view_state_effective_group_order(self));
	const df_detail_choice_entry* e = i < self->detail_choices.count ? df_array_at(&self->detail_choices, i) : NULL;
	return e != NULL ? &e->choice : NULL;
}

dd_status df_view_state_set_group_display(df_view_state* self, df_item_group* group, df_item_group_display display)
{
	df_detail_choice_entry* e = find_or_add_detail_choice(self, &group->key);
	if (e == NULL)
	{
		return DD_NO_MEMORY;
	}
	e->choice.has_display = true;
	e->choice.display = display;
	group->display = display;
	return DD_OK;
}

void df_view_state_sort_detail_group(df_view_state* self, const df_group_key* key, df_detail_column column,
                                     bool first_ascending)
{
	df_detail_choice_entry* e = find_or_add_detail_choice(self, key);
	if (e == NULL)
	{
		return;
	}
	const int32_t col = (int32_t)column;
	if (e->choice.sort_column != col)
	{
		e->choice.sort_column = col;
		e->choice.ascending = first_ascending;
	}
	else if (e->choice.ascending == first_ascending)
	{
		e->choice.ascending = !first_ascending;
	}
	else
	{
		e->choice.sort_column = -1;
		e->choice.ascending = true;
	}
	self->hold_items_scroll = true;
	df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT | DF_VIEW_INVALID_VIEW_LAYOUT |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

bool df_view_state_take_items_scroll_hold(df_view_state* self)
{
	const bool held = self->hold_items_scroll;
	self->hold_items_scroll = false;
	return held;
}

void df_view_state_size_detail_column(df_view_state* self, const df_group_key* key, df_detail_column column,
                                      double logical_width)
{
	df_detail_choice_entry* e = find_or_add_detail_choice(self, key);
	if (e == NULL)
	{
		return;
	}
	const size_t idx = (size_t)column;
	if (idx < DF_DETAIL_COLUMN_COUNT)
	{
		const double clamped = logical_width > 0.0 ? logical_width : 0.0;
		if (e->choice.widths[idx] == clamped)
		{
			return;
		}
		e->choice.widths[idx] = clamped;
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT);
	}
}

/* ---- Listing, selection, focus ------------------------------------------------------------------------------- */

void df_view_state_set_item_selected(df_item* item, bool selected)
{
	if (selected)
	{
		item->ui_state |= UI_ITEM_SELECTED;
	}
	else
	{
		item->ui_state &= (uint8_t)(~UI_ITEM_SELECTED);
	}
}

const df_encoded_image* df_view_state_first_selected_thumb(const df_view_state* self)
{
	const df_encoded_image* result = NULL;
	for (size_t pos = 0; pos < self->listing.order.count; ++pos)
	{
		const df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL && (item->flags & DF_ITEM_HAS_THUMBNAIL) != 0 && (item->ui_state & UI_ITEM_SELECTED) != 0)
		{
			result = df_item_thumbnail(item);
		}
	}
	return result;
}

void df_view_state_set_edit_item(df_view_state* self, const df_item* item)
{
	const df_index_folder* previous = self->has_edit_item_snapshot ? self->edit_item_snapshot.folder : NULL;
	if (item != NULL)
	{
		(void)df_index_folder_retain(item->folder);
		self->edit_item_key = item->key;
		self->edit_item_snapshot = *item;
		self->has_edit_item_snapshot = true;
	}
	else
	{
		self->edit_item_key = 0;
		memset(&self->edit_item_snapshot, 0, sizeof self->edit_item_snapshot);
		self->has_edit_item_snapshot = false;
	}
	df_index_folder_release(previous);
}

const df_item* df_view_state_edit_item(const df_view_state* self)
{
	if (!self->has_edit_item_snapshot)
	{
		return NULL;
	}
	const df_item* listed = df_listing_find(&self->listing, self->edit_item_key);
	return listed != NULL ? listed : &self->edit_item_snapshot;
}

dd_status df_view_state_existing_items(const df_view_state* self, df_array* out_items)
{
	const df_item* edited = df_view_state_edit_item(self);
	if (edited != NULL)
	{
		df_item* slot = (df_item*)df_array_push(out_items);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = *edited;
	}
	for (size_t i = 0; i < self->search_items.items.count; ++i)
	{
		const df_item* item = df_item_set_at(&self->search_items, i);
		df_item* slot = (df_item*)df_array_push(out_items);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = *item;
	}
	return DD_OK;
}

static bool paths_contain(dd_view_string paths, dd_string path)
{
	for (size_t i = 0; i < paths.len; ++i)
	{
		if (df_text_ieq(paths.p[i], path))
		{
			return true;
		}
	}
	return false;
}

void df_view_state_append_items(df_view_state* self, df_item_set* items, dd_view_string selection, bool is_first,
                                bool is_complete)
{
	(void)is_first;
	df_item_set select_list;
	df_item_set_init(&select_list);

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = df_item_set_at(items, i);
		if (selection.len == 0)
		{
			if ((item->ui_state & UI_ITEM_SELECTED) != 0)
			{
				(void)df_item_set_add(&select_list, item);
			}
		}
		else
		{
			char buf[DF_PATH_CAP];
			const dd_string path = df_item_path(item, dd_slice_of(buf, sizeof buf));
			if (paths_contain(selection, path))
			{
				(void)df_item_set_add(&select_list, item);
			}
		}
	}

	if (self->focus_key != 0 && !df_item_set_contains_key(items, self->focus_key))
	{
		self->focus_key = 0;
	}
	if (self->selection_anchor_key != 0 && !df_item_set_contains_key(items, self->selection_anchor_key))
	{
		self->selection_anchor_key = 0;
	}
	if (self->pin_item_key != 0 && !df_item_set_contains_key(items, self->pin_item_key))
	{
		self->pin_item_key = 0;
	}

	self->summary_total = df_item_set_summary(items);
	df_item_set_free(&self->search_items);
	self->search_items = *items;
	df_item_set_init(items);

	df_view_state_update_item_groups(self);
	df_view_state_select_items(self, &select_list, DF_SELECT_REPLACE);
	df_view_state_update_selection(self);
	if (is_complete)
	{
		df_view_state_refresh_visits(self);
	}

	if (is_complete && selection.len > 0 && !df_item_set_is_empty(&select_list))
	{
		df_frame_invalidate_view(DF_VIEW_INVALID_FOCUS_ITEM_VISIBLE);
	}
	df_item_set_free(&select_list);

	const struct df_display_state* d = self->display;
	if (d != NULL)
	{
		if (d->selected_texture1 != NULL && d->item1_key != 0)
		{
			df_texture_state_refresh(d->selected_texture1, df_listing_find(&self->listing, d->item1_key));
		}
		if (d->selected_texture2 != NULL && d->item2_key != 0)
		{
			df_texture_state_refresh(d->selected_texture2, df_listing_find(&self->listing, d->item2_key));
		}
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE);
}

void df_view_state_remove_items(df_view_state* self, const df_item_set* gone, uint64_t next_key)
{
	df_item_set remaining;
	df_item_set_init(&remaining);

	for (size_t i = 0; i < self->search_items.items.count; ++i)
	{
		const df_item* item = df_item_set_at(&self->search_items, i);
		if (!df_item_set_contains_key(gone, item->key))
		{
			(void)df_item_set_add(&remaining, item);
		}
	}

	if (remaining.items.count == self->search_items.items.count)
	{
		df_item_set_free(&remaining);
		return;
	}

	for (size_t i = 0; i < gone->items.count; ++i)
	{
		const df_item* g = df_item_set_at(gone, i);
		df_item* listed = df_listing_find(&self->listing, g->key);
		if (listed != NULL)
		{
			df_view_state_set_item_selected(listed, false);
		}
	}

	const uint64_t previous_focus = self->focus_key;
	if (self->focus_key != 0 && df_item_set_contains_key(gone, self->focus_key))
	{
		self->focus_key = 0;
	}
	if (self->selection_anchor_key != 0 && df_item_set_contains_key(gone, self->selection_anchor_key))
	{
		self->selection_anchor_key = 0;
	}
	if (self->pin_item_key != 0 && df_item_set_contains_key(gone, self->pin_item_key))
	{
		self->pin_item_key = 0;
	}
	if (self->hover_key != 0 && df_item_set_contains_key(gone, self->hover_key))
	{
		self->hover_key = 0;
	}

	self->summary_total = df_item_set_summary(&remaining);
	df_item_set_free(&self->search_items);
	self->search_items = remaining;
	df_view_state_update_item_groups(self);
	df_view_state_refresh_visits(self);

	if (next_key != 0 && !df_item_set_contains_key(gone, next_key) && df_view_state_is_item_displayed(self, next_key))
	{
		df_view_state_select_item(self, next_key, false, false, false);
		df_frame_invalidate_view(DF_VIEW_INVALID_FOCUS_ITEM_VISIBLE);
	}
	else if (self->focus_key != previous_focus)
	{
		const df_group_and_item first = df_view_state_first_selected(self);
		self->focus_key = first.item != NULL ? first.item->key : 0;
		df_frame_item_focus_changed(self->focus_key, previous_focus);
	}

	df_view_state_update_selection(self);
	df_frame_invalidate_view(DF_VIEW_INVALID_GROUP_LAYOUT_COMPLETE);
}

bool df_view_state_displays_one_of(const df_view_state* self, const df_item_set* items)
{
	const struct df_display_state* d = self->display;
	return d != NULL && d->item1_key != 0 && df_item_set_contains_key(items, d->item1_key);
}

bool df_view_state_update_selection(df_view_state* self)
{
	df_item_set selected;
	df_item_set_init(&selected);

	for (size_t pos = 0; pos < self->listing.order.count; ++pos)
	{
		const df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL && (item->ui_state & UI_ITEM_SELECTED) != 0)
		{
			(void)df_item_set_add(&selected, item);
		}
	}

	if (self->pin_item_key != 0)
	{
		const df_item* pin = df_listing_find(&self->listing, self->pin_item_key);
		if (pin == NULL || (pin->ui_state & UI_ITEM_SELECTED) == 0)
		{
			self->pin_item_key = 0;
			df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
		}
	}

	const bool changed = !df_item_set_eq(&self->selected, &selected);
	if (changed)
	{
		df_item_set_free(&self->selected);
		self->selected = selected;
		++self->selection_generation;
		df_view_state_load_display_state(self);
	}
	else
	{
		df_item_set_free(&selected);
	}
	return changed;
}

df_item* df_view_state_find_displayed_item_by_name(const df_view_state* self, dd_string file_name)
{
	for (size_t pos = 0; pos < self->listing.order.count; ++pos)
	{
		df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL && df_text_ieq(item->name, file_name))
		{
			return item;
		}
	}
	return NULL;
}

df_item* df_view_state_find_displayed_item_by_path(const df_view_state* self, dd_string path)
{
	for (size_t pos = 0; pos < self->listing.order.count; ++pos)
	{
		df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL)
		{
			char buf[DF_PATH_CAP];
			if (df_text_ieq(df_item_path(item, dd_slice_of(buf, sizeof buf)), path))
			{
				return item;
			}
		}
	}
	return NULL;
}

bool df_view_state_select_by_name(df_view_state* self, dd_string file_name, bool toggle)
{
	const df_item* item = df_view_state_find_displayed_item_by_name(self, file_name);
	if (item != NULL)
	{
		df_view_state_select_item(self, item->key, toggle, false, false);
		return true;
	}
	return false;
}

bool df_view_state_is_item_displayed(const df_view_state* self, uint64_t item_key)
{
	for (size_t pos = 0; pos < self->listing.order.count; ++pos)
	{
		const df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL && item->key == item_key)
		{
			return true;
		}
	}
	return false;
}

df_group_and_item df_view_state_first_selected(const df_view_state* self)
{
	df_group_and_item res = {NULL, NULL};
	for (size_t g = 0; g < self->listing.groups.count; ++g)
	{
		const df_item_group* grp = (const df_item_group*)df_array_at(&self->listing.groups, g);
		for (uint32_t k = 0; k < grp->count; ++k)
		{
			df_item* item = df_listing_at_order(&self->listing, (size_t)grp->first + k);
			if (item != NULL && (item->ui_state & UI_ITEM_SELECTED) != 0)
			{
				res.group = grp;
				res.item = item;
				return res;
			}
		}
	}
	return res;
}

df_group_and_item df_view_state_selected_item_group(const df_view_state* self)
{
	if (self->focus_key != 0)
	{
		for (size_t g = 0; g < self->listing.groups.count; ++g)
		{
			const df_item_group* grp = (const df_item_group*)df_array_at(&self->listing.groups, g);
			for (uint32_t k = 0; k < grp->count; ++k)
			{
				df_item* item = df_listing_at_order(&self->listing, (size_t)grp->first + k);
				if (item != NULL && item->key == self->focus_key)
				{
					df_group_and_item res = {grp, item};
					return res;
				}
			}
		}
	}
	return df_view_state_first_selected(self);
}

void df_view_state_select_item(df_view_state* self, uint64_t item_key, bool toggle, bool extend,
                               bool continue_slideshow)
{
	if (item_key == 0 || !df_view_state_is_item_displayed(self, item_key))
	{
		return;
	}

	if (extend)
	{
		uint64_t anchor_key = self->selection_anchor_key;
		if (anchor_key == 0 || !df_view_state_is_item_displayed(self, anchor_key))
		{
			anchor_key = self->focus_key;
		}
		if (anchor_key == 0 || !df_view_state_is_item_displayed(self, anchor_key))
		{
			anchor_key = item_key;
		}
		self->selection_anchor_key = anchor_key;

		uint64_t start_key = 0;
		uint64_t end_key = 0;
		for (size_t pos = 0; pos < self->listing.order.count; ++pos)
		{
			const df_item* i = df_listing_at_order(&self->listing, pos);
			if (i != NULL && (i->key == anchor_key || i->key == item_key))
			{
				if (start_key == 0)
				{
					start_key = i->key;
				}
				end_key = i->key;
			}
		}

		bool is_selecting = false;
		bool is_end = false;
		for (size_t pos = 0; pos < self->listing.order.count; ++pos)
		{
			df_item* i = df_listing_at_order(&self->listing, pos);
			if (i == NULL)
			{
				continue;
			}
			if (i->key == start_key)
			{
				is_selecting = true;
			}
			if (is_selecting && !is_end)
			{
				df_view_state_set_item_selected(i, true);
			}
			else if (!toggle && (i->ui_state & UI_ITEM_SELECTED) != 0)
			{
				df_view_state_set_item_selected(i, i->key == self->pin_item_key);
			}
			if (i->key == end_key)
			{
				is_end = true;
			}
		}
	}
	else if (toggle)
	{
		df_item* item = df_listing_find(&self->listing, item_key);
		if (item != NULL)
		{
			df_view_state_set_item_selected(item, (item->ui_state & UI_ITEM_SELECTED) == 0);
		}
	}
	else
	{
		for (size_t pos = 0; pos < self->listing.order.count; ++pos)
		{
			df_item* i = df_listing_at_order(&self->listing, pos);
			if (i == NULL)
			{
				continue;
			}
			if (i->key == item_key)
			{
				df_view_state_set_item_selected(i, true);
			}
			else if ((i->ui_state & UI_ITEM_SELECTED) != 0)
			{
				df_view_state_set_item_selected(i, i->key == self->pin_item_key);
			}
		}
	}

	if (!extend)
	{
		self->selection_anchor_key = item_key;
	}

	if (item_key != self->focus_key)
	{
		const uint64_t previous = self->focus_key;
		self->focus_key = item_key;
		df_frame_item_focus_changed(item_key, previous);
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_SELECTION_LIST);

	if (!continue_slideshow)
	{
		df_view_state_stop_slideshow(self);
	}
}

void df_view_state_select_items(df_view_state* self, const df_item_set* items_to_select, df_selection_mode mode)
{
	if (self == NULL || items_to_select == NULL || df_item_set_is_empty(items_to_select))
	{
		return;
	}
	if (mode == DF_SELECT_REPLACE)
	{
		for (size_t pos = 0; pos < self->listing.order.count; ++pos)
		{
			df_item* item = df_listing_at_order(&self->listing, pos);
			if (item != NULL)
			{
				df_view_state_set_item_selected(item, item->key == self->pin_item_key);
			}
		}
	}
	for (size_t i = 0; i < items_to_select->items.count; ++i)
	{
		const df_item* ref = df_item_set_at(items_to_select, i);
		df_item* item = df_listing_find(&self->listing, ref->key);
		if (item != NULL)
		{
			df_view_state_set_item_selected(item, mode != DF_SELECT_TOGGLE || self->pin_item_key == item->key ||
			                                          (item->ui_state & UI_ITEM_SELECTED) == 0);
		}
	}

	uint64_t new_focus = 0;
	if (!df_item_set_is_empty(items_to_select))
	{
		const uint64_t first_key = df_item_set_at(items_to_select, 0)->key;
		if (df_view_state_is_item_displayed(self, first_key))
		{
			new_focus = first_key;
		}
	}

	if (new_focus != self->focus_key)
	{
		const uint64_t previous = self->focus_key;
		self->focus_key = new_focus;
		df_frame_item_focus_changed(new_focus, previous);
	}

	self->selection_anchor_key = new_focus;
	df_frame_invalidate_view(DF_VIEW_INVALID_SELECTION_LIST);
}

void df_view_state_unselect_item(df_view_state* self, uint64_t item_key)
{
	df_item* item = df_listing_find(&self->listing, item_key);
	if (item != NULL)
	{
		df_view_state_set_item_selected(item, false);
	}

	const df_group_and_item f = df_view_state_first_selected(self);
	const uint64_t first_key = f.item != NULL ? f.item->key : 0;

	if (self->focus_key == item_key)
	{
		const uint64_t previous = self->focus_key;
		self->focus_key = first_key;
		df_frame_item_focus_changed(first_key, previous);
	}

	if (self->selection_anchor_key == item_key)
	{
		self->selection_anchor_key = self->focus_key;
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_SELECTION_LIST);
}

void df_view_state_hover_item(df_view_state* self, uint64_t item_key, bool is_hover)
{
	if (is_hover)
	{
		if (self->hover_key != item_key)
		{
			self->hover_key = item_key;
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
		}
	}
	else
	{
		if (self->hover_key == item_key)
		{
			self->hover_key = 0;
			df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_REDRAW);
		}
	}
}

void df_view_state_select_all(df_view_state* self)
{
	for (size_t pos = 0; pos < self->listing.order.count; ++pos)
	{
		df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL)
		{
			df_view_state_set_item_selected(item, true);
		}
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_SELECTION_LIST);
}

void df_view_state_select_nothing(df_view_state* self)
{
	for (size_t pos = 0; pos < self->listing.order.count; ++pos)
	{
		df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL)
		{
			df_view_state_set_item_selected(item, false);
		}
	}
	self->focus_key = 0;
	self->pin_item_key = 0;
	self->selection_anchor_key = 0;
	df_frame_invalidate_view(DF_VIEW_INVALID_SELECTION_LIST);
}

void df_view_state_select_inverse(df_view_state* self)
{
	for (size_t pos = 0; pos < self->listing.order.count; ++pos)
	{
		df_item* item = df_listing_at_order(&self->listing, pos);
		if (item != NULL)
		{
			df_view_state_set_item_selected(item, (item->ui_state & UI_ITEM_SELECTED) == 0);
		}
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_SELECTION_LIST);
}

void df_view_state_select_end(df_view_state* self, bool forward, bool toggle, bool extend)
{
	const df_item* item = df_view_state_end_item(self, forward);
	df_view_state_select_item(self, item != NULL ? item->key : 0, toggle, extend, false);
	df_view_state_stop_slideshow(self);
	df_frame_make_visible(self->focus_key);
}

void df_view_state_select_next(df_view_state* self, bool forward, bool toggle, bool extend)
{
	const df_item* item = df_view_state_next_item(self, forward);
	df_view_state_select_item(self, item != NULL ? item->key : 0, toggle, extend, false);
	df_view_state_stop_slideshow(self);
	df_frame_make_visible(self->focus_key);
}

void df_view_state_move_focus(df_view_state* self, uint64_t item_key)
{
	if (item_key == 0 || !df_view_state_is_item_displayed(self, item_key))
	{
		return;
	}
	df_view_state_stop_slideshow(self);

	if (item_key != self->focus_key)
	{
		const uint64_t previous = self->focus_key;
		self->focus_key = item_key;
		df_frame_item_focus_changed(item_key, previous);
		df_frame_invalidate_view(df_setting()->stop_at_ends
		                             ? (DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE)
		                             : DF_VIEW_INVALID_VIEW_REDRAW);
		df_frame_invalidate_view(DF_VIEW_INVALID_SELECTION_LIST);
	}
	df_frame_make_visible(item_key);
}

void df_view_state_focus_next(df_view_state* self, bool forward)
{
	const df_item* item = df_view_state_next_item(self, forward);
	df_view_state_move_focus(self, item != NULL ? item->key : 0);
}

void df_view_state_focus_end(df_view_state* self, bool forward)
{
	const df_item* item = df_view_state_end_item(self, forward);
	df_view_state_move_focus(self, item != NULL ? item->key : 0);
}

void df_view_state_toggle_focus(df_view_state* self)
{
	if (self->focus_key != 0 && df_view_state_is_item_displayed(self, self->focus_key))
	{
		df_view_state_select_item(self, self->focus_key, true, false, false);
	}
}

void df_view_state_select_next_media(df_view_state* self, bool forward)
{
	const df_item* next = df_view_state_next_media_item(self, forward, false);
	if (next != NULL)
	{
		df_view_state_select_item(self, next->key, false, false, false);
		df_view_state_stop_slideshow(self);
		df_frame_make_visible(self->focus_key);
	}
}

bool df_view_state_enter(df_view_state* self)
{
	if (df_item_set_is_empty(&self->selected))
	{
		df_view_state_select_next(self, true, false, false);
		(void)df_view_state_update_selection(self);
		return !df_item_set_is_empty(&self->selected);
	}
	if (df_item_set_count(&self->selected) == 1 && df_item_set_has_folders(&self->selected))
	{
		const df_item* folder = df_item_set_at(&self->selected, 0);
		df_view_state_open_item(self, folder->key);
		return true;
	}

	if (!df_item_set_has_folders(&self->selected))
	{
		bool all_media = true;
		for (size_t i = 0; i < self->selected.items.count; ++i)
		{
			const df_item* item = df_item_set_at(&self->selected, i);
			if (!df_file_type_is_media(item->ft))
			{
				all_media = false;
				break;
			}
		}

		if (all_media)
		{
			if (!self->is_full_screen)
			{
				df_frame_toggle_full_screen();
			}
			else
			{
				df_view_state_select_next(self, true, false, false);
			}
		}
		else
		{
			df_frame_invoke(DF_CMD_TOOL_OPEN_WITH);
		}
		return true;
	}

	return false;
}

/* ---- Missing view_state / movie / edit / results functions (L04) ---------------------------------------------- */

void df_movie_view_state_read_from_project(df_movie_view_state* self)
{
	LD_CHECK(df_is_ui_thread());
	if (self == NULL || self->project == NULL)
	{
		return;
	}
	self->youtube_short = df_movie_project_kind(self->project) == DF_MOVIE_KIND_YOUTUBE_SHORT;
	const df_movie_clip* clip = df_movie_project_current_clip(self->project);
	if (clip == NULL)
	{
		self->item_text[0] = '\0';
		self->stabilize = false;
		return;
	}
	(void)df_text_copy(dd_slice_of((uint8_t*)self->item_text, sizeof self->item_text), clip->text);
	self->stabilize = clip->stabilize;
	if (clip->is_photo || clip->is_text)
	{
		const int32_t tenths = (int32_t)floor(df_movie_clip_duration(clip) * 10.0 + 0.5);
		self->hold_tenths = df_clamp_i32(tenths, 1, 600);
	}
}

void df_edit_view_state_reset(df_edit_view_state* self, const df_item_metadata* md, ld_size dimensions,
                              dd_orientation orientation)
{
	(void)md;
	df_image_edits_init(&self->edits);
	self->straighten = 0.0;
	self->perspective_horizontal = 0.0;
	self->perspective_vertical = 0.0;
	df_edit_view_state_color_reset(self);
	self->preview_mode = false;
	df_edit_view_state_clear_av(self);
	self->edits.crop = df_edit_view_state_initial_crop(dimensions, orientation);
	self->original_edits = self->edits;
}

void df_view_state_display_language_changed(df_view_state* self)
{
	if (self != NULL)
	{
		++self->group_title_generation;
	}
}

bool df_view_state_has_selection(const df_view_state* self)
{
	return self != NULL && df_item_set_count(&self->selected) > 0;
}

const df_item_set* df_view_state_selected_items(const df_view_state* self)
{
	return self != NULL ? &self->selected : NULL;
}

bool df_view_state_has_gps(const df_view_state* self)
{
	if (self == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < df_item_set_count(&self->selected); ++i)
	{
		const df_item* item = df_item_set_at(&self->selected, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		if (md != NULL && df_gps_is_valid(md->coordinate))
		{
			return true;
		}
	}
	return false;
}

void df_view_state_open_gps_on_google_maps(const df_view_state* self)
{
	if (self == NULL)
	{
		return;
	}
	for (size_t i = 0; i < df_item_set_count(&self->selected); ++i)
	{
		const df_item* item = df_item_set_at(&self->selected, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		if (md != NULL && df_gps_is_valid(md->coordinate))
		{
			char url[256];
			const int n = snprintf(url, sizeof url, "https://www.google.com/maps/place/%f,%f", md->coordinate.latitude,
			                       md->coordinate.longitude);
			if (n > 0)
			{
				(void)sys_open_url(dd_string_make((const uint8_t*)url, (size_t)n), NULL);
			}
			return;
		}
	}
}

static int32_t cmp_dd_string_icmp(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	return txt_icmp(*(const dd_string*)a, *(const dd_string*)b);
}

static dd_string find_sibling_folder(dd_string current, bool is_forward, bool show_hidden)
{
	const dd_string parent = sys_path_folder(current);
	const dd_string name = sys_path_file_name(current);
	if (parent.len == 0 || name.len == 0)
	{
		return df_string_empty();
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 8192);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const dd_block* listing = NULL;
	dd_string result = df_string_empty();

	if (sys_listing_list(parent, show_hidden, &scratch, &pack, &listing, NULL) == DD_OK && listing != NULL)
	{
		size_t count = 0;
		const sys_entry* entries = sys_listing_entries(listing, &count);
		df_array peers;
		df_array_init(&peers, sizeof(dd_string));
		for (size_t i = 0; i < count; ++i)
		{
			if ((entries[i].flags & SYS_STATE_DIRECTORY) == 0)
			{
				continue;
			}
			dd_string* slot = (dd_string*)df_array_push(&peers);
			if (slot != NULL)
			{
				*slot = sys_listing_name(listing, &entries[i]);
			}
		}
		(void)df_array_sort(&peers, cmp_dd_string_icmp, NULL);

		size_t found = peers.count;
		for (size_t i = 0; i < peers.count; ++i)
		{
			const dd_string* peer = (const dd_string*)df_array_at(&peers, i);
			if (txt_icmp(name, *peer) == 0)
			{
				found = i;
				break;
			}
		}

		if (found < peers.count)
		{
			if (is_forward && found + 1 < peers.count)
			{
				const dd_string* next_name = (const dd_string*)df_array_at(&peers, found + 1);
				char buf[DF_PATH_CAP];
				result = df_intern(df_path_combine(parent, *next_name, dd_slice_of(buf, sizeof buf)));
			}
			else if (!is_forward && found > 0)
			{
				const dd_string* prev_name = (const dd_string*)df_array_at(&peers, found - 1);
				char buf[DF_PATH_CAP];
				result = df_intern(df_path_combine(parent, *prev_name, dd_slice_of(buf, sizeof buf)));
			}
		}
		df_array_free(&peers);
	}

	if (pack.allocated && listing != NULL)
	{
		dd_block_free(listing, df_alloc());
	}
	dd_arena_free(&scratch);
	return result;
}

typedef struct sibling_folders_msg
{
	df_view_state* state;
	df_sibling_folders found;
	dd_string folder;
	bool show_hidden;
} sibling_folders_msg;

static void sibling_folders_msg_release(void* block)
{
	sibling_folders_msg* msg = (sibling_folders_msg*)block;
	df_alloc()->free(df_alloc()->ctx, msg, sizeof(sibling_folders_msg));
}

static void sibling_folders_ui(void* block)
{
	sibling_folders_msg* msg = (sibling_folders_msg*)block;
	if (msg->state != NULL && df_search_eq(&msg->found.scope, &msg->state->search))
	{
		msg->state->sibling_folders = msg->found;
		df_frame_invalidate_view(DF_VIEW_INVALID_COMMAND_STATE);
	}
	sibling_folders_msg_release(msg);
}

static void sibling_folders_worker(void* block)
{
	sibling_folders_msg* msg = (sibling_folders_msg*)block;
	sys_path_state ps;
	if (sys_path_state_get(msg->folder, &ps, NULL) == DD_OK && ps.presence == SYS_PRESENCE_FOUND)
	{
		msg->found.next = find_sibling_folder(msg->folder, true, msg->show_hidden);
		msg->found.previous = find_sibling_folder(msg->folder, false, msg->show_hidden);
	}
	/* Refused, the result is released: the sibling folders stay empty. */
	(void)df_ui_post_owned(sibling_folders_ui, msg, sibling_folders_msg_release);
}

void df_view_state_refresh_sibling_folders(df_view_state* self)
{
	if (self == NULL)
	{
		return;
	}
	memset(&self->sibling_folders, 0, sizeof self->sibling_folders);
	df_search_init(&self->sibling_folders.scope);

	if (self->search.selector_count == 0)
	{
		return;
	}

	sibling_folders_msg* msg = (sibling_folders_msg*)df_alloc()->alloc(df_alloc()->ctx, sizeof(sibling_folders_msg));
	if (msg == NULL)
	{
		return;
	}
	memset(msg, 0, sizeof *msg);
	msg->state = self;
	msg->found.scope = self->search;
	msg->folder = self->search.selectors[0].folder;
	msg->show_hidden = df_setting()->show_hidden;

	/* Refused, the lookup is released: the sibling folders stay empty. */
	(void)df_async_post_owned(DF_QUEUE_SCAN_FOLDER, sibling_folders_worker, msg, sibling_folders_msg_release);
}

dd_status df_view_state_rename_item(df_view_state* self, uint64_t item_key, dd_string new_name, dd_error* err)
{
	if (self == NULL || item_key == 0 || new_name.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	df_item* item = df_listing_find(&self->listing, item_key);
	if (item == NULL)
	{
		return DD_NOT_FOUND;
	}

	char path_buf[DF_PATH_CAP];
	const dd_string from_file = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
	const dd_string from_folder = item->folder != NULL ? item->folder->path : df_string_empty();
	const bool is_folder = df_item_is_folder(item);

	const df_file_op_result res = df_item_rename(item, self->item_index, new_name);
	if (!df_file_op_result_success(&res))
	{
		if (err != NULL)
		{
			err->status = DD_IO;
			(void)df_text_copy(dd_slice_of((uint8_t*)err->text, sizeof err->text), dd_string_cstr(res.error_message));
		}
		return DD_IO;
	}

	dd_string changed[2];
	size_t changed_count = 0;

	if (is_folder)
	{
		const dd_string parent = sys_path_folder(from_folder);
		const dd_string to_folder = df_intern(
			df_path_combine(parent, item->name, dd_slice_of(path_buf, sizeof path_buf)));
		if (!dd_string_eq(from_folder, to_folder))
		{
			const df_folder_move fm = {from_folder, to_folder};
			df_view_state_move_changed_folders(self, (df_folder_move_view){&fm, 1});
		}
		if (parent.len > 0)
		{
			changed[changed_count++] = parent;
		}
		if (to_folder.len > 0)
		{
			changed[changed_count++] = to_folder;
		}
	}
	else
	{
		const dd_string to_file = df_intern(df_item_path(item, dd_slice_of(path_buf, sizeof path_buf)));
		if (!dd_string_eq(from_file, to_file))
		{
			df_view_state_move_changed_files(self, (dd_view_string){&from_file, 1}, (dd_view_string){&to_file, 1});
			df_view_state_record_change(self, DF_ICON_RENAME, df_tt(DF_T_COMMAND_RENAME),
			                            (dd_view_string){&to_file, 1});
		}
		if (item->folder != NULL && item->folder->path.len > 0)
		{
			changed[changed_count++] = item->folder->path;
		}
	}

	if (changed_count > 0 && self->item_index != NULL)
	{
		df_index_state_queue_validate_changed_folders(self->item_index, (dd_view_string){changed, changed_count});
	}

	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_GROUP_LAYOUT |
	                         DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_APP_LAYOUT);
	return DD_OK;
}

static void add_unique_folder(df_array* list, dd_string folder)
{
	if (folder.len == 0)
	{
		return;
	}
	const dd_string interned = df_intern(folder);
	for (size_t i = 0; i < list->count; ++i)
	{
		if (df_text_ieq(*(const dd_string*)df_array_at(list, i), interned))
		{
			return;
		}
	}
	dd_string* slot = (dd_string*)df_array_push(list);
	if (slot != NULL)
	{
		*slot = interned;
	}
}

typedef struct copy_dir_pair
{
	dd_string src;
	dd_string dst;
} copy_dir_pair;

typedef struct selection_transfer_paths
{
	char canonical[DF_PATH_CAP];
	char destination[DF_PATH_CAP];
	char child_src[DF_PATH_CAP];
	char child_dst[DF_PATH_CAP];
} selection_transfer_paths;

static dd_status copy_folder_tree(dd_string src_root, dd_string dst_root, const sys_transfer_options* opts,
                                  dd_arena* scratch, df_array* made_files, dd_error* err,
                                  selection_transfer_paths* paths)
{
	df_array stack;
	df_array_init(&stack, sizeof(copy_dir_pair));
	copy_dir_pair* first = (copy_dir_pair*)df_array_push(&stack);
	if (first == NULL)
	{
		df_array_free(&stack);
		return DD_NO_MEMORY;
	}
	first->src = df_intern(src_root);
	first->dst = df_intern(dst_root);

	dd_status status = DD_OK;
	while (stack.count > 0 && status == DD_OK)
	{
		const copy_dir_pair pair = *(const copy_dir_pair*)df_array_at(&stack, stack.count - 1);
		--stack.count;

		status = opts->fail_if_exists ? sys_dir_create(pair.dst, err) : sys_dir_create_chain(pair.dst, err);
		if (status != DD_OK)
		{
			break;
		}

		sys_dir_iter it;
		memset(&it, 0, sizeof it);
		status = sys_dir_open(pair.src, &it, err);
		if (status != DD_OK)
		{
			break;
		}

		sys_dir_entry entries[16];
		uint8_t names_buf[4096];
		size_t got = 0;
		while (status == DD_OK)
		{
			status = sys_dir_next(&it, (sys_dir_entries){entries, 16}, dd_slice_of(names_buf, sizeof names_buf), &got,
			                      err);
			if (status != DD_OK || got == 0)
			{
				break;
			}
			for (size_t i = 0; i < got; ++i)
			{
				const dd_string child_src = df_path_combine(pair.src, entries[i].name,
				                                            dd_slice_of(paths->child_src, sizeof paths->child_src));
				const dd_string child_dst = df_path_combine(pair.dst, entries[i].name,
				                                            dd_slice_of(paths->child_dst, sizeof paths->child_dst));

				if (entries[i].info.kind == SYS_KIND_DIRECTORY)
				{
					copy_dir_pair* sub = (copy_dir_pair*)df_array_push(&stack);
					if (sub == NULL)
					{
						status = DD_NO_MEMORY;
						break;
					}
					sub->src = df_intern(child_src);
					sub->dst = df_intern(child_dst);
				}
				else
				{
					sys_transfer_result tr;
					status = sys_copy_file(child_src, child_dst, opts, scratch, &tr, err);
					if (status != DD_OK)
					{
						break;
					}
					if (tr.cancelled)
					{
						status = DD_CANCELLED;
						break;
					}
					dd_string* slot = (dd_string*)df_array_push(made_files);
					if (slot != NULL)
					{
						*slot = df_intern(child_dst);
					}
				}
			}
		}
		sys_dir_close(&it);
	}

	df_array_free(&stack);
	return status;
}

static dd_status check_drop_destinations(dd_string dest, const df_array* files, const df_array* folders, dd_error* err)
{
	df_hash names;
	df_hash_init(&names);
	dd_status status = DD_OK;
	const df_array* sources[] = {files, folders};
	for (size_t group = 0; group < sizeof sources / sizeof sources[0] && status == DD_OK; ++group)
	{
		for (size_t i = 0; i < sources[group]->count && status == DD_OK; ++i)
		{
			const dd_string from = *(const dd_string*)df_array_at(sources[group], i);
			char canonical_buf[DF_PATH_CAP];
			dd_string canonical;
			status = sys_path_canonical(from, dd_slice_of(canonical_buf, sizeof canonical_buf), &canonical, err);
			if (status != DD_OK)
			{
				break;
			}
			for (dd_string parent = dest; parent.len != 0;)
			{
				if (txt_icmp(canonical, parent) == 0)
				{
					status = dd_fail(err, DD_INVALID_ARGUMENT, df_cs("Cannot transfer an item into itself."));
					break;
				}
				const dd_string next = sys_path_folder(parent);
				if (next.len >= parent.len)
				{
					break;
				}
				parent = next;
			}
			if (status != DD_OK)
			{
				break;
			}
			char to_buf[DF_PATH_CAP];
			const dd_string to = df_path_combine(dest, sys_path_file_name(from), dd_slice_of(to_buf, sizeof to_buf));
			if (to.len == 0)
			{
				status = dd_fail(err, DD_LIMIT, df_cs("The destination path is too long."));
				break;
			}
			sys_file_info info;
			const uint64_t key = df_item_key(to);
			dd_error lookup;
			status = sys_path_info(to, &info, &lookup);
			if (status == DD_OK || (status == DD_NOT_FOUND && df_hash_get(&names, key, NULL)))
			{
				status = dd_fail(err, DD_EXISTS, df_cs("A destination already exists."));
			}
			else if (status == DD_NOT_FOUND)
			{
				status = df_hash_put(&names, key, 1);
			}
			else if (err != NULL)
			{
				*err = lookup;
			}
		}
	}
	df_hash_free(&names);
	return status;
}

static dd_status run_selection_transfer(dd_string dest, bool is_move, bool fail_if_exists, const df_array* files,
                                        const df_array* folders, df_array* made_files, df_array* made_folders,
                                        dd_error* err)
{
	dd_status status = DD_OK;
	const dd_allocator* alloc = df_alloc();
	selection_transfer_paths* const paths = dd_alloc(alloc, sizeof *paths);
	if (paths == NULL)
	{
		return dd_fail(err, DD_NO_MEMORY, df_cs("Could not allocate file transfer paths."));
	}
	const dd_slice_u8 to_buf = dd_slice_of(paths->destination, sizeof paths->destination);
	if (fail_if_exists)
	{
		dd_string canonical;
		status = sys_path_canonical(dest, dd_slice_of(paths->canonical, sizeof paths->canonical), &canonical, err);
		if (status == DD_OK)
		{
			dest = canonical;
			status = check_drop_destinations(dest, files, folders, err);
		}
	}
	if (status != DD_OK)
	{
		dd_free(alloc, paths, sizeof *paths);
		return status;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16384);
	sys_transfer_options opts;
	memset(&opts, 0, sizeof opts);
	opts.create_folders = !fail_if_exists;
	opts.fail_if_exists = fail_if_exists;

	for (size_t i = 0; i < files->count && status == DD_OK; ++i)
	{
		const dd_string from = *(const dd_string*)df_array_at(files, i);
		const dd_string to = df_path_combine(dest, sys_path_file_name(from), to_buf);
		sys_transfer_result tr;
		status = is_move ? sys_move_item(from, to, &opts, &scratch, &tr, err)
		                 : sys_copy_file(from, to, &opts, &scratch, &tr, err);
		if (status == DD_OK && tr.cancelled)
		{
			status = DD_CANCELLED;
		}
		if (status == DD_OK)
		{
			dd_string* slot = (dd_string*)df_array_push(made_files);
			if (slot != NULL)
			{
				*slot = df_intern(to);
			}
		}
	}

	for (size_t i = 0; i < folders->count && status == DD_OK; ++i)
	{
		const dd_string from = *(const dd_string*)df_array_at(folders, i);
		const dd_string to = df_path_combine(dest, sys_path_file_name(from), to_buf);
		if (is_move)
		{
			sys_transfer_result tr;
			status = sys_move_item(from, to, &opts, &scratch, &tr, err);
			if (status == DD_OK && tr.cancelled)
			{
				status = DD_CANCELLED;
			}
		}
		else
		{
			status = copy_folder_tree(from, to, &opts, &scratch, made_files, err, paths);
		}
		if (status == DD_OK)
		{
			dd_string* slot = (dd_string*)df_array_push(made_folders);
			if (slot != NULL)
			{
				*slot = df_intern(to);
			}
		}
	}
	dd_arena_free(&scratch);
	dd_free(alloc, paths, sizeof *paths);
	return status;
}

static void finish_selection_transfer(df_view_state* self, dd_string dest, bool is_move, bool show_results,
                                      const df_item_set* moved_items, uint64_t next_key, dd_status status,
                                      df_array files, df_array folders, df_array made_files, df_array made_folders)
{
	df_array sources;
	df_array_init(&sources, sizeof(dd_string));
	if (is_move && self->item_index != NULL)
	{
		for (size_t i = 0; i < files.count; ++i)
		{
			add_unique_folder(&sources, sys_path_folder(*(const dd_string*)df_array_at(&files, i)));
		}
		for (size_t i = 0; i < folders.count; ++i)
		{
			add_unique_folder(&sources, sys_path_folder(*(const dd_string*)df_array_at(&folders, i)));
		}
	}

	if (sources.count > 0)
	{
		df_index_state_queue_validate_changed_folders(self->item_index,
		                                              (dd_view_string){(const dd_string*)sources.p, sources.count});
	}

	if (status == DD_OK)
	{
		const bool pairs = files.count == made_files.count && folders.count == made_folders.count;
		if (is_move && pairs)
		{
			if (folders.count > 0)
			{
				df_array moved_folders;
				df_array_init(&moved_folders, sizeof(df_folder_move));
				for (size_t i = 0; i < folders.count; ++i)
				{
					df_folder_move* fm = (df_folder_move*)df_array_push(&moved_folders);
					if (fm != NULL)
					{
						fm->from = *(const dd_string*)df_array_at(&folders, i);
						fm->to = *(const dd_string*)df_array_at(&made_folders, i);
					}
				}
				const df_folder_move_view fmv = {(const df_folder_move*)moved_folders.p, moved_folders.count};
				if (self->item_index != NULL)
				{
					df_index_state_paths_moved_folders(self->item_index, fmv);
				}
				df_view_state_move_changed_folders(self, fmv);
				df_array_free(&moved_folders);
			}
			if (files.count > 0)
			{
				df_array moved_files;
				df_array_init(&moved_files, sizeof(df_folder_move));
				for (size_t i = 0; i < files.count; ++i)
				{
					df_folder_move* fm = (df_folder_move*)df_array_push(&moved_files);
					if (fm != NULL)
					{
						fm->from = *(const dd_string*)df_array_at(&files, i);
						fm->to = *(const dd_string*)df_array_at(&made_files, i);
					}
				}
				if (self->item_index != NULL)
				{
					df_index_state_paths_moved_files(self->item_index,
					                                 (df_folder_move_view){(const df_folder_move*)moved_files.p,
					                                                       moved_files.count});
				}
				df_view_state_move_changed_files(self, (dd_view_string){(const dd_string*)files.p, files.count},
				                                 (dd_view_string){(const dd_string*)made_files.p, made_files.count});
				df_array_free(&moved_files);
			}
		}

		df_view_state_record_change(self, is_move ? DF_ICON_MOVE_TO_FOLDER : DF_ICON_COPY_TO_FOLDER,
		                            df_tt(is_move ? DF_T_COMMAND_MOVE : DF_T_COMMAND_COPY),
		                            (dd_view_string){(const dd_string*)made_files.p, made_files.count});

		if (show_results && df_setting()->show_results)
		{
			df_search s;
			df_search_init(&s);
			const df_item_selector sel = df_item_selector_make(dest, false, df_cs(""));
			(void)df_search_add_selector(&s, &sel);
			(void)df_view_state_open(self, &s, (dd_view_string){(const dd_string*)made_files.p, made_files.count});
		}
		else if (is_move && moved_items != NULL)
		{
			df_view_state_remove_items(self, moved_items, next_key);
		}
	}
	df_array_free(&sources);
}

static dd_status selected_transfer_paths(const df_item_set* selection, df_array* files, df_array* folders)
{
	const dd_status status = df_item_set_file_paths(selection, true, files);
	return status == DD_OK ? df_item_set_folder_paths(selection, folders) : status;
}

typedef struct df_selection_transfer
{
	df_ui_parcel parcel; /* how the worker hands it back: a parcel cannot be refused */
	df_view_state* state;
	df_transfer_request request; /* dest interned */
	df_array files, folders, made_files, made_folders;
	df_item_set items;
	df_detach_file_handles detach;
	bool detached;             /* detach has begun: the transfer runs or has run */
	bool awaiting_answer;      /* request.ask has the question */
	bool posted;               /* the worker has handed it back by its parcel, which lies in it until delivered */
	size_t collisions;         /* counted by the worker when request.ask is set */
	dd_string first_collision; /* interned */
	dd_status status;
	dd_error error;
} df_selection_transfer;

/* Owned on the UI thread, with a worker borrowing it from each post until it posts the parcel, or until pool
   shutdown. */
static df_selection_transfer* active_transfer;

static df_selection_transfer* transfer_of(df_ui_parcel* parcel)
{
	return (df_selection_transfer*)((uint8_t*)parcel - offsetof(df_selection_transfer, parcel));
}

bool df_selection_transfer_pending(void)
{
	return active_transfer != NULL;
}

static void free_selection_transfer(df_selection_transfer* op)
{
	df_item_set_free(&op->items);
	df_array_free(&op->made_folders);
	df_array_free(&op->made_files);
	df_array_free(&op->folders);
	df_array_free(&op->files);
	dd_free(df_alloc(), op, sizeof *op);
}

/* Frees the transfer and tells its report. message may be the caller's. UI thread. */
static void end_transfer(df_selection_transfer* op, dd_status status, dd_string message)
{
	const df_transfer_request request = op->request;
	const dd_string title = df_tt(request.is_move ? DF_T_COMMAND_MOVE : DF_T_COMMAND_COPY);
	active_transfer = NULL;
	free_selection_transfer(op);
	if (request.report != NULL)
	{
		request.report(status, title, message);
	}
	else
	{
		df_frame_set_status(title, message);
	}
}

/* Ends a transfer before it ran: nothing was written, so nothing is read again. UI thread. */
static void end_unrun_transfer(df_selection_transfer* op, dd_status status)
{
	char message_buf[DF_LINE_CAP];
	const dd_string message = status == DD_CANCELLED
	                              ? df_tt(DF_T_TRANSFER_CANCELLED)
	                              : df_format1(df_tt(DF_T_ERROR_CREATE_FILE_FAILED_FMT), op->request.dest,
	                                           dd_slice_of(message_buf, sizeof message_buf));
	end_transfer(op, status, message);
}

static void finish_queued_transfer(df_ui_parcel* parcel)
{
	df_selection_transfer* op = transfer_of(parcel);
	if (op != active_transfer)
	{
		return; /* discarded at shutdown, which left it to the process's end */
	}
	op->posted = false;
	df_view_state* s = op->state;
	const df_transfer_request request = op->request;
	const dd_status status = op->status;
	const bool same_selection = df_item_set_eq(&op->items, &s->selected);
	const df_item* next = same_selection ? df_view_state_next_unselected_item(s) : NULL;
	const uint64_t next_key = next != NULL ? next->key : 0;
	if (status == DD_OK && request.is_move && df_view_state_displays_one_of(s, &op->items))
	{
		df_detach_file_handles_keep_display_closed(&op->detach);
	}
	df_detach_file_handles_end(&op->detach);
	op->detached = false;
	/* A failed transfer may still have written some items, so the destination and the sources are read again. */
	finish_selection_transfer(s, request.dest, request.is_move, request.show_results, &op->items, next_key, status,
	                          op->files, op->folders, op->made_files, op->made_folders);
	if (status == DD_OK && request.remember)
	{
		df_recent_state_add(&s->recent_folders, request.dest);
	}
	if (s->item_index != NULL)
	{
		df_index_state_queue_scan_folder(s->item_index, request.dest);
	}
	char message_buf[DF_LINE_CAP];
	const dd_slice_u8 message_out = dd_slice_of(message_buf, sizeof message_buf);
	const dd_string message = status == DD_OK             ? df_text_copy(message_out, request.dest)
	                          : op->error.text[0] != '\0' ? df_text_copy(message_out, df_cs(op->error.text))
	                          : status == DD_CANCELLED
	                              ? df_tt(DF_T_TRANSFER_CANCELLED)
	                              : df_format1(df_tt(DF_T_ERROR_CREATE_FILE_FAILED_FMT), request.dest, message_out);
	end_transfer(op, status, message);
}

void df_selection_transfer_discard_at_shutdown(void)
{
	df_selection_transfer* op = active_transfer;
	if (op == NULL)
	{
		return;
	}
	active_transfer = NULL;
	if (op->detached)
	{
		df_detach_file_handles_keep_display_closed(&op->detach);
		df_detach_file_handles_end(&op->detach);
		op->detached = false;
	}
	/* A posted transfer's parcel may lie parked, linked through it and never run with the window gone: freeing it
	   would leave the parked list pointing at freed memory, so it is left for the process's end. */
	if (!op->posted)
	{
		free_selection_transfer(op);
	}
}

static dd_status run_renaming_or_replacing_transfer(df_selection_transfer* op)
{
	const df_transfer_request* rq = &op->request;
	df_move_or_copy_result r = df_move_or_copy((dd_view_string){(const dd_string*)op->files.p, op->files.count},
	                                           (dd_view_string){(const dd_string*)op->folders.p, op->folders.count},
	                                           rq->dest, rq->is_move, rq->collisions == DF_COLLISION_REPLACE);
	df_array_free(&op->made_files);
	df_array_free(&op->made_folders);
	op->made_files = r.created_files;
	op->made_folders = r.created_folders;
	df_array_init(&r.created_files, sizeof(dd_string));
	df_array_init(&r.created_folders, sizeof(dd_string));
	const df_file_op_status code = r.op.code;
	const dd_status status = code == DF_FILE_OP_OK          ? DD_OK
	                         : code == DF_FILE_OP_CANCELLED ? DD_CANCELLED
	                                                        : dd_fail(&op->error, DD_IO, df_cs(r.op.error_message));
	df_move_or_copy_result_free(&r);
	return status;
}

static void run_queued_transfer(dd_view_u8 payload)
{
	df_selection_transfer* op = NULL;
	memcpy(&op, payload.p, sizeof op);
	op->status = op->request.collisions == DF_COLLISION_BLOCK_RUN
	                 ? run_selection_transfer(op->request.dest, op->request.is_move, true, &op->files, &op->folders,
	                                          &op->made_files, &op->made_folders, &op->error)
	                 : run_renaming_or_replacing_transfer(op);
	/* The worker's last touch: from here the transfer is the UI thread's again. */
	op->posted = true;
	df_ui_post_parcel(&op->parcel, finish_queued_transfer);
}

/* Detaches the display's file handles, which a move needs released, and hands the transfer to a worker. UI thread. */
static dd_status start_queued_transfer(df_selection_transfer* op)
{
	df_detach_file_handles_begin(&op->detach, op->state);
	op->detached = true;
	const dd_status status = df_async_post(DF_QUEUE_WORK, run_queued_transfer, DF_PAYLOAD(op));
	if (status != DD_OK)
	{
		df_detach_file_handles_end(&op->detach);
		op->detached = false;
	}
	return status;
}

static void counted_queued_transfer(df_ui_parcel* parcel)
{
	df_selection_transfer* op = transfer_of(parcel);
	if (op != active_transfer)
	{
		return; /* discarded at shutdown, which left it to the process's end */
	}
	op->posted = false;
	if (op->collisions == 0)
	{
		const dd_status status = start_queued_transfer(op);
		if (status != DD_OK)
		{
			end_unrun_transfer(op, status);
		}
		return;
	}
	op->awaiting_answer = true;
	/* Last: the answer may come before ask returns, and end the transfer. */
	op->request.ask(op->request.is_move, op->collisions, op->first_collision);
}

/* Reads the destination only: what would land on an existing item. */
static void count_queued_transfer(dd_view_u8 payload)
{
	df_selection_transfer* op = NULL;
	memcpy(&op, payload.p, sizeof op);
	op->collisions = df_transfer_collisions(op->request.dest,
	                                        (dd_view_string){(const dd_string*)op->files.p, op->files.count},
	                                        (dd_view_string){(const dd_string*)op->folders.p, op->folders.count},
	                                        &op->first_collision);
	op->posted = true;
	df_ui_post_parcel(&op->parcel, counted_queued_transfer);
}

dd_status df_selection_transfer_answer(df_collision_policy answer)
{
	df_selection_transfer* op = active_transfer;
	if (op == NULL || !op->awaiting_answer)
	{
		return DD_NOT_FOUND;
	}
	op->awaiting_answer = false;
	dd_status status = DD_CANCELLED;
	if (answer == DF_COLLISION_AUTO_RENAME || answer == DF_COLLISION_REPLACE)
	{
		op->request.collisions = answer;
		status = start_queued_transfer(op);
	}
	if (status != DD_OK)
	{
		end_unrun_transfer(op, status);
	}
	return DD_OK;
}

dd_status df_view_state_queue_selection_transfer(df_view_state* self, const df_transfer_request* request)
{
	if (self == NULL || request == NULL || request->dest.len == 0 || request->collisions == DF_COLLISION_SKIP)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (active_transfer != NULL)
	{
		return DD_EXISTS;
	}
	df_selection_transfer* op = dd_alloc(df_alloc(), sizeof *op);
	if (op == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(op, 0, sizeof *op);
	op->state = self;
	op->request = *request;
	op->request.dest = df_intern(request->dest);
	df_item_set_init(&op->items);
	df_array_init(&op->files, sizeof(dd_string));
	df_array_init(&op->folders, sizeof(dd_string));
	df_array_init(&op->made_files, sizeof(dd_string));
	df_array_init(&op->made_folders, sizeof(dd_string));
	dd_status status = op->request.dest.len == 0 ? DD_NO_MEMORY : df_item_set_copy(&op->items, &self->selected);
	if (status == DD_OK)
	{
		status = selected_transfer_paths(&op->items, &op->files, &op->folders);
	}
	if (status == DD_OK && op->files.count == 0 && op->folders.count == 0)
	{
		status = DD_NOT_FOUND;
	}
	if (status == DD_OK)
	{
		df_frame_set_status(df_tt(DF_T_PROCESSING_FILES), df_string_empty());
		active_transfer = op;
		status = op->request.ask != NULL ? df_async_post(DF_QUEUE_WORK, count_queued_transfer, DF_PAYLOAD(op))
		                                 : start_queued_transfer(op);
		if (status == DD_OK)
		{
			return DD_OK;
		}
		active_transfer = NULL;
	}
	free_selection_transfer(op);
	return status;
}
