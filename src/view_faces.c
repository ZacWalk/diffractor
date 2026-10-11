// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Faces view's people and inboxes, surname headings, review grid, pointer and keyboard selection,
// and visible crop queue. Review actions are in view_faces_actions.c. Owned by docs/faces.md#9-the-faces-view.

#include "view_faces.h"
#include "view_faces_actions.h"

#include "app.h"
#include "app_commands.h"
#include "app_text.h"
#include "files.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/text/wildcard.h"
#include "libdesktop/ui/window.h"
#include "model_index.h"
#include "model_location.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Control IDs --------------------------------------------------------------------------------------------- */

enum
{
	DF_FACES_ID_SPLIT = 1,
	DF_FACES_ID_PEOPLE_COL,
	DF_FACES_ID_PEOPLE_TITLE,
	DF_FACES_ID_PEOPLE_SUBTITLE,
	DF_FACES_ID_NO_MATCHES,
	DF_FACES_ID_CLEAR_FILTER,
	DF_FACES_ID_PEOPLE_LIST,
	DF_FACES_ID_FACES_COL,
	DF_FACES_ID_FACES_TITLE_BTN,
	DF_FACES_ID_FACES_TITLE_LBL,
	DF_FACES_ID_FACES_DETAIL,
	DF_FACES_ID_HEADER_LINK,
	DF_FACES_ID_TURN_ON_BOX,
	DF_FACES_ID_TURN_ON_TEXT,
	DF_FACES_ID_TURN_ON_BTN,
	DF_FACES_ID_EMPTY_MSG,
	DF_FACES_ID_FACES_SWITCH,
	DF_FACES_ID_FACES_TILES,
	DF_FACES_ID_REVIEW_LIST,

	DF_FACES_PANEL_ID_SCROLL = 99,
	DF_FACES_PANEL_ID_TITLE = 100,
	DF_FACES_PANEL_ID_HINT,
	DF_FACES_PANEL_ID_LEARNS,
	DF_FACES_PANEL_ID_PHOTOS,
	DF_FACES_PANEL_ID_VIDEOS,
	DF_FACES_PANEL_ID_PROGRESS,
	DF_FACES_PANEL_ID_PAUSE,
	DF_FACES_PANEL_ID_BACKUP_TITLE,
	DF_FACES_PANEL_ID_BACKUP_INFO,
	DF_FACES_PANEL_ID_EXPORT,
	DF_FACES_PANEL_ID_IMPORT,
	DF_FACES_PANEL_ID_PRIVACY,
	DF_FACES_PANEL_ID_BOOK,
	DF_FACES_PANEL_ID_DELETE,
	DF_FACES_PANEL_ID_ICON
};

enum
{
	DF_CROP_MAX_WORKERS = 2,
	DF_CROP_KEY_CAP = 512,
	DF_FACES_ROW_MAX = 4096,
	DF_PEOPLE_WIDTH = 208,
	DF_PEOPLE_MIN_WIDTH = 160
};

enum
{
	PEOPLE_PERSON,
	PEOPLE_CHILD,
	PEOPLE_SURNAME
};

/* ---- Crop queue & cache -------------------------------------------------------------------------------------- */

typedef struct df_crop_job_face
{
	dd_string key; /* interned */
	df_rectd area;
	uint32_t frame_ms;
} df_crop_job_face;

typedef struct df_crop_job
{
	dd_string path; /* interned */
	df_file_type_ref ft;
	int32_t edge;
	df_array faces; /* df_crop_job_face */
	bool whole_picture;
	bool video;
} df_crop_job;

typedef struct df_crop_result
{
	dd_string key;         /* interned */
	const df_image* image; /* retained */
} df_crop_result;

typedef struct df_crop_delivery
{
	uint64_t generation;
	int32_t edge;
	df_array results; /* df_crop_result, owned by delivery until UI handles it */
} df_crop_delivery;

typedef struct df_crop_cache_entry
{
	uint64_t key_hash;
	dd_string key;         /* interned */
	const df_image* image; /* retained */
	draw_texture_ref texture;
	int32_t requested_edge;
	bool near_view;
} df_crop_cache_entry;

typedef struct df_crop_queue_state
{
	sys_mutex rw;
	sys_mutex reading;
	df_array jobs;    /* df_crop_job */
	df_array cutting; /* dd_string (interned keys) */
	int32_t workers;
	uint64_t generation;
	bool initialized;
} df_crop_queue_state;

/* ---- Unknown order state ------------------------------------------------------------------------------------- */

typedef struct df_unknown_order
{
	df_hash place; /* face -> uint64_t position */
	df_hash run;   /* face -> uint64_t run_key */
	uint32_t next;
} df_unknown_order;

/* ---- View blocks --------------------------------------------------------------------------------------------- */

typedef struct df_faces_panel_block
{
	ui_view view;
	ui_scroll_state scroll;
	ui_box_state root;
	ui_box_state header;
	ui_canvas_state info_icon;
	ui_label_state title;
	ui_label_state hint;
	ui_label_state learns;
	ui_check_state photos;
	ui_check_state videos;
	ui_label_state progress;
	char progress_buf[DF_LINE_CAP];
	ui_button_state pause;
	char pause_buf[DF_NAME_CAP];
	df_text_id scan_action;
	ui_separator_state sep1;
	ui_label_state backup_title;
	ui_label_state backup_info;
	ui_button_state export_btn;
	ui_button_state import_btn;
	ui_label_state privacy;
	ui_label_state book;
	char book_buf[DF_LINE_CAP];
	ui_separator_state sep2;
	ui_button_state delete_btn;
} df_faces_panel_block;

typedef struct df_faces_view_block
{
	ui_view view;
	ui_split_state split;
	ui_box_state people_col;
	ui_label_state people_title;
	ui_label_state people_subtitle;
	ui_label_state no_matches;
	char people_message[DF_LINE_CAP];
	ui_button_state clear_filter;
	ui_list_state people_list;
	ui_box_state faces_col;
	ui_button_state faces_title_btn;
	char faces_title_buf[DF_NAME_CAP];
	ui_label_state faces_title_lbl;
	ui_label_state faces_detail;
	char faces_detail_buf[DF_LINE_CAP];
	ui_button_state header_link;
	char header_link_buf[DF_NAME_CAP];
	ui_box_state turn_on_box;
	ui_label_state turn_on_text;
	ui_button_state turn_on_btn;
	ui_label_state empty_msg;
	char empty_msg_buf[DF_LINE_CAP];
	ui_switch_state faces_switch;
	ui_tiles_state faces_tiles;
	char rename_buf[DF_NAME_CAP];
	uint8_t rename_undo[DF_NAME_CAP];
	ui_list_state review_list;
} df_faces_view_block;

/* ---- Module state -------------------------------------------------------------------------------------------- */

typedef struct df_view_faces_state
{
	df_faces_view_block block;
	df_faces_panel_block panel;
	df_view_state* state;
	bool active;
	ld_size extent;
	uint32_t tile_size;

	const df_faces_view_model* model;         /* retained */
	const df_faces_view_model* pending_model; /* retained */
	uint64_t model_request;
	bool building;
	bool build_again;
	bool holding_rows;
	bool rows_need_build;
	uint64_t book_generation;

	df_array rows;          /* df_face_row */
	df_array people_review; /* df_face_person_preview */
	df_array cells;         /* df_face_cell */
	df_array headings;      /* df_face_heading */
	df_array sections;      /* ui_section over cells for UI_TILES */
	uint64_t heading_base;  /* fresh action keys whenever a heading can acquire different faces */

	df_array selected_row_keys;  /* dd_string (interned) */
	dd_string focus_row_key;     /* interned */
	df_array selected_cell_keys; /* dd_string (interned) */
	dd_string focus_cell_key;    /* interned */

	df_array collapsed_surnames; /* dd_string (interned) */
	df_array filtered_collapsed; /* dd_string (interned) */
	char filter[DF_LINE_CAP];

	df_faces_scope scope;
	char faces_title[DF_NAME_CAP];
	char faces_detail[DF_LINE_CAP];
	char review_person[DF_NAME_CAP];
	char open_person[DF_NAME_CAP];
	bool has_open_face;
	uint32_t open_face;
	bool reveal_face;

	df_face_pane pane;
	df_unknown_order unknown_order;
	df_array moved; /* df_face_moved */
	bool combining;

	char title_buf[DF_LINE_CAP];
	char status_buf[DF_LINE_CAP];
	char selection_title[DF_LINE_CAP];
	char selection_detail[DF_LINE_CAP];
	char confirm_label[DF_NAME_CAP];
	char remove_label[DF_NAME_CAP];
	char delete_label[DF_NAME_CAP];

	df_array crops; /* df_crop_cache_entry */
	uint64_t crop_generation;

	dd_string test_anchor_key;
	float test_anchor_screen_y;
	float test_content_height;
	float test_viewport_height;
	df_crop_queue_state crop_queue;
	df_faces_shown preview_face;

	dd_string bubble_picture;     /* interned */
	dd_string bubble_picture_key; /* interned */
	int32_t bubble_picture_edge;
	bool has_bubble_frame_ms;
	uint32_t bubble_frame_ms;
	bool header_link_is_years;
} df_view_faces_state;

/* Defined, with its views' definitions, after them. */
static df_view_faces_state g_faces;

/* ---- Forward declarations ------------------------------------------------------------------------------------ */

static void request_crops(df_view_state* s);
static void build_rows_internal(df_view_state* s);
static void build_cells_internal(df_view_state* s, bool has_focus_face, uint32_t focus_face);
static void bind_collections(void);
static void update_bars_and_links(df_view_state* s);

/* ---- Small helpers ------------------------------------------------------------------------------------------- */

static dd_string format_count_pictures(uint32_t n, dd_slice_u8 out)
{
	return df_format_plural(DF_P_FACES_PICTURES_FMT, (int64_t)n, 0, out);
}

static dd_string format_count_faces(size_t n, dd_slice_u8 out)
{
	return df_format_plural(DF_P_FACES_COUNT_FMT, (int64_t)n, 0, out);
}

static dd_string format_count_hidden(size_t faces, size_t not_faces, dd_slice_u8 out)
{
	if (not_faces == 0)
	{
		return format_count_faces(faces, out);
	}
	char others_buf[DF_NAME_CAP];
	dd_string others = df_format_plural(DF_P_FACES_NOT_FACES_FMT, (int64_t)not_faces, 0,
	                                    dd_slice_of(others_buf, sizeof others_buf));
	if (faces == 0)
	{
		return df_text_copy(out, others);
	}
	char faces_buf[DF_NAME_CAP];
	dd_string fstr = format_count_faces(faces, dd_slice_of(faces_buf, sizeof faces_buf));
	int n = snprintf((char*)out.p, out.len, "%.*s \xC2\xB7 %.*s", (int)fstr.len, (const char*)fstr.p, (int)others.len,
	                 (const char*)others.p);
	if (n < 0 || (size_t)n >= out.len)
	{
		return df_text_of(dd_view_of(out.p, out.len));
	}
	return dd_string_make((const uint8_t*)out.p, (size_t)n);
}

static dd_string format_person_detail(const df_face_person* p, dd_slice_u8 out)
{
	char pic_buf[DF_NAME_CAP];
	dd_string detail = format_count_pictures(p->confirmed_pictures, dd_slice_of(pic_buf, sizeof pic_buf));
	if (p->suggested.count == 0)
	{
		return df_text_copy(out, detail);
	}
	char sug_buf[DF_NAME_CAP];
	dd_string sug = df_format_plural(DF_P_FACES_SUGGESTED_COUNT_FMT, (int64_t)p->suggested.count, 0,
	                                 dd_slice_of(sug_buf, sizeof sug_buf));
	int n = snprintf((char*)out.p, out.len, "%.*s \xC2\xB7 %.*s", (int)detail.len, (const char*)detail.p, (int)sug.len,
	                 (const char*)sug.p);
	if (n < 0 || (size_t)n >= out.len)
	{
		return df_text_of(dd_view_of(out.p, out.len));
	}
	return dd_string_make((const uint8_t*)out.p, (size_t)n);
}

static bool path_is_root(dd_string path)
{
	if (path.len == 0)
	{
		return false;
	}
	const dd_string folder = sys_path_folder(path);
	return folder.len == 0 || dd_string_eq(folder, path);
}

static bool is_east_asian(dd_string word)
{
	size_t i = 0;
	uint32_t c = word.len > 0 ? txt_utf8_pop(word, &i) : 0u;
	return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3040 && c <= 0x30FF) || (c >= 0x3400 && c <= 0x4DBF) ||
	       (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF);
}

static dd_string family_name(dd_string name, dd_slice_u8 out)
{
	dd_string words[32];
	size_t word_count = 0;
	size_t start = 0;
	while (start < name.len && word_count < 32)
	{
		while (start < name.len && (name.p[start] == ' ' || name.p[start] == '\t'))
		{
			++start;
		}
		if (start >= name.len)
		{
			break;
		}
		size_t end = start;
		while (end < name.len && name.p[end] != ' ' && name.p[end] != '\t')
		{
			++end;
		}
		words[word_count++] = dd_string_make(name.p + start, end - start);
		start = end + 1;
	}
	if (word_count < 2)
	{
		return df_string_empty();
	}
	if (is_east_asian(words[0]))
	{
		return df_text_copy(out, words[0]);
	}
	static const char* const suffixes[] = {"jr", "jr.", "sr", "sr.", "ii", "iii", "iv"};
	while (word_count > 1)
	{
		bool is_suffix = false;
		for (size_t k = 0; k < sizeof(suffixes) / sizeof(suffixes[0]); ++k)
		{
			if (df_text_ieq(words[word_count - 1], df_cs(suffixes[k])))
			{
				is_suffix = true;
				break;
			}
		}
		if (!is_suffix)
		{
			break;
		}
		--word_count;
	}
	if (word_count < 2)
	{
		return df_string_empty();
	}
	dd_string last = words[word_count - 1];
	while (last.len > 0 && last.p[last.len - 1] == ',')
	{
		--last.len;
	}
	return df_text_copy(out, last);
}

static bool string_array_contains_nocase(const df_array* arr, dd_string s)
{
	const dd_string* items = (const dd_string*)arr->p;
	for (size_t i = 0; i < arr->count; ++i)
	{
		if (df_text_ieq(items[i], s))
		{
			return true;
		}
	}
	return false;
}

static void string_array_add_nocase(df_array* arr, dd_string s)
{
	if (s.len == 0 || string_array_contains_nocase(arr, s))
	{
		return;
	}
	dd_string* slot = (dd_string*)df_array_push(arr);
	if (slot != NULL)
	{
		*slot = df_intern(s);
	}
}

static void string_array_remove_nocase(df_array* arr, dd_string s)
{
	const dd_string* items = (const dd_string*)arr->p;
	for (size_t i = 0; i < arr->count; ++i)
	{
		if (df_text_ieq(items[i], s))
		{
			df_array_remove(arr, i);
			return;
		}
	}
}

static bool u32_binary_search(const df_array* arr, uint32_t val)
{
	const uint32_t* p = (const uint32_t*)arr->p;
	size_t lo = 0;
	size_t hi = arr->count;
	while (lo < hi)
	{
		size_t mid = lo + (hi - lo) / 2;
		if (p[mid] < val)
		{
			lo = mid + 1;
		}
		else if (p[mid] > val)
		{
			hi = mid;
		}
		else
		{
			return true;
		}
	}
	return false;
}

static int32_t cmp_u32(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	uint32_t ua = *(const uint32_t*)a;
	uint32_t ub = *(const uint32_t*)b;
	return ua < ub ? -1 : (ua > ub ? 1 : 0);
}

/* ---- Shown & crop key ---------------------------------------------------------------------------------------- */

df_faces_shown df_faces_shown_of(const df_face_store* store, uint32_t face)
{
	df_faces_shown result;
	memset(&result, 0, sizeof result);
	const df_picture_run* run = df_face_store_run_of_face(store, face);
	const df_face_entry* entry = df_face_store_entry(store, face);
	result.has_face = true;
	result.face = face;
	result.path = df_interned_text(run->path);
	result.area = df_face_entry_bounds(entry);
	if (run->video)
	{
		result.has_frame_ms = true;
		result.frame_ms = entry->time_ms;
	}
	return result;
}

dd_string df_faces_crop_key(const df_faces_shown* s, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return df_string_empty();
	}
	int n;
	if (s->has_frame_ms)
	{
		n = snprintf((char*)out.p, out.len, "%.*s|%.4f,%.4f,%.4f,%.4f@%" PRIu32, (int)s->path.len,
		             (const char*)s->path.p, s->area.x, s->area.y, s->area.width, s->area.height, s->frame_ms);
	}
	else
	{
		n = snprintf((char*)out.p, out.len, "%.*s|%.4f,%.4f,%.4f,%.4f", (int)s->path.len, (const char*)s->path.p,
		             s->area.x, s->area.y, s->area.width, s->area.height);
	}
	if (n < 0 || (size_t)n >= out.len)
	{
		return df_text_of(dd_view_of(out.p, out.len));
	}
	return dd_string_make((const uint8_t*)out.p, (size_t)n);
}

/* ---- View model ---------------------------------------------------------------------------------------------- */

static void view_model_release(df_shared* s)
{
	df_faces_view_model* m = (df_faces_view_model*)s;
	df_face_store_release(m->store);
	df_overview_release(m->overview);
	df_faces_view_person* people = (df_faces_view_person*)m->people.p;
	for (size_t i = 0; i < m->people.count; ++i)
	{
		df_array_free(&people[i].named);
	}
	df_array_free(&m->people);
	df_array_free(&m->hidden_regions);
	df_array_free(&m->not_face_regions);
	df_array_free(&m->scoped_runs);
	df_array_free(&m->named_by_folder);
}

const df_faces_view_model* df_faces_view_model_retain(const df_faces_view_model* m)
{
	if (m == NULL)
	{
		return NULL;
	}
	LD_CHECK(m->shared.kind == DF_SHARED_FACES_VIEW_MODEL);
	return (const df_faces_view_model*)df_shared_retain(&m->shared);
}

void df_faces_view_model_release(const df_faces_view_model* m)
{
	if (m == NULL)
	{
		return;
	}
	LD_CHECK(m->shared.kind == DF_SHARED_FACES_VIEW_MODEL);
	df_shared_release(&m->shared);
}

const df_faces_view_person* df_faces_view_model_find_person(const df_faces_view_model* m, dd_string name)
{
	if (m == NULL)
	{
		return NULL;
	}
	const df_faces_view_person* p = (const df_faces_view_person*)m->people.p;
	for (size_t i = 0; i < m->people.count; ++i)
	{
		if (df_text_ieq(p[i].name, name))
		{
			return &p[i];
		}
	}
	return NULL;
}

bool df_faces_view_model_in_scope(const df_faces_view_model* m, uint32_t face)
{
	if (m == NULL)
	{
		return false;
	}
	if (df_faces_scope_is_empty(m->scope))
	{
		return true;
	}
	if (m->store == NULL || face >= df_face_store_face_count(m->store))
	{
		return false;
	}
	const uint32_t run = df_face_store_entry(m->store, face)->run;
	const uint8_t* flags = (const uint8_t*)m->scoped_runs.p;
	return run < m->scoped_runs.count && flags[run] != 0;
}

void df_faces_view_model_limit_to(df_faces_view_model* m, df_faces_scope to)
{
	m->scope.folder = to.folder.len > 0 ? df_intern(to.folder) : df_string_empty();
	df_array_clear(&m->scoped_runs);
	df_array_clear(&m->named_by_folder);
	if (df_faces_scope_is_empty(m->scope) || m->store == NULL)
	{
		return;
	}

	const uint32_t runs = df_face_store_run_count(m->store);
	const uint32_t model_id = df_faces_model_id();
	if (df_array_reserve(&m->scoped_runs, runs) != DD_OK)
	{
		return;
	}
	m->scoped_runs.count = runs;
	memset(m->scoped_runs.p, 0, runs);
	uint8_t* scoped = (uint8_t*)m->scoped_runs.p;

	df_array with_faces;
	df_array_init(&with_faces, sizeof(uint32_t));
	for (uint32_t r = 0; r < runs; ++r)
	{
		const df_picture_run* run = df_face_store_run(m->store, r);
		if (!df_picture_run_is_current(run) || !df_faces_scope_contains(m->scope, df_interned_text(run->path)))
		{
			continue;
		}
		scoped[r] = 1;
		if (run->model == model_id && df_faces_holds_faces(m->store, m->overview, run))
		{
			uint32_t* slot = (uint32_t*)df_array_push(&with_faces);
			if (slot != NULL)
			{
				*slot = r;
			}
		}
	}

	if (m->overview == NULL || path_is_root(m->scope.folder))
	{
		df_array_free(&with_faces);
		return;
	}

	const size_t items = with_faces.count;
	size_t groups = 0;
	df_hash held;
	df_hash_init(&held);

	const uint32_t* wf = (const uint32_t*)with_faces.p;
	for (size_t wi = 0; wi < with_faces.count; ++wi)
	{
		const uint32_t r = wf[wi];
		const df_picture_people pp = df_overview_find_picture_people(m->overview,
		                                                             df_interned_text(
																		 df_face_store_run(m->store, r)->path));
		if (pp.count == 0)
		{
			continue;
		}
		uint32_t counted[64];
		size_t counted_n = 0;
		const df_picture_person* entries = pp.p;
		for (size_t pi = 0; pi < pp.count; ++pi)
		{
			if (!entries[pi].confirmed)
			{
				continue;
			}
			bool seen = false;
			for (size_t ci = 0; ci < counted_n; ++ci)
			{
				if (counted[ci] == entries[pi].person)
				{
					seen = true;
					break;
				}
			}
			if (seen)
			{
				continue;
			}
			if (counted_n < 64)
			{
				counted[counted_n++] = entries[pi].person;
			}
			uint64_t key = (uint64_t)entries[pi].person + 1;
			uint64_t prev = 0;
			(void)df_hash_get(&held, key, &prev);
			(void)df_hash_put(&held, key, prev + 1);
		}
	}

	size_t hcur = 0;
	uint64_t hkey = 0;
	uint64_t hval = 0;
	while (df_hash_next(&held, &hcur, &hkey, &hval))
	{
		if (hval >= 3 && hval * 2 > items)
		{
			++groups;
		}
	}
	df_hash_free(&held);
	df_array_free(&with_faces);

	const df_array* list = df_overview_unknown_for_review(m->overview);
	const uint32_t* list_p = (const uint32_t*)list->p;
	const uint32_t* runs_p = (const uint32_t*)m->overview->unknown_runs.p;
	df_array group;
	df_array_init(&group, sizeof(uint32_t));
	size_t at = 0;
	for (size_t ri = 0; ri < m->overview->unknown_runs.count; ++ri)
	{
		const size_t length = runs_p[ri];
		const size_t end = at + length < list->count ? at + length : list->count;
		df_array faces;
		df_array_init(&faces, sizeof(uint32_t));
		df_hash pictures;
		df_hash_init(&pictures);
		for (size_t i = at; i < end; ++i)
		{
			if (!df_faces_view_model_in_scope(m, list_p[i]))
			{
				continue;
			}
			uint32_t* fslot = (uint32_t*)df_array_push(&faces);
			if (fslot != NULL)
			{
				*fslot = list_p[i];
			}
			(void)df_hash_put(&pictures, (uint64_t)df_face_store_entry(m->store, list_p[i])->run + 1, 1);
		}
		if (pictures.count >= 3 && pictures.count * 2 > items && ++groups == 1)
		{
			df_array_free(&group);
			group = faces;
			df_array_init(&faces, sizeof(uint32_t));
		}
		df_hash_free(&pictures);
		df_array_free(&faces);
		at = end;
	}

	if (groups == 1 && group.count > 0)
	{
		(void)df_array_sort(&group, cmp_u32, NULL);
		m->named_by_folder = group;
	}
	else
	{
		df_array_free(&group);
	}
}

typedef struct df_gathered_spelling
{
	dd_string text; /* interned */
	int32_t count;
} df_gathered_spelling;

typedef struct df_gathered_person
{
	dd_string canonical; /* interned */
	df_array spellings;  /* df_gathered_spelling */
	uint32_t pictures;
	df_array named; /* df_faces_shown */
} df_gathered_person;

typedef struct df_visit_pictures_ctx
{
	df_faces_view_model* model;
	df_face_book* book;
	const df_roster* roster;
	df_faces_cancel_fn* cancel;
	void* cancel_ctx;
	int32_t until_cancel_check;
	bool cancelled;
	df_array gathered; /* df_gathered_person */
	df_hash by_name;   /* nocase hash -> index in gathered */
	df_array regions_scratch;
	df_array marks_scratch;
	df_array matched_scratch;
} df_visit_pictures_ctx;

static df_gathered_person* gathered_get_or_add(df_visit_pictures_ctx* ctx, dd_string name)
{
	uint64_t key = df_hash_string_nocase(name);
	uint64_t idx = 0;
	if (df_hash_get(&ctx->by_name, key, &idx))
	{
		return (df_gathered_person*)df_array_at(&ctx->gathered, (size_t)idx);
	}
	idx = ctx->gathered.count;
	df_gathered_person* gp = (df_gathered_person*)df_array_push(&ctx->gathered);
	if (gp == NULL)
	{
		return NULL;
	}
	gp->canonical = df_intern(name);
	df_array_init(&gp->spellings, sizeof(df_gathered_spelling));
	df_array_init(&gp->named, sizeof(df_faces_shown));
	(void)df_hash_put(&ctx->by_name, key, idx);
	return gp;
}

static void gathered_add_spelling(df_gathered_person* gp, dd_string spelling)
{
	dd_string interned = df_intern(spelling);
	df_gathered_spelling* sp = (df_gathered_spelling*)gp->spellings.p;
	for (size_t i = 0; i < gp->spellings.count; ++i)
	{
		if (sp[i].text.p == interned.p && sp[i].text.len == interned.len)
		{
			++sp[i].count;
			return;
		}
	}
	df_gathered_spelling* slot = (df_gathered_spelling*)df_array_push(&gp->spellings);
	if (slot != NULL)
	{
		slot->text = interned;
		slot->count = 1;
	}
}

static void clear_marks_scratch(df_array* marks)
{
	for (size_t i = 0; i < marks->count; ++i)
	{
		df_face_mark_free((df_face_mark*)df_array_at(marks, i));
	}
	df_array_clear(marks);
}

static void visit_collection_picture(void* raw_ctx, dd_string path, const df_index_file* file, bool is_video)
{
	(void)is_video;
	df_visit_pictures_ctx* ctx = (df_visit_pictures_ctx*)raw_ctx;
	if (ctx->cancelled)
	{
		return;
	}
	if (--ctx->until_cancel_check == 0)
	{
		ctx->until_cancel_check = 1024;
		if (ctx->cancel != NULL && ctx->cancel(ctx->cancel_ctx))
		{
			ctx->cancelled = true;
			return;
		}
	}
	if (!file->has_metadata || df_interned_text(file->metadata.people).len == 0)
	{
		return;
	}

	const df_item_metadata* md = &file->metadata;
	uint32_t run_idx = 0;
	const bool has_run = ctx->model->store != NULL && df_face_store_find(ctx->model->store, path, &run_idx);

	df_array_clear(&ctx->regions_scratch);
	clear_marks_scratch(&ctx->marks_scratch);
	df_array_clear(&ctx->matched_scratch);

	(void)df_faces_unpack_regions(df_interned_text(md->face_regions), df_item_metadata_dimensions(md), md->orientation,
	                              &ctx->regions_scratch);
	const df_faces_named_region* regions = (const df_faces_named_region*)ctx->regions_scratch.p;
	const size_t region_count = ctx->regions_scratch.count;
	if (region_count > 0)
	{
		(void)df_face_book_marks(ctx->book, path, &ctx->marks_scratch);
	}

	uint32_t first_face = 0;
	if (has_run && region_count > 0)
	{
		const df_picture_run* found_run = df_face_store_run(ctx->model->store, run_idx);
		df_array found;
		df_array_init(&found, sizeof(df_faces_found_face));
		for (uint32_t i = 0; i < found_run->count; ++i)
		{
			df_faces_found_face* ff = (df_faces_found_face*)df_array_push(&found);
			if (ff != NULL)
			{
				ff->box = df_face_entry_bounds(df_face_store_entry(ctx->model->store, found_run->first + i));
			}
		}
		df_faces_named_region_view rv = {regions, region_count};
		df_faces_found_face_view fv = {(const df_faces_found_face*)found.p, found.count};
		(void)df_faces_match_regions(rv, fv, &ctx->matched_scratch);
		df_array_free(&found);
		first_face = found_run->first;
	}
	const int32_t* matched = (const int32_t*)ctx->matched_scratch.p;

	df_array counted;
	df_array_init(&counted, sizeof(dd_string));
	df_tag_set people_tags;
	df_tag_set_init(&people_tags);
	(void)df_tag_set_parse(&people_tags, df_interned_text(md->people));

	const dd_string* tag_parts = (const dd_string*)people_tags.tags.p;
	for (size_t pi = 0; pi < people_tags.tags.count; ++pi)
	{
		dd_string part = txt_str_trim(tag_parts[pi]);
		if (part.len == 0)
		{
			continue;
		}

		dd_string canonical = df_roster_canonical_name(ctx->roster, part);
		dd_string cached = df_intern(canonical);
		df_gathered_person* g = gathered_get_or_add(ctx, canonical);
		if (g == NULL)
		{
			continue;
		}
		const size_t group_index = (size_t)(g - (df_gathered_person*)ctx->gathered.p);
		const size_t before = g->named.count;
		const dd_string file_name = df_intern(part);
		bool has_region = false;

		for (size_t k = 0; k < region_count; ++k)
		{
			const df_faces_named_region* region = &regions[k];
			if (!df_faces_named_region_has_area(region) || !df_text_ieq(region->name, part))
			{
				continue;
			}
			df_faces_shown s;
			memset(&s, 0, sizeof s);
			s.path = path;
			s.area = region->area;
			has_region = true;

			if (k < ctx->matched_scratch.count && matched[k] >= 0)
			{
				s.has_face = true;
				s.face = first_face + (uint32_t)matched[k];
				const df_overview* o = ctx->model->overview;
				if (o != NULL && o->store == ctx->model->store)
				{
					const df_face_membership* mem = df_overview_find_membership(o, s.face);
					if (mem == NULL || !mem->confirmed)
					{
						continue;
					}
					const df_face_person* op = (const df_face_person*)df_array_at(&o->people, mem->person);
					if (!df_text_ieq(df_roster_canonical_name(ctx->roster, op->name), canonical))
					{
						continue;
					}
				}
			}
			else
			{
				df_face_mark_view mv = {(const df_face_mark*)ctx->marks_scratch.p, ctx->marks_scratch.count};
				const df_face_mark* mark = df_faces_find_mark(mv, region->area, 0);
				if (mark != NULL)
				{
					if (mark->visibility != DF_FACE_VISIBILITY_VISIBLE)
					{
						df_array* hidden = mark->visibility == DF_FACE_VISIBILITY_NOT_A_FACE
						                       ? &ctx->model->not_face_regions
						                       : &ctx->model->hidden_regions;
						(void)df_array_append(hidden, dd_view_of(&s, sizeof s));
						continue;
					}
					const df_kept_person* rp = df_roster_named(ctx->roster, canonical);
					if (rp != NULL && u32_binary_search(&mark->rejected, rp->id))
					{
						continue;
					}
					if (mark->person != 0)
					{
						const df_kept_person* assigned = df_roster_person(ctx->roster, mark->person);
						if (assigned != NULL && !df_text_ieq(assigned->name, canonical))
						{
							df_gathered_person* dest = gathered_get_or_add(ctx, assigned->name);
							/* Adding the destination can move the gathered array. */
							g = df_array_at(&ctx->gathered, group_index);
							if (dest != NULL)
							{
								df_faces_shown* slot = (df_faces_shown*)df_array_push(&dest->named);
								if (slot != NULL)
								{
									*slot = s;
								}
								if (!string_array_contains_nocase(&counted, assigned->name))
								{
									string_array_add_nocase(&counted, assigned->name);
									++dest->pictures;
								}
								gathered_add_spelling(dest, assigned->name);
							}
							continue;
						}
					}
				}
			}

			s.file_name_of_person = file_name;
			df_faces_shown* slot = (df_faces_shown*)df_array_push(&g->named);
			if (slot != NULL)
			{
				*slot = s;
			}
		}

		if (!has_region &&
		    (ctx->model->overview == NULL || !df_overview_file_name_contradicted(ctx->model->overview, path, part)))
		{
			df_faces_shown* slot = (df_faces_shown*)df_array_push(&g->named);
			if (slot != NULL)
			{
				memset(slot, 0, sizeof *slot);
				slot->path = path;
				slot->file_name_of_person = file_name;
			}
		}

		if (g->named.count > before)
		{
			if (!string_array_contains_nocase(&counted, cached))
			{
				string_array_add_nocase(&counted, cached);
				++g->pictures;
			}
			gathered_add_spelling(g, cached);
		}
	}

	df_tag_set_free(&people_tags);
	df_array_free(&counted);
}

static int32_t cmp_shown_area_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_faces_shown* sa = (const df_faces_shown*)a;
	const df_faces_shown* sb = (const df_faces_shown*)b;
	const double aa = sa->area.width * sa->area.height;
	const double ab = sb->area.width * sb->area.height;
	if (aa > ab)
	{
		return -1;
	}
	if (aa < ab)
	{
		return 1;
	}
	return 0;
}

static int32_t cmp_view_person(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_faces_view_person* pa = (const df_faces_view_person*)a;
	const df_faces_view_person* pb = (const df_faces_view_person*)b;
	if (pa->pictures != pb->pictures)
	{
		return pa->pictures > pb->pictures ? -1 : 1;
	}
	return txt_icmp(pa->name, pb->name);
}

const df_faces_view_model* df_make_faces_view_model(struct df_index_state* index, const df_face_store* store,
                                                    const df_overview* overview, df_faces_cancel_fn* cancel,
                                                    void* cancel_ctx, df_faces_scope scope)
{
	df_faces_view_model* result = (df_faces_view_model*)df_shared_alloc(sizeof(df_faces_view_model),
	                                                                    DF_SHARED_FACES_VIEW_MODEL, view_model_release);
	if (result == NULL)
	{
		return NULL;
	}
	result->store = df_face_store_retain(store);
	if (overview != NULL && overview->store == result->store)
	{
		result->overview = df_overview_retain(overview);
	}
	df_array_init(&result->people, sizeof(df_faces_view_person));
	df_array_init(&result->hidden_regions, sizeof(df_faces_shown));
	df_array_init(&result->not_face_regions, sizeof(df_faces_shown));
	df_array_init(&result->scoped_runs, sizeof(uint8_t));
	df_array_init(&result->named_by_folder, sizeof(uint32_t));

	df_visit_pictures_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.model = result;
	ctx.book = &index->faces->book;
	ctx.roster = df_face_book_people(ctx.book);
	ctx.cancel = cancel;
	ctx.cancel_ctx = cancel_ctx;
	ctx.until_cancel_check = 1024;
	df_array_init(&ctx.gathered, sizeof(df_gathered_person));
	df_hash_init(&ctx.by_name);
	df_array_init(&ctx.regions_scratch, sizeof(df_faces_named_region));
	df_array_init(&ctx.marks_scratch, sizeof(df_face_mark));
	df_array_init(&ctx.matched_scratch, sizeof(int32_t));

	df_index_state_visit_collection_pictures(index, true, false, visit_collection_picture, &ctx);

	df_roster_release(ctx.roster);
	df_array_free(&ctx.regions_scratch);
	clear_marks_scratch(&ctx.marks_scratch);
	df_array_free(&ctx.marks_scratch);
	df_array_free(&ctx.matched_scratch);
	df_hash_free(&ctx.by_name);

	if (ctx.cancelled)
	{
		df_gathered_person* gp = (df_gathered_person*)ctx.gathered.p;
		for (size_t i = 0; i < ctx.gathered.count; ++i)
		{
			df_array_free(&gp[i].spellings);
			df_array_free(&gp[i].named);
		}
		df_array_free(&ctx.gathered);
		df_faces_view_model_release(result);
		return NULL;
	}

	df_gathered_person* gp = (df_gathered_person*)ctx.gathered.p;
	for (size_t i = 0; i < ctx.gathered.count; ++i)
	{
		if (gp[i].pictures == 0)
		{
			df_array_free(&gp[i].spellings);
			df_array_free(&gp[i].named);
			continue;
		}
		df_faces_view_person* p = (df_faces_view_person*)df_array_push(&result->people);
		if (p == NULL)
		{
			df_array_free(&gp[i].spellings);
			df_array_free(&gp[i].named);
			continue;
		}
		int32_t best_count = 0;
		dd_string best = df_string_empty();
		const df_gathered_spelling* sp = (const df_gathered_spelling*)gp[i].spellings.p;
		for (size_t si = 0; si < gp[i].spellings.count; ++si)
		{
			if (sp[si].count > best_count)
			{
				best = sp[si].text;
				best_count = sp[si].count;
			}
		}
		p->name = best.len > 0 ? best : gp[i].canonical;
		p->pictures = gp[i].pictures;
		(void)df_array_sort(&gp[i].named, cmp_shown_area_desc, NULL);
		p->named = gp[i].named;
		if (p->named.count > 0)
		{
			p->face = *(const df_faces_shown*)p->named.p;
		}
		df_array_free(&gp[i].spellings);
	}
	df_array_free(&ctx.gathered);

	(void)df_array_sort(&result->people, cmp_view_person, NULL);
	df_faces_view_model_limit_to(result, scope);
	return result;
}

/* ---- Crop queue (off-UI-thread photo and video crop decoding) ------------------------------------------------ */

static void crop_job_free(df_crop_job* j)
{
	df_array_free(&j->faces);
}

static void crop_delivery_free(df_crop_delivery* d)
{
	df_crop_result* r = (df_crop_result*)d->results.p;
	for (size_t i = 0; i < d->results.count; ++i)
	{
		df_image_release(r[i].image);
	}
	df_array_free(&d->results);
	dd_free(df_alloc(), d, sizeof *d);
}

static void df_crop_delivery_release(void* block)
{
	crop_delivery_free((df_crop_delivery*)block);
}

static void crop_deliver_ui(void* block)
{
	df_crop_delivery* d = (df_crop_delivery*)block;

	if (!g_faces.active || d->generation != g_faces.crop_generation)
	{
		df_crop_delivery_release(d);
		return;
	}

	char preview_key_buf[DF_CROP_KEY_CAP];
	dd_string preview_key = g_faces.preview_face.path.len > 0
	                            ? df_faces_crop_key(&g_faces.preview_face,
	                                                dd_slice_of(preview_key_buf, sizeof preview_key_buf))
	                            : df_string_empty();
	bool preview_cut = false;

	const df_crop_result* res = (const df_crop_result*)d->results.p;
	df_crop_cache_entry* cache = (df_crop_cache_entry*)g_faces.crops.p;
	for (size_t i = 0; i < d->results.count; ++i)
	{
		for (size_t ci = 0; ci < g_faces.crops.count; ++ci)
		{
			if (dd_string_eq(cache[ci].key, res[i].key))
			{
				if (cache[ci].requested_edge <= d->edge)
				{
					cache[ci].requested_edge = d->edge;
					if (res[i].image != NULL)
					{
						df_image_release(cache[ci].image);
						cache[ci].image = df_image_retain(res[i].image);
						if (cache[ci].texture.generation != 0 && df_view_state_instance()->textures != NULL)
						{
							draw_textures_remove(df_view_state_instance()->textures, cache[ci].texture);
						}
						cache[ci].texture = (draw_texture_ref){0};
					}
					if ((preview_key.len > 0 && dd_string_eq(res[i].key, preview_key)) ||
					    (g_faces.bubble_picture_key.len > 0 && dd_string_eq(res[i].key, g_faces.bubble_picture_key)))
					{
						preview_cut = true;
					}
					const df_face_cell* cells = (const df_face_cell*)g_faces.cells.p;
					for (size_t k = 0; k < g_faces.cells.count; ++k)
					{
						if (dd_string_eq(cells[k].str_key, res[i].key))
						{
							ui_changed(&g_faces.block.view, DF_FACES_ID_FACES_TILES, cells[k].key);
						}
					}
					const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
					for (size_t k = 0; k < g_faces.rows.count; ++k)
					{
						for (uint32_t pi = 0; pi < rows[k].preview_count; ++pi)
						{
							if (dd_string_eq(rows[k].preview_keys[pi], res[i].key))
							{
								ui_changed(&g_faces.block.view, DF_FACES_ID_PEOPLE_LIST, rows[k].key);
								break;
							}
						}
					}
				}
				break;
			}
		}
	}

	const int32_t target_edge = df_clamp_i32(((int32_t)g_faces.tile_size + 31) / 32 * 32, 32, 512);
	const int32_t edge_done = d->edge;
	df_crop_delivery_release(d);

	df_frame_invalidate_view(preview_cut ? (DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_TOOLTIP)
	                                     : DF_VIEW_INVALID_VIEW_REDRAW);
	if (edge_done < target_edge)
	{
		request_crops(df_view_state_instance());
	}
}

static void cut_job(const df_crop_job* j, df_array* out_results)
{
	double smallest = 1.0;
	const df_crop_job_face* faces = (const df_crop_job_face*)j->faces.p;
	for (size_t i = 0; i < j->faces.count; ++i)
	{
		if (faces[i].area.width > 0.0)
		{
			double m = faces[i].area.width > faces[i].area.height ? faces[i].area.width : faces[i].area.height;
			double s = m * 1.6;
			if (s < smallest)
			{
				smallest = s;
			}
		}
	}
	const int32_t max_edge = df_faces_defaults()->decode_edge;
	int32_t bound = (int32_t)ceil((double)j->edge / smallest);
	bound = df_clamp_i32(bound, j->edge, max_edge);

	if (j->video)
	{
		df_array frames;
		df_array_init(&frames, sizeof(uint32_t));
		for (size_t i = 0; i < j->faces.count; ++i)
		{
			bool seen = false;
			const uint32_t* fp = (const uint32_t*)frames.p;
			for (size_t k = 0; k < frames.count; ++k)
			{
				if (fp[k] == faces[i].frame_ms)
				{
					seen = true;
					break;
				}
			}
			if (!seen)
			{
				uint32_t* slot = (uint32_t*)df_array_push(&frames);
				if (slot != NULL)
				{
					*slot = faces[i].frame_ms;
				}
			}
		}
		(void)df_array_sort(&frames, cmp_u32, NULL);

		sys_mutex_lock_exclusive(&g_faces.crop_queue.reading);
		df_face_frames read = df_read_face_frames(j->path, (dd_view_u32){(const uint32_t*)frames.p, frames.count});
		sys_mutex_unlock_exclusive(&g_faces.crop_queue.reading);

		df_array decoded;
		df_array_init(&decoded, sizeof(const df_image*));
		if (df_array_reserve(&decoded, frames.count) == DD_OK)
		{
			decoded.count = frames.count;
			memset(decoded.p, 0, frames.count * sizeof(const df_image*));
			const df_image** dp = (const df_image**)decoded.p;
			const uint32_t* fp = (const uint32_t*)frames.p;
			for (size_t i = 0; i < j->faces.count; ++i)
			{
				size_t at = 0;
				while (at < frames.count && fp[at] != faces[i].frame_ms)
				{
					++at;
				}
				if (at < frames.count)
				{
					if (dp[at] == NULL)
					{
						dp[at] = df_decode_face_frame(&read, at, (ld_size){bound, bound});
					}
					const df_image* img = (j->whole_picture || dp[at] == NULL)
					                          ? df_image_retain(dp[at])
					                          : df_faces_cut_tile(dp[at], faces[i].area, j->edge);
					df_crop_result* r = (df_crop_result*)df_array_push(out_results);
					if (r != NULL)
					{
						r->key = faces[i].key;
						r->image = img;
					}
					else
					{
						df_image_release(img);
					}
				}
			}
			for (size_t k = 0; k < decoded.count; ++k)
			{
				df_image_release(dp[k]);
			}
		}
		df_array_free(&decoded);
		df_face_frames_free(&read);
		df_array_free(&frames);
	}
	else
	{
		df_files ff;
		df_files_init(&ff);
		df_array owned;
		df_array_init(&owned, sizeof(uint8_t));

		sys_mutex_lock_exclusive(&g_faces.crop_queue.reading);
		(void)df_files_read_thumbnail_source(j->path, j->ft, &owned);
		sys_mutex_unlock_exclusive(&g_faces.crop_queue.reading);

		const df_image* decoded = df_decode_for_faces(&ff, j->path, j->ft, (dd_view_u8){owned.p, owned.count},
		                                              (ld_size){bound, bound});
		for (size_t i = 0; i < j->faces.count; ++i)
		{
			const df_image* img = (j->whole_picture || decoded == NULL)
			                          ? df_image_retain(decoded)
			                          : df_faces_cut_tile(decoded, faces[i].area, j->edge);
			df_crop_result* r = (df_crop_result*)df_array_push(out_results);
			if (r != NULL)
			{
				r->key = faces[i].key;
				r->image = img;
			}
			else
			{
				df_image_release(img);
			}
		}
		df_image_release(decoded);
		df_array_free(&owned);
		df_files_free(&ff);
	}

	/* Ensure every requested face has an answer so it isn't requested again immediately. */
	for (size_t i = 0; i < j->faces.count; ++i)
	{
		bool found = false;
		const df_crop_result* rp = (const df_crop_result*)out_results->p;
		for (size_t k = 0; k < out_results->count; ++k)
		{
			if (dd_string_eq(rp[k].key, faces[i].key))
			{
				found = true;
				break;
			}
		}
		if (!found)
		{
			df_crop_result* r = (df_crop_result*)df_array_push(out_results);
			if (r != NULL)
			{
				r->key = faces[i].key;
				r->image = NULL;
			}
		}
	}
}

static void crop_worker(dd_view_u8 payload)
{
	(void)payload;
	for (;;)
	{
		df_crop_job j;
		uint64_t generation = 0;
		sys_mutex_lock_exclusive(&g_faces.crop_queue.rw);
		if (g_faces.crop_queue.jobs.count == 0)
		{
			--g_faces.crop_queue.workers;
			sys_mutex_unlock_exclusive(&g_faces.crop_queue.rw);
			return;
		}
		j = *(df_crop_job*)df_array_at(&g_faces.crop_queue.jobs, 0);
		df_array_remove(&g_faces.crop_queue.jobs, 0);
		generation = g_faces.crop_queue.generation;
		const df_crop_job_face* fp = (const df_crop_job_face*)j.faces.p;
		for (size_t i = 0; i < j.faces.count; ++i)
		{
			dd_string* slot = (dd_string*)df_array_push(&g_faces.crop_queue.cutting);
			if (slot != NULL)
			{
				*slot = fp[i].key;
			}
		}
		sys_mutex_unlock_exclusive(&g_faces.crop_queue.rw);

		df_crop_delivery* d = (df_crop_delivery*)dd_alloc(df_alloc(), sizeof *d);
		if (d != NULL)
		{
			d->generation = generation;
			d->edge = j.edge;
			df_array_init(&d->results, sizeof(df_crop_result));
			cut_job(&j, &d->results);
		}

		sys_mutex_lock_exclusive(&g_faces.crop_queue.rw);
		for (size_t i = 0; i < j.faces.count; ++i)
		{
			dd_string* cp = (dd_string*)g_faces.crop_queue.cutting.p;
			for (size_t k = 0; k < g_faces.crop_queue.cutting.count; ++k)
			{
				if (dd_string_eq(cp[k], fp[i].key))
				{
					df_array_remove(&g_faces.crop_queue.cutting, k);
					break;
				}
			}
		}
		sys_mutex_unlock_exclusive(&g_faces.crop_queue.rw);

		crop_job_free(&j);

		if (d != NULL)
		{
			/* Refused, the crops are released: the view keeps the ones it has. */
			(void)df_ui_post_owned(crop_deliver_ui, d, df_crop_delivery_release);
		}
	}
}

static void crop_queue_init(void)
{
	if (g_faces.crop_queue.initialized)
	{
		return;
	}
	memset(&g_faces.crop_queue.rw, 0, sizeof g_faces.crop_queue.rw);
	memset(&g_faces.crop_queue.reading, 0, sizeof g_faces.crop_queue.reading);
	df_array_init(&g_faces.crop_queue.jobs, sizeof(df_crop_job));
	df_array_init(&g_faces.crop_queue.cutting, sizeof(dd_string));
	g_faces.crop_queue.initialized = true;
}

static void crop_queue_clear(void)
{
	if (!g_faces.crop_queue.initialized)
	{
		return;
	}
	sys_mutex_lock_exclusive(&g_faces.crop_queue.rw);
	df_crop_job* jp = (df_crop_job*)g_faces.crop_queue.jobs.p;
	for (size_t i = 0; i < g_faces.crop_queue.jobs.count; ++i)
	{
		crop_job_free(&jp[i]);
	}
	df_array_clear(&g_faces.crop_queue.jobs);
	sys_mutex_unlock_exclusive(&g_faces.crop_queue.rw);
}

static void crop_queue_plan(df_array* jobs, uint64_t generation)
{
	crop_queue_init();
	int32_t start = 0;

	sys_mutex_lock_exclusive(&g_faces.crop_queue.rw);
	df_crop_job* old_jp = (df_crop_job*)g_faces.crop_queue.jobs.p;
	for (size_t i = 0; i < g_faces.crop_queue.jobs.count; ++i)
	{
		crop_job_free(&old_jp[i]);
	}
	df_array_clear(&g_faces.crop_queue.jobs);
	g_faces.crop_queue.generation = generation;

	df_crop_job* new_jp = (df_crop_job*)jobs->p;
	for (size_t i = 0; i < jobs->count; ++i)
	{
		df_crop_job* j = &new_jp[i];
		for (size_t fi = j->faces.count; fi-- > 0;)
		{
			const df_crop_job_face* fp = (const df_crop_job_face*)j->faces.p;
			const dd_string* cp = (const dd_string*)g_faces.crop_queue.cutting.p;
			bool cutting = false;
			for (size_t k = 0; k < g_faces.crop_queue.cutting.count; ++k)
			{
				if (dd_string_eq(cp[k], fp[fi].key))
				{
					cutting = true;
					break;
				}
			}
			if (cutting)
			{
				df_array_remove(&j->faces, fi);
			}
		}
		if (j->faces.count > 0)
		{
			df_crop_job* slot = (df_crop_job*)df_array_push(&g_faces.crop_queue.jobs);
			if (slot != NULL)
			{
				*slot = *j;
				df_array_init(&j->faces, sizeof(df_crop_job_face));
			}
		}
		crop_job_free(j);
	}
	df_array_clear(jobs);

	int32_t avail = DF_CROP_MAX_WORKERS - g_faces.crop_queue.workers;
	int32_t n_jobs = (int32_t)g_faces.crop_queue.jobs.count;
	start = avail < n_jobs ? avail : n_jobs;
	if (start < 0)
	{
		start = 0;
	}
	g_faces.crop_queue.workers += start;
	sys_mutex_unlock_exclusive(&g_faces.crop_queue.rw);

	for (int32_t i = 0; i < start; ++i)
	{
		if (df_async_post(DF_QUEUE_THUMBNAIL_DECODE, crop_worker, (dd_view_u8){NULL, 0}) != DD_OK)
		{
			sys_mutex_lock_exclusive(&g_faces.crop_queue.rw);
			--g_faces.crop_queue.workers;
			sys_mutex_unlock_exclusive(&g_faces.crop_queue.rw);
		}
	}
}

static df_crop_cache_entry* find_crop_entry(dd_string key)
{
	uint64_t h = df_hash_string(key);
	df_crop_cache_entry* entries = (df_crop_cache_entry*)g_faces.crops.p;
	for (size_t i = 0; i < g_faces.crops.count; ++i)
	{
		if (entries[i].key_hash == h && dd_string_eq(entries[i].key, key))
		{
			return &entries[i];
		}
	}
	return NULL;
}

static void clear_crops_cache(void)
{
	df_crop_cache_entry* entries = (df_crop_cache_entry*)g_faces.crops.p;
	df_view_state* vs = df_view_state_instance();
	for (size_t i = 0; i < g_faces.crops.count; ++i)
	{
		df_image_release(entries[i].image);
		if (entries[i].texture.generation != 0 && vs->textures != NULL)
		{
			draw_textures_remove(vs->textures, entries[i].texture);
		}
	}
	df_array_clear(&g_faces.crops);
}

static int32_t crop_edge_now(void)
{
	int32_t tile = (int32_t)g_faces.tile_size;
	if (tile <= 0)
	{
		tile = DF_FACES_DEFAULT_TILE_SIZE;
	}
	return df_clamp_i32(((tile + 31) / 32) * 32, 32, 512);
}

typedef struct df_crop_wanted
{
	dd_string key; /* interned */
	df_faces_shown shown;
	int32_t distance;
} df_crop_wanted;

static int32_t cmp_crop_wanted_dist(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_crop_wanted* wa = (const df_crop_wanted*)a;
	const df_crop_wanted* wb = (const df_crop_wanted*)b;
	return wa->distance < wb->distance ? -1 : (wa->distance > wb->distance ? 1 : 0);
}

static void request_crops(df_view_state* s)
{
	if (!g_faces.active || s == NULL || s->item_index == NULL)
	{
		return;
	}

	const int32_t edge = crop_edge_now();
	df_crop_cache_entry* entries = (df_crop_cache_entry*)g_faces.crops.p;
	for (size_t i = 0; i < g_faces.crops.count; ++i)
	{
		entries[i].near_view = false;
	}

	df_array wants;
	df_array_init(&wants, sizeof(df_crop_wanted));

	/* Keep one extra page on either side, not three full-size crops for every person in the collection. */
	const ui_items* people = &g_faces.block.people_list.items;
	const size_t page = people->shown != 0 ? people->shown : 16u;
	const size_t start = people->first > page ? people->first - page : 0;
	const size_t end = people->first + 2 * page;
	const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
	for (size_t i = start; i < end && i < g_faces.rows.count; ++i)
	{
		for (uint32_t pi = 0; pi < rows[i].preview_count; ++pi)
		{
			const df_faces_shown* sh = &rows[i].previews[pi];
			if (sh->path.len == 0)
			{
				continue;
			}
			const dd_string key = rows[i].preview_keys[pi];
			df_crop_cache_entry* ce = find_crop_entry(key);
			if (ce != NULL)
			{
				ce->near_view = true;
			}
			if (ce == NULL || ce->requested_edge < edge)
			{
				df_crop_wanted* w = (df_crop_wanted*)df_array_push(&wants);
				if (w != NULL)
				{
					w->key = key;
					w->shown = *sh;
					w->distance = 0;
				}
			}
		}
	}

	const uint32_t first = g_faces.block.faces_tiles.items.first;
	const uint32_t shown = g_faces.block.faces_tiles.items.shown > 0 ? g_faces.block.faces_tiles.items.shown : 40u;
	const uint32_t near_begin = first > shown * 3u ? first - shown * 3u : 0u;
	const uint32_t near_end = first + shown * 4u;
	const df_face_cell* cells = (const df_face_cell*)g_faces.cells.p;
	for (uint32_t i = near_begin; i < near_end && (size_t)i < g_faces.cells.count; ++i)
	{
		const df_faces_shown* sh = &cells[i].shown;
		if (sh->path.len == 0)
		{
			continue;
		}
		dd_string key = cells[i].str_key;
		df_crop_cache_entry* ce = find_crop_entry(key);
		if (ce != NULL)
		{
			ce->near_view = true;
		}
		int32_t dist = 0;
		if (i < first)
		{
			dist = (int32_t)(first - i);
		}
		else if (i >= first + shown)
		{
			dist = (int32_t)(i - (first + shown) + 1);
		}
		if ((uint32_t)dist <= shown && (ce == NULL || ce->requested_edge < edge))
		{
			df_crop_wanted* w = (df_crop_wanted*)df_array_push(&wants);
			if (w != NULL)
			{
				w->key = key;
				w->shown = *sh;
				w->distance = dist;
			}
		}
	}

	if (g_faces.preview_face.path.len > 0)
	{
		char kbuf[DF_CROP_KEY_CAP];
		dd_string key = df_intern(df_faces_crop_key(&g_faces.preview_face, dd_slice_of(kbuf, sizeof kbuf)));
		df_crop_cache_entry* ce = find_crop_entry(key);
		if (ce != NULL)
		{
			ce->near_view = true;
		}
		if (ce == NULL || ce->requested_edge < edge)
		{
			df_crop_wanted* w = (df_crop_wanted*)df_array_push(&wants);
			if (w != NULL)
			{
				w->key = key;
				w->shown = g_faces.preview_face;
				w->distance = -1;
			}
		}
	}

	if (g_faces.bubble_picture_key.len > 0)
	{
		df_crop_cache_entry* ce = find_crop_entry(g_faces.bubble_picture_key);
		if (ce != NULL)
		{
			ce->near_view = true;
		}
	}

	for (size_t i = g_faces.crops.count; i-- > 0;)
	{
		df_crop_cache_entry* e = (df_crop_cache_entry*)df_array_at(&g_faces.crops, i);
		if (!e->near_view)
		{
			df_image_release(e->image);
			if (e->texture.generation != 0 && s->textures != NULL)
			{
				draw_textures_remove(s->textures, e->texture);
			}
			df_array_remove(&g_faces.crops, i);
		}
	}

	(void)df_array_sort(&wants, cmp_crop_wanted_dist, NULL);

	df_array jobs;
	df_array_init(&jobs, sizeof(df_crop_job));
	df_hash job_of;
	df_hash_init(&job_of);

	if (g_faces.bubble_picture_key.len > 0)
	{
		df_crop_cache_entry* bce = find_crop_entry(g_faces.bubble_picture_key);
		if (bce == NULL)
		{
			bce = (df_crop_cache_entry*)df_array_push(&g_faces.crops);
			if (bce != NULL)
			{
				bce->key_hash = df_hash_string(g_faces.bubble_picture_key);
				bce->key = g_faces.bubble_picture_key;
				bce->near_view = true;
			}
		}
		if (bce != NULL && bce->requested_edge == 0)
		{
			df_index_file idx_file;
			if (df_index_state_find_item(s->item_index, g_faces.bubble_picture, &idx_file) && idx_file.ft != NULL)
			{
				df_crop_job* j = (df_crop_job*)df_array_push(&jobs);
				if (j != NULL)
				{
					j->path = g_faces.bubble_picture;
					j->ft = idx_file.ft;
					j->edge = g_faces.bubble_picture_edge;
					j->whole_picture = true;
					j->video = g_faces.has_bubble_frame_ms;
					df_array_init(&j->faces, sizeof(df_crop_job_face));
					df_crop_job_face* jf = (df_crop_job_face*)df_array_push(&j->faces);
					if (jf != NULL)
					{
						jf->key = g_faces.bubble_picture_key;
						jf->frame_ms = g_faces.has_bubble_frame_ms ? g_faces.bubble_frame_ms : 0u;
					}
				}
			}
		}
	}

	const df_crop_wanted* wp = (const df_crop_wanted*)wants.p;
	for (size_t i = 0; i < wants.count; ++i)
	{
		if (find_crop_entry(wp[i].key) == NULL)
		{
			df_crop_cache_entry* ce = (df_crop_cache_entry*)df_array_push(&g_faces.crops);
			if (ce != NULL)
			{
				ce->key_hash = df_hash_string(wp[i].key);
				ce->key = wp[i].key;
				ce->near_view = true;
			}
		}

		uint64_t pkey = df_item_key(wp[i].shown.path);
		uint64_t jidx = 0;
		if (df_hash_get(&job_of, pkey, &jidx))
		{
			df_crop_job* existing = (df_crop_job*)df_array_at(&jobs, (size_t)jidx);
			const df_crop_job_face* jfp = (const df_crop_job_face*)existing->faces.p;
			bool dup = false;
			for (size_t k = 0; k < existing->faces.count; ++k)
			{
				if (dd_string_eq(jfp[k].key, wp[i].key))
				{
					dup = true;
					break;
				}
			}
			if (!dup)
			{
				df_crop_job_face* jf = (df_crop_job_face*)df_array_push(&existing->faces);
				if (jf != NULL)
				{
					jf->key = wp[i].key;
					jf->area = wp[i].shown.area;
					jf->frame_ms = wp[i].shown.has_frame_ms ? wp[i].shown.frame_ms : 0u;
				}
			}
			continue;
		}

		df_index_file idx_file;
		if (!df_index_state_find_item(s->item_index, wp[i].shown.path, &idx_file) || idx_file.ft == NULL)
		{
			continue;
		}
		jidx = jobs.count;
		df_crop_job* j = (df_crop_job*)df_array_push(&jobs);
		if (j == NULL)
		{
			continue;
		}
		j->path = wp[i].shown.path;
		j->ft = idx_file.ft;
		j->edge = edge;
		j->whole_picture = false;
		j->video = wp[i].shown.has_frame_ms;
		df_array_init(&j->faces, sizeof(df_crop_job_face));
		df_crop_job_face* jf = (df_crop_job_face*)df_array_push(&j->faces);
		if (jf != NULL)
		{
			jf->key = wp[i].key;
			jf->area = wp[i].shown.area;
			jf->frame_ms = wp[i].shown.has_frame_ms ? wp[i].shown.frame_ms : 0u;
		}
		(void)df_hash_put(&job_of, pkey, jidx);
	}

	df_hash_free(&job_of);
	df_array_free(&wants);
	crop_queue_plan(&jobs, g_faces.crop_generation);
	df_array_free(&jobs);
}

/* ---- Model request & build ----------------------------------------------------------------------------------- */

typedef struct df_model_build_task
{
	uint64_t request;
	struct df_index_state* index;
	const df_face_store* store;
	const df_overview* overview;
	df_faces_scope scope;
	const df_faces_view_model* model; /* the worker's result */
	df_ui_parcel parcel;              /* the delivery that settles g_faces.building */
} df_model_build_task;

static void df_model_build_task_release(void* block);

static void model_built_ui(df_ui_parcel* parcel)
{
	df_model_build_task* task = (df_model_build_task*)((uint8_t*)parcel - offsetof(df_model_build_task, parcel));
	const uint64_t request = task->request;
	const df_faces_view_model* model = task->model;
	task->model = NULL; /* moved out: the release skips it */
	df_model_build_task_release(task);
	g_faces.building = false;

	if (model != NULL && request == g_faces.model_request && g_faces.active)
	{
		if (g_faces.holding_rows)
		{
			df_faces_view_model_release(g_faces.pending_model);
			g_faces.pending_model = model;
			return;
		}
		if (g_faces.model == NULL || g_faces.model->store != model->store)
		{
			clear_crops_cache();
			memset(&g_faces.preview_face, 0, sizeof g_faces.preview_face);
			g_faces.bubble_picture_key = df_string_empty();
			++g_faces.crop_generation;
			df_array_clear(&g_faces.moved);
			df_hash_clear(&g_faces.unknown_order.place);
			df_hash_clear(&g_faces.unknown_order.run);
			g_faces.unknown_order.next = 0;
		}
		df_faces_view_model_release(g_faces.model);
		g_faces.model = model;
		build_rows_internal(df_view_state_instance());
	}
	else
	{
		df_faces_view_model_release(model);
	}

	if (g_faces.build_again)
	{
		g_faces.build_again = false;
		df_view_faces_request_model(df_view_state_instance());
	}
}

static void df_model_build_task_release(void* block)
{
	df_model_build_task* task = (df_model_build_task*)block;
	df_face_store_release(task->store);
	df_overview_release(task->overview);
	df_faces_view_model_release(task->model);
	dd_free(df_alloc(), task, sizeof *task);
}

static void model_build_worker(void* block)
{
	df_model_build_task* task = (df_model_build_task*)block;

	task->model = df_make_faces_view_model(task->index, task->store, task->overview, NULL, NULL, task->scope);
	df_face_store_release(task->store);
	task->store = NULL;
	df_overview_release(task->overview);
	task->overview = NULL;

	/* A parcel, never refused: only its delivery clears g_faces.building, which would otherwise hold every later
	   build. */
	df_ui_post_parcel(&task->parcel, model_built_ui);
}

void df_view_faces_request_model(df_view_state* s)
{
	if (!g_faces.active || s == NULL || s->item_index == NULL || s->item_index->faces == NULL)
	{
		return;
	}
	if (g_faces.building || g_faces.holding_rows)
	{
		g_faces.build_again = true;
		return;
	}

	g_faces.building = true;
	const uint64_t request = ++g_faces.model_request;
	df_face_search* fs = s->item_index->faces;

	df_model_build_task* task = (df_model_build_task*)dd_alloc(df_alloc(), sizeof *task);
	if (task == NULL)
	{
		g_faces.building = false;
		return;
	}
	task->request = request;
	task->index = s->item_index;
	task->store = df_face_search_store(fs);
	task->overview = df_face_search_current_overview(fs);
	task->scope = g_faces.scope;
	task->model = NULL;

	if (df_async_post_owned(DF_QUEUE_SIDEBAR, model_build_worker, task, df_model_build_task_release) != DD_OK)
	{
		g_faces.building = false;
	}
}

/* ---- Selection helpers --------------------------------------------------------------------------------------- */

static bool key_in_array(const df_array* arr, dd_string key)
{
	const dd_string* kp = (const dd_string*)arr->p;
	for (size_t i = 0; i < arr->count; ++i)
	{
		if (dd_string_eq(kp[i], key))
		{
			return true;
		}
	}
	return false;
}

static void add_key_unique(df_array* arr, dd_string key)
{
	if (key.len == 0 || key_in_array(arr, key))
	{
		return;
	}
	dd_string* slot = (dd_string*)df_array_push(arr);
	if (slot != NULL)
	{
		*slot = df_intern(key);
	}
}

static void sync_selection_from_bindings(void)
{
	df_array_clear(&g_faces.selected_row_keys);
	const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
	for (size_t i = 0; i < g_faces.rows.count; ++i)
	{
		if ((rows[i].ui_state & UI_ITEM_SELECTED) != 0)
		{
			add_key_unique(&g_faces.selected_row_keys, rows[i].str_key);
		}
		if ((rows[i].ui_state & UI_ITEM_FOCUSED) != 0)
		{
			g_faces.focus_row_key = rows[i].str_key;
		}
	}

	df_array_clear(&g_faces.selected_cell_keys);
	const df_face_cell* cells = (const df_face_cell*)g_faces.cells.p;
	for (size_t i = 0; i < g_faces.cells.count; ++i)
	{
		if ((cells[i].ui_state & UI_ITEM_SELECTED) != 0)
		{
			add_key_unique(&g_faces.selected_cell_keys, cells[i].str_key);
		}
		if ((cells[i].ui_state & UI_ITEM_FOCUSED) != 0)
		{
			g_faces.focus_cell_key = cells[i].str_key;
		}
	}
}

static void apply_selection_to_records(void)
{
	df_face_row* rows = (df_face_row*)g_faces.rows.p;
	for (size_t i = 0; i < g_faces.rows.count; ++i)
	{
		uint8_t st = rows[i].ui_state & (uint8_t)~(UI_ITEM_SELECTED | UI_ITEM_FOCUSED);
		if (key_in_array(&g_faces.selected_row_keys, rows[i].str_key))
		{
			st |= UI_ITEM_SELECTED;
		}
		if (dd_string_eq(g_faces.focus_row_key, rows[i].str_key))
		{
			st |= UI_ITEM_FOCUSED;
		}
		rows[i].ui_state = st;
	}

	df_face_cell* cells = (df_face_cell*)g_faces.cells.p;
	for (size_t i = 0; i < g_faces.cells.count; ++i)
	{
		uint8_t st = cells[i].ui_state & (uint8_t)~(UI_ITEM_SELECTED | UI_ITEM_FOCUSED);
		if (key_in_array(&g_faces.selected_cell_keys, cells[i].str_key))
		{
			st |= UI_ITEM_SELECTED;
		}
		if (dd_string_eq(g_faces.focus_cell_key, cells[i].str_key))
		{
			st |= UI_ITEM_FOCUSED;
		}
		cells[i].ui_state = st;
	}
}

/* ---- Unknown order (docs/faces.md#91-people) ----------------------------------------------------------------- */

static uint32_t unknown_place_of(uint32_t f)
{
	uint64_t val = 0;
	if (df_hash_get(&g_faces.unknown_order.place, (uint64_t)f + 1, &val))
	{
		return (uint32_t)val;
	}
	return UINT32_MAX;
}

static int32_t cmp_u32_by_place(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	uint32_t pa = unknown_place_of(*(const uint32_t*)a);
	uint32_t pb = unknown_place_of(*(const uint32_t*)b);
	return pa < pb ? -1 : (pa > pb ? 1 : 0);
}

static int32_t cmp_run_by_first_place(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_array* ra = (const df_array*)a;
	const df_array* rb = (const df_array*)b;
	uint32_t pa = ra->count > 0 ? unknown_place_of(*(const uint32_t*)ra->p) : UINT32_MAX;
	uint32_t pb = rb->count > 0 ? unknown_place_of(*(const uint32_t*)rb->p) : UINT32_MAX;
	return pa < pb ? -1 : (pa > pb ? 1 : 0);
}

static void unknown_order_remember(const df_array* faces)
{
	const uint32_t* fp = (const uint32_t*)faces->p;
	for (size_t i = 0; i < faces->count; ++i)
	{
		uint64_t k = (uint64_t)fp[i] + 1;
		if (!df_hash_get(&g_faces.unknown_order.place, k, NULL))
		{
			(void)df_hash_put(&g_faces.unknown_order.place, k, g_faces.unknown_order.next++);
		}
	}
}

static void unknown_order_arrange(df_array* runs, df_array* others, df_array* unclear, df_array* unlike,
                                  df_array* out_keys)
{
	if (g_faces.unknown_order.place.count > 0)
	{
		df_array* run_p = (df_array*)runs->p;
		for (size_t i = 0; i < runs->count; ++i)
		{
			(void)df_array_sort(&run_p[i], cmp_u32_by_place, NULL);
		}
		(void)df_array_sort(others, cmp_u32_by_place, NULL);
		(void)df_array_sort(unclear, cmp_u32_by_place, NULL);
		(void)df_array_sort(unlike, cmp_u32_by_place, NULL);
		(void)df_array_sort(runs, cmp_run_by_first_place, NULL);
	}

	df_hash used;
	df_hash_init(&used);
	df_array* run_p = (df_array*)runs->p;
	for (size_t i = 0; i < runs->count; ++i)
	{
		unknown_order_remember(&run_p[i]);
		uint32_t first_face = *(const uint32_t*)run_p[i].p;
		uint32_t key = first_face;
		uint64_t prev_key = 0;
		if (df_hash_get(&g_faces.unknown_order.run, (uint64_t)first_face + 1, &prev_key) &&
		    !df_hash_get(&used, prev_key + 1, NULL))
		{
			key = (uint32_t)prev_key;
		}
		(void)df_hash_put(&used, (uint64_t)key + 1, 1);
		const uint32_t* fp = (const uint32_t*)run_p[i].p;
		for (size_t fi = 0; fi < run_p[i].count; ++fi)
		{
			uint64_t fk = (uint64_t)fp[fi] + 1;
			if (!df_hash_get(&g_faces.unknown_order.run, fk, NULL))
			{
				(void)df_hash_put(&g_faces.unknown_order.run, fk, key);
			}
		}
		char kbuf[64];
		int n = snprintf(kbuf, sizeof kbuf, "run:%" PRIu32, key);
		dd_string* kslot = (dd_string*)df_array_push(out_keys);
		if (kslot != NULL && n > 0)
		{
			*kslot = df_intern(dd_string_make((const uint8_t*)kbuf, (size_t)n));
		}
	}
	df_hash_free(&used);
	unknown_order_remember(others);
	unknown_order_remember(unclear);
	unknown_order_remember(unlike);
}

/* ---- Building rows & cells ----------------------------------------------------------------------------------- */

static void free_rows(void)
{
	df_face_row* rows = (df_face_row*)g_faces.rows.p;
	for (size_t i = 0; i < g_faces.rows.count; ++i)
	{
		df_array_free(&rows[i].overview_people);
		df_array_free(&rows[i].file_people);
	}
	df_array_clear(&g_faces.rows);
}

static bool scope_ready(void)
{
	return df_faces_scope_is_empty(g_faces.scope) ||
	       (g_faces.model != NULL && df_faces_scope_eq(g_faces.model->scope, g_faces.scope));
}

static bool in_scope(uint32_t face)
{
	return df_faces_scope_is_empty(g_faces.scope) ||
	       (scope_ready() && df_faces_view_model_in_scope(g_faces.model, face));
}

static bool showing_unknown(void)
{
	if (g_faces.selected_row_keys.count != 1)
	{
		return false;
	}
	const dd_string key = *(const dd_string*)g_faces.selected_row_keys.p;
	return dd_string_eq(key, df_cs("unknown"));
}

static void row_add_preview(df_face_row* r, const df_faces_shown* sample)
{
	if (r->preview_count == 3 || sample->path.len == 0)
	{
		return;
	}
	for (uint32_t i = 0; i < r->preview_count; ++i)
	{
		if (df_text_ieq(r->previews[i].path, sample->path))
		{
			return;
		}
	}
	if (r->preview_count == 0)
	{
		r->face = *sample;
	}
	char key[DF_CROP_KEY_CAP];
	r->preview_keys[r->preview_count] = df_intern(df_faces_crop_key(sample, dd_slice_of(key, sizeof key)));
	r->previews[r->preview_count++] = *sample;
}

typedef struct df_filed_row
{
	dd_string by; /* interned */
	bool alone;
	df_face_row r;
} df_filed_row;

static int32_t cmp_filed_row(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_filed_row* fa = (const df_filed_row*)a;
	const df_filed_row* fb = (const df_filed_row*)b;
	int32_t cmp = txt_icmp(fa->by, fb->by);
	if (cmp != 0)
	{
		return cmp;
	}
	if (fa->alone != fb->alone)
	{
		return !fa->alone ? -1 : 1;
	}
	return txt_icmp(df_text_of(dd_view_of((const uint8_t*)fa->r.title, sizeof fa->r.title)),
	                df_text_of(dd_view_of((const uint8_t*)fb->r.title, sizeof fb->r.title)));
}

static dd_string make_lower_prefixed_key(const char* prefix, dd_string name, dd_slice_u8 out)
{
	char lower[DF_NAME_CAP];
	size_t len = name.len < sizeof(lower) ? name.len : sizeof(lower) - 1;
	for (size_t i = 0; i < len; ++i)
	{
		uint8_t c = name.p[i];
		if (c >= 'A' && c <= 'Z')
		{
			c = (uint8_t)(c + ('a' - 'A'));
		}
		lower[i] = (char)c;
	}
	lower[len] = '\0';
	int n = snprintf((char*)out.p, out.len, "%s%s", prefix, lower);
	if (n < 0 || (size_t)n >= out.len)
	{
		return df_text_of(dd_view_of(out.p, out.len));
	}
	return dd_string_make((const uint8_t*)out.p, (size_t)n);
}

static void ensure_arrays_init(void);

static void build_rows_internal(df_view_state* s)
{
	ensure_arrays_init();
	if (g_faces.holding_rows)
	{
		g_faces.rows_need_build = true;
		return;
	}
	g_faces.rows_need_build = false;
	if (s == NULL || s->item_index == NULL || s->item_index->faces == NULL)
	{
		return;
	}
	g_faces.state = s;

	free_rows();
	df_face_book* book = &s->item_index->faces->book;
	const df_roster* roster = df_face_book_people(book);
	g_faces.book_generation = df_face_book_generation(book);
	const df_overview* o = g_faces.model != NULL ? g_faces.model->overview : NULL;

	if (o != NULL)
	{
		for (size_t i = g_faces.moved.count; i-- > 0;)
		{
			const df_face_moved* m = (const df_face_moved*)df_array_at(&g_faces.moved, i);
			if (m->generation <= o->book_generation)
			{
				df_array_remove(&g_faces.moved, i);
			}
		}
	}

	/* Inboxes: Unknown and Hidden */
	for (int inbox_idx = 0; inbox_idx < 2; ++inbox_idx)
	{
		const bool hidden = inbox_idx == 1;
		df_face_row* r = (df_face_row*)df_array_push(&g_faces.rows);
		if (r == NULL)
		{
			continue;
		}
		df_array_init(&r->overview_people, sizeof(int32_t));
		df_array_init(&r->file_people, sizeof(int32_t));
		r->what = hidden ? DF_FACE_ROW_HIDDEN_FACES : DF_FACE_ROW_UNKNOWN;
		df_text_copy(dd_slice_of(r->title, sizeof r->title), df_tt(hidden ? DF_T_FACES_HIDDEN_SECTION : DF_T_UNKNOWN));
		r->str_key = df_intern(df_cs(hidden ? "hidden" : "unknown"));
		r->key = df_hash_string(r->str_key);
		r->icon = hidden ? DF_ICON_CANCEL : DF_ICON_PERSON;

		size_t n = 0;
		size_t not_faces = 0;
		if (o != NULL)
		{
			const df_array* list = hidden ? &o->hidden : &o->unknown;
			const uint32_t* lp = (const uint32_t*)list->p;
			if (hidden || df_faces_scope_is_empty(g_faces.scope))
			{
				n = list->count;
			}
			else
			{
				for (size_t i = 0; i < list->count; ++i)
				{
					if (in_scope(lp[i]))
					{
						++n;
					}
				}
			}
			if (hidden)
			{
				not_faces = o->not_faces.count;
				n -= not_faces;
			}

			const df_array* review_list = hidden ? list : df_overview_unknown_for_review(o);
			const uint32_t* rlp = (const uint32_t*)review_list->p;
			for (size_t i = 0; i < review_list->count; ++i)
			{
				const uint32_t f = rlp[i];
				if (!hidden && !in_scope(f))
				{
					continue;
				}
				df_face_moved mv;
				if (!df_view_faces_find_moved(f, &mv) || dd_string_eq(mv.row_key, r->str_key))
				{
					df_faces_shown sh = df_faces_shown_of(o->store, f);
					row_add_preview(r, &sh);
				}
				if (r->preview_count == 3)
				{
					break;
				}
			}

			const df_face_moved* mp = (const df_face_moved*)g_faces.moved.p;
			for (size_t mi = 0; mi < g_faces.moved.count; ++mi)
			{
				const uint32_t f = mp[mi].face;
				if (!hidden && !in_scope(f))
				{
					continue;
				}
				const bool was = u32_binary_search(list, f);
				const bool now = dd_string_eq(mp[mi].row_key, r->str_key);
				const bool was_not_a_face = was && hidden && df_overview_is_not_a_face(o, f);
				if (was)
				{
					if (was_not_a_face)
					{
						--not_faces;
					}
					else
					{
						--n;
					}
				}
				if (now)
				{
					if (hidden && mp[mi].not_a_face)
					{
						++not_faces;
					}
					else
					{
						++n;
					}
					df_faces_shown sh = df_faces_shown_of(o->store, f);
					row_add_preview(r, &sh);
				}
			}
		}

		if (hidden)
		{
			if (g_faces.model != NULL)
			{
				const df_array* regions[] = {&g_faces.model->hidden_regions, &g_faces.model->not_face_regions};
				n += regions[0]->count;
				not_faces += regions[1]->count;
				for (size_t j = 0; j < 2; ++j)
				{
					for (size_t k = 0; k < regions[j]->count && r->preview_count < 3; ++k)
					{
						row_add_preview(r, df_array_at(regions[j], k));
					}
				}
			}
			format_count_hidden(n, not_faces, dd_slice_of(r->detail, sizeof r->detail));
		}
		else if (scope_ready())
		{
			format_count_faces(n, dd_slice_of(r->detail, sizeof r->detail));
		}
	}

	/* Gather named people from book, overview, and file metadata */
	df_array named;
	df_array_init(&named, sizeof(df_face_row));
	df_hash named_by_key;
	df_hash_init(&named_by_key);

	const df_kept_person* rpeople = (const df_kept_person*)roster->people.p;
	for (size_t i = 0; i < roster->people.count; ++i)
	{
		uint64_t hk = df_hash_string_nocase(rpeople[i].name);
		uint64_t idx = 0;
		df_face_row* r = NULL;
		if (df_hash_get(&named_by_key, hk, &idx))
		{
			r = (df_face_row*)df_array_at(&named, (size_t)idx);
		}
		else
		{
			idx = named.count;
			r = (df_face_row*)df_array_push(&named);
			if (r != NULL)
			{
				df_array_init(&r->overview_people, sizeof(int32_t));
				df_array_init(&r->file_people, sizeof(int32_t));
				(void)df_hash_put(&named_by_key, hk, idx);
			}
		}
		if (r != NULL)
		{
			df_text_copy(dd_slice_of(r->title, sizeof r->title), rpeople[i].name);
			r->book_person = rpeople[i].id;
		}
	}

	if (o != NULL)
	{
		const df_face_person* op = (const df_face_person*)o->people.p;
		for (size_t i = 0; i < o->people.count; ++i)
		{
			const df_kept_person* kept = op[i].id != 0 ? df_roster_person(roster, op[i].id) : NULL;
			if (kept == NULL)
			{
				const df_kept_person* aliased = df_roster_named(roster, op[i].name);
				if (aliased != NULL)
				{
					kept = aliased;
				}
			}
			if (op[i].id != 0 && kept == NULL)
			{
				continue;
			}
			dd_string pname = kept != NULL ? kept->name : op[i].name;
			uint64_t hk = df_hash_string_nocase(pname);
			uint64_t idx = 0;
			df_face_row* r = NULL;
			if (df_hash_get(&named_by_key, hk, &idx))
			{
				r = (df_face_row*)df_array_at(&named, (size_t)idx);
			}
			else
			{
				idx = named.count;
				r = (df_face_row*)df_array_push(&named);
				if (r != NULL)
				{
					df_array_init(&r->overview_people, sizeof(int32_t));
					df_array_init(&r->file_people, sizeof(int32_t));
					(void)df_hash_put(&named_by_key, hk, idx);
				}
			}
			if (r != NULL)
			{
				df_text_copy(dd_slice_of(r->title, sizeof r->title), pname);
				int32_t* oslot = (int32_t*)df_array_push(&r->overview_people);
				if (oslot != NULL)
				{
					*oslot = (int32_t)i;
				}
				format_person_detail(&op[i], dd_slice_of(r->detail, sizeof r->detail));
				const uint32_t* sp = (const uint32_t*)op[i].samples.p;
				for (size_t si = 0; si < op[i].samples.count; ++si)
				{
					if (!df_view_faces_find_moved(sp[si], NULL))
					{
						df_faces_shown sh = df_faces_shown_of(o->store, sp[si]);
						row_add_preview(r, &sh);
					}
				}
			}
		}
	}

	if (g_faces.model != NULL)
	{
		const df_faces_view_person* mp = (const df_faces_view_person*)g_faces.model->people.p;
		for (size_t i = 0; i < g_faces.model->people.count; ++i)
		{
			dd_string canonical = df_roster_canonical_name(roster, mp[i].name);
			uint64_t hk = df_hash_string_nocase(canonical);
			uint64_t idx = 0;
			df_face_row* r = NULL;
			if (df_hash_get(&named_by_key, hk, &idx))
			{
				r = (df_face_row*)df_array_at(&named, (size_t)idx);
			}
			else
			{
				idx = named.count;
				r = (df_face_row*)df_array_push(&named);
				if (r != NULL)
				{
					df_array_init(&r->overview_people, sizeof(int32_t));
					df_array_init(&r->file_people, sizeof(int32_t));
					(void)df_hash_put(&named_by_key, hk, idx);
				}
			}
			if (r != NULL)
			{
				if (r->title[0] == '\0')
				{
					df_text_copy(dd_slice_of(r->title, sizeof r->title), canonical);
				}
				int32_t* fslot = (int32_t*)df_array_push(&r->file_people);
				if (fslot != NULL)
				{
					*fslot = (int32_t)i;
				}
				if (r->detail[0] == '\0')
				{
					format_count_pictures(mp[i].pictures, dd_slice_of(r->detail, sizeof r->detail));
				}
				const df_faces_shown* np = (const df_faces_shown*)mp[i].named.p;
				for (size_t ni = 0; ni < mp[i].named.count; ++ni)
				{
					if (!np[ni].has_face || !df_view_faces_find_moved(np[ni].face, NULL))
					{
						row_add_preview(r, &np[ni]);
					}
					if (r->preview_count == 3)
					{
						break;
					}
				}
			}
		}
	}

	df_hash_free(&named_by_key);

	/* Family name grouping */
	df_hash families;
	df_hash_init(&families);
	df_face_row* np_rows = (df_face_row*)named.p;
	for (size_t i = 0; i < named.count; ++i)
	{
		dd_string title = df_text_of(dd_view_of((const uint8_t*)np_rows[i].title, sizeof np_rows[i].title));
		if (title.len == 0)
		{
			continue;
		}
		char fbuf[DF_NAME_CAP];
		dd_string fam = family_name(title, dd_slice_of(fbuf, sizeof fbuf));
		if (fam.len > 0)
		{
			uint64_t fk = df_hash_string_nocase(fam);
			uint64_t cnt = 0;
			(void)df_hash_get(&families, fk, &cnt);
			(void)df_hash_put(&families, fk, cnt + 1);
		}
	}

	dd_string filter_sv = df_text_of(dd_view_of((const uint8_t*)g_faces.filter, sizeof g_faces.filter));
	df_array filed;
	df_array_init(&filed, sizeof(df_filed_row));
	for (size_t i = 0; i < named.count; ++i)
	{
		dd_string title = df_text_of(dd_view_of((const uint8_t*)np_rows[i].title, sizeof np_rows[i].title));
		size_t found_at = 0;
		if (title.len == 0 || (filter_sv.len > 0 && !txt_ifind(title, filter_sv, &found_at)))
		{
			df_array_free(&np_rows[i].overview_people);
			df_array_free(&np_rows[i].file_people);
			continue;
		}
		np_rows[i].what = np_rows[i].book_person != 0 ? DF_FACE_ROW_PERSON : DF_FACE_ROW_FILE_PERSON;
		np_rows[i].icon = DF_ICON_PERSON;
		char kbuf[DF_NAME_CAP + 8];
		if (np_rows[i].book_person != 0)
		{
			int kn = snprintf(kbuf, sizeof kbuf, "p:%" PRIu32, np_rows[i].book_person);
			np_rows[i].str_key = df_intern(dd_string_make((const uint8_t*)kbuf, kn > 0 ? (size_t)kn : 0));
			char old_buf[DF_NAME_CAP + 8];
			dd_string old_key = make_lower_prefixed_key("n:", title, dd_slice_of(old_buf, sizeof old_buf));
			dd_string* sk = (dd_string*)g_faces.selected_row_keys.p;
			for (size_t si = 0; si < g_faces.selected_row_keys.count; ++si)
			{
				if (dd_string_eq(sk[si], old_key))
				{
					sk[si] = np_rows[i].str_key;
				}
			}
			if (dd_string_eq(g_faces.focus_row_key, old_key))
			{
				g_faces.focus_row_key = np_rows[i].str_key;
			}
		}
		else
		{
			np_rows[i].str_key = df_intern(make_lower_prefixed_key("n:", title, dd_slice_of(kbuf, sizeof kbuf)));
		}
		np_rows[i].key = df_hash_string(np_rows[i].str_key);

		char fbuf[DF_NAME_CAP];
		dd_string fam = family_name(title, dd_slice_of(fbuf, sizeof fbuf));
		uint64_t fcnt = 0;
		if (fam.len > 0)
		{
			(void)df_hash_get(&families, df_hash_string_nocase(fam), &fcnt);
		}
		df_filed_row* fr = (df_filed_row*)df_array_push(&filed);
		if (fr != NULL)
		{
			fr->r = np_rows[i];
			if (fam.len > 0 && fcnt >= 2)
			{
				fr->alone = false;
				fr->r.surname = df_intern(fam);
				fr->r.depth = 1;
				fr->r.template_index = PEOPLE_CHILD;
				fr->by = fr->r.surname;
			}
			else
			{
				fr->alone = true;
				fr->r.surname = df_string_empty();
				fr->r.depth = 0;
				fr->by = fam.len > 0 ? df_intern(fam) : df_intern(title);
			}
		}
		else
		{
			df_array_free(&np_rows[i].overview_people);
			df_array_free(&np_rows[i].file_people);
		}
	}
	df_array_free(&named);
	df_hash_free(&families);

	(void)df_array_sort(&filed, cmp_filed_row, NULL);

	dd_string last_surname = df_string_empty();
	const df_filed_row* fp = (const df_filed_row*)filed.p;
	for (size_t i = 0; i < filed.count; ++i)
	{
		if (!fp[i].alone && !df_text_ieq(last_surname, fp[i].r.surname))
		{
			last_surname = fp[i].r.surname;
			df_face_row* hdr = (df_face_row*)df_array_push(&g_faces.rows);
			if (hdr != NULL)
			{
				df_array_init(&hdr->overview_people, sizeof(int32_t));
				df_array_init(&hdr->file_people, sizeof(int32_t));
				hdr->what = DF_FACE_ROW_SURNAME;
				hdr->template_index = PEOPLE_SURNAME;
				hdr->surname = last_surname;
				hdr->has_children = true;
				const bool collapsed = df_view_faces_surname_collapsed(last_surname);
				hdr->icon = collapsed ? DF_ICON_RIGHT : DF_ICON_DOWN;
				hdr->ui_state = collapsed ? 0 : UI_ITEM_EXPANDED;
				df_text_copy(dd_slice_of(hdr->title, sizeof hdr->title), last_surname);
				char sbuf[DF_NAME_CAP + 8];
				hdr->str_key = df_intern(make_lower_prefixed_key("s:", last_surname, dd_slice_of(sbuf, sizeof sbuf)));
				hdr->key = df_hash_string(hdr->str_key);
			}
		}
		else if (fp[i].alone)
		{
			last_surname = df_string_empty();
		}

		if (fp[i].alone || !df_view_faces_surname_collapsed(fp[i].r.surname))
		{
			df_face_row* dst = (df_face_row*)df_array_push(&g_faces.rows);
			if (dst != NULL)
			{
				*dst = fp[i].r;
			}
			else
			{
				df_face_row tmp = fp[i].r;
				df_array_free(&tmp.overview_people);
				df_array_free(&tmp.file_people);
			}
		}
		else
		{
			df_face_row tmp = fp[i].r;
			df_array_free(&tmp.overview_people);
			df_array_free(&tmp.file_people);
		}
	}
	df_array_free(&filed);

	/* Open at face / open person */
	dd_string open_key = df_string_empty();
	bool has_focus_face = false;
	uint32_t focus_face = 0;
	if (g_faces.has_open_face && o != NULL && o->book_generation == g_faces.book_generation &&
	    g_faces.open_face < df_face_store_face_count(o->store))
	{
		df_face_moved where = df_view_faces_placement_of(g_faces.open_face);
		open_key = where.offer_key.len > 0 ? where.offer_key : where.row_key;
		has_focus_face = true;
		focus_face = g_faces.open_face;
		g_faces.has_open_face = false;
	}
	if (g_faces.open_person[0] != '\0')
	{
		dd_string op_sv = df_text_of(dd_view_of((const uint8_t*)g_faces.open_person, sizeof g_faces.open_person));
		const df_face_row* rp = (const df_face_row*)g_faces.rows.p;
		for (size_t i = 0; i < g_faces.rows.count; ++i)
		{
			dd_string rt = df_text_of(dd_view_of((const uint8_t*)rp[i].title, sizeof rp[i].title));
			if (df_face_row_is_named(&rp[i]) && df_text_ieq(rt, op_sv))
			{
				open_key = rp[i].str_key;
				break;
			}
		}
		if (open_key.len > 0)
		{
			g_faces.open_person[0] = '\0';
		}
	}

	if (open_key.len > 0)
	{
		int32_t at = df_view_faces_find_row(open_key);
		if (at >= 0)
		{
			const df_face_row* rp = (const df_face_row*)g_faces.rows.p;
			df_view_faces_clear_surname_collapsed(rp[at].surname);
			df_array_clear(&g_faces.selected_row_keys);
			add_key_unique(&g_faces.selected_row_keys, open_key);
			g_faces.focus_row_key = open_key;
		}
	}

	/* Retain only keys still in rows */
	for (size_t i = g_faces.selected_row_keys.count; i-- > 0;)
	{
		const dd_string* kp = (const dd_string*)g_faces.selected_row_keys.p;
		if (df_view_faces_find_row(kp[i]) < 0)
		{
			df_array_remove(&g_faces.selected_row_keys, i);
		}
	}
	if (g_faces.selected_row_keys.count == 0 && g_faces.rows.count > 0)
	{
		if (g_faces.focus_row_key.len == 0 || df_view_faces_find_row(g_faces.focus_row_key) < 0)
		{
			const df_face_row* first = (const df_face_row*)g_faces.rows.p;
			add_key_unique(&g_faces.selected_row_keys, first->str_key);
			g_faces.focus_row_key = first->str_key;
		}
	}

	df_roster_release(roster);
	build_cells_internal(s, has_focus_face, focus_face);
}

/* ---- Building cells & headings ------------------------------------------------------------------------------- */

static int32_t cmp_cell_score_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_face_cell* ca = (const df_face_cell*)a;
	const df_face_cell* cb = (const df_face_cell*)b;
	if (ca->score > cb->score)
	{
		return -1;
	}
	if (ca->score < cb->score)
	{
		return 1;
	}
	return 0;
}

static void add_cell(const df_faces_shown* sh, df_member_kind kind, float score, bool hidden)
{
	df_face_cell* c = (df_face_cell*)df_array_push(&g_faces.cells);
	if (c == NULL)
	{
		return;
	}
	c->shown = *sh;
	char kbuf[DF_CROP_KEY_CAP];
	c->str_key = df_intern(df_faces_crop_key(sh, dd_slice_of(kbuf, sizeof kbuf)));
	/* Keep the low section IDs and the high-bit heading actions out of the record namespace. */
	c->key = (df_hash_string(c->str_key) & (UINT64_MAX >> 1)) | (UINT64_C(1) << 32);
	df_text_copy(dd_slice_of(c->caption, sizeof c->caption), sys_path_file_name(sh->path));
	c->member = kind;
	c->score = score;
	c->hidden = hidden;
	c->aspect_w = 1;
	c->aspect_h = 1;
}

static void add_face_cell(const df_face_store* store, uint32_t face, df_member_kind kind, float score, bool hidden)
{
	df_faces_shown sh = df_faces_shown_of(store, face);
	add_cell(&sh, kind, score, hidden);
}

static void add_heading(dd_string text, dd_string label, size_t before, const df_face_heading_action* actions,
                        size_t action_count, dd_string key)
{
	df_face_heading* h = (df_face_heading*)df_array_push(&g_faces.headings);
	if (h == NULL)
	{
		return;
	}
	df_text_copy(dd_slice_of(h->text, sizeof h->text), text);
	df_text_copy(dd_slice_of(h->label, sizeof h->label), label);
	h->before = before;
	h->button_count = (uint32_t)(action_count < 2 ? action_count : 2);
	for (uint32_t i = 0; i < h->button_count; ++i)
	{
		h->buttons[i].action = actions[i];
	}
	h->key = df_intern(key);
}

static void invalidate_heading_actions(void)
{
	g_faces.heading_base = (UINT64_C(1) << 63) |
	                       (g_faces.heading_base + 1 + (uint64_t)g_faces.headings.count * UI_SECTION_ACTIONS);
}

static df_face_heading_button* heading_button(uint64_t key, int32_t* heading)
{
	const uint64_t offset = key - g_faces.heading_base;
	const uint64_t index = offset / UI_SECTION_ACTIONS;
	const uint32_t slot = (uint32_t)(offset % UI_SECTION_ACTIONS);
	if (index >= g_faces.headings.count)
	{
		return NULL;
	}
	df_face_heading* h = df_array_at(&g_faces.headings, (size_t)index);
	if (slot >= h->button_count || h->buttons[slot].key != key)
	{
		return NULL;
	}
	*heading = (int32_t)index;
	return &h->buttons[slot];
}

static void build_cells_internal(df_view_state* s, bool has_focus_face, uint32_t focus_face)
{
	if (g_faces.headings.count > 0 && g_faces.block.faces_tiles.items.scroll.offset.y > 0.0 &&
	    g_faces.test_anchor_key.len == 0)
	{
		const df_face_heading* prev_hp = (const df_face_heading*)g_faces.headings.p;
		const float scroll_y = (float)g_faces.block.faces_tiles.items.scroll.offset.y;
		size_t anchor_i = g_faces.headings.count - 1u;
		for (size_t i = 0; i < g_faces.headings.count; ++i)
		{
			if (prev_hp[i].bounds.y >= scroll_y)
			{
				anchor_i = i;
				break;
			}
		}
		if (prev_hp[anchor_i].key.len > 0)
		{
			g_faces.test_anchor_key = prev_hp[anchor_i].key;
			g_faces.test_anchor_screen_y = prev_hp[anchor_i].bounds.y - scroll_y;
		}
	}

	df_array_clear(&g_faces.people_review);
	df_array_clear(&g_faces.cells);
	invalidate_heading_actions();
	df_array_clear(&g_faces.headings);
	df_array_clear(&g_faces.sections);
	g_faces.faces_title[0] = '\0';
	g_faces.faces_detail[0] = '\0';
	g_faces.review_person[0] = '\0';
	g_faces.header_link_is_years = false;

	df_array sel_rows;
	df_array_init(&sel_rows, sizeof(int32_t));
	(void)df_view_faces_selected_rows(&sel_rows);
	const int32_t* srows = (const int32_t*)sel_rows.p;
	const df_face_row* rows = (const df_face_row*)g_faces.rows.p;

	if (sel_rows.count > 1)
	{
		for (size_t i = 0; i < sel_rows.count; ++i)
		{
			const int32_t ri = srows[i];
			df_face_person_preview* pv = (df_face_person_preview*)df_array_push(&g_faces.people_review);
			if (pv != NULL)
			{
				pv->key = rows[ri].key;
				pv->row = ri;
				df_text_copy(dd_slice_of(pv->title, sizeof pv->title),
				             df_text_of(dd_view_of((const uint8_t*)rows[ri].title, sizeof rows[ri].title)));
				df_text_copy(dd_slice_of(pv->detail, sizeof pv->detail),
				             df_text_of(dd_view_of((const uint8_t*)rows[ri].detail, sizeof rows[ri].detail)));
			}
		}
		df_text_copy(dd_slice_of(g_faces.faces_title, sizeof g_faces.faces_title), df_tt(DF_T_FACES_PEOPLE));
		df_text_copy(dd_slice_of(g_faces.faces_detail, sizeof g_faces.faces_detail), df_tt(DF_T_FACES_REVIEW_HINT));
		g_faces.pane = DF_FACE_PANE_GROUPS;
	}
	else if (sel_rows.count == 1)
	{
		const df_face_row* r = &rows[srows[0]];
		dd_string rtitle = df_text_of(dd_view_of((const uint8_t*)r->title, sizeof r->title));
		df_text_copy(dd_slice_of(g_faces.faces_title, sizeof g_faces.faces_title), rtitle);
		const bool is_named = df_face_row_is_named(r);
		if (is_named)
		{
			df_text_copy(dd_slice_of(g_faces.review_person, sizeof g_faces.review_person), rtitle);
			g_faces.header_link_is_years = true;
		}

		const df_overview* o = g_faces.model != NULL ? g_faces.model->overview : NULL;
		const df_face_store* store = g_faces.model != NULL ? g_faces.model->store : NULL;
		size_t not_faces_listed = 0;
		const bool editable = df_view_faces_book_editable(s);

		if (is_named)
		{
			const int32_t* oidx = (const int32_t*)r->overview_people.p;
			for (size_t i = 0; i < r->overview_people.count; ++i)
			{
				const df_face_person* op = (const df_face_person*)df_array_at(&o->people, (size_t)oidx[i]);
				const df_person_member* mp = (const df_person_member*)op->confirmed.p;
				for (size_t mi = 0; mi < op->confirmed.count; ++mi)
				{
					if (!df_view_faces_find_moved(mp[mi].face, NULL))
					{
						add_face_cell(store, mp[mi].face, mp[mi].kind, mp[mi].score, false);
					}
				}
			}
			const df_face_moved* mv = (const df_face_moved*)g_faces.moved.p;
			for (size_t mi = 0; mi < g_faces.moved.count; ++mi)
			{
				if (dd_string_eq(mv[mi].row_key, r->str_key))
				{
					add_face_cell(store, mv[mi].face, mv[mi].kind, mv[mi].score, false);
				}
			}
			const int32_t* fidx = (const int32_t*)r->file_people.p;
			for (size_t i = 0; i < r->file_people.count; ++i)
			{
				const df_faces_view_person* fp = (const df_faces_view_person*)df_array_at(&g_faces.model->people,
				                                                                          (size_t)fidx[i]);
				const df_faces_shown* np = (const df_faces_shown*)fp->named.p;
				for (size_t ni = 0; ni < fp->named.count; ++ni)
				{
					if (!np[ni].has_face ||
					    (r->overview_people.count == 0 && !df_view_faces_find_moved(np[ni].face, NULL)))
					{
						add_cell(&np[ni], DF_MEMBER_NAMED, DF_NOT_COMPARED, false);
					}
				}
			}

			const size_t held = g_faces.cells.count;
			if (held > 0)
			{
				if (g_faces.moved.count > 0 || r->overview_people.count > 1)
				{
					/* Sort held portion by score desc */
					df_array tmp;
					df_array_init(&tmp, sizeof(df_face_cell));
					(void)df_array_append(&tmp, dd_view_of(g_faces.cells.p, held * sizeof(df_face_cell)));
					(void)df_array_sort(&tmp, cmp_cell_score_desc, NULL);
					memcpy(g_faces.cells.p, tmp.p, held * sizeof(df_face_cell));
					df_array_free(&tmp);
				}
				add_heading(df_tt(DF_T_FACES_CONFIRMED), df_string_empty(), 0, NULL, 0, df_cs("confirmed"));
			}

			for (size_t i = 0; i < r->overview_people.count; ++i)
			{
				const df_face_person* op = (const df_face_person*)df_array_at(&o->people, (size_t)oidx[i]);
				const df_person_member* mp = (const df_person_member*)op->suggested.p;
				for (size_t mi = 0; mi < op->suggested.count; ++mi)
				{
					if (!df_view_faces_find_moved(mp[mi].face, NULL))
					{
						add_face_cell(store, mp[mi].face, mp[mi].kind, mp[mi].score, false);
					}
				}
			}
			for (size_t mi = 0; mi < g_faces.moved.count; ++mi)
			{
				if (dd_string_eq(mv[mi].offer_key, r->str_key))
				{
					add_face_cell(store, mv[mi].face, DF_MEMBER_SUGGESTED, mv[mi].score, false);
				}
			}
			if (g_faces.cells.count > held)
			{
				df_face_heading_action acts[1] = {DF_HEADING_ACTION_CONFIRM_ALL};
				add_heading(df_tt(DF_T_FACES_SUGGESTED), df_string_empty(), held, acts, editable ? 1u : 0u,
				            df_cs("suggested"));
				if (g_faces.moved.count > 0 || r->overview_people.count > 1)
				{
					const size_t sug_n = g_faces.cells.count - held;
					df_array tmp;
					df_array_init(&tmp, sizeof(df_face_cell));
					(void)df_array_append(&tmp, dd_view_of(g_faces.cells.p + held * sizeof(df_face_cell),
					                                       sug_n * sizeof(df_face_cell)));
					(void)df_array_sort(&tmp, cmp_cell_score_desc, NULL);
					memcpy(g_faces.cells.p + held * sizeof(df_face_cell), tmp.p, sug_n * sizeof(df_face_cell));
					df_array_free(&tmp);
				}
			}
		}
		else if (o != NULL && store != NULL && r->what == DF_FACE_ROW_UNKNOWN)
		{
			const df_array* list = df_overview_unknown_for_review(o);
			const uint32_t* lp = (const uint32_t*)list->p;
			const size_t unclear_from = o->unknown_by_similarity.count == 0 ? list->count : o->unclear_from;

			df_array runs;
			df_array others;
			df_array unclear;
			df_array unlike;
			df_array_init(&runs, sizeof(df_array));
			df_array_init(&others, sizeof(uint32_t));
			df_array_init(&unclear, sizeof(uint32_t));
			df_array_init(&unlike, sizeof(uint32_t));

			size_t at = 0;
			const uint32_t* run_lens = (const uint32_t*)o->unknown_runs.p;
			for (size_t ri = 0; ri < o->unknown_runs.count; ++ri)
			{
				const size_t run_end = at + run_lens[ri] < list->count ? at + run_lens[ri] : list->count;
				df_array run;
				df_array_init(&run, sizeof(uint32_t));
				size_t here = 0;
				for (size_t i = at; i < run_end; ++i)
				{
					if (!in_scope(lp[i]))
					{
						continue;
					}
					++here;
					if (!df_view_faces_find_moved(lp[i], NULL))
					{
						uint32_t* fslot = (uint32_t*)df_array_push(&run);
						if (fslot != NULL)
						{
							*fslot = lp[i];
						}
					}
				}
				if (here == 1)
				{
					(void)df_array_append(&others, df_array_bytes(&run));
					df_array_free(&run);
				}
				else if (run.count > 0)
				{
					df_array* rslot = (df_array*)df_array_push(&runs);
					if (rslot != NULL)
					{
						*rslot = run;
					}
					else
					{
						df_array_free(&run);
					}
				}
				else
				{
					df_array_free(&run);
				}
				at = run_end;
			}

			const size_t first_end = unclear_from < list->count ? unclear_from : list->count;
			for (size_t i = at; i < first_end; ++i)
			{
				if (in_scope(lp[i]) && !df_view_faces_find_moved(lp[i], NULL))
				{
					df_array* dst = df_overview_is_probably_not_a_face(o, lp[i]) ? &unlike : &others;
					uint32_t* fslot = (uint32_t*)df_array_push(dst);
					if (fslot != NULL)
					{
						*fslot = lp[i];
					}
				}
			}

			const df_face_moved* mv = (const df_face_moved*)g_faces.moved.p;
			for (size_t mi = 0; mi < g_faces.moved.count; ++mi)
			{
				if (dd_string_eq(mv[mi].row_key, r->str_key) && in_scope(mv[mi].face))
				{
					df_array* dst = df_overview_is_probably_not_a_face(o, mv[mi].face) ? &unlike : &others;
					uint32_t* fslot = (uint32_t*)df_array_push(dst);
					if (fslot != NULL)
					{
						*fslot = mv[mi].face;
					}
				}
			}

			const size_t second_start = at > unclear_from ? at : unclear_from;
			for (size_t i = second_start; i < list->count; ++i)
			{
				if (in_scope(lp[i]) && !df_view_faces_find_moved(lp[i], NULL))
				{
					df_array* dst = df_overview_is_probably_not_a_face(o, lp[i]) ? &unlike : &unclear;
					uint32_t* fslot = (uint32_t*)df_array_push(dst);
					if (fslot != NULL)
					{
						*fslot = lp[i];
					}
				}
			}

			df_array keys;
			df_array_init(&keys, sizeof(dd_string));
			unknown_order_arrange(&runs, &others, &unclear, &unlike, &keys);

			const df_face_heading_action name_hide_acts[2] = {DF_HEADING_ACTION_NAME, DF_HEADING_ACTION_HIDE};
			const df_face_heading_action hide_acts[1] = {DF_HEADING_ACTION_HIDE};
			const df_face_heading_action not_faces_acts[1] = {DF_HEADING_ACTION_NOT_FACES};

			df_array* run_p = (df_array*)runs.p;
			const dd_string* kp = (const dd_string*)keys.p;
			for (size_t k = 0; k < runs.count; ++k)
			{
				const size_t heading_at = g_faces.cells.count;
				const uint32_t* fp = (const uint32_t*)run_p[k].p;
				for (size_t fi = 0; fi < run_p[k].count; ++fi)
				{
					add_face_cell(store, fp[fi], DF_MEMBER_UNKNOWN, 0.0f, false);
				}
				char hbuf[DF_LINE_CAP];
				dd_string sim = df_tt(DF_T_FACES_SIMILAR);
				snprintf(hbuf, sizeof hbuf, "%.*s \xC2\xB7 %zu", (int)sim.len, (const char*)sim.p, run_p[k].count);
				add_heading(df_text_of(dd_view_of((const uint8_t*)hbuf, sizeof hbuf)), sim, heading_at, name_hide_acts,
				            editable ? 2u : 0u, k < keys.count ? kp[k] : df_cs("run"));
				df_array_free(&run_p[k]);
			}

			const size_t others_at = g_faces.cells.count;
			const uint32_t* op_ids = (const uint32_t*)others.p;
			for (size_t i = 0; i < others.count; ++i)
			{
				add_face_cell(store, op_ids[i], DF_MEMBER_UNKNOWN, 0.0f, false);
			}
			if (g_faces.cells.count > others_at)
			{
				add_heading(df_tt(DF_T_FACES_OTHER), df_string_empty(), others_at, hide_acts, editable ? 1u : 0u,
				            df_cs("other"));
			}

			const size_t unclear_at = g_faces.cells.count;
			const uint32_t* ucp = (const uint32_t*)unclear.p;
			for (size_t i = 0; i < unclear.count; ++i)
			{
				add_face_cell(store, ucp[i], DF_MEMBER_UNKNOWN, 0.0f, false);
			}
			if (g_faces.cells.count > unclear_at)
			{
				add_heading(df_tt(DF_T_FACES_UNCLEAR), df_string_empty(), unclear_at, hide_acts, editable ? 1u : 0u,
				            df_cs("unclear"));
			}

			const size_t unlike_at = g_faces.cells.count;
			const uint32_t* ulp = (const uint32_t*)unlike.p;
			for (size_t i = 0; i < unlike.count; ++i)
			{
				add_face_cell(store, ulp[i], DF_MEMBER_UNKNOWN, 0.0f, false);
				df_face_cell* last = (df_face_cell*)df_array_last(&g_faces.cells);
				if (last != NULL)
				{
					last->probably_not_face = true;
				}
			}
			if (g_faces.cells.count > unlike_at)
			{
				add_heading(df_tt(DF_T_FACES_PROBABLY_NOT_FACES), df_string_empty(), unlike_at, not_faces_acts,
				            editable ? 1u : 0u, df_cs("probably_not_faces"));
			}

			df_array_free(&keys);
			df_array_free(&runs);
			df_array_free(&others);
			df_array_free(&unclear);
			df_array_free(&unlike);
		}
		else if (r->what == DF_FACE_ROW_HIDDEN_FACES && g_faces.model != NULL)
		{
			const df_array* hidden = &g_faces.model->hidden_regions;
			const df_array* not_faces = &g_faces.model->not_face_regions;
			df_array hidden_ids;
			df_array not_faces_ids;
			df_array_init(&hidden_ids, sizeof(uint32_t));
			df_array_init(&not_faces_ids, sizeof(uint32_t));

			const uint32_t* hp = o != NULL ? (const uint32_t*)o->hidden.p : NULL;
			for (size_t i = 0; o != NULL && i < o->hidden.count; ++i)
			{
				if (!df_view_faces_find_moved(hp[i], NULL))
				{
					df_array* dst = df_overview_is_not_a_face(o, hp[i]) ? &not_faces_ids : &hidden_ids;
					uint32_t* slot = (uint32_t*)df_array_push(dst);
					if (slot != NULL)
					{
						*slot = hp[i];
					}
				}
			}
			const df_face_moved* mv = (const df_face_moved*)g_faces.moved.p;
			for (size_t mi = 0; store != NULL && mi < g_faces.moved.count; ++mi)
			{
				if (dd_string_eq(mv[mi].row_key, r->str_key))
				{
					df_array* dst = mv[mi].not_a_face ? &not_faces_ids : &hidden_ids;
					uint32_t* slot = (uint32_t*)df_array_push(dst);
					if (slot != NULL)
					{
						*slot = mv[mi].face;
					}
				}
			}

			if (hidden_ids.count > 0 || hidden->count > 0)
			{
				add_heading(df_tt(DF_T_FACES_HIDDEN_SECTION), df_string_empty(), g_faces.cells.count, NULL, 0,
				            df_cs("hidden"));
				const uint32_t* ids = (const uint32_t*)hidden_ids.p;
				for (size_t i = 0; i < hidden_ids.count; ++i)
				{
					add_face_cell(store, ids[i], DF_MEMBER_UNKNOWN, 0.0f, true);
				}
				for (size_t i = 0; i < hidden->count; ++i)
				{
					add_cell(df_array_at(hidden, i), DF_MEMBER_NAMED, DF_NOT_COMPARED, true);
				}
			}
			if (not_faces_ids.count > 0 || not_faces->count > 0)
			{
				add_heading(df_tt(DF_T_FACES_NOT_FACES_SECTION), df_string_empty(), g_faces.cells.count, NULL, 0,
				            df_cs("not_faces"));
				const uint32_t* ids = (const uint32_t*)not_faces_ids.p;
				const size_t start = g_faces.cells.count;
				for (size_t i = 0; i < not_faces_ids.count; ++i)
				{
					add_face_cell(store, ids[i], DF_MEMBER_UNKNOWN, 0.0f, true);
				}
				for (size_t i = 0; i < not_faces->count; ++i)
				{
					add_cell(df_array_at(not_faces, i), DF_MEMBER_NAMED, DF_NOT_COMPARED, true);
				}
				not_faces_listed = g_faces.cells.count - start;
				for (size_t i = start; i < g_faces.cells.count; ++i)
				{
					df_face_cell* cell = df_array_at(&g_faces.cells, i);
					cell->not_a_face = true;
				}
			}
			df_array_free(&hidden_ids);
			df_array_free(&not_faces_ids);
		}

		if (r->what == DF_FACE_ROW_HIDDEN_FACES)
		{
			format_count_hidden(g_faces.cells.count - not_faces_listed, not_faces_listed,
			                    dd_slice_of(g_faces.faces_detail, sizeof g_faces.faces_detail));
		}
		else
		{
			format_count_faces(g_faces.cells.count, dd_slice_of(g_faces.faces_detail, sizeof g_faces.faces_detail));
		}

		const dd_slice_u8 detail = dd_slice_of(g_faces.faces_detail, sizeof g_faces.faces_detail);
		if (r->what == DF_FACE_ROW_UNKNOWN && !df_faces_scope_is_empty(g_faces.scope))
		{
			char where_buf[DF_LINE_CAP];
			dd_string where = df_format1(df_tt(DF_T_FACES_IN_FOLDER_FMT), g_faces.scope.folder,
			                             dd_slice_of(where_buf, sizeof where_buf));
			if (scope_ready())
			{
				(void)df_text_append(detail, df_cs(" \xC2\xB7 "));
				(void)df_text_append(detail, where);
			}
			else
			{
				(void)df_text_copy(detail, where);
			}
		}
		if (r->what == DF_FACE_ROW_UNKNOWN && g_faces.cells.count > 0)
		{
			(void)df_text_append(detail, df_cs(" \xC2\xB7 "));
			(void)df_text_append(detail, df_tt(DF_T_FACES_UNKNOWN_ORDER));
		}
	}
	df_array_free(&sel_rows);

	/* Retain cell selection */
	for (size_t i = g_faces.selected_cell_keys.count; i-- > 0;)
	{
		const dd_string* kp = (const dd_string*)g_faces.selected_cell_keys.p;
		const df_face_cell* cp = (const df_face_cell*)g_faces.cells.p;
		bool found = false;
		for (size_t ci = 0; ci < g_faces.cells.count; ++ci)
		{
			if (dd_string_eq(cp[ci].str_key, kp[i]))
			{
				found = true;
				break;
			}
		}
		if (!found)
		{
			df_array_remove(&g_faces.selected_cell_keys, i);
		}
	}

	if (has_focus_face)
	{
		const df_face_cell* cp = (const df_face_cell*)g_faces.cells.p;
		for (size_t i = 0; i < g_faces.cells.count; ++i)
		{
			if (cp[i].shown.has_face && cp[i].shown.face == focus_face)
			{
				df_array_clear(&g_faces.selected_cell_keys);
				add_key_unique(&g_faces.selected_cell_keys, cp[i].str_key);
				g_faces.focus_cell_key = cp[i].str_key;
				g_faces.pane = DF_FACE_PANE_FACES;
				g_faces.reveal_face = true;
				break;
			}
		}
	}

	/* Build ui_section array from headings for UI_TILES */
	df_face_heading* hp = (df_face_heading*)g_faces.headings.p;
	if (g_faces.headings.count > 0 && g_faces.cells.count > 0)
	{
		if (hp[0].before > 0)
		{
			ui_section* sec = (ui_section*)df_array_push(&g_faces.sections);
			if (sec != NULL)
			{
				sec->first = 0;
				sec->count = (uint32_t)hp[0].before;
				sec->title = df_text_of(dd_view_of((const uint8_t*)g_faces.faces_title, sizeof g_faces.faces_title));
				sec->key = 1;
			}
		}
		for (size_t i = 0; i < g_faces.headings.count; ++i)
		{
			size_t next = (i + 1 < g_faces.headings.count) ? hp[i + 1].before : g_faces.cells.count;
			if (next > hp[i].before)
			{
				ui_section* sec = (ui_section*)df_array_push(&g_faces.sections);
				if (sec != NULL)
				{
					sec->first = (uint32_t)hp[i].before;
					sec->count = (uint32_t)(next - hp[i].before);
					sec->title = df_text_of(dd_view_of((const uint8_t*)hp[i].text, sizeof hp[i].text));
					sec->key = (uint64_t)(i + 2);
					for (uint32_t j = 0; j < hp[i].button_count; ++j)
					{
						df_face_heading_button* b = &hp[i].buttons[j];
						b->key = g_faces.heading_base + i * UI_SECTION_ACTIONS + j;
						sec->actions[j] = (ui_section_action){.key = b->key,
						                                      .name = df_view_faces_heading_action_text(b->action),
						                                      .icon = (uint32_t)df_view_faces_heading_action_icon(
																  b->action)};
					}
				}
			}
		}
	}

	apply_selection_to_records();
	bind_collections();
	if (g_faces.reveal_face)
	{
		const int32_t focus = df_view_faces_focus_cell();
		if (focus >= 0)
		{
			const df_face_cell* cells = (const df_face_cell*)g_faces.cells.p;
			ui_reveal(&g_faces.block.view, DF_FACES_ID_FACES_TILES, cells[focus].key);
		}
		g_faces.reveal_face = false;
	}
	update_bars_and_links(s);
	df_view_faces_changed(s, true);
}

/* ---- Libdesktop bindings & view definitions ------------------------------------------------------------------- */

enum
{
	PEOPLE_KEY = 1,
	PEOPLE_TITLE,
	PEOPLE_DETAIL,
	PEOPLE_ICON,
	PEOPLE_PREVIEWS
};

static const ui_field people_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_face_row, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(df_face_row, title), .size = DF_NAME_CAP},
	{.use = UI_USE_SUBTITLE, .type = UI_TYPE_CHARS, .at = offsetof(df_face_row, detail), .size = DF_LINE_CAP},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(df_face_row, icon)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_U32, .at = offsetof(df_face_row, preview_count)},
	{.use = UI_USE_TEMPLATE, .type = UI_TYPE_U8, .at = offsetof(df_face_row, template_index)},
	{.use = UI_USE_DEPTH, .type = UI_TYPE_U8, .at = offsetof(df_face_row, depth)},
	{.use = UI_USE_HAS_CHILDREN, .type = UI_TYPE_BOOL, .at = offsetof(df_face_row, has_children)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_face_row, ui_state)},
};

static const ui_def person_row[] = {
	{.kind = UI_ROW, .children = 2, .pad_x = 4, .gap = 8},
	{.kind = UI_PICTURE, .style = UI_PICTURE_STACK, .field = PEOPLE_PREVIEWS, .height = 40},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = DF_GAP_NOTE, .align = UI_JUSTIFY_CENTRE},
	{.kind = UI_LABEL, .field = PEOPLE_TITLE},
	{.kind = UI_LABEL, .field = PEOPLE_DETAIL, .style = UI_TEXT_MUTED},
};

static const ui_def child_row[] = {
	{.kind = UI_ROW, .children = 3, .pad_x = 4, .gap = 8},
	{.kind = UI_SPACER, .width = 2},
	{.kind = UI_PICTURE, .style = UI_PICTURE_STACK, .field = PEOPLE_PREVIEWS, .height = 40},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = DF_GAP_NOTE, .align = UI_JUSTIFY_CENTRE},
	{.kind = UI_LABEL, .field = PEOPLE_TITLE},
	{.kind = UI_LABEL, .field = PEOPLE_DETAIL, .style = UI_TEXT_MUTED},
};

static const ui_def surname_row[] = {
	{.kind = UI_ROW, .children = 2, .pad_x = 4, .gap = 8},
	{.kind = UI_ICON, .field = PEOPLE_ICON},
	{.kind = UI_LABEL, .field = PEOPLE_TITLE, .grow = 1},
};

static const ui_template people_templates[] = {
	[PEOPLE_PERSON] = {.def = person_row, .count = sizeof person_row / sizeof person_row[0], .height = 50},
	[PEOPLE_CHILD] = {.def = child_row, .count = sizeof child_row / sizeof child_row[0], .height = 50},
	[PEOPLE_SURNAME] = {.def = surname_row, .count = sizeof surname_row / sizeof surname_row[0], .height = 32},
};

static const ui_field faces_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_face_cell, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(df_face_cell, caption), .size = DF_NAME_CAP},
	{.use = UI_USE_SUBTITLE, .type = UI_TYPE_CHARS, .at = offsetof(df_face_cell, detail), .size = DF_LINE_CAP},
	{.use = UI_USE_ASPECT, .type = UI_TYPE_WH32, .at = offsetof(df_face_cell, aspect_w)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_face_cell, ui_state)},
};

static const ui_field review_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_face_person_preview, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(df_face_person_preview, title), .size = DF_NAME_CAP},
	{.use = UI_USE_SUBTITLE,
     .type = UI_TYPE_CHARS,
     .at = offsetof(df_face_person_preview, detail),
     .size = DF_LINE_CAP},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_face_person_preview, ui_state)},
};

static const ui_def faces_view_def[] = {
	{.kind = UI_SPLIT,
     .children = 2,
     .id = DF_FACES_ID_SPLIT,
     .style = UI_SPLIT_ROW,
     .min = DF_PEOPLE_MIN_WIDTH,
     .flags = UI_POINTER,
     .state = offsetof(df_faces_view_block, split)},
	{.kind = UI_COLUMN,
     .children = 5,
     .id = DF_FACES_ID_PEOPLE_COL,
     .width = DF_PEOPLE_WIDTH,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_faces_view_block, people_col)},
	{.kind = UI_LABEL,
     .id = DF_FACES_ID_PEOPLE_TITLE,
     .style = UI_TEXT_HEADING,
     .label = DF_T_FACES_PEOPLE,
     .state = offsetof(df_faces_view_block, people_title)},
	{.kind = UI_LABEL,
     .id = DF_FACES_ID_PEOPLE_SUBTITLE,
     .style = UI_TEXT_MUTED,
     .label = DF_T_COLLECTION_TITLE,
     .state = offsetof(df_faces_view_block, people_subtitle)},
	{.kind = UI_LABEL,
     .id = DF_FACES_ID_NO_MATCHES,
     .buffer = offsetof(df_faces_view_block, people_message),
     .capacity = sizeof(((df_faces_view_block*)0)->people_message),
     .flags = UI_HIDDEN | UI_WRAP,
     .state = offsetof(df_faces_view_block, no_matches)},
	{.kind = UI_BUTTON,
     .id = DF_FACES_ID_CLEAR_FILTER,
     .label = DF_T_FACES_CLEAR_FILTER,
     .style = UI_BUTTON_LINK,
     .flags = UI_HIDDEN,
     .state = offsetof(df_faces_view_block, clear_filter)},
	{.kind = UI_LIST,
     .id = DF_FACES_ID_PEOPLE_LIST,
     .style = UI_LIST_ROUNDED | UI_LIST_DISCLOSURE,
     .grow = 1,
     .flags = UI_DROP | UI_TOOLTIP | UI_SCROLL_SPLIT_RAIL,
     .state = offsetof(df_faces_view_block, people_list)},
	{.kind = UI_COLUMN,
     .children = 6,
     .id = DF_FACES_ID_FACES_COL,
     .grow = 1,
     .pad = 12,
     .gap = DF_GAP_CONTROL,
     .state = offsetof(df_faces_view_block, faces_col)},
	{.kind = UI_BUTTON,
     .id = DF_FACES_ID_FACES_TITLE_BTN,
     .style = UI_BUTTON_LINK,
     .icon = DF_ICON_RENAME,
     .flags = UI_HIDDEN | UI_TOOLTIP,
     .state = offsetof(df_faces_view_block, faces_title_btn),
     .buffer = offsetof(df_faces_view_block, faces_title_buf),
     .capacity = sizeof(((df_faces_view_block*)0)->faces_title_buf)},
	{.kind = UI_LABEL,
     .id = DF_FACES_ID_FACES_TITLE_LBL,
     .state = offsetof(df_faces_view_block, faces_title_lbl),
     .buffer = offsetof(df_faces_view_block, faces_title_buf),
     .capacity = sizeof(((df_faces_view_block*)0)->faces_title_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 8, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .id = DF_FACES_ID_FACES_DETAIL,
     .flags = UI_WRAP,
     .grow = 1,
     .state = offsetof(df_faces_view_block, faces_detail),
     .buffer = offsetof(df_faces_view_block, faces_detail_buf),
     .capacity = sizeof(((df_faces_view_block*)0)->faces_detail_buf)},
	{.kind = UI_BUTTON,
     .id = DF_FACES_ID_HEADER_LINK,
     .style = UI_BUTTON_LINK,
     .flags = UI_HIDDEN,
     .state = offsetof(df_faces_view_block, header_link),
     .buffer = offsetof(df_faces_view_block, header_link_buf),
     .capacity = sizeof(((df_faces_view_block*)0)->header_link_buf)},
	{.kind = UI_COLUMN,
     .children = 2,
     .id = DF_FACES_ID_TURN_ON_BOX,
     .gap = DF_GAP_CONTROL,
     .flags = UI_HIDDEN,
     .state = offsetof(df_faces_view_block, turn_on_box)},
	{.kind = UI_LABEL,
     .id = DF_FACES_ID_TURN_ON_TEXT,
     .label = DF_T_FACES_SEARCH_OFF,
     .flags = UI_WRAP,
     .state = offsetof(df_faces_view_block, turn_on_text)},
	{.kind = UI_BUTTON,
     .id = DF_FACES_ID_TURN_ON_BTN,
     .label = DF_T_FACE_SCAN,
     .flags = UI_PRIMARY,
     .state = offsetof(df_faces_view_block, turn_on_btn)},
	{.kind = UI_LABEL,
     .id = DF_FACES_ID_EMPTY_MSG,
     .flags = UI_HIDDEN | UI_WRAP,
     .state = offsetof(df_faces_view_block, empty_msg),
     .buffer = offsetof(df_faces_view_block, empty_msg_buf),
     .capacity = sizeof(((df_faces_view_block*)0)->empty_msg_buf)},
	{.kind = UI_SWITCH,
     .children = 2,
     .id = DF_FACES_ID_FACES_SWITCH,
     .grow = 1,
     .state = offsetof(df_faces_view_block, faces_switch)},
	{.kind = UI_TILES,
     .id = DF_FACES_ID_FACES_TILES,
     .grow = 1,
     .flags = UI_DRAG | UI_TOOLTIP,
     .state = offsetof(df_faces_view_block, faces_tiles),
     .buffer = offsetof(df_faces_view_block, rename_buf),
     .capacity = sizeof(((df_faces_view_block*)0)->rename_buf),
     .extra = offsetof(df_faces_view_block, rename_undo),
     .extra_capacity = sizeof(((df_faces_view_block*)0)->rename_undo)},
	{.kind = UI_LIST, .id = DF_FACES_ID_REVIEW_LIST, .grow = 1, .state = offsetof(df_faces_view_block, review_list)},
};

static const ui_def faces_panel_def[] = {
	{.kind = UI_SCROLL,
     .children = 1,
     .id = DF_FACES_PANEL_ID_SCROLL,
     .style = UI_SCROLL_VERTICAL,
     .state = offsetof(df_faces_panel_block, scroll)},
	{.kind = UI_COLUMN, .children = 15, .pad = 8, .gap = DF_GAP_CONTROL, .state = offsetof(df_faces_panel_block, root)},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_faces_panel_block, header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = DF_FACES_PANEL_ID_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_PERSON,
     .state = offsetof(df_faces_panel_block, info_icon)},
	{.kind = UI_LABEL,
     .id = DF_FACES_PANEL_ID_TITLE,
     .label = DF_T_COMMAND_FACES,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .state = offsetof(df_faces_panel_block, title)},
	{.kind = UI_LABEL,
     .id = DF_FACES_PANEL_ID_HINT,
     .label = DF_T_FACES_REVIEW_HINT,
     .flags = UI_WRAP,
     .state = offsetof(df_faces_panel_block, hint)},
	{.kind = UI_LABEL,
     .id = DF_FACES_PANEL_ID_LEARNS,
     .label = DF_T_FACES_LEARNS,
     .flags = UI_WRAP,
     .state = offsetof(df_faces_panel_block, learns)},
	{.kind = UI_CHECK,
     .id = DF_FACES_PANEL_ID_PHOTOS,
     .label = DF_T_FACE_SCAN_PHOTOS,
     .state = offsetof(df_faces_panel_block, photos)},
	{.kind = UI_CHECK,
     .id = DF_FACES_PANEL_ID_VIDEOS,
     .label = DF_T_FACE_SCAN_VIDEOS,
     .state = offsetof(df_faces_panel_block, videos)},
	{.kind = UI_LABEL,
     .id = DF_FACES_PANEL_ID_PROGRESS,
     .flags = UI_WRAP,
     .state = offsetof(df_faces_panel_block, progress),
     .buffer = offsetof(df_faces_panel_block, progress_buf),
     .capacity = sizeof(((df_faces_panel_block*)0)->progress_buf)},
	{.kind = UI_BUTTON,
     .id = DF_FACES_PANEL_ID_PAUSE,
     .state = offsetof(df_faces_panel_block, pause),
     .buffer = offsetof(df_faces_panel_block, pause_buf),
     .capacity = sizeof(((df_faces_panel_block*)0)->pause_buf)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_faces_panel_block, sep1)},
	{.kind = UI_LABEL,
     .id = DF_FACES_PANEL_ID_BACKUP_TITLE,
     .label = DF_T_FACES_BACKUP,
     .icon = DF_ICON_IMPORT,
     .state = offsetof(df_faces_panel_block, backup_title)},
	{.kind = UI_LABEL,
     .id = DF_FACES_PANEL_ID_BACKUP_INFO,
     .label = DF_T_FACES_BACKUP_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_faces_panel_block, backup_info)},
	{.kind = UI_BUTTON,
     .id = DF_FACES_PANEL_ID_EXPORT,
     .label = DF_T_COMMAND_FACE_EXPORT,
     .command = DF_CMD_FACE_EXPORT,
     .state = offsetof(df_faces_panel_block, export_btn)},
	{.kind = UI_BUTTON,
     .id = DF_FACES_PANEL_ID_IMPORT,
     .label = DF_T_COMMAND_FACE_IMPORT,
     .command = DF_CMD_FACE_IMPORT,
     .state = offsetof(df_faces_panel_block, import_btn)},
	{.kind = UI_LABEL,
     .id = DF_FACES_PANEL_ID_PRIVACY,
     .label = DF_T_FACES_EXPORT_PRIVACY,
     .flags = UI_WRAP,
     .state = offsetof(df_faces_panel_block, privacy)},
	{.kind = UI_LABEL,
     .id = DF_FACES_PANEL_ID_BOOK,
     .flags = UI_WRAP,
     .state = offsetof(df_faces_panel_block, book),
     .buffer = offsetof(df_faces_panel_block, book_buf),
     .capacity = sizeof(((df_faces_panel_block*)0)->book_buf)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_faces_panel_block, sep2)},
	{.kind = UI_BUTTON,
     .id = DF_FACES_PANEL_ID_DELETE,
     .label = DF_T_FACE_SEARCH_DELETE,
     .state = offsetof(df_faces_panel_block, delete_btn)},
};

/* The views' rows are their own from the start: their controls take updates before any window shows them. */
static df_view_faces_state g_faces = {
	.block = {.view = {.def = faces_view_def,
                       .count = (uint32_t)(sizeof faces_view_def / sizeof faces_view_def[0]),
                       .size = (uint32_t)sizeof(df_faces_view_block),
                       .name = DD_STR("faces")}},
	.panel = {.view = {.def = faces_panel_def,
                       .count = (uint32_t)(sizeof faces_panel_def / sizeof faces_panel_def[0]),
                       .size = (uint32_t)sizeof(df_faces_panel_block),
                       .name = DD_STR("faces_panel")}},
};

/* ui holds bound arrays until they are bound again, and a bind it refuses leaves the old binding in place, so a refused
   one unbinds: ui must never hold an array a rebuild has moved. */
static void bind_records(uint32_t id, ui_binding binding)
{
	const dd_status st = ui_bind(&g_faces.block.view, id, binding);
	if (st != DD_OK)
	{
		ui_unbind(&g_faces.block.view, id);
		df_log(df_cs("faces binding"), dd_status_name(st));
	}
}

/* Every rebuild binds again, shown or not: a rebuild while the view is away - a combine or a rename finishing - moves
   the arrays, and ui reads its binding the moment the view returns, before any new model has arrived. */
static void bind_collections(void)
{
	bind_records(DF_FACES_ID_PEOPLE_LIST, (ui_binding){
											  .fields = people_fields,
											  .templates = people_templates,
											  .template_count = sizeof people_templates / sizeof people_templates[0],
											  .field_count = (uint32_t)(sizeof people_fields / sizeof people_fields[0]),
											  .records = g_faces.rows.p,
											  .count = (uint32_t)g_faces.rows.count,
											  .stride = sizeof(df_face_row),
											  .generation = 1,
											  .tags[0] = df_array_tag(&g_faces.rows),
										  });

	g_faces.block.faces_tiles.minimap = 1;
	g_faces.block.faces_tiles.zoom = (float)(g_faces.tile_size > 0 ? g_faces.tile_size : DF_FACES_DEFAULT_TILE_SIZE);
	bind_records(DF_FACES_ID_FACES_TILES, (ui_binding){
											  .fields = faces_fields,
											  .field_count = (uint32_t)(sizeof faces_fields / sizeof faces_fields[0]),
											  .records = g_faces.cells.p,
											  .count = (uint32_t)g_faces.cells.count,
											  .stride = sizeof(df_face_cell),
											  .sections = (const ui_section*)g_faces.sections.p,
											  .section_count = (uint32_t)g_faces.sections.count,
											  .generation = 1,
											  .tags[0] = df_array_tag(&g_faces.cells),
											  .tags[2] = df_array_tag(&g_faces.sections),
										  });

	bind_records(DF_FACES_ID_REVIEW_LIST, (ui_binding){
											  .fields = review_fields,
											  .field_count = (uint32_t)(sizeof review_fields / sizeof review_fields[0]),
											  .records = g_faces.people_review.p,
											  .count = (uint32_t)g_faces.people_review.count,
											  .stride = sizeof(df_face_person_preview),
											  .generation = 1,
											  .tags[0] = df_array_tag(&g_faces.people_review),
										  });

	g_faces.block.faces_switch.shown = g_faces.people_review.count > 0 ? 1u : 0u;
	ui_update(&g_faces.block.view, DF_FACES_ID_FACES_SWITCH);
}

static void update_bars_and_links(df_view_state* s)
{
	if (!g_faces.active)
	{
		return;
	}

	dd_string title_sv = g_faces.faces_title[0] != '\0'
	                         ? df_text_of(dd_view_of((const uint8_t*)g_faces.faces_title, sizeof g_faces.faces_title))
	                         : df_tt(DF_T_COMMAND_FACES);
	df_text_copy(dd_slice_of(g_faces.block.faces_title_buf, sizeof g_faces.block.faces_title_buf), title_sv);
	df_text_copy(dd_slice_of(g_faces.block.faces_detail_buf, sizeof g_faces.block.faces_detail_buf),
	             df_text_of(dd_view_of((const uint8_t*)g_faces.faces_detail, sizeof g_faces.faces_detail)));

	bool can_rename_title = false;
	df_array sel_rows;
	df_array_init(&sel_rows, sizeof(int32_t));
	(void)df_view_faces_selected_rows(&sel_rows);
	if (sel_rows.count == 1)
	{
		can_rename_title = df_view_faces_can_rename_row(s, *(const int32_t*)sel_rows.p);
	}
	df_array_free(&sel_rows);

	ui_show(&g_faces.block.view, DF_FACES_ID_FACES_TITLE_BTN, can_rename_title);
	ui_show(&g_faces.block.view, DF_FACES_ID_FACES_TITLE_LBL, !can_rename_title);
	ui_update(&g_faces.block.view, DF_FACES_ID_FACES_TITLE_BTN);
	ui_update(&g_faces.block.view, DF_FACES_ID_FACES_TITLE_LBL);
	ui_update(&g_faces.block.view, DF_FACES_ID_FACES_DETAIL);

	const bool show_all_unknown = showing_unknown() && !df_faces_scope_is_empty(g_faces.scope);
	const bool show_years = !show_all_unknown && g_faces.header_link_is_years;
	if (show_all_unknown)
	{
		df_text_copy(dd_slice_of(g_faces.block.header_link_buf, sizeof g_faces.block.header_link_buf),
		             df_tt(DF_T_FACES_ALL_UNKNOWN));
	}
	else if (show_years)
	{
		df_text_copy(dd_slice_of(g_faces.block.header_link_buf, sizeof g_faces.block.header_link_buf),
		             df_tt(DF_T_COMMAND_FACE_PERSON_YEARS));
	}
	ui_show(&g_faces.block.view, DF_FACES_ID_HEADER_LINK, show_all_unknown || show_years);
	ui_update(&g_faces.block.view, DF_FACES_ID_HEADER_LINK);

	const bool has_filter = g_faces.filter[0] != '\0';
	bool any_named = false;
	const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
	for (size_t i = 0; i < g_faces.rows.count; ++i)
	{
		if (df_face_row_is_named(&rows[i]))
		{
			any_named = true;
			break;
		}
	}
	ui_show(&g_faces.block.view, DF_FACES_ID_CLEAR_FILTER, has_filter);

	const bool faces_on = s != NULL && s->item_index != NULL && s->item_index->faces != NULL &&
	                      df_face_search_is_enabled(s->item_index->faces);
	ui_show(&g_faces.block.view, DF_FACES_ID_TURN_ON_BOX, !faces_on);
	const bool show_message = g_faces.model != NULL && (has_filter ? !any_named : g_faces.rows.count == 0);
	if (show_message)
	{
		const df_text_id message = has_filter ? DF_T_FACES_NO_MATCHES
		                                      : (faces_on ? DF_T_FACES_NONE : DF_T_FACE_SEARCH_OFF);
		df_text_copy(dd_slice_of(g_faces.block.people_message, sizeof g_faces.block.people_message), df_tt(message));
		ui_update(&g_faces.block.view, DF_FACES_ID_NO_MATCHES);
	}
	ui_show(&g_faces.block.view, DF_FACES_ID_NO_MATCHES, show_message);

	bool show_empty = false;
	if (g_faces.model == NULL)
	{
		df_text_copy(dd_slice_of(g_faces.block.empty_msg_buf, sizeof g_faces.block.empty_msg_buf),
		             df_tt(DF_T_FACES_READING));
		show_empty = true;
	}
	else if (g_faces.cells.count == 0 && faces_on && g_faces.model->overview == NULL)
	{
		df_text_copy(dd_slice_of(g_faces.block.empty_msg_buf, sizeof g_faces.block.empty_msg_buf),
		             df_tt(DF_T_FACES_FINDING));
		show_empty = true;
	}
	else if (g_faces.cells.count == 0 && show_all_unknown && !scope_ready())
	{
		df_text_copy(dd_slice_of(g_faces.block.empty_msg_buf, sizeof g_faces.block.empty_msg_buf),
		             df_tt(DF_T_FACES_READING));
		show_empty = true;
	}
	ui_show(&g_faces.block.view, DF_FACES_ID_EMPTY_MSG, show_empty);
	ui_update(&g_faces.block.view, DF_FACES_ID_EMPTY_MSG);
}

/* ---- Queries & callbacks ------------------------------------------------------------------------------------- */

static uint32_t answer_picture_query(df_view_state* s, dd_string key, ui_reply* reply)
{
	if (key.len == 0)
	{
		return UI_DEFAULT;
	}
	df_crop_cache_entry* ce = find_crop_entry(key);
	if (ce != NULL && ce->image != NULL)
	{
		if (ce->texture.generation == 0 && s != NULL && s->textures != NULL)
		{
			(void)draw_textures_put(s->textures, df_image_view(ce->image), &ce->texture);
		}
		if (ce->texture.generation != 0)
		{
			ui_reply_picture(reply, ce->texture, (ld_size){ce->image->pixels.width, ce->image->pixels.height});
			return UI_ANSWERED;
		}
	}
	ui_reply_pending(reply);
	return UI_ANSWERED;
}

static void toggle_surname_row(df_view_state* s, int32_t idx)
{
	if (idx < 0 || (size_t)idx >= g_faces.rows.count)
	{
		return;
	}
	const df_face_row* r = (const df_face_row*)df_array_at(&g_faces.rows, (size_t)idx);
	if (r->what != DF_FACE_ROW_SURNAME)
	{
		return;
	}
	df_array* collapsed = g_faces.filter[0] == '\0' ? &g_faces.collapsed_surnames : &g_faces.filtered_collapsed;
	if (string_array_contains_nocase(collapsed, r->surname))
	{
		string_array_remove_nocase(collapsed, r->surname);
	}
	else
	{
		string_array_add_nocase(collapsed, r->surname);
	}
	g_faces.focus_row_key = r->str_key;
	g_faces.pane = DF_FACE_PANE_GROUPS;
	build_rows_internal(s);
}

static uint32_t faces_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	df_view_state* s = df_view_state_instance();

	switch (e->type)
	{
	case UI_EV_OPENED:
	case UI_EV_RESIZED:
	{
		const float preferred = df_setting()->faces.groups_width > 0 ? (float)df_setting()->faces.groups_width
		                                                             : (float)DF_PEOPLE_WIDTH;
		const float limit = view->bounds.width * 0.5f;
		g_faces.block.split.position = limit > 0.0f && preferred > limit ? limit : preferred;
		ui_update(view, DF_FACES_ID_SPLIT);
		return UI_DONE;
	}

	case UI_EV_COMMIT:
		if (e->id == DF_FACES_ID_SPLIT)
		{
			const int32_t limit = (int32_t)(view->bounds.width * 0.5f);
			const int32_t width = df_clamp_i32((int32_t)lround(e->in.number), DF_PEOPLE_MIN_WIDTH,
			                                   limit > DF_PEOPLE_MIN_WIDTH ? limit : DF_PEOPLE_MIN_WIDTH);
			df_setting()->faces.groups_width = width;
			g_faces.block.split.position = (float)width;
			ui_update(view, DF_FACES_ID_SPLIT);
			df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE);
			return UI_DONE;
		}
		break;

	case UI_EV_POSTED:
		if (df_view_faces_actions_handle_post(s, view, &e->in.posted))
		{
			return UI_DONE;
		}
		break;

	case UI_EV_PRESS:
		if (e->id == DF_FACES_ID_FACES_TILES)
		{
			int32_t heading;
			const df_face_heading_button* b = heading_button(e->item, &heading);
			if (b != NULL && g_faces.active)
			{
				df_view_faces_press_heading_button(s, heading, b->action);
			}
			return UI_DONE;
		}
		if (e->id == DF_FACES_ID_CLEAR_FILTER)
		{
			df_view_faces_filter_people(s, df_string_empty());
			return UI_DONE;
		}
		if (e->id == DF_FACES_ID_HEADER_LINK)
		{
			if (showing_unknown() && !df_faces_scope_is_empty(g_faces.scope))
			{
				df_view_faces_show_all_unknown(s);
			}
			else if (g_faces.header_link_is_years)
			{
				df_frame_invoke(DF_CMD_FACE_PERSON_YEARS);
			}
			return UI_DONE;
		}
		if (e->id == DF_FACES_ID_TURN_ON_BTN)
		{
			df_turn_on_face_search(s, true, true, NULL, NULL);
			return UI_DONE;
		}
		if (e->id == DF_FACES_ID_FACES_TITLE_BTN)
		{
			g_faces.pane = DF_FACE_PANE_GROUPS;
			df_view_faces_rename(s);
			return UI_DONE;
		}
		break;

	case UI_EV_SELECT:
		if (e->id == DF_FACES_ID_PEOPLE_LIST)
		{
			sync_selection_from_bindings();
			g_faces.pane = DF_FACE_PANE_GROUPS;
			df_array_clear(&g_faces.selected_cell_keys);
			g_faces.focus_cell_key = df_string_empty();
			df_hash_clear(&g_faces.unknown_order.place);
			df_hash_clear(&g_faces.unknown_order.run);
			g_faces.unknown_order.next = 0;
			g_faces.reveal_face = false;
			build_cells_internal(s, false, 0);
			request_crops(s);
			return UI_DONE;
		}
		if (e->id == DF_FACES_ID_FACES_TILES)
		{
			sync_selection_from_bindings();
			g_faces.pane = DF_FACE_PANE_FACES;
			df_view_faces_changed(s, false);
			return UI_DONE;
		}
		break;

	case UI_EV_OPEN:
		if (e->id == DF_FACES_ID_PEOPLE_LIST)
		{
			const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
			for (size_t i = 0; i < g_faces.rows.count; ++i)
			{
				if (rows[i].key == e->item)
				{
					if (rows[i].what == DF_FACE_ROW_SURNAME)
					{
						toggle_surname_row(s, (int32_t)i);
					}
					else if (df_view_faces_can_rename_row(s, (int32_t)i))
					{
						g_faces.pane = DF_FACE_PANE_GROUPS;
						df_view_faces_rename(s);
					}
					break;
				}
			}
			return UI_DONE;
		}
		if (e->id == DF_FACES_ID_FACES_TILES)
		{
			const df_face_cell* cells = (const df_face_cell*)g_faces.cells.p;
			for (size_t i = 0; i < g_faces.cells.count; ++i)
			{
				if (cells[i].key == e->item)
				{
					const df_faces_shown* sh = &cells[i].shown;
					if (sh->has_frame_ms && sh->has_face)
					{
						df_search folder_search;
						df_search_init(&folder_search);
						(void)df_search_add_selector_text(&folder_search, sys_path_folder(sh->path));
						dd_view_string sel = {&sh->path, 1};
						if (df_view_state_open(s, &folder_search, sel))
						{
							if (df_history_state_current_view(&s->history) == DF_VIEW_TYPE_FACES)
							{
								df_history_state_add(&s->history, &folder_search, sel, (dd_view_string){NULL, 0});
							}
							s->has_pending_media_start = true;
							s->pending_media_start.path = sh->path;
							s->pending_media_start.time = (double)sh->frame_ms / 1000.0 + 0.0005;
							s->pending_media_start.face = sh->face;
							s->pending_media_start.asked_ms = df_now_ms();
							df_view_state_set_view_mode(s, DF_VIEW_TYPE_MEDIA);
						}
					}
					else if (sh->path.len > 0)
					{
						df_view_faces_open_picture_in_folder(s, sh->path);
					}
					break;
				}
			}
			return UI_DONE;
		}
		break;

	case UI_EV_EXPAND:
	case UI_EV_COLLAPSE:
		if (e->id == DF_FACES_ID_PEOPLE_LIST)
		{
			const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
			for (size_t i = 0; i < g_faces.rows.count; ++i)
			{
				if (rows[i].key == e->item && rows[i].what == DF_FACE_ROW_SURNAME)
				{
					toggle_surname_row(s, (int32_t)i);
					break;
				}
			}
			return UI_DONE;
		}
		if (e->id == DF_FACES_ID_FACES_TILES && e->item >= 2)
		{
			int32_t h_idx = (int32_t)(e->item - 2);
			df_array indices;
			df_array_init(&indices, sizeof(int32_t));
			if (df_view_faces_cells_under(h_idx, &indices) == DD_OK && indices.count > 0)
			{
				df_view_faces_select_cells(s, (dd_view_i32){(const int32_t*)indices.p, indices.count});
			}
			df_array_free(&indices);
			return UI_DONE;
		}
		break;

	case UI_EV_RANGE:
		if ((e->id == DF_FACES_ID_PEOPLE_LIST || e->id == DF_FACES_ID_FACES_TILES) && g_faces.active)
		{
			request_crops(s);
			return UI_DONE;
		}
		break;

	case UI_Q_PICTURE:
		if (e->id == DF_FACES_ID_PEOPLE_LIST)
		{
			const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
			for (size_t i = 0; i < g_faces.rows.count; ++i)
			{
				if (rows[i].key == e->item && e->in.stack.index < rows[i].preview_count)
				{
					return answer_picture_query(s, rows[i].preview_keys[e->in.stack.index], reply);
				}
			}
			return UI_DEFAULT;
		}
		if (e->id == DF_FACES_ID_FACES_TILES)
		{
			const df_face_cell* cells = (const df_face_cell*)g_faces.cells.p;
			for (size_t i = 0; i < g_faces.cells.count; ++i)
			{
				if (cells[i].key == e->item)
				{
					return answer_picture_query(s, cells[i].str_key, reply);
				}
			}
			return UI_DEFAULT;
		}
		break;

	case UI_Q_TOOLTIP:
		if (e->id == DF_FACES_ID_FACES_TITLE_BTN)
		{
			(void)ui_reply_text(reply, df_tt(DF_T_FACES_RENAME_HINT));
			return UI_ANSWERED;
		}
		if (e->id == DF_FACES_ID_PEOPLE_LIST)
		{
			const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
			for (size_t i = 0; i < g_faces.rows.count; ++i)
			{
				if (rows[i].key == e->item)
				{
					(void)ui_reply_text(reply,
					                    df_text_of(dd_view_of((const uint8_t*)rows[i].title, sizeof rows[i].title)));
					(void)ui_reply_detail(reply, df_text_of(dd_view_of((const uint8_t*)rows[i].detail,
					                                                   sizeof rows[i].detail)));
					return UI_ANSWERED;
				}
			}
		}
		else if (e->id == DF_FACES_ID_FACES_TILES)
		{
			int32_t heading;
			const df_face_heading_button* b = heading_button(e->item, &heading);
			if (b != NULL)
			{
				const df_face_heading* hp = (const df_face_heading*)g_faces.headings.p;
				const size_t end = (size_t)heading + 1 < g_faces.headings.count ? hp[heading + 1].before
				                                                                : g_faces.cells.count;
				char count[DF_NAME_CAP];
				char title[DF_LINE_CAP];
				const dd_string label = df_view_faces_heading_action_text(b->action);
				const dd_string faces = format_count_faces(end - hp[heading].before, dd_slice_of(count, sizeof count));
				snprintf(title, sizeof title, "%.*s \xC2\xB7 %.*s", (int)label.len, (const char*)label.p,
				         (int)faces.len, (const char*)faces.p);
				(void)ui_reply_text(reply, df_cs(title));
				(void)ui_reply_detail(reply, df_view_faces_heading_action_hint(b->action));
				return UI_ANSWERED;
			}
			const df_face_cell* cells = (const df_face_cell*)g_faces.cells.p;
			for (size_t i = 0; i < g_faces.cells.count; ++i)
			{
				if (cells[i].key == e->item)
				{
					dd_string who = g_faces.review_person[0] != '\0'
					                    ? df_text_of(dd_view_of((const uint8_t*)g_faces.review_person,
					                                            sizeof g_faces.review_person))
					                : cells[i].not_a_face ? df_tt(DF_T_COMMAND_FACE_NOT_A_FACE)
					                : cells[i].hidden     ? df_tt(DF_T_FACES_HIDDEN_SECTION)
					                                      : df_tt(DF_T_UNKNOWN);
					(void)ui_reply_text(reply, who);
					(void)ui_reply_detail(reply, df_text_of(dd_view_of((const uint8_t*)cells[i].caption,
					                                                   sizeof cells[i].caption)));
					return UI_ANSWERED;
				}
			}
		}
		break;

	case UI_Q_DROP:
		if (e->id == DF_FACES_ID_PEOPLE_LIST && df_view_faces_book_editable(s))
		{
			const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
			for (size_t i = 0; i < g_faces.rows.count; ++i)
			{
				if (rows[i].key == e->item &&
				    (df_face_row_is_named(&rows[i]) || rows[i].what == DF_FACE_ROW_HIDDEN_FACES))
				{
					ui_reply_effect(reply, UI_EFFECT_MOVE);
					return UI_ANSWERED;
				}
			}
			ui_reply_effect(reply, UI_EFFECT_NONE);
			return UI_ANSWERED;
		}
		break;

	case UI_EV_DROP:
		if (e->id == DF_FACES_ID_PEOPLE_LIST)
		{
			const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
			for (size_t i = 0; i < g_faces.rows.count; ++i)
			{
				if (rows[i].key == e->item)
				{
					df_array sel_cells;
					df_array_init(&sel_cells, sizeof(int32_t));
					(void)df_view_faces_selected_cells(&sel_cells);
					df_face_drop_target tgt = {(int32_t)i, false, true};
					df_view_faces_drop(s, DF_FACE_PANE_FACES,
					                   (dd_view_i32){(const int32_t*)sel_cells.p, sel_cells.count}, tgt);
					df_array_free(&sel_cells);
					ui_reply_effect(reply, UI_EFFECT_MOVE);
					return UI_ANSWERED;
				}
			}
		}
		break;

	case UI_EV_POINTER:
		if (e->id == 0 && e->in.input.kind == UI_IN_POINTER_DOWN && e->in.input.button == UI_POINTER_LEFT &&
		    e->in.input.clicks == 1)
		{
			const df_face_cell* cells = (const df_face_cell*)g_faces.cells.p;
			const dd_string person = df_view_faces_review_person();
			for (size_t i = 0; i < g_faces.cells.count; ++i)
			{
				df_face_suggestion_button shortcuts[4];
				const size_t scount = df_view_faces_suggestion_buttons((int32_t)i, shortcuts);
				for (size_t si = 0; si < scount; ++si)
				{
					if (ld_rectf_contains(shortcuts[si].bounds, e->in.input.at))
					{
						df_view_faces_review_suggestion(s, (int32_t)i, &cells[i].shown, person, shortcuts[si].action);
						return UI_DONE;
					}
				}
			}
		}
		return UI_DEFAULT;

	case UI_EV_CONTEXT:
	{
		const df_view_menu* m = df_view_faces_ops.context_menu(s, e->in.point);
		if (m != NULL && m->list_count > 0)
		{
			df_frame_track_menu(view, e->in.point, (df_command_list){m->list, m->list_count});
			return UI_DONE;
		}
		break;
	}

	default: break;
	}

	return df_frame_common_event(view, e, reply);
}

uint32_t df_view_faces_panel_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_FACES))
	{
		return UI_DONE;
	}
	(void)reply;
	df_view_state* s = df_view_state_instance();
	const df_face_search* fs = (s != NULL && s->item_index != NULL) ? s->item_index->faces : NULL;

	switch (e->type)
	{
	case UI_EV_TOGGLE:
		if (e->id == DF_FACES_PANEL_ID_PHOTOS)
		{
			bool videos = fs != NULL && df_face_search_reads_videos(fs);
			df_turn_on_face_search(s, e->in.value != 0, videos, NULL, NULL);
			return UI_DONE;
		}
		if (e->id == DF_FACES_PANEL_ID_VIDEOS)
		{
			bool photos = fs != NULL && df_face_search_reads_photos(fs);
			df_turn_on_face_search(s, photos, e->in.value != 0, NULL, NULL);
			return UI_DONE;
		}
		break;

	case UI_EV_PRESS:
		if (e->id == DF_FACES_PANEL_ID_PAUSE)
		{
			if (g_faces.panel.scan_action == DF_T_SCOPE_UNAVAILABLE_RETRY)
			{
				if (fs != NULL && df_face_search_progress(fs).schedule_failed)
				{
					df_face_search_start_scan(s->item_index->faces);
				}
			}
			else
			{
				df_pause_face_search(s, g_faces.panel.scan_action == DF_T_FACE_SEARCH_PAUSE);
			}
			df_view_faces_update_status(s);
			return UI_DONE;
		}
		if (e->id == DF_FACES_PANEL_ID_DELETE)
		{
			df_delete_face_data(s, NULL, NULL);
			return UI_DONE;
		}
		break;

	default: break;
	}
	return df_frame_common_event(view, e, reply);
}

/* ---- df_view_ops implementation ------------------------------------------------------------------------------ */

static ui_view* faces_ops_view(void)
{
	return &g_faces.block.view;
}

ui_view* df_view_faces_panel_view(void)
{
	return &g_faces.panel.view;
}

static void faces_ops_activate(df_view_state* s, ld_size extent)
{
	g_faces.active = true;
	g_faces.extent = extent;
	if (g_faces.tile_size == 0)
	{
		int32_t ts = df_setting()->faces.tile_size;
		g_faces.tile_size = (uint32_t)df_clamp_i32(ts, DF_FACES_MIN_TILE_SIZE, DF_FACES_MAX_TILE_SIZE);
	}
	if (s != NULL && s->item_index != NULL && s->item_index->faces != NULL)
	{
		df_face_search_queue_overview_if_stale(s->item_index->faces);
	}
	df_view_faces_request_model(s);
	df_view_faces_update_status(s);
}

static void faces_ops_deactivate(df_view_state* s)
{
	(void)s;
	g_faces.active = false;
	invalidate_heading_actions();
	++g_faces.model_request;
	g_faces.building = false;
	g_faces.build_again = false;
	g_faces.holding_rows = false;
	g_faces.rows_need_build = false;
	df_faces_view_model_release(g_faces.pending_model);
	g_faces.pending_model = NULL;
	df_hash_clear(&g_faces.unknown_order.place);
	df_hash_clear(&g_faces.unknown_order.run);
	g_faces.unknown_order.next = 0;
	g_faces.reveal_face = false;
	clear_crops_cache();
	memset(&g_faces.preview_face, 0, sizeof g_faces.preview_face);
	g_faces.bubble_picture_key = df_string_empty();
	++g_faces.crop_generation;
	crop_queue_clear();
}

static void faces_ops_refresh(df_view_state* s)
{
	df_view_faces_request_model(s);
}

static bool faces_ops_escape(df_view_state* s)
{
	(void)s;
	return false;
}

static void faces_ops_exit(df_view_state* s)
{
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

static dd_string faces_ops_title(df_view_state* s)
{
	(void)s;
	dd_string app_name = df_cs("Diffractor");
	dd_string cmd_faces = df_tt(DF_T_COMMAND_FACES);
	snprintf(g_faces.title_buf, sizeof g_faces.title_buf, "%.*s: %.*s", (int)app_name.len, (const char*)app_name.p,
	         (int)cmd_faces.len, (const char*)cmd_faces.p);
	return df_text_of(dd_view_of((const uint8_t*)g_faces.title_buf, sizeof g_faces.title_buf));
}

static dd_string faces_ops_status(df_view_state* s)
{
	if (df_view_faces_can_undo_placement(s))
	{
		return df_text_of(dd_view_of((const uint8_t*)g_faces.status_buf, sizeof g_faces.status_buf));
	}
	if (df_view_faces_faces_targeted() || df_view_faces_reviewing_rows())
	{
		return df_text_of(dd_view_of((const uint8_t*)g_faces.selection_title, sizeof g_faces.selection_title));
	}
	return df_text_of(dd_view_of((const uint8_t*)g_faces.status_buf, sizeof g_faces.status_buf));
}

static const df_view_bars* faces_ops_bars(df_view_state* s)
{
	(void)s;
	static df_view_bars bars;
	static const df_bar_entry bottom[] = {
		{DF_CMD_FACE_FOLLOW_PLACEMENT, 0}, {DF_CMD_FACE_UNDO_PLACEMENT, 0}, {DF_CMD_FACE_SEARCH, 0},
		{DF_CMD_FACE_PERSON_SEARCH, 0},    {DF_CMD_FACE_SHOW_AGAIN, 0},     {DF_CMD_FACE_HIDE, 0},
		{DF_CMD_FACE_NOT_A_FACE, 0},       {DF_CMD_FACE_RENAME_PERSON, 0},  {DF_CMD_FACE_NAME, 0},
		{DF_CMD_FACE_REJECT, 0},           {DF_CMD_FACE_CONFIRM, 0},
	};
	bars = df_task_view_bars((df_bar_entry_view){bottom, sizeof bottom / sizeof bottom[0]});
	bars.bottom_leading[0] = df_bar_ctrl(DF_BAR_CONTROL_FACE_FILTER);
	bars.bottom_leading[1] = df_bar_ctrl(DF_BAR_CONTROL_FACE_SIZE);
	bars.bottom_leading_count = 2;
	return &bars;
}

static const df_view_menu* faces_ops_context_menu(df_view_state* s, ld_pointf at)
{
	(void)s;
	(void)at;
	static const df_view_menu face_menu = {
		.list = {DF_CMD_FACE_OPEN_IN_FOLDER, 0, DF_CMD_FACE_NAME, DF_CMD_FACE_CONFIRM, DF_CMD_FACE_REJECT,
	             DF_CMD_FACE_HIDE, DF_CMD_FACE_NOT_A_FACE, DF_CMD_FACE_SHOW_AGAIN, 0, DF_CMD_FACE_SEARCH, 0,
	             DF_CMD_FACE_DELETE, 0, DF_CMD_VIEW_CLOSE},
		.list_count = 14,
	};
	static const df_view_menu group_menu = {
		.list = {DF_CMD_FACE_RENAME_PERSON, DF_CMD_FACE_PERSON_SEARCH, DF_CMD_FACE_PERSON_YEARS, 0, DF_CMD_VIEW_CLOSE},
		.list_count = 5,
	};
	if (g_faces.pane == DF_FACE_PANE_FACES && g_faces.selected_cell_keys.count > 0)
	{
		return &face_menu;
	}
	return &group_menu;
}

static bool faces_ops_key_down(df_view_state* s, uint16_t key, uint16_t mods)
{
	if ((mods & UI_MOD_ALT) != 0)
	{
		return false;
	}
	if (key == (UI_KEY_F1 + 1))
	{
		if (df_view_faces_can_name_faces(s))
		{
			df_view_faces_name_faces(s);
		}
		else if (df_view_faces_can_rename(s))
		{
			df_view_faces_rename(s);
		}
		return true;
	}
	if (key == UI_KEY_DELETE)
	{
		if ((mods & (UI_MOD_CTRL | UI_MOD_SHIFT)) == 0 && df_view_faces_can_reject(s))
		{
			df_view_faces_reject(s);
		}
		return true;
	}
	if ((mods & (UI_MOD_CTRL | UI_MOD_SHIFT)) == 0 && g_faces.pane == DF_FACE_PANE_GROUPS &&
	    (key == UI_KEY_RIGHT || key == UI_KEY_LEFT))
	{
		const int32_t fidx = df_view_faces_find_row(g_faces.focus_row_key);
		if (fidx >= 0)
		{
			const df_face_row* r = (const df_face_row*)df_array_at(&g_faces.rows, (size_t)fidx);
			if (r->what == DF_FACE_ROW_SURNAME)
			{
				const bool collapsed = df_view_faces_surname_collapsed(r->surname);
				if ((key == UI_KEY_RIGHT && collapsed) || (key == UI_KEY_LEFT && !collapsed))
				{
					toggle_surname_row(s, fidx);
				}
				return true;
			}
		}
	}
	if ((mods & (UI_MOD_CTRL | UI_MOD_SHIFT)) == (UI_MOD_CTRL | UI_MOD_SHIFT) && g_faces.pane == DF_FACE_PANE_FACES &&
	    key == UI_KEY_RIGHT)
	{
		const int32_t fcell = df_view_faces_focus_cell();
		if (fcell >= 0 && (size_t)(fcell + 1) < g_faces.cells.count)
		{
			const df_face_cell* cp = (const df_face_cell*)g_faces.cells.p;
			const int32_t next_cell = fcell + 1;
			add_key_unique(&g_faces.selected_cell_keys, cp[next_cell].str_key);
			g_faces.focus_cell_key = cp[next_cell].str_key;
			apply_selection_to_records();
			bind_collections();
			df_view_faces_changed(s, false);
		}
		return true;
	}
	if ((mods & (UI_MOD_CTRL | UI_MOD_SHIFT)) == 0)
	{
		if (key == 'C')
		{
			if (df_view_faces_can_confirm(s))
			{
				df_view_faces_confirm(s);
			}
			return true;
		}
		if (key == 'H')
		{
			if (df_view_faces_can_hide(s))
			{
				df_view_faces_hide(s, true);
			}
			else if (df_view_faces_can_show_again(s))
			{
				df_view_faces_hide(s, false);
			}
			return true;
		}
		if (key == 'N')
		{
			if (df_view_faces_can_mark_not_a_face(s))
			{
				df_view_faces_mark_not_a_face(s);
			}
			return true;
		}
	}
	return false;
}

const df_view_ops df_view_faces_ops = {
	.type = DF_VIEW_TYPE_FACES,
	.view = faces_ops_view,
	.fn = faces_view_fn,
	.activate = faces_ops_activate,
	.deactivate = faces_ops_deactivate,
	.refresh = faces_ops_refresh,
	.escape = faces_ops_escape,
	.exit = faces_ops_exit,
	.title = faces_ops_title,
	.status = faces_ops_status,
	.bars = faces_ops_bars,
	.context_menu = faces_ops_context_menu,
	.key_down = faces_ops_key_down,
};

/* ---- Public & shared functions ------------------------------------------------------------------------------- */

static void ensure_arrays_init(void)
{
	if (g_faces.rows.stride != 0)
	{
		return;
	}
	df_array_init(&g_faces.rows, sizeof(df_face_row));
	df_array_init(&g_faces.people_review, sizeof(df_face_person_preview));
	df_array_init(&g_faces.cells, sizeof(df_face_cell));
	df_array_init(&g_faces.headings, sizeof(df_face_heading));
	df_array_init(&g_faces.sections, sizeof(ui_section));
	df_array_init(&g_faces.selected_row_keys, sizeof(dd_string));
	df_array_init(&g_faces.selected_cell_keys, sizeof(dd_string));
	df_array_init(&g_faces.collapsed_surnames, sizeof(dd_string));
	df_array_init(&g_faces.filtered_collapsed, sizeof(dd_string));
	df_array_init(&g_faces.moved, sizeof(df_face_moved));
	df_array_init(&g_faces.crops, sizeof(df_crop_cache_entry));
	df_hash_init(&g_faces.unknown_order.place);
	df_hash_init(&g_faces.unknown_order.run);
}

void df_view_faces_forget_model(const df_view_state* s)
{
	df_view_faces_actions_forget_model(s);
	if (g_faces.state == s)
	{
		g_faces.state = NULL;
	}
}

void df_view_faces_reset(void)
{
	df_view_faces_actions_reset();
	faces_ops_deactivate(df_view_state_instance());
	ui_unbind(&g_faces.block.view, DF_FACES_ID_PEOPLE_LIST);
	ui_unbind(&g_faces.block.view, DF_FACES_ID_FACES_TILES);
	ui_unbind(&g_faces.block.view, DF_FACES_ID_REVIEW_LIST);
	free_rows();
	df_array_free(&g_faces.rows);
	df_array_free(&g_faces.people_review);
	df_array_free(&g_faces.cells);
	df_array_free(&g_faces.headings);
	df_array_free(&g_faces.sections);
	df_array_free(&g_faces.selected_row_keys);
	df_array_free(&g_faces.selected_cell_keys);
	df_array_free(&g_faces.collapsed_surnames);
	df_array_free(&g_faces.filtered_collapsed);
	df_array_free(&g_faces.moved);
	df_array_free(&g_faces.crops);
	df_hash_free(&g_faces.unknown_order.place);
	df_hash_free(&g_faces.unknown_order.run);
	df_faces_view_model_release(g_faces.model);
	const ui_view block_view = g_faces.block.view;
	const ui_view panel_view = g_faces.panel.view;
	memset(&g_faces, 0, sizeof g_faces);
	g_faces.block.view = (ui_view){.def = block_view.def,
	                               .count = block_view.count,
	                               .size = block_view.size,
	                               .name = block_view.name};
	g_faces.panel.view = (ui_view){.def = panel_view.def,
	                               .count = panel_view.count,
	                               .size = panel_view.size,
	                               .name = panel_view.name};
}

void df_view_faces_open(df_view_state* s, dd_string person)
{
	ensure_arrays_init();
	if (person.len > 0)
	{
		df_text_copy(dd_slice_of(g_faces.open_person, sizeof g_faces.open_person), person);
		g_faces.filter[0] = '\0';
		if (g_faces.model != NULL)
		{
			build_rows_internal(s);
		}
	}
	df_view_state_open_in_history(s, DF_VIEW_TYPE_FACES, NULL);
}

void df_view_faces_open_at_face(df_view_state* s, uint32_t face)
{
	ensure_arrays_init();
	if (!df_faces_scope_is_empty(g_faces.scope))
	{
		const df_face_store* store = g_faces.model != NULL ? g_faces.model->store : NULL;
		if (store == NULL || face >= df_face_store_face_count(store) ||
		    !df_faces_scope_contains(g_faces.scope, df_interned_text(df_face_store_run_of_face(store, face)->path)))
		{
			g_faces.scope.folder = df_string_empty();
		}
	}
	g_faces.has_open_face = true;
	g_faces.open_face = face;
	g_faces.filter[0] = '\0';
	if (g_faces.active && g_faces.model != NULL)
	{
		build_rows_internal(s);
	}
	df_view_state_open_in_history(s, DF_VIEW_TYPE_FACES, NULL);
}

void df_view_faces_review_folder(df_view_state* s, dd_string folder)
{
	ensure_arrays_init();
	g_faces.scope.folder = folder.len > 0 ? df_intern(folder) : df_string_empty();
	g_faces.has_open_face = false;
	g_faces.open_person[0] = '\0';
	df_array_clear(&g_faces.selected_row_keys);
	add_key_unique(&g_faces.selected_row_keys, df_cs("unknown"));
	g_faces.focus_row_key = df_intern(df_cs("unknown"));
	g_faces.pane = DF_FACE_PANE_GROUPS;
	df_array_clear(&g_faces.selected_cell_keys);
	g_faces.focus_cell_key = df_string_empty();
	df_hash_clear(&g_faces.unknown_order.place);
	df_hash_clear(&g_faces.unknown_order.run);
	g_faces.unknown_order.next = 0;
	g_faces.reveal_face = false;
	if (g_faces.model != NULL)
	{
		build_rows_internal(s);
	}
	if (g_faces.active)
	{
		df_view_faces_request_model(s);
	}
	df_view_state_open_in_history(s, DF_VIEW_TYPE_FACES, NULL);
}

void df_view_faces_show_all_unknown(df_view_state* s)
{
	if (df_faces_scope_is_empty(g_faces.scope))
	{
		return;
	}
	g_faces.scope.folder = df_string_empty();
	df_array_clear(&g_faces.selected_cell_keys);
	g_faces.focus_cell_key = df_string_empty();
	df_hash_clear(&g_faces.unknown_order.place);
	df_hash_clear(&g_faces.unknown_order.run);
	g_faces.unknown_order.next = 0;
	g_faces.reveal_face = false;
	build_rows_internal(s);
}

void df_view_faces_filter_people(df_view_state* s, dd_string text)
{
	ensure_arrays_init();
	dd_string cur = df_text_of(dd_view_of((const uint8_t*)g_faces.filter, sizeof g_faces.filter));
	if (dd_string_eq(cur, text))
	{
		return;
	}
	df_text_copy(dd_slice_of(g_faces.filter, sizeof g_faces.filter), text);
	df_array_clear(&g_faces.filtered_collapsed);
	build_rows_internal(s);
}

void df_view_faces_set_tile_size(df_view_state* s, int32_t size)
{
	int32_t clamped = df_clamp_i32(size, DF_FACES_MIN_TILE_SIZE, DF_FACES_MAX_TILE_SIZE);
	if ((int32_t)g_faces.tile_size == clamped)
	{
		return;
	}
	g_faces.tile_size = (uint32_t)clamped;
	df_setting()->faces.tile_size = clamped;
	if (g_faces.active)
	{
		g_faces.block.faces_tiles.zoom = (float)clamped;
		ui_update(&g_faces.block.view, DF_FACES_ID_FACES_TILES);
		request_crops(s);
		df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE | DF_VIEW_INVALID_VIEW_REDRAW);
	}
}

void df_view_faces_model_changed(df_view_state* s)
{
	if (g_faces.active)
	{
		df_view_faces_request_model(s);
	}
	df_view_faces_update_status(s);
}

void df_view_faces_faces_changed(df_view_state* s)
{
	df_view_faces_update_status(s);
	if (!g_faces.active || s == NULL || s->item_index == NULL || s->item_index->faces == NULL)
	{
		return;
	}
	df_face_search* fs = s->item_index->faces;
	const df_face_store* cur_store = df_face_search_store(fs);
	const df_overview* cur_ov = df_face_search_current_overview(fs);
	if (g_faces.model == NULL || g_faces.model->store != cur_store || g_faces.model->overview != cur_ov ||
	    (!scope_ready() && !g_faces.building))
	{
		df_view_faces_request_model(s);
	}
	df_face_store_release(cur_store);
	df_overview_release(cur_ov);

	if (g_faces.model != NULL && g_faces.book_generation != df_face_book_generation(&fs->book))
	{
		build_rows_internal(s);
	}
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_VIEW_REDRAW | DF_VIEW_INVALID_COMMAND_STATE |
	                         DF_VIEW_INVALID_STATUS);
}

/* ---- State inspection & shared helpers ----------------------------------------------------------------------- */

df_faces_scope df_view_faces_scope(void)
{
	return g_faces.scope;
}

dd_string df_view_faces_years_person(void)
{
	return df_text_of(dd_view_of((const uint8_t*)g_faces.review_person, sizeof g_faces.review_person));
}

dd_string df_view_faces_filter_text(void)
{
	return df_text_of(dd_view_of((const uint8_t*)g_faces.filter, sizeof g_faces.filter));
}

dd_string df_view_faces_status_detail(void)
{
	return df_text_of(dd_view_of((const uint8_t*)g_faces.status_buf, sizeof g_faces.status_buf));
}

bool df_view_faces_is_current(const df_view_state* s)
{
	if (s == NULL || s->item_index == NULL || s->item_index->faces == NULL)
	{
		return false;
	}
	df_face_search* fs = s->item_index->faces;
	const df_face_store* cur_store = df_face_search_store(fs);
	const df_overview* cur_ov = df_face_search_current_overview(fs);
	const bool match = !g_faces.combining && !g_faces.building && !g_faces.build_again &&
	                   g_faces.pending_model == NULL && g_faces.model != NULL && g_faces.model->store == cur_store &&
	                   g_faces.model->overview == cur_ov &&
	                   g_faces.book_generation == df_face_book_generation(&fs->book) && scope_ready();
	df_face_store_release(cur_store);
	df_overview_release(cur_ov);
	return match;
}

dd_string df_view_faces_faces_title(void)
{
	return df_text_of(dd_view_of((const uint8_t*)g_faces.faces_title, sizeof g_faces.faces_title));
}

dd_string df_view_faces_faces_detail(void)
{
	return df_text_of(dd_view_of((const uint8_t*)g_faces.faces_detail, sizeof g_faces.faces_detail));
}

bool df_view_faces_reviewing_rows(void)
{
	return g_faces.people_review.count > 0;
}

dd_string df_view_faces_review_person(void)
{
	return df_text_of(dd_view_of((const uint8_t*)g_faces.review_person, sizeof g_faces.review_person));
}

const df_face_row* df_view_faces_rows(size_t* out_count)
{
	if (out_count != NULL)
	{
		*out_count = g_faces.rows.count;
	}
	return (const df_face_row*)g_faces.rows.p;
}

bool df_view_faces_is_row_selected(int32_t row)
{
	if (row < 0 || (size_t)row >= g_faces.rows.count)
	{
		return false;
	}
	const df_face_row* r = (const df_face_row*)df_array_at(&g_faces.rows, (size_t)row);
	return key_in_array(&g_faces.selected_row_keys, r->str_key);
}

int32_t df_view_faces_focus_row(void)
{
	return df_view_faces_find_row(g_faces.focus_row_key);
}

dd_status df_view_faces_selected_rows(df_array* out_indices)
{
	df_array_clear(out_indices);
	const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
	for (size_t i = 0; i < g_faces.rows.count; ++i)
	{
		if (key_in_array(&g_faces.selected_row_keys, rows[i].str_key))
		{
			int32_t* slot = (int32_t*)df_array_push(out_indices);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = (int32_t)i;
		}
	}
	return DD_OK;
}

void df_view_faces_select_rows(df_view_state* s, dd_view_i32 rows)
{
	g_faces.pane = DF_FACE_PANE_GROUPS;
	df_array_clear(&g_faces.selected_row_keys);
	const df_face_row* rp = (const df_face_row*)g_faces.rows.p;
	for (size_t i = 0; i < rows.len; ++i)
	{
		int32_t r = rows.p[i];
		if (r >= 0 && (size_t)r < g_faces.rows.count && rp[r].what != DF_FACE_ROW_SURNAME)
		{
			add_key_unique(&g_faces.selected_row_keys, rp[r].str_key);
			g_faces.focus_row_key = rp[r].str_key;
		}
	}
	df_array_clear(&g_faces.selected_cell_keys);
	g_faces.focus_cell_key = df_string_empty();
	df_hash_clear(&g_faces.unknown_order.place);
	df_hash_clear(&g_faces.unknown_order.run);
	g_faces.unknown_order.next = 0;
	g_faces.reveal_face = false;
	g_faces.block.faces_tiles.items.scroll.offset.y = 0.0f;
	g_faces.test_anchor_key = df_string_empty();
	build_cells_internal(s, false, 0);
}

ld_rectf df_view_faces_row_bounds(int32_t row)
{
	if (row < 0 || (size_t)row >= g_faces.rows.count)
	{
		return (ld_rectf){0, 0, 0, 0};
	}
	return g_faces.block.people_list.control.bounds;
}

bool df_view_faces_surname_collapsed(dd_string surname)
{
	const df_array* collapsed = g_faces.filter[0] == '\0' ? &g_faces.collapsed_surnames : &g_faces.filtered_collapsed;
	return string_array_contains_nocase(collapsed, surname);
}

const df_face_cell* df_view_faces_cells(size_t* out_count)
{
	if (out_count != NULL)
	{
		*out_count = g_faces.cells.count;
	}
	return (const df_face_cell*)g_faces.cells.p;
}

bool df_view_faces_is_cell_selected(int32_t cell)
{
	if (cell < 0 || (size_t)cell >= g_faces.cells.count)
	{
		return false;
	}
	const df_face_cell* c = (const df_face_cell*)df_array_at(&g_faces.cells, (size_t)cell);
	return key_in_array(&g_faces.selected_cell_keys, c->str_key);
}

int32_t df_view_faces_focus_cell(void)
{
	const df_face_cell* cp = (const df_face_cell*)g_faces.cells.p;
	for (size_t i = 0; i < g_faces.cells.count; ++i)
	{
		if (dd_string_eq(cp[i].str_key, g_faces.focus_cell_key))
		{
			return (int32_t)i;
		}
	}
	return -1;
}

dd_status df_view_faces_selected_cells(df_array* out_indices)
{
	df_array_clear(out_indices);
	const df_face_cell* cp = (const df_face_cell*)g_faces.cells.p;
	for (size_t i = 0; i < g_faces.cells.count; ++i)
	{
		if (key_in_array(&g_faces.selected_cell_keys, cp[i].str_key))
		{
			int32_t* slot = (int32_t*)df_array_push(out_indices);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = (int32_t)i;
		}
	}
	return DD_OK;
}

void df_view_faces_select_cells(df_view_state* s, dd_view_i32 cells)
{
	df_array_clear(&g_faces.selected_cell_keys);
	const df_face_cell* cp = (const df_face_cell*)g_faces.cells.p;
	for (size_t i = 0; i < cells.len; ++i)
	{
		int32_t c = cells.p[i];
		if (c >= 0 && (size_t)c < g_faces.cells.count)
		{
			add_key_unique(&g_faces.selected_cell_keys, cp[c].str_key);
			g_faces.focus_cell_key = cp[c].str_key;
		}
	}
	g_faces.pane = DF_FACE_PANE_FACES;
	apply_selection_to_records();
	bind_collections();
	df_view_faces_changed(s, false);
}

void df_view_faces_sync_bounds_from_snapshot(const void* snap_ptr)
{
	const ui_snapshot* snap = (const ui_snapshot*)snap_ptr;
	if (snap == NULL)
	{
		return;
	}
	const ui_view* view = &g_faces.block.view;
	const float sc = view->scale > 0.0f ? view->scale : 1.0f;
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
	df_face_cell* cp = (df_face_cell*)g_faces.cells.p;
	df_face_heading* hp = (df_face_heading*)g_faces.headings.p;
	for (size_t i = 0; i < g_faces.headings.count; ++i)
	{
		for (uint32_t j = 0; j < hp[i].button_count; ++j)
		{
			hp[i].buttons[j].bounds = (ld_rectf){0};
		}
	}
	for (size_t ni = 0; ni < nodes.len; ++ni)
	{
		const ui_snapshot_node* n = &nodes.p[ni];
		if (n->surface == 0 && n->id == DF_FACES_ID_FACES_TILES && n->key != 0 && n->width > 0 && n->height > 0)
		{
			const ld_rectf b = {(float)n->x / sc - view->bounds.x, (float)n->y / sc - view->bounds.y,
			                    (float)n->width / sc, (float)n->height / sc};
			int32_t heading;
			df_face_heading_button* button = heading_button(n->key, &heading);
			if (button != NULL)
			{
				button->bounds = b;
				continue;
			}
			for (size_t ci = 0; ci < g_faces.cells.count; ++ci)
			{
				if (cp[ci].key == n->key)
				{
					cp[ci].bounds = b;
					break;
				}
			}
		}
	}
}

ld_rectf df_view_faces_cell_bounds(int32_t cell)
{
	if (cell < 0 || (size_t)cell >= g_faces.cells.count)
	{
		return (ld_rectf){0, 0, 0, 0};
	}
	const df_face_cell* c = (const df_face_cell*)df_array_at(&g_faces.cells, (size_t)cell);
	if (c->bounds.width > 0.0f && c->bounds.height > 0.0f)
	{
		return c->bounds;
	}
	return g_faces.block.faces_tiles.control.bounds;
}

const df_face_heading* df_view_faces_headings(size_t* out_count)
{
	if (out_count != NULL)
	{
		*out_count = g_faces.headings.count;
	}
	return (const df_face_heading*)g_faces.headings.p;
}

ld_rectf df_view_faces_heading_button_bounds(const df_face_heading_button* button)
{
	if (button == NULL)
	{
		return (ld_rectf){0, 0, 0, 0};
	}
	return button->bounds;
}

dd_status df_view_faces_cells_under(int32_t heading, df_array* out_indices)
{
	df_array_clear(out_indices);
	if (heading < 0 || (size_t)heading >= g_faces.headings.count)
	{
		return DD_OK;
	}
	const df_face_heading* hp = (const df_face_heading*)g_faces.headings.p;
	const size_t first = hp[heading].before;
	const size_t last = (size_t)(heading + 1) < g_faces.headings.count ? hp[heading + 1].before : g_faces.cells.count;
	for (size_t i = first; i < last && i < g_faces.cells.count; ++i)
	{
		int32_t* slot = (int32_t*)df_array_push(out_indices);
		if (slot == NULL)
		{
			return DD_NO_MEMORY;
		}
		*slot = (int32_t)i;
	}
	return DD_OK;
}

size_t df_view_faces_shortcuts_of(int32_t cell, df_face_suggestion_action out[4])
{
	const df_view_state* vs = g_faces.state != NULL ? g_faces.state : df_view_state_instance();
	if (cell < 0 || (size_t)cell >= g_faces.cells.count || !df_view_faces_book_editable(vs))
	{
		return 0;
	}
	const df_face_cell* c = (const df_face_cell*)df_array_at(&g_faces.cells, (size_t)cell);
	if (c->member == DF_MEMBER_SUGGESTED)
	{
		out[0] = DF_SUGGESTION_ACTION_CONFIRM;
		out[1] = DF_SUGGESTION_ACTION_REJECT;
		out[2] = DF_SUGGESTION_ACTION_NAME;
		return 3;
	}
	if (c->probably_not_face && c->shown.has_face)
	{
		out[0] = DF_SUGGESTION_ACTION_NOT_A_FACE;
		return 1;
	}
	return 0;
}

size_t df_view_faces_suggestion_buttons(int32_t cell, df_face_suggestion_button out[4])
{
	df_face_suggestion_action acts[4];
	size_t n = df_view_faces_shortcuts_of(cell, acts);
	for (size_t i = 0; i < n; ++i)
	{
		out[i].action = acts[i];
		out[i].bounds = df_view_faces_suggestion_button_bounds(cell, acts[i]);
	}
	return n;
}

ld_rectf df_view_faces_suggestion_button_bounds(int32_t index, df_face_suggestion_action action)
{
	const ld_rectf cb = df_view_faces_cell_bounds(index);
	const float bw = 24.0f;
	if (cb.width <= 0.0f || cb.height <= 0.0f)
	{
		return cb;
	}
	switch (action)
	{
	case DF_SUGGESTION_ACTION_CONFIRM: return (ld_rectf){cb.x + cb.width - bw - 2.0f, cb.y + 2.0f, bw, bw};
	case DF_SUGGESTION_ACTION_REJECT: return (ld_rectf){cb.x + cb.width - bw * 2.0f - 4.0f, cb.y + 2.0f, bw, bw};
	case DF_SUGGESTION_ACTION_NAME: return (ld_rectf){cb.x + 2.0f, cb.y + cb.height - bw - 2.0f, bw, bw};
	case DF_SUGGESTION_ACTION_NOT_A_FACE:
		return (ld_rectf){cb.x + cb.width - bw - 2.0f, cb.y + cb.height - bw - 2.0f, bw, bw};
	default: return cb;
	}
}

const df_faces_view_model* df_view_faces_model(void)
{
	return g_faces.model;
}

uint64_t df_view_faces_book_generation(void)
{
	return g_faces.book_generation;
}

uint64_t df_view_faces_grid_revision(void)
{
	return g_faces.heading_base;
}

bool df_view_faces_book_editable(const df_view_state* s)
{
	return s != NULL && s->item_index != NULL && s->item_index->faces != NULL &&
	       df_face_search_can_change_book(s->item_index->faces);
}

df_face_pane df_view_faces_pane_now(void)
{
	return g_faces.pane;
}

void df_view_faces_set_pane(df_face_pane pane)
{
	g_faces.pane = pane;
}

int32_t df_view_faces_find_row(dd_string key)
{
	if (key.len == 0)
	{
		return -1;
	}
	const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
	for (size_t i = 0; i < g_faces.rows.count; ++i)
	{
		if (dd_string_eq(rows[i].str_key, key))
		{
			return (int32_t)i;
		}
	}
	return -1;
}

void df_view_faces_hold_rows(void)
{
	g_faces.holding_rows = true;
}

void df_view_faces_release_rows(df_view_state* s)
{
	if (!g_faces.holding_rows && g_faces.pending_model == NULL && !g_faces.rows_need_build && !g_faces.build_again)
	{
		return;
	}
	g_faces.holding_rows = false;
	if (!g_faces.active)
	{
		df_faces_view_model_release(g_faces.pending_model);
		g_faces.pending_model = NULL;
		return;
	}
	if (g_faces.pending_model != NULL)
	{
		const df_faces_view_model* m = g_faces.pending_model;
		g_faces.pending_model = NULL;
		df_faces_view_model_release(g_faces.model);
		g_faces.model = m;
		build_rows_internal(s);
	}
	else
	{
		if (g_faces.rows_need_build)
		{
			build_rows_internal(s);
		}
		if (g_faces.build_again && !g_faces.building)
		{
			g_faces.build_again = false;
			df_view_faces_request_model(s);
		}
	}
}

void df_view_faces_build_rows(df_view_state* s)
{
	build_rows_internal(s);
}

void df_view_faces_changed(df_view_state* s, bool layout)
{
	df_view_faces_update_selection(s);
	uint32_t inv = (layout ? DF_VIEW_INVALID_VIEW_LAYOUT : DF_VIEW_INVALID_NONE) | DF_VIEW_INVALID_VIEW_REDRAW |
	               DF_VIEW_INVALID_COMMAND_STATE | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	               DF_VIEW_INVALID_TOOLTIP;
	df_frame_invalidate_view(inv);
}

void df_view_faces_ensure_row_visible(int32_t row)
{
	if (row >= 0 && (size_t)row < g_faces.rows.count)
	{
		const df_face_row* r = (const df_face_row*)df_array_at(&g_faces.rows, (size_t)row);
		ui_reveal(&g_faces.block.view, DF_FACES_ID_PEOPLE_LIST, r->key);
	}
}

bool df_view_faces_can_rename_row(const df_view_state* s, int32_t row)
{
	if (g_faces.combining || row < 0 || (size_t)row >= g_faces.rows.count)
	{
		return false;
	}
	const df_face_row* r = (const df_face_row*)df_array_at(&g_faces.rows, (size_t)row);
	return df_face_row_is_named(r) && df_view_faces_book_editable(s);
}

dd_status df_view_faces_known_names(const df_view_state* s, df_array* out_names)
{
	df_array_clear(out_names);
	if (s == NULL || s->item_index == NULL || s->item_index->faces == NULL)
	{
		return DD_OK;
	}
	const df_roster* roster = df_face_book_people(&s->item_index->faces->book);
	const df_kept_person* rp = (const df_kept_person*)roster->people.p;
	for (size_t i = 0; i < roster->people.count && out_names->count < 1000; ++i)
	{
		string_array_add_nocase(out_names, rp[i].name);
	}
	df_roster_release(roster);

	if (g_faces.model != NULL)
	{
		if (g_faces.model->overview != NULL)
		{
			const df_face_person* op = (const df_face_person*)g_faces.model->overview->people.p;
			for (size_t i = 0; i < g_faces.model->overview->people.count && out_names->count < 1000; ++i)
			{
				string_array_add_nocase(out_names, op[i].name);
			}
		}
		const df_faces_view_person* mp = (const df_faces_view_person*)g_faces.model->people.p;
		for (size_t i = 0; i < g_faces.model->people.count && out_names->count < 1000; ++i)
		{
			string_array_add_nocase(out_names, mp[i].name);
		}
	}
	return DD_OK;
}

df_face_ref df_view_faces_ref_of(const df_faces_shown* shown)
{
	df_face_ref ref;
	memset(&ref, 0, sizeof ref);
	ref.path = shown->path;
	ref.box = shown->area;
	if (shown->has_face && g_faces.model != NULL && g_faces.model->store != NULL &&
	    shown->face < df_face_store_face_count(g_faces.model->store))
	{
		const df_face_entry* e = df_face_store_entry(g_faces.model->store, shown->face);
		ref.box = df_face_entry_bounds(e);
		ref.position = e->position;
		if (e->has_hash)
		{
			ref.has_signature = true;
			ref.signature = df_face_store_signature(g_faces.model->store, shown->face);
		}
	}
	return ref;
}

df_face_moved df_view_faces_placement_of(uint32_t face)
{
	df_face_moved where;
	if (df_view_faces_find_moved(face, &where))
	{
		return where;
	}
	memset(&where, 0, sizeof where);
	where.face = face;
	where.row_key = df_intern(df_cs("unknown"));
	if (g_faces.model == NULL || g_faces.model->overview == NULL)
	{
		return where;
	}
	const df_overview* o = g_faces.model->overview;
	const df_face_membership* mem = df_overview_find_membership(o, face);
	if (mem != NULL)
	{
		const df_face_person* op = (const df_face_person*)df_array_at(&o->people, mem->person);
		const df_person_member* pm = (const df_person_member*)df_array_at(mem->confirmed ? &op->confirmed
		                                                                                 : &op->suggested,
		                                                                  mem->offset);
		char kbuf[DF_NAME_CAP + 8];
		dd_string key;
		if (op->id != 0)
		{
			int kn = snprintf(kbuf, sizeof kbuf, "p:%" PRIu32, op->id);
			key = df_intern(dd_string_make((const uint8_t*)kbuf, kn > 0 ? (size_t)kn : 0));
		}
		else
		{
			key = df_intern(make_lower_prefixed_key("n:", op->name, dd_slice_of(kbuf, sizeof kbuf)));
		}
		if (pm->kind == DF_MEMBER_SUGGESTED)
		{
			where.row_key = df_string_empty();
			where.offer_key = key;
		}
		else
		{
			where.row_key = key;
		}
		where.kind = pm->kind;
		where.score = pm->score;
	}
	else if (u32_binary_search(&o->hidden, face))
	{
		where.row_key = df_intern(df_cs("hidden"));
		where.not_a_face = df_overview_is_not_a_face(o, face);
	}
	return where;
}

void df_view_faces_open_items(df_view_state* s, const df_search* search, dd_view_string selection)
{
	if (!df_view_state_open(s, search, selection))
	{
		return;
	}
	if (df_history_state_current_view(&s->history) == DF_VIEW_TYPE_FACES)
	{
		df_history_state_add(&s->history, search, selection, (dd_view_string){NULL, 0});
	}
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

void df_view_faces_open_picture_in_folder(df_view_state* s, dd_string path)
{
	df_search search;
	df_search_init(&search);
	(void)df_search_add_selector_text(&search, sys_path_folder(path));
	dd_view_string sel = {&path, 1};
	df_view_faces_open_items(s, &search, sel);
}

const df_faces_shown* df_view_faces_single_selected_face(void)
{
	if (!df_view_faces_faces_targeted() || g_faces.selected_cell_keys.count != 1)
	{
		return NULL;
	}
	const dd_string key = *(const dd_string*)g_faces.selected_cell_keys.p;
	const df_face_cell* cp = (const df_face_cell*)g_faces.cells.p;
	for (size_t i = 0; i < g_faces.cells.count; ++i)
	{
		if (dd_string_eq(cp[i].str_key, key))
		{
			return &cp[i].shown;
		}
	}
	return NULL;
}

const df_faces_shown* df_view_faces_face_search_target(void)
{
	const df_faces_shown* sel = df_view_faces_single_selected_face();
	if (sel == NULL || !sel->has_face || g_faces.model == NULL || g_faces.model->store == NULL)
	{
		return NULL;
	}
	if (sel->face < df_face_store_face_count(g_faces.model->store) &&
	    df_face_store_entry(g_faces.model->store, sel->face)->has_hash)
	{
		return sel;
	}
	return NULL;
}

dd_string df_view_faces_person_search_target(dd_slice_u8 out)
{
	if (df_view_faces_faces_targeted())
	{
		return df_string_empty();
	}
	df_array sel_rows;
	df_array_init(&sel_rows, sizeof(int32_t));
	(void)df_view_faces_selected_rows(&sel_rows);
	dd_string result = df_string_empty();
	if (sel_rows.count == 1)
	{
		int32_t ri = *(const int32_t*)sel_rows.p;
		const df_face_row* r = (const df_face_row*)df_array_at(&g_faces.rows, (size_t)ri);
		if (df_face_row_is_named(r))
		{
			result = df_text_copy(out, df_text_of(dd_view_of((const uint8_t*)r->title, sizeof r->title)));
		}
	}
	df_array_free(&sel_rows);
	return result;
}

void df_view_faces_set_open_person(dd_string person)
{
	df_text_copy(dd_slice_of(g_faces.open_person, sizeof g_faces.open_person), person);
}

void df_view_faces_set_filter_text(dd_string text)
{
	df_text_copy(dd_slice_of(g_faces.filter, sizeof g_faces.filter), text);
}

void df_view_faces_clear_surname_collapsed(dd_string surname)
{
	string_array_remove_nocase(&g_faces.collapsed_surnames, surname);
	string_array_remove_nocase(&g_faces.filtered_collapsed, surname);
}

void df_view_faces_set_combining(bool combining)
{
	g_faces.combining = combining;
}

bool df_view_faces_is_combining(void)
{
	return g_faces.combining;
}

void df_view_faces_clear_moved(void)
{
	df_array_clear(&g_faces.moved);
}

void df_view_faces_record_moved(const df_face_moved* m)
{
	df_face_moved* mp = (df_face_moved*)g_faces.moved.p;
	for (size_t i = 0; i < g_faces.moved.count; ++i)
	{
		if (mp[i].face == m->face)
		{
			mp[i] = *m;
			return;
		}
	}
	df_face_moved* slot = (df_face_moved*)df_array_push(&g_faces.moved);
	if (slot != NULL)
	{
		*slot = *m;
	}
}

bool df_view_faces_find_moved(uint32_t face, df_face_moved* out)
{
	const df_face_moved* mp = (const df_face_moved*)g_faces.moved.p;
	for (size_t i = 0; i < g_faces.moved.count; ++i)
	{
		if (mp[i].face == face)
		{
			if (out != NULL)
			{
				*out = mp[i];
			}
			return true;
		}
	}
	return false;
}

void df_view_faces_set_selection_labels(dd_string title, dd_string detail, dd_string confirm_label,
                                        dd_string remove_label, dd_string delete_label)
{
	df_text_copy(dd_slice_of(g_faces.selection_title, sizeof g_faces.selection_title), title);
	df_text_copy(dd_slice_of(g_faces.selection_detail, sizeof g_faces.selection_detail), detail);
	df_text_copy(dd_slice_of(g_faces.confirm_label, sizeof g_faces.confirm_label), confirm_label);
	df_text_copy(dd_slice_of(g_faces.remove_label, sizeof g_faces.remove_label), remove_label);
	df_text_copy(dd_slice_of(g_faces.delete_label, sizeof g_faces.delete_label), delete_label);
}

void df_view_faces_set_panel_progress(dd_string text, bool photos, bool videos, bool pause_visible, df_text_id action,
                                      dd_string book_text, bool delete_enabled)
{
	df_text_copy(dd_slice_of(g_faces.status_buf, sizeof g_faces.status_buf), text);
	if (g_faces.panel.view.def == NULL)
	{
		return;
	}
	g_faces.panel.photos.value = photos ? UI_CHECK_ON : UI_CHECK_OFF;
	g_faces.panel.videos.value = videos ? UI_CHECK_ON : UI_CHECK_OFF;
	df_text_copy(dd_slice_of(g_faces.panel.progress_buf, sizeof g_faces.panel.progress_buf), text);
	g_faces.panel.scan_action = action;
	df_text_copy(dd_slice_of(g_faces.panel.pause_buf, sizeof g_faces.panel.pause_buf), df_tt(action));
	df_text_copy(dd_slice_of(g_faces.panel.book_buf, sizeof g_faces.panel.book_buf), book_text);
	if (ui_view_shown(&g_faces.panel.view))
	{
		ui_update(&g_faces.panel.view, DF_FACES_PANEL_ID_PHOTOS);
		ui_update(&g_faces.panel.view, DF_FACES_PANEL_ID_VIDEOS);
		ui_update(&g_faces.panel.view, DF_FACES_PANEL_ID_PROGRESS);
		ui_update(&g_faces.panel.view, DF_FACES_PANEL_ID_PAUSE);
		ui_show(&g_faces.panel.view, DF_FACES_PANEL_ID_PAUSE, pause_visible);
		ui_update(&g_faces.panel.view, DF_FACES_PANEL_ID_BOOK);
		ui_enable(&g_faces.panel.view, DF_FACES_PANEL_ID_DELETE, delete_enabled);
	}
}

void df_view_faces_request_crop_for(const df_faces_shown* face, int32_t edge)
{
	(void)edge;
	if (face == NULL || face->path.len == 0)
	{
		return;
	}
	g_faces.preview_face = *face;
	request_crops(df_view_state_instance());
}

const df_image* df_view_faces_find_crop_image(const df_faces_shown* face)
{
	if (face == NULL || face->path.len == 0)
	{
		return NULL;
	}
	char kbuf[DF_CROP_KEY_CAP];
	dd_string key = df_faces_crop_key(face, dd_slice_of(kbuf, sizeof kbuf));
	const df_crop_cache_entry* ce = find_crop_entry(key);
	return ce != NULL ? ce->image : NULL;
}

void df_view_faces_model_arrived_for_tests(df_view_state* s, const df_faces_view_model* model)
{
	ensure_arrays_init();
	if (model == NULL)
	{
		return;
	}
	if (g_faces.model == NULL || g_faces.model->store != model->store)
	{
		clear_crops_cache();
		memset(&g_faces.preview_face, 0, sizeof g_faces.preview_face);
		g_faces.bubble_picture_key = df_string_empty();
		++g_faces.crop_generation;
		df_array_clear(&g_faces.moved);
		df_hash_clear(&g_faces.unknown_order.place);
		df_hash_clear(&g_faces.unknown_order.run);
		g_faces.unknown_order.next = 0;
	}
	df_faces_view_model_release(g_faces.model);
	g_faces.model = df_faces_view_model_retain(model);
	g_faces.active = true;
	build_rows_internal(s != NULL ? s : df_view_state_instance());
}

void df_view_faces_click_cell_for_tests(df_view_state* s, int32_t cell, bool shift, bool ctrl)
{
	if (cell < 0 || (size_t)cell >= g_faces.cells.count)
	{
		return;
	}
	const df_face_cell* cp = (const df_face_cell*)g_faces.cells.p;
	if (shift)
	{
		int32_t anchor = cell;
		if (g_faces.focus_cell_key.len > 0)
		{
			for (size_t i = 0; i < g_faces.cells.count; ++i)
			{
				if (dd_string_eq(cp[i].str_key, g_faces.focus_cell_key))
				{
					anchor = (int32_t)i;
					break;
				}
			}
		}
		if (!ctrl)
		{
			df_array_clear(&g_faces.selected_cell_keys);
		}
		const int32_t lo = anchor < cell ? anchor : cell;
		const int32_t hi = anchor > cell ? anchor : cell;
		for (int32_t i = lo; i <= hi; ++i)
		{
			add_key_unique(&g_faces.selected_cell_keys, cp[i].str_key);
		}
	}
	else if (ctrl)
	{
		bool found = false;
		dd_string* sk = (dd_string*)g_faces.selected_cell_keys.p;
		for (size_t i = 0; i < g_faces.selected_cell_keys.count; ++i)
		{
			if (dd_string_eq(sk[i], cp[cell].str_key))
			{
				df_array_remove(&g_faces.selected_cell_keys, i);
				found = true;
				break;
			}
		}
		if (!found)
		{
			add_key_unique(&g_faces.selected_cell_keys, cp[cell].str_key);
		}
		g_faces.focus_cell_key = cp[cell].str_key;
	}
	else
	{
		df_array_clear(&g_faces.selected_cell_keys);
		add_key_unique(&g_faces.selected_cell_keys, cp[cell].str_key);
		g_faces.focus_cell_key = cp[cell].str_key;
	}
	g_faces.pane = DF_FACE_PANE_FACES;
	apply_selection_to_records();
	bind_collections();
	df_view_faces_changed(s, false);
}

void df_view_faces_layout_for_tests(df_view_state* s, ld_size size)
{
	(void)s;
	const float groups_w = df_setting()->faces.groups_width > 0 ? (float)df_setting()->faces.groups_width
	                                                            : (float)DF_PEOPLE_WIDTH;
	g_faces.block.people_list.control.bounds = (ld_rectf){0.0f, 0.0f, groups_w, (float)size.height};
	const float faces_w = (float)size.width - groups_w;
	g_faces.block.faces_tiles.control.bounds = (ld_rectf){groups_w, 0.0f, faces_w > 0.0f ? faces_w : (float)size.width,
	                                                      (float)size.height};

	const uint32_t tile_size = g_faces.tile_size > 0 ? g_faces.tile_size : 120u;
	const float avail_w = g_faces.block.faces_tiles.control.bounds.width;
	const size_t cols = avail_w > (float)tile_size ? (size_t)(avail_w / (float)tile_size) : 1u;
	const float heading_h = 28.0f;
	const float cell_h = (float)tile_size + 24.0f;

	df_face_heading* hp = (df_face_heading*)g_faces.headings.p;
	df_face_cell* cp = (df_face_cell*)g_faces.cells.p;
	float y = 0.0f;
	for (size_t i = 0; i < g_faces.headings.count; ++i)
	{
		hp[i].bounds = (ld_rectf){0.0f, y, avail_w, heading_h};
		y += heading_h;
		const size_t first = hp[i].before;
		const size_t last = (i + 1 < g_faces.headings.count) ? hp[i + 1].before : g_faces.cells.count;
		const size_t count = last > first ? last - first : 0;
		for (size_t k = first; k < last; ++k)
		{
			const size_t rel = k - first;
			const size_t col = rel % cols;
			const size_t row = rel / cols;
			cp[k].bounds = (ld_rectf){(float)col * (float)tile_size, y + (float)row * cell_h, (float)tile_size,
			                          (float)tile_size};
		}
		const size_t rows = (count + cols - 1) / cols;
		y += (float)rows * cell_h;
	}
	g_faces.test_content_height = y;
	g_faces.test_viewport_height = (float)size.height;
	if (g_faces.test_anchor_key.len > 0)
	{
		for (size_t i = 0; i < g_faces.headings.count; ++i)
		{
			if (dd_string_eq(hp[i].key, g_faces.test_anchor_key))
			{
				const float max_y = y > (float)size.height ? y - (float)size.height : 0.0f;
				float target_y = hp[i].bounds.y - g_faces.test_anchor_screen_y;
				if (target_y < 0.0f)
				{
					target_y = 0.0f;
				}
				if (target_y > max_y)
				{
					target_y = max_y;
				}
				g_faces.block.faces_tiles.items.scroll.offset.y = target_y;
				break;
			}
		}
		g_faces.test_anchor_key = df_string_empty();
	}
}

void df_view_faces_key_down_for_tests(df_view_state* s, uint32_t key, uint16_t mods)
{
	(void)faces_ops_key_down(s, (uint16_t)key, mods);
}

void df_view_faces_toggle_surname_for_tests(df_view_state* s, int32_t row)
{
	toggle_surname_row(s, row);
}

void df_view_faces_scroll_for_tests(df_view_state* s, int32_t y)
{
	g_faces.block.faces_tiles.items.scroll.offset.y = (float)y;
	df_view_faces_changed(s, false);
}

int32_t df_view_faces_scroll_y_for_tests(void)
{
	return (int32_t)g_faces.block.faces_tiles.items.scroll.offset.y;
}

bool df_view_faces_wheel_for_tests(df_view_state* s, int32_t delta_y)
{
	const float max_y = g_faces.test_content_height > g_faces.test_viewport_height
	                        ? g_faces.test_content_height - g_faces.test_viewport_height
	                        : 0.0f;
	if (max_y <= 0.0f)
	{
		return false;
	}
	float ny = (float)g_faces.block.faces_tiles.items.scroll.offset.y - (float)delta_y;
	if (ny < 0.0f)
	{
		ny = 0.0f;
	}
	if (ny > max_y)
	{
		ny = max_y;
	}
	g_faces.block.faces_tiles.items.scroll.offset.y = ny;
	df_view_faces_changed(s, false);
	return true;
}

void df_view_faces_click_heading_for_tests(df_view_state* s, int32_t heading)
{
	df_array indices;
	df_array_init(&indices, sizeof(int32_t));
	if (df_view_faces_cells_under(heading, &indices) == DD_OK && indices.count > 0)
	{
		df_view_faces_select_cells(s, (dd_view_i32){(const int32_t*)indices.p, indices.count});
	}
	df_array_free(&indices);
}

dd_string df_view_faces_status(void)
{
	return df_cs(g_faces.status_buf);
}

bool df_view_faces_render_people_for_tests(df_view_state* s, ld_size size, dd_slice_u8 out_long, dd_slice_u8 out_short)
{
	df_view_faces_layout_for_tests(s, size);
	const int32_t gw = (int32_t)g_faces.block.people_list.control.bounds.width;
	const size_t max_chars = (size_t)(gw > 60 ? (gw - 48) / 8 : 8);

	const df_face_row* rows = (const df_face_row*)g_faces.rows.p;
	bool got_long = false;
	bool got_short = false;
	for (size_t i = 0; i < g_faces.rows.count && !(got_long && got_short); ++i)
	{
		if (!df_face_row_is_named(&rows[i]))
		{
			continue;
		}
		const dd_string title = df_cs(rows[i].title);
		if (title.len <= max_chars && !got_short)
		{
			(void)df_text_copy(out_short, title);
			got_short = true;
		}
		else if (title.len > max_chars && !got_long)
		{
			size_t cut = max_chars > 1 ? max_chars - 1 : 0;
			while (cut > 0 && (title.p[cut] & 0xC0u) == 0x80u)
			{
				--cut;
			}
			char tmp[DF_NAME_CAP];
			const size_t n = cut < sizeof tmp - 4 ? cut : sizeof tmp - 4;
			memcpy(tmp, title.p, n);
			memcpy(tmp + n, "\xE2\x80\xA6", 4);
			(void)df_text_copy(out_long, df_cs(tmp));
			got_long = true;
		}
	}
	return got_long && got_short;
}

dd_string df_view_faces_bubble_cell_for_tests(df_view_state* s, int32_t cell, dd_slice_u8 out)
{
	if (out.p == NULL || out.len == 0)
	{
		return df_string_empty();
	}
	out.p[0] = '\0';
	if (cell < 0 || (size_t)cell >= g_faces.cells.count)
	{
		return (dd_string){out.p, 0};
	}
	const df_face_cell* c = (const df_face_cell*)df_array_at(&g_faces.cells, (size_t)cell);
	dd_string who = g_faces.review_person[0] != '\0' ? df_cs(g_faces.review_person)
	                : c->not_a_face                  ? df_tt(DF_T_COMMAND_FACE_NOT_A_FACE)
	                : c->hidden                      ? df_tt(DF_T_FACES_HIDDEN_SECTION)
	                                                 : df_tt(DF_T_UNKNOWN);
	const dd_string fname = sys_path_file_name(c->shown.path);

	char date_buf[64];
	date_buf[0] = '\0';
	char place_buf[256];
	place_buf[0] = '\0';

	if (s != NULL && s->item_index != NULL && c->shown.path.len > 0)
	{
		df_index_file idx_file;
		memset(&idx_file, 0, sizeof idx_file);
		if (df_index_state_find_item(s->item_index, c->shown.path, &idx_file))
		{
			const int64_t instant = df_index_file_created(&idx_file);
			if (instant != 0)
			{
				(void)df_format_date(instant, dd_slice_of((uint8_t*)date_buf, sizeof date_buf));
			}
			if (idx_file.has_metadata)
			{
				const df_item_metadata* md = &idx_file.metadata;
				if (df_interned_text(md->location_place).len > 0 && df_interned_text(md->location_state).len > 0 &&
				    df_interned_text(md->location_country).len > 0)
				{
					snprintf(place_buf, sizeof place_buf, "%.*s, %.*s, %.*s",
					         (int)df_interned_text(md->location_place).len,
					         (const char*)df_interned_text(md->location_place).p,
					         (int)df_interned_text(md->location_state).len,
					         (const char*)df_interned_text(md->location_state).p,
					         (int)df_interned_text(md->location_country).len,
					         (const char*)df_interned_text(md->location_country).p);
				}
				else if (df_interned_text(md->location_place).len > 0 && df_interned_text(md->location_country).len > 0)
				{
					snprintf(place_buf, sizeof place_buf, "%.*s, %.*s", (int)df_interned_text(md->location_place).len,
					         (const char*)df_interned_text(md->location_place).p,
					         (int)df_interned_text(md->location_country).len,
					         (const char*)df_interned_text(md->location_country).p);
				}
				else if (df_interned_text(md->location_place).len > 0)
				{
					(void)df_text_copy(dd_slice_of((uint8_t*)place_buf, sizeof place_buf),
					                   df_interned_text(md->location_place));
				}
			}
		}
	}

	const int n = snprintf((char*)out.p, out.len, "%.*s — %.*s%s%s%s%s", (int)who.len, (const char*)who.p,
	                       (int)fname.len, (const char*)fname.p, date_buf[0] != '\0' ? " · " : "", date_buf,
	                       place_buf[0] != '\0' ? " · " : "", place_buf);
	if (n <= 0)
	{
		return (dd_string){out.p, 0};
	}
	const size_t written = (size_t)n < out.len ? (size_t)n : out.len - 1;
	return (dd_string){out.p, written};
}
