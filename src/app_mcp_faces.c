// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The agent tools over faces (app_mcp.h): faces_state reads face search, the face book, the Faces view's
// people and the faces on the selected page, and the faces on a picture the window shows, each with where it is as
// ui_input's `point at` takes it, so a session can review faces as a user does; faces_select selects people
// and faces in the Faces view; and faces_data saves the face book to a CSV file or reads one into it.

#include "app_mcp.h"

#include "app.h"
#include "app_commands.h"
#include "files.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/json.h"
#include "libdesktop/ui/snapshot.h"
#include "libdesktop/ui/window.h"
#include "model.h"
#include "model_display.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_items.h"
#include "view_faces.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	DF_FACES_CAUGHT_UP_QUIET_MS = 50,
	DF_FACES_CAUGHT_UP_TIMEOUT_MS = 5000,
	/* Face search publishes what it read in batches, so it must stay settled a moment to have finished. */
	DF_FACES_SETTLE_QUIET_MS = 500
};

static bool faces_caught_up(void* ctx)
{
	(void)ctx;
	df_view_state* vs = df_view_state_instance();
	if (!df_mcp_window_caught_up() || !df_face_search_is_settled(vs->item_index->faces))
	{
		return false;
	}
	return vs->view_mode != DF_VIEW_TYPE_FACES || df_view_faces_is_current(vs);
}

/* Computes window extent in dips from the window's client and bar views. */
static ld_sizef window_dip_extent(void)
{
	ui_window* w = df_frame_window();
	if (w == NULL)
	{
		return (ld_sizef){0.0f, 0.0f};
	}
	float max_x = 0.0f;
	float max_y = 0.0f;
	const uint32_t slots[] = {DF_SLOT_TITLE, DF_SLOT_STATUS, DF_SLOT_SIDEBAR,
	                          DF_SLOT_STRIP, DF_SLOT_CLIENT, DF_SLOT_TOOLS};
	for (size_t i = 0; i < sizeof slots / sizeof slots[0]; ++i)
	{
		const ui_view* v = ui_window_view(w, slots[i]);
		if (v != NULL)
		{
			const float rx = v->bounds.x + v->bounds.width;
			const float by = v->bounds.y + v->bounds.height;
			if (rx > max_x)
			{
				max_x = rx;
			}
			if (by > max_y)
			{
				max_y = by;
			}
		}
	}
	return (ld_sizef){max_x, max_y};
}

static bool window_fraction(ld_pointf view_point, df_pointd* out)
{
	ui_window* w = df_frame_window();
	const ui_view* client = w != NULL ? ui_window_view(w, DF_SLOT_CLIENT) : NULL;
	const ld_sizef extent = window_dip_extent();
	if (client == NULL || extent.width <= 0.0f || extent.height <= 0.0f)
	{
		return false;
	}
	const double fx = (double)(client->bounds.x + view_point.x) / (double)extent.width;
	const double fy = (double)(client->bounds.y + view_point.y) / (double)extent.height;
	if (fx < 0.0 || fy < 0.0 || fx > 1.0 || fy > 1.0)
	{
		return false;
	}
	out->x = fx;
	out->y = fy;
	return true;
}

static void write_at(txt_json_writer* json, ld_rectf bounds)
{
	txt_json_writer_key(json, df_cs("at"));
	df_pointd at;
	const ld_pointf center = {bounds.x + bounds.width * 0.5f, bounds.y + bounds.height * 0.5f};
	if (bounds.width <= 0.0f || bounds.height <= 0.0f || !window_fraction(center, &at))
	{
		txt_json_writer_null(json);
		return;
	}
	txt_json_writer_array(json);
	txt_json_writer_number(json, round(at.x * 10000.0) / 10000.0);
	txt_json_writer_number(json, round(at.y * 10000.0) / 10000.0);
	txt_json_writer_end_array(json);
}

static void write_box(txt_json_writer* json, ld_rectf bounds)
{
	txt_json_writer_key(json, df_cs("box"));
	df_pointd tl;
	df_pointd br;
	if (bounds.width <= 0.0f || bounds.height <= 0.0f || !window_fraction((ld_pointf){bounds.x, bounds.y}, &tl) ||
	    !window_fraction((ld_pointf){bounds.x + bounds.width, bounds.y + bounds.height}, &br))
	{
		txt_json_writer_null(json);
		return;
	}
	txt_json_writer_array(json);
	txt_json_writer_number(json, round(tl.x * 10000.0) / 10000.0);
	txt_json_writer_number(json, round(tl.y * 10000.0) / 10000.0);
	txt_json_writer_number(json, round(br.x * 10000.0) / 10000.0);
	txt_json_writer_number(json, round(br.y * 10000.0) / 10000.0);
	txt_json_writer_end_array(json);
}

static dd_string row_kind_name(df_face_row_kind kind)
{
	switch (kind)
	{
	case DF_FACE_ROW_PERSON: return df_cs("person");
	case DF_FACE_ROW_FILE_PERSON: return df_cs("file_person");
	case DF_FACE_ROW_HIDDEN_FACES: return df_cs("hidden");
	case DF_FACE_ROW_SURNAME: return df_cs("surname");
	case DF_FACE_ROW_UNKNOWN: return df_cs("unknown");
	}
	return df_string_empty();
}

static dd_string member_name(df_member_kind kind)
{
	switch (kind)
	{
	case DF_MEMBER_CONFIRMED: return df_cs("confirmed");
	case DF_MEMBER_NAMED: return df_cs("named");
	case DF_MEMBER_SUGGESTED: return df_cs("suggested");
	case DF_MEMBER_UNKNOWN: return df_cs("unknown");
	}
	return df_string_empty();
}

static dd_string keeping_name(df_book_keeping state)
{
	switch (state)
	{
	case DF_BOOK_KEEPING_KEPT: return df_cs("kept");
	case DF_BOOK_KEEPING_UNSAVED: return df_cs("unsaved");
	case DF_BOOK_KEEPING_SHARED: return df_cs("shared");
	case DF_BOOK_KEEPING_MEMORY: return df_cs("memory");
	case DF_BOOK_KEEPING_OPENING: break;
	}
	return df_cs("opening");
}

static const df_command face_commands[] = {
	DF_CMD_FACE_FOLLOW_PLACEMENT,
	DF_CMD_FACE_UNDO_PLACEMENT,
	DF_CMD_FACE_RENAME_PERSON,
	DF_CMD_FACE_REJECT,
	DF_CMD_FACE_NAME,
	DF_CMD_FACE_CONFIRM,
	DF_CMD_FACE_HIDE,
	DF_CMD_FACE_NOT_A_FACE,
	DF_CMD_FACE_SHOW_AGAIN,
	DF_CMD_FACE_SEARCH,
	DF_CMD_FACE_PERSON_SEARCH,
	DF_CMD_FACE_PERSON_YEARS,
	DF_CMD_FACE_OPEN_IN_FOLDER,
	DF_CMD_FACE_DELETE,
	DF_CMD_FACE_EXPORT,
	DF_CMD_FACE_IMPORT,
};

static void write_picture(txt_json_writer* json, ld_string_buf* text)
{
	const df_view_state* vs = df_view_state_instance();
	const df_display_state* display = vs->display;
	if (display == NULL || !df_display_state_is_one(display))
	{
		return;
	}
	const df_item* item1 = df_display_state_item1(display);
	if (item1 == NULL || item1->ft == NULL || display->selected_texture1 == NULL)
	{
		return;
	}
	const bool video = item1->ft->group == &df_file_group_video;
	const bool placeable = video ? !df_display_state_is_panorama_projected(display, vs)
	                             : df_display_state_can_place_faces(display);
	const df_face_store* store = placeable ? df_faces_active_store() : NULL;
	if (store == NULL)
	{
		return;
	}

	uint8_t pbuf[DF_PATH_CAP];
	const dd_string path = df_item_path(item1, dd_slice_of(pbuf, sizeof pbuf));
	const ld_rect img_rect = ld_rect_offset(display->selected_texture1->display_bounds, display->media_offset);
	const ld_rectf image = {
		(float)img_rect.left,
		(float)img_rect.top,
		(float)(img_rect.right - img_rect.left),
		(float)(img_rect.bottom - img_rect.top),
	};
	const df_overview* overview = df_faces_active_overview();

	df_array shown;
	df_array_init(&shown, sizeof(df_face_on_picture));
	(void)df_faces_on_picture(store, overview, &vs->item_index->faces->book, path, &shown);

	txt_json_writer_key(json, df_cs("picture"));
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, df_cs("path"), path);
	txt_json_writer_key(json, df_cs("faces"));
	txt_json_writer_array(json);

	ld_string_buf_add(text, df_cs("\nFaces on "));
	ld_string_buf_add(text, item1->name);
	ld_string_buf_add(text, df_cs(shown.count == 0 ? ": none" : ":"));

	for (size_t i = 0; i < shown.count; ++i)
	{
		const df_face_on_picture* f = (const df_face_on_picture*)df_array_at(&shown, i);
		const df_face_entry* entry = df_face_store_entry(store, f->face);
		const int32_t position = (int32_t)entry->position + 1;
		const ld_rectf bounds = {
			image.x + (float)f->box.x * image.width,
			image.y + (float)f->box.y * image.height,
			(float)f->box.width * image.width,
			(float)f->box.height * image.height,
		};

		uint8_t tbuf[DF_NAME_CAP + 32];
		const dd_string term = df_faces_format_face_term(item1->name, position, dd_slice_of(tbuf, sizeof tbuf));

		txt_json_writer_object(json);
		txt_json_writer_member_integer(json, df_cs("position"), (int64_t)position);
		txt_json_writer_member_text(json, df_cs("name"), f->name);
		txt_json_writer_member_boolean(json, df_cs("offered"), f->offered);
		txt_json_writer_member_integer(json, df_cs("pictures"), (int64_t)f->pictures);
		txt_json_writer_member_integer(json, df_cs("suggested"), (int64_t)f->suggested);
		txt_json_writer_member_text(json, df_cs("term"), term);
		if (f->has_frame_ms)
		{
			const bool on_frame = !df_display_state_is_playing_media(display) &&
			                      fabs(df_display_state_media_pos(display) * 1000.0 - (double)f->frame_ms) <= 1.0;
			txt_json_writer_member_number(json, df_cs("time"), (double)f->frame_ms / 1000.0);
			txt_json_writer_member_boolean(json, df_cs("on_frame"), on_frame);

			df_array seen_lists;
			df_array_init(&seen_lists, sizeof(df_array));
			(void)df_face_store_seen(store, entry->run, &seen_lists);
			txt_json_writer_key(json, df_cs("seen"));
			txt_json_writer_array(json);
			if ((size_t)(position - 1) < seen_lists.count)
			{
				const df_array* spans = (const df_array*)df_array_at(&seen_lists, (size_t)(position - 1));
				for (size_t si = 0; si < spans->count; ++si)
				{
					const df_faces_time_span* s = (const df_faces_time_span*)df_array_at(spans, si);
					txt_json_writer_array(json);
					txt_json_writer_number(json, (double)s->start / 1000.0);
					txt_json_writer_number(json, (double)s->end / 1000.0);
					txt_json_writer_end_array(json);
				}
			}
			txt_json_writer_end_array(json);
			for (size_t si = 0; si < seen_lists.count; ++si)
			{
				df_array* spans = (df_array*)df_array_at(&seen_lists, si);
				df_array_free(spans);
			}
			df_array_free(&seen_lists);
		}
		write_at(json, bounds);
		write_box(json, bounds);
		txt_json_writer_end_object(json);

		ld_string_buf_add(text, df_cs("\n  "));
		df_mcp_buf_add_i64(text, (int64_t)position);
		ld_string_buf_add(text, df_cs(": "));
		ld_string_buf_add(text, f->name.len == 0 ? df_cs("unnamed") : f->name);
		if (f->offered)
		{
			ld_string_buf_add(text, df_cs("?"));
		}
		if (f->has_frame_ms)
		{
			char fbuf[32];
			const int fn = snprintf(fbuf, sizeof fbuf, " at %.3fs", (double)f->frame_ms / 1000.0);
			if (fn > 0)
			{
				ld_string_buf_add(text, dd_string_make((const uint8_t*)fbuf, (size_t)fn));
			}
		}
	}

	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);

	if (overview != NULL)
	{
		df_overview_release(overview);
	}
	df_face_store_release(store);
	df_array_free(&shown);
}

static void write_faces_answer(size_t listed, size_t offset, ui_agent_result* result)
{
	df_view_state* vs = df_view_state_instance();
	df_face_search* faces = vs->item_index->faces;
	const df_view_type mode = vs->view_mode;

	txt_json_writer* json = ui_agent_result_json(result);
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, df_cs("view"), df_mcp_view_name(mode));

	const df_scan_progress progress = df_face_search_progress(faces);
	const bool settled = df_face_search_is_settled(faces);
	const uint32_t found = df_face_search_faces_found(faces);
	const df_overview* grouped = df_face_search_current_overview(faces);
	const size_t not_faces = grouped != NULL ? grouped->not_faces.count : 0;
	const size_t hidden = grouped != NULL && grouped->hidden.count >= not_faces ? grouped->hidden.count - not_faces : 0;
	const bool enabled = df_face_search_is_enabled(faces);
	const bool paused = df_face_search_is_paused(faces);
	const bool photos = df_face_search_reads_photos(faces);
	const bool videos = df_face_search_reads_videos(faces);

	txt_json_writer_key(json, df_cs("face_search"));
	txt_json_writer_object(json);
	txt_json_writer_member_boolean(json, df_cs("enabled"), enabled);
	txt_json_writer_member_boolean(json, df_cs("paused"), paused);
	txt_json_writer_member_boolean(json, df_cs("schedule_failed"), progress.schedule_failed);
	txt_json_writer_member_boolean(json, df_cs("photos"), photos);
	txt_json_writer_member_boolean(json, df_cs("videos"), videos);
	txt_json_writer_member_integer(json, df_cs("pictures"), (int64_t)progress.eligible);
	txt_json_writer_member_integer(json, df_cs("read"), (int64_t)progress.done);
	txt_json_writer_member_integer(json, df_cs("left"), (int64_t)df_scan_progress_left(&progress));
	txt_json_writer_member_integer(json, df_cs("faces"), (int64_t)found);
	txt_json_writer_member_integer(json, df_cs("hidden"), (int64_t)hidden);
	txt_json_writer_member_integer(json, df_cs("not_faces"), (int64_t)not_faces);
	txt_json_writer_member_integer(json, df_cs("unreadable"), (int64_t)progress.unreadable);
	txt_json_writer_member_integer(json, df_cs("waiting"), (int64_t)progress.waiting);
	txt_json_writer_member_boolean(json, df_cs("ready"), grouped != NULL);
	txt_json_writer_member_boolean(json, df_cs("settled"), settled);
	txt_json_writer_end_object(json);

	if (grouped != NULL)
	{
		df_overview_release(grouped);
	}

	ld_string_buf* text = &result->text;
	ld_string_buf_add(text, df_cs("Face search is "));
	ld_string_buf_add(text, df_cs(enabled ? "on" : "off"));
	if (enabled)
	{
		ld_string_buf_add(text, df_cs(!videos ? " for photos" : (!photos ? " for videos" : " for photos and videos")));
	}
	if (paused)
	{
		ld_string_buf_add(text, df_cs(", paused"));
	}
	else if (progress.schedule_failed)
	{
		ld_string_buf_add(text, df_cs(", scan could not be scheduled"));
	}
	ld_string_buf_add(text, df_cs(": "));
	df_mcp_buf_add_u64(text, progress.done);
	ld_string_buf_add(text, df_cs(" of "));
	df_mcp_buf_add_u64(text, progress.eligible);
	ld_string_buf_add(text, df_cs(" read, "));
	df_mcp_buf_add_u64(text, found);
	ld_string_buf_add(text, df_cs(" faces found"));
	if (not_faces > 0)
	{
		ld_string_buf_add(text, df_cs(" and "));
		df_mcp_buf_add_u64(text, (uint64_t)not_faces);
		ld_string_buf_add(text, df_cs(" marked not a face"));
	}
	if (!settled)
	{
		ld_string_buf_add(text, df_cs("; still reading or preparing suggestions"));
	}
	ld_string_buf_add(text, df_cs("."));

	df_face_book* book = &faces->book;
	const df_roster* roster = df_face_book_people(book);
	const df_book_keeping bstate = df_face_search_book_state(faces);
	const size_t mark_count = df_face_book_mark_count(book);

	txt_json_writer_key(json, df_cs("book"));
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, df_cs("path"), df_face_search_book_path(faces));
	txt_json_writer_member_boolean(json, df_cs("kept"), df_face_search_is_book_kept(faces));
	txt_json_writer_member_text(json, df_cs("keeping"), keeping_name(bstate));
	txt_json_writer_member_integer(json, df_cs("marks"), (int64_t)mark_count);
	txt_json_writer_key(json, df_cs("people"));
	txt_json_writer_array(json);
	for (size_t i = 0; i < roster->people.count; ++i)
	{
		const df_kept_person* p = (const df_kept_person*)df_array_at(&roster->people, i);
		txt_json_writer_object(json);
		txt_json_writer_member_integer(json, df_cs("id"), (int64_t)p->id);
		txt_json_writer_member_text(json, df_cs("name"), p->name);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);

	ld_string_buf_add(text, df_cs("\nThe face book keeps "));
	df_mcp_buf_add_u64(text, (uint64_t)roster->people.count);
	ld_string_buf_add(text, df_cs(" people and "));
	df_mcp_buf_add_u64(text, (uint64_t)mark_count);
	ld_string_buf_add(text, df_cs(" marks"));
	switch (bstate)
	{
	case DF_BOOK_KEEPING_KEPT: break;
	case DF_BOOK_KEEPING_UNSAVED: ld_string_buf_add(text, df_cs(", its latest changes not saved yet")); break;
	case DF_BOOK_KEEPING_SHARED: ld_string_buf_add(text, df_cs(", read only: another window writes it")); break;
	case DF_BOOK_KEEPING_MEMORY: ld_string_buf_add(text, df_cs(", in memory only")); break;
	case DF_BOOK_KEEPING_OPENING: ld_string_buf_add(text, df_cs(", still opening")); break;
	}
	ld_string_buf_add(text, df_cs("."));
	df_roster_release(roster);

	if (mode == DF_VIEW_TYPE_FACES)
	{
		size_t row_count = 0;
		const df_face_row* rows = df_view_faces_rows(&row_count);
		txt_json_writer_key(json, df_cs("people"));
		txt_json_writer_array(json);
		ld_string_buf_add(text, df_cs("\nPeople:"));

		for (size_t i = 0; i < row_count; ++i)
		{
			const df_face_row* r = &rows[i];
			const bool selected = df_view_faces_is_row_selected((int32_t)i);
			const dd_string rtitle = df_cs(r->title);
			const dd_string rdetail = df_cs(r->detail);
			const dd_string rkind = row_kind_name(r->what);

			txt_json_writer_object(json);
			txt_json_writer_member_integer(json, df_cs("row"), (int64_t)i);
			txt_json_writer_member_text(json, df_cs("key"), r->str_key);
			txt_json_writer_member_text(json, df_cs("kind"), rkind);
			txt_json_writer_member_text(json, df_cs("title"), rtitle);
			txt_json_writer_member_text(json, df_cs("detail"), rdetail);
			txt_json_writer_member_boolean(json, df_cs("selected"), selected);
			txt_json_writer_member_integer(json, df_cs("book_person"), (int64_t)r->book_person);
			write_at(json, df_view_faces_row_bounds((int32_t)i));
			txt_json_writer_end_object(json);

			ld_string_buf_add(text, df_cs(selected ? "\n  *" : "\n   "));
			df_mcp_buf_add_u64(text, (uint64_t)i);
			ld_string_buf_add(text, df_cs(" "));
			ld_string_buf_add(text, rtitle);
			ld_string_buf_add(text, df_cs(" ["));
			ld_string_buf_add(text, rkind);
			ld_string_buf_add(text, df_cs("] "));
			ld_string_buf_add(text, rdetail);
		}
		txt_json_writer_end_array(json);

		const bool targeted = df_view_faces_faces_targeted();
		txt_json_writer_member_text(json, df_cs("target"), df_cs(targeted ? "faces" : "people"));
		ld_string_buf_add(text, df_cs("\nCommands act on the "));
		ld_string_buf_add(text, df_cs(targeted ? "faces" : "people"));
		ld_string_buf_add(text, df_cs(" selected."));

		const df_faces_scope scope = df_view_faces_scope();
		if (df_faces_scope_is_empty(scope))
		{
			txt_json_writer_key(json, df_cs("scope"));
			txt_json_writer_null(json);
		}
		else
		{
			txt_json_writer_member_text(json, df_cs("scope"), scope.folder);
			ld_string_buf_add(text, df_cs("\nUnknown is limited to "));
			ld_string_buf_add(text, scope.folder);
			ld_string_buf_add(text, df_cs(" and its subfolders; All Unknown, in its header, shows all of it."));
		}

		size_t cell_count = 0;
		const df_face_cell* cells = df_view_faces_cells(&cell_count);
		ui_window* main_w = df_frame_window();
		if (main_w != NULL && cell_count > 0)
		{
			dd_pack spack = dd_pack_alloc(df_alloc());
			const ui_snapshot* snap = NULL;
			if (ui_window_snapshot(main_w, &spack, &snap) == DD_OK && snap != NULL)
			{
				df_view_faces_sync_bounds_from_snapshot(snap);
				if (spack.allocated)
				{
					dd_block_free(&snap->block, df_alloc());
				}
			}
		}
		const df_faces_view_model* model = df_view_faces_model();
		const df_face_store* store = model != NULL ? model->store : NULL;
		const size_t first = offset < cell_count ? offset : cell_count;
		const size_t last = (first + listed) < cell_count ? (first + listed) : cell_count;
		const dd_string ftitle = df_view_faces_faces_title();

		txt_json_writer_key(json, df_cs("faces"));
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, df_cs("title"), ftitle);
		txt_json_writer_member_integer(json, df_cs("count"), (int64_t)cell_count);

		int64_t member_counts[4] = {0, 0, 0, 0};
		for (size_t i = 0; i < cell_count; ++i)
		{
			const uint32_t mk = (uint32_t)cells[i].member;
			if (mk < 4)
			{
				++member_counts[mk];
			}
		}
		txt_json_writer_key(json, df_cs("members"));
		txt_json_writer_object(json);
		for (uint32_t mk = 0; mk < 4; ++mk)
		{
			if (member_counts[mk] > 0)
			{
				txt_json_writer_member_integer(json, member_name((df_member_kind)mk), member_counts[mk]);
			}
		}
		txt_json_writer_end_object(json);

		size_t heading_count = 0;
		const df_face_heading* headings = df_view_faces_headings(&heading_count);
		txt_json_writer_key(json, df_cs("headings"));
		txt_json_writer_array(json);
		char hbuf[4096];
		ld_string_buf hsb = ld_string_buf_make(dd_slice_of((uint8_t*)hbuf, sizeof hbuf));
		for (size_t hi = 0; hi < heading_count; ++hi)
		{
			const df_face_heading* h = &headings[hi];
			const dd_string htext = df_cs(h->text);
			txt_json_writer_object(json);
			txt_json_writer_member_text(json, df_cs("text"), htext);
			txt_json_writer_member_integer(json, df_cs("before"), (int64_t)h->before);
			txt_json_writer_member_boolean(json, df_cs("confirm_all"),
			                               df_face_heading_has(h, DF_HEADING_ACTION_CONFIRM_ALL));
			txt_json_writer_key(json, df_cs("buttons"));
			txt_json_writer_array(json);
			ld_string_buf_add(&hsb, df_cs("\n  ["));
			ld_string_buf_add(&hsb, htext);
			ld_string_buf_add(&hsb, df_cs("] from cell "));
			df_mcp_buf_add_u64(&hsb, (uint64_t)h->before);
			for (uint32_t bi = 0; bi < h->button_count; ++bi)
			{
				const dd_string blabel = df_view_faces_heading_action_text(h->buttons[bi].action);
				txt_json_writer_object(json);
				txt_json_writer_member_text(json, df_cs("label"), blabel);
				write_at(json, df_view_faces_heading_button_bounds(&h->buttons[bi]));
				txt_json_writer_end_object(json);
				ld_string_buf_add(&hsb, df_cs(" ["));
				ld_string_buf_add(&hsb, blabel);
				ld_string_buf_add(&hsb, df_cs("]"));
			}
			txt_json_writer_end_array(json);
			txt_json_writer_end_object(json);
		}
		txt_json_writer_end_array(json);

		txt_json_writer_member_integer(json, df_cs("offset"), (int64_t)first);
		txt_json_writer_key(json, df_cs("items"));
		txt_json_writer_array(json);

		if (ftitle.len == 0)
		{
			ld_string_buf_add(text, df_cs("\nFaces: none shown"));
		}
		else
		{
			ld_string_buf_add(text, df_cs("\nFaces: "));
			ld_string_buf_add(text, ftitle);
			ld_string_buf_add(text, df_cs(" - "));
			df_mcp_buf_add_u64(text, (uint64_t)cell_count);
			ld_string_buf_add(text, df_cs(" shown"));
		}
		ld_string_buf_add(text, ld_string_buf_text(&hsb));

		for (size_t i = first; i < last; ++i)
		{
			const df_face_cell* c = &cells[i];
			const bool selected = df_view_faces_is_cell_selected((int32_t)i);
			const dd_string mname = member_name(c->member);

			txt_json_writer_object(json);
			txt_json_writer_member_integer(json, df_cs("cell"), (int64_t)i);
			txt_json_writer_member_text(json, df_cs("file"), c->shown.path);

			if (c->shown.has_face && store != NULL && c->shown.face < df_face_store_face_count(store))
			{
				const df_face_entry* entry = df_face_store_entry(store, c->shown.face);
				const int32_t position = (int32_t)entry->position + 1;
				const dd_string fname = sys_path_file_name(c->shown.path);
				uint8_t tbuf[DF_NAME_CAP + 32];
				const dd_string term = df_faces_format_face_term(fname, position, dd_slice_of(tbuf, sizeof tbuf));

				txt_json_writer_member_integer(json, df_cs("position"), (int64_t)position);
				txt_json_writer_member_text(json, df_cs("term"), term);
				if (c->shown.has_frame_ms)
				{
					txt_json_writer_member_number(json, df_cs("time"), (double)c->shown.frame_ms / 1000.0);
				}
				txt_json_writer_key(json, df_cs("quality"));
				txt_json_writer_object(json);
				txt_json_writer_member_integer(json, df_cs("confidence"), (int64_t)entry->confidence);
				txt_json_writer_member_integer(json, df_cs("eye_distance"), (int64_t)entry->eye_distance);
				txt_json_writer_member_number(json, df_cs("frontal"),
				                              round((double)entry->frontal / 255.0 * 100.0) / 100.0);
				txt_json_writer_member_boolean(json, df_cs("clear"), entry->has_hash && df_face_entry_is_good(entry));
				txt_json_writer_end_object(json);
			}

			txt_json_writer_member_text(json, df_cs("member"), mname);
			txt_json_writer_member_number(json, df_cs("score"), round((double)c->score * 1000.0) / 1000.0);
			txt_json_writer_member_boolean(json, df_cs("selected"), selected);
			txt_json_writer_member_boolean(json, df_cs("hidden"), c->hidden);
			txt_json_writer_member_boolean(json, df_cs("not_a_face"), c->not_a_face);
			txt_json_writer_member_boolean(json, df_cs("probably_not_a_face"), c->probably_not_face);
			write_at(json, df_view_faces_cell_bounds((int32_t)i));

			df_face_suggestion_button shortcuts[4];
			const size_t scount = df_view_faces_suggestion_buttons((int32_t)i, shortcuts);
			if (scount > 0)
			{
				txt_json_writer_key(json, df_cs("shortcuts"));
				txt_json_writer_array(json);
				for (size_t si = 0; si < scount; ++si)
				{
					uint8_t sbuf[DF_NAME_CAP];
					const dd_string slabel = df_view_faces_suggestion_action_text(shortcuts[si].action,
					                                                              dd_slice_of(sbuf, sizeof sbuf));
					txt_json_writer_object(json);
					txt_json_writer_member_text(json, df_cs("label"), slabel);
					write_at(json, shortcuts[si].bounds);
					txt_json_writer_end_object(json);
				}
				txt_json_writer_end_array(json);
			}
			txt_json_writer_end_object(json);

			ld_string_buf_add(text, df_cs(selected ? "\n  *" : "\n   "));
			df_mcp_buf_add_u64(text, (uint64_t)i);
			ld_string_buf_add(text, df_cs(" "));
			ld_string_buf_add(text, df_cs(c->caption));
			ld_string_buf_add(text, df_cs(" "));
			ld_string_buf_add(text, mname);
			if (c->not_a_face)
			{
				ld_string_buf_add(text, df_cs(" (not a face)"));
			}
			else if (c->hidden)
			{
				ld_string_buf_add(text, df_cs(" (hidden)"));
			}
			else if (c->probably_not_face)
			{
				ld_string_buf_add(text, df_cs(" (probably not a face)"));
			}
		}

		txt_json_writer_end_array(json);
		txt_json_writer_end_object(json);

		if (last < cell_count)
		{
			ld_string_buf_add(text, df_cs("\n  ... "));
			df_mcp_buf_add_u64(text, (uint64_t)(cell_count - last));
			ld_string_buf_add(text, df_cs(" more: offset "));
			df_mcp_buf_add_u64(text, (uint64_t)last);
			ld_string_buf_add(text, df_cs(" reads on"));
		}

		df_commands_update_state();
		txt_json_writer_key(json, df_cs("commands"));
		txt_json_writer_array(json);
		ld_string_buf_add(text, df_cs("\nCommands that can run:"));
		bool any_cmd = false;
		for (size_t ci = 0; ci < sizeof face_commands / sizeof face_commands[0]; ++ci)
		{
			const df_command cid = face_commands[ci];
			const dd_string cname = df_command_name(cid);
			const dd_string clabel = df_command_text(cid);
			const bool cenabled = df_command_enabled(cid);
			txt_json_writer_object(json);
			txt_json_writer_member_text(json, df_cs("name"), cname);
			txt_json_writer_member_text(json, df_cs("label"), clabel);
			txt_json_writer_member_boolean(json, df_cs("enabled"), cenabled);
			txt_json_writer_end_object(json);
			if (cenabled)
			{
				ld_string_buf_add(text, df_cs(" "));
				ld_string_buf_add(text, cname);
				any_cmd = true;
			}
		}
		if (!any_cmd)
		{
			ld_string_buf_add(text, df_cs(" none"));
		}
		txt_json_writer_end_array(json);
	}
	else
	{
		write_picture(json, text);
	}

	txt_json_writer_end_object(json);
}

/* ---- faces_state --------------------------------------------------------------------------------------------- */

typedef struct df_faces_state_wait
{
	size_t listed;
	size_t offset;
} df_faces_state_wait;

static void faces_state_answer(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ready;
	df_faces_state_wait* w = ctx;
	write_faces_answer(w->listed, w->offset, result);
	dd_free(df_alloc(), w, sizeof *w);
}

static void tool_faces_state(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	double faces_val = 50.0;
	double offset_val = 0.0;
	double wait_s = 0.0;
	(void)ui_agent_arg_number(call, df_cs("faces"), &faces_val);
	(void)ui_agent_arg_number(call, df_cs("offset"), &offset_val);
	(void)ui_agent_arg_number(call, df_cs("wait_s"), &wait_s);
	const size_t listed = (size_t)df_clamp_i32((int32_t)faces_val, 0, 500);
	const size_t offset = offset_val > 0.0 ? (size_t)offset_val : 0;

	if (wait_s <= 0.0)
	{
		write_faces_answer(listed, offset, ui_agent_call_result(call));
		return;
	}

	df_faces_state_wait* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(DD_NO_MEMORY));
		return;
	}
	w->listed = listed;
	w->offset = offset;
	ui_agent_call_answer_when(call, faces_caught_up, NULL, DF_FACES_SETTLE_QUIET_MS, (uint32_t)(wait_s * 1000.0), false,
	                          faces_state_answer, w);
}

/* ---- faces_select -------------------------------------------------------------------------------------------- */

static bool faces_select_ready(void* ctx)
{
	(void)ctx;
	return df_mcp_window_caught_up();
}

static void faces_select_answer(void* ctx, bool ready, ui_agent_result* result)
{
	(void)ctx;
	(void)ready;
	write_faces_answer(50, 0, result);
}

static void parse_int_array_arg(const ui_agent_call* call, dd_string name, int32_t limit, df_array* out)
{
	const dd_string raw = ui_agent_arg_json(call, name);
	if (raw.len == 0)
	{
		return;
	}
	dd_arena* scratch = df_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_pack pack = dd_pack_alloc(df_alloc());
	const txt_json* doc = NULL;
	dd_error err = {0};
	if (txt_json_parse(raw, scratch, &pack, &doc, &err) == DD_OK && doc != NULL &&
	    txt_json_kind_of(doc, txt_json_root(doc)) == TXT_JSON_ARRAY)
	{
		const txt_json_node arr = txt_json_root(doc);
		const size_t n = txt_json_element_count(doc, arr);
		for (size_t i = 0; i < n; ++i)
		{
			const txt_json_node elem = txt_json_element(doc, arr, i);
			if (txt_json_is_int(doc, elem))
			{
				const int32_t val = (int32_t)txt_json_get_int64(doc, elem);
				if (val >= 0 && val < limit)
				{
					int32_t* slot = df_array_push(out);
					if (slot != NULL)
					{
						*slot = val;
					}
				}
			}
		}
	}
	if (pack.allocated && doc != NULL)
	{
		dd_block_free(&doc->block, df_alloc());
	}
	dd_arena_restore(scratch, mark);
}

static void tool_faces_select(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	df_view_state* vs = df_view_state_instance();
	ui_agent_result* result = ui_agent_call_result(call);
	if (vs->view_mode != DF_VIEW_TYPE_FACES)
	{
		char msg[256];
		const dd_string vname = df_mcp_view_name(vs->view_mode);
		const int n = snprintf(msg, sizeof msg,
		                       "The window shows the %.*s view: command_run faces opens the Faces view", (int)vname.len,
		                       (const char*)vname.p);
		ui_agent_result_fail(result, n > 0 ? dd_string_make((const uint8_t*)msg, (size_t)n) : df_string_empty());
		return;
	}

	size_t row_count = 0;
	const df_face_row* all_rows = df_view_faces_rows(&row_count);

	df_array rows;
	df_array_init(&rows, sizeof(int32_t));
	parse_int_array_arg(call, df_cs("rows"), (int32_t)row_count, &rows);

	dd_string people[64];
	const size_t pcount = ui_agent_arg_texts(call, df_cs("people"), (dd_slice_string){people, 64});
	df_array missing;
	df_array_init(&missing, sizeof(dd_string));
	const size_t plimit = pcount < 64 ? pcount : 64;

	for (size_t pi = 0; pi < plimit; ++pi)
	{
		const dd_string name = people[pi];
		bool matched = false;
		for (size_t ri = 0; ri < row_count; ++ri)
		{
			if (dd_string_eq(all_rows[ri].str_key, name))
			{
				int32_t* slot = df_array_push(&rows);
				if (slot != NULL)
				{
					*slot = (int32_t)ri;
				}
				matched = true;
				break;
			}
		}
		if (matched)
		{
			continue;
		}
		for (size_t ri = 0; ri < row_count; ++ri)
		{
			if (txt_icmp(df_cs(all_rows[ri].title), name) == 0)
			{
				int32_t* slot = df_array_push(&rows);
				if (slot != NULL)
				{
					*slot = (int32_t)ri;
				}
				matched = true;
			}
		}
		if (!matched)
		{
			dd_string* m = df_array_push(&missing);
			if (m != NULL)
			{
				*m = name;
			}
		}
	}

	if (missing.count > 0)
	{
		ld_string_buf_add(&result->text, df_cs("No visible People row is called "));
		for (size_t i = 0; i < missing.count; ++i)
		{
			if (i > 0)
			{
				ld_string_buf_add(&result->text, df_cs(", "));
			}
			const dd_string* m = (const dd_string*)df_array_at(&missing, i);
			ld_string_buf_add(&result->text, *m);
		}
		ld_string_buf_add(&result->text, df_cs(": faces_state lists them"));
		result->is_error = true;
		df_array_free(&missing);
		df_array_free(&rows);
		return;
	}
	df_array_free(&missing);

	if (rows.count > 0)
	{
		df_view_faces_select_rows(vs, (dd_view_i32){(const int32_t*)rows.p, rows.count});
	}
	df_array_free(&rows);

	size_t cell_count = 0;
	(void)df_view_faces_cells(&cell_count);
	df_array cells;
	df_array_init(&cells, sizeof(int32_t));
	parse_int_array_arg(call, df_cs("cells"), (int32_t)cell_count, &cells);
	if (cells.count > 0)
	{
		df_view_faces_select_cells(vs, (dd_view_i32){(const int32_t*)cells.p, cells.count});
	}
	df_array_free(&cells);

	ui_agent_call_answer_when(call, faces_select_ready, NULL, DF_FACES_CAUGHT_UP_QUIET_MS,
	                          DF_FACES_CAUGHT_UP_TIMEOUT_MS, false, faces_select_answer, NULL);
}

/* ---- faces_data ---------------------------------------------------------------------------------------------- */

typedef struct df_faces_data_work
{
	df_view_state* view_state;
	bool is_import;
	char path[DF_PATH_CAP];
	char message[DF_MESSAGE_CAP];
} df_faces_data_work;

static void faces_data_stage(df_mcp_job_ctx* job)
{
	df_faces_data_work* w = df_mcp_job_extra(job);
	const dd_slice_u8 message = dd_slice_of(w->message, sizeof w->message);
	const bool ok = w->is_import ? df_import_face_book_now(w->view_state, df_cs(w->path), message)
	                             : df_export_face_book_now(w->view_state, df_cs(w->path), message);
	df_mcp_job_complete(job, df_cs(w->message), df_string_empty(), !ok);
}

static void faces_data_free(void* extra)
{
	dd_free(df_alloc(), extra, sizeof(df_faces_data_work));
}

static bool is_full_path_faces(dd_string text)
{
	if (text.len >= 3 && text.p[1] == ':' && (text.p[2] == '\\' || text.p[2] == '/'))
	{
		return true;
	}
	if (text.len >= 2 && text.p[0] == '\\' && text.p[1] == '\\')
	{
		return true;
	}
	if (text.len >= 1 && text.p[0] == '/')
	{
		return true;
	}
	return false;
}

static void tool_faces_data(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	const bool is_export = ui_agent_arg_has(call, df_cs("export"));
	const bool is_import = ui_agent_arg_has(call, df_cs("import"));
	const dd_string text = ui_agent_arg_text(call, df_cs(is_export ? "export" : "import"), df_string_empty());
	ui_agent_result* result = ui_agent_call_result(call);

	if (is_export == is_import || !is_full_path_faces(text))
	{
		ui_agent_result_fail(result, df_cs("Give one full path, to export to or to import from"));
		return;
	}

	if (text.len >= DF_PATH_CAP)
	{
		ui_agent_result_fail(result, df_cs("The path is too long"));
		return;
	}
	df_faces_data_work* w = dd_alloc(df_alloc(), sizeof *w);
	if (w == NULL)
	{
		ui_agent_result_fail(result, dd_status_name(DD_NO_MEMORY));
		return;
	}
	memset(w, 0, sizeof *w);
	w->view_state = df_view_state_instance();
	w->is_import = is_import;
	(void)df_path_copy(dd_slice_of(w->path, sizeof w->path), text);
	/* the view's export and import run on DF_QUEUE_WORK too, so the two never overlap */
	df_mcp_start_job(call, df_cs("faces_data"), DF_QUEUE_WORK, faces_data_stage, faces_data_free, w);
}

/* ---- Tool table ---------------------------------------------------------------------------------------------- */

static const ui_agent_tool face_tools[] = {
	{
		.name = DD_STR("faces_state"),
		.title = DD_STR("What face search and the Faces view show"),
		.description = DD_STR(
			"Face search - on or off, how far its reading has got, whether it has settled - and the face book: the "
			"named people and how many faces the user has marked. In Faces, lists the People rows, Unknown and Hidden "
			"(which holds the faces hidden and those marked not a face), "
			"the folder Unknown is limited to, if any, and the current page's faces, their file, identity evidence, "
			"selection and screen position. Also lists "
			"the available commands. With a picture shown instead, lists its faces and where each is. wait_s waits for "
			"the scan and suggestions to settle."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"faces\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":500,"
			"\"description\":\"How many faces to list; 50 by default\"},\"offset\":{\"type\":\"integer\",\"minimum\":0,"
			"\"description\":\"The first face to list\"},\"wait_s\":{\"type\":\"number\",\"minimum\":0,"
			"\"maximum\":600,\"description\":\"How long to wait for face search to settle; 0, the default, answers at "
			"once\"}},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_faces_state,
	},
	{
		.name = DD_STR("faces_select"),
		.title = DD_STR("Select people and faces in the Faces view"),
		.description = DD_STR(
			"Selects People rows by index, key or title (including Unknown or Hidden), then faces on that page by "
			"cell index. What is selected is what the review commands act on. Answers with faces_state."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"rows\":{\"type\":\"array\",\"items\":{\"type\":\"integer\","
			"\"minimum\":0}},\"people\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Keys "
			"or titles, as faces_state shows them\"},\"cells\":{\"type\":\"array\",\"items\":{\"type\":\"integer\","
			"\"minimum\":0}}},\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_READ,
		.flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_faces_select,
	},
	{
		.name = DD_STR("faces_data"),
		.title = DD_STR("Save the face book to a file, or read one into it"),
		.description = DD_STR(
			"Saves names and model-specific biometric face signatures with confirmations, exclusions and visibility "
			"(no photo paths or filenames) as one CSV file "
			"at `export`, or reads one at `import` into it, joining people by name; as the Faces view's Export face "
			"data and Import face data do, without the file pickers a session cannot show. Paths are full paths."),
		.input_schema = DD_STR(
			"{\"type\":\"object\",\"properties\":{\"export\":{\"type\":\"string\"},\"import\":{\"type\":\"string\"}},"
			"\"additionalProperties\":false}"),
		.tier = UI_AGENT_TIER_WRITE,
		.flags = UI_AGENT_TOOL_DESTRUCTIVE | UI_AGENT_TOOL_NEEDS_WINDOW,
		.run = tool_faces_data,
	},
};

const ui_agent_tool* df_mcp_face_tools(size_t* count)
{
	*count = sizeof face_tools / sizeof face_tools[0];
	return face_tools;
}
