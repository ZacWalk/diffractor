// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: People review commands, the popup that names faces, undoable face placements, deleting the pictures
// faces are in, saving names to files, CSV, scan controls, and opening Faces on a folder's faces with the folder's
// name it can offer. Owned by docs/faces.md#9-the-faces-view.

#include "view_faces_actions.h"

#include "app.h"
#include "app_command_status.h"
#include "app_commands.h"
#include "app_match.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_util.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/window.h"
#include "model_index.h"
#include "model_search.h"
#include "ui_dialog.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	DF_FACES_NAMES_GIVEN_KEPT = 12,
	DF_FACE_TILE_CACHE_KEPT = 96,
	DF_MAX_FACE_BOOK_BYTES = 512u * 1024u * 1024u, /* 512 MiB */
	DF_NAME_FACE_MAX_THUMBS = 7,
	DF_PICKER_MAX_ROWS = 9,
	DF_SAVE_NAMES_LISTED = 12,
	DF_TITLE_TILE_EDGE = 112,
	DF_PORTRAIT_EDGE = 64
};

/* ---- Module state -------------------------------------------------------------------------------------------- */

typedef struct df_face_spot
{
	dd_string path; /* interned */
	df_rectd area;
	bool has_frame_ms;
	uint32_t frame_ms;
} df_face_spot;

typedef struct df_face_tile_entry
{
	dd_string key; /* interned */
	const df_image* image;
} df_face_tile_entry;

typedef struct df_placement_target
{
	char label[DF_NAME_CAP];
	dd_string key; /* interned */
	uint32_t person;
	uint64_t generation;
} df_placement_target;

typedef struct df_picker_row
{
	uint64_t key;
	char edit_text[DF_NAME_CAP];
	char label[DF_LINE_CAP];
	char count_text[64];
	dd_string person_name; /* interned; empty for New person */
	uint32_t icon;
	uint8_t ui_state;
	const df_image* portrait; /* retained while row lives */
	draw_texture_ref texture;
} df_picker_row;

enum
{
	DF_NF_ID_ROOT = 1,
	DF_NF_ID_ICON,
	DF_NF_ID_TITLE,
	DF_NF_ID_DETAILS,
	DF_NF_ID_THUMBS_ROW,
	DF_NF_ID_THUMB_0,
	DF_NF_ID_THUMB_1,
	DF_NF_ID_THUMB_2,
	DF_NF_ID_THUMB_3,
	DF_NF_ID_THUMB_4,
	DF_NF_ID_THUMB_5,
	DF_NF_ID_THUMB_6,
	DF_NF_ID_THUMB_MORE,
	DF_NF_ID_EDIT,
	DF_NF_ID_LIST,
	DF_NF_ID_NEXT_CHECK,
	DF_NF_ID_OK,
	DF_NF_ID_CANCEL,
	DF_NF_ID_CLOSE
};

typedef void df_name_answer_fn(void* ctx, bool ok, dd_string name, bool next);

typedef struct df_name_face_dialog_block
{
	ui_view view;
	ui_box_state root;
	ui_icon_state icon;
	ui_label_state title_label;
	char title_buf[DF_LINE_CAP];
	ui_label_state details_label;
	char details_buf[DF_MESSAGE_CAP];
	ui_box_state thumbs_row;
	ui_picture_state thumb_pics[DF_NAME_FACE_MAX_THUMBS];
	ui_label_state thumb_more;
	char thumb_more_buf[32];
	ui_separator_state sep;
	ui_edit_state search_edit;
	char search_buf[DF_NAME_CAP];
	char search_undo[DF_NAME_CAP];
	ui_list_state list;
	ui_check_state next_check;
	ui_button_state ok_btn;
	char ok_buf[DF_NAME_CAP];
	ui_button_state cancel_btn;
	ui_button_state close_btn;
} df_name_face_dialog_block;

typedef struct df_faces_actions_state
{
	/* Session-local recent names given to faces (latest first, up to 12). UI thread only. */
	dd_string names_given[DF_FACES_NAMES_GIVEN_KEPT];
	size_t names_given_count;

	/* Cached cut face tiles (up to 96). UI thread only. */
	df_face_tile_entry face_tiles[DF_FACE_TILE_CACHE_KEPT];
	size_t face_tile_count;

	/* Placement & Undo state. UI thread only. */
	df_array before_placement; /* df_face_moved */
	bool has_placement_edit;
	df_book_edit placement_edit;
	bool placement_refreshes_model;
	df_placement_target destination;

	char confirm_label[DF_LINE_CAP];
	char remove_label[DF_LINE_CAP];
	char delete_label[DF_LINE_CAP];
	char selection_title[DF_LINE_CAP];
	char selection_detail[DF_LINE_CAP];
	char last_placement[DF_LINE_CAP];
	char undo_detail[DF_LINE_CAP];

	/* Active "Name face" dialog state (at most one modal dialog at a time). */
	df_name_face_dialog_block nf_block;
	bool nf_open;
	df_view_state* nf_view_state;
	const df_overview* nf_overview; /* retained */
	df_picker_row nf_rows[DF_PICKER_MAX_ROWS];
	size_t nf_row_count;
	const df_image* nf_title_images[DF_NAME_FACE_MAX_THUMBS];
	draw_texture_ref nf_title_textures[DF_NAME_FACE_MAX_THUMBS];
	size_t nf_title_image_count;
	size_t nf_total_count;
	dd_string nf_likely[8];
	size_t nf_likely_count;
	dd_string nf_offer;
	df_array nf_leave_out; /* dd_string interned */
	bool nf_preselect;
	bool nf_offer_next;
	uint64_t nf_search_gen;
	uint64_t nf_view_gen;
	char nf_selected_name[DF_NAME_CAP];
	bool nf_has_selected_name;
	df_name_answer_fn* nf_done;
	void* nf_done_ctx;
} df_faces_actions_state;

static df_faces_actions_state state;

/* ---- Formatting helpers -------------------------------------------------------------------------------------- */

static dd_string count_faces(size_t n, dd_slice_u8 out)
{
	return df_format_plural(DF_P_FACES_COUNT_FMT, (int64_t)n, 0, out);
}

static dd_string about_how_long(uint32_t photos, uint32_t videos, double rate, dd_slice_u8 out)
{
	const double photos_a_second = 5.0;
	const double seconds_a_video = 4.0;
	const double workers = (double)df_max_i32(1, df_index_state_face_threads());
	const double seconds = rate > 0.0 ? (double)(photos + videos) / rate
	                                  : ((double)photos / photos_a_second + (double)videos * seconds_a_video) / workers;
	const int64_t minutes = (int64_t)ceil(seconds / 60.0);
	if (minutes < 60)
	{
		return df_format_plural(DF_P_FACES_MINUTES_FMT, minutes < 1 ? 1 : minutes, 0, out);
	}
	return df_format_plural(DF_P_FACES_HOURS_FMT, (minutes + 30) / 60, 0, out);
}

static dd_string count_read(const df_face_search* faces, uint32_t n, dd_slice_u8 out)
{
	const df_plural_id fmt = !df_face_search_reads_videos(faces)   ? DF_P_FACES_PICTURES_FMT
	                         : !df_face_search_reads_photos(faces) ? DF_P_FACES_VIDEOS_FMT
	                                                               : DF_P_FACES_ITEMS_FMT;
	return df_format_plural(fmt, (int64_t)n, 0, out);
}

static void remember_name_given(dd_string name)
{
	const dd_string interned = df_intern(name);
	if (interned.len == 0)
	{
		return;
	}
	size_t write = 0;
	for (size_t i = 0; i < state.names_given_count; ++i)
	{
		if (!df_text_ieq(state.names_given[i], interned))
		{
			state.names_given[write++] = state.names_given[i];
		}
	}
	state.names_given_count = write;
	if (state.names_given_count >= DF_FACES_NAMES_GIVEN_KEPT)
	{
		state.names_given_count = DF_FACES_NAMES_GIVEN_KEPT - 1;
	}
	for (size_t i = state.names_given_count; i > 0; --i)
	{
		state.names_given[i] = state.names_given[i - 1];
	}
	state.names_given[0] = interned;
	state.names_given_count++;
}

/* ---- Face spot & tile cutting -------------------------------------------------------------------------------- */

static df_face_spot spot_of(const df_face_store* store, uint32_t face)
{
	const df_picture_run* run = df_face_store_run_of_face(store, face);
	const df_face_entry* entry = df_face_store_entry(store, face);
	df_face_spot s;
	s.path = df_interned_text(run->path);
	s.area = df_face_entry_bounds(entry);
	s.has_frame_ms = run->video;
	s.frame_ms = run->video ? entry->time_ms : 0u;
	return s;
}

static dd_string face_tile_key(const df_face_spot* s, int32_t edge, dd_slice_u8 out)
{
	const uint32_t frame = s->has_frame_ms ? s->frame_ms : UINT32_MAX;
	const int n = snprintf((char*)out.p, out.len, "%.*s|%.17g|%.17g|%.17g|%.17g|%u|%d", (int)s->path.len,
	                       (const char*)s->path.p, s->area.x, s->area.y, s->area.width, s->area.height, frame, edge);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return (dd_string){out.p, out.len > 0 ? out.len - 1 : 0};
	}
	return (dd_string){out.p, (size_t)n};
}

static const df_image* find_cached_face_tile(dd_string key)
{
	for (size_t i = 0; i < state.face_tile_count; ++i)
	{
		if (dd_string_eq(state.face_tiles[i].key, key))
		{
			return state.face_tiles[i].image;
		}
	}
	return NULL;
}

static void store_cached_face_tile(dd_string key, const df_image* img)
{
	if (img == NULL)
	{
		return;
	}
	const dd_string interned = df_intern(key);
	for (size_t i = 0; i < state.face_tile_count; ++i)
	{
		if (dd_string_eq(state.face_tiles[i].key, interned))
		{
			df_image_release(state.face_tiles[i].image);
			state.face_tiles[i].image = df_image_retain(img);
			return;
		}
	}
	if (state.face_tile_count >= DF_FACE_TILE_CACHE_KEPT)
	{
		df_image_release(state.face_tiles[0].image);
		memmove(&state.face_tiles[0], &state.face_tiles[1],
		        (DF_FACE_TILE_CACHE_KEPT - 1) * sizeof(state.face_tiles[0]));
		state.face_tile_count = DF_FACE_TILE_CACHE_KEPT - 1;
	}
	state.face_tiles[state.face_tile_count].key = interned;
	state.face_tiles[state.face_tile_count].image = df_image_retain(img);
	state.face_tile_count++;
}

typedef void df_cut_tiles_done_fn(void* ctx, const df_image* const* tiles, size_t count);

typedef struct df_cut_tiles_task
{
	df_view_state* view_state;
	df_face_spot spots[DF_PICKER_MAX_ROWS];
	const df_image* tiles[DF_PICKER_MAX_ROWS];
	size_t count;
	int32_t edge;
	df_cut_tiles_done_fn* done;
	void* ctx;
} df_cut_tiles_task;

static void cut_tiles_task_free(df_cut_tiles_task* task)
{
	for (size_t i = 0; i < task->count; ++i)
	{
		df_image_release(task->tiles[i]);
	}
	dd_free(df_alloc(), task, sizeof(*task));
}

/* A cut that will not run or answer leaves its rows' placeholders; any thread. */
static void cut_tiles_release(void* block)
{
	cut_tiles_task_free((df_cut_tiles_task*)block);
}

static void cut_tiles_ui(void* block)
{
	df_cut_tiles_task* task = (df_cut_tiles_task*)block;

	for (size_t i = 0; i < task->count; ++i)
	{
		if (task->tiles[i] != NULL)
		{
			char key_buf[DF_PATH_CAP + 128];
			const dd_string key = face_tile_key(&task->spots[i], task->edge, dd_slice_of(key_buf, sizeof key_buf));
			store_cached_face_tile(key, task->tiles[i]);
		}
	}
	if (task->done != NULL)
	{
		task->done(task->ctx, task->tiles, task->count);
	}
	cut_tiles_task_free(task);
}

static void cut_tiles_worker(void* block)
{
	df_cut_tiles_task* task = (df_cut_tiles_task*)block;

	df_files ff;
	if (df_files_init(&ff) == DD_OK)
	{
		const df_faces_tuning* t = df_faces_defaults();
		for (size_t i = 0; i < task->count && !df_app_is_closing(); ++i)
		{
			const df_face_spot* s = &task->spots[i];
			if (task->tiles[i] != NULL || s->area.width <= 0.0)
			{
				continue;
			}
			df_index_file item;
			if (!df_index_state_find_item(task->view_state->item_index, s->path, &item) || item.ft == NULL)
			{
				continue;
			}
			const bool from_video = s->has_frame_ms;
			if (item.ft->group != &df_file_group_photo && !from_video)
			{
				continue;
			}
			const double scale = fmax(s->area.width, s->area.height) * 1.6;
			const int32_t raw_bound = (int32_t)ceil((double)task->edge / scale);
			const int32_t bound = df_clamp_i32(raw_bound, task->edge, t->decode_edge);
			const df_image* src = df_decode_face_source(&ff, s->path, item.ft, from_video,
			                                            s->has_frame_ms ? s->frame_ms : 0u, (ld_size){bound, bound});
			if (src != NULL)
			{
				task->tiles[i] = df_faces_cut_tile(src, s->area, task->edge);
				df_image_release(src);
			}
		}
		df_files_free(&ff);
	}

	(void)df_ui_post_owned(cut_tiles_ui, task, cut_tiles_release);
}

static void cut_face_tiles(df_view_state* s, const df_face_spot* spots, size_t count, int32_t edge,
                           df_cut_tiles_done_fn* done, void* ctx)
{
	if (count == 0)
	{
		done(ctx, NULL, 0);
		return;
	}
	if (count > DF_PICKER_MAX_ROWS)
	{
		count = DF_PICKER_MAX_ROWS;
	}

	const df_image* cached[DF_PICKER_MAX_ROWS];
	bool missing = false;
	for (size_t i = 0; i < count; ++i)
	{
		char key_buf[DF_PATH_CAP + 128];
		const dd_string key = face_tile_key(&spots[i], edge, dd_slice_of(key_buf, sizeof key_buf));
		cached[i] = find_cached_face_tile(key);
		if (cached[i] == NULL)
		{
			missing = true;
		}
	}

	if (!missing)
	{
		for (size_t i = 0; i < count; ++i)
		{
			(void)df_image_retain(cached[i]);
		}
		done(ctx, cached, count);
		for (size_t i = 0; i < count; ++i)
		{
			df_image_release(cached[i]);
		}
		return;
	}

	df_cut_tiles_task* task = (df_cut_tiles_task*)dd_alloc(df_alloc(), sizeof(*task));
	if (task == NULL)
	{
		done(ctx, cached, count);
		return;
	}
	memset(task, 0, sizeof(*task));
	task->view_state = s;
	task->count = count;
	task->edge = edge;
	task->done = done;
	task->ctx = ctx;
	for (size_t i = 0; i < count; ++i)
	{
		task->spots[i] = spots[i];
		task->tiles[i] = cached[i] != NULL ? df_image_retain(cached[i]) : NULL;
	}

	/* A cut that never starts still shows the portraits the cache holds, as when the task cannot be made. */
	if (df_async_post_owned(DF_QUEUE_THUMBNAIL_DECODE, cut_tiles_worker, task, cut_tiles_release) != DD_OK)
	{
		done(ctx, cached, count);
	}
}

/* ---- Overview helpers ---------------------------------------------------------------------------------------- */

static const df_face_person* find_overview_person(const df_overview* o, dd_string name)
{
	if (o == NULL || name.len == 0)
	{
		return NULL;
	}
	const df_face_person* people = (const df_face_person*)o->people.p;
	for (size_t i = 0; i < o->people.count; ++i)
	{
		if (df_text_ieq(people[i].name, name))
		{
			return &people[i];
		}
	}
	return NULL;
}

static const df_face_person* overview_person_of_face(const df_overview* o, uint32_t face)
{
	const df_face_membership* m = df_overview_find_membership(o, face);
	if (m == NULL || m->person >= o->people.count)
	{
		return NULL;
	}
	return (const df_face_person*)df_array_at(&o->people, m->person);
}

/* ---- Person picker & Name-face dialog ------------------------------------------------------------------------ */

static const ui_field df_picker_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_picker_row, key)},
	{.use = UI_USE_TITLE,
     .type = UI_TYPE_CHARS,
     .at = offsetof(df_picker_row, label),
     .size = sizeof(((df_picker_row*)0)->label)},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(df_picker_row, icon)},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_CHARS,
     .at = offsetof(df_picker_row, count_text),
     .size = sizeof(((df_picker_row*)0)->count_text),
     .flags = UI_FIELD_RIGHT},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_picker_row, ui_state)},
};

static const ui_def df_name_face_def[] = {
	{.kind = UI_DOCK,
     .id = DF_NF_ID_ROOT,
     .children = 2,
     .pad = 16,
     .gap = DF_GAP_GROUP,
     .flags = UI_CAPTION,
     .state = offsetof(df_name_face_dialog_block, root)},
	DF_DIALOG_CONTENT(6, DF_GAP_GROUP),
	{.kind = UI_ROW, .children = 2, .gap = 12, .align = UI_ALIGN_START},
	{.kind = UI_ICON,
     .id = DF_NF_ID_ICON,
     .icon = DF_ICON_PERSON,
     .width = 28,
     .height = 28,
     .state = offsetof(df_name_face_dialog_block, icon)},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = DF_GAP_COMPACT},
	{.kind = UI_LABEL,
     .id = DF_NF_ID_DETAILS,
     .flags = UI_WRAP,
     .state = offsetof(df_name_face_dialog_block, details_label),
     .buffer = offsetof(df_name_face_dialog_block, details_buf),
     .capacity = sizeof(((df_name_face_dialog_block*)0)->details_buf)},
	{.kind = UI_ROW,
     .id = DF_NF_ID_THUMBS_ROW,
     .children = 8,
     .gap = 6,
     .align = UI_ALIGN_CENTRE,
     .state = offsetof(df_name_face_dialog_block, thumbs_row)},
	{.kind = UI_PICTURE,
     .id = DF_NF_ID_THUMB_0,
     .width = 56,
     .height = 56,
     .state = (uint32_t)offsetof(df_name_face_dialog_block, thumb_pics[0])},
	{.kind = UI_PICTURE,
     .id = DF_NF_ID_THUMB_1,
     .width = 56,
     .height = 56,
     .state = (uint32_t)offsetof(df_name_face_dialog_block, thumb_pics[1])},
	{.kind = UI_PICTURE,
     .id = DF_NF_ID_THUMB_2,
     .width = 56,
     .height = 56,
     .state = (uint32_t)offsetof(df_name_face_dialog_block, thumb_pics[2])},
	{.kind = UI_PICTURE,
     .id = DF_NF_ID_THUMB_3,
     .width = 56,
     .height = 56,
     .state = (uint32_t)offsetof(df_name_face_dialog_block, thumb_pics[3])},
	{.kind = UI_PICTURE,
     .id = DF_NF_ID_THUMB_4,
     .width = 56,
     .height = 56,
     .state = (uint32_t)offsetof(df_name_face_dialog_block, thumb_pics[4])},
	{.kind = UI_PICTURE,
     .id = DF_NF_ID_THUMB_5,
     .width = 56,
     .height = 56,
     .state = (uint32_t)offsetof(df_name_face_dialog_block, thumb_pics[5])},
	{.kind = UI_PICTURE,
     .id = DF_NF_ID_THUMB_6,
     .width = 56,
     .height = 56,
     .state = (uint32_t)offsetof(df_name_face_dialog_block, thumb_pics[6])},
	{.kind = UI_LABEL,
     .id = DF_NF_ID_THUMB_MORE,
     .state = offsetof(df_name_face_dialog_block, thumb_more),
     .buffer = offsetof(df_name_face_dialog_block, thumb_more_buf),
     .capacity = sizeof(((df_name_face_dialog_block*)0)->thumb_more_buf)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_name_face_dialog_block, sep)},
	{.kind = UI_EDIT,
     .id = DF_NF_ID_EDIT,
     .flags = UI_FOCUSABLE,
     .state = offsetof(df_name_face_dialog_block, search_edit),
     .buffer = offsetof(df_name_face_dialog_block, search_buf),
     .capacity = sizeof(((df_name_face_dialog_block*)0)->search_buf),
     .extra = offsetof(df_name_face_dialog_block, search_undo),
     .extra_capacity = sizeof(((df_name_face_dialog_block*)0)->search_undo)},
	{.kind = UI_LIST,
     .id = DF_NF_ID_LIST,
     .height = 240,
     .grow = 1,
     .flags = UI_FOCUSABLE | UI_BORDER,
     .state = offsetof(df_name_face_dialog_block, list)},
	{.kind = UI_CHECK,
     .id = DF_NF_ID_NEXT_CHECK,
     .label = DF_T_FACES_NAME_NEXT,
     .flags = UI_FOCUSABLE,
     .state = offsetof(df_name_face_dialog_block, next_check)},
	{.kind = UI_ROW, .children = 3, .gap = 8, .align = UI_JUSTIFY_END},
	{.kind = UI_SPACER, .grow = 1},
	{.kind = UI_BUTTON,
     .id = DF_NF_ID_OK,
     .flags = UI_FOCUSABLE | UI_PRIMARY,
     .state = offsetof(df_name_face_dialog_block, ok_btn),
     .buffer = offsetof(df_name_face_dialog_block, ok_buf),
     .capacity = sizeof(((df_name_face_dialog_block*)0)->ok_buf)},
	{.kind = UI_BUTTON,
     .id = DF_NF_ID_CANCEL,
     .label = DF_T_BUTTON_CANCEL,
     .flags = UI_FOCUSABLE | UI_CANCEL,
     .state = offsetof(df_name_face_dialog_block, cancel_btn)},
	{.kind = UI_ROW, .children = 2, .dock = UI_TOP, .gap = 10, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .id = DF_NF_ID_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_name_face_dialog_block, title_label),
     .buffer = offsetof(df_name_face_dialog_block, title_buf),
     .capacity = sizeof(((df_name_face_dialog_block*)0)->title_buf),
     .flags = UI_WRAP},
	DF_DIALOG_CLOSE(df_name_face_dialog_block, close_btn, DF_NF_ID_CLOSE, UI_NO_FOCUS),
};

static bool nf_left_out(dd_string name)
{
	const dd_string* items = (const dd_string*)state.nf_leave_out.p;
	for (size_t i = 0; i < state.nf_leave_out.count; ++i)
	{
		if (df_text_ieq(items[i], name))
		{
			return true;
		}
	}
	return false;
}

static size_t nf_rank(dd_string name)
{
	for (size_t i = 0; i < state.nf_likely_count; ++i)
	{
		if (df_text_ieq(state.nf_likely[i], name))
		{
			return i;
		}
	}
	if (state.nf_offer.len > 0 && df_text_ieq(state.nf_offer, name))
	{
		return state.nf_likely_count;
	}
	for (size_t i = 0; i < state.names_given_count; ++i)
	{
		if (df_text_ieq(state.names_given[i], name))
		{
			return state.nf_likely_count + 1 + i;
		}
	}
	return state.nf_likely_count + 1 + state.names_given_count;
}

typedef struct df_ranked_candidate
{
	dd_string text;
	int32_t occurrences;
	size_t rank;
	size_t orig_index;
} df_ranked_candidate;

static int32_t cmp_ranked_candidate(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_ranked_candidate* ca = (const df_ranked_candidate*)a;
	const df_ranked_candidate* cb = (const df_ranked_candidate*)b;
	if (ca->rank < cb->rank)
	{
		return -1;
	}
	if (ca->rank > cb->rank)
	{
		return 1;
	}
	if (ca->orig_index < cb->orig_index)
	{
		return -1;
	}
	if (ca->orig_index > cb->orig_index)
	{
		return 1;
	}
	return 0;
}

static void nf_portraits_done(void* ctx, const df_image* const* tiles, size_t count)
{
	const uint64_t gen = (uint64_t)(uintptr_t)ctx;
	if (!state.nf_open || state.nf_search_gen != gen)
	{
		return;
	}
	for (size_t i = 0; i < count && i < state.nf_row_count; ++i)
	{
		if (tiles[i] != NULL && state.nf_rows[i].portrait == NULL)
		{
			state.nf_rows[i].portrait = df_image_retain(tiles[i]);
			if (state.nf_view_state != NULL && state.nf_view_state->textures != NULL)
			{
				(void)draw_textures_put(state.nf_view_state->textures, df_image_view(tiles[i]),
				                        &state.nf_rows[i].texture);
			}
		}
	}
	ui_changed(&state.nf_block.view, DF_NF_ID_LIST, 0);
}

static void nf_title_tiles_done(void* ctx, const df_image* const* tiles, size_t count)
{
	const uint64_t gen = (uint64_t)(uintptr_t)ctx;
	if (!state.nf_open || state.nf_view_gen != gen)
	{
		return;
	}
	for (size_t i = 0; i < count && i < DF_NAME_FACE_MAX_THUMBS; ++i)
	{
		if (tiles[i] == NULL)
		{
			continue;
		}
		df_image_release(state.nf_title_images[i]);
		state.nf_title_images[i] = df_image_retain(tiles[i]);
		if (state.nf_view_state != NULL && state.nf_view_state->textures != NULL)
		{
			if (state.nf_title_textures[i].generation != 0)
			{
				draw_textures_remove(state.nf_view_state->textures, state.nf_title_textures[i]);
				state.nf_title_textures[i] = (draw_texture_ref){0};
			}
			/* A tile is cut upright (df_faces_cut_tile), so it goes in as it is. */
			if (draw_textures_put(state.nf_view_state->textures, df_image_view(tiles[i]),
			                      &state.nf_title_textures[i]) == DD_OK)
			{
				const uint32_t id = (uint32_t)(DF_NF_ID_THUMB_0 + i);
				state.nf_block.thumb_pics[i].texture = state.nf_title_textures[i];
				state.nf_block.thumb_pics[i].size = (ld_size){tiles[i]->pixels.width, tiles[i]->pixels.height};
				ui_show(&state.nf_block.view, id, true);
				ui_update(&state.nf_block.view, id);
			}
		}
	}
}

static void nf_clear_rows(void)
{
	for (size_t i = 0; i < state.nf_row_count; ++i)
	{
		if (state.nf_rows[i].texture.generation != 0 && state.nf_view_state != NULL &&
		    state.nf_view_state->textures != NULL)
		{
			draw_textures_remove(state.nf_view_state->textures, state.nf_rows[i].texture);
			state.nf_rows[i].texture = (draw_texture_ref){0};
		}
		df_image_release(state.nf_rows[i].portrait);
		state.nf_rows[i].portrait = NULL;
	}
	state.nf_row_count = 0;
}

static void nf_update_rows(dd_string query)
{
	state.nf_search_gen++;
	nf_clear_rows();
	state.nf_has_selected_name = false;
	state.nf_selected_name[0] = '\0';

	const dd_string typed = txt_str_trim(query);
	if (state.nf_view_state == NULL)
	{
		return;
	}
	df_face_search* fs = state.nf_view_state->item_index->faces;
	const df_roster* roster = df_face_book_people(&fs->book);

	df_array candidates;
	df_array_init(&candidates, sizeof(df_auto_complete_word));
	(void)df_index_state_auto_complete_people(state.nf_view_state->item_index, typed, 500, &candidates);

	bool someone = (typed.len > 0 && df_roster_named(roster, typed) != NULL);
	const df_auto_complete_word* cands = (const df_auto_complete_word*)candidates.p;

	df_array ranked;
	df_array_init(&ranked, sizeof(df_ranked_candidate));
	for (size_t i = 0; i < candidates.count; ++i)
	{
		const dd_string cand_text = df_cs(cands[i].text);
		if (typed.len > 0 && df_text_ieq(cand_text, typed))
		{
			someone = true;
		}
		if (nf_left_out(cand_text))
		{
			continue;
		}
		df_ranked_candidate* rc = (df_ranked_candidate*)df_array_push(&ranked);
		if (rc != NULL)
		{
			rc->text = df_intern(cand_text);
			rc->occurrences = cands[i].occurrences;
			rc->rank = nf_rank(rc->text);
			rc->orig_index = i;
		}
	}
	df_array_free(&candidates);
	(void)df_array_sort(&ranked, cmp_ranked_candidate, NULL);

	const df_ranked_candidate* rcs = (const df_ranked_candidate*)ranked.p;
	for (size_t i = 0; i < ranked.count && state.nf_row_count < DF_PICKER_MAX_ROWS; ++i)
	{
		df_picker_row* row = &state.nf_rows[state.nf_row_count++];
		memset(row, 0, sizeof(*row));
		row->key = (uint64_t)state.nf_row_count;
		(void)df_text_copy(dd_slice_of(row->edit_text, sizeof row->edit_text), rcs[i].text);
		(void)df_text_copy(dd_slice_of(row->label, sizeof row->label), rcs[i].text);
		row->person_name = rcs[i].text;
		row->icon = DF_ICON_PERSON;
		if (rcs[i].occurrences > 0)
		{
			snprintf(row->count_text, sizeof row->count_text, "%d", rcs[i].occurrences);
		}
	}
	df_array_free(&ranked);

	/* docs/faces.md#96-a-folders-faces: before anything is typed, the folder offer follows the likely people. */
	if (typed.len == 0 && state.nf_offer.len > 0 && !nf_left_out(state.nf_offer))
	{
		bool already = false;
		for (size_t i = 0; i < state.nf_row_count; ++i)
		{
			if (df_text_ieq(df_cs(state.nf_rows[i].edit_text), state.nf_offer))
			{
				already = true;
				break;
			}
		}
		if (!already)
		{
			const bool known = df_roster_named(roster, state.nf_offer) != NULL;
			df_picker_row offer_row;
			memset(&offer_row, 0, sizeof offer_row);
			(void)df_text_copy(dd_slice_of(offer_row.edit_text, sizeof offer_row.edit_text), state.nf_offer);
			if (known)
			{
				offer_row.person_name = state.nf_offer;
				offer_row.icon = DF_ICON_PERSON;
				(void)df_text_copy(dd_slice_of(offer_row.label, sizeof offer_row.label), state.nf_offer);
			}
			else
			{
				offer_row.icon = DF_ICON_ADD;
				(void)df_format1(df_tt(DF_T_FACES_NEW_PERSON_FMT), state.nf_offer,
				                 dd_slice_of(offer_row.label, sizeof offer_row.label));
			}

			size_t after = 0;
			while (after < state.nf_row_count && nf_rank(df_cs(state.nf_rows[after].edit_text)) < state.nf_likely_count)
			{
				after++;
			}
			if (state.nf_row_count < DF_PICKER_MAX_ROWS)
			{
				for (size_t j = state.nf_row_count; j > after; --j)
				{
					state.nf_rows[j] = state.nf_rows[j - 1];
				}
				state.nf_rows[after] = offer_row;
				state.nf_row_count++;
			}
			else if (after < DF_PICKER_MAX_ROWS)
			{
				for (size_t j = DF_PICKER_MAX_ROWS - 1; j > after; --j)
				{
					state.nf_rows[j] = state.nf_rows[j - 1];
				}
				state.nf_rows[after] = offer_row;
			}
		}
	}

	/* A name nobody is called yet: last. */
	if (typed.len > 0 && !someone)
	{
		df_picker_row new_row;
		memset(&new_row, 0, sizeof new_row);
		(void)df_text_copy(dd_slice_of(new_row.edit_text, sizeof new_row.edit_text), typed);
		(void)df_format1(df_tt(DF_T_FACES_NEW_PERSON_FMT), typed, dd_slice_of(new_row.label, sizeof new_row.label));
		new_row.icon = DF_ICON_ADD;
		if (state.nf_row_count == DF_PICKER_MAX_ROWS)
		{
			state.nf_rows[DF_PICKER_MAX_ROWS - 1] = new_row;
		}
		else
		{
			state.nf_rows[state.nf_row_count++] = new_row;
		}
	}

	for (size_t i = 0; i < state.nf_row_count; ++i)
	{
		state.nf_rows[i].key = (uint64_t)(i + 1);
	}

	const bool is_typed = typed.len > 0;
	const bool likely_first = state.nf_row_count > 0 && state.nf_likely_count > 0 &&
	                          df_text_ieq(df_cs(state.nf_rows[0].edit_text), state.nf_likely[0]);
	const bool auto_select = state.nf_row_count > 0 && (is_typed || (state.nf_preselect && likely_first));
	if (auto_select)
	{
		state.nf_rows[0].ui_state = UI_ITEM_SELECTED | UI_ITEM_FOCUSED;
		state.nf_has_selected_name = true;
		(void)df_text_copy(dd_slice_of(state.nf_selected_name, sizeof state.nf_selected_name),
		                   df_cs(state.nf_rows[0].edit_text));
	}

	df_roster_release(roster);

	const ui_binding binding = {
		.fields = df_picker_fields,
		.field_count = (uint32_t)(sizeof df_picker_fields / sizeof df_picker_fields[0]),
		.records = state.nf_rows,
		.count = (uint32_t)state.nf_row_count,
		.stride = sizeof state.nf_rows[0],
		.generation = (uint32_t)state.nf_search_gen,
	};
	const dd_status bind_st = ui_bind(&state.nf_block.view, DF_NF_ID_LIST, binding);
	if (bind_st != DD_OK)
	{
		df_log(df_cs("name face binding"), dd_status_name(bind_st));
	}

	if (state.nf_overview != NULL && state.nf_overview->store != NULL && state.nf_row_count > 0)
	{
		df_face_spot spots[DF_PICKER_MAX_ROWS];
		size_t spot_count = 0;
		for (size_t i = 0; i < state.nf_row_count; ++i)
		{
			spots[i] = (df_face_spot){0};
			if (state.nf_rows[i].person_name.len == 0)
			{
				continue;
			}
			const df_face_person* person = find_overview_person(state.nf_overview, state.nf_rows[i].person_name);
			if (person != NULL && person->samples.count > 0)
			{
				const uint32_t sample = *(const uint32_t*)df_array_at(&person->samples, 0);
				spots[i] = spot_of(state.nf_overview->store, sample);
				spot_count = i + 1;
			}
		}
		if (spot_count > 0)
		{
			cut_face_tiles(state.nf_view_state, spots, spot_count, DF_PORTRAIT_EDGE, nf_portraits_done,
			               (void*)(uintptr_t)state.nf_search_gen);
		}
	}
}

static void nf_accept(void)
{
	dd_string name = state.nf_has_selected_name ? df_cs(state.nf_selected_name)
	                                            : txt_str_trim(df_cs(state.nf_block.search_buf));
	name = txt_str_trim(name);
	if (name.len == 0)
	{
		return;
	}
	remember_name_given(name);
	const bool next = state.nf_offer_next && (state.nf_block.next_check.value == UI_CHECK_ON);
	if (state.nf_offer_next)
	{
		df_setting()->faces.next_after_naming = next;
	}
	df_name_answer_fn* done = state.nf_done;
	void* ctx = state.nf_done_ctx;
	char accepted[DF_NAME_CAP];
	(void)df_text_copy(dd_slice_of(accepted, sizeof accepted), name);
	state.nf_done = NULL;
	state.nf_done_ctx = NULL;
	ui_view_close(&state.nf_block.view);
	if (done != NULL)
	{
		done(ctx, true, df_cs(accepted), next);
	}
}

static void nf_cancel(void)
{
	df_name_answer_fn* done = state.nf_done;
	void* ctx = state.nf_done_ctx;
	state.nf_done = NULL;
	state.nf_done_ctx = NULL;
	ui_view_close(&state.nf_block.view);
	if (done != NULL)
	{
		done(ctx, false, (dd_string){NULL, 0}, false);
	}
}

static uint32_t nf_dialog_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	switch (e->type)
	{
	case UI_EV_CHANGE:
		if (e->id == DF_NF_ID_EDIT)
		{
			nf_update_rows(df_cs(state.nf_block.search_buf));
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_COMMIT:
		/* Not the edit's commit as the keyboard leaves it (via none): only Enter names the face. */
		if ((e->id == DF_NF_ID_EDIT && e->via != UI_VIA_NONE) || e->id == DF_NF_ID_LIST)
		{
			nf_accept();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_SELECT:
		if (e->id == DF_NF_ID_LIST && e->item >= 1 && e->item <= state.nf_row_count)
		{
			const df_picker_row* row = &state.nf_rows[e->item - 1];
			state.nf_has_selected_name = true;
			(void)df_text_copy(dd_slice_of(state.nf_selected_name, sizeof state.nf_selected_name),
			                   df_cs(row->edit_text));
			(void)ui_set_text(view, DF_NF_ID_EDIT, df_cs(row->edit_text));
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_OPEN:
		if (e->id == DF_NF_ID_LIST)
		{
			nf_accept();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_PRESS:
		if (e->id == DF_NF_ID_OK)
		{
			nf_accept();
			return UI_DONE;
		}
		if (e->id == DF_NF_ID_CANCEL || e->id == DF_NF_ID_CLOSE)
		{
			nf_cancel();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_CANCEL: nf_cancel(); return UI_DONE;

	case UI_Q_PICTURE:
		if (e->id == DF_NF_ID_LIST && e->item >= 1 && e->item <= state.nf_row_count)
		{
			const df_picker_row* row = &state.nf_rows[e->item - 1];
			if (row->portrait != NULL && row->texture.generation != 0)
			{
				ui_reply_picture(reply, row->texture,
				                 (ld_size){row->portrait->pixels.width, row->portrait->pixels.height});
				return UI_ANSWERED;
			}
		}
		return UI_DEFAULT;

	case UI_EV_CLOSED:
		df_dialog_untrack(view);
		nf_clear_rows();
		for (size_t i = 0; i < DF_NAME_FACE_MAX_THUMBS; ++i)
		{
			if (state.nf_title_textures[i].generation != 0 && state.nf_view_state != NULL &&
			    state.nf_view_state->textures != NULL)
			{
				draw_textures_remove(state.nf_view_state->textures, state.nf_title_textures[i]);
				state.nf_title_textures[i] = (draw_texture_ref){0};
			}
			df_image_release(state.nf_title_images[i]);
			state.nf_title_images[i] = NULL;
		}
		df_overview_release(state.nf_overview);
		state.nf_overview = NULL;
		df_array_free(&state.nf_leave_out);
		state.nf_open = false;
		if (state.nf_done != NULL)
		{
			df_name_answer_fn* done = state.nf_done;
			void* ctx = state.nf_done_ctx;
			state.nf_done = NULL;
			state.nf_done_ctx = NULL;
			done(ctx, false, (dd_string){NULL, 0}, false);
		}
		return UI_DONE;

	default: return UI_DEFAULT;
	}
}

typedef struct df_face_naming_spec
{
	dd_string title;
	dd_string details;
	const df_face_spot* spots;
	size_t spot_count;
	size_t total_count;
	const dd_string* likely;
	size_t likely_count;
	dd_string offer;
	const dd_string* leave_out;
	size_t leave_out_count;
	bool preselect;
	bool offer_next;
} df_face_naming_spec;

static void ask_face_name(df_view_state* s, const df_face_naming_spec* spec, df_name_answer_fn* done, void* ctx)
{
	ui_window* w = df_frame_window();
	if (w == NULL)
	{
		if (done != NULL)
		{
			done(ctx, false, (dd_string){NULL, 0}, false);
		}
		return;
	}
	if (state.nf_open)
	{
		nf_cancel();
	}

	memset(&state.nf_block, 0, sizeof state.nf_block);
	state.nf_block.view.def = df_name_face_def;
	state.nf_block.view.count = (uint32_t)(sizeof df_name_face_def / sizeof df_name_face_def[0]);
	state.nf_block.view.size = (uint32_t)sizeof state.nf_block;
	state.nf_block.view.name = df_cs("name_face");

	(void)df_text_copy(dd_slice_of(state.nf_block.title_buf, sizeof state.nf_block.title_buf), spec->title);
	(void)df_text_copy(dd_slice_of(state.nf_block.details_buf, sizeof state.nf_block.details_buf), spec->details);
	(void)df_text_copy(dd_slice_of(state.nf_block.ok_buf, sizeof state.nf_block.ok_buf), spec->title);

	/* What starts hidden is hidden in the block, never the def: the show keeps a block's UI_HIDDEN but always applies
	   a def's, which nothing could then undo. Each picture shows as its tile arrives. */
	for (size_t i = 0; i < DF_NAME_FACE_MAX_THUMBS; ++i)
	{
		state.nf_block.thumb_pics[i].control.flags |= UI_HIDDEN;
	}
	if (spec->total_count > DF_NAME_FACE_MAX_THUMBS)
	{
		snprintf(state.nf_block.thumb_more_buf, sizeof state.nf_block.thumb_more_buf, "+%zu",
		         spec->total_count - DF_NAME_FACE_MAX_THUMBS);
	}
	else
	{
		state.nf_block.thumb_more.control.flags |= UI_HIDDEN;
		if (spec->spot_count == 0)
		{
			state.nf_block.thumbs_row.control.flags |= UI_HIDDEN;
		}
	}

	if (spec->offer_next)
	{
		state.nf_block.next_check.value = df_setting()->faces.next_after_naming ? UI_CHECK_ON : UI_CHECK_OFF;
	}
	else
	{
		state.nf_block.next_check.control.flags |= UI_HIDDEN;
	}

	state.nf_open = true;
	state.nf_view_state = s;
	state.nf_overview = df_face_search_current_overview(s->item_index->faces);
	state.nf_total_count = spec->total_count;
	state.nf_likely_count = spec->likely_count > 8 ? 8 : spec->likely_count;
	for (size_t i = 0; i < state.nf_likely_count; ++i)
	{
		state.nf_likely[i] = df_intern(spec->likely[i]);
	}
	state.nf_offer = df_intern(spec->offer);
	df_array_init(&state.nf_leave_out, sizeof(dd_string));
	for (size_t i = 0; i < spec->leave_out_count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&state.nf_leave_out);
		if (slot != NULL)
		{
			*slot = df_intern(spec->leave_out[i]);
		}
	}
	state.nf_preselect = spec->preselect;
	state.nf_offer_next = spec->offer_next;
	state.nf_view_gen++;
	state.nf_done = done;
	state.nf_done_ctx = ctx;

	const ui_dialog_desc desc = {
		.title = spec->title,
		.size = {460.0f, 480.0f},
		.flags = UI_DIALOG_MODAL | UI_DIALOG_DRAWN_CAPTION,
	};
	if (ui_dialog_show(w, &state.nf_block.view, nf_dialog_fn, NULL, &desc) != DD_OK)
	{
		state.nf_open = false;
		df_overview_release(state.nf_overview);
		state.nf_overview = NULL;
		df_array_free(&state.nf_leave_out);
		if (done != NULL)
		{
			state.nf_done = NULL;
			done(ctx, false, (dd_string){NULL, 0}, false);
		}
		return;
	}

	df_dialog_track(&state.nf_block.view, false);
	nf_update_rows((dd_string){NULL, 0});
	ui_update_view(&state.nf_block.view);
	(void)ui_focus(&state.nf_block.view, DF_NF_ID_EDIT);

	if (spec->spot_count > 0)
	{
		cut_face_tiles(s, spec->spots, spec->spot_count, DF_TITLE_TILE_EDGE, nf_title_tiles_done,
		               (void*)(uintptr_t)state.nf_view_gen);
	}
}

/* ---- Generic name prompt dialog ------------------------------------------------------------------------------ */

typedef void df_ask_name_fn(void* ctx, bool ok, dd_string name);

typedef struct df_ask_name_ctx
{
	char name[DF_NAME_CAP];
	df_ask_name_fn* done;
	void* user_ctx;
} df_ask_name_ctx;

static const ui_form_field df_ask_name_fields[] = {
	{.label = DF_T_FACE_NAME_LABEL,
     .type = UI_TYPE_CHARS,
     .at = offsetof(df_ask_name_ctx, name),
     .size = sizeof(((df_ask_name_ctx*)0)->name)},
};

static void on_ask_name_dialog(void* raw_ctx, uint32_t button)
{
	df_ask_name_ctx* c = (df_ask_name_ctx*)raw_ctx;
	df_ask_name_fn* done = c->done;
	void* user_ctx = c->user_ctx;
	char out_name[DF_NAME_CAP];
	(void)df_text_copy(dd_slice_of(out_name, sizeof out_name), txt_str_trim(df_cs(c->name)));
	dd_free(df_alloc(), c, sizeof(*c));
	if (done != NULL)
	{
		done(user_ctx, button == DF_DIALOG_OK, df_cs(out_name));
	}
}

static void ask_for_name(dd_string title, dd_string info, dd_string initial, dd_string accept, df_ask_name_fn* done,
                         void* user_ctx)
{
	df_ask_name_ctx* c = (df_ask_name_ctx*)dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		if (done != NULL)
		{
			done(user_ctx, false, (dd_string){NULL, 0});
		}
		return;
	}
	memset(c, 0, sizeof(*c));
	(void)df_text_copy(dd_slice_of(c->name, sizeof c->name), initial);
	c->done = done;
	c->user_ctx = user_ctx;

	const df_dialog_spec spec = {
		.title = title,
		.icon = DF_ICON_PERSON,
		.text = info,
		.form_fields = df_ask_name_fields,
		.form_field_count = 1,
		.form_struct = c,
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0, 0},
		.button_text = {accept, {NULL, 0}, {NULL, 0}, {NULL, 0}},
		.default_button = DF_DIALOG_OK,
	};
	if (df_dialog_show(&spec, on_ask_name_dialog, c) != DD_OK)
	{
		dd_free(df_alloc(), c, sizeof(*c));
		if (done != NULL)
		{
			done(user_ctx, false, (dd_string){NULL, 0});
		}
	}
}

/* ---- Placements & Undo --------------------------------------------------------------------------------------- */

static bool can_place_shown(const df_faces_shown* s)
{
	return s->has_face || df_faces_shown_has_area(s);
}

static bool has_before_face(const df_array* arr, uint32_t face)
{
	const df_face_moved* items = (const df_face_moved*)arr->p;
	for (size_t i = 0; i < arr->count; ++i)
	{
		if (items[i].face == face)
		{
			return true;
		}
	}
	return false;
}

static void free_placement_edit(void)
{
	if (state.has_placement_edit)
	{
		df_book_edit_free(&state.placement_edit);
		state.has_placement_edit = false;
	}
}

void df_view_faces_apply_placement(df_view_state* s, dd_view_i32 cells, df_face_action action, dd_string name)
{
	df_view_faces_hold_rows();

	size_t cell_count = 0;
	const df_face_cell* all_cells = df_view_faces_cells(&cell_count);
	const df_faces_view_model* model = df_view_faces_model();
	df_face_book* book = &s->item_index->faces->book;

	df_placement_batch batch;
	memset(&batch, 0, sizeof batch);
	batch.name = txt_str_trim(name);
	df_array_init(&batch.faces, sizeof(df_face_ref));

	df_array before;
	df_array_init(&before, sizeof(df_face_moved));
	if (df_array_reserve(&before, cells.len) != DD_OK || df_array_reserve(&batch.faces, cells.len) != DD_OK)
	{
		df_array_free(&batch.faces);
		df_array_free(&before);
		df_view_faces_release_rows(s);
		return;
	}
	bool placed_unscanned = false;

	for (size_t idx = 0; idx < cells.len; ++idx)
	{
		const int32_t i = cells.p[idx];
		if (i < 0 || (size_t)i >= cell_count)
		{
			continue;
		}
		const df_face_cell* c = &all_cells[i];
		if (!can_place_shown(&c->shown) || (action == DF_FACE_ACTION_HIDE && c->hidden) ||
		    (action == DF_FACE_ACTION_UNHIDE && !c->hidden) || (action == DF_FACE_ACTION_NOT_A_FACE && c->not_a_face))
		{
			continue;
		}
		if (c->shown.has_face)
		{
			if (!has_before_face(&before, c->shown.face))
			{
				df_face_moved* bm = (df_face_moved*)df_array_push(&before);
				if (bm != NULL)
				{
					*bm = df_view_faces_placement_of(c->shown.face);
					bm->face = c->shown.face;
				}
				df_face_ref* r = (df_face_ref*)df_array_push(&batch.faces);
				if (r != NULL)
				{
					*r = df_view_faces_ref_of(&c->shown);
				}
			}
		}
		else
		{
			const df_face_ref ref = df_view_faces_ref_of(&c->shown);
			bool already = false;
			const df_face_ref* existing = (const df_face_ref*)batch.faces.p;
			for (size_t k = 0; k < batch.faces.count; ++k)
			{
				if (df_text_ieq(existing[k].path, ref.path) && existing[k].box.x == ref.box.x &&
				    existing[k].box.y == ref.box.y && existing[k].box.width == ref.box.width &&
				    existing[k].box.height == ref.box.height)
				{
					already = true;
					break;
				}
			}
			if (!already)
			{
				df_face_ref* r = (df_face_ref*)df_array_push(&batch.faces);
				if (r != NULL)
				{
					*r = ref;
					placed_unscanned = true;
				}
			}
		}
	}

	if (batch.faces.count == 0)
	{
		df_array_free(&batch.faces);
		df_array_free(&before);
		df_view_faces_release_rows(s);
		return;
	}

	df_placed_faces placed;
	df_placed_faces_init(&placed);
	const df_placement_batch_view bv = {&batch, 1};
	if (!df_face_book_place(book, bv, action, df_view_faces_book_generation(), &placed))
	{
		df_placed_faces_free(&placed);
		df_array_free(&batch.faces);
		df_array_free(&before);
		df_view_faces_release_rows(s);
		return;
	}

	df_array_free(&state.before_placement);
	state.before_placement = before;
	state.placement_refreshes_model = placed_unscanned;

	const uint32_t assigned = (action == DF_FACE_ACTION_ASSIGN && placed.people.count > 0)
	                              ? *(const uint32_t*)df_array_at(&placed.people, 0)
	                              : 0u;
	const bool hides = (action == DF_FACE_ACTION_HIDE || action == DF_FACE_ACTION_NOT_A_FACE);
	char key_buf[64];
	dd_string key;
	if (assigned != 0)
	{
		snprintf(key_buf, sizeof key_buf, "p:%u", assigned);
		key = df_intern(df_cs(key_buf));
	}
	else if (hides)
	{
		key = df_intern(df_cs("hidden"));
	}
	else
	{
		key = df_intern(df_cs("unknown"));
	}

	const df_face_moved* bm_list = (const df_face_moved*)state.before_placement.p;
	for (size_t i = 0; i < state.before_placement.count; ++i)
	{
		const df_face_moved* was = &bm_list[i];
		df_face_moved now;
		memset(&now, 0, sizeof now);
		now.face = was->face;
		now.generation = placed.edit.generation;
		now.row_key = key;
		now.not_a_face = (action == DF_FACE_ACTION_NOT_A_FACE);
		if (assigned != 0)
		{
			now.kind = DF_MEMBER_CONFIRMED;
			now.score = (dd_string_eq(was->offer_key, key) || dd_string_eq(was->row_key, key)) ? was->score
			                                                                                   : DF_NOT_COMPARED;
		}
		if (action == DF_FACE_ACTION_UNHIDE && model != NULL && model->store != NULL)
		{
			const df_face_entry* e = df_face_store_entry(model->store, was->face);
			const dd_string path = df_interned_text(df_face_store_run_of_face(model->store, was->face)->path);
			df_array marks;
			df_array_init(&marks, sizeof(df_face_mark));
			(void)df_face_book_marks(book, path, &marks);
			df_face_mark exact;
			df_face_mark_init(&exact);
			bool has_exact = false;
			if (e->has_hash)
			{
				const df_face_signature sig = df_face_store_signature(model->store, was->face);
				has_exact = df_face_book_signature_mark(book, &sig, &exact);
			}
			const df_face_mark* m = has_exact ? &exact
			                                  : df_faces_find_mark((df_face_mark_view){(const df_face_mark*)marks.p,
			                                                                           marks.count},
			                                                       df_face_entry_bounds(e), e->position);
			if (m != NULL && m->person != 0)
			{
				now.kind = DF_MEMBER_CONFIRMED;
				snprintf(key_buf, sizeof key_buf, "p:%u", m->person);
				now.row_key = df_intern(df_cs(key_buf));
			}
			df_face_mark_free(&exact);
			for (size_t mi = 0; mi < marks.count; ++mi)
			{
				df_face_mark_free((df_face_mark*)df_array_at(&marks, mi));
			}
			df_array_free(&marks);
		}
		df_view_faces_record_moved(&now);
	}

	const df_kept_person* assigned_person = assigned != 0 ? df_roster_person(placed.edit.after, assigned) : NULL;
	const dd_string destination = assigned_person != NULL ? assigned_person->name
	                              : hides                 ? df_tt(DF_T_FACES_HIDDEN_SECTION)
	                                                      : df_tt(DF_T_UNKNOWN);

	char n_buf[128];
	const dd_string n = count_faces(batch.faces.count, dd_slice_of(n_buf, sizeof n_buf));
	const df_face_ref* first_ref = (const df_face_ref*)df_array_at(&batch.faces, 0);
	const dd_string affected = batch.faces.count == 1 ? sys_path_file_name(first_ref->path) : n;

	if (action == DF_FACE_ACTION_ASSIGN || action == DF_FACE_ACTION_REJECT)
	{
		char act_buf[DF_LINE_CAP];
		const df_text_id fmt_id = action == DF_FACE_ACTION_ASSIGN ? DF_T_FACES_CONFIRM_PERSON_FMT
		                                                          : DF_T_FACES_NOT_PERSON_FMT;
		const dd_string act_str = df_format1(df_tt(fmt_id), batch.name, dd_slice_of(act_buf, sizeof act_buf));
		snprintf(state.undo_detail, sizeof state.undo_detail, "%.*s: %.*s", (int)act_str.len, (const char*)act_str.p,
		         (int)affected.len, (const char*)affected.p);
	}
	else
	{
		const dd_string act_str = action == DF_FACE_ACTION_HIDE         ? df_tt(DF_T_COMMAND_FACE_HIDE)
		                          : action == DF_FACE_ACTION_NOT_A_FACE ? df_tt(DF_T_COMMAND_FACE_NOT_A_FACE)
		                                                                : df_tt(DF_T_COMMAND_FACE_SHOW_AGAIN);
		snprintf(state.undo_detail, sizeof state.undo_detail, "%.*s: %.*s", (int)act_str.len, (const char*)act_str.p,
		         (int)affected.len, (const char*)affected.p);
	}

	if (action == DF_FACE_ACTION_UNHIDE)
	{
		memset(&state.destination, 0, sizeof state.destination);
		const dd_string show_str = df_tt(DF_T_COMMAND_FACE_SHOW_AGAIN);
		snprintf(state.last_placement, sizeof state.last_placement, "%.*s: %.*s", (int)show_str.len,
		         (const char*)show_str.p, (int)n.len, (const char*)n.p);
	}
	else
	{
		(void)df_text_copy(dd_slice_of(state.destination.label, sizeof state.destination.label), destination);
		state.destination.key = key;
		state.destination.person = assigned;
		state.destination.generation = placed.edit.generation;

		char nf_buf[128];
		const dd_string what_count = action == DF_FACE_ACTION_NOT_A_FACE
		                                 ? df_format_plural(DF_P_FACES_NOT_FACES_FMT, (int64_t)batch.faces.count, 0,
		                                                    dd_slice_of(nf_buf, sizeof nf_buf))
		                                 : n;
		(void)df_format2(df_tt(DF_T_FACES_LAST_PLACEMENT_FMT), what_count, destination,
		                 dd_slice_of(state.last_placement, sizeof state.last_placement));
		if (action == DF_FACE_ACTION_REJECT)
		{
			char rej_buf[DF_LINE_CAP];
			const dd_string rej = df_format1(df_tt(DF_T_FACES_NOT_PERSON_FMT), batch.name,
			                                 dd_slice_of(rej_buf, sizeof rej_buf));
			(void)df_text_append(dd_slice_of(state.last_placement, sizeof state.last_placement), df_cs(" "));
			(void)df_text_append(dd_slice_of(state.last_placement, sizeof state.last_placement), rej);
		}
	}

	free_placement_edit();
	state.placement_edit = placed.edit;
	state.has_placement_edit = true;
	placed.edit.before = NULL;
	placed.edit.after = NULL;
	df_book_write_init(&placed.edit.reverse);
	df_placed_faces_free(&placed);
	df_array_free(&batch.faces);

	if (placed_unscanned)
	{
		df_view_faces_request_model(s);
	}
	df_view_faces_build_rows(s);
	df_view_faces_release_rows(s);
}

dd_string df_view_faces_placement_destination(const df_view_state* s, dd_slice_u8 out)
{
	if (state.destination.key.len == 0 || s == NULL || s->item_index == NULL || s->item_index->faces == NULL)
	{
		return (dd_string){NULL, 0};
	}
	const df_roster* roster = df_face_book_people(&s->item_index->faces->book);
	const bool valid = roster->loaded_at <= state.destination.generation &&
	                   (state.destination.person == 0 || df_roster_person(roster, state.destination.person) != NULL);
	df_roster_release(roster);
	if (!valid)
	{
		return (dd_string){NULL, 0};
	}
	return df_text_copy(out, df_cs(state.destination.label));
}

void df_view_faces_follow_placement(df_view_state* s)
{
	char dest_buf[DF_NAME_CAP];
	if (df_view_faces_placement_destination(s, dd_slice_of(dest_buf, sizeof dest_buf)).len == 0)
	{
		return;
	}
	df_view_faces_set_filter_text((dd_string){NULL, 0});
	df_view_faces_build_rows(s);
	const int32_t i = df_view_faces_find_row(state.destination.key);
	if (i < 0)
	{
		return;
	}
	size_t row_count = 0;
	const df_face_row* rows = df_view_faces_rows(&row_count);
	if ((size_t)i < row_count)
	{
		df_view_faces_clear_surname_collapsed(rows[i].surname);
	}
	df_view_faces_select_rows(s, (dd_view_i32){&i, 1});
	df_view_faces_ensure_row_visible(i);
}

bool df_view_faces_can_undo_placement(const df_view_state* s)
{
	if (!state.has_placement_edit || s == NULL || s->item_index == NULL || s->item_index->faces == NULL)
	{
		return false;
	}
	return df_face_book_can_undo(&s->item_index->faces->book, &state.placement_edit);
}

dd_string df_view_faces_undo_detail(void)
{
	return df_cs(state.undo_detail);
}

void df_view_faces_undo_placement(df_view_state* s)
{
	df_face_book* book = &s->item_index->faces->book;
	df_view_faces_hold_rows();
	if (state.has_placement_edit && df_face_book_undo(book, &state.placement_edit))
	{
		const bool need_model = state.placement_edit.reverse.people.count > 0 || state.placement_refreshes_model;
		state.placement_refreshes_model = false;
		if (need_model)
		{
			df_view_faces_request_model(s);
		}
		const uint64_t gen = df_face_book_generation(book);
		df_face_moved* bm = (df_face_moved*)state.before_placement.p;
		for (size_t i = 0; i < state.before_placement.count; ++i)
		{
			bm[i].generation = gen;
			df_view_faces_record_moved(&bm[i]);
		}
		state.last_placement[0] = '\0';
		memset(&state.destination, 0, sizeof state.destination);
	}
	free_placement_edit();
	df_array_clear(&state.before_placement);
	df_view_faces_build_rows(s);
	df_view_faces_release_rows(s);
}

void df_view_faces_move_cells_to_name(df_view_state* s, dd_view_i32 cells, dd_string name)
{
	if (txt_str_trim(name).len > 0)
	{
		df_view_faces_apply_placement(s, cells, DF_FACE_ACTION_ASSIGN, name);
	}
}

void df_view_faces_move_cells_to_row(df_view_state* s, dd_view_i32 cells, int32_t row)
{
	size_t row_count = 0;
	const df_face_row* rows = df_view_faces_rows(&row_count);
	if (row < 0 || (size_t)row >= row_count)
	{
		return;
	}
	if (df_face_row_is_named(&rows[row]))
	{
		df_view_faces_move_cells_to_name(s, cells, df_cs(rows[row].title));
	}
	else if (rows[row].what == DF_FACE_ROW_HIDDEN_FACES)
	{
		df_view_faces_apply_placement(s, cells, DF_FACE_ACTION_HIDE, (dd_string){NULL, 0});
	}
}

bool df_view_faces_can_drop_cell(const df_view_state* s, int32_t cell, int32_t row)
{
	(void)s;
	size_t cell_count = 0;
	const df_face_cell* cells = df_view_faces_cells(&cell_count);
	size_t row_count = 0;
	const df_face_row* rows = df_view_faces_rows(&row_count);
	if (cell < 0 || (size_t)cell >= cell_count || row < 0 || (size_t)row >= row_count ||
	    !can_place_shown(&cells[cell].shown))
	{
		return false;
	}
	if (rows[row].what == DF_FACE_ROW_HIDDEN_FACES)
	{
		return !cells[cell].hidden;
	}
	const dd_string review_person = df_view_faces_review_person();
	return df_face_row_is_named(&rows[row]) &&
	       (!df_text_ieq(review_person, df_cs(rows[row].title)) || cells[cell].member == DF_MEMBER_SUGGESTED);
}

bool df_view_faces_can_drop(const df_view_state* s, df_face_pane from, dd_view_i32 items, df_face_drop_target target)
{
	size_t row_count = 0;
	(void)df_view_faces_rows(&row_count);
	if (from != DF_FACE_PANE_FACES || !df_view_faces_book_editable(s) || target.row < 0 ||
	    (size_t)target.row >= row_count)
	{
		return false;
	}
	for (size_t i = 0; i < items.len; ++i)
	{
		if (df_view_faces_can_drop_cell(s, items.p[i], target.row))
		{
			return true;
		}
	}
	return false;
}

void df_view_faces_drop(df_view_state* s, df_face_pane from, dd_view_i32 items, df_face_drop_target target)
{
	if (!df_view_faces_can_drop(s, from, items, target))
	{
		return;
	}
	df_array eligible;
	df_array_init(&eligible, sizeof(int32_t));
	for (size_t i = 0; i < items.len; ++i)
	{
		if (df_view_faces_can_drop_cell(s, items.p[i], target.row))
		{
			int32_t* slot = (int32_t*)df_array_push(&eligible);
			if (slot != NULL)
			{
				*slot = items.p[i];
			}
		}
	}
	df_view_faces_move_cells_to_row(s, (dd_view_i32){(const int32_t*)eligible.p, eligible.count}, target.row);
	df_array_free(&eligible);
}

/* ---- Picture face actions (docs/faces.md#93-faces-on-a-picture) --------------------------------------------- */

typedef struct df_picture_face
{
	df_face_ref ref;
	dd_string name; /* interned */
	bool offered;
} df_picture_face;

static bool picture_face_eq(const df_picture_face* a, const df_picture_face* b)
{
	return df_text_ieq(a->ref.path, b->ref.path) && a->ref.box.x == b->ref.box.x && a->ref.box.y == b->ref.box.y &&
	       a->ref.box.width == b->ref.box.width && a->ref.box.height == b->ref.box.height &&
	       dd_string_eq(a->name, b->name) && a->offered == b->offered;
}

static bool find_picture_face(df_face_book* book, uint32_t face, df_picture_face* out)
{
	const df_face_store* store = df_faces_active_store();
	if (store == NULL || face >= df_face_store_face_count(store))
	{
		return false;
	}
	const df_face_entry* entry = df_face_store_entry(store, face);
	memset(out, 0, sizeof(*out));
	out->ref.path = df_interned_text(df_face_store_run_of_face(store, face)->path);
	out->ref.box = df_face_entry_bounds(entry);
	out->ref.position = entry->position;
	if (entry->has_hash)
	{
		out->ref.has_signature = true;
		out->ref.signature = df_face_store_signature(store, face);
	}

	const df_overview* overview = df_faces_active_overview();
	df_array shown;
	df_array_init(&shown, sizeof(df_face_on_picture));
	(void)df_faces_on_picture(store, overview, book, out->ref.path, &shown);
	df_overview_release(overview);
	df_face_store_release(store);

	bool matched = false;
	const df_face_on_picture* items = (const df_face_on_picture*)shown.p;
	for (size_t i = 0; i < shown.count; ++i)
	{
		if (items[i].face == face && items[i].box.x == out->ref.box.x && items[i].box.y == out->ref.box.y &&
		    items[i].box.width == out->ref.box.width && items[i].box.height == out->ref.box.height)
		{
			out->name = items[i].name;
			out->offered = items[i].offered;
			matched = true;
			break;
		}
	}
	df_array_free(&shown);
	return matched;
}

typedef struct df_name_picture_ctx
{
	df_view_state* view_state;
	uint32_t face;
	df_picture_face before;
	dd_string current;
	df_picture_named_fn* done;
	void* user_ctx;
} df_name_picture_ctx;

static void on_picture_face_named(void* raw_ctx, bool ok, dd_string name, bool next)
{
	df_name_picture_ctx* c = (df_name_picture_ctx*)raw_ctx;
	df_picture_named result = {false, false};
	if (ok && name.len > 0)
	{
		if (df_text_ieq(name, c->current))
		{
			result.next = next;
		}
		else
		{
			df_face_book* book = &c->view_state->item_index->faces->book;
			df_picture_face now;
			if (!find_picture_face(book, c->face, &now) || !picture_face_eq(&now, &c->before))
			{
				df_log(df_cs("name_picture_face"),
				       df_cs("Naming cancelled because the face changed while the dialog was open."));
			}
			else
			{
				df_placement_batch batch;
				memset(&batch, 0, sizeof batch);
				batch.name = name;
				df_array_init(&batch.faces, sizeof(df_face_ref));
				df_face_ref* r = (df_face_ref*)df_array_push(&batch.faces);
				if (r != NULL)
				{
					*r = c->before.ref;
				}
				df_placed_faces placed;
				df_placed_faces_init(&placed);
				result.named = df_face_book_place(book, (df_placement_batch_view){&batch, 1}, DF_FACE_ACTION_ASSIGN,
				                                  df_face_book_generation(book), &placed);
				result.next = next;
				df_placed_faces_free(&placed);
				df_array_free(&batch.faces);
			}
		}
	}
	df_picture_named_fn* done = c->done;
	void* user_ctx = c->user_ctx;
	dd_free(df_alloc(), c, sizeof(*c));
	if (done != NULL)
	{
		done(user_ctx, result);
	}
}

void df_name_picture_face(df_view_state* s, uint32_t face, df_picture_naming how, bool offer_next,
                          df_picture_named_fn* done, void* ctx)
{
	df_face_search* fs = s->item_index->faces;
	df_face_book* book = &fs->book;
	if (!df_face_search_can_change_book(fs))
	{
		if (done != NULL)
		{
			done(ctx, (df_picture_named){false, false});
		}
		return;
	}
	df_picture_face before;
	if (!find_picture_face(book, face, &before))
	{
		if (done != NULL)
		{
			done(ctx, (df_picture_named){false, false});
		}
		return;
	}

	const bool renaming = !before.offered && before.name.len > 0;
	const dd_string current = renaming ? before.name : (dd_string){NULL, 0};
	dd_string leave_out[1];
	size_t leave_out_count = 0;
	if (before.name.len > 0 && (renaming || how == DF_PICTURE_NAMING_SOMEONE_ELSE))
	{
		leave_out[leave_out_count++] = before.name;
	}

	dd_string likely_names[3];
	size_t likely_count = 0;
	const df_overview* o = df_faces_active_overview();
	const df_face_store* store = df_faces_active_store();
	if (o != NULL && o->store == store)
	{
		df_array likely;
		df_array_init(&likely, sizeof(df_likely_person));
		(void)df_faces_likely_people(o, (dd_view_u32){&face, 1}, (dd_view_string){leave_out, leave_out_count},
		                             df_faces_defaults(), &likely);
		const df_likely_person* lp = (const df_likely_person*)likely.p;
		for (size_t i = 0; i < likely.count && likely_count < 3; ++i)
		{
			likely_names[likely_count++] = lp[i].name;
		}
		df_array_free(&likely);
	}
	df_overview_release(o);

	df_face_spot spot = {before.ref.path, before.ref.box, false, 0};
	if (store != NULL && face < df_face_store_face_count(store))
	{
		spot = spot_of(store, face);
	}
	df_face_store_release(store);

	df_name_picture_ctx* c = (df_name_picture_ctx*)dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		if (done != NULL)
		{
			done(ctx, (df_picture_named){false, false});
		}
		return;
	}
	c->view_state = s;
	c->face = face;
	c->before = before;
	c->current = current;
	c->done = done;
	c->user_ctx = ctx;

	const dd_string fname = sys_path_file_name(before.ref.path);
	const dd_string hint = df_tt(DF_T_FACES_NAME_FACE_HINT);
	char details_buf[DF_MESSAGE_CAP];
	snprintf(details_buf, sizeof details_buf, "%.*s\n%.*s", (int)fname.len, (const char*)fname.p, (int)hint.len,
	         (const char*)hint.p);

	const df_face_naming_spec spec = {
		.title = df_tt(DF_T_FACES_NAME_FACE),
		.details = df_cs(details_buf),
		.spots = &spot,
		.spot_count = 1,
		.total_count = 1,
		.likely = likely_names,
		.likely_count = likely_count,
		.offer = {NULL, 0},
		.leave_out = leave_out,
		.leave_out_count = leave_out_count,
		.preselect = !renaming,
		.offer_next = offer_next,
	};
	ask_face_name(s, &spec, on_picture_face_named, c);
}

df_picture_face_target df_only_face_on_picture(df_view_state* s, dd_string path)
{
	df_face_search* fs = s->item_index->faces;
	if (!df_face_search_is_enabled(fs))
	{
		return (df_picture_face_target){false, 0, df_tt(DF_T_FACES_NAME_PICTURE_OFF)};
	}
	if (!df_face_search_can_change_book(fs))
	{
		return (df_picture_face_target){false, 0, df_tt(DF_T_FACES_READ_ONLY)};
	}
	const df_face_store* store = df_faces_active_store();
	if (store == NULL || path.len == 0)
	{
		df_face_store_release(store);
		return (df_picture_face_target){false, 0, df_tt(DF_T_FACES_NAME_PICTURE_NONE)};
	}
	const df_overview* overview = df_faces_active_overview();
	df_array shown;
	df_array_init(&shown, sizeof(df_face_on_picture));
	(void)df_faces_on_picture(store, overview, &fs->book, path, &shown);
	df_overview_release(overview);
	df_face_store_release(store);

	df_picture_face_target target = {false, 0, {NULL, 0}};
	if (shown.count == 0)
	{
		target.refusal = df_tt(DF_T_FACES_NAME_PICTURE_NONE);
	}
	else if (shown.count > 1)
	{
		target.refusal = df_tt(DF_T_FACES_NAME_PICTURE_SEVERAL);
	}
	else
	{
		const df_face_on_picture* first = (const df_face_on_picture*)df_array_at(&shown, 0);
		target.has_face = true;
		target.face = first->face;
	}
	df_array_free(&shown);
	return target;
}

void df_review_faces_in(df_view_state* s, dd_string folder)
{
	s->has_pending_faces_folder = true;
	s->pending_faces_folder = df_intern(folder);
	df_frame_invoke(DF_CMD_FACES);
	s->has_pending_faces_folder = false;
	s->pending_faces_folder = (dd_string){NULL, 0};
}

bool df_review_picture_face(df_view_state* s, uint32_t face, bool confirm)
{
	df_face_search* fs = s->item_index->faces;
	df_face_book* book = &fs->book;
	if (!df_face_search_can_change_book(fs))
	{
		return false;
	}
	df_picture_face shown;
	if (!find_picture_face(book, face, &shown) || !shown.offered || shown.name.len == 0)
	{
		return false;
	}
	df_placement_batch batch;
	memset(&batch, 0, sizeof batch);
	batch.name = shown.name;
	df_array_init(&batch.faces, sizeof(df_face_ref));
	df_face_ref* r = (df_face_ref*)df_array_push(&batch.faces);
	if (r != NULL)
	{
		*r = shown.ref;
	}
	df_placed_faces placed;
	df_placed_faces_init(&placed);
	const bool ok = df_face_book_place(book, (df_placement_batch_view){&batch, 1},
	                                   confirm ? DF_FACE_ACTION_ASSIGN : DF_FACE_ACTION_REJECT,
	                                   df_face_book_generation(book), &placed);
	df_placed_faces_free(&placed);
	df_array_free(&batch.faces);
	return ok;
}

/* ---- Command availability, labels & tooltips ----------------------------------------------------------------- */

bool df_view_faces_faces_targeted(void)
{
	if (df_view_faces_pane_now() != DF_FACE_PANE_FACES)
	{
		return false;
	}
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	const bool any = sel.count > 0;
	df_array_free(&sel);
	return any;
}

dd_string df_view_faces_rename_text(void)
{
	return df_tt(DF_T_COMMAND_FACE_RENAME_PERSON);
}

dd_string df_view_faces_confirm_text(void)
{
	return state.confirm_label[0] != '\0' ? df_cs(state.confirm_label) : df_tt(DF_T_BUTTON_CONFIRM);
}

dd_string df_view_faces_remove_text(void)
{
	return state.remove_label[0] != '\0' ? df_cs(state.remove_label) : df_tt(DF_T_FACES_REJECT);
}

dd_string df_view_faces_delete_text(void)
{
	return state.delete_label[0] != '\0' ? df_cs(state.delete_label) : df_tt(DF_T_COMMAND_DELETE);
}

dd_string df_view_faces_search_tooltip(df_command id, dd_slice_u8 out)
{
	if (id == DF_CMD_FACE_SEARCH)
	{
		const df_faces_shown* face = df_view_faces_face_search_target();
		if (face != NULL)
		{
			return df_text_copy(out, sys_path_file_name(face->path));
		}
		return (dd_string){NULL, 0};
	}
	if (id == DF_CMD_FACE_PERSON_SEARCH)
	{
		char name_buf[DF_NAME_CAP];
		const dd_string name = df_view_faces_person_search_target(dd_slice_of(name_buf, sizeof name_buf));
		if (name.len > 0)
		{
			return df_format1(df_tt(DF_T_FACES_PERSON_SEARCH_TOOLTIP_FMT), name, out);
		}
		return (dd_string){NULL, 0};
	}

	char buf[DF_MESSAGE_CAP];
	buf[0] = '\0';
	if (state.selection_title[0] != '\0')
	{
		(void)df_text_copy(dd_slice_of(buf, sizeof buf), df_cs(state.selection_title));
	}
	const dd_string extra = id == DF_CMD_FACE_CONFIRM         ? df_cs(state.selection_detail)
	                        : id == DF_CMD_FACE_RENAME_PERSON ? df_tt(DF_T_FACES_REVIEW_HINT)
	                        : id == DF_CMD_FACE_NAME          ? df_tt(DF_T_FACES_NAME_FACE_HINT)
	                                                          : (dd_string){NULL, 0};
	if (id == DF_CMD_FACE_RENAME_PERSON)
	{
		df_array rows;
		df_array_init(&rows, sizeof(int32_t));
		(void)df_view_faces_selected_rows(&rows);
		size_t row_count = 0;
		const df_face_row* all_rows = df_view_faces_rows(&row_count);
		if (rows.count == 1)
		{
			const int32_t r = *(const int32_t*)df_array_at(&rows, 0);
			if (r >= 0 && (size_t)r < row_count && all_rows[r].what == DF_FACE_ROW_FILE_PERSON)
			{
				if (buf[0] != '\0')
				{
					(void)df_text_append(dd_slice_of(buf, sizeof buf), df_cs("\n"));
				}
				(void)df_text_append(dd_slice_of(buf, sizeof buf), df_tt(DF_T_FACES_FILE_PERSON_HINT));
				df_array_free(&rows);
				return df_text_copy(out, df_cs(buf));
			}
		}
		df_array_free(&rows);
	}
	if (extra.len > 0)
	{
		if (buf[0] != '\0')
		{
			(void)df_text_append(dd_slice_of(buf, sizeof buf), df_cs("\n"));
		}
		(void)df_text_append(dd_slice_of(buf, sizeof buf), extra);
	}
	return df_text_copy(out, df_cs(buf));
}

bool df_view_faces_can_rename(const df_view_state* s)
{
	if (df_view_faces_faces_targeted())
	{
		return false;
	}
	df_array rows;
	df_array_init(&rows, sizeof(int32_t));
	(void)df_view_faces_selected_rows(&rows);
	const bool ok = rows.count == 1 && df_view_faces_can_rename_row(s, *(const int32_t*)df_array_at(&rows, 0));
	df_array_free(&rows);
	return ok;
}

bool df_view_faces_can_hide(const df_view_state* s)
{
	if (!df_view_faces_faces_targeted() || !df_view_faces_book_editable(s))
	{
		return false;
	}
	size_t cell_count = 0;
	const df_face_cell* cells = df_view_faces_cells(&cell_count);
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	bool ok = false;
	const int32_t* indices = (const int32_t*)sel.p;
	for (size_t i = 0; i < sel.count; ++i)
	{
		const int32_t c = indices[i];
		if (c >= 0 && (size_t)c < cell_count && can_place_shown(&cells[c].shown) && !cells[c].hidden)
		{
			ok = true;
			break;
		}
	}
	df_array_free(&sel);
	return ok;
}

bool df_view_faces_can_show_again(const df_view_state* s)
{
	if (!df_view_faces_faces_targeted() || !df_view_faces_book_editable(s))
	{
		return false;
	}
	size_t cell_count = 0;
	const df_face_cell* cells = df_view_faces_cells(&cell_count);
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	bool ok = false;
	const int32_t* indices = (const int32_t*)sel.p;
	for (size_t i = 0; i < sel.count; ++i)
	{
		const int32_t c = indices[i];
		if (c >= 0 && (size_t)c < cell_count && can_place_shown(&cells[c].shown) && cells[c].hidden)
		{
			ok = true;
			break;
		}
	}
	df_array_free(&sel);
	return ok;
}

bool df_view_faces_can_mark_not_a_face(const df_view_state* s)
{
	if (!df_view_faces_faces_targeted() || !df_view_faces_book_editable(s))
	{
		return false;
	}
	size_t cell_count = 0;
	const df_face_cell* cells = df_view_faces_cells(&cell_count);
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	bool ok = false;
	const int32_t* indices = (const int32_t*)sel.p;
	for (size_t i = 0; i < sel.count; ++i)
	{
		const int32_t c = indices[i];
		if (c >= 0 && (size_t)c < cell_count && can_place_shown(&cells[c].shown) && !cells[c].not_a_face)
		{
			ok = true;
			break;
		}
	}
	df_array_free(&sel);
	return ok;
}

bool df_view_faces_can_delete_pictures(void)
{
	if (!df_view_faces_faces_targeted())
	{
		return false;
	}
	size_t cell_count = 0;
	const df_face_cell* cells = df_view_faces_cells(&cell_count);
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	bool ok = false;
	const int32_t* indices = (const int32_t*)sel.p;
	for (size_t i = 0; i < sel.count; ++i)
	{
		const int32_t c = indices[i];
		if (c >= 0 && (size_t)c < cell_count && cells[c].shown.path.len > 0)
		{
			ok = true;
			break;
		}
	}
	df_array_free(&sel);
	return ok;
}

bool df_view_faces_can_name_faces(const df_view_state* s)
{
	if (!df_view_faces_faces_targeted() || !df_view_faces_book_editable(s))
	{
		return false;
	}
	size_t cell_count = 0;
	const df_face_cell* cells = df_view_faces_cells(&cell_count);
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	bool ok = false;
	const int32_t* indices = (const int32_t*)sel.p;
	for (size_t i = 0; i < sel.count; ++i)
	{
		const int32_t c = indices[i];
		if (c >= 0 && (size_t)c < cell_count && can_place_shown(&cells[c].shown))
		{
			ok = true;
			break;
		}
	}
	df_array_free(&sel);
	return ok;
}

bool df_view_faces_can_reject(const df_view_state* s)
{
	return df_view_faces_review_person().len > 0 && df_view_faces_can_name_faces(s);
}

bool df_view_faces_can_confirm(const df_view_state* s)
{
	if (!df_view_faces_faces_targeted() || !df_view_faces_book_editable(s) || df_view_faces_review_person().len == 0)
	{
		return false;
	}
	size_t cell_count = 0;
	const df_face_cell* cells = df_view_faces_cells(&cell_count);
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	bool ok = false;
	const int32_t* indices = (const int32_t*)sel.p;
	for (size_t i = 0; i < sel.count; ++i)
	{
		const int32_t c = indices[i];
		if (c >= 0 && (size_t)c < cell_count && cells[c].member == DF_MEMBER_SUGGESTED)
		{
			ok = true;
			break;
		}
	}
	df_array_free(&sel);
	return ok;
}

bool df_view_faces_can_search_face(void)
{
	return df_view_faces_face_search_target() != NULL;
}

bool df_view_faces_can_search_person(void)
{
	char buf[DF_NAME_CAP];
	return df_view_faces_person_search_target(dd_slice_of(buf, sizeof buf)).len > 0;
}

bool df_view_faces_can_open_in_folder(void)
{
	const df_faces_shown* selected = df_view_faces_single_selected_face();
	return selected != NULL && selected->path.len > 0;
}

bool df_view_faces_can_save_names(const df_view_state* s)
{
	return df_view_faces_book_editable(s) && df_face_book_mark_count(&s->item_index->faces->book) > 0;
}

/* ---- Write face edits via batch modify ----------------------------------------------------------------------- */

typedef struct df_face_edits_ctx
{
	df_array entries; /* df_face_edits_entry */
	df_command_status* status;
} df_face_edits_ctx;

static bool face_edits_make(void* raw_ctx, dd_string path, df_item_edits* out)
{
	df_face_edits_ctx* ctx = (df_face_edits_ctx*)raw_ctx;
	const df_face_edits_entry* entries = (const df_face_edits_entry*)ctx->entries.p;
	for (size_t i = 0; i < ctx->entries.count; ++i)
	{
		if (df_text_ieq(entries[i].path, path))
		{
			return df_face_name_edits_copy(&out->metadata.faces, &entries[i].edits) == DD_OK;
		}
	}
	return false;
}

static void face_edits_finished(void* raw_ctx, dd_view_string written, dd_view_string skipped)
{
	(void)written;
	(void)skipped;
	df_face_edits_ctx* ctx = (df_face_edits_ctx*)raw_ctx;
	df_face_edits_entry* entries = (df_face_edits_entry*)ctx->entries.p;
	for (size_t i = 0; i < ctx->entries.count; ++i)
	{
		df_face_name_edits_free(&entries[i].edits);
	}
	df_array_free(&ctx->entries);
	if (ctx->status != NULL)
	{
		df_command_status_release(ctx->status);
	}
	dd_free(df_alloc(), ctx, sizeof(*ctx));
}

static void make_item_for_path(df_view_state* s, dd_string path, df_item_set* set)
{
	const df_item* existing = df_item_set_find_path(&s->search_items, path);
	if (existing != NULL)
	{
		(void)df_item_set_add(set, existing);
		return;
	}
	const dd_string folder_path = sys_path_folder(path);
	const dd_string file_name = sys_path_file_name(path);
	const df_index_folder* folder = df_index_items_find(&s->item_index->items, folder_path);
	if (folder != NULL)
	{
		const df_index_file* file = df_index_folder_find_file(folder, file_name);
		if (file != NULL)
		{
			df_item item;
			df_item_init_file(&item, folder, file);
			(void)df_item_set_add(set, &item);
			df_index_folder_release(folder);
			return;
		}
		df_index_folder_release(folder);
	}
	df_index_folder* fb_folder = df_index_folder_make(0, 0);
	if (fb_folder != NULL)
	{
		fb_folder->path = df_intern(folder_path);
	}
	df_item fallback;
	memset(&fallback, 0, sizeof fallback);
	fallback.folder = fb_folder;
	fallback.key = df_item_key(path);
	fallback.name = df_intern(file_name);
	fallback.ft = df_files_file_type_from_name(file_name);
	if (fallback.ft == NULL)
	{
		fallback.ft = &df_file_type_other;
	}
	(void)df_item_set_add(set, &fallback);
	df_index_folder_release(fb_folder);
}

static void write_face_edits(df_view_state* s, df_array* entries_move, dd_string title, dd_string what)
{
	df_face_edits_ctx* ctx = (df_face_edits_ctx*)dd_alloc(df_alloc(), sizeof(*ctx));
	if (ctx == NULL)
	{
		df_face_edits_entry* entries = (df_face_edits_entry*)entries_move->p;
		for (size_t i = 0; i < entries_move->count; ++i)
		{
			df_face_name_edits_free(&entries[i].edits);
		}
		df_array_free(entries_move);
		return;
	}
	ctx->entries = *entries_move;
	df_array_init(entries_move, sizeof(df_face_edits_entry));

	df_item_set items;
	df_item_set_init(&items);
	const df_face_edits_entry* entries = (const df_face_edits_entry*)ctx->entries.p;
	for (size_t i = 0; i < ctx->entries.count; ++i)
	{
		make_item_for_path(s, entries[i].path, &items);
	}

	ctx->status = df_command_status_create(DF_ICON_PERSON, title, df_item_set_count(&items), (dd_string){NULL, 0}, NULL,
	                                       NULL);
	df_batch_edit_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.make_edits = face_edits_make;
	spec.finished = face_edits_finished;
	spec.ctx = ctx;
	spec.process_type = DF_PROCESS_CAN_SAVE_METADATA;
	spec.encode_params = df_make_file_encode_params();
	spec.change_icon = DF_ICON_PERSON;
	(void)df_text_copy(dd_slice_of(spec.change_title, sizeof spec.change_title), what);

	const df_results results = df_command_status_results(ctx->status);
	df_view_state_modify_items_batch(s, &results, &items, &spec);
	df_item_set_free(&items);
}

/* ---- Combine & Rename ---------------------------------------------------------------------------------------- */

typedef void df_after_combine_fn(void* ctx);

typedef struct df_combine_confirm_ctx
{
	df_view_state* view_state;
	uint64_t generation;
	dd_string source;
	dd_string target;
} df_combine_confirm_ctx;

typedef struct df_combine_worker_task
{
	df_view_state* view_state;
	uint64_t generation;
	dd_string source;
	dd_string target;
	bool ok;
	df_book_edit* edit;
	df_ui_parcel parcel; /* the delivery that settles combining */
} df_combine_worker_task;

typedef struct df_combine_worker_payload
{
	df_combine_worker_task* task;
} df_combine_worker_payload;

static void combine_done_ui(df_ui_parcel* parcel)
{
	df_combine_worker_task* t = (df_combine_worker_task*)((uint8_t*)parcel - offsetof(df_combine_worker_task, parcel));
	df_view_faces_set_combining(false);

	if (!t->ok || t->edit == NULL)
	{
		df_log(df_cs("offer_combine"), df_cs("Combine cancelled: person identities changed"));
		if (t->edit != NULL)
		{
			df_book_edit_free(t->edit);
			dd_free(df_alloc(), t->edit, sizeof(*t->edit));
		}
		dd_free(df_alloc(), t, sizeof(*t));
		if (df_frame_active_view() == DF_VIEW_TYPE_FACES)
		{
			(void)df_dialog_message(DF_ICON_PERSON, df_tt(DF_T_FACES_COMBINE_TITLE), df_tt(DF_T_FACES_COMBINE_CHANGED),
			                        NULL, NULL);
		}
		return;
	}

	df_face_book* book = &t->view_state->item_index->faces->book;
	if (df_frame_active_view() != DF_VIEW_TYPE_FACES || !df_face_book_can_undo(book, t->edit))
	{
		df_book_edit_free(t->edit);
		dd_free(df_alloc(), t->edit, sizeof(*t->edit));
		dd_free(df_alloc(), t, sizeof(*t));
		return;
	}

	df_array_clear(&state.before_placement);
	df_view_faces_clear_moved();

	const df_kept_person* target_person = df_roster_named(t->edit->after, t->target);
	const uint32_t id = target_person != NULL ? target_person->id : 0u;
	char key_buf[64];
	snprintf(key_buf, sizeof key_buf, "p:%u", id);
	(void)df_text_copy(dd_slice_of(state.destination.label, sizeof state.destination.label), t->target);
	state.destination.key = df_intern(df_cs(key_buf));
	state.destination.person = id;
	state.destination.generation = t->edit->generation;

	(void)df_format2(df_tt(DF_T_FACES_COMBINED_FMT), t->source, t->target,
	                 dd_slice_of(state.last_placement, sizeof state.last_placement));
	(void)df_text_copy(dd_slice_of(state.undo_detail, sizeof state.undo_detail), df_cs(state.last_placement));

	free_placement_edit();
	state.placement_edit = *t->edit;
	state.has_placement_edit = true;
	dd_free(df_alloc(), t->edit, sizeof(*t->edit));

	df_view_faces_set_filter_text((dd_string){NULL, 0});
	df_view_faces_set_open_person(t->target);
	df_view_faces_build_rows(t->view_state);
	df_view_faces_request_model(t->view_state);
	dd_free(df_alloc(), t, sizeof(*t));
}

static void combine_worker(dd_view_u8 payload)
{
	df_combine_worker_payload msg;
	if (payload.len != sizeof msg)
	{
		return;
	}
	memcpy(&msg, payload.p, sizeof msg);
	df_combine_worker_task* t = msg.task;
	if (t == NULL)
	{
		return;
	}
	t->edit = (df_book_edit*)dd_alloc(df_alloc(), sizeof(*t->edit));
	if (t->edit != NULL)
	{
		df_book_edit_init(t->edit);
		t->ok = df_face_book_combine(&t->view_state->item_index->faces->book, t->source, t->target, t->generation,
		                             t->edit);
		if (!t->ok)
		{
			df_book_edit_free(t->edit);
			dd_free(df_alloc(), t->edit, sizeof(*t->edit));
			t->edit = NULL;
		}
	}
	/* A parcel, never refused: the book has changed, and only its delivery records the undo and clears combining. */
	df_ui_post_parcel(&t->parcel, combine_done_ui);
}

static void discard_combine(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_combine_worker_payload msg;
	memcpy(&msg, payload.p, sizeof msg);
	dd_free(df_alloc(), msg.task, sizeof *msg.task);
}

static void on_combine_confirm(void* raw_ctx, uint32_t button)
{
	df_combine_confirm_ctx* c = (df_combine_confirm_ctx*)raw_ctx;
	if (button == DF_DIALOG_OK)
	{
		df_combine_worker_task* t = (df_combine_worker_task*)dd_alloc(df_alloc(), sizeof(*t));
		if (t != NULL)
		{
			t->view_state = c->view_state;
			t->generation = c->generation;
			t->source = c->source;
			t->target = c->target;
			t->ok = false;
			t->edit = NULL;
			df_view_faces_set_combining(true);
			const df_combine_worker_payload msg = {.task = t};
			if (df_async_post_with_discard(DF_QUEUE_WORK, combine_worker, DF_PAYLOAD(msg), discard_combine) != DD_OK)
			{
				df_view_faces_set_combining(false);
				dd_free(df_alloc(), t, sizeof(*t));
			}
		}
	}
	dd_free(df_alloc(), c, sizeof(*c));
}

static bool offer_combine(df_view_state* s, dd_string from, dd_string to)
{
	df_face_book* book = &s->item_index->faces->book;
	const df_roster* roster = df_face_book_people(book);
	if (df_text_ieq(from, to))
	{
		df_roster_release(roster);
		return false;
	}

	dd_string target = {NULL, 0};
	const df_kept_person* p = df_roster_named(roster, to);
	if (p != NULL)
	{
		target = p->name;
	}
	else
	{
		const df_faces_view_model* model = df_view_faces_model();
		const df_faces_view_person* fp = model != NULL ? df_faces_view_model_find_person(model, to) : NULL;
		if (fp != NULL)
		{
			target = fp->name;
		}
		else if (model != NULL && model->overview != NULL)
		{
			const df_face_person* reviewed = find_overview_person(model->overview, to);
			if (reviewed != NULL)
			{
				target = reviewed->name;
			}
		}
	}
	df_roster_release(roster);

	if (target.len == 0)
	{
		return false;
	}
	if (df_text_ieq(from, target))
	{
		return true; /* Already another spelling of this person. */
	}

	df_combine_confirm_ctx* c = (df_combine_confirm_ctx*)dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		return true;
	}
	c->view_state = s;
	c->generation = df_view_faces_book_generation();
	c->source = df_intern(from);
	c->target = df_intern(target);

	char text_buf[DF_MESSAGE_CAP];
	const dd_string text = df_format2(df_tt(DF_T_FACES_COMBINE_FMT), c->source, c->target,
	                                  dd_slice_of(text_buf, sizeof text_buf));
	if (df_dialog_confirm(DF_ICON_PERSON, df_tt(DF_T_FACES_COMBINE_TITLE), text, df_tt(DF_T_BUTTON_OK),
	                      on_combine_confirm, c) != DD_OK)
	{
		dd_free(df_alloc(), c, sizeof(*c));
	}
	return true;
}

typedef struct df_rename_files_ctx
{
	df_view_state* view_state;
	uint32_t book_person;
	dd_string from;
	dd_string to;
	df_face_name_plan plan;
} df_rename_files_ctx;

static void finish_rename_to(df_rename_files_ctx* c, bool write_files)
{
	df_face_book* book = &c->view_state->item_index->faces->book;
	if (!df_face_book_rename(book, c->book_person, c->to, c->plan.edits.count > 0))
	{
		(void)df_dialog_message(DF_ICON_PERSON, df_tt(DF_T_COMMAND_FACE_RENAME_PERSON),
		                        df_tt(DF_T_FACES_JOIN_NAME_TAKEN), NULL, NULL);
	}
	else
	{
		if (write_files && c->plan.edits.count > 0)
		{
			df_view_faces_set_open_person(c->to);
			char what_buf[DF_LINE_CAP];
			const dd_string title = df_tt(DF_T_COMMAND_FACE_RENAME_PERSON);
			snprintf(what_buf, sizeof what_buf, "%.*s: %.*s \xE2\x86\x92 %.*s", (int)title.len, (const char*)title.p,
			         (int)c->from.len, (const char*)c->from.p, (int)c->to.len, (const char*)c->to.p);
			write_face_edits(c->view_state, &c->plan.edits, title, df_cs(what_buf));
		}
		df_view_faces_build_rows(c->view_state);
	}
	df_face_name_plan_free(&c->plan);
	dd_free(df_alloc(), c, sizeof(*c));
}

static void on_rename_in_files_dialog(void* raw_ctx, uint32_t button)
{
	df_rename_files_ctx* c = (df_rename_files_ctx*)raw_ctx;
	if (button == DF_DIALOG_CUSTOM1)
	{
		finish_rename_to(c, true);
	}
	else if (button == DF_DIALOG_CUSTOM2)
	{
		finish_rename_to(c, false);
	}
	else
	{
		df_face_name_plan_free(&c->plan);
		dd_free(df_alloc(), c, sizeof(*c));
	}
}

void df_view_faces_rename_to(df_view_state* s, int32_t i, dd_string name)
{
	size_t row_count = 0;
	const df_face_row* rows = df_view_faces_rows(&row_count);
	if (!df_view_faces_can_rename_row(s, i) || i < 0 || (size_t)i >= row_count || rows[i].book_person == 0 ||
	    name.len == 0)
	{
		return;
	}
	const dd_string from = df_intern(df_cs(rows[i].title));
	if (offer_combine(s, from, name))
	{
		return;
	}

	df_rename_files_ctx* c = (df_rename_files_ctx*)dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		return;
	}
	c->view_state = s;
	c->book_person = rows[i].book_person;
	c->from = from;
	c->to = df_intern(name);
	df_face_name_plan_init(&c->plan);

	const df_faces_view_model* model = df_view_faces_model();
	const df_faces_view_person* file_person = model != NULL ? df_faces_view_model_find_person(model, from) : NULL;
	if (file_person != NULL && df_plan_person_rename(file_person, c->to, &c->plan) != DD_OK)
	{
		df_face_name_plan_free(&c->plan);
		dd_free(df_alloc(), c, sizeof(*c));
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_FACE_RENAME_PERSON), df_tt(DF_T_ERROR_RENAME_FAILED),
		                        NULL, NULL);
		return;
	}

	if (c->plan.edits.count == 0)
	{
		finish_rename_to(c, false);
		return;
	}

	char pic_buf[128];
	const dd_string pics = df_format_plural(DF_P_FACES_PICTURES_FMT, (int64_t)c->plan.edits.count, 0,
	                                        dd_slice_of(pic_buf, sizeof pic_buf));
	char text_buf[DF_MESSAGE_CAP];
	const df_fmt_arg args[3] = {df_arg_text(from), df_arg_text(pics), df_arg_text(c->to)};
	const dd_string text = df_format(df_tt(DF_T_FACE_RENAME_IN_FILES_FMT), (df_fmt_args){args, 3},
	                                 dd_slice_of(text_buf, sizeof text_buf));

	const df_dialog_spec spec = {
		.title = df_tt(DF_T_COMMAND_FACE_RENAME_PERSON),
		.icon = DF_ICON_RENAME,
		.text = text,
		.buttons = {DF_DIALOG_CUSTOM1, DF_DIALOG_CUSTOM2, DF_DIALOG_CANCEL, 0},
		.button_text = {df_tt(DF_T_FACE_RENAME_FILES),
	                    df_tt(DF_T_FACE_RENAME_BOOK_ONLY),
	                    df_tt(DF_T_BUTTON_CANCEL),
	                    {NULL, 0}},
		.default_button = DF_DIALOG_CUSTOM1,
	};
	if (df_dialog_show(&spec, on_rename_in_files_dialog, c) != DD_OK)
	{
		df_face_name_plan_free(&c->plan);
		dd_free(df_alloc(), c, sizeof(*c));
	}
}

typedef struct df_rename_file_person_confirm_ctx
{
	df_view_state* view_state;
	dd_string from;
	dd_string to;
	df_array entries; /* df_face_edits_entry */
} df_rename_file_person_confirm_ctx;

static void on_rename_file_person_confirm(void* raw_ctx, uint32_t button)
{
	df_rename_file_person_confirm_ctx* c = (df_rename_file_person_confirm_ctx*)raw_ctx;
	if (button == DF_DIALOG_OK)
	{
		df_view_faces_set_open_person(c->to);
		char what_buf[DF_LINE_CAP];
		const dd_string title = df_tt(DF_T_COMMAND_FACE_RENAME_PERSON);
		snprintf(what_buf, sizeof what_buf, "%.*s: %.*s \xE2\x86\x92 %.*s", (int)title.len, (const char*)title.p,
		         (int)c->from.len, (const char*)c->from.p, (int)c->to.len, (const char*)c->to.p);
		write_face_edits(c->view_state, &c->entries, title, df_cs(what_buf));
	}
	else
	{
		df_face_edits_entry* entries = (df_face_edits_entry*)c->entries.p;
		for (size_t i = 0; i < c->entries.count; ++i)
		{
			df_face_name_edits_free(&entries[i].edits);
		}
		df_array_free(&c->entries);
	}
	dd_free(df_alloc(), c, sizeof(*c));
}

typedef struct df_rename_file_person_ask_ctx
{
	df_view_state* view_state;
	uint64_t generation;
	dd_string from;
	df_array paths; /* dd_string interned */
} df_rename_file_person_ask_ctx;

static void on_rename_file_person_asked(void* raw_ctx, bool ok, dd_string to)
{
	df_rename_file_person_ask_ctx* c = (df_rename_file_person_ask_ctx*)raw_ctx;
	if (!ok || to.len == 0 || dd_string_eq(to, c->from) ||
	    c->generation != df_face_book_generation(&c->view_state->item_index->faces->book) ||
	    offer_combine(c->view_state, c->from, to))
	{
		df_array_free(&c->paths);
		dd_free(df_alloc(), c, sizeof(*c));
		return;
	}

	df_rename_file_person_confirm_ctx* cc = (df_rename_file_person_confirm_ctx*)dd_alloc(df_alloc(), sizeof(*cc));
	if (cc == NULL)
	{
		df_array_free(&c->paths);
		dd_free(df_alloc(), c, sizeof(*c));
		return;
	}
	cc->view_state = c->view_state;
	cc->from = c->from;
	cc->to = df_intern(to);
	df_array_init(&cc->entries, sizeof(df_face_edits_entry));

	df_hash seen;
	df_hash_init(&seen);
	const dd_string* paths = (const dd_string*)c->paths.p;
	for (size_t i = 0; i < c->paths.count; ++i)
	{
		const uint64_t pkey = df_item_key(paths[i]);
		if (df_hash_get(&seen, pkey, NULL))
		{
			continue;
		}
		(void)df_hash_put(&seen, pkey, 1);
		df_face_edits_entry* ent = (df_face_edits_entry*)df_array_push(&cc->entries);
		if (ent != NULL)
		{
			ent->path = paths[i];
			df_face_name_edits_init(&ent->edits);
			df_face_name_edit* ed = (df_face_name_edit*)df_array_push(&ent->edits.edits);
			if (ed != NULL)
			{
				memset(ed, 0, sizeof(*ed));
				ed->what = DF_FACE_EDIT_RENAME;
				(void)df_text_copy(dd_slice_of(ed->name, sizeof ed->name), c->from);
				(void)df_text_copy(dd_slice_of(ed->to, sizeof ed->to), cc->to);
			}
		}
	}
	df_hash_free(&seen);
	df_array_free(&c->paths);
	dd_free(df_alloc(), c, sizeof(*c));

	if (cc->entries.count > 1)
	{
		char pic_buf[128];
		const dd_string pics = df_format_plural(DF_P_FACES_PICTURES_FMT, (int64_t)cc->entries.count, 0,
		                                        dd_slice_of(pic_buf, sizeof pic_buf));
		char text_buf[DF_MESSAGE_CAP];
		const df_fmt_arg args[3] = {df_arg_text(cc->from), df_arg_text(cc->to), df_arg_text(pics)};
		const dd_string text = df_format(df_tt(DF_T_FACE_RENAME_CONFIRM_FMT), (df_fmt_args){args, 3},
		                                 dd_slice_of(text_buf, sizeof text_buf));
		if (df_dialog_confirm(DF_ICON_PERSON, df_tt(DF_T_COMMAND_FACE_RENAME_PERSON), text, df_tt(DF_T_BUTTON_OK),
		                      on_rename_file_person_confirm, cc) != DD_OK)
		{
			on_rename_file_person_confirm(cc, DF_DIALOG_CANCEL);
		}
		return;
	}
	on_rename_file_person_confirm(cc, DF_DIALOG_OK);
}

static void rename_file_person(df_view_state* s, int32_t row)
{
	size_t row_count = 0;
	const df_face_row* rows = df_view_faces_rows(&row_count);
	const df_faces_view_model* model = df_view_faces_model();
	if (row < 0 || (size_t)row >= row_count || model == NULL)
	{
		return;
	}
	const df_faces_view_person* person = df_faces_view_model_find_person(model, df_cs(rows[row].title));
	if (person == NULL)
	{
		return;
	}

	df_rename_file_person_ask_ctx* c = (df_rename_file_person_ask_ctx*)dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		return;
	}
	c->view_state = s;
	c->generation = df_view_faces_book_generation();
	c->from = person->name;
	df_array_init(&c->paths, sizeof(dd_string));
	const df_faces_shown* named = (const df_faces_shown*)person->named.p;
	for (size_t i = 0; i < person->named.count; ++i)
	{
		dd_string* slot = (dd_string*)df_array_push(&c->paths);
		if (slot != NULL)
		{
			*slot = named[i].path;
		}
	}

	char info_buf[DF_LINE_CAP];
	const dd_string info = df_format1(df_tt(DF_T_FACE_RENAME_FMT), c->from, dd_slice_of(info_buf, sizeof info_buf));
	ask_for_name(df_tt(DF_T_COMMAND_FACE_RENAME_PERSON), info, c->from, df_tt(DF_T_BUTTON_OK),
	             on_rename_file_person_asked, c);
}

typedef struct df_rename_ask_ctx
{
	df_view_state* view_state;
	int32_t row;
	uint64_t generation;
	dd_string from;
} df_rename_ask_ctx;

static void on_rename_asked(void* raw_ctx, bool ok, dd_string to)
{
	df_rename_ask_ctx* c = (df_rename_ask_ctx*)raw_ctx;
	df_view_state* s = c->view_state;
	const int32_t row = c->row;
	const uint64_t gen = c->generation;
	const dd_string from = c->from;
	dd_free(df_alloc(), c, sizeof(*c));

	if (ok && to.len > 0 && !dd_string_eq(to, from))
	{
		if (df_face_book_generation(&s->item_index->faces->book) == gen)
		{
			df_view_faces_rename_to(s, row, to);
		}
		else
		{
			df_log(df_cs("rename"), df_cs("Rename cancelled: the face book changed while it asked"));
		}
	}
	df_view_faces_release_rows(s);
}

void df_view_faces_rename(df_view_state* s)
{
	if (!df_view_faces_can_rename(s))
	{
		return;
	}
	df_array rows;
	df_array_init(&rows, sizeof(int32_t));
	(void)df_view_faces_selected_rows(&rows);
	if (rows.count != 1)
	{
		df_array_free(&rows);
		return;
	}
	const int32_t row = *(const int32_t*)df_array_at(&rows, 0);
	df_array_free(&rows);
	if (!df_view_faces_can_rename_row(s, row))
	{
		return;
	}

	size_t row_count = 0;
	const df_face_row* all_rows = df_view_faces_rows(&row_count);
	if (all_rows[row].what == DF_FACE_ROW_FILE_PERSON)
	{
		rename_file_person(s, row);
		return;
	}

	df_view_faces_hold_rows();
	df_rename_ask_ctx* c = (df_rename_ask_ctx*)dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		df_view_faces_release_rows(s);
		return;
	}
	c->view_state = s;
	c->row = row;
	c->generation = df_view_faces_book_generation();
	c->from = df_intern(df_cs(all_rows[row].title));

	char info_buf[DF_LINE_CAP];
	const dd_string info = df_format1(df_tt(DF_T_FACE_RENAME_FMT), c->from, dd_slice_of(info_buf, sizeof info_buf));
	ask_for_name(df_tt(DF_T_COMMAND_FACE_RENAME_PERSON), info, c->from, df_tt(DF_T_BUTTON_OK), on_rename_asked, c);
}

/* ---- Name faces, Hide, Not a face, Confirm, Reject, Headings, Suggestions ----------------------------------- */

typedef struct df_asked_cells
{
	df_view_state* view_state;
	uint64_t generation;
	uint64_t revision;
	df_array cells; /* int32_t */
} df_asked_cells;

static bool asked_cells_current(const df_asked_cells* c)
{
	const df_view_state* s = c->view_state;
	return s == df_view_state_instance() && c->revision == df_view_faces_grid_revision() &&
	       df_view_faces_book_editable(s) && df_face_book_generation(&s->item_index->faces->book) == c->generation;
}

static void release_asked_cells(df_asked_cells* c)
{
	df_view_state* s = c->view_state;
	df_array_free(&c->cells);
	dd_free(df_alloc(), c, sizeof(*c));
	df_view_faces_release_rows(s);
}

static void on_cells_named(void* raw_ctx, bool ok, dd_string name, bool next)
{
	(void)next;
	df_asked_cells* c = (df_asked_cells*)raw_ctx;
	df_view_state* s = c->view_state;
	if (ok && name.len > 0)
	{
		if (asked_cells_current(c))
		{
			df_view_faces_move_cells_to_name(s, (dd_view_i32){(const int32_t*)c->cells.p, c->cells.count}, name);
		}
		else
		{
			df_log(df_cs("name_cells"), df_cs("Name faces cancelled: the target changed while it asked"));
		}
	}
	release_asked_cells(c);
}

void df_view_faces_name_faces(df_view_state* s)
{
	if (!df_view_faces_can_name_faces(s))
	{
		return;
	}
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	df_view_faces_name_cells(s, (dd_view_i32){(const int32_t*)sel.p, sel.count}, false);
	df_array_free(&sel);
}

void df_view_faces_name_cells(df_view_state* s, dd_view_i32 cells, bool one_face)
{
	if (!df_view_faces_book_editable(s))
	{
		return;
	}
	df_view_faces_hold_rows();

	const df_faces_view_model* model = df_view_faces_model();
	const df_overview* o = model != NULL ? model->overview : NULL;
	size_t cell_count = 0;
	const df_face_cell* all_cells = df_view_faces_cells(&cell_count);

	df_array faces;
	df_array_init(&faces, sizeof(uint32_t));
	df_array shown_as;
	df_array_init(&shown_as, sizeof(dd_string));
	df_face_spot spots[DF_NAME_FACE_MAX_THUMBS];
	size_t spot_count = 0;
	size_t placeable = 0;
	bool renaming = true;

	const dd_string review_person = df_view_faces_review_person();
	if (review_person.len > 0)
	{
		dd_string* slot = (dd_string*)df_array_push(&shown_as);
		if (slot != NULL)
		{
			*slot = df_intern(review_person);
		}
	}

	for (size_t idx = 0; idx < cells.len; ++idx)
	{
		const int32_t c = cells.p[idx];
		if (c < 0 || (size_t)c >= cell_count || !can_place_shown(&all_cells[c].shown))
		{
			continue;
		}
		const df_face_cell* cell = &all_cells[c];
		placeable++;
		if (cell->shown.has_face)
		{
			uint32_t* fslot = (uint32_t*)df_array_push(&faces);
			if (fslot != NULL)
			{
				*fslot = cell->shown.face;
			}
			const df_face_person* p = o != NULL ? overview_person_of_face(o, cell->shown.face) : NULL;
			if (p != NULL)
			{
				dd_string* nslot = (dd_string*)df_array_push(&shown_as);
				if (nslot != NULL)
				{
					*nslot = p->name;
				}
			}
		}
		if (df_faces_shown_has_area(&cell->shown) && spot_count < DF_NAME_FACE_MAX_THUMBS)
		{
			spots[spot_count].path = cell->shown.path;
			spots[spot_count].area = cell->shown.area;
			spots[spot_count].has_frame_ms = cell->shown.has_frame_ms;
			spots[spot_count].frame_ms = cell->shown.frame_ms;
			spot_count++;
		}
		renaming = renaming && df_member_is_held(cell->member);
	}

	if (placeable == 0)
	{
		df_array_free(&faces);
		df_array_free(&shown_as);
		df_view_faces_release_rows(s);
		return;
	}

	dd_string likely_names[3];
	size_t likely_count = 0;
	if (o != NULL && faces.count > 0)
	{
		df_array likely;
		df_array_init(&likely, sizeof(df_likely_person));
		(void)df_faces_likely_people(o, (dd_view_u32){(const uint32_t*)faces.p, faces.count},
		                             (dd_view_string){(const dd_string*)shown_as.p, shown_as.count},
		                             df_faces_defaults(), &likely);
		const df_likely_person* lp = (const df_likely_person*)likely.p;
		for (size_t i = 0; i < likely.count && likely_count < 3; ++i)
		{
			likely_names[likely_count++] = lp[i].name;
		}
		df_array_free(&likely);
	}

	char offer_buf[DF_NAME_CAP];
	const dd_string offer = df_view_faces_folder_name_offered(cells, dd_slice_of(offer_buf, sizeof offer_buf));

	char lead_buf[DF_LINE_CAP];
	dd_string lead;
	if (one_face && cells.len > 0 && cells.p[0] >= 0 && (size_t)cells.p[0] < cell_count)
	{
		lead = sys_path_file_name(all_cells[cells.p[0]].shown.path);
	}
	else
	{
		lead = df_format_plural(DF_P_FACES_SELECTED_FMT, (int64_t)placeable, 0, dd_slice_of(lead_buf, sizeof lead_buf));
	}
	const bool suggested = cells.len == 1 && cells.p[0] >= 0 && (size_t)cells.p[0] < cell_count &&
	                       all_cells[cells.p[0]].member == DF_MEMBER_SUGGESTED;
	const dd_string hint = df_tt(suggested ? DF_T_FACES_NAME_SOMEONE_ELSE_HINT : DF_T_FACES_NAME_FACE_HINT);
	char details_buf[DF_MESSAGE_CAP];
	snprintf(details_buf, sizeof details_buf, "%.*s\n%.*s", (int)lead.len, (const char*)lead.p, (int)hint.len,
	         (const char*)hint.p);

	df_asked_cells* ctx = (df_asked_cells*)dd_alloc(df_alloc(), sizeof(*ctx));
	if (ctx == NULL)
	{
		df_array_free(&faces);
		df_array_free(&shown_as);
		df_view_faces_release_rows(s);
		return;
	}
	ctx->view_state = s;
	ctx->generation = df_view_faces_book_generation();
	ctx->revision = df_view_faces_grid_revision();
	df_array_init(&ctx->cells, sizeof(int32_t));
	if (df_array_append(&ctx->cells, (dd_view_u8){(const uint8_t*)cells.p, cells.len * sizeof(int32_t)}) != DD_OK)
	{
		df_array_free(&faces);
		df_array_free(&shown_as);
		release_asked_cells(ctx);
		return;
	}

	const df_face_naming_spec spec = {
		.title = df_tt(one_face ? DF_T_FACES_NAME_FACE : DF_T_FACES_NAME_FACES),
		.details = df_cs(details_buf),
		.spots = spots,
		.spot_count = spot_count,
		.total_count = placeable,
		.likely = likely_names,
		.likely_count = likely_count,
		.offer = offer,
		.leave_out = (const dd_string*)shown_as.p,
		.leave_out_count = shown_as.count,
		.preselect = !renaming,
		.offer_next = false,
	};
	ask_face_name(s, &spec, on_cells_named, ctx);
	df_array_free(&faces);
	df_array_free(&shown_as);
}

static bool u32_binary_search(const df_array* sorted, uint32_t target)
{
	const uint32_t* p = (const uint32_t*)sorted->p;
	size_t lo = 0;
	size_t hi = sorted->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (p[mid] < target)
		{
			lo = mid + 1;
		}
		else if (p[mid] > target)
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

dd_string df_view_faces_folder_name_offered(dd_view_i32 cells, dd_slice_u8 out)
{
	const df_faces_scope scope = df_view_faces_scope();
	const df_faces_view_model* model = df_view_faces_model();
	if (df_faces_scope_is_empty(scope) || model == NULL || !df_faces_scope_eq(model->scope, scope) ||
	    model->named_by_folder.count == 0)
	{
		return (dd_string){NULL, 0};
	}

	df_array sel_rows;
	df_array_init(&sel_rows, sizeof(int32_t));
	(void)df_view_faces_selected_rows(&sel_rows);
	size_t row_count = 0;
	const df_face_row* rows = df_view_faces_rows(&row_count);
	const bool showing_unknown = sel_rows.count == 1 && *(const int32_t*)df_array_at(&sel_rows, 0) >= 0 &&
	                             (size_t)*(const int32_t*)df_array_at(&sel_rows, 0) < row_count &&
	                             rows[*(const int32_t*)df_array_at(&sel_rows, 0)].what == DF_FACE_ROW_UNKNOWN;
	df_array_free(&sel_rows);
	if (!showing_unknown)
	{
		return (dd_string){NULL, 0};
	}

	size_t cell_count = 0;
	const df_face_cell* all_cells = df_view_faces_cells(&cell_count);
	bool any = false;
	for (size_t i = 0; i < cells.len; ++i)
	{
		const int32_t c = cells.p[i];
		if (c < 0 || (size_t)c >= cell_count || !all_cells[c].shown.has_face)
		{
			continue;
		}
		if (!u32_binary_search(&model->named_by_folder, all_cells[c].shown.face))
		{
			return (dd_string){NULL, 0};
		}
		any = true;
	}
	if (!any)
	{
		return (dd_string){NULL, 0};
	}
	return df_text_copy(out, sys_path_file_name(scope.folder));
}

void df_view_faces_hide(df_view_state* s, bool hidden)
{
	if (!df_view_faces_faces_targeted())
	{
		return;
	}
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	df_view_faces_apply_placement(s, (dd_view_i32){(const int32_t*)sel.p, sel.count},
	                              hidden ? DF_FACE_ACTION_HIDE : DF_FACE_ACTION_UNHIDE, (dd_string){NULL, 0});
	df_array_free(&sel);
}

void df_view_faces_mark_not_a_face(df_view_state* s)
{
	if (!df_view_faces_can_mark_not_a_face(s))
	{
		return;
	}
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	df_view_faces_apply_placement(s, (dd_view_i32){(const int32_t*)sel.p, sel.count}, DF_FACE_ACTION_NOT_A_FACE,
	                              (dd_string){NULL, 0});
	df_array_free(&sel);
}

void df_view_faces_confirm(df_view_state* s)
{
	if (!df_view_faces_can_confirm(s))
	{
		return;
	}
	size_t cell_count = 0;
	const df_face_cell* all_cells = df_view_faces_cells(&cell_count);
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	df_array suggested;
	df_array_init(&suggested, sizeof(int32_t));
	const int32_t* indices = (const int32_t*)sel.p;
	for (size_t i = 0; i < sel.count; ++i)
	{
		const int32_t c = indices[i];
		if (c >= 0 && (size_t)c < cell_count && all_cells[c].member == DF_MEMBER_SUGGESTED)
		{
			int32_t* slot = (int32_t*)df_array_push(&suggested);
			if (slot != NULL)
			{
				*slot = c;
			}
		}
	}
	df_view_faces_apply_placement(s, (dd_view_i32){(const int32_t*)suggested.p, suggested.count}, DF_FACE_ACTION_ASSIGN,
	                              df_view_faces_review_person());
	df_array_free(&suggested);
	df_array_free(&sel);
}

void df_view_faces_reject(df_view_state* s)
{
	if (!df_view_faces_can_reject(s))
	{
		return;
	}
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);
	df_view_faces_apply_placement(s, (dd_view_i32){(const int32_t*)sel.p, sel.count}, DF_FACE_ACTION_REJECT,
	                              df_view_faces_review_person());
	df_array_free(&sel);
}

dd_string df_view_faces_heading_action_text(df_face_heading_action action)
{
	switch (action)
	{
	case DF_HEADING_ACTION_NAME: return df_tt(DF_T_FACES_NAME_ALL);
	case DF_HEADING_ACTION_HIDE: return df_tt(DF_T_FACES_HIDE_ALL);
	case DF_HEADING_ACTION_NOT_FACES: return df_tt(DF_T_FACES_ALL_NOT_FACES);
	case DF_HEADING_ACTION_CONFIRM_ALL: return df_tt(DF_T_FACES_CONFIRM_ALL);
	}
	return df_tt(DF_T_FACES_CONFIRM_ALL);
}

dd_string df_view_faces_heading_action_hint(df_face_heading_action action)
{
	switch (action)
	{
	case DF_HEADING_ACTION_NAME: return df_tt(DF_T_FACES_NAME_ALL_HINT);
	case DF_HEADING_ACTION_HIDE: return df_tt(DF_T_FACES_HIDE_ALL_HINT);
	case DF_HEADING_ACTION_NOT_FACES: return df_tt(DF_T_FACES_ALL_NOT_FACES_HINT);
	case DF_HEADING_ACTION_CONFIRM_ALL: return df_tt(DF_T_FACES_CONFIRM_ALL_HINT);
	}
	return df_string_empty();
}

df_icon df_view_faces_heading_action_icon(df_face_heading_action action)
{
	switch (action)
	{
	case DF_HEADING_ACTION_NAME: return DF_ICON_PERSON;
	case DF_HEADING_ACTION_HIDE: return DF_ICON_CANCEL;
	case DF_HEADING_ACTION_NOT_FACES: return DF_ICON_BLOCK;
	case DF_HEADING_ACTION_CONFIRM_ALL: return DF_ICON_CHECK;
	}
	return DF_ICON_CHECK;
}

static void on_place_all_confirm(void* raw_ctx, uint32_t button)
{
	df_asked_cells* c = (df_asked_cells*)raw_ctx;
	if (button == DF_DIALOG_OK)
	{
		if (asked_cells_current(c))
		{
			df_view_faces_apply_placement(c->view_state, (dd_view_i32){(const int32_t*)c->cells.p, c->cells.count},
			                              DF_FACE_ACTION_ASSIGN, df_view_faces_review_person());
		}
		else
		{
			df_log(df_cs("ask_to_place_all"), df_cs("Confirm all cancelled: the target changed while it asked"));
		}
	}
	release_asked_cells(c);
}

void df_view_faces_press_heading_button(df_view_state* s, int32_t heading, df_face_heading_action action)
{
	size_t heading_count = 0;
	const df_face_heading* headings = df_view_faces_headings(&heading_count);
	if (heading < 0 || (size_t)heading >= heading_count || !df_face_heading_has(&headings[heading], action) ||
	    !df_view_faces_book_editable(s))
	{
		return;
	}

	df_array under;
	df_array_init(&under, sizeof(int32_t));
	if (df_view_faces_cells_under(heading, &under) != DD_OK || under.count == 0)
	{
		df_array_free(&under);
		return;
	}
	if (action == DF_HEADING_ACTION_CONFIRM_ALL)
	{
		df_asked_cells* c = (df_asked_cells*)dd_alloc(df_alloc(), sizeof(*c));
		if (c == NULL)
		{
			df_array_free(&under);
			return;
		}
		df_view_faces_hold_rows();
		c->view_state = s;
		c->cells = under;
		c->generation = df_view_faces_book_generation();
		c->revision = df_view_faces_grid_revision();

		char title_buf[DF_LINE_CAP];
		const dd_string title = df_format1(df_tt(DF_T_FACES_CONFIRM_PERSON_FMT), df_view_faces_review_person(),
		                                   dd_slice_of(title_buf, sizeof title_buf));
		char count_buf[128];
		const dd_string text = count_faces(under.count, dd_slice_of(count_buf, sizeof count_buf));
		if (df_dialog_confirm(DF_ICON_PERSON, title, text, df_tt(DF_T_FACES_CONFIRM_ALL), on_place_all_confirm, c) !=
		    DD_OK)
		{
			release_asked_cells(c);
		}
		return;
	}

	const dd_view_i32 cells = {(const int32_t*)under.p, under.count};
	df_view_faces_select_cells(s, cells);
	if (action == DF_HEADING_ACTION_NAME)
	{
		df_view_faces_name_cells(s, cells, false);
	}
	else
	{
		df_view_faces_apply_placement(s, cells,
		                              action == DF_HEADING_ACTION_NOT_FACES ? DF_FACE_ACTION_NOT_A_FACE
		                                                                    : DF_FACE_ACTION_HIDE,
		                              df_string_empty());
	}
	df_array_free(&under);
}

dd_string df_view_faces_suggestion_action_text(df_face_suggestion_action action, dd_slice_u8 out)
{
	switch (action)
	{
	case DF_SUGGESTION_ACTION_CONFIRM:
		return df_format1(df_tt(DF_T_FACES_CONFIRM_PERSON_FMT), df_view_faces_faces_title(), out);
	case DF_SUGGESTION_ACTION_REJECT:
		return df_format1(df_tt(DF_T_FACES_NOT_PERSON_FMT), df_view_faces_faces_title(), out);
	case DF_SUGGESTION_ACTION_NOT_A_FACE: return df_text_copy(out, df_tt(DF_T_COMMAND_FACE_NOT_A_FACE));
	case DF_SUGGESTION_ACTION_NAME: return df_text_copy(out, df_tt(DF_T_FACES_NAME_SOMEONE_ELSE));
	}
	return df_text_copy(out, df_tt(DF_T_FACES_NAME_SOMEONE_ELSE));
}

void df_view_faces_review_suggestion(df_view_state* s, int32_t index, const df_faces_shown* target, dd_string person,
                                     df_face_suggestion_action action)
{
	size_t cell_count = 0;
	const df_face_cell* cells = df_view_faces_cells(&cell_count);
	if (index < 0 || (size_t)index >= cell_count || !df_view_faces_book_editable(s) || target == NULL ||
	    !target->has_face)
	{
		return;
	}
	const df_face_cell* c = &cells[index];
	if (!c->shown.has_face || c->shown.face != target->face || !df_text_ieq(c->shown.path, target->path) ||
	    c->shown.area.x != target->area.x || c->shown.area.y != target->area.y ||
	    c->shown.area.width != target->area.width || c->shown.area.height != target->area.height)
	{
		return;
	}
	if (action == DF_SUGGESTION_ACTION_NOT_A_FACE)
	{
		if (c->probably_not_face)
		{
			df_view_faces_apply_placement(s, (dd_view_i32){&index, 1}, DF_FACE_ACTION_NOT_A_FACE, (dd_string){NULL, 0});
		}
		return;
	}
	if (!df_text_ieq(df_view_faces_review_person(), person) || c->member != DF_MEMBER_SUGGESTED)
	{
		return;
	}
	if (action == DF_SUGGESTION_ACTION_NAME)
	{
		df_view_faces_name_cells(s, (dd_view_i32){&index, 1}, true);
	}
	else
	{
		df_view_faces_apply_placement(s, (dd_view_i32){&index, 1},
		                              action == DF_SUGGESTION_ACTION_CONFIRM ? DF_FACE_ACTION_ASSIGN
		                                                                     : DF_FACE_ACTION_REJECT,
		                              person);
	}
}

/* ---- Search, Open in folder, Delete pictures, Select all ----------------------------------------------------- */

void df_view_faces_search_face(df_view_state* s)
{
	const df_faces_shown* target = df_view_faces_face_search_target();
	const df_faces_view_model* model = df_view_faces_model();
	if (target == NULL || !target->has_face || model == NULL || model->store == NULL)
	{
		return;
	}
	const int32_t position = (int32_t)df_face_store_entry(model->store, target->face)->position + 1;
	df_search search;
	df_search_init(&search);
	(void)df_search_for_face(sys_path_file_name(target->path), position, &search);
	df_view_faces_open_items(s, &search, (dd_view_string){NULL, 0});
}

void df_view_faces_search_person(df_view_state* s)
{
	char buf[DF_NAME_CAP];
	const dd_string name = df_view_faces_person_search_target(dd_slice_of(buf, sizeof buf));
	if (name.len == 0)
	{
		return;
	}
	df_search search;
	df_search_init(&search);
	(void)df_search_add_prop_text(&search, DF_PROP_PERSON, name);
	df_view_faces_open_items(s, &search, (dd_view_string){NULL, 0});
}

void df_view_faces_open_in_folder(df_view_state* s)
{
	const df_faces_shown* selected = df_view_faces_single_selected_face();
	if (selected != NULL && selected->path.len > 0)
	{
		df_view_faces_open_picture_in_folder(s, selected->path);
	}
}

void df_view_faces_delete_pictures(df_view_state* s)
{
	if (!df_view_faces_can_delete_pictures())
	{
		return;
	}
	size_t cell_count = 0;
	const df_face_cell* all_cells = df_view_faces_cells(&cell_count);
	df_array sel;
	df_array_init(&sel, sizeof(int32_t));
	(void)df_view_faces_selected_cells(&sel);

	df_item_set items;
	df_item_set_init(&items);
	df_hash seen;
	df_hash_init(&seen);

	const int32_t* indices = (const int32_t*)sel.p;
	for (size_t i = 0; i < sel.count; ++i)
	{
		const int32_t c = indices[i];
		if (c < 0 || (size_t)c >= cell_count)
		{
			continue;
		}
		const dd_string path = all_cells[c].shown.path;
		if (path.len == 0)
		{
			continue;
		}
		const uint64_t pkey = df_item_key(path);
		if (df_hash_get(&seen, pkey, NULL))
		{
			continue;
		}
		(void)df_hash_put(&seen, pkey, 1);
		make_item_for_path(s, path, &items);
	}

	df_frame_delete_items(&items);
	df_hash_free(&seen);
	df_item_set_free(&items);
	df_array_free(&sel);
}

void df_view_faces_select_all(df_view_state* s)
{
	if (df_view_faces_pane_now() == DF_FACE_PANE_FACES)
	{
		size_t cell_count = 0;
		(void)df_view_faces_cells(&cell_count);
		df_array all;
		df_array_init(&all, sizeof(int32_t));
		for (size_t i = 0; i < cell_count; ++i)
		{
			int32_t* slot = (int32_t*)df_array_push(&all);
			if (slot != NULL)
			{
				*slot = (int32_t)i;
			}
		}
		df_view_faces_select_cells(s, (dd_view_i32){(const int32_t*)all.p, all.count});
		df_array_free(&all);
		return;
	}

	size_t row_count = 0;
	const df_face_row* rows = df_view_faces_rows(&row_count);
	df_array all;
	df_array_init(&all, sizeof(int32_t));
	for (size_t i = 0; i < row_count; ++i)
	{
		if (rows[i].what != DF_FACE_ROW_SURNAME)
		{
			int32_t* slot = (int32_t*)df_array_push(&all);
			if (slot != NULL)
			{
				*slot = (int32_t)i;
			}
		}
	}
	df_view_faces_select_rows(s, (dd_view_i32){(const int32_t*)all.p, all.count});
	df_array_free(&all);
}

/* ---- Save names to files (docs/faces.md#10-saving-names-to-files) -------------------------------------------- */

static df_face_edits_entry* find_or_add_edits_entry(df_array* entries, df_hash* by_key, dd_string path)
{
	const uint64_t key = df_item_key(path);
	uint64_t idx = 0;
	if (df_hash_get(by_key, key, &idx))
	{
		return (df_face_edits_entry*)df_array_at(entries, (size_t)idx);
	}
	df_face_edits_entry* ent = (df_face_edits_entry*)df_array_push(entries);
	if (ent == NULL)
	{
		return NULL;
	}
	ent->path = path;
	df_face_name_edits_init(&ent->edits);
	if (df_hash_put(by_key, key, (uint64_t)(entries->count - 1)) != DD_OK)
	{
		df_array_remove(entries, entries->count - 1);
		return NULL;
	}
	return ent;
}

dd_status df_plan_person_rename(const df_faces_view_person* person, dd_string to, df_face_name_plan* plan)
{
	df_hash by_path;
	df_hash_init(&by_path);
	dd_status status = DD_OK;
	for (size_t i = 0; i < person->named.count; ++i)
	{
		const df_faces_shown* shown = df_array_at(&person->named, i);
		const dd_string from = shown->file_name_of_person;
		if (from.len == 0)
		{
			continue; /* A local reassignment is not a name in the file. */
		}
		df_face_edits_entry* entry = find_or_add_edits_entry(&plan->edits, &by_path, shown->path);
		if (entry == NULL)
		{
			status = DD_NO_MEMORY;
			break;
		}
		df_array* edits = &entry->edits.edits;
		size_t j = 0;
		for (; j < edits->count; ++j)
		{
			const df_face_name_edit* existing = df_array_at(edits, j);
			if (df_text_ieq(df_cs(existing->name), from))
			{
				break;
			}
		}
		if (j != edits->count)
		{
			continue;
		}
		df_face_name_edit* edit = df_array_push(edits);
		if (edit == NULL)
		{
			status = DD_NO_MEMORY;
			break;
		}
		if (from.len >= sizeof edit->name || to.len >= sizeof edit->to)
		{
			status = DD_TOO_LARGE;
			break;
		}
		edit->what = DF_FACE_EDIT_RENAME;
		(void)df_text_copy(dd_slice_of(edit->name, sizeof edit->name), from);
		(void)df_text_copy(dd_slice_of(edit->to, sizeof edit->to), to);
	}
	df_hash_free(&by_path);
	return status;
}

static void free_picture_marks_array(df_array* pics)
{
	df_picture_marks* items = (df_picture_marks*)pics->p;
	for (size_t i = 0; i < pics->count; ++i)
	{
		df_face_mark* marks = (df_face_mark*)items[i].marks.p;
		for (size_t j = 0; j < items[i].marks.count; ++j)
		{
			df_face_mark_free(&marks[j]);
		}
		df_array_free(&items[i].marks);
	}
	df_array_free(pics);
}

void df_face_name_plan_init(df_face_name_plan* plan)
{
	if (plan == NULL)
	{
		return;
	}
	memset(plan, 0, sizeof *plan);
	df_array_init(&plan->edits, sizeof(df_face_edits_entry));
}

void df_face_name_plan_free(df_face_name_plan* plan)
{
	if (plan == NULL)
	{
		return;
	}
	df_face_edits_entry* entries = (df_face_edits_entry*)plan->edits.p;
	for (size_t i = 0; i < plan->edits.count; ++i)
	{
		df_face_name_edits_free(&entries[i].edits);
	}
	df_array_free(&plan->edits);
	plan->named = 0;
	plan->removed = 0;
}

dd_status df_plan_name_writes(df_index_state* index, df_face_book* book, df_face_name_plan* out)
{
	df_face_name_plan_free(out);
	df_face_name_plan_init(out);

	const df_roster* roster = df_face_book_people(book);
	df_array by_path;
	df_array_init(&by_path, sizeof(df_picture_marks));
	(void)df_face_book_all_marks(book, &by_path);

	df_hash path_idx;
	df_hash_init(&path_idx);
	df_picture_marks* pm_list = (df_picture_marks*)by_path.p;
	for (size_t i = 0; i < by_path.count; ++i)
	{
		/* Only current, exact local detections supply writable picture regions. */
		size_t write = 0;
		df_face_mark* marks = (df_face_mark*)pm_list[i].marks.p;
		for (size_t j = 0; j < pm_list[i].marks.count; ++j)
		{
			if (marks[j].has_signature)
			{
				df_face_mark_free(&marks[j]);
			}
			else
			{
				if (write != j)
				{
					marks[write] = marks[j];
				}
				write++;
			}
		}
		pm_list[i].marks.count = write;
		(void)df_hash_put(&path_idx, df_item_key(pm_list[i].path), (uint64_t)i);
	}

	df_array signatures;
	df_array_init(&signatures, sizeof(df_signature_mark_entry));
	(void)df_face_book_all_signatures(book, &signatures);

	const df_face_store* store = df_face_search_store(index->faces);
	if (store != NULL && signatures.count > 0)
	{
		const uint32_t model_id = df_faces_model_id();
		const uint32_t runs = df_face_store_run_count(store);
		for (uint32_t r = 0; r < runs; ++r)
		{
			const df_picture_run* run = df_face_store_run(store, r);
			if (!df_picture_run_is_current(run) || run->model != model_id)
			{
				continue;
			}
			for (uint32_t i = 0; i < run->count; ++i)
			{
				const uint32_t f = run->first + i;
				const df_face_entry* entry = df_face_store_entry(store, f);
				if (!entry->has_hash)
				{
					continue;
				}
				const df_face_signature sig = df_face_store_signature(store, f);
				/* Binary search in sorted signatures. */
				const df_signature_mark_entry* sigs = (const df_signature_mark_entry*)signatures.p;
				size_t lo = 0;
				size_t hi = signatures.count;
				const df_signature_mark_entry* found = NULL;
				while (lo < hi)
				{
					const size_t mid = lo + (hi - lo) / 2;
					const int32_t cmp = df_face_signature_cmp(&sigs[mid].key, &sig);
					if (cmp < 0)
					{
						lo = mid + 1;
					}
					else if (cmp > 0)
					{
						hi = mid;
					}
					else
					{
						found = &sigs[mid];
						break;
					}
				}
				if (found == NULL || !found->has_mark)
				{
					continue;
				}
				uint64_t pidx = 0;
				df_picture_marks* pm = NULL;
				if (df_hash_get(&path_idx, df_item_key(df_interned_text(run->path)), &pidx))
				{
					pm = (df_picture_marks*)df_array_at(&by_path, (size_t)pidx);
				}
				else
				{
					pm = (df_picture_marks*)df_array_push(&by_path);
					if (pm != NULL)
					{
						pm->path = df_interned_text(run->path);
						df_array_init(&pm->marks, sizeof(df_face_mark));
						(void)df_hash_put(&path_idx, df_item_key(df_interned_text(run->path)),
						                  (uint64_t)(by_path.count - 1));
					}
				}
				if (pm != NULL)
				{
					df_face_mark* m = (df_face_mark*)df_array_push(&pm->marks);
					if (m != NULL)
					{
						df_face_mark_init(m);
						if (df_face_mark_copy(m, &found->mark) == DD_OK)
						{
							m->box = df_face_entry_bounds(entry);
							m->position = entry->position;
						}
					}
				}
			}
		}
	}
	df_face_store_release(store);

	for (size_t i = 0; i < signatures.count; ++i)
	{
		df_signature_mark_entry* se = (df_signature_mark_entry*)df_array_at(&signatures, i);
		df_face_mark_free(&se->mark);
	}
	df_array_free(&signatures);
	df_hash_free(&path_idx);

	df_hash plan_by_key;
	df_hash_init(&plan_by_key);

	pm_list = (df_picture_marks*)by_path.p;
	for (size_t i = 0; i < by_path.count; ++i)
	{
		const df_array* marks_arr = &pm_list[i].marks;
		if (marks_arr->count == 0)
		{
			continue;
		}
		df_index_file file;
		if (!df_index_state_find_item(index, pm_list[i].path, &file) || !file.has_metadata)
		{
			continue;
		}

		const ld_size stored = {(int32_t)file.metadata.width, (int32_t)file.metadata.height};
		df_array regions;
		df_array_init(&regions, sizeof(df_faces_named_region));
		(void)df_faces_unpack_regions(df_interned_text(file.metadata.face_regions), stored, file.metadata.orientation,
		                              &regions);

		df_array found_faces;
		df_array_init(&found_faces, sizeof(df_faces_found_face));
		const df_face_mark* marks = (const df_face_mark*)marks_arr->p;
		for (size_t m = 0; m < marks_arr->count; ++m)
		{
			df_faces_found_face* ff = (df_faces_found_face*)df_array_push(&found_faces);
			if (ff != NULL)
			{
				df_faces_found_face_init(ff);
				ff->box = marks[m].box;
			}
		}

		df_array matched;
		df_array_init(&matched, sizeof(int32_t));
		(void)df_faces_match_regions((df_faces_named_region_view){(const df_faces_named_region*)regions.p,
		                                                          regions.count},
		                             (df_faces_found_face_view){(const df_faces_found_face*)found_faces.p,
		                                                        found_faces.count},
		                             &matched);

		df_face_name_edits edits;
		df_face_name_edits_init(&edits);
		edits.stored = stored;
		edits.orientation = file.metadata.orientation;

		const df_faces_named_region* reg_p = (const df_faces_named_region*)regions.p;
		const int32_t* match_p = (const int32_t*)matched.p;
		for (size_t m = 0; m < marks_arr->count; ++m)
		{
			const df_face_mark* mark = &marks[m];
			dd_string current = {NULL, 0};
			for (size_t k = 0; k < regions.count && k < matched.count; ++k)
			{
				if (match_p[k] == (int32_t)m)
				{
					current = reg_p[k].name;
				}
			}
			if (df_face_mark_is_hidden(mark))
			{
				continue;
			}

			bool has_wanted = false;
			dd_string wanted = {NULL, 0};
			const df_kept_person* person = mark->person != 0 ? df_roster_person(roster, mark->person) : NULL;
			if (person != NULL)
			{
				has_wanted = true;
				wanted = person->name;
			}
			else if (current.len > 0)
			{
				const df_kept_person* named = df_roster_named(roster, current);
				if (named != NULL)
				{
					const uint32_t* rej = (const uint32_t*)mark->rejected.p;
					for (size_t ri = 0; ri < mark->rejected.count; ++ri)
					{
						if (rej[ri] == named->id)
						{
							has_wanted = true;
							wanted = (dd_string){NULL, 0};
							break;
						}
					}
				}
			}
			if (!has_wanted)
			{
				continue;
			}

			if (wanted.len > 0 && !df_text_ieq(current, wanted))
			{
				df_face_name_edit* ed = (df_face_name_edit*)df_array_push(&edits.edits);
				if (ed != NULL)
				{
					memset(ed, 0, sizeof(*ed));
					ed->what = DF_FACE_EDIT_NAME;
					ed->has_area = df_rectd_has_area(mark->box);
					ed->area = mark->box;
					(void)df_text_copy(dd_slice_of(ed->name, sizeof ed->name), wanted);
				}
				out->named++;
			}
			else if (wanted.len == 0 && current.len > 0)
			{
				df_face_name_edit* ed = (df_face_name_edit*)df_array_push(&edits.edits);
				if (ed != NULL)
				{
					memset(ed, 0, sizeof(*ed));
					ed->what = DF_FACE_EDIT_REMOVE;
					ed->has_area = df_rectd_has_area(mark->box);
					ed->area = mark->box;
					(void)df_text_copy(dd_slice_of(ed->name, sizeof ed->name), current);
				}
				out->removed++;
			}
		}

		if (edits.edits.count > 0)
		{
			df_face_edits_entry* ent = find_or_add_edits_entry(&out->edits, &plan_by_key, pm_list[i].path);
			if (ent != NULL)
			{
				ent->edits = edits;
			}
			else
			{
				df_face_name_edits_free(&edits);
			}
		}
		else
		{
			df_face_name_edits_free(&edits);
		}

		df_array_free(&matched);
		for (size_t fi = 0; fi < found_faces.count; ++fi)
		{
			df_faces_found_face_free((df_faces_found_face*)df_array_at(&found_faces, fi));
		}
		df_array_free(&found_faces);
		df_array_free(&regions);
	}

	df_hash_free(&plan_by_key);
	free_picture_marks_array(&by_path);
	df_roster_release(roster);
	return DD_OK;
}

typedef struct df_save_names_ctx
{
	df_view_state* view_state;
	df_face_name_plan* plan;
} df_save_names_ctx;

static int32_t cmp_plan_entry_path(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_face_edits_entry* ea = (const df_face_edits_entry*)a;
	const df_face_edits_entry* eb = (const df_face_edits_entry*)b;
	return txt_icmp(ea->path, eb->path);
}

static void on_save_names_confirm(void* raw_ctx, uint32_t button)
{
	df_save_names_ctx* c = (df_save_names_ctx*)raw_ctx;
	if (button == DF_DIALOG_OK)
	{
		const dd_string title = df_tt(DF_T_COMMAND_FACE_SAVE_NAMES);
		write_face_edits(c->view_state, &c->plan->edits, title, title);
	}
	df_face_name_plan_free(c->plan);
	dd_free(df_alloc(), c->plan, sizeof(*c->plan));
	dd_free(df_alloc(), c, sizeof(*c));
}

typedef struct df_save_names_payload
{
	df_view_state* view_state;
	df_face_name_plan* plan;
} df_save_names_payload;

static void append_save_names_rows(const df_face_name_plan* plan, dd_slice_u8 out)
{
	const size_t listed = plan->edits.count < DF_SAVE_NAMES_LISTED ? plan->edits.count : DF_SAVE_NAMES_LISTED;
	const df_face_edits_entry* entries = (const df_face_edits_entry*)plan->edits.p;
	for (size_t i = 0; i < listed; ++i)
	{
		char line[DF_LINE_CAP];
		line[0] = '\0';
		const df_face_name_edit* eds = (const df_face_name_edit*)entries[i].edits.edits.p;
		for (size_t j = 0; j < entries[i].edits.edits.count; ++j)
		{
			if (line[0] != '\0')
			{
				(void)df_text_append(dd_slice_of(line, sizeof line), df_cs(", "));
			}
			(void)df_text_append(dd_slice_of(line, sizeof line),
			                     df_cs(eds[j].what == DF_FACE_EDIT_REMOVE ? "\xE2\x88\x92 " : "+ "));
			(void)df_text_append(dd_slice_of(line, sizeof line), df_cs(eds[j].name));
		}
		if (i != 0)
		{
			(void)df_text_append(out, df_cs("\n"));
		}
		const dd_string fname = sys_path_file_name(entries[i].path);
		char row_buf[DF_LINE_CAP];
		(void)df_text_copy(dd_slice_of(row_buf, sizeof row_buf), fname);
		(void)df_text_append(dd_slice_of(row_buf, sizeof row_buf), df_cs(": "));
		(void)df_text_append(dd_slice_of(row_buf, sizeof row_buf), df_cs(line));
		(void)df_text_append(out, df_cs(row_buf));
	}
	if (plan->edits.count > listed)
	{
		char more_buf[128];
		const dd_string more = df_format_plural(DF_P_FACES_MORE_PICTURES_FMT, (int64_t)(plan->edits.count - listed), 0,
		                                        dd_slice_of(more_buf, sizeof more_buf));
		(void)df_text_append(out, df_cs("\n"));
		(void)df_text_append(out, more);
	}
}

static void save_names_planned_ui(dd_view_u8 payload)
{
	df_save_names_payload p;
	if (payload.len != sizeof p)
	{
		return;
	}
	memcpy(&p, payload.p, sizeof p);
	if (p.plan == NULL)
	{
		return;
	}
	if (p.plan->edits.count == 0)
	{
		df_face_name_plan_free(p.plan);
		dd_free(df_alloc(), p.plan, sizeof(*p.plan));
		(void)df_dialog_message(DF_ICON_PERSON, df_tt(DF_T_COMMAND_FACE_SAVE_NAMES), df_tt(DF_T_FACES_SAVE_NAMES_NONE),
		                        NULL, NULL);
		return;
	}

	(void)df_array_sort(&p.plan->edits, cmp_plan_entry_path, NULL);

	char pic_buf[128];
	char named_buf[128];
	char taken_buf[128];
	const dd_string pictures = df_format_plural(DF_P_FACES_PICTURES_FMT, (int64_t)p.plan->edits.count, 0,
	                                            dd_slice_of(pic_buf, sizeof pic_buf));
	const dd_string named = df_format_plural(DF_P_FACES_NAMED_FMT, (int64_t)p.plan->named, 0,
	                                         dd_slice_of(named_buf, sizeof named_buf));
	const dd_string taken_out = df_format_plural(DF_P_FACES_TAKEN_OUT_FMT, (int64_t)p.plan->removed, 0,
	                                             dd_slice_of(taken_buf, sizeof taken_buf));

	char summary_buf[DF_LINE_CAP];
	dd_string summary;
	if (p.plan->named > 0 && p.plan->removed > 0)
	{
		const df_fmt_arg args[3] = {df_arg_text(pictures), df_arg_text(named), df_arg_text(taken_out)};
		summary = df_format(df_tt(DF_T_FACES_SAVE_NAMES_PLAN_FMT), (df_fmt_args){args, 3},
		                    dd_slice_of(summary_buf, sizeof summary_buf));
	}
	else
	{
		summary = df_format2(df_tt(DF_T_FACES_SAVE_NAMES_PLAN_ONE_FMT), pictures, p.plan->named > 0 ? named : taken_out,
		                     dd_slice_of(summary_buf, sizeof summary_buf));
	}

	char body_buf[DF_MESSAGE_CAP];
	const dd_slice_u8 body = dd_slice_of(body_buf, sizeof body_buf);
	(void)df_text_copy(body, summary);
	(void)df_text_append(body, df_cs("\n\n"));
	append_save_names_rows(p.plan, body);

	df_save_names_ctx* c = (df_save_names_ctx*)dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		df_face_name_plan_free(p.plan);
		dd_free(df_alloc(), p.plan, sizeof(*p.plan));
		return;
	}
	c->view_state = p.view_state;
	c->plan = p.plan;

	if (df_dialog_confirm(DF_ICON_SAVE, df_tt(DF_T_COMMAND_FACE_SAVE_NAMES), df_cs(body_buf),
	                      df_tt(DF_T_COMMAND_FACE_SAVE_NAMES), on_save_names_confirm, c) != DD_OK)
	{
		df_face_name_plan_free(p.plan);
		dd_free(df_alloc(), p.plan, sizeof(*p.plan));
		dd_free(df_alloc(), c, sizeof(*c));
	}
}

/* A plan the window closed before taking: it goes back. */
static void discard_save_names_plan(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_save_names_payload p;
	if (payload.len != sizeof p)
	{
		return;
	}
	memcpy(&p, payload.p, sizeof p);
	if (p.plan != NULL)
	{
		df_face_name_plan_free(p.plan);
		dd_free(df_alloc(), p.plan, sizeof(*p.plan));
	}
}

static void save_names_worker(dd_view_u8 payload)
{
	df_save_names_payload p;
	if (payload.len != sizeof p)
	{
		return;
	}
	memcpy(&p, payload.p, sizeof p);
	p.plan = (df_face_name_plan*)dd_alloc(df_alloc(), sizeof(*p.plan));
	if (p.plan == NULL)
	{
		return;
	}
	df_face_name_plan_init(p.plan);
	(void)df_plan_name_writes(p.view_state->item_index, &p.view_state->item_index->faces->book, p.plan);
	if (df_ui_post_with_discard(save_names_planned_ui, DF_PAYLOAD(p), discard_save_names_plan) != DD_OK)
	{
		df_face_name_plan_free(p.plan);
		dd_free(df_alloc(), p.plan, sizeof(*p.plan));
	}
}

void df_view_faces_save_names(df_view_state* s)
{
	const df_save_names_payload p = {.view_state = s, .plan = NULL};
	/* plain data: refused only while closing or with the queue full, when the command can be chosen again */
	(void)df_async_post(DF_QUEUE_SIDEBAR, save_names_worker, DF_PAYLOAD(p));
}

/* ---- Export & Import CSV (docs/faces.md#65-saving-and-moving-the-face-book) ---------------------------------- */

typedef struct df_from_file_sig
{
	df_face_signature key;
	uint32_t person_id;
} df_from_file_sig;

static int32_t cmp_from_file_sig(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	return df_face_signature_cmp(&((const df_from_file_sig*)a)->key, &((const df_from_file_sig*)b)->key);
}

static int32_t cmp_sig_entry_key(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	return df_face_signature_cmp(&((const df_signature_mark_entry*)a)->key, &((const df_signature_mark_entry*)b)->key);
}

static bool u32_contains_sorted(const df_array* sorted, uint32_t val)
{
	return u32_binary_search(sorted, val);
}

static void free_signature_entries(df_array* signatures)
{
	for (size_t i = 0; i < signatures->count; ++i)
	{
		df_face_mark_free(&((df_signature_mark_entry*)df_array_at(signatures, i))->mark);
	}
	df_array_free(signatures);
}

/* Adds the faces named in files' metadata - the overview's named members, which the face book does not hold - to
   people and to signatures, which it keeps sorted by key, as the CSV carries them; counts in skipped each it cannot
   carry. DD_NO_MEMORY when an addition is refused, so the export fails rather than leave a decision out. */
static dd_status add_named_from_files(const df_overview* overview, const df_face_store* store, df_array* people,
                                      df_array* signatures, size_t* skipped)
{
	df_array from_files;
	df_array_init(&from_files, sizeof(df_from_file_sig));
	dd_status st = DD_OK;

	const df_face_person* ov_people = (const df_face_person*)overview->people.p;
	for (size_t pi = 0; pi < overview->people.count && st == DD_OK; ++pi)
	{
		uint32_t id = ov_people[pi].id;
		const df_person_member* conf = (const df_person_member*)ov_people[pi].confirmed.p;
		for (size_t mi = 0; mi < ov_people[pi].confirmed.count; ++mi)
		{
			if (conf[mi].kind != DF_MEMBER_NAMED)
			{
				continue;
			}
			if (!df_face_store_entry(store, conf[mi].face)->has_hash)
			{
				(*skipped)++;
				continue;
			}
			if (id == 0)
			{
				const df_kept_person* kp = (const df_kept_person*)people->p;
				for (size_t ki = 0; ki < people->count; ++ki)
				{
					if (df_text_ieq(kp[ki].name, ov_people[pi].name))
					{
						id = kp[ki].id;
						break;
					}
				}
			}
			if (id == 0)
			{
				const uint32_t last_id = people->count == 0 ? 0u : ((const df_kept_person*)df_array_last(people))->id;
				if (last_id == UINT32_MAX)
				{
					(*skipped)++;
					continue;
				}
				df_kept_person* np = (df_kept_person*)df_array_push(people);
				if (np == NULL)
				{
					st = DD_NO_MEMORY;
					break;
				}
				id = last_id + 1u;
				np->id = id;
				np->name = ov_people[pi].name;
			}
			df_from_file_sig* ff = (df_from_file_sig*)df_array_push(&from_files);
			if (ff == NULL)
			{
				st = DD_NO_MEMORY;
				break;
			}
			ff->key = df_face_store_signature(store, conf[mi].face);
			ff->person_id = id;
		}
	}
	if (st == DD_OK)
	{
		st = df_array_sort(&from_files, cmp_from_file_sig, NULL);
	}
	if (st == DD_OK)
	{
		st = df_array_sort(signatures, cmp_sig_entry_key, NULL);
	}

	size_t fi = 0;
	while (st == DD_OK && fi < from_files.count)
	{
		const df_from_file_sig* ffs = (const df_from_file_sig*)from_files.p;
		size_t fj = fi + 1;
		uint32_t merged_id = ffs[fi].person_id;
		while (fj < from_files.count && df_face_signature_eq(&ffs[fi].key, &ffs[fj].key))
		{
			if (ffs[fj].person_id != merged_id)
			{
				merged_id = 0;
			}
			fj++;
		}
		if (merged_id == 0)
		{
			(*skipped)++;
		}
		else
		{
			size_t lo = 0;
			size_t hi = signatures->count;
			df_signature_mark_entry* entry = NULL;
			while (lo < hi)
			{
				const size_t mid = lo + (hi - lo) / 2;
				df_signature_mark_entry* e = (df_signature_mark_entry*)df_array_at(signatures, mid);
				const int32_t cmp = df_face_signature_cmp(&e->key, &ffs[fi].key);
				if (cmp < 0)
				{
					lo = mid + 1;
				}
				else if (cmp > 0)
				{
					hi = mid;
				}
				else
				{
					entry = e;
					break;
				}
			}
			if (entry == NULL)
			{
				entry = (df_signature_mark_entry*)df_array_insert(signatures, lo);
				if (entry == NULL)
				{
					st = DD_NO_MEMORY;
					break;
				}
				entry->key = ffs[fi].key;
				entry->has_mark = true;
				df_face_mark_init(&entry->mark);
				entry->mark.person = merged_id;
			}
			else if (entry->mark.person == 0 && !df_face_mark_is_hidden(&entry->mark) &&
			         !u32_contains_sorted(&entry->mark.rejected, merged_id))
			{
				entry->has_mark = true;
				entry->mark.person = merged_id;
			}
		}
		fi = fj;
	}
	df_array_free(&from_files);
	return st;
}

bool df_export_face_book_now(df_view_state* s, dd_string path, dd_slice_u8 message)
{
	df_face_search* search = s->item_index->faces;
	df_face_search_bind_legacy_signatures(search);
	df_face_book* book = &search->book;
	const uint64_t generation = df_face_book_generation(book);
	size_t skipped = df_face_book_unportable_count(book);

	df_array people;
	df_array aliases;
	df_array signatures;
	df_array_init(&people, sizeof(df_kept_person));
	df_array_init(&aliases, sizeof(df_face_alias));
	df_array_init(&signatures, sizeof(df_signature_mark_entry));

	dd_status st = DD_NO_MEMORY;
	const df_roster* roster = df_face_book_people(book);
	if (roster != NULL)
	{
		st = df_array_copy(&people, &roster->people);
		if (st == DD_OK)
		{
			st = df_array_copy(&aliases, &roster->aliases);
		}
		df_roster_release(roster);
	}
	if (st == DD_OK)
	{
		st = df_face_book_all_signatures(book, &signatures);
	}

	/* The overview names the faces read from files' metadata: an export waits until it has caught up with the face
	   store and the book. */
	bool current = true;
	if (st == DD_OK)
	{
		const df_overview* overview = df_face_search_current_overview(search);
		const df_face_store* store = df_face_search_store(search);
		if (store != NULL)
		{
			current = overview != NULL && overview->store == store &&
			          overview->generation == df_face_store_generation(store) &&
			          overview->book_generation == generation;
			if (current)
			{
				st = add_named_from_files(overview, store, &people, &signatures, &skipped);
			}
		}
		df_overview_release(overview);
		df_face_store_release(store);
	}
	if (st == DD_OK && current && df_face_book_generation(book) != generation)
	{
		current = false;
	}

	bool ok = false;
	if (st == DD_OK && current)
	{
		const size_t people_count = people.count;
		const size_t marks_count = signatures.count;

		df_face_book snapshot;
		df_face_book_init(&snapshot);
		df_array no_marks;
		df_array_init(&no_marks, sizeof(df_picture_marks));
		/* A load that succeeds takes the arrays; one that fails leaves them, to be freed below. */
		st = df_face_book_load(&snapshot, &people, &aliases, &no_marks, &signatures);
		df_array csv;
		df_array_init(&csv, sizeof(uint8_t));
		if (st == DD_OK)
		{
			st = df_face_book_to_csv(&snapshot, &csv, NULL);
		}
		df_face_book_free(&snapshot);
		df_array_free(&no_marks);
		if (st == DD_OK)
		{
			char err_buf[DF_LINE_CAP];
			const dd_string err = df_save_file_replacing(path, (dd_view_u8){csv.p, csv.count}, false,
			                                             dd_slice_of(err_buf, sizeof err_buf));
			ok = (err.len == 0);
		}
		df_array_free(&csv);

		if (ok)
		{
			char ppl_buf[128];
			char dec_buf[128];
			const dd_string ppl = df_format_plural(DF_P_FACES_PEOPLE_FMT, (int64_t)people_count, 0,
			                                       dd_slice_of(ppl_buf, sizeof ppl_buf));
			const dd_string dec = df_format_plural(DF_P_FACES_DECISIONS_FMT, (int64_t)marks_count, 0,
			                                       dd_slice_of(dec_buf, sizeof dec_buf));
			const df_fmt_arg args[3] = {df_arg_text(ppl), df_arg_text(dec), df_arg_text(path)};
			(void)df_format(df_tt(DF_T_FACES_EXPORTED_FMT), (df_fmt_args){args, 3}, message);
			if (skipped > 0)
			{
				char sk_buf[DF_LINE_CAP];
				const df_fmt_arg sarg = df_arg_int((int64_t)skipped);
				const dd_string sk = df_format(df_tt(DF_T_FACES_EXPORT_SKIPPED_FMT), (df_fmt_args){&sarg, 1},
				                               dd_slice_of(sk_buf, sizeof sk_buf));
				(void)df_text_append(message, df_cs(" "));
				(void)df_text_append(message, sk);
			}
		}
	}
	df_array_free(&people);
	df_array_free(&aliases);
	free_signature_entries(&signatures);

	if (!ok)
	{
		if (st == DD_OK && !current)
		{
			(void)df_text_copy(message, df_tt(DF_T_FACES_EXPORT_WAIT));
		}
		else
		{
			(void)df_format1(df_tt(DF_T_FACES_EXPORT_FAILED_FMT), path, message);
		}
	}
	return ok;
}

bool df_import_face_book_now(df_view_state* s, dd_string path, dd_slice_u8 message)
{
	df_array text_bytes;
	df_array_init(&text_bytes, sizeof(uint8_t));
	const dd_status st = df_read_text_file(path, DF_MAX_FACE_BOOK_BYTES, &text_bytes);

	df_face_import_result result;
	memset(&result, 0, sizeof result);
	if (st != DD_OK || text_bytes.count == 0)
	{
		(void)df_text_copy(dd_slice_of(result.error, sizeof result.error), df_cs("the file could not be read"));
	}
	else
	{
		result = df_face_book_import_csv(&s->item_index->faces->book, (dd_string){text_bytes.p, text_bytes.count});
	}
	df_array_free(&text_bytes);

	if (result.ok)
	{
		char ppl_buf[128];
		char dec_buf[128];
		const dd_string ppl = df_format_plural(DF_P_FACES_PEOPLE_FMT,
		                                       (int64_t)(result.people_added + result.people_joined), 0,
		                                       dd_slice_of(ppl_buf, sizeof ppl_buf));
		const dd_string dec = df_format_plural(DF_P_FACES_DECISIONS_FMT, (int64_t)result.faces, 0,
		                                       dd_slice_of(dec_buf, sizeof dec_buf));
		const df_fmt_arg args[3] = {df_arg_text(ppl), df_arg_text(dec), df_arg_text(path)};
		(void)df_format(df_tt(DF_T_FACES_IMPORTED_FMT), (df_fmt_args){args, 3}, message);
	}
	else
	{
		(void)df_format2(df_tt(DF_T_FACES_IMPORT_FAILED_FMT), path, df_cs(result.error), message);
	}
	return result.ok;
}

/* The face book's export or import on DF_QUEUE_WORK, and then what it said, on its way to the UI thread. */
typedef struct df_book_io_task
{
	df_view_state* view_state;
	bool is_import;
	bool ok;
	char path[DF_PATH_CAP];
	char message[DF_MESSAGE_CAP];
} df_book_io_task;

static void book_io_release(void* block)
{
	dd_free(df_alloc(), block, sizeof(df_book_io_task));
}

static void show_book_io_result(bool is_import, bool ok, dd_string message)
{
	const uint32_t icon = !ok ? DF_ICON_ERROR : (is_import ? DF_ICON_IMPORT : DF_ICON_SAVE);
	const dd_string title = df_tt(is_import ? DF_T_COMMAND_FACE_IMPORT : DF_T_COMMAND_FACE_EXPORT);
	(void)df_dialog_message(icon, title, message, NULL, NULL);
}

static void book_io_done_ui(void* block)
{
	df_book_io_task* t = block;
	show_book_io_result(t->is_import, t->ok, df_cs(t->message));
	book_io_release(t);
}

static void book_io_task(void* block)
{
	df_book_io_task* t = block;
	const dd_slice_u8 message = dd_slice_of(t->message, sizeof t->message);
	t->ok = t->is_import ? df_import_face_book_now(t->view_state, df_cs(t->path), message)
	                     : df_export_face_book_now(t->view_state, df_cs(t->path), message);
	/* Refused once the main window has closed, with no one left to tell: the release frees the task. */
	(void)df_ui_post_owned(book_io_done_ui, t, book_io_release);
}

static void start_book_io(df_view_state* s, dd_string path, bool is_import)
{
	dd_status st = DD_TOO_LARGE;
	if (path.len < DF_PATH_CAP)
	{
		df_book_io_task* t = dd_alloc(df_alloc(), sizeof *t);
		st = DD_NO_MEMORY;
		if (t != NULL)
		{
			memset(t, 0, sizeof *t);
			t->view_state = s;
			t->is_import = is_import;
			(void)df_path_copy(dd_slice_of(t->path, sizeof t->path), path);
			st = df_async_post_owned(DF_QUEUE_WORK, book_io_task, t, book_io_release);
		}
	}
	if (st != DD_OK)
	{
		char buf[DF_MESSAGE_CAP];
		const dd_slice_u8 out = dd_slice_of(buf, sizeof buf);
		const dd_string message = is_import
		                              ? df_format2(df_tt(DF_T_FACES_IMPORT_FAILED_FMT), path, dd_status_name(st), out)
		                              : df_format1(df_tt(DF_T_FACES_EXPORT_FAILED_FMT), path, out);
		show_book_io_result(is_import, false, message);
	}
}

void df_export_face_book(df_view_state* s, dd_string path)
{
	start_book_io(s, path, false);
}

void df_import_face_book(df_view_state* s, dd_string path)
{
	start_book_io(s, path, true);
}

void df_view_faces_export_data(df_view_state* s)
{
	(void)s;
	ui_view* view = df_view_faces_ops.view();
	if (view == NULL || !df_frame_is_open())
	{
		return;
	}
	char docs_buf[DF_PATH_CAP];
	dd_string docs = {NULL, 0};
	(void)sys_known_folder_path(SYS_KNOWN_DOCUMENTS, dd_slice_of(docs_buf, sizeof docs_buf), &docs, NULL);

	const pf_file_filter filter = {df_tt(DF_T_FACES_DATA_FILES), df_cs("*.csv")};
	const pf_file_dialog dlg = {
		.kind = PF_DIALOG_SAVE,
		.flags = PF_DIALOG_OVERWRITE_PROMPT,
		.window = DF_WINDOW_MAIN,
		.view = view,
		.token = DF_POST_TOKEN_FACE_EXPORT_DIALOG,
		.generation = view->generation,
		.title = df_tt(DF_T_COMMAND_FACE_EXPORT),
		.folder = docs,
		.name = df_cs("Diffractor faces.csv"),
		.filters = {&filter, 1},
		.filter = 0,
		.extension = df_cs("csv"),
	};
	(void)pf_file_dialog_show(&dlg);
}

void df_view_faces_import_data(df_view_state* s)
{
	(void)s;
	ui_view* view = df_view_faces_ops.view();
	if (view == NULL || !df_frame_is_open())
	{
		return;
	}
	const pf_file_filter filter = {df_tt(DF_T_FACES_DATA_FILES), df_cs("*.csv")};
	const pf_file_dialog dlg = {
		.kind = PF_DIALOG_OPEN,
		.flags = 0,
		.window = DF_WINDOW_MAIN,
		.view = view,
		.token = DF_POST_TOKEN_FACE_IMPORT_DIALOG,
		.generation = view->generation,
		.title = df_tt(DF_T_COMMAND_FACE_IMPORT),
		.filters = {&filter, 1},
		.filter = 0,
	};
	(void)pf_file_dialog_show(&dlg);
}

bool df_view_faces_actions_handle_post(df_view_state* s, ui_view* view, const ui_posted* posted)
{
	if (posted == NULL || view == NULL)
	{
		return false;
	}
	if (posted->token != DF_POST_TOKEN_FACE_EXPORT_DIALOG && posted->token != DF_POST_TOKEN_FACE_IMPORT_DIALOG)
	{
		return false;
	}
	if (posted->generation != view->generation)
	{
		return true;
	}
	const pf_paths_block* block = pf_paths_check(posted->payload);
	if (block == NULL || (block->flags & PF_PATHS_CANCELLED) != 0 || pf_paths_count(block) == 0)
	{
		return true;
	}
	const dd_string path = pf_paths_at(block, 0);
	if (posted->token == DF_POST_TOKEN_FACE_EXPORT_DIALOG)
	{
		df_export_face_book(s, path);
	}
	else
	{
		df_import_face_book(s, path);
	}
	return true;
}

/* ---- Face search's progress ---------------------------------------------------------------------------------- */

void df_view_faces_update_status(const df_view_state* s)
{
	const df_face_search* faces = s->item_index->faces;
	const df_scan_progress progress = df_face_search_progress(faces);
	const uint32_t left = df_scan_progress_left(&progress);
	char text[DF_MESSAGE_CAP];
	text[0] = '\0';

	if (!df_face_search_is_enabled(faces))
	{
		(void)df_text_copy(dd_slice_of(text, sizeof text), df_tt(DF_T_FACE_SEARCH_OFF));
	}
	else if (df_face_search_is_paused(faces))
	{
		char el_buf[128];
		const dd_string el = count_read(faces, progress.eligible, dd_slice_of(el_buf, sizeof el_buf));
		const df_fmt_arg args[2] = {df_arg_int((int64_t)progress.done), df_arg_text(el)};
		(void)df_format(df_tt(DF_T_FACE_SEARCH_PAUSED_FMT), (df_fmt_args){args, 2}, dd_slice_of(text, sizeof text));
	}
	else if (progress.schedule_failed)
	{
		(void)df_text_copy(dd_slice_of(text, sizeof text), df_tt(DF_T_RESULT_FAILED));
	}
	else if (progress.eligible > 0 && left > 0)
	{
		char el_buf[128];
		char fc_buf[128];
		char eta_buf[128];
		const dd_string el = count_read(faces, progress.eligible, dd_slice_of(el_buf, sizeof el_buf));
		const dd_string fc = count_faces(df_face_search_faces_found(s->item_index->faces),
		                                 dd_slice_of(fc_buf, sizeof fc_buf));
		const dd_string eta = about_how_long(left, 0, progress.rate, dd_slice_of(eta_buf, sizeof eta_buf));
		const df_fmt_arg args[4] = {df_arg_int((int64_t)progress.done), df_arg_text(el), df_arg_text(fc),
		                            df_arg_text(eta)};
		(void)df_format(df_tt(DF_T_FACE_SEARCH_PROGRESS_FMT), (df_fmt_args){args, 4}, dd_slice_of(text, sizeof text));
	}
	else if (progress.eligible > 0)
	{
		char el_buf[128];
		char fc_buf[128];
		const dd_string el = count_read(faces, progress.eligible, dd_slice_of(el_buf, sizeof el_buf));
		const dd_string fc = count_faces(df_face_search_faces_found(s->item_index->faces),
		                                 dd_slice_of(fc_buf, sizeof fc_buf));
		(void)df_format2(df_tt(DF_T_FACE_SEARCH_DONE_FMT), el, fc, dd_slice_of(text, sizeof text));
	}
	else
	{
		(void)df_text_copy(dd_slice_of(text, sizeof text), df_tt(DF_T_FACES_READING));
	}

	const bool files = df_face_search_reads_videos(faces);
	if (progress.unreadable > 0)
	{
		char ubuf[128];
		const dd_string ustr = df_format_plural(files ? DF_P_FACE_SEARCH_UNREADABLE_FILES_FMT
		                                              : DF_P_FACE_SEARCH_UNREADABLE_FMT,
		                                        (int64_t)progress.unreadable, 0, dd_slice_of(ubuf, sizeof ubuf));
		(void)df_text_append(dd_slice_of(text, sizeof text), df_cs(" "));
		(void)df_text_append(dd_slice_of(text, sizeof text), ustr);
	}
	if (progress.waiting > 0)
	{
		char wbuf[128];
		const dd_string wstr = df_format_plural(files ? DF_P_FACE_SEARCH_WAITING_FILES_FMT
		                                              : DF_P_FACE_SEARCH_WAITING_FMT,
		                                        (int64_t)progress.waiting, 0, dd_slice_of(wbuf, sizeof wbuf));
		(void)df_text_append(dd_slice_of(text, sizeof text), df_cs(" "));
		(void)df_text_append(dd_slice_of(text, sizeof text), wstr);
	}
	if (df_face_search_is_enabled(faces) && df_face_search_is_grouping(faces))
	{
		(void)df_text_append(dd_slice_of(text, sizeof text), df_cs(" "));
		(void)df_text_append(dd_slice_of(text, sizeof text), df_tt(DF_T_FACES_UPDATING));
	}
	const df_book_keeping bk = df_face_search_book_state(faces);
	if (bk == DF_BOOK_KEEPING_SHARED)
	{
		(void)df_text_append(dd_slice_of(text, sizeof text), df_cs(" "));
		(void)df_text_append(dd_slice_of(text, sizeof text), df_tt(DF_T_FACES_READ_ONLY));
	}
	if (bk == DF_BOOK_KEEPING_UNSAVED)
	{
		(void)df_text_append(dd_slice_of(text, sizeof text), df_cs(" "));
		(void)df_text_append(dd_slice_of(text, sizeof text), df_tt(DF_T_FACES_NOT_SAVED_YET));
	}

	char book_text[DF_PATH_CAP];
	book_text[0] = '\0';
	switch (bk)
	{
	case DF_BOOK_KEEPING_KEPT:
	case DF_BOOK_KEEPING_OPENING:
		(void)df_format1(df_tt(DF_T_FACES_BOOK_KEPT_FMT), sys_path_folder(df_face_search_book_path(faces)),
		                 dd_slice_of(book_text, sizeof book_text));
		break;
	case DF_BOOK_KEEPING_UNSAVED:
		(void)df_text_copy(dd_slice_of(book_text, sizeof book_text), df_tt(DF_T_FACES_BOOK_UNSAVED));
		break;
	case DF_BOOK_KEEPING_SHARED:
		(void)df_text_copy(dd_slice_of(book_text, sizeof book_text), df_tt(DF_T_FACES_BOOK_SHARED));
		break;
	case DF_BOOK_KEEPING_MEMORY:
		(void)df_text_copy(dd_slice_of(book_text, sizeof book_text), df_tt(DF_T_FACES_BOOK_NOT_KEPT));
		break;
	}

	const bool is_on = df_face_search_is_enabled(faces);
	const bool is_paused = df_face_search_is_paused(faces);
	const df_text_id action = is_paused                  ? DF_T_FACE_SEARCH_RESUME
	                          : progress.schedule_failed ? DF_T_SCOPE_UNAVAILABLE_RETRY
	                                                     : DF_T_FACE_SEARCH_PAUSE;
	df_view_faces_set_panel_progress(df_cs(text), df_face_search_reads_photos(faces),
	                                 df_face_search_reads_videos(faces),
	                                 is_on && (is_paused || progress.schedule_failed || left > 0), action,
	                                 df_cs(book_text), df_face_search_can_change_book(faces));
}

/* ---- Turning face search on and off (docs/faces.md#31-turning-it-on-and-off) -------------------------------- */

typedef struct df_turn_on_ctx
{
	df_view_state* view_state;
	bool photos;
	bool videos;
	bool paused;
	df_face_bool_fn* done;
	void* user_ctx;
} df_turn_on_ctx;

static void on_turn_on_confirm(void* raw_ctx, uint32_t button)
{
	df_turn_on_ctx* c = raw_ctx;
	bool ok = false;
	if (button == DF_DIALOG_OK || button == DF_DIALOG_RETRY)
	{
		df_face_search* faces = c->view_state->item_index->faces;
		if (df_face_search_is_paused(faces) != c->paused)
		{
			df_face_search_pause(faces, c->paused);
		}
		df_face_search_turn_on(faces, c->photos, c->videos);
		ok = df_face_search_is_enabled(faces);
		df_settings* st = df_setting();
		st->faces.photos = ok && c->photos;
		st->faces.videos = ok && c->videos;
		st->faces.paused = ok && c->paused;
		df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE | DF_VIEW_INVALID_SIDEBAR |
		                         DF_VIEW_INVALID_COMMAND_STATE);

		if (!ok)
		{
			const df_dialog_spec spec = {
				.title = df_tt(DF_T_FACE_SCAN),
				.icon = DF_ICON_ERROR,
				.text = df_tt(DF_T_FACE_SEARCH_START_FAILED),
				.buttons = {DF_DIALOG_RETRY, DF_DIALOG_CANCEL, 0, 0},
				.button_text = {df_tt(DF_T_SCOPE_UNAVAILABLE_RETRY), df_tt(DF_T_BUTTON_CANCEL)},
				.default_button = DF_DIALOG_CANCEL,
			};
			if (df_dialog_show(&spec, on_turn_on_confirm, c) == DD_OK)
			{
				return;
			}
		}
	}
	df_face_bool_fn* done = c->done;
	void* user_ctx = c->user_ctx;
	dd_free(df_alloc(), c, sizeof(*c));
	if (done != NULL)
	{
		done(user_ctx, ok);
	}
}

void df_turn_on_face_search(df_view_state* s, bool photos, bool videos, df_face_bool_fn* done, void* ctx)
{
	df_face_search* faces = s->item_index->faces;
	if (!photos && !videos)
	{
		df_turn_off_face_search(s);
		if (done != NULL)
		{
			done(ctx, true);
		}
		return;
	}

	df_turn_on_ctx* c = dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_FACE_SCAN), df_tt(DF_T_RESULT_FAILED), NULL, NULL);
		if (done != NULL)
		{
			done(ctx, false);
		}
		return;
	}
	c->view_state = s;
	c->photos = photos;
	c->videos = videos;
	c->paused = df_face_search_is_enabled(faces) && df_face_search_is_paused(faces);
	c->done = done;
	c->user_ctx = ctx;

	const bool adds_photos = photos && !df_face_search_reads_photos(faces);
	const bool adds_videos = videos && !df_face_search_reads_videos(faces);
	if (!adds_photos && !adds_videos)
	{
		on_turn_on_confirm(c, DF_DIALOG_OK);
		return;
	}

	const df_index_statistic* stats = &s->item_index->stats;
	const uint32_t picture_count = adds_photos ? (uint32_t)df_max_i32(0, stats->picture_item_count) : 0u;
	const uint32_t video_count = adds_videos ? (uint32_t)df_max_i32(0, stats->video_item_count) : 0u;

	char pic_buf[128];
	char vid_buf[128];
	char eta_buf[128];
	const dd_string pictures = df_format_plural(DF_P_FACES_PICTURES_FMT, (int64_t)picture_count, 0,
	                                            dd_slice_of(pic_buf, sizeof pic_buf));
	const dd_string videos_counted = df_format_plural(DF_P_FACES_VIDEOS_FMT, (int64_t)video_count, 0,
	                                                  dd_slice_of(vid_buf, sizeof vid_buf));
	const dd_string how_long = about_how_long(picture_count, video_count, 0.0, dd_slice_of(eta_buf, sizeof eta_buf));

	const bool mention_photos = adds_photos && (picture_count > 0 || video_count == 0);
	const bool mention_videos = adds_videos && (video_count > 0 || picture_count == 0);

	char read_buf[DF_LINE_CAP];
	dd_string read;
	if (!mention_videos)
	{
		read = df_format2(df_tt(DF_T_FACE_SEARCH_READ_FMT), pictures, how_long, dd_slice_of(read_buf, sizeof read_buf));
	}
	else if (!mention_photos)
	{
		read = df_format2(df_tt(DF_T_FACE_SEARCH_READ_VIDEOS_FMT), videos_counted, how_long,
		                  dd_slice_of(read_buf, sizeof read_buf));
	}
	else
	{
		const df_fmt_arg args[3] = {df_arg_text(pictures), df_arg_text(videos_counted), df_arg_text(how_long)};
		read = df_format(df_tt(DF_T_FACE_SEARCH_READ_BOTH_FMT), (df_fmt_args){args, 3},
		                 dd_slice_of(read_buf, sizeof read_buf));
	}

	const dd_string local = df_tt(DF_T_FACE_SEARCH_LOCAL);
	const dd_string kept = df_tt(DF_T_FACE_SEARCH_KEPT);
	char body[DF_MESSAGE_CAP];
	snprintf(body, sizeof body, "%.*s\n\n%.*s\n\n%.*s", (int)local.len, (const char*)local.p, (int)read.len,
	         (const char*)read.p, (int)kept.len, (const char*)kept.p);

	if (df_dialog_confirm(DF_ICON_PERSON, df_tt(DF_T_FACE_SCAN), df_cs(body), df_tt(DF_T_FACE_SCAN), on_turn_on_confirm,
	                      c) != DD_OK)
	{
		on_turn_on_confirm(c, DF_DIALOG_CANCEL);
	}
}

void df_turn_off_face_search(df_view_state* s)
{
	df_settings* st = df_setting();
	st->faces.photos = false;
	st->faces.videos = false;
	df_face_search_turn_off(s->item_index->faces);
	df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE | DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_COMMAND_STATE);
}

void df_pause_face_search(df_view_state* s, bool paused)
{
	df_setting()->faces.paused = paused;
	df_face_search_pause(s->item_index->faces, paused);
	df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE | DF_VIEW_INVALID_SIDEBAR);
}

typedef struct df_delete_faces_ctx
{
	df_face_deletion request;
	df_view_state* view_state;
	df_face_bool_fn* done;
	void* user_ctx;
} df_delete_faces_ctx;

static const ui_form_field df_delete_faces_fields[] = {
	{.label = DF_T_FACE_SEARCH_FORGET, .type = UI_TYPE_BOOL, .at = offsetof(df_delete_faces_ctx, request.forget)},
};

static void finish_delete_face_data(df_delete_faces_ctx* c, bool ok)
{
	df_face_bool_fn* done = c->done;
	void* user_ctx = c->user_ctx;
	dd_free(df_alloc(), c, sizeof(*c));
	if (done != NULL)
	{
		done(user_ctx, ok);
	}
}

static void start_delete_face_data(df_delete_faces_ctx* c);

static void show_delete_faces_failure(void)
{
	/* Best effort if even the confirmation, progress or retry dialog could not be shown. */
	(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_FACE_SEARCH_DELETE), df_tt(DF_T_RESULT_FAILED), NULL, NULL);
}

static void on_retry_delete_faces(void* raw_ctx, uint32_t button)
{
	df_delete_faces_ctx* c = (df_delete_faces_ctx*)raw_ctx;
	df_face_search* faces = c->view_state->item_index->faces;
	if (c->request.session == df_face_search_session(faces))
	{
		if (button == DF_DIALOG_RETRY && df_face_search_can_change_book(faces) &&
		    (!c->request.forget || c->request.book_generation == df_face_book_generation(&faces->book)))
		{
			start_delete_face_data(c);
			return;
		}
		/* The failed attempt stopped the scan, but did not change the user's settings. */
		const df_settings* st = df_setting();
		if (st->faces.photos || st->faces.videos)
		{
			df_face_search_turn_on(faces, st->faces.photos, st->faces.videos);
			if (!df_face_search_is_enabled(faces))
			{
				/* The queue could still be full. Do not leave search looking enabled. */
				df_turn_off_face_search(c->view_state);
			}
		}
	}
	finish_delete_face_data(c, false);
}

static void on_face_data_deleted(df_ui_parcel* parcel)
{
	df_delete_faces_ctx* c = (df_delete_faces_ctx*)(df_face_deletion*)parcel;
	df_face_search* faces = c->view_state->item_index->faces;
	df_dialog_status_close();
	if (c->request.session != df_face_search_session(faces))
	{
		show_delete_faces_failure();
		finish_delete_face_data(c, false);
		return;
	}
	if (!c->request.deleted)
	{
		const df_dialog_spec spec = {
			.title = df_tt(DF_T_FACE_SEARCH_DELETE),
			.icon = DF_ICON_ERROR,
			.text = df_tt(DF_T_ERROR_INDEX_DATABASE_FAILED),
			.buttons = {DF_DIALOG_RETRY, DF_DIALOG_CANCEL, 0, 0},
			.button_text = {df_tt(DF_T_SCOPE_UNAVAILABLE_RETRY), df_tt(DF_T_BUTTON_CANCEL)},
			.default_button = DF_DIALOG_CANCEL,
		};
		if (df_dialog_show(&spec, on_retry_delete_faces, c) != DD_OK)
		{
			show_delete_faces_failure();
			on_retry_delete_faces(c, DF_DIALOG_CANCEL);
		}
		return;
	}

	df_settings* st = df_setting();
	st->faces.photos = false;
	st->faces.videos = false;
	st->faces.paused = false;
	df_frame_invalidate_view(DF_VIEW_INVALID_OPTIONS_SAVE | DF_VIEW_INVALID_SIDEBAR | DF_VIEW_INVALID_COMMAND_STATE);
	if (c->request.forget && !c->request.forgotten)
	{
		const df_book_keeping keeping = df_face_search_book_state(faces);
		const dd_string reason = keeping == DF_BOOK_KEEPING_UNSAVED  ? df_tt(DF_T_FACES_BOOK_UNSAVED)
		                         : keeping == DF_BOOK_KEEPING_MEMORY ? df_tt(DF_T_FACES_BOOK_NOT_KEPT)
		                         : c->request.book_generation != df_face_book_generation(&faces->book)
		                             ? df_tt(DF_T_FACES_COMBINE_CHANGED)
		                             : df_tt(DF_T_RESULT_FAILED);
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_FACES_FORGET_TITLE), reason, NULL, NULL);
		finish_delete_face_data(c, false);
		return;
	}
	finish_delete_face_data(c, true);
}

static void start_delete_face_data(df_delete_faces_ctx* c)
{
	if (df_dialog_status_show(DF_ICON_DEL, df_tt(DF_T_FACE_SEARCH_DELETE), false, NULL, NULL) != DD_OK)
	{
		show_delete_faces_failure();
		on_retry_delete_faces(c, DF_DIALOG_CANCEL);
		return;
	}
	df_face_search_delete_data(c->view_state->item_index->faces, &c->request, on_face_data_deleted);
}

static void on_forget_book_confirm(void* raw_ctx, uint32_t button)
{
	df_delete_faces_ctx* c = (df_delete_faces_ctx*)raw_ctx;
	if (button == DF_DIALOG_CUSTOM1)
	{
		start_delete_face_data(c);
		return;
	}
	finish_delete_face_data(c, false);
}

static void on_delete_faces_dialog(void* raw_ctx, uint32_t button)
{
	df_delete_faces_ctx* c = (df_delete_faces_ctx*)raw_ctx;
	if (button != DF_DIALOG_CUSTOM1)
	{
		finish_delete_face_data(c, false);
		return;
	}

	if (!c->request.forget)
	{
		start_delete_face_data(c);
		return;
	}
	df_face_book* book = &c->view_state->item_index->faces->book;
	c->request.book_generation = df_face_book_generation(book);
	const df_roster* roster = df_face_book_people(book);
	if (roster == NULL)
	{
		show_delete_faces_failure();
		finish_delete_face_data(c, false);
		return;
	}
	const size_t people = roster->people.count;
	df_roster_release(roster);
	const size_t decisions = df_face_book_mark_count(book);

	if (people > 0 || decisions > 0)
	{
		char ppl_buf[128];
		char dec_buf[128];
		const dd_string ppl = df_format_plural(DF_P_FACES_PEOPLE_FMT, (int64_t)people, 0,
		                                       dd_slice_of(ppl_buf, sizeof ppl_buf));
		const dd_string dec = df_format_plural(DF_P_FACES_DECISIONS_FMT, (int64_t)decisions, 0,
		                                       dd_slice_of(dec_buf, sizeof dec_buf));
		char what_buf[DF_MESSAGE_CAP];
		const dd_string what = df_format2(df_tt(DF_T_FACES_FORGET_FMT), ppl, dec,
		                                  dd_slice_of(what_buf, sizeof what_buf));

		const df_dialog_spec spec = {
			.title = df_tt(DF_T_FACES_FORGET_TITLE),
			.icon = DF_ICON_DEL,
			.text = what,
			.buttons = {DF_DIALOG_CUSTOM1, DF_DIALOG_CANCEL, 0, 0},
			.button_text = {df_tt(DF_T_FACES_FORGET), {NULL, 0}, {NULL, 0}, {NULL, 0}},
			.default_button = DF_DIALOG_CANCEL,
		};
		if (df_dialog_show(&spec, on_forget_book_confirm, c) != DD_OK)
		{
			show_delete_faces_failure();
			finish_delete_face_data(c, false);
		}
		return;
	}

	start_delete_face_data(c);
}

void df_delete_face_data(df_view_state* s, df_face_bool_fn* done, void* ctx)
{
	df_face_search* faces = s->item_index->faces;
	if (!df_face_search_can_change_book(faces))
	{
		if (done != NULL)
		{
			done(ctx, false);
		}
		return;
	}

	df_delete_faces_ctx* c = (df_delete_faces_ctx*)dd_alloc(df_alloc(), sizeof(*c));
	if (c == NULL)
	{
		show_delete_faces_failure();
		if (done != NULL)
		{
			done(ctx, false);
		}
		return;
	}
	memset(c, 0, sizeof(*c));
	c->view_state = s;
	c->done = done;
	c->user_ctx = ctx;

	const df_dialog_spec spec = {
		.title = df_tt(DF_T_FACE_SEARCH_DELETE),
		.icon = DF_ICON_DEL,
		.text = df_tt(DF_T_FACE_SEARCH_DELETE_ALL),
		.form_fields = df_delete_faces_fields,
		.form_field_count = 1,
		.form_struct = c,
		.buttons = {DF_DIALOG_CUSTOM1, DF_DIALOG_CANCEL, 0, 0},
		.button_text = {df_tt(DF_T_BUTTON_DELETE), {NULL, 0}, {NULL, 0}, {NULL, 0}},
		.default_button = DF_DIALOG_CANCEL,
	};
	if (df_dialog_show(&spec, on_delete_faces_dialog, c) != DD_OK)
	{
		show_delete_faces_failure();
		finish_delete_face_data(c, false);
	}
}

/* ---- Selection labels ---------------------------------------------------------------------------------------- */

void df_view_faces_update_selection(const df_view_state* s)
{
	state.confirm_label[0] = '\0';
	state.remove_label[0] = '\0';
	state.delete_label[0] = '\0';
	(void)df_text_copy(dd_slice_of(state.selection_detail, sizeof state.selection_detail),
	                   df_tt(DF_T_FACES_REVIEW_HINT));

	if (df_view_faces_faces_targeted())
	{
		size_t cell_count = 0;
		const df_face_cell* all_cells = df_view_faces_cells(&cell_count);
		df_array sel;
		df_array_init(&sel, sizeof(int32_t));
		(void)df_view_faces_selected_cells(&sel);

		(void)df_format_plural(DF_P_FACES_SELECTED_FMT, (int64_t)sel.count, 0,
		                       dd_slice_of(state.selection_title, sizeof state.selection_title));
		const dd_string review_person = df_view_faces_review_person();
		if (review_person.len > 0)
		{
			(void)df_format1(df_tt(DF_T_FACES_CONFIRM_PERSON_FMT), review_person,
			                 dd_slice_of(state.confirm_label, sizeof state.confirm_label));
			(void)df_format1(df_tt(DF_T_FACES_NOT_PERSON_FMT), review_person,
			                 dd_slice_of(state.remove_label, sizeof state.remove_label));
		}

		size_t photos = 0;
		size_t videos = 0;
		df_hash files;
		df_hash_init(&files);
		const int32_t* indices = (const int32_t*)sel.p;
		for (size_t i = 0; i < sel.count; ++i)
		{
			const int32_t c = indices[i];
			if (c < 0 || (size_t)c >= cell_count)
			{
				continue;
			}
			const df_faces_shown* shown = &all_cells[c].shown;
			if (shown->path.len == 0)
			{
				continue;
			}
			const uint64_t pkey = df_item_key(shown->path);
			if (df_hash_get(&files, pkey, NULL))
			{
				continue;
			}
			(void)df_hash_put(&files, pkey, 1);
			if (shown->has_frame_ms)
			{
				videos++;
			}
			else
			{
				photos++;
			}
		}
		df_hash_free(&files);
		df_array_free(&sel);

		if (photos + videos > 0)
		{
			const df_plural_id deletes = videos == 0   ? DF_P_FACES_DELETE_PICTURES_FMT
			                             : photos == 0 ? DF_P_FACES_DELETE_VIDEOS_FMT
			                                           : DF_P_FACES_DELETE_ITEMS_FMT;
			(void)df_format_plural(deletes, (int64_t)(photos + videos), 0,
			                       dd_slice_of(state.delete_label, sizeof state.delete_label));
		}
	}
	else
	{
		(void)df_text_copy(dd_slice_of(state.selection_title, sizeof state.selection_title),
		                   df_view_faces_faces_title());
		df_array rows;
		df_array_init(&rows, sizeof(int32_t));
		(void)df_view_faces_selected_rows(&rows);
		size_t row_count = 0;
		const df_face_row* all_rows = df_view_faces_rows(&row_count);
		if (rows.count == 1)
		{
			const int32_t r = *(const int32_t*)df_array_at(&rows, 0);
			if (r >= 0 && (size_t)r < row_count && all_rows[r].what == DF_FACE_ROW_FILE_PERSON)
			{
				(void)df_text_copy(dd_slice_of(state.selection_detail, sizeof state.selection_detail),
				                   df_tt(DF_T_FACES_FILE_PERSON_HINT));
			}
		}
		df_array_free(&rows);
	}

	df_view_faces_set_selection_labels(df_cs(state.selection_title), df_cs(state.selection_detail),
	                                   df_cs(state.confirm_label), df_cs(state.remove_label),
	                                   df_cs(state.delete_label));

	if (state.has_placement_edit && !df_view_faces_can_undo_placement(s))
	{
		free_placement_edit();
		df_array_clear(&state.before_placement);
	}
}

void df_view_faces_actions_reset(void)
{
	if (state.nf_open)
	{
		nf_cancel();
	}
	for (size_t i = 0; i < state.face_tile_count; ++i)
	{
		df_image_release(state.face_tiles[i].image);
	}
	free_placement_edit();
	df_array_free(&state.before_placement);
	memset(&state, 0, sizeof state);
}

void df_view_faces_actions_forget_model(const df_view_state* s)
{
	if (state.nf_view_state != s)
	{
		return;
	}
	if (state.nf_open)
	{
		nf_cancel();
	}
	state.nf_view_state = NULL;
}

bool df_make_person_picker_for_test(df_view_state* s, const df_person_word* collection, size_t collection_count,
                                    dd_view_string likely, dd_string recent, dd_string folder_name,
                                    df_person_picker_test_result* out)
{
	(void)s;
	if (out == NULL)
	{
		return false;
	}
	memset(out, 0, sizeof *out);

	df_array ranked;
	df_array_init(&ranked, sizeof(df_ranked_candidate));
	for (size_t i = 0; i < collection_count; ++i)
	{
		size_t rank = likely.len + 1 + (recent.len > 0 ? 1 : 0);
		for (size_t li = 0; li < likely.len; ++li)
		{
			if (df_text_ieq(likely.p[li], collection[i].text))
			{
				rank = li;
				break;
			}
		}
		if (rank > likely.len && folder_name.len > 0 && df_text_ieq(folder_name, collection[i].text))
		{
			rank = likely.len;
		}
		else if (rank > likely.len + 1 && recent.len > 0 && df_text_ieq(recent, collection[i].text))
		{
			rank = likely.len + 1;
		}
		df_ranked_candidate* rc = (df_ranked_candidate*)df_array_push(&ranked);
		if (rc != NULL)
		{
			rc->text = df_intern(collection[i].text);
			rc->occurrences = (int32_t)collection[i].occurrences;
			rc->rank = rank;
			rc->orig_index = i;
		}
	}
	(void)df_array_sort(&ranked, cmp_ranked_candidate, NULL);

	const df_ranked_candidate* rcs = (const df_ranked_candidate*)ranked.p;
	for (size_t i = 0; i < ranked.count && out->count < 32; ++i)
	{
		out->names[out->count++] = rcs[i].text;
	}
	df_array_free(&ranked);

	dd_string first_label = out->count > 0 ? out->names[0] : df_string_empty();
	if (folder_name.len > 0)
	{
		bool already = false;
		for (size_t i = 0; i < out->count; ++i)
		{
			if (df_text_ieq(out->names[i], folder_name))
			{
				already = true;
				break;
			}
		}
		if (!already)
		{
			size_t after = 0;
			while (after < out->count)
			{
				bool is_likely = false;
				for (size_t li = 0; li < likely.len; ++li)
				{
					if (df_text_ieq(out->names[after], likely.p[li]))
					{
						is_likely = true;
						break;
					}
				}
				if (!is_likely)
				{
					break;
				}
				++after;
			}
			const size_t limit = out->count < 32 ? out->count : 31;
			for (size_t j = limit; j > after; --j)
			{
				out->names[j] = out->names[j - 1];
			}
			out->names[after] = df_intern(folder_name);
			if (out->count < 32)
			{
				out->count++;
			}
			if (after == 0)
			{
				uint8_t lbuf[DF_LINE_CAP];
				first_label = df_intern(
					df_format1(df_tt(DF_T_FACES_NEW_PERSON_FMT), folder_name, dd_slice_of(lbuf, sizeof lbuf)));
			}
		}
	}

	out->first_label = first_label;
	out->auto_select_first = (out->count > 0 && likely.len > 0 && df_text_ieq(out->names[0], likely.p[0]));
	return true;
}
