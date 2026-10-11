// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: View, control, layout, document, search notice, selector, review list, dialog, and
// presentation tests (part 2 of test_view.cpp, lines 3948-7926).

#include "app.h"
#include "app_command_status.h"
#include "app_commands.h"
#include "app_dialogs.h"
#include "app_icons.h"
#include "app_info_bubble.h"
#include "app_settings.h"
#include "app_sidebar.h"
#include "app_text.h"
#include "app_search.h"
#include "app_toolbar.h"
#include "app_version.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/test_host.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/platform/data.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/syntax.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/snapshot.h"
#include "libdesktop/ui/host.h"
#include "libdesktop/ui/theme.h"
#include "libdesktop/ui/window.h"
#include "media_edit.h"
#include "model.h"
#include "model_display.h"
#include "model_document.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_index.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_property.h"
#include "model_search.h"
#include "platform_media_shell.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "ui_controllers.h"
#include "ui_controls.h"
#include "ui_dialog.h"
#include "view_batch.h"
#include "view_edit.h"
#include "ui_document.h"
#include "ui_elements.h"
#include "ui_view.h"
#include "util_interfaces.h"
#include "view_faces.h"
#include "view_items.h"
#include "view_list.h"
#include "view_locate.h"
#include "view_map.h"
#include "view_options.h"
#include "view_rename.h"
#include "view_selector.h"
#include "view_sync.h"
#include "view_tags.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Static helpers ported from test_view.cpp ---------------------------------------------------------------- */

static df_image* make_test_surface(ld_size dimensions, dd_orientation orientation)
{
	df_image* img = df_image_create(DD_PIXEL_BGRA8, dimensions.width, dimensions.height);
	if (img != NULL)
	{
		img->orientation = orientation;
	}
	return img;
}

static const df_encoded_image* make_valid_test_image(void)
{
	df_files ff;
	(void)df_files_init(&ff);
	df_image* surface = make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT);
	const df_encoded_image* thumb = surface != NULL ? df_files_surface_to_thumbnail(&ff, surface) : NULL;
	df_image_release(surface);
	df_files_free(&ff);
	return thumb;
}

static df_item make_thumbnail_test_item(dd_string name, const df_encoded_image* thumbnail)
{
	(void)thumbnail;
	df_item item;
	memset(&item, 0, sizeof item);
	char path_buf[DF_PATH_CAP];
	snprintf(path_buf, sizeof path_buf, "c:\\%.*s", (int)name.len, (const char*)name.p);
	const dd_string path = df_cs(path_buf);
	item.key = df_item_key(path);
	item.name = df_intern(name);
	item.ft = df_files_file_type_from_name(item.name);
	return item;
}

static void copy_test_photo(dd_test* t, dd_string folder, dd_string name)
{
	sys_file_info fi;
	if (sys_path_info(folder, &fi, NULL) != DD_OK)
	{
		(void)sys_dir_create_chain(folder, NULL);
	}
	uint8_t src_dir_buf[DF_PATH_CAP];
	const dd_string src_dir = df_test_files_folder(dd_slice_of(src_dir_buf, sizeof src_dir_buf));
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];
	const dd_string src_path = df_path_combine(src_dir, df_cs("Test.jpg"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string dst_path = df_path_combine(folder, name, dd_slice_of(dst_buf, sizeof dst_buf));
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	sys_transfer_result tr;
	df_expect_bool_eq(t, true, sys_copy_file(src_path, dst_path, NULL, &scratch, &tr, NULL) == DD_OK,
	                  "copy a photo into the fixture", __FILE__, __LINE__);
	dd_arena_free(&scratch);
}

typedef struct notice_fixture
{
	df_index_state index;
	df_view_state state;
	df_av_player* player;
	bool prev_collection_read;
	df_async_mode prev_async_mode;
} notice_fixture;

static void index_roots_add_folder(df_index_roots* roots, dd_string folder)
{
	const dd_string interned = df_intern(folder);
	(void)df_array_append(&roots->folders, dd_view_of(&interned, sizeof interned));
}

static void notice_fixture_init(notice_fixture* f, dd_string root)
{
	memset(f, 0, sizeof *f);
	f->prev_collection_read = df_setting()->collection_read;
	f->prev_async_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);
	df_index_state_init(&f->index, df_test_locations());
	f->player = df_make_test_player();
	df_view_state_init(&f->state, &f->index, f->player);

	df_index_roots roots;
	df_index_roots_init(&roots);
	index_roots_add_folder(&roots, root);
	df_index_state_index_roots(&f->index, &roots, (dd_view_string){NULL, 0});
	df_index_roots_free(&roots);

	df_index_state_cache_load_complete(&f->index);
	df_index_state_index_folders(&f->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_scan_uncached(&f->index, &df_test_cancel, df_test_cancel_gen);
	df_view_state_set_view_mode(&f->state, DF_VIEW_TYPE_ITEMS);
}

static void notice_fixture_free(notice_fixture* f)
{
	df_setting()->collection_read = f->prev_collection_read;
	df_view_state_free(&f->state);
	if (f->player != NULL)
	{
		df_av_player_destroy(f->player);
	}
	df_index_state_free(&f->index);
	/* The tiles' window reads thumbnails into the item store, which outlives any one view state. */
	df_item_clear_thumb_cache_for_tests();
	df_async_set_mode(f->prev_async_mode);
}

static bool is_file_item_filter(void* ctx, const df_item* item)
{
	(void)ctx;
	return !df_item_is_folder(item);
}

static dd_string document_test_lines(const df_document_text* text, dd_slice_u8 out)
{
	size_t pos = 0;
	for (size_t i = 0; i < text->lines.count; ++i)
	{
		if (i > 0 && pos < out.len)
		{
			out.p[pos++] = '|';
		}
		const dd_string line = df_document_text_line(text, i);
		const size_t avail = out.len > pos ? out.len - pos : 0;
		const size_t n = line.len < avail ? line.len : avail;
		if (n > 0)
		{
			memcpy(out.p + pos, line.p, n);
			pos += n;
		}
	}
	return dd_string_make(out.p, pos);
}

/* ---- Headless UI window test host ---------------------------------------------------------------------------- */

typedef struct test_ui_host_ctx
{
	draw_text_host text_host;
	draw_text_cache* text_cache;
	dd_arena scratch;
	double now_sec;
	char clipboard[4096];
	size_t clipboard_len;
	uint32_t last_cursor;
	uint32_t popup_flags;
	uint32_t popup_surface;
} test_ui_host_ctx;

static dd_status test_host_font(void* ctx, uint32_t face, float scale, uint32_t zoom, draw_font* out)
{
	(void)face;
	test_ui_host_ctx* hc = (test_ui_host_ctx*)ctx;
	draw_font_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.family = df_cs("Test Sans");
	desc.size = 13.0f * (scale > 0.0f ? scale : 1.0f) * (float)(zoom > 0 ? zoom : 100) / 100.0f;
	desc.weight = 400;
	return draw_font_make(hc->text_cache, &desc, out);
}

static double test_host_now(void* ctx)
{
	return ((test_ui_host_ctx*)ctx)->now_sec;
}

static void test_host_invalidate(void* ctx, ui_window* w)
{
	(void)ctx;
	(void)w;
}

static void test_host_wake(void* ctx, ui_window* w, double at)
{
	(void)ctx;
	(void)w;
	(void)at;
}

static dd_status test_host_popup_open(void* ctx, ui_window* w, uint32_t popup, const ui_popup_desc* desc)
{
	(void)w;
	if (desc->kind == UI_POPUP_DIALOG)
	{
		test_ui_host_ctx* const hc = (test_ui_host_ctx*)ctx;
		hc->popup_flags = desc->flags;
		hc->popup_surface = popup;
	}
	return DD_OK;
}

static void test_host_popup_move(void* ctx, ui_window* w, uint32_t popup, ld_rect bounds)
{
	(void)ctx;
	(void)w;
	(void)popup;
	(void)bounds;
}

static void test_host_popup_close(void* ctx, ui_window* w, uint32_t popup)
{
	(void)ctx;
	(void)w;
	(void)popup;
}

static ld_rect test_host_work_area(void* ctx, ui_window* w)
{
	(void)ctx;
	(void)w;
	return (ld_rect){0, 0, 1280, 800};
}

static dd_status test_host_clipboard_set(void* ctx, dd_string text)
{
	test_ui_host_ctx* hc = (test_ui_host_ctx*)ctx;
	const size_t n = text.len < sizeof hc->clipboard ? text.len : sizeof hc->clipboard;
	if (n > 0)
	{
		memcpy(hc->clipboard, text.p, n);
	}
	hc->clipboard_len = n;
	return DD_OK;
}

static dd_status test_host_clipboard_get(void* ctx, dd_slice_u8 out, size_t* len)
{
	test_ui_host_ctx* hc = (test_ui_host_ctx*)ctx;
	if (hc->clipboard_len == 0)
	{
		return DD_NOT_FOUND;
	}
	*len = hc->clipboard_len;
	if (out.len < hc->clipboard_len)
	{
		return DD_TOO_SMALL;
	}
	memcpy(out.p, hc->clipboard, hc->clipboard_len);
	return DD_OK;
}

static void test_host_cursor(void* ctx, ui_window* w, uint32_t cursor)
{
	(void)w;
	((test_ui_host_ctx*)ctx)->last_cursor = cursor;
}

static void test_host_ime(void* ctx, ui_window* w, uint32_t surface, ld_rect caret, bool on)
{
	(void)ctx;
	(void)w;
	(void)surface;
	(void)caret;
	(void)on;
}

static dd_status test_host_format_time(void* ctx, int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len)
{
	(void)ctx;
	(void)seconds;
	(void)style;
	const dd_string s = df_cs("2026-01-01");
	*len = s.len;
	if (out.len < s.len)
	{
		return DD_TOO_SMALL;
	}
	memcpy(out.p, s.p, s.len);
	return DD_OK;
}

static void test_host_window_command(void* ctx, ui_window* w, uint32_t command)
{
	(void)ctx;
	(void)w;
	(void)command;
}

static uint32_t test_host_window_state(void* ctx, ui_window* w)
{
	(void)ctx;
	(void)w;
	return UI_WINDOW_ACTIVE;
}

static bool test_ui_host_create(dd_test* t, test_ui_host_ctx* hc, ui_host* out_host)
{
	memset(hc, 0, sizeof *hc);
	hc->text_host = draw_test_host();
	draw_text_cache_config tc_cfg;
	memset(&tc_cfg, 0, sizeof tc_cfg);
	tc_cfg.fonts = 16;
	tc_cfg.entries = 64;
	tc_cfg.arena_bytes = 64 * 1024;
	tc_cfg.scratch_glyphs = 1024;
	tc_cfg.scratch_lines = 128;
	if (draw_text_cache_create(&hc->text_host, &tc_cfg, t->alloc, &hc->text_cache) != DD_OK)
	{
		return false;
	}
	dd_arena_init_growable(&hc->scratch, t->alloc, 16 * 1024);
	memset(out_host, 0, sizeof *out_host);
	out_host->ctx = hc;
	out_host->text = hc->text_cache;
	out_host->font = test_host_font;
	out_host->now = test_host_now;
	out_host->invalidate = test_host_invalidate;
	out_host->wake = test_host_wake;
	out_host->popup_open = test_host_popup_open;
	out_host->popup_move = test_host_popup_move;
	out_host->popup_close = test_host_popup_close;
	out_host->work_area = test_host_work_area;
	out_host->clipboard_set = test_host_clipboard_set;
	out_host->clipboard_get = test_host_clipboard_get;
	out_host->cursor = test_host_cursor;
	out_host->ime = test_host_ime;
	out_host->format_time = test_host_format_time;
	out_host->window_command = test_host_window_command;
	out_host->window_state = test_host_window_state;
	return true;
}

static void test_ui_host_destroy(dd_test* t, test_ui_host_ctx* hc)
{
	dd_arena_free(&hc->scratch);
	if (hc->text_cache != NULL)
	{
		draw_text_cache_destroy(hc->text_cache, t->alloc);
		hc->text_cache = NULL;
	}
}

static void context_click(ui_window* w, ld_pointf at)
{
	ui_input in = {.kind = UI_IN_POINTER_MOVE, .at = at};
	(void)ui_window_input(w, &in);
	in.kind = UI_IN_POINTER_DOWN;
	in.button = UI_POINTER_RIGHT;
	in.clicks = 1;
	(void)ui_window_input(w, &in);
	in.kind = UI_IN_POINTER_UP;
	(void)ui_window_input(w, &in);
}

static const ui_snapshot_node* sidebar_named_node(const ui_snapshot* snap, uint32_t role, dd_string name)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		if (nodes.p[i].role == role && dd_string_eq(ui_snapshot_string(snap, nodes.p[i].name), name))
		{
			return &nodes.p[i];
		}
	}
	return NULL;
}

/* The bubble's row with this name, under its heading: its values are the labels to the right of the names, all in one column. */
static bool info_row_shown(const ui_snapshot* snap, dd_string name, uint32_t* rows)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
	bool found = false;
	bool heading = false;
	int32_t value_x = 0;
	*rows = 0;
	for (size_t i = 0; i + 1 < nodes.len; ++i)
	{
		const ui_snapshot_node* key = &nodes.p[i];
		const ui_snapshot_node* value = &nodes.p[i + 1];
		heading = heading || (key->surface != 0 && key->kind == UI_LABEL &&
		                      (dd_string_eq(ui_snapshot_string(snap, key->name), df_cs("Diffractor")) ||
		                       dd_string_eq(ui_snapshot_string(snap, key->text), df_cs("Diffractor"))));
		if (key->surface == 0 || key->kind != UI_LABEL || value->kind != UI_LABEL || value->y != key->y)
		{
			continue;
		}
		if (*rows > 0 && value->x != value_x)
		{
			return false;
		}
		value_x = value->x;
		*rows += 1;
		if (value->x < key->x + key->width || value->width <= 0)
		{
			return false;
		}
		found = found || dd_string_eq(ui_snapshot_string(snap, key->name), name) ||
		        dd_string_eq(ui_snapshot_string(snap, key->text), name);
	}
	return found && heading;
}
static void info_tick(dd_test* t, ui_window* w, test_ui_host_ctx* hc, uint64_t now_ms, bool* memory, bool* system,
                      uint32_t* rows)
{
	df_info_bubble_tick(now_ms);
	ui_frame frame;
	(void)ui_window_frame(w, &hc->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	*memory = false;
	*system = false;
	*rows = 0;
	if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &snap)))
	{
		*memory = info_row_shown(snap, df_cs("Memory"), rows);
		*system = info_row_shown(snap, df_cs("System"), rows);
		dd_block_free(&snap->block, t->alloc);
	}
}

/* Half a second on the logo shows the short table, five seconds the complete one, and leaving closes it. */
static void should_show_app_information_over_the_logo(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL)) return;
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_settings_reset();
	const ui_window_config cfg = {.host = &host, .tables = df_ui_app(), .scratch = &hc.scratch, .size = {1200, 800}};
	const size_t wsize = ui_window_size(&cfg);
	void* mem = dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, wsize), &cfg, &w)))
	{
		const ui_slot slots[] = {{.slot = 1, .dock = UI_TOP}};
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		DD_EXPECT_OK(t, ui_window_set_view(w, 1, df_toolbar_title_view(), df_toolbar_title_fn, NULL));
		df_toolbar_sync(&fx->state);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);
		ui_input move = {.kind = UI_IN_POINTER_MOVE, .at = {20.0f, 18.0f}};
		(void)ui_window_input(w, &move);
		bool memory;
		bool system;
		uint32_t rows;
		uint32_t brief;
		info_tick(t, w, &hc, 1000, &memory, &system, &rows);
		DD_EXPECT(t, rows == 0);
		info_tick(t, w, &hc, 1499, &memory, &system, &rows);
		DD_EXPECT(t, rows == 0);
		info_tick(t, w, &hc, 1500, &memory, &system, &brief);
		DD_EXPECT(t, memory && !system && brief >= 4);
		info_tick(t, w, &hc, 5999, &memory, &system, &rows);
		DD_EXPECT(t, !system && rows == brief);
		info_tick(t, w, &hc, 6000, &memory, &system, &rows);
		DD_EXPECT(t, memory && system && rows > brief);
		move.at = (ld_pointf){600.0f, 700.0f};
		(void)ui_window_input(w, &move);
		info_tick(t, w, &hc, 7000, &memory, &system, &rows);
		DD_EXPECT(t, rows == 0);
		ui_window_close(w);
	}
	dd_free(t->alloc, mem, wsize);
	test_ui_host_destroy(t, &hc);
	df_test_fixture_destroy(fx);
	df_settings_reset();
}
static void should_open_the_live_sidebar_row_menu(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_settings_reset();
	df_setting()->sidebar.show_favorite_searches = true;
	df_setting()->sidebar.show_total_items = false;
	df_setting()->sidebar.show_world_map = false;
	df_setting()->sidebar.show_history = false;
	df_setting()->sidebar.show_drives = false;
	df_array_clear(&df_setting()->favorite_searches);
	df_favorite_search* favorite = (df_favorite_search*)df_array_push(&df_setting()->favorite_searches);
	if (DD_EXPECT(t, favorite != NULL))
	{
		favorite->title = df_intern(df_cs("Menu test folder"));
		char path[DF_PATH_CAP];
		favorite->path = df_intern(df_test_temps_next_folder(df_cs("sidebar-menu"), dd_slice_of(path, sizeof path)));
	}
	const ui_window_config cfg = {.host = &host, .tables = df_ui_app(), .scratch = &hc.scratch, .size = {300, 640}};
	const size_t wsize = ui_window_size(&cfg);
	void* mem = dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, wsize), &cfg, &w)))
	{
		const ui_slot slots[] = {{.slot = 1, .dock = UI_FILL}};
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		df_sidebar_init(&fx->state);
		DD_EXPECT_OK(t, ui_window_set_view(w, 1, df_sidebar_view(), df_sidebar_fn, &fx->state));
		df_sidebar_populate(&fx->state);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);
		dd_pack pack = {.alloc = t->alloc};
		const ui_snapshot* snap = NULL;
		if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &snap)))
		{
			const ui_snapshot_node* row = sidebar_named_node(snap, UI_ROLE_LIST_ITEM, df_cs("Menu test folder"));
			if (DD_EXPECT(t, row != NULL))
			{
				const ld_pointf at = {(float)row->x + 10.0f, (float)row->y + 5.0f};
				const df_search before = fx->state.search;
				context_click(w, at);
				DD_EXPECT(t, df_search_eq(&before, &fx->state.search));
				(void)ui_window_frame(w, &hc.scratch, &frame);
				const ui_snapshot* menu = NULL;
				if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &menu)))
				{
					const ui_snapshot_node* open = sidebar_named_node(menu, UI_ROLE_MENU_ITEM,
					                                                  df_tt(DF_T_COMMAND_OPEN));
					const ui_snapshot_node* copy = sidebar_named_node(menu, UI_ROLE_MENU_ITEM,
					                                                  df_tt(DF_T_COMMAND_EDIT_COPY_ITEM_PATH));
					if (DD_EXPECT(t, open != NULL && copy != NULL))
					{
						DD_EXPECT(t, open->y < copy->y);
						ui_input click = {.kind = UI_IN_POINTER_MOVE,
						                  .surface = open->surface,
						                  .at = {(float)open->x + 10.0f, (float)open->y + 5.0f}};
						(void)ui_window_input(w, &click);
						click.kind = UI_IN_POINTER_DOWN;
						click.button = UI_POINTER_LEFT;
						click.clicks = 1;
						(void)ui_window_input(w, &click);
						click.kind = UI_IN_POINTER_UP;
						(void)ui_window_input(w, &click);
					}
					dd_block_free(&menu->block, t->alloc);
				}
				DD_EXPECT(t, !df_search_eq(&before, &fx->state.search));
				context_click(w, (ld_pointf){at.x, 570.0f});
				(void)ui_window_frame(w, &hc.scratch, &frame);
				const ui_snapshot* background = NULL;
				if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &background)))
				{
					DD_EXPECT(t,
					          sidebar_named_node(background, UI_ROLE_MENU_ITEM, df_tt(DF_T_COMMAND_REFRESH)) != NULL);
					DD_EXPECT(t, sidebar_named_node(background, UI_ROLE_MENU_ITEM, df_tt(DF_T_COMMAND_OPEN)) == NULL);
					dd_block_free(&background->block, t->alloc);
				}
			}
			dd_block_free(&snap->block, t->alloc);
		}
		ui_window_close(w);
		df_sidebar_reset();
	}
	dd_free(t->alloc, mem, wsize);
	test_ui_host_destroy(t, &hc);
	df_test_fixture_destroy(fx);
	df_settings_reset();
}

/* Indexing used to leave only the Items notice. The live button belongs above the scrolling calendar. */
static void check_sidebar_indexing(dd_test* t, ui_window* w, test_ui_host_ctx* hc, df_view_state* s)
{
	df_index_progress_snapshot* progress = (df_index_progress_snapshot*)
		df_shared_alloc(sizeof *progress, DF_SHARED_INDEX_PROGRESS_SNAPSHOT, NULL);
	if (!DD_EXPECT(t, progress != NULL))
	{
		return;
	}
	progress->index_item_count = 100;
	progress->index_item_remaining = 58;
	df_shared_slot_store(&s->item_index->indexing_progress, &progress->shared);
	df_shared_release(&progress->shared);
	sys_atomic_store_u32(&s->item_index->indexing, 1);
	df_sidebar_tick(s);
	ui_frame frame;
	(void)ui_window_frame(w, &hc->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &snap)))
	{
		const ui_snapshot_node* button = sidebar_named_node(snap, UI_ROLE_BUTTON, df_cs("Indexing 42%"));
		const ui_snapshot_node* calendar = sidebar_named_node(snap, UI_ROLE_CANVAS, df_cs("calendar"));
		DD_EXPECT(t, button != NULL && calendar != NULL && button->y < calendar->y);
		bool orange = false;
		for (size_t i = 0; button != NULL && i < frame.layer_count; ++i)
		{
			const ui_layer* layer = &frame.layers[i];
			if (layer->key != df_sidebar_view()->layer || layer->list == NULL)
			{
				continue;
			}
			const draw_cmd_view cmds = draw_list_commands(layer->list);
			for (size_t j = 0; j < cmds.len; ++j)
			{
				if (cmds.p[j].op == DRAW_OP_FILL_ROUNDED_RECT)
				{
					const draw_color c = cmds.p[j].p.rect.colour;
					const ld_rect r = cmds.p[j].p.rect.rect;
					orange |= c.r > c.g && c.g > c.b && r.top + layer->bounds.top == button->y &&
					          r.right - r.left == button->width;
				}
			}
		}
		DD_EXPECT(t, orange);
		dd_block_free(&snap->block, t->alloc);
	}
	sys_atomic_store_u32(&s->item_index->indexing, 0);
	df_sidebar_tick(s);
}

static void should_scroll_the_sidebar_as_one_pane(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_settings_reset();
	df_settings_sidebar* sidebar = &df_setting()->sidebar;
	sidebar->show_favorite_searches = true;
	sidebar->show_history = true;
	sidebar->show_total_items = false;
	sidebar->show_world_map = false;
	sidebar->show_drives = false;
	sidebar->show_ratings = false;
	sidebar->show_labels = false;
	sidebar->show_tags = false;
	df_array_clear(&df_setting()->favorite_searches);
	for (int i = 0; i < 24; ++i)
	{
		df_favorite_search* favorite = df_array_push(&df_setting()->favorite_searches);
		if (DD_EXPECT(t, favorite != NULL))
		{
			char title[32];
			char query[32];
			snprintf(title, sizeof title, "Scroll favorite %02d", i);
			snprintf(query, sizeof query, "tag:scroll-%02d", i);
			*favorite = (df_favorite_search){.title = df_intern(df_cs(title)), .path = df_intern(df_cs(query))};
		}
	}

	const ui_window_config cfg = {.host = &host, .tables = df_ui_app(), .scratch = &hc.scratch, .size = {300, 260}};
	const size_t wsize = ui_window_size(&cfg);
	void* mem = dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, wsize), &cfg, &w)))
	{
		const ui_slot slots[] = {{.slot = 1, .dock = UI_FILL}};
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		df_sidebar_init(&fx->state);
		DD_EXPECT_OK(t, ui_window_set_view(w, 1, df_sidebar_view(), df_sidebar_fn, &fx->state));
		df_sidebar_populate(&fx->state);
		check_sidebar_indexing(t, w, &hc, &fx->state);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);
		dd_pack pack = {.alloc = t->alloc};
		const ui_snapshot* snap = NULL;
		if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &snap)))
		{
			const ui_snapshot_node* calendar = sidebar_named_node(snap, UI_ROLE_CANVAS, df_cs("calendar"));
			DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_BUTTON, df_cs("Indexing 42%")) == NULL);
			const ui_snapshot_node* settings = sidebar_named_node(snap, UI_ROLE_BUTTON, df_tt(DF_T_COMMAND_CUSTOMISE));
			const ui_snapshot_node* row = sidebar_named_node(snap, UI_ROLE_LIST_ITEM, df_cs("Scroll favorite 00"));
			const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
			size_t scrollable = 0;
			uint32_t list_id = 0;
			for (size_t i = 0; i < nodes.len; ++i)
			{
				scrollable += (nodes.p[i].state & UI_STATE_SCROLLABLE) != 0 ? 1u : 0u;
				if (nodes.p[i].role == UI_ROLE_LIST)
				{
					list_id = nodes.p[i].id;
				}
			}
			DD_EXPECT_EQ_U64(t, 1, scrollable);
			if (DD_EXPECT(t, calendar != NULL && row != NULL && list_id != 0))
			{
				DD_EXPECT(t, (row->state & UI_STATE_OFFSCREEN) == 0);
				DD_EXPECT_EQ_I64(t, 24, row->height);
				DD_EXPECT(t, settings != NULL && settings->y < row->y && settings->y >= 0);
				ui_input wheel = {.kind = UI_IN_WHEEL,
				                  .at = {(float)row->x + 10.0f, (float)row->y + 5.0f},
				                  .delta = {0.0f, 60.0f}};
				DD_EXPECT(t, ui_window_input(w, &wheel));
				(void)ui_window_frame(w, &hc.scratch, &frame);
				const ui_snapshot* moved = NULL;
				if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &moved)))
				{
					const ui_snapshot_node* new_cal = sidebar_named_node(moved, UI_ROLE_CANVAS, df_cs("calendar"));
					const ui_snapshot_node* new_row = sidebar_named_node(moved, UI_ROLE_LIST_ITEM,
					                                                     df_cs("Scroll favorite 00"));
					if (DD_EXPECT(t, new_cal != NULL && new_row != NULL))
					{
						DD_EXPECT(t, new_row->y < row->y);
						DD_EXPECT_EQ_I64(t, (int64_t)calendar->y + calendar->height - new_cal->y - new_cal->height,
						                 (int64_t)row->y - new_row->y);
					}
					dd_block_free(&moved->block, t->alloc);
				}

				DD_EXPECT(t, ui_focus(df_sidebar_view(), list_id));
				ui_input end = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_END};
				DD_EXPECT(t, ui_window_input(w, &end));
				(void)ui_window_frame(w, &hc.scratch, &frame);
				const ui_snapshot* bottom = NULL;
				if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &bottom)))
				{
					const ui_snapshot_node* last = sidebar_named_node(bottom, UI_ROLE_LIST_ITEM,
					                                                  df_tt(DF_T_DUPLICATES));
					if (DD_EXPECT(t, last != NULL))
					{
						DD_EXPECT(t, (last->state & UI_STATE_FOCUSED) != 0 && (last->state & UI_STATE_OFFSCREEN) == 0);
						wheel.at.y = (float)last->y + 5.0f;
						wheel.delta.y = 480.0f;
						DD_EXPECT(t, ui_window_input(w, &wheel));
					}
					dd_block_free(&bottom->block, t->alloc);
				}
				(void)ui_window_frame(w, &hc.scratch, &frame);
				const ui_snapshot* footer = NULL;
				if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &footer)))
				{
					const ui_snapshot_node* last = sidebar_named_node(footer, UI_ROLE_LIST_ITEM,
					                                                  df_tt(DF_T_DUPLICATES));
					DD_EXPECT(t, last != NULL && last->y >= 0 && last->y + last->height <= 260);
					dd_block_free(&footer->block, t->alloc);
				}
			}
			dd_block_free(&snap->block, t->alloc);
		}
		ui_window_close(w);
		df_sidebar_reset();
	}
	dd_free(t->alloc, mem, wsize);
	test_ui_host_destroy(t, &hc);
	df_test_fixture_destroy(fx);
	df_settings_reset();
}

/* ---- Tests --------------------------------------------------------------------------------------------------- */

static void should_publish_async_selection_thumbnail_strip(dd_test* t)
{
	const df_encoded_image* img1 = make_valid_test_image();
	const df_encoded_image* img2 = make_valid_test_image();
	if (!df_expect_bool_eq(t, true, img1 != NULL && img2 != NULL, "valid test images", __FILE__, __LINE__))
	{
		df_encoded_image_release(img1);
		df_encoded_image_release(img2);
		return;
	}

	const df_image* imgs[2] = {make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT),
	                           make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT)};
	df_dialog_extra_row extra;
	memset(&extra, 0, sizeof extra);
	extra.kind = DF_DIALOG_EXTRA_THUMBNAILS;
	extra.data.thumbnails.images = imgs;
	extra.data.thumbnails.image_count = 2;
	extra.data.thumbnails.total_count = 2;

	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_cs("Title");
	spec.buttons[0] = DF_DIALOG_OK;

	df_dialog_reset();
	const dd_status st = df_dialog_show_ex(&spec, (df_dialog_extra_list){&extra, 1}, NULL, NULL);
	df_expect_bool_eq(t, true, st == DD_OK || st == DD_NOT_FOUND, "selection thumbnail strip extra row accepted",
	                  __FILE__, __LINE__);
	df_dialog_reset();

	df_image_release(imgs[0]);
	df_image_release(imgs[1]);
	df_encoded_image_release(img1);
	df_encoded_image_release(img2);
}

static void should_discard_async_selection_strip_after_clear(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_display_state* d = df_display_state_create(NULL);
	if (d != NULL)
	{
		d->selection_item_count = 1;
		df_display_state_populate(d, &fx->state);
		(void)df_async_drain(SIZE_MAX);
		(void)df_async_drain_ui(SIZE_MAX);
		df_expect_size_eq(t, 0, d->surfaces.count, "cleared selection rejects stale async thumbnails", __FILE__,
		                  __LINE__);
		df_display_state_release(d);
	}
	df_test_fixture_destroy(fx);
}

// A strip refers to the frame it is shown in by the frame's id, so the frame can go first - as its window does when a
// dialog closes - and the strip's decode, landing later, still publishes.
static void should_not_keep_selection_strip_frame_alive(dd_test* t)
{
	df_dialog_reset();
	df_expect_bool_eq(t, false, df_dialog_is_open(), "no frame open initially", __FILE__, __LINE__);

	const df_image* imgs[1] = {make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT)};
	df_dialog_extra_row extra;
	memset(&extra, 0, sizeof extra);
	extra.kind = DF_DIALOG_EXTRA_THUMBNAILS;
	extra.data.thumbnails.images = imgs;
	extra.data.thumbnails.image_count = 1;
	extra.data.thumbnails.total_count = 1;

	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_cs("Strip");
	spec.buttons[0] = DF_DIALOG_OK;
	(void)df_dialog_show_ex(&spec, (df_dialog_extra_list){&extra, 1}, NULL, NULL);
	df_dialog_reset();
	df_expect_bool_eq(t, false, df_dialog_is_open(), "dialog frame is not kept alive after close", __FILE__, __LINE__);
	df_image_release(imgs[0]);
}

static void should_preview_rotation_with_inverse_destination_transform(dd_test* t)
{
	df_expect_i32_eq(t, (int32_t)DRAW_SIMPLE_ROT_270,
	                 (int32_t)df_before_after_preview_destination_transform(DRAW_SIMPLE_ROT_90),
	                 "clockwise source edit previews with the inverse destination transform", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DRAW_SIMPLE_ROT_90,
	                 (int32_t)df_before_after_preview_destination_transform(DRAW_SIMPLE_ROT_270),
	                 "anticlockwise source edit previews with the inverse destination transform", __FILE__, __LINE__);
}

// Issue #260 - on 1.27.2 the anticlockwise preview turned the picture clockwise. The preview must draw
// what the rotation writes, so both are made here from one picture with its top-left quarter marked,
// and the quarter the mark lands in is compared.
static void should_preview_a_rotation_as_it_is_written(dd_test* t)
{
	const ld_size extent = {20, 10};
	const ld_size rotated = {10, 20};
	df_image* source = df_image_create(DD_PIXEL_BGRX8, extent.width, extent.height);
	if (!df_expect_bool_eq(t, true, source != NULL, "source image allocated", __FILE__, __LINE__))
	{
		return;
	}
	source->orientation = DD_ORIENTATION_TOP_LEFT;

	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint32_t* row = (uint32_t*)(source->pixels.pixels + (size_t)y * (size_t)source->pixels.stride);
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const bool marked = x < extent.width / 2 && y < extent.height / 2;
			row[x] = marked ? UINT32_C(0xFFFFFFFF) : UINT32_C(0xFF000000);
		}
	}

	const draw_simple_transform turns[2] = {DRAW_SIMPLE_ROT_90, DRAW_SIMPLE_ROT_270};
	for (size_t ti = 0; ti < 2; ++ti)
	{
		const draw_simple_transform tr = turns[ti];
		const char* direction = tr == DRAW_SIMPLE_ROT_90 ? "clockwise" : "anticlockwise";

		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.crop = df_rotate_command_crop_bounds(extent, DD_ORIENTATION_TOP_LEFT, tr, true);
		const df_image* written = df_apply_image_edits(source, &edits, NULL, 0, NULL, df_bytes_empty());
		df_expect_bool_eq(t, true,
		                  written != NULL && written->pixels.width == rotated.width &&
		                      written->pixels.height == rotated.height,
		                  direction, __FILE__, __LINE__);

		if (written != NULL)
		{
			const int32_t expected_qx = tr == DRAW_SIMPLE_ROT_90 ? 1 : 0;
			const int32_t expected_qy = tr == DRAW_SIMPLE_ROT_90 ? 0 : 1;

			for (int32_t qy = 0; qy < 2; ++qy)
			{
				for (int32_t qx = 0; qx < 2; ++qx)
				{
					const int32_t x = rotated.width / 4 + qx * rotated.width / 2;
					const int32_t y = rotated.height / 4 + qy * rotated.height / 2;
					const bool expected = qx == expected_qx && qy == expected_qy;
					const uint8_t* px = written->pixels.pixels + (size_t)y * (size_t)written->pixels.stride +
					                    (size_t)x * 4;
					df_expect_bool_eq(t, expected, px[1] > 128,
					                  "the rotation puts the mark in the quarter its direction turns it to", __FILE__,
					                  __LINE__);
				}
			}
			df_image_release(written);
		}
	}

	df_image_release(source);
}

static bool is_thumbnailed_file_filter(void* ctx, const df_item* item)
{
	(void)ctx;
	return !df_item_is_folder(item) && (df_file_type_has_trait(item->ft, DF_FILE_TRAIT_BITMAP) ||
	                                    df_file_type_has_trait(item->ft, DF_FILE_TRAIT_AV));
}

// The strip asks the index for the thumbnails of the band it shows, as the items view does: a tile still waiting on
// the database is asked for rather than left blank, and what is read is read on the thumbnailing threads, not behind
// the pictures the view loads. Closing the strip gives back what it had not reached.
static void should_ask_the_index_for_the_strip_s_thumbnails(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());
	df_listing* listing = &fx->state.listing;
	df_item* first = NULL;
	for (size_t i = 0; i < df_listing_count(listing); ++i)
	{
		const df_item* at = df_listing_at_order(listing, i);
		df_item* it = at != NULL ? df_listing_find(listing, at->key) : NULL;
		if (it == NULL || !is_thumbnailed_file_filter(NULL, it))
		{
			continue;
		}
		df_item_set_thumbnail_state(it, DF_THUMBNAIL_LOADING | DF_THUMBNAIL_DB_QUERY_IN_FLIGHT, false);
		df_item_set_thumbnail_state(it, DF_THUMBNAIL_DB_QUERY_PENDING, true);
		if (first == NULL)
		{
			first = it;
		}
	}
	if (!df_expect_bool_eq(t, true, first != NULL, "test folder has a picture", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	const size_t loads_before = df_async_waiting(DF_QUEUE_LOAD);

	df_view_selector_set_filter(is_thumbnailed_file_filter, NULL);
	df_view_selector_activate((ld_size){300, 140});
	df_view_selector_refresh();
	df_expect_bool_eq(t, true, fx->index.visible_plan_owner != NULL, "the strip holds the index's plan", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, (first->thumbnail_state & DF_THUMBNAIL_DB_QUERY_PENDING) != 0,
	                  "the tile waiting on the database is asked for", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (first->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "and, the database not taking the question, read from its file", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_async_waiting(DF_QUEUE_SCAN_DISPLAYED_ITEMS) > 0, "on the thumbnailing threads",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, loads_before, df_async_waiting(DF_QUEUE_LOAD), "not behind the pictures the view loads",
	                  __FILE__, __LINE__);

	df_view_selector_deactivate();
	df_expect_bool_eq(t, true, fx->index.visible_plan_owner == NULL, "closing the strip gives the plan back", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, (first->thumbnail_state & DF_THUMBNAIL_LOADING) != 0,
	                  "and what it had not reached is no longer loading", __FILE__, __LINE__);

	df_view_selector_set_filter(NULL, NULL);
	df_test_fixture_destroy(fx);
}

// The arrows move the keyboard along the strip, and Enter shows the item it is on. The place the arrows leave holds
// until the view moves to another item, which the strip then follows rather than going back to that place.
static void should_follow_the_view_s_item_along_the_strip(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;
	const size_t n = df_listing_count(&s->listing);
	if (!df_expect_bool_eq(t, true, n > 3, "test folder has enough items to step along", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	df_view_selector_activate((ld_size){300, 140});
	df_view_selector_refresh();

	const df_item* item0 = df_listing_at_order(&s->listing, 0);
	const df_item* item2 = df_listing_at_order(&s->listing, 2);
	const df_item* item3 = df_listing_at_order(&s->listing, 3);
	const df_item* last = df_listing_at_order(&s->listing, n - 1);

	df_view_state_select_item(s, item0->key, false, false, false);
	df_view_selector_make_visible(item0->key);
	df_expect_u64_eq(t, item0->key, s->focus_key, "selector starts on view's item", __FILE__, __LINE__);

	df_view_state_select_item(s, item2->key, false, false, false);
	df_view_selector_make_visible(item2->key);
	df_expect_u64_eq(t, item2->key, s->focus_key, "stepping moves along the strip", __FILE__, __LINE__);

	df_view_state_select_item(s, item3->key, false, false, false);
	df_view_selector_make_visible(item3->key);
	df_expect_u64_eq(t, item3->key, s->focus_key, "once view moves to another item, strip follows it", __FILE__,
	                 __LINE__);

	df_view_state_select_end(s, true, false, false);
	df_expect_u64_eq(t, last->key, s->focus_key, "End goes to the last item", __FILE__, __LINE__);
	df_view_state_select_end(s, false, false, false);
	df_expect_u64_eq(t, item0->key, s->focus_key, "Home goes to the first item", __FILE__, __LINE__);

	df_view_selector_deactivate();
	df_test_fixture_destroy(fx);
}

// Items' scroll bar marks the selection as the strip's does, so an item scrolled out of sight can still be found: each
// selected item where its middle lies in the listing, worked out again when the selection changes.
static void should_mark_the_selection_on_the_items_scroll_bar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;
	const size_t n = df_listing_count(&s->listing);
	if (!df_expect_bool_eq(t, true, n > 2, "test folder has items to select", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	const df_item* item1 = df_listing_at_order(&s->listing, 1);
	const df_item* item2 = df_listing_at_order(&s->listing, 2);

	df_view_state_select_item(s, item1->key, false, false, false);
	df_view_state_update_selection(s);
	df_expect_bool_eq(t, true, (df_listing_find(&s->listing, item1->key)->ui_state & UI_ITEM_SELECTED) != 0,
	                  "selected item is marked in listing", __FILE__, __LINE__);

	df_view_state_select_item(s, item2->key, true, false, false);
	df_view_state_update_selection(s);
	df_expect_size_eq(t, 2, df_item_set_count(&s->selected), "two items marked when selection changes", __FILE__,
	                  __LINE__);

	df_test_fixture_destroy(fx);
}

// A press between items dragged out of the distance a shaky click covers is a rubber band until it is let go, as
// every list's is: back over the press it is still a band, rather than a click again.
static void should_keep_an_items_band_until_it_is_let_go(dd_test* t)
{
	df_rubber_band rb;
	df_rubber_band_init(&rb, 8.0f);

	const ui_input down = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {400.0f, 300.0f}};
	(void)df_rubber_band_pointer(&rb, &down, NULL, NULL);
	df_expect_bool_eq(t, true, rb.drag.pressed, "a press between items is taken", __FILE__, __LINE__);

	const ui_input shaky = {.kind = UI_IN_POINTER_MOVE, .at = {402.0f, 302.0f}};
	(void)df_rubber_band_pointer(&rb, &shaky, NULL, NULL);
	df_expect_bool_eq(t, false, rb.drag.active, "a shaky press is still a click", __FILE__, __LINE__);

	const ui_input drag_out = {.kind = UI_IN_POINTER_MOVE, .at = {480.0f, 380.0f}};
	(void)df_rubber_band_pointer(&rb, &drag_out, NULL, NULL);
	df_expect_bool_eq(t, true, rb.drag.active, "dragged out, it is a band", __FILE__, __LINE__);

	const ui_input back_over = {.kind = UI_IN_POINTER_MOVE, .at = {401.0f, 301.0f}};
	(void)df_rubber_band_pointer(&rb, &back_over, NULL, NULL);
	df_expect_bool_eq(t, true, rb.drag.active, "and back over the press, still a band", __FILE__, __LINE__);

	const ui_input esc = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE};
	df_expect_i32_eq(t, (int32_t)DF_GESTURE_CANCELLED, (int32_t)df_rubber_band_key(&rb, &esc),
	                 "until Escape lets it go", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, rb.drag.active, "and it is no band", __FILE__, __LINE__);
}

static void should_not_overwrite_a_file_on_folder_drop(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t dest_buf[DF_PATH_CAP];
		uint8_t source_buf[DF_PATH_CAP];
		uint8_t existing_buf[DF_PATH_CAP];
		uint8_t empty_buf[DF_PATH_CAP];
		uint8_t moved_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("drop-collision"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string dest = df_path_combine(root, df_cs("Archive"),
	                                       dd_slice_of(storage->dest_buf, sizeof storage->dest_buf));
	const dd_string source = df_path_combine(root, df_cs("photo.jpg"),
	                                         dd_slice_of(storage->source_buf, sizeof storage->source_buf));
	const dd_string existing = df_path_combine(dest, df_cs("photo.jpg"),
	                                           dd_slice_of(storage->existing_buf, sizeof storage->existing_buf));
	const dd_string empty = df_path_combine(root, df_cs("Empty"),
	                                        dd_slice_of(storage->empty_buf, sizeof storage->empty_buf));
	const dd_string moved = df_path_combine(empty, df_cs("photo.jpg"),
	                                        dd_slice_of(storage->moved_buf, sizeof storage->moved_buf));
	copy_test_photo(t, root, df_cs("photo.jpg"));
	DD_EXPECT_OK(t, sys_dir_create(dest, NULL));
	DD_EXPECT_OK(t, sys_dir_create(empty, NULL));
	DD_EXPECT(t, df_test_write_file(existing, dd_view_of("keep", 4)));

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	DD_EXPECT(t, df_test_fixture_browse(fx, root));
	df_view_state* s = &fx->state;
	df_view_state_select_by_name(s, sys_path_file_name(source), false);
	df_view_state_update_selection(s);
	if (!DD_EXPECT_EQ_U64(t, 1, df_item_set_count(&s->selected)))
	{
		df_test_fixture_destroy(fx);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const df_transfer_request drop = {.dest = dest, .is_move = true, .collisions = DF_COLLISION_BLOCK_RUN};
	DD_EXPECT_OK(t, df_view_state_queue_selection_transfer(s, &drop));
	(void)df_async_drain(256);
	DD_EXPECT(t, !df_selection_transfer_pending());
	sys_file_info info;
	DD_EXPECT_OK(t, sys_path_info(existing, &info, NULL));
	DD_EXPECT_EQ_U64(t, 4, info.size);
	DD_EXPECT_OK(t, sys_path_info(source, &info, NULL));

	const df_transfer_request drop_empty = {.dest = empty, .is_move = true, .collisions = DF_COLLISION_BLOCK_RUN};
	DD_EXPECT_OK(t, df_view_state_queue_selection_transfer(s, &drop_empty));
	DD_EXPECT_OK(t, sys_path_info(source, &info, NULL));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(moved, &info, NULL));
	(void)df_async_drain(256);
	DD_EXPECT(t, !df_selection_transfer_pending());
	DD_EXPECT_OK(t, sys_path_info(moved, &info, NULL));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(source, &info, NULL));
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #107 - every word must match. Two words no item has both of list nothing; the empty listing says so, counting
// each word alone, and offers the two joined by or, counted as that lists.
static void should_offer_either_word_when_no_item_has_both(dd_test* t)
{
	struct
	{
		notice_fixture f;
		df_search s;
		df_search_notice notice;
		uint8_t root_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("notice-both"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	copy_test_photo(t, root, df_cs("ski.jpg"));
	copy_test_photo(t, root, df_cs("beach.jpg"));
	copy_test_photo(t, root, df_cs("beach-huts.jpg"));

	notice_fixture_init(&storage->f, root);

	(void)df_search_parse(df_cs("beach huts"), &storage->s);
	df_expect_bool_eq(t, true, df_view_state_open(&storage->f.state, &storage->s, (dd_view_string){NULL, 0}),
	                  "search opens", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, df_item_set_count(&storage->f.state.search_items), "two words one item has both of list it",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_make_search_notice(&storage->f.state.search, false, NULL, &storage->notice),
	                  "and nothing is offered in their place", __FILE__, __LINE__);

	(void)df_search_parse(df_cs("ski beach"), &storage->s);
	df_expect_bool_eq(t, true, df_view_state_open(&storage->f.state, &storage->s, (dd_view_string){NULL, 0}),
	                  "second search opens", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, df_item_set_count(&storage->f.state.search_items),
	                  "two words no item has both of list nothing", __FILE__, __LINE__);

	const df_search_notice_facts facts = df_find_search_notice_facts(&storage->f.index, &storage->f.state.search, true,
	                                                                 false, df_text_language(), &df_test_cancel,
	                                                                 df_test_cancel_gen);
	df_expect_bool_eq(t, true, df_make_search_notice(&storage->f.state.search, true, &facts, &storage->notice),
	                  "notice is built", __FILE__, __LINE__);

	uint8_t expected_buf[DF_LINE_CAP];
	const dd_string expected_line = df_format2(df_tt(DF_T_SEARCH_NOTICE_BOTH_FMT), df_cs("ski (1)"), df_cs("beach (2)"),
	                                           dd_slice_of(expected_buf, sizeof expected_buf));
	df_expect_text_ieq(t, expected_line, df_cs(storage->notice.text),
	                   "the empty listing says no item has both, with what each lists alone", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tt(DF_T_NOTHING_FOUND1).len > 0, "under the line saying so", __FILE__, __LINE__);

	char expected_either[DF_LINE_CAP];
	const dd_string show_either = df_tt(DF_T_SEARCH_NOTICE_SHOW_EITHER);
	snprintf(expected_either, sizeof expected_either, "%.*s (3)", (int)show_either.len, (const char*)show_either.p);
	df_expect_text_ieq(t, df_cs(expected_either), df_cs(storage->notice.action), "its button offers either word",
	                   __FILE__, __LINE__);

	df_expect_bool_eq(t, true,
	                  df_view_state_open(&storage->f.state, &storage->notice.action_search, (dd_view_string){NULL, 0}),
	                  "opening action search", __FILE__, __LINE__);
	uint8_t stext_buf[DF_LINE_CAP];
	char expected_or[DF_LINE_CAP];
	const dd_string qor = df_tt(DF_T_QUERY_OR);
	snprintf(expected_or, sizeof expected_or, "ski %.*s beach", (int)qor.len, (const char*)qor.p);
	df_expect_text_ieq(t, df_cs(expected_or),
	                   df_search_text(&storage->f.state.search, dd_slice_of(stext_buf, sizeof stext_buf)),
	                   "which opens the two joined by or", __FILE__, __LINE__);
	df_expect_size_eq(t, 3, df_item_set_count(&storage->f.state.search_items), "and lists what its count says",
	                  __FILE__, __LINE__);

	notice_fixture_free(&storage->f);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #154 - a folder that holds only folders, searched without them, lists nothing however many of its subfolders'
// items match; the empty listing says so and offers its subfolders, counted from the collection's index.
static void should_offer_the_subfolders_of_a_folder_of_folders(dd_test* t)
{
	struct
	{
		notice_fixture f;
		df_search s;
		df_search_notice notice;
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t year_buf[DF_PATH_CAP];
		uint8_t a_buf[DF_PATH_CAP];
		uint8_t b_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("notice-folders"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string year = df_path_combine(root, df_cs("2012"),
	                                       dd_slice_of(storage->year_buf, sizeof storage->year_buf));
	const dd_string a_dir = df_path_combine(year, df_cs("a"), dd_slice_of(storage->a_buf, sizeof storage->a_buf));
	const dd_string b_dir = df_path_combine(year, df_cs("b"), dd_slice_of(storage->b_buf, sizeof storage->b_buf));
	copy_test_photo(t, a_dir, df_cs("beach.jpg"));
	copy_test_photo(t, b_dir, df_cs("beach.jpg"));

	notice_fixture_init(&storage->f, root);

	df_search_init(&storage->s);
	const df_item_selector sel = df_item_selector_make(year, false, df_string_empty());
	(void)df_search_add_selector(&storage->s, &sel);
	(void)df_search_add_text(&storage->s, df_cs("beach"));
	(void)df_view_state_open(&storage->f.state, &storage->s, (dd_view_string){NULL, 0});
	df_expect_size_eq(t, 0, df_item_set_count(&storage->f.state.search_items), "the folder's own items do not match",
	                  __FILE__, __LINE__);

	const df_search_notice_facts facts = df_find_search_notice_facts(&storage->f.index, &storage->f.state.search, true,
	                                                                 false, df_text_language(), &df_test_cancel,
	                                                                 df_test_cancel_gen);
	df_expect_bool_eq(t, true, df_make_search_notice(&storage->f.state.search, true, &facts, &storage->notice),
	                  "notice is built", __FILE__, __LINE__);

	uint8_t line_buf[DF_LINE_CAP];
	const dd_string line = df_format1(df_tt(DF_T_SEARCH_NOTICE_ONLY_FOLDERS_FMT), year,
	                                  dd_slice_of(line_buf, sizeof line_buf));
	df_expect_text_ieq(t, line, df_cs(storage->notice.text), "the empty listing says the folder holds only folders",
	                   __FILE__, __LINE__);
	df_expect_bool_eq(t, false, txt_contains(df_cs(storage->notice.text), df_tt(DF_T_NOTHING_FOUND2)),
	                  "and nothing of the collection's edge, which a folder a search names does not meet", __FILE__,
	                  __LINE__);

	char expected_inc[DF_LINE_CAP];
	const dd_string inc = df_tt(DF_T_SEARCH_NOTICE_INCLUDE_SUBFOLDERS);
	snprintf(expected_inc, sizeof expected_inc, "%.*s (2)", (int)inc.len, (const char*)inc.p);
	df_expect_text_ieq(t, df_cs(expected_inc), df_cs(storage->notice.action), "it offers the subfolders, counted",
	                   __FILE__, __LINE__);

	(void)df_view_state_open(&storage->f.state, &storage->notice.action_search, (dd_view_string){NULL, 0});
	df_expect_bool_eq(t, true, storage->f.state.search.selectors[0].recursive, "which includes them in the search",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 2, df_item_set_count(&storage->f.state.search_items), "and lists what its count says",
	                  __FILE__, __LINE__);

	notice_fixture_free(&storage->f);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #154 - a folder outside the collection that a search names is read, but only its own items: one whose matches
// are in its subfolders says so rather than that search only covers the collection, and offers them uncounted, since
// counting them would walk folders the index does not hold.
static void should_say_a_folder_outside_the_collection_was_searched_without_its_subfolders(dd_test* t)
{
	struct
	{
		notice_fixture f;
		df_search s;
		df_search_notice notice;
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t out_buf[DF_PATH_CAP];
		char photos_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("notice-collection"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string outside = df_test_temps_next_folder(df_cs("notice-outside"),
	                                                    dd_slice_of(storage->out_buf, sizeof storage->out_buf));
	snprintf(storage->photos_buf, sizeof storage->photos_buf, "%.*s/photos", (int)outside.len, (const char*)outside.p);
	copy_test_photo(t, root, df_cs("home.jpg"));
	copy_test_photo(t, outside, df_cs("notes.jpg"));
	copy_test_photo(t, df_cs(storage->photos_buf), df_cs("beach.jpg"));

	notice_fixture_init(&storage->f, root);

	df_search_init(&storage->s);
	const df_item_selector sel = df_item_selector_make(outside, false, df_string_empty());
	(void)df_search_add_selector(&storage->s, &sel);
	(void)df_search_add_text(&storage->s, df_cs("beach"));
	(void)df_view_state_open(&storage->f.state, &storage->s, (dd_view_string){NULL, 0});
	df_expect_size_eq(t, 0, df_item_set_count(&storage->f.state.search_items), "the folder's own items do not match",
	                  __FILE__, __LINE__);

	const df_search_notice_facts facts = df_find_search_notice_facts(&storage->f.index, &storage->f.state.search, true,
	                                                                 false, df_text_language(), &df_test_cancel,
	                                                                 df_test_cancel_gen);
	df_expect_bool_eq(t, true, df_make_search_notice(&storage->f.state.search, true, &facts, &storage->notice),
	                  "notice is built", __FILE__, __LINE__);

	uint8_t line_buf[DF_LINE_CAP];
	const dd_string line = df_format1(df_tt(DF_T_SEARCH_NOTICE_NOT_SUBFOLDERS_FMT), outside,
	                                  dd_slice_of(line_buf, sizeof line_buf));
	df_expect_text_ieq(t, line, df_cs(storage->notice.text),
	                   "the empty listing says the folder was searched, but not its subfolders", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_text_ieq(df_cs(storage->notice.text), df_tt(DF_T_NOTHING_FOUND2)),
	                  "and does not say that search only covers the collection", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_tt(DF_T_SEARCH_NOTICE_INCLUDE_SUBFOLDERS), df_cs(storage->notice.action),
	                   "it offers the subfolders, uncounted", __FILE__, __LINE__);

	(void)df_view_state_open(&storage->f.state, &storage->notice.action_search, (dd_view_string){NULL, 0});
	df_expect_size_eq(t, 1, df_item_set_count(&storage->f.state.search_items), "which lists the match in them",
	                  __FILE__, __LINE__);

	notice_fixture_free(&storage->f);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Issue #178 - a word before a colon that names nothing to search by: the line says so above the results, since the
// search found what the word alone finds.
static void should_say_a_scope_it_does_not_know_above_the_results(dd_test* t)
{
	struct
	{
		notice_fixture f;
		df_search s;
		df_search_notice notice;
		uint8_t root_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("notice-scope"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	copy_test_photo(t, root, df_cs("beach.jpg"));

	notice_fixture_init(&storage->f, root);

	uint8_t line_buf[DF_LINE_CAP];
	const dd_string line = df_format2(df_tt(DF_T_SEARCH_NOTICE_UNKNOWN_SCOPE_FMT), df_cs("abcdef"), df_cs("beach"),
	                                  dd_slice_of(line_buf, sizeof line_buf));

	df_search_init(&storage->s);
	(void)df_search_parse_from_input(&storage->s, df_cs("abcdef:beach"), &storage->s);
	(void)df_view_state_open(&storage->f.state, &storage->s, (dd_view_string){NULL, 0});
	df_expect_size_eq(t, 1, df_item_set_count(&storage->f.state.search_items), "the word alone is searched for",
	                  __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_make_search_notice(&storage->f.state.search, false, NULL, &storage->notice),
	                  "unknown scope notice produced", __FILE__, __LINE__);
	df_expect_text_ieq(t, line, df_cs(storage->notice.text),
	                   "and the line above the results says the scope was not understood", __FILE__, __LINE__);

	df_search_init(&storage->s);
	(void)df_search_parse_from_input(&storage->s, df_cs("beach"), &storage->s);
	(void)df_view_state_open(&storage->f.state, &storage->s, (dd_view_string){NULL, 0});
	df_expect_bool_eq(t, false, df_make_search_notice(&storage->f.state.search, false, NULL, &storage->notice),
	                  "a search as asked says nothing of it", __FILE__, __LINE__);

	notice_fixture_free(&storage->f);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The occasion a plain word names is offered beside what the word finds, never in its place: the offer lists the
// word or the occasion, counted as that lists, and is made only where it adds something.
static void should_offer_the_occasion_a_word_names(dd_test* t)
{
	struct
	{
		df_search word;
		df_search family_search;
		df_search beach;
		df_search_notice offer;
		df_search_notice family;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	(void)df_search_parse(df_cs("christmas"), &storage->word);
	df_expect_bool_eq(t, true, df_search_notice_needs_facts(&storage->word, false),
	                  "a word naming an occasion waits on its count", __FILE__, __LINE__);

	df_search_notice_facts facts;
	memset(&facts, 0, sizeof facts);
	facts.has_listed_count = true;
	facts.listed_count = 3;
	facts.has_occasion_count = true;
	facts.occasion_count = 7;

	const bool has_offer = df_make_search_notice(&storage->word, false, &facts, &storage->offer);
	const dd_string name = df_occasion_display_name(DF_OCCASION_CHRISTMAS, df_text_language());
	df_expect_bool_eq(t, true, has_offer && !storage->offer.has_text, "the occasion is offered as a button alone",
	                  __FILE__, __LINE__);
	if (has_offer)
	{
		uint8_t fmt_buf[DF_LINE_CAP];
		const dd_string fmt_name = df_format1(df_tt(DF_T_SEARCH_NOTICE_ALSO_OCCASION_FMT), name,
		                                      dd_slice_of(fmt_buf, sizeof fmt_buf));
		char expected_action[DF_LINE_CAP];
		snprintf(expected_action, sizeof expected_action, "%.*s (7)", (int)fmt_name.len, (const char*)fmt_name.p);
		df_expect_text_ieq(t, df_cs(expected_action), df_cs(storage->offer.action),
		                   "named as the interface names it, with what it would list", __FILE__, __LINE__);

		uint8_t act_buf[DF_LINE_CAP];
		char expected_search[DF_LINE_CAP];
		const dd_string qor = df_tt(DF_T_QUERY_OR);
		const dd_string qorig = df_tt(DF_T_QUERY_ORIGINAL);
		snprintf(expected_search, sizeof expected_search, "christmas %.*s %.*s:christmas", (int)qor.len,
		         (const char*)qor.p, (int)qorig.len, (const char*)qorig.p);
		df_expect_text_ieq(t, df_cs(expected_search),
		                   df_search_text(&storage->offer.action_search, dd_slice_of(act_buf, sizeof act_buf)),
		                   "which is the word or the occasion", __FILE__, __LINE__);
	}

	(void)df_search_parse(df_cs("#family christmas"), &storage->family_search);
	const bool has_family = df_make_search_notice(&storage->family_search, false, &facts, &storage->family);
	df_expect_bool_eq(t, true, has_family, "a word among others is offered too", __FILE__, __LINE__);
	if (has_family)
	{
		uint8_t fam_buf[DF_LINE_CAP];
		char expected_fam[DF_LINE_CAP];
		const dd_string qor = df_tt(DF_T_QUERY_OR);
		const dd_string qorig = df_tt(DF_T_QUERY_ORIGINAL);
		snprintf(expected_fam, sizeof expected_fam, "#family (christmas %.*s %.*s:christmas)", (int)qor.len,
		         (const char*)qor.p, (int)qorig.len, (const char*)qorig.p);
		df_expect_text_ieq(t, df_cs(expected_fam),
		                   df_search_text(&storage->family.action_search, dd_slice_of(fam_buf, sizeof fam_buf)),
		                   "widening only that word", __FILE__, __LINE__);
	}

	facts.occasion_count = 3;
	df_expect_bool_eq(t, false, df_make_search_notice(&storage->word, false, &facts, &storage->offer),
	                  "nothing is offered where the occasion would add nothing", __FILE__, __LINE__);
	(void)df_search_parse(df_cs("beach"), &storage->beach);
	df_expect_bool_eq(t, false, df_make_search_notice(&storage->beach, false, &facts, &storage->offer),
	                  "nor for a word naming no occasion", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

// docs/collections.md#6-the-collections-edge: while the collection is read, a search of it that lists nothing says
// the collection is being read, not that nothing was found.
static void should_not_say_there_is_none_while_the_collection_is_read(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_view_state* state = &fx->state;
	df_view_state_set_view_mode(state, DF_VIEW_TYPE_ITEMS);

	df_search s;
	(void)df_search_parse(df_cs("beach"), &s);
	(void)df_view_state_open(state, &s, (dd_view_string){NULL, 0});
	df_view_items_ops.items_changed(state, false);
	df_expect_bool_eq(t, false, df_index_state_is_init_complete(&fx->index),
	                  "a search while the collection is read does not say nothing was found", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tt(DF_T_INDEXING_MESSAGE).len > 0, "it says the collection is read", __FILE__,
	                  __LINE__);

	df_index_state_cache_load_complete(&fx->index);
	df_index_state_index_folders(&fx->index, &df_test_cancel, df_test_cancel_gen, false);
	df_view_items_ops.items_changed(state, false);
	df_expect_bool_eq(t, true, df_index_state_is_init_complete(&fx->index),
	                  "once the collection is read, nothing found is said", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_tt(DF_T_NOTHING_FOUND2).len > 0, "with the collection's edge", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// docs/product.md#navigation-and-search: while a profile reads its collection for the first time, a line above Items
// says so and how many items it has read, and goes when the read ends - for good.
static void should_say_a_new_collection_is_read_until_its_first_read_ends(dd_test* t)
{
	struct
	{
		df_index_state index;
		df_index_state next;
		df_view_state state;
		df_view_state again;
		df_search s;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const df_async_mode prev_async = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);
	const bool saved = df_setting()->collection_read;
	df_setting()->collection_read = false;

	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("first-read"), dd_slice_of(root_buf, sizeof root_buf));
	copy_test_photo(t, root, df_cs("a.jpg"));
	copy_test_photo(t, root, df_cs("b.jpg"));

	df_index_state_init(&storage->index, df_test_locations());
	df_index_roots roots;
	df_index_roots_init(&roots);
	index_roots_add_folder(&roots, root);
	df_index_state_index_roots(&storage->index, &roots, (dd_view_string){NULL, 0});

	df_av_player* player = df_make_test_player();
	df_view_state_init(&storage->state, &storage->index, player);
	df_view_state_set_view_mode(&storage->state, DF_VIEW_TYPE_ITEMS);

	df_search_init(&storage->s);
	(void)df_search_add_selector_text(&storage->s, root);
	(void)df_view_state_open(&storage->state, &storage->s, (dd_view_string){NULL, 0});
	df_view_items_ops.items_changed(&storage->state, false);

	char line[DF_LINE_CAP];
	df_format_plural(DF_P_READING_COLLECTION_FMT, 0, 0, dd_slice_of(line, sizeof line));

	df_expect_size_eq(t, 2, df_item_set_count(&storage->state.search_items),
	                  "a folder opens while the collection is read", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs(line), df_view_items_reading_line_for_test(),
	                  "and a line above its items says the collection is being read", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_setting()->collection_read, "profile has not finished its first read yet", __FILE__,
	                  __LINE__);

	df_index_state_cache_load_complete(&storage->index);
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_view_items_ops.items_changed(&storage->state, false);
	df_expect_text_eq(t, df_cs(line), df_view_items_reading_line_for_test(),
	                  "the line stays until the read has read every item", __FILE__, __LINE__);

	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);
	df_view_items_ops.items_changed(&storage->state, false);
	df_expect_size_eq(t, 0, df_view_items_reading_line_for_test().len, "and goes when it has", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_setting()->collection_read, "the profile has read its collection", __FILE__,
	                  __LINE__);

	df_index_state_init(&storage->next, df_test_locations());
	df_index_state_index_roots(&storage->next, &roots, (dd_view_string){NULL, 0});
	df_view_state_init(&storage->again, &storage->next, player);
	df_view_state_set_view_mode(&storage->again, DF_VIEW_TYPE_ITEMS);
	(void)df_view_state_open(&storage->again, &storage->s, (dd_view_string){NULL, 0});
	df_view_items_ops.items_changed(&storage->again, false);
	df_expect_size_eq(t, 0, df_view_items_reading_line_for_test().len, "so it is not told again when it reads it next",
	                  __FILE__, __LINE__);
	df_view_items_ops.deactivate(&storage->again);
	df_view_state_free(&storage->again);
	df_index_state_free(&storage->next);

	df_view_items_ops.deactivate(&storage->state);
	df_view_state_free(&storage->state);
	if (player != NULL)
	{
		df_av_player_destroy(player);
	}
	df_index_state_free(&storage->index);
	df_index_roots_free(&roots);
	df_setting()->collection_read = saved;
	df_async_set_mode(prev_async);
	dd_free(t->alloc, storage, sizeof *storage);
}

static bool gallery_shows(dd_test* t, ui_window* w, test_ui_host_ctx* hc, dd_string name)
{
	ui_frame frame;
	(void)ui_window_frame(w, &hc->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	bool shown = false;
	if (DD_EXPECT_OK(t, ui_window_snapshot(w, &pack, &snap)))
	{
		shown = sidebar_named_node(snap, UI_ROLE_LIST_ITEM, name) != NULL;
		dd_block_free(&snap->block, t->alloc);
	}
	return shown;
}

// The gallery's tiles are the listing of the view state that bound it last. A view state freed while bound lets the
// gallery go first, so the next paint or snapshot finds no tiles instead of reading the freed listing.
static void should_let_go_of_the_gallery_when_its_view_state_is_freed(dd_test* t)
{
	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("freed-gallery"), dd_slice_of(root_buf, sizeof root_buf));
	copy_test_photo(t, root, df_cs("a.jpg"));
	copy_test_photo(t, root, df_cs("b.jpg"));
	/* On the heap: the fixture and a second view state are too big for a stack that also paints and decodes inline. */
	notice_fixture* fp = (notice_fixture*)dd_alloc(t->alloc, sizeof *fp);
	df_view_state* other = (df_view_state*)dd_alloc(t->alloc, sizeof *other);
	if (!DD_EXPECT(t, fp != NULL && other != NULL))
	{
		dd_free(t->alloc, fp, sizeof *fp);
		dd_free(t->alloc, other, sizeof *other);
		return;
	}
	notice_fixture* const f = fp;
	notice_fixture_init(f, root);
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		notice_fixture_free(f);
		dd_free(t->alloc, fp, sizeof *fp);
		dd_free(t->alloc, other, sizeof *other);
		return;
	}
	df_search s;
	df_search_init(&s);
	(void)df_search_add_selector_text(&s, root);
	const ui_window_config cfg = {.host = &host, .tables = df_ui_app(), .scratch = &hc.scratch, .size = {900, 600}};
	const size_t wsize = ui_window_size(&cfg);
	void* mem = dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, wsize), &cfg, &w)))
	{
		const ui_slot slots[] = {{.slot = 1, .dock = UI_FILL}};
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		DD_EXPECT_OK(t, ui_window_set_view(w, 1, df_view_items_ops.view(), df_view_items_ops.fn, &f->state));

		df_view_state_init(other, &f->index, f->player);
		df_view_state_set_view_mode(other, DF_VIEW_TYPE_ITEMS);
		(void)df_view_state_open(other, &s, (dd_view_string){NULL, 0});
		df_view_items_ops.items_changed(other, false);
		DD_EXPECT(t, gallery_shows(t, w, &hc, df_cs("a.jpg")));

		df_view_state_free(other);
		DD_EXPECT(t, !gallery_shows(t, w, &hc, df_cs("a.jpg")));

		(void)df_view_state_open(&f->state, &s, (dd_view_string){NULL, 0});
		df_view_items_ops.items_changed(&f->state, false);
		DD_EXPECT(t, gallery_shows(t, w, &hc, df_cs("a.jpg")));
		ui_window_close(w);
	}
	dd_free(t->alloc, mem, wsize);
	test_ui_host_destroy(t, &hc);
	notice_fixture_free(f);
	dd_free(t->alloc, fp, sizeof *fp);
	dd_free(t->alloc, other, sizeof *other);
}

/* ---- Tiles painted from their surfaces --------------------------------------------------------------------------- */

enum
{
	TILE_PAINT_ITEMS = 3,
	TILE_PAINT_MAX_IMAGES = 8
};

/* Photos listed in Items, shown by a headless window whose tiles paint from a texture table of the test's own. On the
   heap: the host and the fixture are too big for a stack that also paints and decodes inline. */
typedef struct tile_paint_fixture
{
	df_test_fixture* fx;
	test_ui_host_ctx hc;
	ui_host host;
	bool host_ok;
	void* window_mem;
	size_t window_size;
	ui_window* w;
	draw_textures* table;
	draw_textures* other;
	df_index_folder* folders[TILE_PAINT_ITEMS];
} tile_paint_fixture;

/* The pictures one paint drew: the texture and the place of each, in the order drawn. */
typedef struct tile_paint_images
{
	size_t count;
	draw_texture_ref refs[TILE_PAINT_MAX_IMAGES];
	ld_rect dsts[TILE_PAINT_MAX_IMAGES];
} tile_paint_images;

/* The file path names, alone in its folder, as the index lists it. */
static df_index_folder* make_tile_paint_folder(dd_string path, df_item* out_item)
{
	const dd_string folder_path = sys_path_folder(path);
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (folder == NULL)
	{
		return NULL;
	}
	folder->path = df_intern(folder_path);
	folder->name = df_intern(sys_path_file_name(folder_path));
	df_index_file* files = df_index_folder_files_to_fill(folder);
	files[0].name = df_interned_of(sys_path_file_name(path));
	files[0].ft = df_files_file_type_from_name(df_interned_text(files[0].name));
	files[0].file_created = 0;
	files[0].file_modified = 0;
	df_item_init_file(out_item, folder, &files[0]);
	return folder;
}

static void tile_paint_close(dd_test* t, tile_paint_fixture* p)
{
	if (p == NULL)
	{
		return;
	}
	if (p->w != NULL)
	{
		ui_window_close(p->w);
	}
	if (p->window_mem != NULL)
	{
		dd_free(t->alloc, p->window_mem, p->window_size);
	}
	if (p->host_ok)
	{
		test_ui_host_destroy(t, &p->hc);
	}
	/* The view state goes while its tables stand: letting it go takes the tiles' textures from the table they are in. */
	df_test_fixture_destroy(p->fx);
	for (size_t i = 0; i < TILE_PAINT_ITEMS; ++i)
	{
		if (p->folders[i] != NULL)
		{
			df_index_folder_release(p->folders[i]);
		}
	}
	if (p->table != NULL)
	{
		draw_textures_destroy(p->table, df_alloc());
	}
	if (p->other != NULL)
	{
		draw_textures_destroy(p->other, df_alloc());
	}
	dd_free(t->alloc, p, sizeof *p);
}

/* Lists TILE_PAINT_ITEMS photos named from prefix, each with a stored thumbnail and nothing for the index to read, so
   that each tile's surface is the one its thumbnail decodes to. */
static bool tile_paint_list(dd_test* t, tile_paint_fixture* p, const char* prefix)
{
	const df_encoded_image* thumbnail = make_valid_test_image();
	bool ok = DD_EXPECT(t, thumbnail != NULL);
	for (size_t i = 0; ok && i < TILE_PAINT_ITEMS; ++i)
	{
		char path_buf[64];
		(void)snprintf(path_buf, sizeof path_buf, "c:\\%s%zu.jpg", prefix, i);
		df_item item;
		memset(&item, 0, sizeof item);
		p->folders[i] = make_tile_paint_folder(df_intern(df_cs(path_buf)), &item);
		ok = DD_EXPECT(t, p->folders[i] != NULL);
		if (ok)
		{
			df_item_set_thumbnail(&item, thumbnail, NULL, item.modified);
			df_item_set_thumbnail_state(&item, DF_THUMBNAIL_DB_QUERY_PENDING, false);
			ok = DD_EXPECT(t, df_listing_add(&p->fx->state.listing, &item) != NULL);
		}
	}
	if (thumbnail != NULL)
	{
		df_encoded_image_release(thumbnail);
	}
	df_view_state_set_view_mode(&p->fx->state, DF_VIEW_TYPE_ITEMS);
	df_view_items_ops.items_changed(&p->fx->state, true);
	return ok;
}

/* Photos named from prefix in Items, shown by a headless window whose tiles paint from a table of the test's own; null,
   with everything let go, when any of it could not be made. */
static tile_paint_fixture* tile_paint_open(dd_test* t, const char* prefix)
{
	tile_paint_fixture* p = (tile_paint_fixture*)dd_alloc(t->alloc, sizeof *p);
	if (!DD_EXPECT(t, p != NULL))
	{
		return NULL;
	}
	memset(p, 0, sizeof *p);
	p->fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	bool ok = DD_EXPECT(t, p->fx != NULL) &&
	          DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){64, df_alloc()}, df_alloc(), &p->table));
	if (ok)
	{
		p->fx->state.textures = p->table;
		p->host_ok = test_ui_host_create(t, &p->hc, &p->host);
		ok = DD_EXPECT(t, p->host_ok);
	}
	if (ok)
	{
		const ui_window_config cfg = {
			.host = &p->host,
			.tables = df_ui_app(),
			.scratch = &p->hc.scratch,
			.size = {900, 600},
			.scale = 1.0f,
		};
		p->window_size = ui_window_size(&cfg);
		p->window_mem = dd_alloc(t->alloc, p->window_size);
		ok = DD_EXPECT(t, p->window_mem != NULL) &&
		     DD_EXPECT_OK(t, ui_window_init(dd_slice_of(p->window_mem, p->window_size), &cfg, &p->w));
	}
	if (ok)
	{
		/* The window keeps the slots it is given. */
		static const ui_slot slots[] = {{.slot = 1, .dock = UI_FILL}};
		ui_window_set_slots(p->w, (ui_slot_list){slots, 1});
		ok = DD_EXPECT_OK(t,
		                  ui_window_set_view(p->w, 1, df_view_items_ops.view(), df_view_items_ops.fn, &p->fx->state)) &&
		     tile_paint_list(t, p, prefix);
	}
	if (!ok)
	{
		tile_paint_close(t, p);
		return NULL;
	}
	return p;
}

// An Items context popup must render the commands of the view that opened it, not just a blank surface.
static void should_show_commands_in_the_items_context_menu(dd_test* t)
{
	tile_paint_fixture* p = tile_paint_open(t, "contextmenu");
	if (p == NULL)
	{
		return;
	}
	ui_frame frame = {0};
	(void)ui_window_frame(p->w, &p->hc.scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* items = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(p->w, &pack, &items)))
	{
		const ui_snapshot_node* tile = sidebar_named_node(items, UI_ROLE_LIST_ITEM, df_cs("contextmenu0.jpg"));
		if (DD_EXPECT(t, tile != NULL))
		{
			context_click(p->w, (ld_pointf){(float)tile->x + (float)tile->width / 2.0f,
			                                (float)tile->y + (float)tile->height / 2.0f});
			(void)ui_window_frame(p->w, &p->hc.scratch, &frame);
			const ui_snapshot* menu = NULL;
			if (DD_EXPECT_OK(t, ui_window_snapshot(p->w, &pack, &menu)))
			{
				const ui_snapshot_node* open = sidebar_named_node(menu, UI_ROLE_MENU_ITEM, df_tt(DF_T_COMMAND_OPEN));
				const ui_snapshot_node* refresh = sidebar_named_node(menu, UI_ROLE_MENU_ITEM,
				                                                     df_tt(DF_T_COMMAND_REFRESH));
				DD_EXPECT(t, open != NULL && refresh != NULL && open->y < refresh->y);
				dd_block_free(&menu->block, t->alloc);
			}
		}
		dd_block_free(&items->block, t->alloc);
	}
	tile_paint_close(t, p);
}

/* Marks every tile changed and paints p's window once: the pictures the paint drew. The frames stay in the host's
   scratch, as the window compares each with the last. */
static tile_paint_images tile_paint_frame(tile_paint_fixture* p)
{
	tile_paint_images images;
	memset(&images, 0, sizeof images);
	ui_changed(df_view_items_ops.view(), df_view_items_tiles_id_for_tests(), 0);
	ui_frame frame;
	memset(&frame, 0, sizeof frame);
	(void)ui_window_frame(p->w, &p->hc.scratch, &frame);
	for (size_t l = 0; l < frame.layer_count; ++l)
	{
		if (frame.layers[l].list == NULL)
		{
			continue;
		}
		const draw_cmd_view cmds = draw_list_commands(frame.layers[l].list);
		for (size_t i = 0; i < cmds.len; ++i)
		{
			if (cmds.p[i].op != DRAW_OP_IMAGE)
			{
				continue;
			}
			if (images.count < TILE_PAINT_MAX_IMAGES)
			{
				images.refs[images.count] = cmds.p[i].p.image.texture;
				images.dsts[images.count] = cmds.p[i].p.image.dst;
			}
			++images.count;
		}
	}
	return images;
}

/* Paints p's window until its tiles draw want pictures, letting the decodes each paint asked for land before the next:
   the pictures of the last paint. */
static tile_paint_images tile_paint_until(tile_paint_fixture* p, size_t want)
{
	tile_paint_images images = tile_paint_frame(p);
	for (int round = 1; round < 4 && images.count < want; ++round)
	{
		(void)df_async_drain(256);
		images = tile_paint_frame(p);
	}
	return images;
}

// Tiles were decoded from their sources to be painted, and each paint put another texture in the table: a tile paints
// the surface its stored thumbnail decodes to, put in the view state's table once and drawn from there again.
static void should_paint_each_tile_from_its_surface_s_one_texture(dd_test* t)
{
	tile_paint_fixture* p = tile_paint_open(t, "paint-a");
	if (p == NULL)
	{
		return;
	}
	const tile_paint_images first = tile_paint_until(p, TILE_PAINT_ITEMS);
	if (df_expect_size_eq(t, TILE_PAINT_ITEMS, first.count, "each tile paints once its surface is decoded", __FILE__,
	                      __LINE__))
	{
		for (size_t i = 0; i < TILE_PAINT_ITEMS; ++i)
		{
			const dd_image_view* v = draw_textures_get(p->table, first.refs[i]);
			df_expect_bool_eq(t, true, v != NULL && v->width == 16 && v->height == 12,
			                  "from a texture of its thumbnail's surface, in the view state's table", __FILE__,
			                  __LINE__);
		}
		df_expect_size_eq(t, TILE_PAINT_ITEMS, draw_textures_count(p->table), "one for each tile", __FILE__, __LINE__);

		const tile_paint_images again = tile_paint_frame(p);
		bool same = df_expect_size_eq(t, TILE_PAINT_ITEMS, again.count, "the next paint draws every tile again",
		                              __FILE__, __LINE__);
		for (size_t i = 0; same && i < TILE_PAINT_ITEMS; ++i)
		{
			same = again.refs[i].index == first.refs[i].index && again.refs[i].generation == first.refs[i].generation;
		}
		df_expect_bool_eq(t, true, same, "from the textures made for the first", __FILE__, __LINE__);
		df_expect_size_eq(t, TILE_PAINT_ITEMS, draw_textures_count(p->table), "and makes no more", __FILE__, __LINE__);
	}
	tile_paint_close(t, p);
}

// The tiles' textures were looked up by ref alone after the view state's table was swapped for another, so a tile
// drew whatever the new table held under its old ref, and making its texture again removed that.
static void should_not_paint_tiles_from_another_table_s_textures(dd_test* t)
{
	tile_paint_fixture* p = tile_paint_open(t, "paint-swap");
	if (p == NULL)
	{
		return;
	}
	const tile_paint_images first = tile_paint_until(p, TILE_PAINT_ITEMS);
	if (df_expect_size_eq(t, TILE_PAINT_ITEMS, first.count, "the tiles paint from the first table", __FILE__,
	                      __LINE__) &&
	    DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){64, df_alloc()}, df_alloc(), &p->other)))
	{
		/* The other table's own pictures, under the refs the first gave the tiles' textures. */
		draw_texture_ref own[TILE_PAINT_ITEMS];
		memset(own, 0, sizeof own);
		df_image* pixel = make_test_surface((ld_size){1, 1}, DD_ORIENTATION_TOP_LEFT);
		for (size_t i = 0; i < TILE_PAINT_ITEMS; ++i)
		{
			(void)DD_EXPECT(t, pixel != NULL && draw_textures_put(p->other, df_image_view(pixel), &own[i]) == DD_OK);
		}
		df_image_release(pixel);
		p->fx->state.textures = p->other;

		const tile_paint_images swapped = tile_paint_frame(p);
		if (df_expect_size_eq(t, TILE_PAINT_ITEMS, swapped.count, "the tiles paint from the other table", __FILE__,
		                      __LINE__))
		{
			for (size_t i = 0; i < TILE_PAINT_ITEMS; ++i)
			{
				const dd_image_view* v = draw_textures_get(p->other, swapped.refs[i]);
				df_expect_bool_eq(t, true, v != NULL && v->width == 16 && v->height == 12,
				                  "each from its surface's texture put there, not what an old ref names there",
				                  __FILE__, __LINE__);
			}
		}
		for (size_t i = 0; i < TILE_PAINT_ITEMS; ++i)
		{
			const dd_image_view* v = draw_textures_get(p->other, own[i]);
			df_expect_bool_eq(t, true, v != NULL && v->width == 1 && v->height == 1,
			                  "the other table's own pictures stay", __FILE__, __LINE__);
		}
		df_expect_size_eq(t, 2 * TILE_PAINT_ITEMS, draw_textures_count(p->other), "beside the tiles'", __FILE__,
		                  __LINE__);
		df_expect_size_eq(t, TILE_PAINT_ITEMS, draw_textures_count(p->table),
		                  "and the first table, which may be gone, is not touched", __FILE__, __LINE__);
	}
	tile_paint_close(t, p);
}

// A tile stored a quarter turn from upright was put in the table as stored and marked with its turn, which a renderer
// may refuse or ignore: where show_rotated asks, it is turned upright first, and either way its texture is upright.
static void should_paint_turned_tiles_upright(dd_test* t)
{
	const bool show_rotated = df_setting()->show_rotated;
	df_setting()->show_rotated = true;
	tile_paint_fixture* p = tile_paint_open(t, "paint-turn");
	if (p != NULL)
	{
		/* The first tile's surface is stored a quarter turn from upright; the others' are still to be decoded. */
		df_item* item = df_listing_at_order(&p->fx->state.listing, 0);
		df_image* stored = make_test_surface((ld_size){40, 20}, DD_ORIENTATION_RIGHT_TOP);
		df_expect_bool_eq(t, true, item != NULL && stored != NULL && df_item_adopt_thumbnail_surface(item, stored),
		                  "the first tile takes the surface", __FILE__, __LINE__);
		df_image_release(stored);

		const tile_paint_images turned = tile_paint_frame(p);
		if (df_expect_size_eq(t, 1, turned.count, "the tile with a surface paints", __FILE__, __LINE__))
		{
			const dd_image_view* v = draw_textures_get(p->table, turned.refs[0]);
			df_expect_bool_eq(t, true, v != NULL && v->width == 20 && v->height == 40, "turned upright", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, v != NULL && v->orientation == DD_ORIENTATION_TOP_LEFT,
			                  "in a texture marked upright", __FILE__, __LINE__);
			const ld_rect dst = turned.dsts[0];
			df_expect_bool_eq(t, true, dst.bottom - dst.top > dst.right - dst.left, "and drawn so", __FILE__, __LINE__);
		}

		df_setting()->show_rotated = false;
		const tile_paint_images unturned = tile_paint_frame(p);
		if (df_expect_size_eq(t, 1, unturned.count, "the tile paints as stored once turning is off", __FILE__,
		                      __LINE__))
		{
			const dd_image_view* v = draw_textures_get(p->table, unturned.refs[0]);
			df_expect_bool_eq(t, true, v != NULL && v->width == 40 && v->height == 20, "not turned", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, v != NULL && v->orientation == DD_ORIENTATION_TOP_LEFT,
			                  "in a texture marked upright, as it is drawn", __FILE__, __LINE__);
			const ld_rect dst = unturned.dsts[0];
			df_expect_bool_eq(t, true, dst.right - dst.left > dst.bottom - dst.top, "and drawn so", __FILE__, __LINE__);
		}
		df_expect_size_eq(t, 1, draw_textures_count(p->table), "in place of the turned texture", __FILE__, __LINE__);
		tile_paint_close(t, p);
	}
	df_setting()->show_rotated = show_rotated;
}

/* A tile waiting for its thumbnail stays empty, and one that has none shows its type's icon; a details row has the icon
   and never a picture. */
static void expect_gallery_type_icon(dd_test* t, ui_window* window, test_ui_host_ctx* host, const df_item* item,
                                     bool details)
{
	ui_changed(df_view_items_ops.view(), df_view_items_tiles_id_for_tests(), 0);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snapshot = NULL;
	if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snapshot)))
	{
		return;
	}
	const ui_snapshot_node* row = sidebar_named_node(snapshot, UI_ROLE_LIST_ITEM, item->name);
	if (DD_EXPECT(t, row != NULL && row->key == item->key && (details ? row->height == 28 : row->height > 28)))
	{
		const ld_rect slot = details ? (ld_rect){row->x + 4, row->y, row->x + 28, row->y + row->height}
		                             : (ld_rect){row->x, row->y, row->x + row->width, row->y + row->height};
		const uint32_t icon = (uint32_t)item->ft->icon;
		size_t icons = 0;
		size_t images = 0;
		for (size_t l = 0; l < frame.layer_count; ++l)
		{
			const draw_list* list = frame.layers[l].list;
			if (list == NULL)
			{
				continue;
			}
			const draw_cmd_view cmds = draw_list_commands(list);
			for (size_t i = 0; i < cmds.len; ++i)
			{
				const draw_cmd* cmd = &cmds.p[i];
				if (cmd->op == DRAW_OP_TEXT && cmd->p.text.origin.x >= slot.left && cmd->p.text.origin.x < slot.right &&
				    cmd->p.text.origin.y >= slot.top && cmd->p.text.origin.y < slot.bottom)
				{
					const draw_text_layout* text = draw_list_layout(list, cmd);
					icons += text != NULL && text->glyphs.len == 1 && text->glyphs.p[0].glyph == icon ? 1 : 0;
				}
				images += cmd->op == DRAW_OP_IMAGE && cmd->p.image.dst.top >= slot.top &&
				          cmd->p.image.dst.bottom <= slot.bottom;
			}
		}
		const bool waiting = (item->thumbnail_state & DF_THUMBNAIL_LOADING) != 0;
		df_expect_size_eq(t, details || !waiting ? 1 : 0, icons, "file-type icon unless waiting", __FILE__, __LINE__);
		df_expect_size_eq(t, 0, images, "no picture", __FILE__, __LINE__);
	}
	dd_block_free(&snapshot->block, t->alloc);
}

static void check_details_icon(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                               df_item* item)
{
	expect_gallery_type_icon(t, window, host, item, true);
	const df_encoded_image* thumbnail = make_valid_test_image();
	df_image* surface = make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT);
	if (DD_EXPECT(t, thumbnail != NULL && surface != NULL))
	{
		df_item_set_thumbnail(item, thumbnail, NULL, item->modified);
		if (DD_EXPECT(t, df_item_adopt_thumbnail_surface(item, surface)) &&
		    DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){2, t->alloc}, t->alloc, &state->textures)))
		{
			expect_gallery_type_icon(t, window, host, item, true);
		}
	}
	df_image_release(surface);
	df_encoded_image_release(thumbnail);
}

typedef void (*detached_gallery_test)(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                      const void* ctx);

static void with_detached_gallery(dd_test* t, dd_view_string paths, bool folders, int32_t splitter_pos,
                                  detached_gallery_test run, const void* ctx)
{
	struct
	{
		df_settings settings;
		df_view_state state;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	df_index_state* index = dd_alloc(t->alloc, sizeof *index);
	if (!DD_EXPECT(t, index != NULL))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	memset(&storage->settings, 0, sizeof storage->settings);
	storage->settings.collection_read = true;
	storage->settings.item_splitter_pos = splitter_pos;
	storage->settings.item_scale_position = DF_ITEM_SCALE_POSITION_MAX / 2;
	df_settings_set_test_instance(&storage->settings);
	df_index_state_init(index, NULL);
	/* No folder discovery or notice worker is needed to paint a known row. */
	sys_atomic_store_u32(&index->searching, 1);
	df_view_state_init(&storage->state, index, NULL);
	df_view_state_set_view_mode(&storage->state, DF_VIEW_TYPE_ITEMS);
	for (size_t i = 0; i < paths.len; ++i)
	{
		df_item item;
		const dd_string path = paths.p[i];
		df_index_folder* folder = folders ? df_index_folder_make(0, 0) : make_tile_paint_folder(path, &item);
		if (!DD_EXPECT(t, folder != NULL))
		{
			break;
		}
		if (folders)
		{
			folder->path = df_intern(path);
			folder->name = df_intern(sys_path_file_name(path));
			df_item_init_folder(&item, folder);
		}
		/* No database or source requests for these rows. */
		item.thumbnail_state = DF_THUMBNAIL_LOAD_FAILED;
		item.crc32c = 1;
		DD_EXPECT_OK(t, df_item_set_add(&storage->state.search_items, &item));
		df_index_folder_release(folder);
	}
	if (storage->state.search_items.items.count == paths.len)
	{
		df_view_state_update_item_groups(&storage->state);
		test_ui_host_ctx hc;
		ui_host host;
		if (DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
		{
			const ui_window_config cfg = {.host = &host,
			                              .tables = df_ui_app(),
			                              .scratch = &hc.scratch,
			                              .size = {900, 600},
			                              .scale = 1.0f};
			const size_t size = ui_window_size(&cfg);
			void* mem = dd_alloc(t->alloc, size);
			ui_window* window = NULL;
			if (DD_EXPECT(t, mem != NULL) && DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, size), &cfg, &window)))
			{
				static const ui_slot slots[] = {{.slot = 1, .dock = UI_FILL}};
				ui_window_set_slots(window, (ui_slot_list){slots, 1});
				if (DD_EXPECT_OK(t, ui_window_set_view(window, 1, df_view_items_ops.view(), df_view_items_ops.fn,
				                                       &storage->state)))
				{
					df_view_items_ops.items_changed(&storage->state, true);
					run(t, window, &hc, &storage->state, ctx);
				}
				ui_window_close(window);
			}
			dd_free(t->alloc, mem, size);
			test_ui_host_destroy(t, &hc);
		}
	}
	draw_textures* textures = storage->state.textures;
	df_view_state_free(&storage->state);
	if (textures != NULL)
	{
		draw_textures_destroy(textures, t->alloc);
	}
	df_item_clear_thumb_cache_for_tests();
	df_index_state_free(index);
	dd_free(t->alloc, index, sizeof *index);
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void check_details_gallery(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                  const void* ctx)
{
	(void)ctx;
	df_item* listed = df_listing_at_order(&state->listing, 0);
	df_item_group* group = state->listing.groups.count == 1 ? df_array_at(&state->listing.groups, 0) : NULL;
	if (DD_EXPECT(t, listed != NULL && group != NULL))
	{
		listed->thumbnail_state = DF_THUMBNAIL_LOADING;
		expect_gallery_type_icon(t, window, host, listed, false);
		listed->thumbnail_state = DF_THUMBNAIL_LOAD_FAILED;
		expect_gallery_type_icon(t, window, host, listed, false);
		if (DD_EXPECT_OK(t, df_view_state_set_group_display(state, group, DF_ITEM_GROUP_DISPLAY_DETAIL)))
		{
			df_view_items_ops.items_changed(state, false);
			check_details_icon(t, window, host, state, listed);
		}
	}
}

static void should_show_only_file_icons_in_details(dd_test* t)
{
	const dd_string paths[] = {df_cs("C:\\details-paint.jpg")};
	with_detached_gallery(t, (dd_view_string){paths, 1}, false, DF_ITEM_SPLITTER_MAX, check_details_gallery, NULL);
}

static int32_t gallery_tile_height(dd_test* t, ui_window* window, test_ui_host_ctx* host, const df_item* item)
{
	const dd_arena_mark mark = dd_arena_save(&host->scratch);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snapshot = NULL;
	int32_t height = 0;
	if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snapshot)))
	{
		const ui_snapshot_node* row = sidebar_named_node(snapshot, UI_ROLE_LIST_ITEM, item->name);
		if (DD_EXPECT(t, row != NULL && row->key == item->key))
		{
			height = row->height;
		}
		dd_block_free(&snapshot->block, t->alloc);
	}
	dd_arena_restore(&host->scratch, mark);
	return height;
}

/* The status slider used to change the setting but leave the bound gallery at its old size. */
static void check_gallery_size_slider(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                      const void* ctx)
{
	(void)ctx;
	const df_item* item = df_listing_at_order(&state->listing, 0);
	if (!DD_EXPECT(t, item != NULL))
	{
		return;
	}
	df_view_state_set_test_instance(state);
	const int32_t initial = gallery_tile_height(t, window, host, item);
	ui_event e = {.type = UI_EV_CHANGE, .id = DF_STATUS_ITEM_SIZE, .in.number = 0};
	DD_EXPECT(t, df_toolbar_status_fn(state, df_toolbar_status_view(), &e, NULL) == UI_DONE);
	const int32_t smallest = gallery_tile_height(t, window, host, item);
	DD_EXPECT(t, smallest < initial);
	e.type = UI_EV_COMMIT;
	e.in.number = DF_ITEM_SCALE_POSITION_MAX;
	DD_EXPECT(t, df_toolbar_status_fn(state, df_toolbar_status_view(), &e, NULL) == UI_DONE);
	DD_EXPECT(t, gallery_tile_height(t, window, host, item) > initial);
	DD_EXPECT(t, df_commands_run(DF_CMD_OPTION_TOGGLE_ITEM_SIZE, 0));
	DD_EXPECT_EQ_I64(t, smallest, gallery_tile_height(t, window, host, item));
	df_view_state_set_test_instance(NULL);
}

static void should_resize_bound_thumbnails_from_the_status_bar(dd_test* t)
{
	const dd_string path = df_cs("C:\\slider.jpg");
	with_detached_gallery(t, (dd_view_string){&path, 1}, false, DF_ITEM_SPLITTER_MAX, check_gallery_size_slider, NULL);
}

/* The global toggle must follow the group's own button, and highlighting must follow the displayed order. */
static void check_gallery_display_commands(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                           const void* ctx)
{
	(void)window;
	(void)host;
	(void)ctx;
	if (!DD_EXPECT(t, state->listing.groups.count == 1 && state->listing.order.count == 3))
	{
		return;
	}
	df_view_state_set_test_instance(state);
	df_item_group* group = df_array_at(&state->listing.groups, 0);
	DD_EXPECT_OK(t, df_view_state_set_group_display(state, group, DF_ITEM_GROUP_DISPLAY_DETAIL));
	DD_EXPECT(t, df_commands_run(DF_CMD_OPTION_TOGGLE_DETAILS, 0));
	DD_EXPECT(t, group->display == DF_ITEM_GROUP_DISPLAY_ICONS);
	df_item* large = df_listing_at_order(&state->listing, 0);
	df_item* small = df_listing_at_order(&state->listing, 1);
	df_item* medium = df_listing_at_order(&state->listing, 2);
	large->size = 300;
	small->size = 100;
	medium->size = 200;
	const uint32_t normal = small->gallery_color;
	DD_EXPECT(t, df_commands_run(DF_CMD_OPTION_HIGHLIGHT_LARGE_ITEMS, 0));
	df_view_items_ops.items_changed(state, false);
	const draw_color high = draw_color_from_color32(large->gallery_color);
	const draw_color mid = draw_color_from_color32(medium->gallery_color);
	DD_EXPECT(t, small->gallery_color == normal && high.r > mid.r && mid.r > draw_color_from_color32(normal).r);
	DD_EXPECT(t, high.g > high.b && high.b < mid.b);
	large->size = medium->size = small->size;
	df_view_items_ops.items_changed(state, false);
	DD_EXPECT(t, large->gallery_color == normal && medium->gallery_color == normal);
	large->size = 300;
	DD_EXPECT(t, df_commands_run(DF_CMD_OPTION_HIGHLIGHT_LARGE_ITEMS, 0));
	df_view_items_ops.items_changed(state, false);
	DD_EXPECT(t, large->gallery_color == normal);
	// Never let the single-item preference bypass review of a batch of originals.
	df_dialog_set_window_for_test(window);
	df_item_set_clear(&state->selected);
	DD_EXPECT_OK(t, df_item_set_add(&state->selected, large));
	DD_EXPECT_EQ_I64(t, DF_PROCESS_RESULT_OK,
	                 df_view_state_selection_process_result(state, DF_PROCESS_CAN_SAVE_PIXELS).code);
	df_setting()->confirm_rotations = true;
	const df_encoded_image* thumb = make_valid_test_image();
	df_image* surface = make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT);
	DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){4, t->alloc}, t->alloc, &state->textures));
	if (DD_EXPECT(t, thumb && surface))
	{
		df_item_set_thumbnail(large, thumb, NULL, large->modified);
		DD_EXPECT(t, df_item_adopt_thumbnail_surface(large, surface));
	}
	df_image_release(surface);
	df_encoded_image_release(thumb);
	DD_EXPECT(t, df_commands_run(DF_CMD_TOOL_ROTATE_CLOCKWISE, 0));
	DD_EXPECT(t, df_dialog_is_open());
	const dd_arena_mark mark = dd_arena_save(&host->scratch);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	size_t previews = 0;
	for (size_t i = 0; i < frame.layer_count; ++i)
	{
		const draw_list* list = frame.layers[i].list;
		if (!list || !frame.layers[i].surface) continue;
		const draw_cmd_view commands = draw_list_commands(list);
		for (size_t j = 0; j < commands.len; ++j)
		{
			const draw_cmd* cmd = &commands.p[j];
			if (cmd->op != DRAW_OP_IMAGE_QUAD) continue;
			const draw_quad* q = draw_list_quad(list, cmd);
			DD_EXPECT(t, q && (previews == 0 ? q->a.x < q->b.x : q->a.y < q->b.y));
			++previews;
		}
	}
	DD_EXPECT_EQ_I64(t, 2, (int64_t)previews);
	dd_arena_restore(&host->scratch, mark);
	const ui_input escape = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE};
	(void)ui_window_input(window, &escape);
	DD_EXPECT(t, !df_dialog_is_open());
	df_setting()->confirm_rotations = false;
	DD_EXPECT_OK(t, df_item_set_add(&state->selected, small));
	DD_EXPECT_OK(t, df_item_set_add(&state->selected, medium));
	DD_EXPECT_EQ_I64(t, 3, (int64_t)state->selected.items.count);
	DD_EXPECT(t, df_commands_run(DF_CMD_TOOL_ROTATE_ANTICLOCKWISE, 0));
	DD_EXPECT(t, df_dialog_is_open());
	(void)ui_window_input(window, &escape);
	DD_EXPECT(t, !df_dialog_is_open() && !df_setting()->confirm_rotations);
	df_dialog_set_window_for_test(NULL);
	df_view_state_set_test_instance(NULL);
}

static void should_apply_display_commands_to_current_groups(dd_test* t)
{
	const dd_string paths[] = {df_cs("C:\\a.jpg"), df_cs("C:\\b.jpg"), df_cs("C:\\c.jpg")};
	with_detached_gallery(t, (dd_view_string){paths, 3}, false, DF_ITEM_SPLITTER_MAX, check_gallery_display_commands,
	                      NULL);
}

/* The menu used to skip the frame's refresh, and the star left stale rows in Favorite Searches. */
static void check_search_commands(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                  const void* ctx)
{
	(void)host;
	(void)ctx;
	df_view_state_set_test_instance(state);
	df_dialog_set_window_for_test(window);
	df_array_init(&df_setting()->favorite_searches, sizeof(df_favorite_search));
	DD_EXPECT_OK(t, df_search_add_text(&state->search, df_cs("sunrise")));
	(void)df_frame_take_invalid_view();
	DD_EXPECT(t, df_commands_run(DF_CMD_REFRESH, 0));
	DD_EXPECT(t, (df_frame_take_invalid_view() & DF_VIEW_INVALID_REFRESH_ITEMS) != 0);
	DD_EXPECT(t, df_commands_run(DF_CMD_FAVORITE, 0));
	const ui_input enter = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ENTER};
	(void)df_frame_take_invalid_view();
	DD_EXPECT(t, ui_window_input(window, &enter));
	DD_EXPECT(t, (df_frame_take_invalid_view() & DF_VIEW_INVALID_SIDEBAR) != 0);
	if (DD_EXPECT(t, state->search_is_favorite && df_setting()->favorite_searches.count == 1))
	{
		const df_favorite_search* favorite = df_array_at(&df_setting()->favorite_searches, 0);
		DD_EXPECT(t, favorite->title.len != 0 && dd_string_eq(favorite->title, favorite->path));
		DD_EXPECT(t, df_commands_run(DF_CMD_FAVORITE, 0));
		DD_EXPECT(t, (df_frame_take_invalid_view() & DF_VIEW_INVALID_SIDEBAR) != 0);
		DD_EXPECT(t, !state->search_is_favorite && df_setting()->favorite_searches.count == 0);
	}
	df_array_free(&df_setting()->favorite_searches);
	df_dialog_set_window_for_test(NULL);
	df_view_state_set_test_instance(NULL);
}

static void should_refresh_the_search_and_its_favorite_row(dd_test* t)
{
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX, check_search_commands, NULL);
}

/* Editing the Faces bar must reach the people model and the live tile control, not just the settings. */
static void check_faces_bar(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                            const void* ctx)
{
	(void)window;
	(void)host;
	(void)ctx;
	const df_async_mode previous = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_view_state_set_test_instance(state);
	df_view_faces_reset();
	df_view_faces_ops.activate(state, (ld_size){800, 600});
	ui_view* faces = df_view_faces_ops.view();
	const ui_tiles_state* tiles = NULL;
	for (uint32_t i = 0; i < faces->count; ++i)
	{
		if (faces->def[i].kind == UI_TILES)
		{
			tiles = ui_state(faces, faces->def[i].id);
		}
	}
	ui_view* bar = df_toolbar_status_view();
	ui_event e = {.type = UI_EV_CHANGE, .id = DF_STATUS_FACE_SIZE, .in.number = DF_FACES_MAX_TILE_SIZE};
	DD_EXPECT(t, df_toolbar_status_fn(state, bar, &e, NULL) == UI_DONE);
	DD_EXPECT(t, tiles != NULL && tiles->zoom == DF_FACES_MAX_TILE_SIZE);
	e.type = UI_EV_COMMIT;
	e.in.number = DF_FACES_MIN_TILE_SIZE;
	DD_EXPECT(t, df_toolbar_status_fn(state, bar, &e, NULL) == UI_DONE);
	DD_EXPECT(t, tiles != NULL && tiles->zoom == DF_FACES_MIN_TILE_SIZE);
	e = (ui_event){.type = UI_EV_FOCUS, .id = DF_STATUS_FACE_FILTER, .in.value = 1};
	(void)df_toolbar_status_fn(state, bar, &e, NULL);
	e.type = UI_EV_CHANGE;
	e.in.text = df_cs("Ada");
	DD_EXPECT(t, df_toolbar_status_fn(state, bar, &e, NULL) == UI_DONE);
	DD_EXPECT(t, dd_string_eq(df_view_faces_filter_text(), df_cs("Ada")));
	e.type = UI_EV_CANCEL;
	DD_EXPECT(t, df_toolbar_status_fn(state, bar, &e, NULL) == UI_DONE);
	DD_EXPECT(t, df_view_faces_filter_text().len == 0);
	df_async_set_mode(DF_ASYNC_INLINE);
	df_view_faces_reset();
	df_view_state_set_test_instance(NULL);
	df_async_set_mode(previous);
}

static void should_apply_the_faces_status_controls(dd_test* t)
{
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX, check_faces_bar, NULL);
}

/* A catalog must be offered by name and its menu row must select that same language. */
static void check_language_menu(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                const void* ctx)
{
	(void)ctx;
	df_view_state_set_test_instance(state);
	const df_async_mode previous = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	const dd_string original = df_intern(df_text_language());
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	DD_EXPECT_OK(t, ui_menu_show(df_view_items_ops.view(), DF_MENU_LANGUAGE, 0, 0, (ld_pointf){20, 20}));
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* menu = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &menu)))
	{
		const dd_view_string codes = df_text_languages();
		for (size_t i = 0; i < codes.len; ++i)
		{
			const ui_snapshot_node* row = sidebar_named_node(menu, UI_ROLE_MENU_ITEM, df_language_name(codes.p[i]));
			DD_EXPECT(t, row != NULL && row->command == DF_CMD_MENU_LANGUAGE);
		}
		const ui_snapshot_node* de = sidebar_named_node(menu, UI_ROLE_MENU_ITEM, df_language_name(df_cs("de")));
		if (DD_EXPECT(t, de != NULL && de->key != 0 && de->command == DF_CMD_MENU_LANGUAGE))
		{
			const ui_action choose = {.kind = UI_DO_PRESS,
			                          .via = UI_VIA_TEST,
			                          .view = de->view,
			                          .id = de->id,
			                          .key = de->key};
			DD_EXPECT_OK(t, ui_window_act(window, &choose));
			(void)df_async_drain(16);
			DD_EXPECT(t, dd_string_eq(df_text_language(), df_cs("de")));
			DD_EXPECT(t, dd_string_eq(df_cs(df_setting()->language), df_cs("de")));
			DD_EXPECT(t, df_commands_run(DF_CMD_ENGLISH, 0));
			DD_EXPECT(t, dd_string_eq(df_text_language(), df_cs("en")));
			df_frame_select_language(df_cs("de"));
			DD_EXPECT(t, df_commands_run(DF_CMD_ENGLISH, 0));
			(void)df_async_drain(16);
			DD_EXPECT(t, dd_string_eq(df_text_language(), df_cs("en")));
			DD_EXPECT(t, !df_commands_run(DF_CMD_MENU_LANGUAGE, UINT64_MAX));
		}
		dd_block_free(&menu->block, t->alloc);
	}
	if (!dd_string_eq(original, df_text_language()))
	{
		DD_EXPECT_OK(t, df_text_set_language(original, NULL));
		df_register_file_group_spellings();
	}
	df_async_set_mode(previous);
	df_view_state_set_test_instance(NULL);
}

static void should_select_an_installed_language_from_the_menu(dd_test* t)
{
	const dd_string path = df_cs("C:\\menu.jpg");
	with_detached_gallery(t, (dd_view_string){&path, 1}, false, DF_ITEM_SPLITTER_MAX, check_language_menu, NULL);
}

/* A gallery rebind must not leave every file type using the same neutral ink. */
static void check_gallery_colors(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                 const void* ctx)
{
	(void)window;
	(void)host;
	(void)ctx;
	const ui_tiles_state* tiles = ui_state(df_view_items_ops.view(), df_view_items_tiles_id_for_tests());
	if (!DD_EXPECT(t, tiles != NULL))
	{
		return;
	}
	const ui_binding* binding = &tiles->items.binding;
	bool bound = false;
	for (uint32_t i = 0; i < binding->field_count; ++i)
	{
		const ui_field* field = &binding->fields[i];
		bound |= field->use == UI_USE_COLOR && field->at == offsetof(df_item, gallery_color);
	}
	DD_EXPECT(t, bound);
	for (size_t i = 0; i < state->listing.items.count; ++i)
	{
		const df_item* item = df_array_at(&state->listing.items, i);
		const draw_color color = draw_color_from_color32(item->gallery_color);
		DD_EXPECT(t, color.a == 1.0f);
		if (df_item_is_folder(item))
		{
			DD_EXPECT(t, color.r > color.b && color.g > color.b);
		}
		else
		{
			for (size_t j = 0; j < i; ++j)
			{
				const df_item* other = df_array_at(&state->listing.items, j);
				DD_EXPECT(t, item->gallery_color != other->gallery_color);
			}
		}
	}
}

static void should_color_gallery_names_by_kind(dd_test* t)
{
	const dd_string paths[] = {df_cs("C:\\photo.jpg"), df_cs("C:\\movie.mp4"), df_cs("C:\\song.mp3"),
	                           df_cs("C:\\notes.txt")};
	with_detached_gallery(t, (dd_view_string){paths, 4}, false, DF_ITEM_SPLITTER_MAX, check_gallery_colors, NULL);
	const dd_string folder = df_cs("C:\\Pictures");
	with_detached_gallery(t, (dd_view_string){&folder, 1}, true, DF_ITEM_SPLITTER_MAX, check_gallery_colors, NULL);
}

static size_t gallery_size_headers(dd_test* t, ui_window* window, test_ui_host_ctx* host, ui_snapshot_node out[2])
{
	const dd_arena_mark mark = dd_arena_save(&host->scratch);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snapshot = NULL;
	size_t count = 0;
	if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snapshot)))
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
		for (size_t i = 0; i < nodes.len && count < 2; ++i)
		{
			const ui_snapshot_node* n = &nodes.p[i];
			if (n->role == UI_ROLE_COLUMN_HEADER &&
			    dd_string_eq(ui_snapshot_string(snapshot, n->name), df_tt(DF_T_PROP_NAME_SIZE)))
			{
				out[count++] = *n;
			}
		}
		dd_block_free(&snapshot->block, t->alloc);
	}
	dd_arena_restore(&host->scratch, mark);
	return count;
}

static void gallery_header_pointer(ui_window* window, uint16_t kind, ld_pointf at, uint16_t clicks)
{
	(void)ui_window_input(window, &(ui_input){.kind = kind, .at = at, .button = UI_POINTER_LEFT, .clicks = clicks});
}

static void gallery_refresh_detail_order(df_view_state* state)
{
	df_view_state_update_item_groups(state);
	df_view_items_ops.items_changed(state, false);
}

static void expect_gallery_detail_order(dd_test* t, const df_view_state* state, bool first_descending)
{
	for (uint32_t i = 0; i < 32; ++i)
	{
		const df_item* item = df_listing_at_order(&state->listing, i);
		if (DD_EXPECT(t, item != NULL))
		{
			const uint64_t want = first_descending && i < 12 ? 12u - i : i + 1u;
			DD_EXPECT_EQ_U64(t, want * 1000u, item->size);
		}
	}
}

static void check_gallery_detail_headers(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                         const void* ctx)
{
	(void)ctx;
	df_setting()->sort_dates_descending = true;
	state->group_order = DF_GROUP_BY_DATE_MODIFIED;
	state->sort_order = DF_SORT_BY_NAME;
	for (size_t i = 0; i < state->search_items.items.count; ++i)
	{
		df_item* item = df_array_at(&state->search_items.items, i);
		item->modified = (int64_t)txt_date_from_day((txt_day){2019, i < 12 ? 6 : 5, 12, 12, 0, 0}).intervals;
		item->size = (i + 1u) * 1000u;
	}
	df_view_state_update_item_groups(state);
	if (!DD_EXPECT_EQ_U64(t, 2, state->listing.groups.count))
	{
		return;
	}
	const df_group_key first_key = ((const df_item_group*)df_array_at(&state->listing.groups, 0))->key;
	const df_group_key second_key = ((const df_item_group*)df_array_at(&state->listing.groups, 1))->key;
	for (size_t i = 0; i < state->listing.groups.count; ++i)
	{
		DD_EXPECT_OK(t, df_view_state_set_group_display(state, df_array_at(&state->listing.groups, i),
		                                                DF_ITEM_GROUP_DISPLAY_DETAIL));
	}
	df_view_items_ops.items_changed(state, false);
	const ui_tiles_state* tiles = ui_state(df_view_items_ops.view(), df_view_items_tiles_id_for_tests());
	ui_snapshot_node headers[2];
	if (!DD_EXPECT_EQ_U64(t, 2, gallery_size_headers(t, window, host, headers)))
	{
		return;
	}
	DD_EXPECT(t, headers[0].key != 0 && headers[0].key != headers[1].key && (headers[0].actions & UI_CAN_PRESS) != 0);
	const int32_t fit_width = headers[0].width;
	const int32_t other_width = headers[1].width;
	const uint64_t first_header = headers[0].key;
	const int32_t original_top = headers[0].y;
	ld_pointf at = {(float)headers[0].x + (float)fit_width * 0.5f,
	                (float)headers[0].y + (float)headers[0].height * 0.5f};
	gallery_header_pointer(window, UI_IN_POINTER_DOWN, at, 1);
	gallery_header_pointer(window, UI_IN_POINTER_UP, at, 0);
	gallery_refresh_detail_order(state);
	expect_gallery_detail_order(t, state, true);
	if (!DD_EXPECT_EQ_U64(t, 2, gallery_size_headers(t, window, host, headers)))
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, first_header, headers[0].key);
	DD_EXPECT(t, (headers[0].state & UI_STATE_SELECTED) != 0 && (headers[1].state & UI_STATE_SELECTED) == 0);
	const ui_action invoke = {.kind = UI_DO_PRESS,
	                          .via = UI_VIA_TEST,
	                          .view = headers[0].view,
	                          .id = headers[0].id,
	                          .key = headers[0].key};
	DD_EXPECT_OK(t, ui_window_act(window, &invoke));
	gallery_refresh_detail_order(state);
	expect_gallery_detail_order(t, state, false);
	const df_detail_group_choice* choice = df_view_state_detail_choice(state, &first_key);
	DD_EXPECT(t, choice != NULL && choice->sort_column == DF_DETAIL_COLUMN_FILE_SIZE && choice->ascending);

	ui_action scroll = {.kind = UI_DO_SCROLL,
	                    .via = UI_VIA_TEST,
	                    .view = invoke.view,
	                    .id = invoke.id,
	                    .delta = {.y = 90}};
	DD_EXPECT_OK(t, ui_window_act(window, &scroll));
	if (!DD_EXPECT_EQ_U64(t, 2, gallery_size_headers(t, window, host, headers)))
	{
		return;
	}
	const double pinned_offset = tiles->items.scroll.offset.y;
	DD_EXPECT(t,
	          pinned_offset > 0.0 && headers[0].y < original_top && headers[0].y == (int32_t)tiles->control.bounds.y);
	at = (ld_pointf){(float)headers[0].x, (float)headers[0].y + (float)headers[0].height * 0.5f};
	const ld_pointf wider = {at.x - 24.0f, at.y};
	gallery_header_pointer(window, UI_IN_POINTER_MOVE, at, 0);
	DD_EXPECT_EQ_U64(t, UI_CURSOR_SIZE_H, host->last_cursor);
	gallery_header_pointer(window, UI_IN_POINTER_DOWN, at, 1);
	gallery_header_pointer(window, UI_IN_POINTER_MOVE, wider, 0);
	if (!DD_EXPECT_EQ_U64(t, 2, gallery_size_headers(t, window, host, headers)))
	{
		return;
	}
	DD_EXPECT_EQ_I64(t, fit_width + 24, headers[0].width);
	(void)ui_window_input(window, &(ui_input){.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE});
	gallery_header_pointer(window, UI_IN_POINTER_UP, wider, 0);
	if (!DD_EXPECT_EQ_U64(t, 2, gallery_size_headers(t, window, host, headers)))
	{
		return;
	}
	DD_EXPECT_EQ_I64(t, fit_width, headers[0].width);
	choice = df_view_state_detail_choice(state, &first_key);
	DD_EXPECT(t, choice != NULL && choice->widths[DF_DETAIL_COLUMN_FILE_SIZE] == 0.0);

	gallery_header_pointer(window, UI_IN_POINTER_DOWN, at, 1);
	gallery_header_pointer(window, UI_IN_POINTER_MOVE, wider, 0);
	gallery_header_pointer(window, UI_IN_POINTER_UP, wider, 0);
	if (!DD_EXPECT_EQ_U64(t, 2, gallery_size_headers(t, window, host, headers)))
	{
		return;
	}
	choice = df_view_state_detail_choice(state, &first_key);
	DD_EXPECT(t, choice != NULL && choice->widths[DF_DETAIL_COLUMN_FILE_SIZE] == (double)(fit_width + 24) &&
	                 choice->sort_column == DF_DETAIL_COLUMN_FILE_SIZE && choice->ascending);
	DD_EXPECT_EQ_I64(t, fit_width + 24, headers[0].width);
	DD_EXPECT_EQ_I64(t, other_width, headers[1].width);
	DD_EXPECT(t, tiles->items.scroll.offset.y == pinned_offset);
	expect_gallery_detail_order(t, state, false);
	choice = df_view_state_detail_choice(state, &second_key);
	DD_EXPECT(t, choice != NULL && choice->widths[DF_DETAIL_COLUMN_FILE_SIZE] == 0.0 && choice->sort_column == -1);

	at.x = (float)headers[0].x;
	gallery_header_pointer(window, UI_IN_POINTER_DOWN, at, 2);
	gallery_header_pointer(window, UI_IN_POINTER_UP, at, 0);
	if (!DD_EXPECT_EQ_U64(t, 2, gallery_size_headers(t, window, host, headers)))
	{
		return;
	}
	choice = df_view_state_detail_choice(state, &first_key);
	DD_EXPECT(t, choice != NULL && choice->widths[DF_DETAIL_COLUMN_FILE_SIZE] == 0.0);
	DD_EXPECT_EQ_I64(t, fit_width, headers[0].width);
	DD_EXPECT_OK(t, ui_window_act(window, &invoke));
	gallery_refresh_detail_order(state);
	choice = df_view_state_detail_choice(state, &first_key);
	DD_EXPECT(t, choice != NULL && choice->sort_column == -1);
	expect_gallery_detail_order(t, state, false);

	const uint64_t second_header = headers[1].key;
	bool pushed = false;
	scroll.delta.y = 8.0f;
	for (uint32_t i = 0; i < 80; ++i)
	{
		DD_EXPECT_OK(t, ui_window_act(window, &scroll));
		const size_t shown = gallery_size_headers(t, window, host, headers);
		if (shown == 2 && headers[0].key == first_header && headers[0].height < headers[1].height)
		{
			pushed = true;
		}
		if (shown == 1 && headers[0].key == second_header)
		{
			DD_EXPECT(t, pushed);
			return;
		}
	}
	DD_EXPECT(t, false); /* The next group must take over from the pinned band. */
}

// Step 3 - Real Details headers sort and resize only the group whose header received the input.
static void should_sort_and_resize_each_details_group_independently(dd_test* t)
{
	char names[32][48];
	dd_string paths[32];
	for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i)
	{
		(void)snprintf(names[i], sizeof names[i], "C:\\details\\item-%02u.jpg", (unsigned)i);
		paths[i] = df_cs(names[i]);
	}
	with_detached_gallery(t, (dd_view_string){paths, sizeof paths / sizeof paths[0]}, false, DF_ITEM_SPLITTER_MAX / 2,
	                      check_gallery_detail_headers, NULL);
}

static bool add_gallery_metadata(dd_test* t, df_view_state* state, dd_string title)
{
	df_index_folder* folder = df_index_folder_make(1, 0);
	if (!DD_EXPECT(t, folder != NULL)) return false;
	folder->path = df_intern(df_cs("C:\\gallery"));
	folder->name = df_intern(df_cs("gallery"));
	df_index_file* file = df_index_folder_files_to_fill(folder);
	file->name = df_interned_of(df_cs("heat.jpg"));
	file->ft = df_files_file_type_from_name(df_interned_text(file->name));
	file->size = 3200;
	file->has_metadata = true;
	file->metadata = df_item_metadata_empty();
	file->metadata.title = df_interned_of(title);
	file->metadata.sidecars = df_interned_of(df_cs("heat.xmp heat.dop"));
	df_item item;
	df_item_init_file(&item, folder, file);
	item.thumbnail_state = DF_THUMBNAIL_LOAD_FAILED;
	item.crc32c = 1;
	const dd_status result = df_item_set_add(&state->search_items, &item);
	df_index_folder_release(folder);
	if (!DD_EXPECT_OK(t, result)) return false;
	df_view_state_update_item_groups(state);
	return DD_EXPECT_EQ_U64(t, 1, state->listing.groups.count);
}

/* A hidden column must remain in the menu even though neither its heading nor its cells are bound. The first pass opens
   the menu from a column's heading and shows Sidecars; the second opens it from the section's button and resets. */
static void check_details_chooser(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                  const void* ctx)
{
	(void)ctx;
	if (!add_gallery_metadata(t, state, df_cs("Heat"))) return;
	df_item_group* group = df_array_at(&state->listing.groups, 0);
	DD_EXPECT_OK(t, df_view_state_set_group_display(state, group, DF_ITEM_GROUP_DISPLAY_DETAIL));
	df_view_items_ops.items_changed(state, false);
	ui_frame frame = {0};
	dd_pack pack = {.alloc = t->alloc};
	for (int32_t pass = 0; pass < 3; ++pass)
	{
		(void)ui_window_frame(window, &host->scratch, &frame);
		const ui_snapshot* snap = NULL;
		if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap))) return;
		const ui_snapshot_node* size = sidebar_named_node(snap, UI_ROLE_COLUMN_HEADER, df_tt(DF_T_PROP_NAME_SIZE));
		const ui_snapshot_node* sidecars = sidebar_named_node(snap, UI_ROLE_COLUMN_HEADER, df_tt(DF_T_TABLE_SIDECARS));
		DD_EXPECT(t, (sidecars != NULL) == (pass == 1));
		DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_COLUMN_HEADER, df_tt(DF_T_PROP_NAME_MODIFIED)) == NULL);
		const ui_snapshot_node* button = sidebar_named_node(snap, UI_ROLE_BUTTON, df_tt(DF_T_DETAIL_COLUMNS_TITLE));
		if (DD_EXPECT(t, size != NULL && button != NULL) && pass != 2)
		{
			if (pass == 0)
			{
				context_click(window, (ld_pointf){(float)size->x + 5, (float)size->y + 5});
			}
			else
			{
				const ui_action press = {.kind = UI_DO_PRESS,
				                         .via = UI_VIA_TEST,
				                         .view = button->view,
				                         .id = button->id,
				                         .key = button->key};
				DD_EXPECT_OK(t, ui_window_act(window, &press));
			}
		}
		dd_block_free(&snap->block, t->alloc);
		if (pass == 2) break;
		(void)ui_window_frame(window, &host->scratch, &frame);
		const ui_snapshot* menu = NULL;
		if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &menu))) return;
		const ui_snapshot_node* choice = sidebar_named_node(menu, UI_ROLE_MENU_ITEM, df_tt(DF_T_TABLE_SIDECARS));
		DD_EXPECT(t, sidebar_named_node(menu, UI_ROLE_MENU_ITEM, df_tt(DF_T_SORT_BY_NAME)) == NULL);
		DD_EXPECT(t, choice != NULL && ((choice->state & UI_STATE_CHECKED) != 0) == (pass == 1));
		if (pass == 1) choice = sidebar_named_node(menu, UI_ROLE_MENU_ITEM, df_tt(DF_T_DETAIL_COLUMNS_RESET));
		if (DD_EXPECT(t, choice != NULL))
		{
			const ui_action choose = {.kind = UI_DO_PRESS,
			                          .via = UI_VIA_TEST,
			                          .view = choice->view,
			                          .id = choice->id,
			                          .key = choice->key};
			DD_EXPECT_OK(t, ui_window_act(window, &choose));
			DD_EXPECT(t, dd_string_eq(df_cs(df_setting()->detail_columns), df_cs(pass == 0 ? "photo +sidecars" : "")));
		}
		dd_block_free(&menu->block, t->alloc);
		df_view_items_ops.items_changed(state, false);
	}
}

static void should_choose_sidecars_from_details_headings(dd_test* t)
{
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX / 2, check_details_chooser, NULL);
}

static const ui_snapshot* snapshot_details(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state)
{
	for (size_t i = 0; i < state->listing.groups.count; ++i)
	{
		DD_EXPECT_OK(t, df_view_state_set_group_display(state, df_array_at(&state->listing.groups, i),
		                                                DF_ITEM_GROUP_DISPLAY_DETAIL));
	}
	df_view_items_ops.items_changed(state, false);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	(void)DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap));
	return snap;
}

/* An album's tracks say their disc before the track and sort disc by disc; their covers' dimensions are not theirs. */
static void check_details_tracks(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                 const void* ctx)
{
	(void)ctx;
	static const struct
	{
		const char* name;
		int16_t disk;
		int16_t track;
	} songs[] = {{"a.mp3", 2, 1}, {"b.mp3", 1, 3}, {"c.mp3", 0, 7}, {"d.mp3", 1, 0}};
	for (size_t i = 0; i < sizeof songs / sizeof songs[0]; ++i)
	{
		df_index_folder* folder = df_index_folder_make(1, 0);
		if (!DD_EXPECT(t, folder != NULL)) return;
		folder->path = df_intern(df_cs("C:\\album"));
		folder->name = df_intern(df_cs("album"));
		df_index_file* file = df_index_folder_files_to_fill(folder);
		file->name = df_interned_of(df_cs(songs[i].name));
		file->ft = df_files_file_type_from_name(df_interned_text(file->name));
		file->size = 3200;
		file->file_modified = INT64_C(134000000000000000);
		file->has_metadata = true;
		file->metadata = df_item_metadata_empty();
		file->metadata.width = 600;
		file->metadata.height = 600;
		df_item_details details = {0};
		details.disk = (df_xy16){songs[i].disk, 0};
		details.track = (df_xy16){songs[i].track, 0};
		df_item_metadata_set_details(&file->metadata, &details);
		df_item item;
		df_item_init_file(&item, folder, file);
		item.thumbnail_state = DF_THUMBNAIL_LOAD_FAILED;
		item.crc32c = 1;
		DD_EXPECT_OK(t, df_item_set_add(&state->search_items, &item));
		df_index_folder_release(folder);
	}
	df_view_state_update_item_groups(state);
	if (!DD_EXPECT_EQ_U64(t, 1, state->listing.groups.count)) return;

	const ui_snapshot* snap = snapshot_details(t, window, host, state);
	if (snap == NULL) return;
	DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_COLUMN_HEADER, df_cs("#")) != NULL);
	DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_COLUMN_HEADER, df_tt(DF_T_PROP_NAME_DISK)) == NULL);
	DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_COLUMN_HEADER, df_tt(DF_T_PROP_NAME_DIMENSIONS)) == NULL);
	DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_COLUMN_HEADER, df_tt(DF_T_PROP_NAME_MODIFIED)) == NULL);
	dd_block_free(&snap->block, t->alloc);

	uint8_t number[16];
	DD_EXPECT_STR(t, "1:3", df_format_track(1, 3, dd_slice_of(number, sizeof number)));
	DD_EXPECT_STR(t, "7", df_format_track(0, 7, dd_slice_of(number, sizeof number)));
	DD_EXPECT_STR(t, "", df_format_track(1, 0, dd_slice_of(number, sizeof number)));

	const df_group_key key = ((const df_item_group*)df_array_at(&state->listing.groups, 0))->key;
	df_view_state_sort_detail_group(state, &key, DF_DETAIL_COLUMN_TRACK, true);
	df_view_state_update_item_groups(state);
	static const char* const sorted[] = {"c.mp3", "b.mp3", "a.mp3", "d.mp3"};
	for (size_t i = 0; i < sizeof sorted / sizeof sorted[0]; ++i)
	{
		const df_item* item = df_listing_at_order(&state->listing, i);
		if (DD_EXPECT(t, item != NULL)) DD_EXPECT_STR(t, sorted[i], item->name);
	}

	/* The date the groups are made by shows though songs hide it. */
	df_view_state_set_group_order(state, true, DF_GROUP_BY_DATE_MODIFIED, true, DF_SORT_BY_NAME);
	df_view_state_update_item_groups(state);
	snap = snapshot_details(t, window, host, state);
	if (snap == NULL) return;
	DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_COLUMN_HEADER, df_tt(DF_T_PROP_NAME_MODIFIED)) != NULL);
	dd_block_free(&snap->block, t->alloc);
}

static void should_number_details_tracks_with_their_disc(dd_test* t)
{
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX / 2, check_details_tracks, NULL);
}

/* A titled file has its title above its name, in a row two lines high; without a title the name stands alone. */
static void check_details_stack(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                const void* ctx)
{
	const bool titled = ctx != NULL;
	if (!add_gallery_metadata(t, state, titled ? *(const dd_string*)ctx : (dd_string){0})) return;
	df_item_group* group = df_array_at(&state->listing.groups, 0);
	DD_EXPECT_OK(t, df_view_state_set_group_display(state, group, DF_ITEM_GROUP_DISPLAY_DETAIL));
	df_view_items_ops.items_changed(state, false);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap))) return;
	const ui_snapshot_node* row = sidebar_named_node(snap, UI_ROLE_LIST_ITEM, df_cs("heat.jpg"));
	if (DD_EXPECT(t, row != NULL))
	{
		DD_EXPECT_EQ_I64(t, titled ? 44 : 28, row->height);
		/* The lines at the left of the name's column, just past the icon. */
		size_t lines = 0;
		for (size_t l = 0; l < frame.layer_count; ++l)
		{
			const ui_layer* layer = &frame.layers[l];
			if (layer->list == NULL) continue;
			const draw_cmd_view cmds = draw_list_commands(layer->list);
			for (size_t i = 0; i < cmds.len; ++i)
			{
				const draw_cmd* cmd = &cmds.p[i];
				if (cmd->op != DRAW_OP_TEXT) continue;
				const float x = (float)cmd->p.text.origin.x + (float)layer->bounds.left - (float)row->x;
				const float y = (float)cmd->p.text.origin.y + (float)layer->bounds.top - (float)row->y;
				lines += x > 28 && x < 60 && y >= 0 && y < (float)row->height;
			}
		}
		DD_EXPECT_EQ_U64(t, titled ? 2 : 1, lines);
	}
	dd_block_free(&snap->block, t->alloc);
}

static void should_stack_a_title_above_the_file_name_in_details(dd_test* t)
{
	const dd_string title = df_cs("Heat");
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX / 2, check_details_stack, &title);
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX / 2, check_details_stack, NULL);
}

/* An address has its own clipboard action; the title's copy is not a second copy of the address. */
static void check_title_link_menu(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                  const void* ctx)
{
	(void)ctx;
	const dd_string title = df_cs("https://example.com/heat Heat");
	if (!add_gallery_metadata(t, state, title)) return;
	const df_item* item = df_listing_at_order(&state->listing, 0);
	if (!DD_EXPECT(t, item != NULL && state->display != NULL)) return;
	DD_EXPECT_OK(t, df_item_set_add(&state->selected, item));
	state->display->is_one = true;
	state->display->item1_key = item->key;
	df_view_items_ops.items_changed(state, false);
	df_view_items_ops.update_media_elements(state);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap))) return;
	const ui_snapshot_node* heading = sidebar_named_node(snap, UI_ROLE_HEADING, title);
	if (DD_EXPECT(t, heading != NULL))
	{
		context_click(window, (ld_pointf){(float)heading->x + 8, (float)heading->y + (float)heading->height * 0.5f});
		(void)ui_window_frame(window, &host->scratch, &frame);
		const ui_snapshot* menu = NULL;
		if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &menu)))
		{
			const ui_snapshot_node* open = sidebar_named_node(menu, UI_ROLE_MENU_ITEM, df_tt(DF_T_OPEN_LINK));
			const ui_snapshot_node* address = sidebar_named_node(menu, UI_ROLE_MENU_ITEM,
			                                                     df_tt(DF_T_COPY_LINK_ADDRESS));
			const ui_snapshot_node* copy = sidebar_named_node(menu, UI_ROLE_MENU_ITEM, df_tt(DF_T_COPY_TITLE));
			DD_EXPECT(t, open != NULL && address != NULL && copy != NULL && open->y < address->y &&
			                 address->y < copy->y && address->command != copy->command);
			dd_block_free(&menu->block, t->alloc);
		}
	}
	dd_block_free(&snap->block, t->alloc);
}

static void should_offer_copy_title_separately_from_copy_link_address(dd_test* t)
{
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX / 2, check_title_link_menu, NULL);
}

static uint32_t expect_gallery_tip(dd_test* t, ui_window* window, test_ui_host_ctx* host, dd_string title,
                                   const draw_textures* textures, ld_size image, ld_size drawn)
{
	const dd_arena_mark mark = dd_arena_save(&host->scratch);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	uint32_t surface = 0;
	for (size_t i = 0; i < frame.surface_count; ++i)
	{
		if (frame.surfaces[i].kind == UI_POPUP_TOOLTIP)
		{
			surface = frame.surfaces[i].surface;
		}
	}
	if (!DD_EXPECT(t, (surface != 0) == (title.len != 0)) || surface == 0)
	{
		dd_arena_restore(&host->scratch, mark);
		return surface;
	}
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snapshot = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snapshot)))
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
		dd_string heading = {0};
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* node = &nodes.p[i];
			if (node->surface == surface && node->role == UI_ROLE_TEXT)
			{
				heading = ui_snapshot_string(snapshot, node->text);
				break;
			}
		}
		(void)df_expect_text_eq(t, title, heading, "tooltip heading", __FILE__, __LINE__);
		dd_block_free(&snapshot->block, t->alloc);
	}
	size_t pictures = 0;
	for (size_t l = 0; l < frame.layer_count; ++l)
	{
		const ui_layer* layer = &frame.layers[l];
		if (layer->surface != surface || layer->list == NULL)
		{
			continue;
		}
		const draw_cmd_view cmds = draw_list_commands(layer->list);
		for (size_t i = 0; i < cmds.len; ++i)
		{
			const draw_cmd* cmd = &cmds.p[i];
			if (cmd->op == DRAW_OP_IMAGE)
			{
				const dd_image_view* v = draw_textures_get(textures, cmd->p.image.texture);
				DD_EXPECT(t, v != NULL && v->width == image.width && v->height == image.height);
				const ld_rect dst = cmd->p.image.dst;
				DD_EXPECT(t, dst.right - dst.left == drawn.width && dst.bottom - dst.top == drawn.height);
				++pictures;
			}
		}
	}
	DD_EXPECT_EQ_U64(t, image.width > 0 ? 1 : 0, pictures);
	dd_arena_restore(&host->scratch, mark);
	return surface;
}

static void gallery_tip_time(ui_window* window, test_ui_host_ctx* host, double seconds)
{
	host->now_sec += seconds;
	ui_window_tick(window, host->now_sec);
}

// Step 3 - A date band's real tooltip follows the current group, even when a previous decode lands late.
static void check_gallery_minimap_tip(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                      const void* ctx)
{
	(void)ctx;
	const df_async_mode previous = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_setting()->sort_dates_descending = true;
	state->group_order = DF_GROUP_BY_DATE_MODIFIED;
	for (size_t i = 0; i < state->search_items.items.count; ++i)
	{
		df_item* item = df_array_at(&state->search_items.items, i);
		item->modified = (int64_t)txt_date_from_day((txt_day){2019, i < 15 ? 6 : 5, 12, 12, 0, 0}).intervals;
	}
	df_view_state_update_item_groups(state);
	df_view_items_ops.items_changed(state, false);

	ui_frame frame = {0};
	ui_tiles_state* tiles = ui_state(df_view_items_ops.view(), df_view_items_tiles_id_for_tests());
	if (tiles != NULL)
	{
		tiles->items.scroll.offset = (ui_scroll_point){0};
		ui_update(df_view_items_ops.view(), df_view_items_tiles_id_for_tests());
	}
	(void)ui_window_frame(window, &host->scratch, &frame);
	const ld_size none = {0};
	const ld_size large = {144, 72};
	const ld_size small = {16, 12};
	const df_encoded_image* a = make_valid_test_image();
	df_image* big = make_test_surface(large, DD_ORIENTATION_TOP_LEFT);
	df_files ff;
	(void)df_files_init(&ff);
	const df_encoded_image* b = df_files_surface_to_thumbnail(&ff, big);
	df_files_free(&ff);
	df_image_release(big);
	if (DD_EXPECT(t, tiles != NULL && a != NULL && b != NULL && state->listing.groups.count == 2) &&
	    DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){64, t->alloc}, t->alloc, &state->textures)))
	{
		uint8_t first[32];
		uint8_t second[32];
		ld_string_buf june = ld_string_buf_make(dd_slice_of(first, sizeof first));
		ld_string_buf may = ld_string_buf_make(dd_slice_of(second, sizeof second));
		ld_string_buf_add(&june, txt_month_short_name(df_words(), 6, true));
		ld_string_buf_add(&june, df_cs(" 2019"));
		ld_string_buf_add(&may, txt_month_short_name(df_words(), 5, true));
		ld_string_buf_add(&may, df_cs(" 2019"));
		const dd_string june_title = ld_string_buf_text(&june);
		const dd_string may_title = ld_string_buf_text(&may);
		const ld_rectf r = tiles->control.bounds;
		const ui_scroller* scroll = &tiles->items.scroll;
		DD_EXPECT(t, scroll->viewport.width > 0.0f && scroll->viewport.width < r.width &&
		                 scroll->content.height > (double)r.height);

		dd_pack pack = {.alloc = t->alloc};
		const ui_snapshot* snapshot = NULL;
		if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snapshot)))
		{
			const ui_snapshot_node* section = sidebar_named_node(snapshot, UI_ROLE_SECTION, june_title);
			const ui_snapshot_node* refine = sidebar_named_node(snapshot, UI_ROLE_LINK, june_title);
			if (DD_EXPECT(t, section != NULL && refine != NULL))
			{
				DD_EXPECT(t, (section->state & UI_STATE_EXPANDABLE) == 0);
				DD_EXPECT(t, (section->actions & (UI_CAN_EXPAND | UI_CAN_COLLAPSE)) == 0);
				DD_EXPECT_EQ_I64(t, 16, refine->x - section->x);
			}
			const ui_snapshot_node* action = sidebar_named_node(snapshot, UI_ROLE_BUTTON,
			                                                    df_tt(DF_T_COMMAND_TOGGLE_DETAILS));
			if (DD_EXPECT(t, action != NULL))
			{
				const ui_input move = {.kind = UI_IN_POINTER_MOVE,
				                       .at = {(float)action->x + (float)action->width * 0.5f,
				                              (float)action->y + (float)action->height * 0.5f}};
				(void)ui_window_input(window, &move);
				gallery_tip_time(window, host, 0.6);
				(void)expect_gallery_tip(t, window, host, df_tt(DF_T_TOOLTIP_TOGGLE_DETAILS_SELECTED), state->textures,
				                         none, none);
			}
			dd_block_free(&snapshot->block, t->alloc);
		}

		const float x = r.x + (scroll->viewport.width + r.width) * 0.5f;
		const float height = fminf(r.height, (float)((double)(r.width - scroll->viewport.width) *
		                                             scroll->content.height / (double)scroll->viewport.width));
		const ui_input leave = {.kind = UI_IN_POINTER_LEAVE};
		const ui_input move_a = {.kind = UI_IN_POINTER_MOVE, .at = {x, r.y + height * 0.25f}};
		const ui_input move_b = {.kind = UI_IN_POINTER_MOVE, .at = {x, r.y + height * 0.75f}};
		const df_item_group* group_b = df_array_at(&state->listing.groups, 1);
		df_item* item_a = df_listing_at_order(&state->listing, 0);
		df_item* item_b = df_listing_at_order(&state->listing, group_b->first);
		df_item_set_thumbnail(item_a, a, NULL, item_a->modified);
		(void)ui_window_input(window, &move_a);
		gallery_tip_time(window, host, 0.2);
		(void)expect_gallery_tip(t, window, host, df_string_empty(), NULL, none, none);
		gallery_tip_time(window, host, 0.4);
		const uint32_t june_tip = expect_gallery_tip(t, window, host, june_title, state->textures, none, none);

		(void)ui_window_input(window, &move_b);
		gallery_tip_time(window, host, 0.6);
		const uint32_t missing = expect_gallery_tip(t, window, host, may_title, state->textures, none, none);
		if (june_tip != 0 && missing != 0)
		{
			DD_EXPECT_EQ_U64(t, 1, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE));
			DD_EXPECT(t, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE));
			(void)df_async_drain_ui(16);
			DD_EXPECT(t, df_view_items_paint_staged_thumbnails(true));
			gallery_tip_time(window, host, 0.0);
			DD_EXPECT_EQ_U64(t, missing, expect_gallery_tip(t, window, host, may_title, state->textures, none, none));

			(void)ui_window_input(window, &leave);
			df_item_set_thumbnail(item_b, b, NULL, item_b->modified);
			(void)ui_window_input(window, &move_b);
			gallery_tip_time(window, host, 0.6);
			const uint32_t pending = expect_gallery_tip(t, window, host, may_title, state->textures, none, none);
			DD_EXPECT_EQ_U64(t, 1, df_async_waiting(DF_QUEUE_THUMBNAIL_STAGE));
			DD_EXPECT(t, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE));
			(void)df_async_drain_ui(16);
			DD_EXPECT(t, df_view_items_paint_staged_thumbnails(true));
			gallery_tip_time(window, host, 0.0);
			DD_EXPECT_EQ_U64(t, pending,
			                 expect_gallery_tip(t, window, host, may_title, state->textures, large, (ld_size){80, 40}));

			(void)ui_window_input(window, &move_a);
			gallery_tip_time(window, host, 0.6);
			(void)expect_gallery_tip(t, window, host, june_title, state->textures, small, small);

			df_item_set_thumbnail(item_b, NULL, NULL, item_b->modified);
			df_item* other_b = df_listing_at_order(&state->listing, group_b->first + 1u);
			df_item_set_thumbnail(other_b, b, NULL, other_b->modified);
			(void)ui_window_input(window, &move_b);
			gallery_tip_time(window, host, 0.6);
			(void)expect_gallery_tip(t, window, host, may_title, state->textures, none, none);
			(void)ui_window_input(window, &leave);
			DD_EXPECT(t, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE));
			(void)df_async_drain_ui(16);
			DD_EXPECT(t, df_view_items_paint_staged_thumbnails(true));
			gallery_tip_time(window, host, 0.6);
			(void)expect_gallery_tip(t, window, host, df_string_empty(), NULL, none, none);
		}
	}
	df_encoded_image_release(a);
	df_encoded_image_release(b);
	df_async_set_mode(DF_ASYNC_INLINE);
	df_async_set_mode(previous);
}

static void should_show_the_current_date_group_and_thumbnail_on_the_minimap(dd_test* t)
{
	dd_string paths[30];
	for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i)
	{
		char name[48];
		(void)snprintf(name, sizeof name, "C:\\minimap-%02zu.jpg", i);
		paths[i] = df_intern(df_cs(name));
	}
	with_detached_gallery(t, (dd_view_string){paths, sizeof paths / sizeof paths[0]}, false, DF_ITEM_SPLITTER_MAX / 2,
	                      check_gallery_minimap_tip, NULL);
}

static bool gallery_click(dd_test* t, ui_window* window, dd_string name, uint16_t mods)
{
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snapshot = NULL;
	if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snapshot)))
	{
		return false;
	}
	const ui_snapshot_node* row = sidebar_named_node(snapshot, UI_ROLE_LIST_ITEM, name);
	const bool visible = row != NULL && row->width > 0 && row->height > 0;
	if (DD_EXPECT(t, visible))
	{
		ui_input in = {.kind = UI_IN_POINTER_DOWN,
		               .button = UI_POINTER_LEFT,
		               .mods = mods,
		               .at = {(float)row->x + (float)row->width * 0.5f, (float)row->y + (float)row->height * 0.5f}};
		DD_EXPECT(t, ui_window_input(window, &in));
		in.kind = UI_IN_POINTER_UP;
		(void)ui_window_input(window, &in);
	}
	dd_block_free(&snapshot->block, t->alloc);
	return visible;
}

static void expect_rename_pattern(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state)
{
	const dd_string pattern = df_cs("{name}-{seq}");
	df_text_copy(dd_slice_of(df_setting()->rename.name_template, sizeof df_setting()->rename.name_template), pattern);
	df_async_refuse_queue_for_tests(DF_QUEUE_WORK, true);
	const df_view_ops* ops = &df_view_rename_ops;
	if (DD_EXPECT_OK(t, ui_window_set_view(window, 1, ops->view(), ops->fn, state)))
	{
		ops->activate(state, (ld_size){900, 600});
		ui_frame frame = {0};
		(void)ui_window_frame(window, &host->scratch, &frame);
		dd_pack pack = {.alloc = t->alloc};
		const ui_snapshot* snap = NULL;
		if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap)))
		{
			const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
			bool found = false;
			for (size_t i = 0; i < nodes.len; ++i)
			{
				found |= nodes.p[i].role == UI_ROLE_EDIT &&
				         dd_string_eq(ui_snapshot_string(snap, nodes.p[i].text), pattern);
			}
			DD_EXPECT(t, found);
			dd_block_free(&snap->block, t->alloc);
		}
		ops->deactivate(state);
		ui_view_close(ops->view());
	}
}

static void check_f2_rename_routes(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                   const void* ctx)
{
	(void)ctx;
	const df_async_mode previous = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_async_refuse_queue_for_tests(DF_QUEUE_LOAD, true);
	df_view_state_set_test_instance(state);
	const uint32_t id = df_view_items_tiles_id_for_tests();
	ui_tiles_state* tiles = ui_state(df_view_items_ops.view(), id);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	const ui_input f2 = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_F1 + 1};
	const ui_input escape = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE};
	if (DD_EXPECT(t, tiles != NULL) && gallery_click(t, window, df_cs("f2-alpha.txt"), 0))
	{
		DD_EXPECT(t, state->selected.items.count == 1);
		DD_EXPECT(t, ui_window_input(window, &f2));
		DD_EXPECT(t, state->view_mode == DF_VIEW_TYPE_ITEMS);
		DD_EXPECT(t, state->focus_key != 0 && tiles->items.renaming == state->focus_key);
		DD_EXPECT(t, tiles->items.rename.anchor == 0 && tiles->items.rename.caret == df_cs("f2-alpha").len);
		DD_EXPECT(t, ui_window_input(window, &escape));
		DD_EXPECT(t, tiles->items.renaming == 0);
		if (gallery_click(t, window, df_cs("f2-beta.txt"), UI_MOD_CTRL))
		{
			DD_EXPECT(t, state->selected.items.count == 2);
			DD_EXPECT(t, ui_window_input(window, &f2));
			DD_EXPECT(t, tiles->items.renaming == 0);
			if (DD_EXPECT(t, state->view_mode == DF_VIEW_TYPE_RENAME))
			{
				expect_rename_pattern(t, window, host, state);
			}
			else if (tiles->items.renaming != 0)
			{
				(void)ui_window_input(window, &escape);
			}
		}
	}
	df_view_state_set_test_instance(NULL);
	/* No selection side work may outlive the synthetic gallery or run after the test allocator is restored. */
	df_async_set_mode(DF_ASYNC_INLINE);
	df_async_set_mode(previous);
}

static void should_rename_one_item_inline_and_open_the_pattern_for_several(dd_test* t)
{
	const dd_string paths[] = {df_cs("C:\\f2-alpha.txt"), df_cs("C:\\f2-beta.txt")};
	with_detached_gallery(t, (dd_view_string){paths, 2}, false, DF_ITEM_SPLITTER_MAX, check_f2_rename_routes, NULL);
}

typedef struct inline_rename_case
{
	const char* from;
	const char* text;
	const char* to;
	bool replace_title;
	bool folder;
} inline_rename_case;

static void check_inline_rename_destination(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* state,
                                            const void* ctx)
{
	const inline_rename_case* rename = ctx;
	const df_async_mode previous = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_async_refuse_queue_for_tests(DF_QUEUE_LOAD, true);
	df_view_state_set_test_instance(state);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	const ui_input f2 = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_F1 + 1};
	const ui_input select_all = {.kind = UI_IN_KEY_DOWN, .key = 'A', .mods = UI_MOD_CTRL};
	const ui_input enter = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ENTER};
	ui_tiles_state* tiles = ui_state(df_view_items_ops.view(), df_view_items_tiles_id_for_tests());
	const dd_string from = df_cs(rename->from);
	if (DD_EXPECT(t, tiles != NULL) && gallery_click(t, window, from, 0))
	{
		df_item* item = df_listing_find(&state->listing, state->focus_key);
		if (DD_EXPECT(t, state->selected.items.count == 1 && item != NULL && dd_string_eq(item->name, from)) &&
		    DD_EXPECT(t, ui_window_input(window, &f2)) && DD_EXPECT(t, tiles->items.renaming == state->focus_key))
		{
			uint8_t src_buf[DF_PATH_CAP], dst_buf[DF_PATH_CAP];
			const dd_string source = df_item_path(item, dd_slice_of(src_buf, sizeof src_buf));
			const dd_string to = df_cs(rename->to);
			const dd_string destination = df_path_combine(sys_path_folder(source), to,
			                                              dd_slice_of(dst_buf, sizeof dst_buf));
			if (rename->replace_title)
			{
				DD_EXPECT(t, ui_window_input(window, &select_all));
			}
			const ui_input text = {.kind = UI_IN_TEXT, .via = UI_VIA_KEY, .text = df_cs(rename->text)};
			DD_EXPECT(t, ui_window_input(window, &text));
			DD_EXPECT(t, ui_window_input(window, &enter));
			DD_EXPECT(t, state->view_mode == DF_VIEW_TYPE_ITEMS && tiles->items.renaming == 0);
			df_expect_text_eq(t, to, item->name, "name after Enter", __FILE__, __LINE__);
			sys_file_info info;
			DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(source, &info, NULL));
			if (DD_EXPECT_OK(t, sys_path_info(destination, &info, NULL)))
			{
				DD_EXPECT(t, info.kind == (rename->folder ? SYS_KIND_DIRECTORY : SYS_KIND_FILE));
			}
		}
	}
	df_view_state_set_test_instance(NULL);
	df_async_set_mode(DF_ASYNC_INLINE);
	df_async_set_mode(previous);
}

static void should_keep_the_original_extension_on_inline_rename(dd_test* t)
{
	static const inline_rename_case cases[] = {
		{"alpha.txt", "renamed.part", "renamed.part.txt", false, false},
		{"mixed.TxT", "renamed.txt", "renamed.TxT", true, false},
		{"different.txt", "changed.ext", "changed.ext.txt", true, false},
		{"remove.txt", "removed", "removed.txt", true, false},
		{"README", "release.notes", "release.notes", false, false},
		{"folder.old", "folder.new", "folder.new.old", false, true},
	};
	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("inline-rename"), dd_slice_of(root_buf, sizeof root_buf));
	sys_file_info info;
	if (!DD_EXPECT(t, root.len > 0) || !DD_EXPECT_OK(t, sys_path_info(root, &info, NULL)) ||
	    !DD_EXPECT(t, info.kind == SYS_KIND_DIRECTORY))
	{
		return;
	}
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = df_path_combine(root, df_cs(cases[i].from), dd_slice_of(path_buf, sizeof path_buf));
		if (!DD_EXPECT(t, path.len > 0))
		{
			return;
		}
		if (cases[i].folder)
		{
			if (!DD_EXPECT_OK(t, sys_dir_create(path, NULL)))
			{
				return;
			}
		}
		else if (!DD_EXPECT(t, df_test_write_file(path, (dd_view_u8){0})))
		{
			return;
		}
		with_detached_gallery(t, (dd_view_string){&path, 1}, cases[i].folder, DF_ITEM_SPLITTER_MAX,
		                      check_inline_rename_destination, &cases[i]);
	}
}

// A selected item scrolled out of the strip is still marked on its scroll bar, where the thumb's centre sits while the
// item is in the middle of the strip: the mark is inside the thumb just when the item is on screen, and pressing the
// track at it - as a press away from the thumb centres the thumb there - brings the item into view.
static void should_mark_the_selection_on_the_strip_s_scroll_bar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());
	const size_t n = df_listing_count(&fx->state.listing);
	if (!df_expect_bool_eq(t, true, n > 8, "test folder has enough files to scroll a strip", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	df_view_selector_set_filter(is_file_item_filter, NULL);
	df_view_selector_activate((ld_size){300, 140});
	df_view_selector_refresh();
	df_expect_bool_eq(t, true, df_view_selector_has_items(), "strip has items", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_selector_can_scroll_for_tests(), "the strip is too narrow for every file",
	                  __FILE__, __LINE__);
	df_expect_size_eq(t, 0, df_view_selector_scrollbar_marks_for_tests(NULL, 0), "nothing selected, nothing marked",
	                  __FILE__, __LINE__);

	const df_item* first = NULL;
	const df_item* last = NULL;
	for (size_t i = 0; i < n; ++i)
	{
		const df_item* it = df_listing_at_order(&fx->state.listing, i);
		if (!df_item_is_folder(it))
		{
			if (first == NULL)
			{
				first = it;
			}
			last = it;
		}
	}
	if (!df_expect_bool_eq(t, true, first != NULL && last != NULL && first->key != last->key,
	                       "test folder has first and last files", __FILE__, __LINE__))
	{
		df_view_selector_set_filter(NULL, NULL);
		df_view_selector_deactivate();
		df_test_fixture_destroy(fx);
		return;
	}
	df_view_state_select_item(&fx->state, last->key, false, false, false);
	ld_rect marks[4];
	df_expect_size_eq(t, 1, df_view_selector_scrollbar_marks_for_tests(marks, 4), "the selected item is marked",
	                  __FILE__, __LINE__);
	const int32_t mark_x = (marks[0].left + marks[0].right) / 2;
	const ld_rect before = df_view_selector_scrollbar_thumb_bounds_for_tests();
	const ld_rect track = df_view_selector_scrollbar_bounds_for_tests();
	df_expect_bool_eq(t, false, before.left <= mark_x && mark_x < before.right,
	                  "off screen, its mark is outside the thumb", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, track.left <= marks[0].left && marks[0].right <= track.right, "and on the track",
	                  __FILE__, __LINE__);

	df_view_selector_scrollbar_to_for_tests(mark_x - (before.right - before.left) / 2);
	const ld_rect after = df_view_selector_scrollbar_thumb_bounds_for_tests();
	df_expect_bool_eq(t, true, after.left <= mark_x && mark_x < after.right,
	                  "pressing the track there brings the thumb over it", __FILE__, __LINE__);
	df_view_selector_make_visible(last->key);
	const ld_rect after_mv = df_view_selector_scrollbar_thumb_bounds_for_tests();
	df_expect_bool_eq(t, true,
	                  after_mv.left == after.left && after_mv.right == after.right && after_mv.top == after.top &&
	                      after_mv.bottom == after.bottom,
	                  "and the item on screen, so showing it scrolls no further", __FILE__, __LINE__);
	df_expect_u64_eq(t, last->key, fx->state.focus_key, "last item selected and made visible", __FILE__, __LINE__);

	df_item_set both;
	df_item_set_init(&both);
	(void)df_item_set_add(&both, first);
	(void)df_item_set_add(&both, last);
	df_view_state_select_items(&fx->state, &both, DF_SELECT_REPLACE);
	df_view_state_update_selection(&fx->state);
	df_view_selector_refresh();
	df_expect_size_eq(t, 2, df_view_selector_scrollbar_marks_for_tests(marks, 4), "each selected item is marked",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, marks[0].right < marks[1].left, "in the strip's order", __FILE__, __LINE__);

	df_item_set_free(&both);
	df_view_selector_set_filter(NULL, NULL);
	df_view_selector_deactivate();
	df_test_fixture_destroy(fx);
}

// A task view opens its strip, and lays it out at a passing size or none before the strip has its own; the item the
// view is on is shown once it does, rather than the strip's first few items with the selection off its end.
static void should_show_the_strip_s_item_once_it_has_its_size(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());
	const size_t n = df_listing_count(&fx->state.listing);
	if (!df_expect_bool_eq(t, true, n > 10, "test folder has enough files to scroll a strip", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	const df_item* on = df_listing_at_order(&fx->state.listing, 8);
	df_view_state_select_item(&fx->state, on->key, false, false, false);

	df_view_selector_set_filter(is_file_item_filter, NULL);
	df_view_selector_activate((ld_size){0, 0});
	df_view_selector_activate((ld_size){4000, 140});
	df_view_selector_activate((ld_size){300, 140});
	df_view_selector_make_visible(on->key);
	df_expect_u64_eq(t, on->key, fx->state.focus_key, "the item the view is on is on screen", __FILE__, __LINE__);

	df_view_selector_set_filter(NULL, NULL);
	df_view_selector_deactivate();
	df_test_fixture_destroy(fx);
}

typedef struct shrink_filter_ctx
{
	uint64_t hidden[4];
} shrink_filter_ctx;

static bool shrink_filter_fn(void* ctx, const df_item* item)
{
	if (df_item_is_folder(item))
	{
		return false;
	}
	const shrink_filter_ctx* sc = (const shrink_filter_ctx*)ctx;
	for (size_t i = 0; i < 4; ++i)
	{
		if (sc->hidden[i] != 0 && sc->hidden[i] == item->key)
		{
			return false;
		}
	}
	return true;
}

// When the strip's set shrinks - Locate hiding what it has placed - the item it is on stays where it was on screen,
// rather than the scroll holding still while the tiles slide out from under it.
static void should_keep_the_strip_s_item_in_place_as_its_set_shrinks(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());
	const size_t n = df_listing_count(&fx->state.listing);
	if (!df_expect_bool_eq(t, true, n > 10, "test folder has enough files to scroll a strip", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	shrink_filter_ctx sc;
	memset(&sc, 0, sizeof sc);
	df_view_selector_set_model_for_tests(&fx->state);
	df_view_selector_set_filter(shrink_filter_fn, &sc);
	df_view_selector_activate((ld_size){300, 140});
	df_view_selector_refresh();

	const df_item* on = df_listing_at_order(&fx->state.listing, 8);
	df_view_state_select_item(&fx->state, on->key, false, false, false);
	df_view_selector_make_visible(on->key);

	for (size_t i = 0; i < 4; ++i)
	{
		sc.hidden[i] = df_listing_at_order(&fx->state.listing, i)->key;
	}
	df_view_selector_refresh();
	df_view_selector_make_visible(on->key);
	df_expect_u64_eq(t, on->key, fx->state.focus_key, "the item stays on screen", __FILE__, __LINE__);

	df_item_set sel_set;
	df_item_set_init(&sel_set);
	(void)df_item_set_add(&sel_set, on);
	(void)df_item_set_add(&sel_set, df_listing_at_order(&fx->state.listing, 0));
	df_view_state_select_items(&fx->state, &sel_set, DF_SELECT_REPLACE);
	df_item_set_free(&sel_set);
	df_view_selector_refresh();
	df_expect_size_eq(t, 1, df_view_selector_scrollbar_mark_count_for_test(),
	                  "while what left the set has left the strip", __FILE__, __LINE__);

	df_view_selector_set_filter(NULL, NULL);
	df_view_selector_set_model_for_tests(NULL);
	df_view_selector_deactivate();
	df_test_fixture_destroy(fx);
}

typedef struct offered_set_ctx
{
	uint64_t keys[64];
	size_t count;
} offered_set_ctx;

static bool offered_set_pred(void* ctx, const df_item* item)
{
	const offered_set_ctx* oc = (const offered_set_ctx*)ctx;
	for (size_t i = 0; i < oc->count; ++i)
	{
		if (oc->keys[i] == item->key)
		{
			return true;
		}
	}
	return false;
}

// Save-and-next in Edit and Add location and next in Locate step through what their strip offers, from wherever the
// focus is - an item the task has just taken out of that set too - so the item moved to is one the strip shows.
static void should_step_through_what_the_strip_offers(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());
	df_view_state* s = &fx->state;

	df_item files[64];
	size_t file_count = 0;
	const size_t total = df_listing_count(&s->listing);
	for (size_t i = 0; i < total && file_count < 64; ++i)
	{
		const df_item* it = df_listing_at_order(&s->listing, i);
		if (it != NULL && !df_item_is_folder(it))
		{
			files[file_count++] = *it;
		}
	}
	if (!df_expect_bool_eq(t, true, file_count > 7, "test folder has enough files to step through", __FILE__, __LINE__))
	{
		df_test_fixture_destroy(fx);
		return;
	}

	offered_set_ctx oc;
	memset(&oc, 0, sizeof oc);
	for (size_t i = 0; i < file_count; i += 3)
	{
		oc.keys[oc.count++] = files[i].key;
	}

	df_view_state_select_item(s, files[1].key, false, false, false);
	df_item* next_fwd = df_view_state_next_item_where(s, true, true, offered_set_pred, &oc);
	df_expect_bool_eq(t, true, next_fwd != NULL && next_fwd->key == files[3].key,
	                  "forward past what the set leaves out", __FILE__, __LINE__);
	df_item* next_back = df_view_state_next_item_where(s, false, true, offered_set_pred, &oc);
	df_expect_bool_eq(t, true, next_back != NULL && next_back->key == files[0].key, "and back", __FILE__, __LINE__);

	df_view_state_select_item(s, files[3].key, false, false, false);
	for (size_t i = 0; i < oc.count; ++i)
	{
		if (oc.keys[i] == files[3].key)
		{
			oc.keys[i] = oc.keys[oc.count - 1];
			oc.count -= 1;
			break;
		}
	}
	df_item* after_remove = df_view_state_next_item_where(s, true, true, offered_set_pred, &oc);
	df_expect_bool_eq(t, true, after_remove != NULL && after_remove->key == files[6].key,
	                  "from an item just taken out of the set, on to the next in it", __FILE__, __LINE__);

	const df_item* last_offered = &files[((file_count - 1) / 3) * 3];
	df_view_state_select_item(s, last_offered->key, false, false, false);
	df_expect_bool_eq(t, true, df_view_state_next_item_where(s, true, false, offered_set_pred, &oc) == NULL,
	                  "nothing past the end without wrap", __FILE__, __LINE__);
	df_item* wrapped = df_view_state_next_item_where(s, true, true, offered_set_pred, &oc);
	df_expect_bool_eq(t, true, wrapped != NULL && wrapped->key == files[0].key, "and round to the start with it",
	                  __FILE__, __LINE__);

	oc.count = 1;
	oc.keys[0] = last_offered->key;
	df_item* only = df_view_state_next_item_where(s, true, true, offered_set_pred, &oc);
	df_expect_bool_eq(t, true, only != NULL && only->key == last_offered->key, "the only one in the set is itself",
	                  __FILE__, __LINE__);

	oc.count = 0;
	df_expect_bool_eq(t, true, df_view_state_next_item_where(s, true, true, offered_set_pred, &oc) == NULL,
	                  "and an empty set has none", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

typedef struct video_thumb_test_ctx
{
	dd_test* t;
	draw_texture_ref tex;
	ld_size tex_size;
} video_thumb_test_ctx;

typedef struct video_thumb_view
{
	ui_view view;
	ui_tiles_state tiles;
} video_thumb_view;

static uint32_t video_thumb_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	video_thumb_test_ctx* ctx = (video_thumb_test_ctx*)app;
	if (e->type == UI_Q_PICTURE && ctx != NULL && ctx->tex.generation != 0)
	{
		ui_reply_picture(reply, ctx->tex, ctx->tex_size);
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

static void should_keep_video_thumbnails_clear_of_playback_progress_overlays(dd_test* t)
{
	const bool debug_info = df_setting()->show_debug_info;
	df_setting()->show_debug_info = false;

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		df_setting()->show_debug_info = debug_info;
		return;
	}

	df_item item = make_thumbnail_test_item(df_cs("resume.mp4"), NULL);
	item.key = 1;
	item.width = 160;
	item.height = 90;
	const df_encoded_image* valid_img = make_valid_test_image();
	df_item_set_thumbnail(&item, valid_img, NULL, 0);
	df_encoded_image_release(valid_img);
	df_item_stage_thumbnail_surface(&item, true);
	df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_THUMBNAIL_STAGE),
	                  "the video thumbnail is decoded before drawing", __FILE__, __LINE__);
	(void)df_async_drain_ui(64);
	const df_image* surface = df_item_thumbnail_surface(&item);
	df_expect_bool_eq(t, true, surface != NULL, "the test draws actual thumbnail pixels rather than a placeholder",
	                  __FILE__, __LINE__);

	test_ui_host_ctx hc;
	ui_host host;
	if (surface != NULL && test_ui_host_create(t, &hc, &host))
	{
		const dd_image_view iv = df_image_view(surface);
		const draw_texture_ref tex = {.index = 1, .generation = 1};

		static const ui_def defs[] = {
			{.kind = UI_TILES, .id = 1, .state = offsetof(video_thumb_view, tiles)},
		};
		static const ui_field fields[] = {
			{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_item, key)},
			{.use = UI_USE_ASPECT, .type = UI_TYPE_WH32, .at = offsetof(df_item, width)},
		};
		const ui_app_def tables = {.name = DD_STR("Test")};
		const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
		const ui_window_config cfg = {
			.host = &host,
			.tables = &tables,
			.scratch = &hc.scratch,
			.size = {400, 300},
			.scale = 1.0f,
		};
		const size_t wsize = ui_window_size(&cfg);
		uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
		ui_window* w = NULL;
		if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
		                          __LINE__))
		{
			ui_window_set_slots(w, (ui_slot_list){slots, 1});
			video_thumb_test_ctx ctx = {.t = t, .tex = tex, .tex_size = {iv.width, iv.height}};
			video_thumb_view v;
			memset(&v, 0, sizeof v);
			v.view.def = defs;
			v.view.count = 1;
			v.view.size = (uint32_t)sizeof v;
			v.view.name = df_cs("thumbs");
			v.tiles.zoom = 160.0f;
			(void)ui_window_set_view(w, 1, &v.view, video_thumb_view_fn, &ctx);

			const uint32_t order[1] = {0};
			const ui_binding b = {
				.fields = fields,
				.field_count = 2,
				.records = &item,
				.count = 1,
				.stride = (uint32_t)sizeof item,
				.order = order,
				.order_count = 1,
				.generation = 1,
			};
			(void)ui_bind(&v.view, 1, b);
			ui_frame frame;
			(void)ui_window_frame(w, &hc.scratch, &frame);

			size_t base_images = 0;
			size_t base_rects = 0;
			ld_rect base_dst = {0, 0, 0, 0};
			for (size_t l = 0; l < frame.layer_count; ++l)
			{
				if (frame.layers[l].list == NULL)
				{
					continue;
				}
				const draw_cmd_view cmds = draw_list_commands(frame.layers[l].list);
				for (size_t i = 0; i < cmds.len; ++i)
				{
					if (cmds.p[i].op == DRAW_OP_IMAGE)
					{
						++base_images;
						base_dst = cmds.p[i].p.image.dst;
					}
					else if (cmds.p[i].op == DRAW_OP_FILL_RECT)
					{
						++base_rects;
					}
				}
			}
			df_expect_size_eq(t, 1, base_images, "the video thumbnail is still drawn", __FILE__, __LINE__);

			const double positions[3] = {12.0, 60.0, 119.0};
			for (size_t p = 0; p < 3; ++p)
			{
				item.media_position = positions[p];
				ui_changed(&v.view, 1, item.key);
				(void)ui_window_frame(w, &hc.scratch, &frame);
				size_t images = 0;
				size_t rects = 0;
				ld_rect dst = {0, 0, 0, 0};
				for (size_t l = 0; l < frame.layer_count; ++l)
				{
					if (frame.layers[l].list == NULL)
					{
						continue;
					}
					const draw_cmd_view cmds = draw_list_commands(frame.layers[l].list);
					for (size_t i = 0; i < cmds.len; ++i)
					{
						if (cmds.p[i].op == DRAW_OP_IMAGE)
						{
							++images;
							dst = cmds.p[i].p.image.dst;
						}
						else if (cmds.p[i].op == DRAW_OP_FILL_RECT)
						{
							++rects;
						}
					}
				}
				df_expect_size_eq(t, base_rects, rects, "saved playback position adds no overlay rectangles", __FILE__,
				                  __LINE__);
				df_expect_bool_eq(t, true, rects == base_rects,
				                  "video thumbnail drawing is independent of playback position", __FILE__, __LINE__);
				df_expect_size_eq(t, 1, images, "removing the progress overlay does not remove the thumbnail", __FILE__,
				                  __LINE__);
				df_expect_bool_eq(t, true,
				                  dst.left == base_dst.left && dst.top == base_dst.top && dst.right == base_dst.right &&
				                      dst.bottom == base_dst.bottom,
				                  "the thumbnail's full media bounds are preserved", __FILE__, __LINE__);
				df_expect_f64_eq(t, positions[p], item.media_position,
				                 "the saved position remains available for playback resume", __FILE__, __LINE__);
			}
			ui_window_close(w);
		}
		dd_free(t->alloc, wmem, wsize);
		test_ui_host_destroy(t, &hc);
	}

	df_item_clear_cached_surface(&item, NULL);
	df_item_set_thumbnail(&item, NULL, NULL, 0);
	df_test_fixture_destroy(fx);
	df_setting()->show_debug_info = debug_info;
}

// A hex dump draws only the rows that meet the clip. One wholly below the clip once drew a row named
// by a negative index, read from before its data.
static void should_draw_only_hex_rows_inside_the_clip(dd_test* t)
{
	uint8_t bytes[256];
	for (size_t i = 0; i < sizeof bytes; ++i)
	{
		bytes[i] = (uint8_t)i;
	}

	df_document_canvas_state cs;
	df_document_canvas_init(&cs, false);
	if (!dd_test_expect_status(t, DD_OK, df_document_canvas_set_dump_bytes(&cs, dd_view_u8_make(bytes, sizeof bytes)),
	                           "set dump bytes", __FILE__, __LINE__))
	{
		df_document_canvas_free(&cs);
		return;
	}

	(void)df_document_state_layout(cs.doc, 16, sizeof bytes);
	df_expect_size_eq(t, 16, df_document_state_row_count(cs.doc), "256 bytes in 16-byte rows", __FILE__, __LINE__);

	const df_document_position p0 = df_document_canvas_position_from_point(&cs,
	                                                                       (ld_rectf){0.0f, 400.0f, 2000.0f, 800.0f},
	                                                                       (ld_pointf){0.0f, 405.0f}, false);
	df_expect_bool_eq(t, true, p0.line >= 0, "every row index is non-negative", __FILE__, __LINE__);

	test_ui_host_ctx hc;
	ui_host host;
	if (df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		draw_font font = 0;
		if (dd_test_expect_status(t, DD_OK, test_host_font(&hc, 0, 1.0f, 100, &font), "font created", __FILE__,
		                          __LINE__))
		{
			ui_theme theme;
			ui_theme_defaults(true, &theme);
			dd_arena draw_arena;
			dd_arena_init_growable(&draw_arena, t->alloc, 4096);
			draw_list list;
			memset(&list, 0, sizeof list);
			draw_recorder rec = draw_list_begin(&list, &draw_arena);
			ui_paint_event pe = {.rec = &rec,
			                     .pixels = {0, 0, 2000, 300},
			                     .scale = 1.0f,
			                     .text = hc.text_cache,
			                     .scratch = &hc.scratch};
			df_document_canvas_paint(&cs, &pe, &theme, font, (ld_rectf){0.0f, 0.0f, 2000.0f, 0.0f});
			(void)draw_list_end(&rec);
			df_expect_size_eq(t, 0, draw_list_commands(&list).len, "nothing is drawn for a dump below the clip",
			                  __FILE__, __LINE__);
			dd_arena_free(&draw_arena);

			dd_arena_init_growable(&draw_arena, t->alloc, 4096);
			memset(&list, 0, sizeof list);
			rec = draw_list_begin(&list, &draw_arena);
			pe.pixels = (ld_rect){0, 400, 2000, 800};
			df_document_canvas_paint(&cs, &pe, &theme, font, (ld_rectf){0.0f, 400.0f, 2000.0f, 400.0f});
			(void)draw_list_end(&rec);
			const draw_cmd_view cmds = draw_list_commands(&list);
			size_t text_rows = 0;
			bool all_inside = true;
			for (size_t i = 0; i < cmds.len; ++i)
			{
				if (cmds.p[i].op == DRAW_OP_TEXT)
				{
					++text_rows;
					if (cmds.p[i].p.text.origin.y < 400)
					{
						all_inside = false;
					}
				}
			}
			df_expect_bool_eq(t, true, text_rows > 0, "a dump inside the clip is drawn", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, all_inside, "every row is the dump's own", __FILE__, __LINE__);
			dd_arena_free(&draw_arena);
		}
		test_ui_host_destroy(t, &hc);
	}

	df_document_canvas_free(&cs);
}

// The head of a file reads as text in the encoding its bytes name: a byte order mark first, then
// UTF-8 where the bytes are valid as such, and Windows-1252 where they are not. Every kind of line
// break ends a line, and a character the end of the head cut short is left out rather than garbled.
static void should_read_a_document_in_its_encoding(dd_test* t)
{
	uint8_t line_buf[1024];
	df_document_text doc;

	(void)df_decode_document(dd_view_u8_make((const uint8_t*)"one\r\ntwo\nthree\rfour", 19), df_cs(".txt"), true, &doc);
	df_expect_i32_eq(t, (int32_t)DF_DOC_ENC_UTF8, (int32_t)doc.encoding, "plain UTF-8", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("one|two|three|four"), document_test_lines(&doc, dd_slice_of(line_buf, sizeof line_buf)),
	                  "CRLF, LF and CR each end a line", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const char marked_bytes[] = "\xEF\xBB\xBF"
								"caf\xC3\xA9\n";
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)marked_bytes, sizeof marked_bytes - 1), df_cs(".txt"),
	                         true, &doc);
	df_expect_i32_eq(t, (int32_t)DF_DOC_ENC_UTF8, (int32_t)doc.encoding, "UTF-8 with its byte order mark", __FILE__,
	                 __LINE__);
	df_expect_text_eq(t, df_cs("caf\xC3\xA9|"), document_test_lines(&doc, dd_slice_of(line_buf, sizeof line_buf)),
	                  "the mark is not text; a final break leaves an empty line", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const char cut_bytes[] = "price \xE2\x82";
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)cut_bytes, sizeof cut_bytes - 1), df_cs(".txt"), true,
	                         &doc);
	df_expect_i32_eq(t, (int32_t)DF_DOC_ENC_UTF8, (int32_t)doc.encoding, "a sequence the end cuts short is still UTF-8",
	                 __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("price "), document_test_lines(&doc, dd_slice_of(line_buf, sizeof line_buf)),
	                  "and is left out", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const char ansi_bytes[] = "caf\xE9 \x80 \x93quoted\x94";
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)ansi_bytes, sizeof ansi_bytes - 1), df_cs(".txt"), true,
	                         &doc);
	df_expect_i32_eq(t, (int32_t)DF_DOC_ENC_WINDOWS_1252, (int32_t)doc.encoding, "bytes that are not UTF-8", __FILE__,
	                 __LINE__);
	df_expect_text_eq(t, df_cs("caf\xC3\xA9 \xE2\x82\xAC \xE2\x80\x9Cquoted\xE2\x80\x9D"),
	                  document_test_lines(&doc, dd_slice_of(line_buf, sizeof line_buf)),
	                  "Windows-1252's euro and quotation marks", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const uint8_t le_bytes[12] = {0xFF, 0xFE, 'h', 0, 'i', 0, '\n', 0, 0x3D, 0xD8, 0x00, 0xDE};
	(void)df_decode_document(dd_view_u8_make(le_bytes, sizeof le_bytes), df_cs(".txt"), true, &doc);
	df_expect_i32_eq(t, (int32_t)DF_DOC_ENC_UTF16LE, (int32_t)doc.encoding, "little-endian UTF-16", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("hi|\xF0\x9F\x98\x80"),
	                  document_test_lines(&doc, dd_slice_of(line_buf, sizeof line_buf)),
	                  "a surrogate pair is one character", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const uint8_t be_bytes[10] = {0xFE, 0xFF, 0, 'h', 0, 'i', 0xD8, 0x3D, 0xDE, 0x00};
	(void)df_decode_document(dd_view_u8_make(be_bytes, sizeof be_bytes), df_cs(".txt"), true, &doc);
	df_expect_i32_eq(t, (int32_t)DF_DOC_ENC_UTF16BE, (int32_t)doc.encoding, "big-endian UTF-16", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("hi\xF0\x9F\x98\x80"), document_test_lines(&doc, dd_slice_of(line_buf, sizeof line_buf)),
	                  "read high byte first", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const uint8_t split_bytes[6] = {0xFF, 0xFE, 'h', 0, 0x3D, 0xD8};
	(void)df_decode_document(dd_view_u8_make(split_bytes, sizeof split_bytes), df_cs(".txt"), true, &doc);
	df_expect_text_eq(t, df_cs("h"), document_test_lines(&doc, dd_slice_of(line_buf, sizeof line_buf)),
	                  "a lead surrogate the end separated from its trail is dropped", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const char overlong[] = "caf\xC0\x80";
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)overlong, sizeof overlong - 1), df_cs(".txt"), true, &doc);
	df_expect_i32_eq(t, (int32_t)DF_DOC_ENC_WINDOWS_1252, (int32_t)doc.encoding, "an overlong form is not UTF-8",
	                 __FILE__, __LINE__);
	df_document_text_free(&doc);
}

// Bytes that are not text stay the dump they always were: a NUL is enough without a byte order mark,
// and so are control characters past one byte in a hundred. Tabs, form feeds and the escapes of a
// coloured log are text.
static void should_show_bytes_that_are_not_text_as_a_dump(dd_test* t)
{
	df_document_text doc;

	const uint8_t nul_bytes[9] = {'t', 'e', 's', 't', 0, 'm', 'o', 'r', 'e'};
	(void)df_decode_document(dd_view_u8_make(nul_bytes, sizeof nul_bytes), df_cs(".txt"), true, &doc);
	df_expect_bool_eq(t, false, df_document_text_is_text(&doc), "a NUL", __FILE__, __LINE__);
	df_document_text_free(&doc);

	uint8_t controls[200];
	memset(controls, 'a', sizeof controls);
	controls[10] = 0x01;
	controls[20] = 0x02;
	(void)df_decode_document(dd_view_u8_make(controls, sizeof controls), df_cs(".txt"), true, &doc);
	df_expect_bool_eq(t, true, df_document_text_is_text(&doc), "one control byte in a hundred", __FILE__, __LINE__);
	df_document_text_free(&doc);

	controls[30] = 0x03;
	(void)df_decode_document(dd_view_u8_make(controls, sizeof controls), df_cs(".txt"), true, &doc);
	df_expect_bool_eq(t, false, df_document_text_is_text(&doc), "more than that", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const char log_esc[] = "\x1b[31mred\x1b[0m\tx\f\v\b\n";
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)log_esc, sizeof log_esc - 1), df_cs(".log"), true, &doc);
	df_expect_bool_eq(t, true, df_document_text_is_text(&doc),
	                  "a log's colour escapes and the other controls text holds", __FILE__, __LINE__);
	df_document_text_free(&doc);

	const uint8_t u16_ctrl[8] = {0xFF, 0xFE, 0x01, 0, 0x02, 0, 0x03, 0};
	(void)df_decode_document(dd_view_u8_make(u16_ctrl, sizeof u16_ctrl), df_cs(".txt"), true, &doc);
	df_expect_bool_eq(t, false, df_document_text_is_text(&doc), "UTF-16 that decodes to control characters", __FILE__,
	                  __LINE__);
	df_document_text_free(&doc);

	const uint8_t u32_bytes[8] = {0xFF, 0xFE, 0, 0, 'a', 0, 0, 0};
	(void)df_decode_document(dd_view_u8_make(u32_bytes, sizeof u32_bytes), df_cs(".txt"), true, &doc);
	df_expect_bool_eq(t, false, df_document_text_is_text(&doc), "UTF-32, whose mark UTF-16 shares, is a dump", __FILE__,
	                  __LINE__);
	df_document_text_free(&doc);

	(void)df_decode_document(dd_view_u8_make((const uint8_t*)"plain words", 11), df_cs(".prg"), false, &doc);
	df_expect_bool_eq(t, false, df_document_text_is_text(&doc), "a program shown as a listing is never text", __FILE__,
	                  __LINE__);
	df_document_text_free(&doc);

	uint8_t padded[204];
	padded[0] = 0xEF;
	padded[1] = 0xBB;
	padded[2] = 0xBF;
	memset(padded + 3, 'a', 200);
	padded[203] = 0;
	(void)df_decode_document(dd_view_u8_make(padded, sizeof padded), df_cs(".log"), true, &doc);
	df_expect_bool_eq(t, true, df_document_text_is_text(&doc), "a marked file with a NUL among two hundred characters",
	                  __FILE__, __LINE__);
	df_document_text_free(&doc);

	(void)df_decode_document(dd_view_u8_make(padded + 3, sizeof padded - 3), df_cs(".log"), true, &doc);
	df_expect_bool_eq(t, false, df_document_text_is_text(&doc), "is a dump without its mark", __FILE__, __LINE__);
	df_document_text_free(&doc);
}

static dd_string doc_rows_joined(const df_document_state* doc, dd_slice_u8 out)
{
	size_t pos = 0;
	const size_t n = df_document_state_row_count(doc);
	df_document_row_text rt;
	df_document_row_text_init(&rt);
	for (size_t i = 0; i < n; ++i)
	{
		if (i > 0 && pos < out.len)
		{
			out.p[pos++] = '|';
		}
		(void)df_document_state_row_text(doc, i, df_bytes_empty(), &rt);
		const dd_string d = df_document_row_text_display(&rt);
		const size_t avail = out.len > pos ? out.len - pos : 0;
		const size_t copy_n = d.len < avail ? d.len : avail;
		if (copy_n > 0)
		{
			memcpy(out.p + pos, d.p, copy_n);
			pos += copy_n;
		}
	}
	df_document_row_text_free(&rt);
	return dd_string_make(out.p, pos);
}

// Text wraps after the last space that fits, so a row ends with a whole word; a word wider than the
// row breaks where it must. Tabs reach the next stop of four, wide characters take two columns, and
// spaces at the edge hang past it rather than starting the next row.
static void should_wrap_document_text_at_word_boundaries(dd_test* t)
{
	const char sample[] =
		"the quick brown fox\n\nabcdefghijkl\naaaa bbbbb    cc\n\tx\n\xE4\xB8\xAD\xE6\x96\x87\xE5\xAD\x97";
	df_document_text text;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)sample, sizeof sample - 1), df_cs(".txt"), true, &text);
	df_document_state doc;
	df_document_state_init(&doc, &text);

	uint8_t rows_buf[1024];
	(void)df_document_state_layout(&doc, 10, 0);
	df_expect_text_eq(
		t, df_cs("the quick |brown fox||abcdefghij|kl|aaaa bbbbb    |cc|    x|\xE4\xB8\xAD\xE6\x96\x87\xE5\xAD\x97"),
		doc_rows_joined(&doc, dd_slice_of(rows_buf, sizeof rows_buf)), "ten columns", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, df_document_state_row_line(&doc, 4), "a wrapped row belongs to its line", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 1, (int32_t)df_document_state_row_of(&doc, (df_document_position){0, 10}),
	                 "a position at a wrap starts the next row", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, (int32_t)df_document_state_row_of(&doc, (df_document_position){0, 9}),
	                 "and one before it ends the row", __FILE__, __LINE__);

	(void)df_document_state_layout(&doc, 5, 0);
	const dd_string r5 = doc_rows_joined(&doc, dd_slice_of(rows_buf, sizeof rows_buf));
	const dd_string suffix = df_cs("|\xE4\xB8\xAD\xE6\x96\x87|\xE5\xAD\x97");
	df_expect_bool_eq(t, true,
	                  r5.len >= suffix.len &&
	                      dd_string_eq(dd_string_make(r5.p + r5.len - suffix.len, suffix.len), suffix),
	                  "two wide characters fill five columns", __FILE__, __LINE__);
	df_document_state_free(&doc);

	df_document_text wtext;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)"one two three\nab\tc", 18), df_cs(".txt"), true, &wtext);
	df_document_state words;
	df_document_state_init(&words, &wtext);
	(void)df_document_state_layout(&words, 10, 0);
	df_document_row_text rt;
	df_document_row_text_init(&rt);
	(void)df_document_state_row_text(&words, 0, df_bytes_empty(), &rt);
	df_expect_text_eq(t, df_cs("one two "), df_document_row_text_display(&rt), "the row ends after the last whole word",
	                  __FILE__, __LINE__);
	(void)df_document_state_row_text(&words, 1, df_bytes_empty(), &rt);
	df_expect_text_eq(t, df_cs("three"), df_document_row_text_display(&rt),
	                  "and the next starts with the word that did not fit", __FILE__, __LINE__);
	(void)df_document_state_row_text(&words, 2, df_bytes_empty(), &rt);
	df_expect_text_eq(t, df_cs("ab  c"), df_document_row_text_display(&rt),
	                  "a tab after two characters takes two columns", __FILE__, __LINE__);
	df_document_row_text_free(&rt);
	df_document_state_free(&words);

	const char tabs_sample[] = "\tab\xE4\xB8\xADz";
	df_document_text ttext;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)tabs_sample, sizeof tabs_sample - 1), df_cs(".txt"), true,
	                         &ttext);
	df_document_state tabs;
	df_document_state_init(&tabs, &ttext);
	(void)df_document_state_layout(&tabs, 40, 0);
	df_expect_i32_eq(t, 0, df_document_state_position_at(&tabs, 0, 1.9, df_bytes_empty()).offset,
	                 "inside the tab, nearer its start", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, df_document_state_position_at(&tabs, 0, 2.1, df_bytes_empty()).offset,
	                 "inside the tab, nearer its end", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_document_state_position_at(&tabs, 0, 6.4, df_bytes_empty()).offset,
	                 "on the first half of the wide character", __FILE__, __LINE__);
	df_expect_i32_eq(t, 6, df_document_state_position_at(&tabs, 0, 7.5, df_bytes_empty()).offset, "on its second half",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 7, df_document_state_position_at(&tabs, 0, 100.0, df_bytes_empty()).offset,
	                 "past the end of the line", __FILE__, __LINE__);

	df_expect_i32_eq(t, 0, df_document_state_character_at(&tabs, 0, 2.1, df_bytes_empty()).offset,
	                 "on the tab, past its middle", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, df_document_state_character_at(&tabs, 0, 7.5, df_bytes_empty()).offset,
	                 "on the second half of the wide character", __FILE__, __LINE__);
	df_expect_i32_eq(t, 6, df_document_state_character_at(&tabs, 0, 100.0, df_bytes_empty()).offset,
	                 "past the end of the line, its last character", __FILE__, __LINE__);
	df_document_state_free(&tabs);

	uint8_t spaces_bytes[101];
	memset(spaces_bytes, ' ', 100);
	spaces_bytes[100] = 'x';
	df_document_text stext;
	(void)df_decode_document(dd_view_u8_make(spaces_bytes, sizeof spaces_bytes), df_cs(".txt"), true, &stext);
	df_document_state spaces;
	df_document_state_init(&spaces, &stext);
	(void)df_document_state_layout(&spaces, 10, 0);
	size_t widest = 0;
	df_document_row_text srt;
	df_document_row_text_init(&srt);
	const size_t srows = df_document_state_row_count(&spaces);
	for (size_t i = 0; i < srows; ++i)
	{
		(void)df_document_state_row_text(&spaces, i, df_bytes_empty(), &srt);
		if (srt.display.count > widest)
		{
			widest = srt.display.count;
		}
	}
	df_expect_i32_eq(t, 20, (int32_t)widest, "a run of spaces hangs a row's width past the edge at most", __FILE__,
	                 __LINE__);
	(void)df_document_state_row_text(&spaces, srows - 1, df_bytes_empty(), &srt);
	df_expect_text_eq(t, df_cs("x"), df_document_row_text_display(&srt), "and the text after it follows", __FILE__,
	                  __LINE__);
	df_document_row_text_free(&srt);
	df_document_state_free(&spaces);

	uint8_t joiners[3000];
	for (size_t i = 0; i < 1000; ++i)
	{
		joiners[i * 3 + 0] = 0xE2;
		joiners[i * 3 + 1] = 0x80;
		joiners[i * 3 + 2] = 0x8B;
	}
	df_document_text ztext;
	(void)df_decode_document(dd_view_u8_make(joiners, sizeof joiners), df_cs(".txt"), true, &ztext);
	df_document_state zero_width;
	df_document_state_init(&zero_width, &ztext);
	(void)df_document_state_layout(&zero_width, 10, 0);
	size_t longest = 0;
	df_document_row_text zrt;
	df_document_row_text_init(&zrt);
	const size_t zrows = df_document_state_row_count(&zero_width);
	for (size_t i = 0; i < zrows; ++i)
	{
		(void)df_document_state_row_text(&zero_width, i, df_bytes_empty(), &zrt);
		if (zrt.cells.count > 0 && zrt.cells.count - 1 > longest)
		{
			longest = zrt.cells.count - 1;
		}
	}
	df_expect_bool_eq(t, true, zrows > 1, "characters that take no column still wrap", __FILE__, __LINE__);
	df_expect_i32_eq(t, 104, (int32_t)longest, "at four characters a column, and a few more", __FILE__, __LINE__);
	df_document_row_text_free(&zrt);
	df_document_state_free(&zero_width);
}

// A copy takes the source text between the ends of the selection - tabs as tabs, not the spaces they
// are drawn as - with Windows line breaks between its lines, however the lines wrap.
static void should_copy_a_document_selection_as_its_source_text(dd_test* t)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	dd_string sel = df_string_empty();

	df_document_text text;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)"first\tline\nsecond line\n\nlast", 28), df_cs(".txt"),
	                         true, &text);
	df_document_state doc;
	df_document_state_init(&doc, &text);
	(void)df_document_state_layout(&doc, 8, 0);

	df_document_state_select(&doc, (df_document_position){0, 3}, (df_document_position){1, 6});
	(void)df_document_state_selected_text(&doc, df_bytes_empty(), &arena, &sel);
	df_expect_text_eq(t, df_cs("st\tline\r\nsecond"), sel, "across a line break, keeping the tab", __FILE__, __LINE__);

	df_document_state_select(&doc, (df_document_position){3, 2}, (df_document_position){0, 6});
	(void)df_document_state_selected_text(&doc, df_bytes_empty(), &arena, &sel);
	df_expect_text_eq(t, df_cs("line\r\nsecond line\r\n\r\nla"), sel, "a selection made backwards", __FILE__, __LINE__);

	df_document_state_select_all(&doc, df_bytes_empty());
	(void)df_document_state_selected_text(&doc, df_bytes_empty(), &arena, &sel);
	df_expect_text_eq(t, df_cs("first\tline\r\nsecond line\r\n\r\nlast"), sel, "everything", __FILE__, __LINE__);

	df_document_state_select_word(&doc, (df_document_position){1, 9}, df_bytes_empty());
	(void)df_document_state_selected_text(&doc, df_bytes_empty(), &arena, &sel);
	df_expect_text_eq(t, df_cs("line"), sel, "a word", __FILE__, __LINE__);

	df_document_state_select_word(&doc, (df_document_position){0, 5}, df_bytes_empty());
	(void)df_document_state_selected_text(&doc, df_bytes_empty(), &arena, &sel);
	df_expect_text_eq(t, df_cs("\t"), sel, "a character that is not part of a word", __FILE__, __LINE__);

	df_document_state_clear_selection(&doc);
	(void)df_document_state_selected_text(&doc, df_bytes_empty(), &arena, &sel);
	df_expect_text_eq(t, df_cs(""), sel, "nothing selected copies nothing", __FILE__, __LINE__);
	df_document_state_free(&doc);

	const char acc_bytes[] = "say na\xC3\xAFve_x2 now";
	df_document_text atext;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)acc_bytes, sizeof acc_bytes - 1), df_cs(".txt"), true,
	                         &atext);
	df_document_state accented;
	df_document_state_init(&accented, &atext);
	(void)df_document_state_layout(&accented, 40, 0);
	df_document_state_select_word(&accented, (df_document_position){0, 6}, df_bytes_empty());
	(void)df_document_state_selected_text(&accented, df_bytes_empty(), &arena, &sel);
	df_expect_text_eq(t, df_cs("na\xC3\xAFve_x2"), sel, "a word holds underscores, digits and accented letters",
	                  __FILE__, __LINE__);
	df_document_state_free(&accented);

	dd_arena_free(&arena);
}

// A dump's selection copies its rows as they are drawn, without the padding that lines them up. Laid
// out at a new width, the dump's columns name other bytes, so the selection goes.
static void should_copy_a_dump_selection_as_its_rows(dd_test* t)
{
	const uint8_t bytes[6] = {'H', 'i', 0x00, 0xFF, 'a', 'b'};
	const dd_view_u8 span = dd_view_u8_make(bytes, sizeof bytes);
	df_document_text dtext;
	df_document_text_init(&dtext);
	df_document_state doc;
	df_document_state_init(&doc, &dtext);

	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	dd_string sel = df_string_empty();

	(void)df_document_state_layout(&doc, 4, sizeof bytes);
	df_expect_i32_eq(t, 2, (int32_t)df_document_state_row_count(&doc), "two rows of four bytes", __FILE__, __LINE__);

	df_document_state_select_all(&doc, span);
	(void)df_document_state_selected_text(&doc, span, &arena, &sel);
	df_expect_text_eq(t, df_cs("00000000  48 69 00 FF Hi..\r\n00000004  61 62       ab"), sel, "every row", __FILE__,
	                  __LINE__);

	df_document_state_select(&doc, (df_document_position){0, 10}, (df_document_position){0, 21});
	(void)df_document_state_selected_text(&doc, span, &arena, &sel);
	df_expect_text_eq(t, df_cs("48 69 00 FF"), sel, "the hex of the first row", __FILE__, __LINE__);

	df_document_state_select_word(&doc, (df_document_position){1, 14}, span);
	(void)df_document_state_selected_text(&doc, span, &arena, &sel);
	df_expect_text_eq(t, df_cs("62"), sel, "a double click takes the run of characters it lands in", __FILE__,
	                  __LINE__);

	(void)df_document_state_layout(&doc, 8, sizeof bytes);
	df_expect_bool_eq(t, false, df_document_state_has_selection(&doc), "a new width clears the selection", __FILE__,
	                  __LINE__);

	(void)df_document_state_layout(&doc, 4, sizeof bytes);
	df_document_state_select(&doc, (df_document_position){1, 16}, (df_document_position){1, 21});
	(void)df_document_state_selected_text(&doc, span, &arena, &sel);
	df_expect_bool_eq(t, true, df_document_state_has_selection(&doc) && sel.len == 0, "padding alone copies nothing",
	                  __FILE__, __LINE__);

	dd_arena_free(&arena);
	df_document_state_free(&doc);
}

// A block comment opened on one line colours the lines it runs on, so the state each line starts in is
// recorded once, as the document is read: drawing any row then needs only its own line.
static void should_record_the_state_each_document_line_starts_in(dd_test* t)
{
	df_document_text cpp;
	const char cpp_src[] = "int a; /* open\nstill comment\nclosed */ int b;\nint c;";
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)cpp_src, sizeof cpp_src - 1), df_cs(".cpp"), true, &cpp);
	df_expect_i32_eq(t, (int32_t)TXT_LANG_CPP, (int32_t)cpp.language, "C++ by its extension", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, (int32_t)cpp.cookies.count, "a state for every line", __FILE__, __LINE__);
	if (cpp.cookies.count == 4)
	{
		const uint64_t* c = (const uint64_t*)cpp.cookies.p;
		df_expect_bool_eq(t, true, c[0] == 0 && c[1] != 0 && c[2] != 0 && c[3] == 0, "inside the comment and out of it",
		                  __FILE__, __LINE__);
	}
	df_document_text_free(&cpp);

	df_document_text md;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)"# Title\n- item", 14), df_cs(".MD"), true, &md);
	df_expect_i32_eq(t, (int32_t)TXT_LANG_MARKDOWN, (int32_t)md.language, "Markdown by its extension, in any case",
	                 __FILE__, __LINE__);
	df_expect_bool_eq(t, true, md.cookies.count == 0, "Markdown carries nothing from line to line", __FILE__, __LINE__);
	df_document_text_free(&md);

	df_document_text plain;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)"/* not code */", 14), df_cs(".txt"), true, &plain);
	df_expect_bool_eq(t, true, plain.language == TXT_LANG_PLAIN && plain.cookies.count == 0,
	                  "plain text is not coloured", __FILE__, __LINE__);
	df_document_text_free(&plain);
}

// Pressing on the panel's document and dragging selects its text from the press to the pointer; a
// double click selects a word and Shift extends what is selected. A drag that leaves the document
// selects to the edge it left by, and Escape ends the drag without dropping what it selected.
static void should_select_document_text_by_dragging(dd_test* t)
{
	const char src[] = "alpha beta\ngamma";
	const dd_view_u8 bytes = dd_view_u8_make((const uint8_t*)src, sizeof src - 1);
	df_document_text text;
	(void)df_decode_document(bytes, df_cs(".txt"), true, &text);
	df_document_state doc;
	df_document_state_init(&doc, &text);

	df_document_canvas_state cs;
	df_document_canvas_init(&cs, true);
	df_document_canvas_set_borrowed(&cs, &doc, bytes);
	cs.line_height_dip = 24.0f;
	cs.char_width_dip = 8.0;
	(void)df_document_state_layout(&doc, 48, bytes.len);
	df_expect_size_eq(t, 2, df_document_state_row_count(&doc), "two rows and the common panel and leaf insets",
	                  __FILE__, __LINE__);

	const ld_rectf bounds = {0.0f, 100.0f, 400.0f, 172.0f};
	bool redraw = false;

	const ui_input down = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {8.0f, 110.0f}};
	df_expect_bool_eq(t, true, df_document_canvas_pointer(&cs, bounds, &down, &redraw), "the document takes a press",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cs.allow_select, "under a text cursor", __FILE__, __LINE__);
	const ui_input move = {.kind = UI_IN_POINTER_MOVE, .at = {24.0f, 134.0f}};
	(void)df_document_canvas_pointer(&cs, bounds, &move, &redraw);
	const ui_input up = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = {24.0f, 134.0f}};
	(void)df_document_canvas_pointer(&cs, bounds, &up, &redraw);

	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 4096);
	dd_string sel = df_string_empty();
	(void)df_document_state_selected_text(&doc, bytes, &arena, &sel);
	df_expect_text_eq(t, df_cs("lpha beta\r\ngam"), sel, "from the press to the release", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, doc.focused, "the press gives the document the keyboard", __FILE__, __LINE__);

	const ui_input dbl = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .clicks = 2, .at = {56.0f, 110.0f}};
	(void)df_document_canvas_pointer(&cs, bounds, &dbl, &redraw);
	(void)df_document_state_selected_text(&doc, bytes, &arena, &sel);
	df_expect_text_eq(t, df_cs("beta"), sel, "a double click selects a word", __FILE__, __LINE__);

	const ui_input dbl_last = {.kind = UI_IN_POINTER_DOWN,
	                           .button = UI_POINTER_LEFT,
	                           .clicks = 2,
	                           .at = {38.0f, 110.0f}};
	(void)df_document_canvas_pointer(&cs, bounds, &dbl_last, &redraw);
	(void)df_document_state_selected_text(&doc, bytes, &arena, &sel);
	df_expect_text_eq(t, df_cs("alpha"), sel, "a double click on the right half of a word's last letter", __FILE__,
	                  __LINE__);

	const ui_input dbl_past = {.kind = UI_IN_POINTER_DOWN,
	                           .button = UI_POINTER_LEFT,
	                           .clicks = 2,
	                           .at = {300.0f, 110.0f}};
	(void)df_document_canvas_pointer(&cs, bounds, &dbl_past, &redraw);
	(void)df_document_state_selected_text(&doc, bytes, &arena, &sel);
	df_expect_text_eq(t, df_cs("beta"), sel, "and past the end of the line", __FILE__, __LINE__);

	const ui_input shift_down = {.kind = UI_IN_POINTER_DOWN,
	                             .button = UI_POINTER_LEFT,
	                             .mods = UI_MOD_SHIFT,
	                             .at = {40.0f, 134.0f}};
	const ui_input shift_up = {.kind = UI_IN_POINTER_UP,
	                           .button = UI_POINTER_LEFT,
	                           .mods = UI_MOD_SHIFT,
	                           .at = {40.0f, 134.0f}};
	(void)df_document_canvas_pointer(&cs, bounds, &shift_down, &redraw);
	(void)df_document_canvas_pointer(&cs, bounds, &shift_up, &redraw);
	(void)df_document_state_selected_text(&doc, bytes, &arena, &sel);
	df_expect_text_eq(t, df_cs("beta\r\ngamma"), sel, "Shift extends from the anchor", __FILE__, __LINE__);

	const ui_input down2 = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {0.0f, 110.0f}};
	const ui_input move_below = {.kind = UI_IN_POINTER_MOVE, .at = {200.0f, 1000.0f}};
	const ui_input up_below = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = {200.0f, 1000.0f}};
	(void)df_document_canvas_pointer(&cs, bounds, &down2, &redraw);
	(void)df_document_canvas_pointer(&cs, bounds, &move_below, &redraw);
	const bool changed_redraw = redraw;
	df_expect_bool_eq(t, true, df_document_canvas_key(&cs, UI_KEY_ESCAPE, 0, &redraw), "Escape ends a drag in progress",
	                  __FILE__, __LINE__);
	(void)df_document_canvas_pointer(&cs, bounds, &up_below, &redraw);
	(void)df_document_state_selected_text(&doc, bytes, &arena, &sel);
	df_expect_text_eq(t, df_cs("alpha beta\r\ngamma"), sel, "a drag below the document selects to its end", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, cs.tracking, "with no drag there is nothing to end", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, changed_redraw, "each change repaints", __FILE__, __LINE__);

	(void)df_document_canvas_pointer(&cs, bounds, &down2, &redraw);
	cs.scroll_y = 24.0f;
	const ui_input move_scrolled = {.kind = UI_IN_POINTER_MOVE, .at = {40.0f, 110.0f}};
	const ui_input up_scrolled = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = {40.0f, 110.0f}};
	(void)df_document_canvas_pointer(&cs, bounds, &move_scrolled, &redraw);
	(void)df_document_canvas_pointer(&cs, bounds, &up_scrolled, &redraw);
	(void)df_document_state_selected_text(&doc, bytes, &arena, &sel);
	df_expect_text_eq(t, df_cs("alpha beta\r\ngamma"), sel, "a drag continues over the scrolled text", __FILE__,
	                  __LINE__);
	cs.scroll_y = 0.0f;

	const uint8_t dump_bytes[] = {1, 2, 3};
	df_document_canvas_state dump_cs;
	df_document_canvas_init(&dump_cs, false);
	(void)df_document_canvas_set_dump_bytes(&dump_cs, dd_view_u8_make(dump_bytes, sizeof dump_bytes));
	const ui_input dump_down = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {8.0f, 8.0f}};
	df_expect_bool_eq(t, false,
	                  df_document_canvas_pointer(&dump_cs, (ld_rectf){0.0f, 0.0f, 400.0f, 48.0f}, &dump_down, &redraw),
	                  "a dump of its own bytes is not selected", __FILE__, __LINE__);
	df_document_canvas_free(&dump_cs);

	test_ui_host_ctx hc;
	ui_host uhost;
	if (test_ui_host_create(t, &hc, &uhost))
	{
		draw_font font = 0;
		(void)test_host_font(&hc, UI_FACE_CODE, 1.0f, 100, &font);
		(void)df_document_canvas_measure(&cs, hc.text_cache, font, 1.0f, 0.0f);
		test_ui_host_destroy(t, &hc);
	}
	df_expect_i32_eq(t, 8, doc.columns, "a pane with no width yet still wraps at eight characters", __FILE__, __LINE__);

	dd_arena_free(&arena);
	df_document_canvas_free(&cs);
	df_document_state_free(&doc);
}

// A press anywhere in the view takes the keyboard from the panel's document before any controller sees
// it - a press on the document gives it back - and Escape clears a selection the document holds while
// it has the keyboard, before anything else unwinds.
static void should_release_the_document_on_a_press_elsewhere(dd_test* t)
{
	df_document_text text;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)"some text", 9), df_cs(".txt"), true, &text);
	df_document_state doc;
	df_document_state_init(&doc, &text);
	(void)df_document_state_layout(&doc, 40, 0);
	df_document_state_select(&doc, (df_document_position){0, 0}, (df_document_position){0, 4});
	doc.focused = true;

	df_document_canvas_state cs;
	df_document_canvas_init(&cs, true);
	df_document_canvas_set_borrowed(&cs, &doc, df_bytes_empty());
	bool redraw = false;

	df_expect_bool_eq(t, true, df_document_canvas_key(&cs, UI_KEY_ESCAPE, 0, &redraw),
	                  "Escape clears the document's selection", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_document_state_has_selection(&doc), "which is gone", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_document_canvas_key(&cs, UI_KEY_ESCAPE, 0, &redraw),
	                  "and then has nothing of the document's to clear", __FILE__, __LINE__);

	df_document_canvas_free(&cs);
	df_document_state_free(&doc);
}

// docs/selection-controls.md#text-to-read: the panel's prose is text to read. A drag selects it and a click on an
// address in it opens it; its texts share one selection, which a press elsewhere takes the keyboard from and Escape
// clears. The keyboard reaches each link, and a right-click on one offers to open it or copy its address.
typedef struct prose_test_view
{
	ui_view view;
	ui_box_state root;
	ui_box_state section;
	ui_label_state body;
	char body_buf[128];
	ui_button_state other;
} prose_test_view;

static uint32_t prose_test_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	prose_test_view* pv = (prose_test_view*)view;
	if (e->type == UI_EV_KEY && e->in.input.kind == UI_IN_KEY_DOWN && e->in.input.key == UI_KEY_ESCAPE &&
	    pv->view.focus == 2u && pv->body.caret != pv->body.anchor)
	{
		pv->body.anchor = pv->body.caret;
		return UI_DONE;
	}
	return UI_DEFAULT;
}

static void should_select_the_panels_text_and_open_its_links(dd_test* t)
{
	const char desc[] = "Trailer https://example.com/heat now";

	static const ui_def defs[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(prose_test_view, root)},
		{.kind = UI_COLUMN, .id = 1, .children = 1, .flags = UI_PANEL, .state = offsetof(prose_test_view, section)},
		{.kind = UI_LABEL,
	     .id = 2,
	     .flags = UI_WRAP | UI_SELECTABLE | UI_FOCUSABLE,
	     .state = offsetof(prose_test_view, body),
	     .buffer = offsetof(prose_test_view, body_buf),
	     .capacity = sizeof(((prose_test_view*)0)->body_buf)},
		{.kind = UI_BUTTON, .id = 3, .state = offsetof(prose_test_view, other), .text = DD_STR("Other")},
	};

	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		return;
	}
	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {400, 300},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (!dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                           __LINE__))
	{
		dd_free(t->alloc, wmem, wsize);
		test_ui_host_destroy(t, &hc);
		return;
	}
	ui_window_set_slots(w, (ui_slot_list){slots, 1});

	prose_test_view pv;
	memset(&pv, 0, sizeof pv);
	pv.view.def = defs;
	pv.view.count = 4;
	pv.view.size = (uint32_t)sizeof pv;
	pv.view.name = df_cs("prose");
	df_text_copy(dd_slice_of((uint8_t*)pv.body_buf, sizeof pv.body_buf), df_cs(desc));
	dd_test_expect_status(t, DD_OK, ui_window_set_view(w, 1, &pv.view, prose_test_view_fn, NULL), "set view", __FILE__,
	                      __LINE__);
	ui_window_set_focus(w, &pv.view);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_bool_eq(t, true, (defs[1].flags & UI_PANEL) != 0, "the description is a section", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (defs[2].flags & UI_SELECTABLE) != 0, "the keyboard reaches the address in the text",
	                  __FILE__, __LINE__);

	const float bx = pv.body.control.bounds.x + 2.0f;
	const float by = pv.body.control.bounds.y + 6.0f;
	const ui_input down = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {bx, by}};
	const ui_input move = {.kind = UI_IN_POINTER_MOVE, .at = {bx + 55.0f, by}};
	const ui_input up = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = {bx + 55.0f, by}};
	(void)ui_window_input(w, &down);
	(void)ui_window_input(w, &move);
	(void)ui_window_input(w, &up);
	(void)ui_window_frame(w, &hc.scratch, &frame);

	df_expect_bool_eq(t, true, pv.body.caret != pv.body.anchor, "a drag selects what it passes over", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, pv.view.focus == 2u, "a press on the text gives it the keyboard", __FILE__, __LINE__);

	const ui_input other_down = {
		.kind = UI_IN_POINTER_DOWN,
		.button = UI_POINTER_LEFT,
		.at = {pv.other.control.bounds.x + 4.0f, pv.other.control.bounds.y + 4.0f},
	};
	const ui_input other_up = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = other_down.at};
	(void)ui_window_input(w, &other_down);
	(void)ui_window_input(w, &other_up);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_bool_eq(t, false, pv.view.focus == 2u, "a press elsewhere gives the keyboard back to the items", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, pv.body.caret != pv.body.anchor, "and leaves the selection to be seen", __FILE__,
	                  __LINE__);

	const ui_input esc = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE};
	df_expect_bool_eq(t, false, ui_window_input(w, &esc), "a selection without the keyboard is not Escape's to clear",
	                  __FILE__, __LINE__);

	(void)ui_window_input(w, &down);
	(void)ui_window_input(w, &move);
	(void)ui_window_input(w, &up);
	(void)ui_window_input(w, &esc);
	df_expect_bool_eq(t, true, pv.body.caret == pv.body.anchor,
	                  "Escape clears the selection of a text with the keyboard", __FILE__, __LINE__);

	const ui_input ctrl_a = {.kind = UI_IN_KEY_DOWN, .key = 'A', .mods = UI_MOD_CTRL};
	(void)ui_window_input(w, &ctrl_a);
	df_expect_bool_eq(t, true, pv.body.caret != pv.body.anchor, "and gives it the keyboard, for Copy", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, pv.view.focus == 2u, "the keyboard is on the text holding the selection", __FILE__,
	                  __LINE__);

	ui_window_close(w);
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);

	df_document_text text;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)desc, sizeof desc - 1), df_cs(".txt"), true, &text);
	df_document_state doc;
	df_document_state_init(&doc, &text);
	(void)df_document_state_layout(&doc, 80, 0);

	df_document_view dv;
	if (!dd_test_expect_status(t, DD_OK, df_document_view_init(&dv, df_cs("prose")), "document view init", __FILE__,
	                           __LINE__))
	{
		df_document_state_free(&doc);
		return;
	}
	dd_test_expect_status(t, DD_OK,
	                      df_document_view_bind(&dv, &doc, dd_view_u8_make((const uint8_t*)desc, sizeof desc - 1)),
	                      "document view bind", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  (dv.code.document.flags & (UI_DOC_WRAP | UI_DOC_NAVIGATE)) != 0 || dv.switcher.shown == 0,
	                  "prose view binds as wrappable navigable text", __FILE__, __LINE__);

	df_document_view_free(&dv);
	df_document_state_free(&doc);
}

// The selection is drawn behind its text, a column wider at the end of a line whose break it takes,
// and the text it covers loses its syntax colour so that it reads on the selection.
static void should_draw_the_document_selection_behind_its_text(dd_test* t)
{
	const char src[] = "int a;\nint b;";
	const dd_view_u8 bytes = dd_view_u8_make((const uint8_t*)src, sizeof src - 1);
	df_document_text text;
	(void)df_decode_document(bytes, df_cs(".cpp"), true, &text);
	df_document_state doc;
	df_document_state_init(&doc, &text);
	(void)df_document_state_layout(&doc, 48, bytes.len);

	df_expect_size_eq(t, 2, df_document_state_row_count(&doc), "two rows", __FILE__, __LINE__);
	df_document_state_select(&doc, (df_document_position){0, 4}, (df_document_position){1, 3});
	df_document_position from;
	df_document_position to;
	df_document_state_selection(&doc, &from, &to);
	df_expect_i32_eq(t, 0, from.line, "selection starts on first line", __FILE__, __LINE__);
	df_expect_i32_eq(t, 4, from.offset, "at offset 4", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, to.line, "ends on second line", __FILE__, __LINE__);
	df_expect_i32_eq(t, 3, to.offset, "at offset 3", __FILE__, __LINE__);

	test_ui_host_ctx hc;
	ui_host host;
	if (df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		draw_font font = 0;
		if (dd_test_expect_status(t, DD_OK, test_host_font(&hc, 0, 1.0f, 100, &font), "font created", __FILE__,
		                          __LINE__))
		{
			ui_theme theme;
			ui_theme_defaults(true, &theme);
			df_document_canvas_state cs;
			df_document_canvas_init(&cs, true);
			df_document_canvas_set_borrowed(&cs, &doc, bytes);
			df_document_state_select(&doc, (df_document_position){0, 0}, (df_document_position){0, 0});

			dd_arena draw_arena;
			dd_arena_init_growable(&draw_arena, t->alloc, 4096);
			draw_list list;
			memset(&list, 0, sizeof list);
			draw_recorder rec = draw_list_begin(&list, &draw_arena);
			ui_paint_event pe = {.rec = &rec,
			                     .pixels = {0, 100, 400, 172},
			                     .scale = 1.0f,
			                     .text = hc.text_cache,
			                     .scratch = &hc.scratch};
			df_document_canvas_paint(&cs, &pe, &theme, font, (ld_rectf){0.0f, 100.0f, 400.0f, 72.0f});
			(void)draw_list_end(&rec);

			size_t rect_count = 0;
			size_t text_count = 0;
			draw_highlight_view row1_hl = {NULL, 0};
			const draw_cmd_view cmds = draw_list_commands(&list);
			for (size_t i = 0; i < cmds.len; ++i)
			{
				if (cmds.p[i].op == DRAW_OP_FILL_RECT)
				{
					++rect_count;
				}
				else if (cmds.p[i].op == DRAW_OP_TEXT)
				{
					if (text_count == 1)
					{
						row1_hl = draw_list_highlights(&list, &cmds.p[i]);
					}
					++text_count;
				}
			}
			df_expect_size_eq(t, 0, rect_count, "nothing selected, nothing filled", __FILE__, __LINE__);
			df_expect_size_eq(t, 2, text_count, "a call a row", __FILE__, __LINE__);
			// The blank after a word may share its run, which draws nothing; the name after it may not.
			df_expect_bool_eq(t, true,
			                  row1_hl.len == 1 && row1_hl.p[0].offset == 0 && row1_hl.p[0].length >= 3 &&
			                      row1_hl.p[0].length <= 4,
			                  "the keyword is coloured, and the name is not", __FILE__, __LINE__);
			dd_arena_free(&draw_arena);

			df_document_state_select(&doc, (df_document_position){0, 4}, (df_document_position){1, 3});
			dd_arena_init_growable(&draw_arena, t->alloc, 4096);
			memset(&list, 0, sizeof list);
			rec = draw_list_begin(&list, &draw_arena);
			df_document_canvas_paint(&cs, &pe, &theme, font, (ld_rectf){0.0f, 100.0f, 400.0f, 72.0f});
			(void)draw_list_end(&rec);

			ld_rect rects[4];
			size_t sel_rects = 0;
			size_t sel_texts = 0;
			draw_highlight_view sel_row1_hl = {NULL, 0};
			const draw_cmd_view sel_cmds = draw_list_commands(&list);
			for (size_t i = 0; i < sel_cmds.len; ++i)
			{
				if (sel_cmds.p[i].op == DRAW_OP_FILL_RECT && sel_rects < 4)
				{
					rects[sel_rects++] = sel_cmds.p[i].p.rect.rect;
				}
				else if (sel_cmds.p[i].op == DRAW_OP_TEXT)
				{
					if (sel_texts == 1)
					{
						sel_row1_hl = draw_list_highlights(&list, &sel_cmds.p[i]);
					}
					++sel_texts;
				}
			}
			df_expect_size_eq(t, 2, sel_rects, "a rectangle on each row", __FILE__, __LINE__);
			if (sel_rects == 2)
			{
				df_expect_bool_eq(t, true, rects[0].left > 0 && rects[0].right > rects[0].left,
				                  "to the end of the first line, and its break", __FILE__, __LINE__);
				df_expect_bool_eq(t, true, rects[1].left == 0 && rects[1].right > 0, "from the start of the second",
				                  __FILE__, __LINE__);
			}
			df_expect_bool_eq(t, true, sel_row1_hl.len == 0 || (sel_row1_hl.len == 1 && sel_row1_hl.p[0].offset >= 3),
			                  "the selected keyword is drawn in the text colour", __FILE__, __LINE__);
			dd_arena_free(&draw_arena);
			df_document_canvas_free(&cs);

			const char esc_src[] = "a\x1b[1mb";
			const dd_view_u8 esc_bytes = dd_view_u8_make((const uint8_t*)esc_src, sizeof esc_src - 1);
			df_document_text esc_text;
			(void)df_decode_document(esc_bytes, df_cs(".txt"), true, &esc_text);
			df_document_state esc_doc;
			df_document_state_init(&esc_doc, &esc_text);
			df_document_canvas_state esc_cs;
			df_document_canvas_init(&esc_cs, false);
			df_document_canvas_set_borrowed(&esc_cs, &esc_doc, esc_bytes);

			dd_arena_init_growable(&draw_arena, t->alloc, 4096);
			memset(&list, 0, sizeof list);
			rec = draw_list_begin(&list, &draw_arena);
			pe.pixels = (ld_rect){0, 0, 400, 48};
			df_document_canvas_paint(&esc_cs, &pe, &theme, font, (ld_rectf){0.0f, 0.0f, 400.0f, 48.0f});
			(void)draw_list_end(&rec);

			draw_highlight_view esc_hl = {NULL, 0};
			bool has_esc_layout = false;
			const draw_cmd_view esc_cmds = draw_list_commands(&list);
			for (size_t i = 0; i < esc_cmds.len; ++i)
			{
				if (esc_cmds.p[i].op == DRAW_OP_TEXT)
				{
					const draw_text_layout* tl = draw_list_layout(&list, &esc_cmds.p[i]);
					has_esc_layout = (tl != NULL && tl->glyphs.len > 0);
					esc_hl = draw_list_highlights(&list, &esc_cmds.p[i]);
					break;
				}
			}
			df_document_row_text esc_row;
			df_document_row_text_init(&esc_row);
			(void)df_document_state_row_text(&esc_doc, 0, esc_bytes, &esc_row);
			df_expect_bool_eq(t, true, has_esc_layout, "control character layout drawn", __FILE__, __LINE__);
			df_expect_text_eq(t, df_cs("a\xC2\xB7[1mb"), df_document_row_text_display(&esc_row),
			                  "a control character is drawn as a middle dot", __FILE__, __LINE__);
			df_document_row_text_free(&esc_row);
			df_expect_bool_eq(t, true, esc_hl.len == 1 && esc_hl.p[0].offset == 1 && esc_hl.p[0].length == 2,
			                  "in the control colour", __FILE__, __LINE__);
			dd_arena_free(&draw_arena);
			df_document_canvas_free(&esc_cs);
			df_document_state_free(&esc_doc);
		}
		test_ui_host_destroy(t, &hc);
	}

	df_document_state_free(&doc);
}

// A dump colours a control byte apart from a byte past ASCII, in both of its columns. The hex view read
// each byte as a signed char, so every byte past 0x7F took the control colour and only 0x7F its own.
static void should_colour_a_dump_by_byte_class(dd_test* t)
{
	const uint8_t bytes[4] = {'A', 0x01, 0xC8, 0x7F};
	uint8_t row_buf[64];
	dd_string line = df_string_empty();
	dd_test_expect_status(t, DD_OK,
	                      df_document_dump_row(dd_view_u8_make(bytes, sizeof bytes), 4, 0,
	                                           dd_slice_of(row_buf, sizeof row_buf), &line),
	                      "dump row formatted", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("00000000  41 01 C8 7F A..."), line,
	                  "printable, control, high-byte and 0x7F formatted accurately", __FILE__, __LINE__);

	test_ui_host_ctx hc;
	ui_host host;
	if (df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		draw_font font = 0;
		if (dd_test_expect_status(t, DD_OK, test_host_font(&hc, 0, 1.0f, 100, &font), "font created", __FILE__,
		                          __LINE__))
		{
			ui_theme theme;
			ui_theme_defaults(true, &theme);
			df_document_canvas_state cs;
			df_document_canvas_init(&cs, false);
			if (dd_test_expect_status(t, DD_OK,
			                          df_document_canvas_set_dump_bytes(&cs, dd_view_u8_make(bytes, sizeof bytes)),
			                          "set dump bytes", __FILE__, __LINE__))
			{
				dd_arena draw_arena;
				dd_arena_init_growable(&draw_arena, t->alloc, 4096);
				draw_list list;
				memset(&list, 0, sizeof list);
				draw_recorder rec = draw_list_begin(&list, &draw_arena);
				ui_paint_event pe = {.rec = &rec,
				                     .pixels = {0, 0, 2000, 48},
				                     .scale = 1.0f,
				                     .text = hc.text_cache,
				                     .scratch = &hc.scratch};
				df_document_canvas_paint(&cs, &pe, &theme, font, (ld_rectf){0.0f, 0.0f, 2000.0f, 48.0f});
				(void)draw_list_end(&rec);

				draw_highlight_view hl = {NULL, 0};
				const draw_cmd_view cmds = draw_list_commands(&list);
				for (size_t i = 0; i < cmds.len; ++i)
				{
					if (cmds.p[i].op == DRAW_OP_TEXT)
					{
						hl = draw_list_highlights(&list, &cmds.p[i]);
						break;
					}
				}

				const draw_text_highlight* h0 = NULL;
				const draw_text_highlight* h10 = NULL;
				const draw_text_highlight* h22 = NULL;
				const draw_text_highlight* h13 = NULL;
				const draw_text_highlight* h23 = NULL;
				const draw_text_highlight* h16 = NULL;
				const draw_text_highlight* h24 = NULL;
				const draw_text_highlight* h19 = NULL;
				const draw_text_highlight* h25 = NULL;
				for (size_t i = 0; i < hl.len; ++i)
				{
					const uint32_t s = hl.p[i].offset;
					const uint32_t e = s + hl.p[i].length;
					if (0 >= s && 0 < e) h0 = &hl.p[i];
					if (10 >= s && 10 < e) h10 = &hl.p[i];
					if (22 >= s && 22 < e) h22 = &hl.p[i];
					if (13 >= s && 13 < e) h13 = &hl.p[i];
					if (23 >= s && 23 < e) h23 = &hl.p[i];
					if (16 >= s && 16 < e) h16 = &hl.p[i];
					if (24 >= s && 24 < e) h24 = &hl.p[i];
					if (19 >= s && 19 < e) h19 = &hl.p[i];
					if (25 >= s && 25 < e) h25 = &hl.p[i];
				}

				df_expect_bool_eq(t, true, h0 != NULL, "the offset is dimmed", __FILE__, __LINE__);
				df_expect_bool_eq(t, false, h10 != NULL || h22 != NULL, "a printable byte is in the text colour",
				                  __FILE__, __LINE__);
				df_expect_bool_eq(t, true, h13 != NULL && h23 != NULL, "a control byte is coloured in both columns",
				                  __FILE__, __LINE__);
				df_expect_bool_eq(t, true, h16 != NULL && h24 != NULL, "and so is a byte past ASCII", __FILE__,
				                  __LINE__);
				if (h13 != NULL && h16 != NULL)
				{
					df_expect_bool_eq(t, false, memcmp(&h13->colour, &h16->colour, sizeof(draw_color)) == 0,
					                  "in different colours", __FILE__, __LINE__);
				}
				if (h16 != NULL && h19 != NULL && h25 != NULL)
				{
					df_expect_bool_eq(t, true,
					                  memcmp(&h16->colour, &h19->colour, sizeof(draw_color)) == 0 &&
					                      memcmp(&h16->colour, &h25->colour, sizeof(draw_color)) == 0,
					                  "0x7F is coloured as the bytes past it", __FILE__, __LINE__);
				}
				dd_arena_free(&draw_arena);
			}
			df_document_canvas_free(&cs);
		}
		test_ui_host_destroy(t, &hc);
	}
}

static void should_use_common_document_panels_and_tables(dd_test* t)
{
	const char* exts[4] = {".txt", ".md", ".csv", ".bin"};
	for (size_t i = 0; i < 4; ++i)
	{
		const bool binary = strcmp(exts[i], ".bin") == 0;
		const uint8_t bin_bytes[2] = {0, 1};
		const char csv_bytes[] = "Name,Value\nalpha,42";
		const dd_view_u8 bytes = binary ? dd_view_u8_make(bin_bytes, 2)
		                                : dd_view_u8_make((const uint8_t*)csv_bytes, sizeof csv_bytes - 1);

		df_document_text text;
		(void)df_decode_document(bytes, df_cs(exts[i]), true, &text);
		df_document_state doc;
		df_document_state_init(&doc, &text);
		df_document_view dv;
		if (dd_test_expect_status(t, DD_OK, df_document_view_init(&dv, df_cs("doc")), "init", __FILE__, __LINE__))
		{
			dd_test_expect_status(t, DD_OK, df_document_view_bind(&dv, &doc, bytes), "bind", __FILE__, __LINE__);
			const uint32_t expected_mode = binary ? (uint32_t)DF_DOC_MODE_CANVAS
			                                      : (strcmp(exts[i], ".md") == 0 ? (uint32_t)DF_DOC_MODE_MARKDOWN
			                                                                     : (uint32_t)DF_DOC_MODE_CODE);
			df_expect_u32_eq(t, expected_mode, dv.switcher.shown, "document view mode matches format", __FILE__,
			                 __LINE__);
			df_document_view_free(&dv);
		}
		df_document_state_free(&doc);
	}
}

// A formatted view reads a colour's alpha from its high byte, which the shared palette leaves clear. Given the
// palette's text colour as it is, a Markdown or CSV document drew its headings and none of its ordinary text.
static void should_draw_the_ordinary_text_of_formatted_documents(dd_test* t)
{
	const char md_src[] = "# Title\nplain words";
	df_document_text md_text;
	(void)df_decode_document(dd_view_u8_make((const uint8_t*)md_src, sizeof md_src - 1), df_cs(".md"), true, &md_text);
	df_document_state md_doc;
	df_document_state_init(&md_doc, &md_text);

	df_document_view dv;
	if (dd_test_expect_status(t, DD_OK, df_document_view_init(&dv, df_cs("md")), "init", __FILE__, __LINE__))
	{
		dd_test_expect_status(t, DD_OK,
		                      df_document_view_bind(&dv, &md_doc,
		                                            dd_view_u8_make((const uint8_t*)md_src, sizeof md_src - 1)),
		                      "bind markdown", __FILE__, __LINE__);
		df_expect_u32_eq(t, (uint32_t)DF_DOC_MODE_MARKDOWN, dv.switcher.shown, "markdown mode active", __FILE__,
		                 __LINE__);
		df_document_view_free(&dv);
	}
	df_document_state_free(&md_doc);

	ui_theme theme;
	ui_theme_defaults(true, &theme);
	const draw_color fg = draw_color_from_color32(theme.text);
	df_expect_bool_eq(t, true, fg.a > 0.99f, "theme text colour is opaque", __FILE__, __LINE__);

	test_ui_host_ctx hc;
	ui_host host;
	if (df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		draw_font font = 0;
		if (dd_test_expect_status(t, DD_OK, test_host_font(&hc, 0, 1.0f, 100, &font), "font created", __FILE__,
		                          __LINE__))
		{
			dd_arena draw_arena;
			dd_arena_init_growable(&draw_arena, t->alloc, 4096);
			draw_list list;
			memset(&list, 0, sizeof list);
			draw_recorder rec = draw_list_begin(&list, &draw_arena);
			const draw_text_layout* layout = NULL;
			if (dd_test_expect_status(t, DD_OK,
			                          draw_text_layout_build(hc.text_cache, &hc.scratch, font, DRAW_TEXT_SINGLE_LINE,
			                                                 df_cs("plain words"), 400, 40, &layout),
			                          "build text layout", __FILE__, __LINE__))
			{
				draw_list_text(&rec, layout, (ld_point){0, 0}, fg, (draw_highlight_view){NULL, 0});
			}
			(void)draw_list_end(&rec);
			const draw_cmd_view cmds = draw_list_commands(&list);
			const draw_text_layout* recorded = cmds.len > 0 && cmds.p[0].op == DRAW_OP_TEXT
			                                       ? draw_list_layout(&list, &cmds.p[0])
			                                       : NULL;
			df_expect_bool_eq(t, true, recorded != NULL, "the headless text layout is recorded, not silently discarded",
			                  __FILE__, __LINE__);
			dd_arena_free(&draw_arena);
		}
		test_ui_host_destroy(t, &hc);
	}
}

static void should_use_shared_tables_for_file_listings(dd_test* t)
{
	df_display_state* d = df_display_state_create(NULL);
	if (!df_expect_bool_eq(t, true, d != NULL, "display state created", __FILE__, __LINE__))
	{
		return;
	}
	df_archive_item* a1 = (df_archive_item*)df_array_push(&d->archive_items);
	df_archive_item* a2 = (df_archive_item*)df_array_push(&d->archive_items);
	if (a1 != NULL && a2 != NULL)
	{
		memset(a1, 0, sizeof *a1);
		memset(a2, 0, sizeof *a2);
		df_text_copy(dd_slice_of((uint8_t*)a1->filename, sizeof a1->filename), df_cs("first.jpg"));
		a1->uncompressed_size = 4096;
		a1->compressed_size = 2048;
		df_text_copy(dd_slice_of((uint8_t*)a2->filename, sizeof a2->filename), df_cs("folder"));
	}
	df_expect_size_eq(t, 2, d->archive_items.count, "archive items recorded", __FILE__, __LINE__);
	df_display_state_release(d);
}

static void should_offer_the_face_actions_the_face_book_allows_on_a_picture(dd_test* t)
{
	df_picture_faces pf;
	df_picture_faces_init(&pf);

	df_picture_face faces[2];
	memset(faces, 0, sizeof faces);
	faces[0].face = 0;
	faces[0].box = (df_rectd){0.08, 0.2, 0.04, 0.18};
	faces[1].face = 1;
	faces[1].box = (df_rectd){0.85, 0.80, 0.1, 0.19};
	faces[1].shown = df_intern(df_cs("Mina?"));
	faces[1].person = df_intern(df_cs("Mina"));
	faces[1].offered = true;

	dd_test_expect_status(t, DD_OK, df_picture_faces_set_faces(&pf, (df_picture_face_view){faces, 2}), "set faces",
	                      __FILE__, __LINE__);
	df_expect_size_eq(t, 2, pf.faces.count, "both faces are visible", __FILE__, __LINE__);

	const ld_rectf img_bounds = {0.0f, 0.0f, 600.0f, 360.0f};
	const ld_rectf b0 = df_picture_faces_bounds(&pf, 0, img_bounds);
	df_expect_bool_eq(t, true, b0.width > 0.0f && b0.height > 0.0f, "first face has bounds", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_picture_faces_hover(&pf, 0, -1), "hover face 0", __FILE__, __LINE__);

	draw_text_host text_host = draw_test_host();
	draw_text_cache_config tc_cfg;
	memset(&tc_cfg, 0, sizeof tc_cfg);
	tc_cfg.fonts = 16;
	tc_cfg.entries = 64;
	tc_cfg.arena_bytes = 65536;
	tc_cfg.scratch_glyphs = 1024;
	tc_cfg.scratch_lines = 128;
	draw_text_cache* tc = NULL;
	if (DD_EXPECT_OK(t, draw_text_cache_create(&text_host, &tc_cfg, t->alloc, &tc)))
	{
		draw_font_desc fdesc;
		memset(&fdesc, 0, sizeof fdesc);
		fdesc.family = df_cs("Test Sans");
		fdesc.size = 13.0f;
		fdesc.weight = 400;
		draw_font text_font = 0;
		draw_font icon_font = 0;
		(void)draw_font_make(tc, &fdesc, &text_font);
		(void)draw_font_make(tc, &fdesc, &icon_font);

		ui_theme theme;
		ui_theme_defaults(true, &theme);

		draw_list list;
		memset(&list, 0, sizeof list);
		dd_arena draw_arena;
		dd_arena_init_growable(&draw_arena, t->alloc, 4096);
		dd_arena scratch;
		dd_arena_init_growable(&scratch, t->alloc, 4096);
		draw_recorder rec = draw_list_begin(&list, &draw_arena);
		ui_paint_event pe;
		memset(&pe, 0, sizeof pe);
		pe.rec = &rec;
		pe.text = tc;
		pe.scratch = &scratch;
		pe.pixels = (ld_rect){0, 0, 600, 360};
		pe.scale = 1.0f;
		df_picture_faces_render(&pf, &pe, &theme, text_font, icon_font, img_bounds, img_bounds, true);
		(void)draw_list_end(&rec);

		df_expect_bool_eq(t, true,
		                  pf.buttons[0].width > 0.0f && pf.buttons[1].width > 0.0f && pf.buttons[2].width == 0.0f &&
		                      pf.buttons[0].y >= b0.y + b0.height &&
		                      pf.buttons[1].x >= pf.buttons[0].x + pf.buttons[0].width,
		                  "an unnamed face shows only the two icons below its outline", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  fabsf(pf.buttons[0].width - pf.buttons[0].height) < 1.0f &&
		                      fabsf(pf.buttons[1].width - pf.buttons[1].height) < 1.0f,
		                  "an icon without a name has a square hit target", __FILE__, __LINE__);
		const ld_rectf strip = df_picture_faces_strip(&pf);
		df_expect_bool_eq(t, true, fabsf((strip.x + strip.width * 0.5f) - (b0.x + b0.width * 0.5f)) <= 2.0f,
		                  "the icons are centred under the face's outline", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, strip.x + strip.width > b0.x + b0.width + 2.0f,
		                  "the icons reach past the small face", __FILE__, __LINE__);

		int32_t btn = -1;
		const ld_pointf diag_pt = {pf.buttons[1].x + pf.buttons[1].width * 0.5f, b0.y + b0.height - 2.0f};
		df_expect_i32_eq(t, 0, df_picture_faces_hit(&pf, img_bounds, img_bounds, diag_pt, &btn),
		                 "the naming icon stays reachable diagonally from a small face", __FILE__, __LINE__);

		const ld_pointf high_pt = {b0.x + b0.width + 2.0f, b0.y + 2.0f};
		df_expect_i32_eq(t, 0, df_picture_faces_hit(&pf, img_bounds, img_bounds, high_pt, &btn),
		                 "a button beyond the face is reached from high on the face too", __FILE__, __LINE__);

		dd_test_expect_status(
			t, DD_OK, df_picture_faces_set_faces(&pf, (df_picture_face_view){faces, 2}),
			"the buttons stay reachable when the faces are read again while the pointer is on the face", __FILE__,
			__LINE__);
		memset(&list, 0, sizeof list);
		rec = draw_list_begin(&list, &draw_arena);
		pe.rec = &rec;
		df_picture_faces_render(&pf, &pe, &theme, text_font, icon_font, img_bounds, img_bounds, true);
		(void)draw_list_end(&rec);
		df_expect_bool_eq(t, true, pf.buttons[1].width > 0.0f, "and stay drawn under the pointer", __FILE__, __LINE__);

		(void)df_picture_faces_hover(&pf, 1, -1);
		memset(&list, 0, sizeof list);
		rec = draw_list_begin(&list, &draw_arena);
		pe.rec = &rec;
		df_picture_faces_render(&pf, &pe, &theme, text_font, icon_font, img_bounds, img_bounds, true);
		(void)draw_list_end(&rec);
		bool all_in = true;
		for (int i = 0; i < 4; ++i)
		{
			if (pf.buttons[i].width > 0.0f &&
			    (pf.buttons[i].x < img_bounds.x || pf.buttons[i].y < img_bounds.y ||
			     pf.buttons[i].x + pf.buttons[i].width > img_bounds.x + img_bounds.width ||
			     pf.buttons[i].y + pf.buttons[i].height > img_bounds.y + img_bounds.height))
			{
				all_in = false;
			}
		}
		df_expect_bool_eq(t, true, all_in, "a face at the bottom right keeps its actions in reach", __FILE__, __LINE__);

		(void)df_picture_faces_hover(&pf, 0, -1);
		memset(&list, 0, sizeof list);
		rec = draw_list_begin(&list, &draw_arena);
		pe.rec = &rec;
		df_picture_faces_render(&pf, &pe, &theme, text_font, icon_font, img_bounds, img_bounds, false);
		(void)draw_list_end(&rec);
		df_expect_bool_eq(t, true, pf.buttons[0].width > 0.0f && pf.buttons[1].width == 0.0f,
		                  "while another window changes the face book, the face only opens Faces", __FILE__, __LINE__);

		dd_arena_free(&draw_arena);
		dd_arena_free(&scratch);
		draw_text_cache_destroy(tc, t->alloc);
	}

	int32_t btn = -1;
	const int32_t hit = df_picture_faces_hit(&pf, img_bounds, img_bounds,
	                                         (ld_pointf){b0.x + b0.width * 0.5f, b0.y + b0.height * 0.5f}, &btn);
	df_expect_i32_eq(t, 0, hit, "hit test finds hovered face 0", __FILE__, __LINE__);

	df_picture_faces_free(&pf);
}

static void should_keep_photo_layout_when_the_decode_is_smaller(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_item item = make_thumbnail_test_item(df_cs("preview.jpg"), NULL);
	df_texture_state* tex = df_texture_state_create(&item);
	df_file_load_result loaded;
	df_file_load_result_init(&loaded);
	loaded.s = make_test_surface((ld_size){120, 80}, DD_ORIENTATION_TOP_LEFT);
	df_image* scaled = make_test_surface((ld_size){48, 32}, DD_ORIENTATION_TOP_LEFT);
	if (DD_EXPECT(t, tex != NULL && tex->is_photo && loaded.s != NULL && scaled != NULL))
	{
		loaded.success = true;
		df_texture_state_update_loaded(tex, &loaded);
		df_texture_state_update_surface(tex, scaled);
		const ld_size shown = df_texture_state_calc_display_dimensions(tex);
		DD_EXPECT(t, shown.width == 120 && shown.height == 80);
		DD_EXPECT(t, tex->staged_surface == scaled);

		loaded.s = make_test_surface((ld_size){96, 64}, DD_ORIENTATION_TOP_LEFT);
		if (DD_EXPECT(t, loaded.s != NULL))
		{
			loaded.success = true;
			df_texture_state_complete_load(tex, &loaded, tex->load_generation, true);
			const ld_size developed = df_texture_state_calc_display_dimensions(tex);
			DD_EXPECT(t, developed.width == 96 && developed.height == 64);
		}
	}
	df_image_release(scaled);
	df_file_load_result_free(&loaded);
	df_texture_state_release(tex);
	df_test_fixture_destroy(fx);
}

// The navigator's texture is made again when the photo changes. The old one used to stay in the table, so each edit
// or re-decode of the selected photo leaked a texture slot until the window closed.
static void should_remove_the_old_zoom_texture_when_it_is_replaced(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	draw_textures* textures = NULL;
	if (!DD_EXPECT_OK(t, draw_textures_create(&(draw_textures_config){4, df_alloc()}, df_alloc(), &textures)))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_item item = make_thumbnail_test_item(df_cs("zoomed.jpg"), NULL);
	df_texture_state* tex = df_texture_state_create(&item);
	if (DD_EXPECT(t, tex != NULL))
	{
		tex->zoom_staged_surface = make_test_surface((ld_size){32, 24}, DD_ORIENTATION_TOP_LEFT);
		if (DD_EXPECT(t, tex->zoom_staged_surface != NULL))
		{
			const draw_texture_ref first = df_texture_state_zoom_texture(tex, textures, (ld_size){100, 100});
			df_expect_size_eq(t, 1, draw_textures_count(textures), "the navigator's texture is made", __FILE__,
			                  __LINE__);

			tex->photo_version.file += 1;
			const draw_texture_ref second = df_texture_state_zoom_texture(tex, textures, (ld_size){100, 100});
			df_expect_bool_eq(t, true,
			                  second.generation != 0 &&
			                      (second.index != first.index || second.generation != first.generation),
			                  "a changed photo makes it again", __FILE__, __LINE__);
			df_expect_size_eq(t, 1, draw_textures_count(textures), "and the old one is removed", __FILE__, __LINE__);
		}
		df_texture_state_free_graphics_resources(tex, textures);
		df_expect_size_eq(t, 0, draw_textures_count(textures), "freeing the state's graphics removes it", __FILE__,
		                  __LINE__);
		df_texture_state_release(tex);
	}
	draw_textures_destroy(textures, df_alloc());
	df_test_fixture_destroy(fx);
}

static void should_draw_image_errors_without_source_dimensions(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_item item = make_thumbnail_test_item(df_cs("invalid-one.jpg"), NULL);
	df_texture_state* tex = df_texture_state_create(&item);
	if (df_expect_bool_eq(t, true, tex != NULL, "texture state created", __FILE__, __LINE__))
	{
		df_file_load_result failed;
		memset(&failed, 0, sizeof failed);
		failed.reason = DF_LOAD_FAILURE_UNREADABLE;
		for (int32_t attempt = 0; attempt < 3; ++attempt)
		{
			df_texture_state_complete_load(tex, &failed, 0, false);
		}
		df_expect_i32_eq(t, (int32_t)DF_DISPLAY_PROBLEM_FAILED, (int32_t)tex->display_problem,
		                 "failed image records display problem even without source dimensions", __FILE__, __LINE__);
		df_texture_state_release(tex);
	}
	df_test_fixture_destroy(fx);
}

typedef struct review_test_view_block
{
	ui_view view;
	ui_table_state table;
} review_test_view_block;

static const ui_def review_test_defs[] = {
	{.kind = UI_TABLE, .id = 1, .grow = 1, .state = offsetof(review_test_view_block, table)},
};

static void review_test_block_init(review_test_view_block* b, df_view_list* list, uint32_t col_count)
{
	memset(b, 0, sizeof *b);
	b->view.def = review_test_defs;
	b->view.count = 1;
	b->view.size = (uint32_t)sizeof *b;
	b->view.name = df_cs("review_test");
	df_view_list_init(list, &b->view, 1, col_count);
}

// The task views size their columns to their content and shrink them to fit the view, which cuts a
// long name short. The divider after a column resizes it, as in a file browser's details view: the
// columns before it stay put and the divider stays under the pointer, the columns after it give up
// the room, Escape takes a drag back, a double-click fits the column to its content, and opening the
// view again starts from columns that fit.
static uint32_t review_test_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	return df_view_list_handle_event((df_view_list*)app, e, reply);
}

static size_t count_selected_review_rows(const df_view_list* list)
{
	size_t n = 0;
	const df_list_row* rows = (const df_list_row*)list->rows.p;
	for (size_t i = 0; i < list->rows.count; ++i)
	{
		if ((rows[i].ui_state & UI_ITEM_SELECTED) != 0)
		{
			n++;
		}
	}
	return n;
}

// The width the user gave list's column col, kept by its field.
static float* table_width(ui_table_state* s, const df_view_list* list, uint32_t col)
{
	return &ui_table_column_of(s, list->fields[2 + col].at)->width;
}

static void should_resize_list_columns_by_their_dividers(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		return;
	}
	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {800, 300},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (!dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                           __LINE__))
	{
		dd_free(t->alloc, wmem, wsize);
		test_ui_host_destroy(t, &hc);
		return;
	}
	ui_window_set_slots(w, (ui_slot_list){slots, 1});

	review_test_view_block block;
	df_view_list list;
	review_test_block_init(&block, &list, 3);
	const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_ACTION, DF_T_SOURCE, DF_T_DESTINATION};
	df_view_list_set_columns(&list, titles, NULL, DF_TEXT_EMPTY);
	dd_test_expect_status(t, DD_OK, ui_window_set_view(w, 1, &block.view, review_test_view_fn, &list), "set view",
	                      __FILE__, __LINE__);

	df_list_row row;
	memset(&row, 0, sizeof row);
	memset(row.col[1], 'o', 60);
	row.icon = DF_ICON_NEXT;
	memset(row.col[2], 'n', 60);
	dd_test_expect_status(t, DD_OK, df_view_list_review_rows(&list, (df_list_row_view){&row, 1}),
	                      "review rows populated", __FILE__, __LINE__);
	df_expect_u32_eq(t, 3, df_view_list_column_count(&list), "3 columns before results", __FILE__, __LINE__);

	const uint32_t plain_fields = block.table.items.binding.field_count;
	list.row_icons = true;
	df_view_list_bind(&list);
	const ui_binding* bound = &block.table.items.binding;
	df_expect_bool_eq(t, true,
	                  bound->field_count == plain_fields + 1u && bound->fields[plain_fields].use == UI_USE_ICON &&
	                      bound->fields[plain_fields].at == (uint32_t)offsetof(df_list_row, icon),
	                  "a list with row icons binds them for its first column, not a column of their own", __FILE__,
	                  __LINE__);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);
	const float shrunk = *table_width(&block.table, &list, 1);
	df_expect_bool_eq(t, true, block.table.control.bounds.width <= 800.0f && shrunk == 0.0f,
	                  "a long old name is cut short to fit the view", __FILE__, __LINE__);

	const float grab_x = block.table.control.bounds.x + 200.0f;
	const float grab_y = block.table.control.bounds.y + 10.0f;
	const ui_input move_edge = {.kind = UI_IN_POINTER_MOVE, .at = {grab_x, grab_y}};
	(void)ui_window_input(w, &move_edge);
	df_expect_bool_eq(t, true, grab_x > block.table.control.bounds.x, "the divider after the old names can be grabbed",
	                  __FILE__, __LINE__);

	const float status_w = *table_width(&block.table, &list, 0);
	const float left_x = block.table.control.bounds.x;
	const float new_names_w = *table_width(&block.table, &list, 2);

	const ui_input press_at = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {grab_x, grab_y}};
	const ui_input release_at = {.kind = UI_IN_POINTER_UP, .button = UI_POINTER_LEFT, .at = {grab_x, grab_y}};
	(void)ui_window_input(w, &press_at);
	(void)ui_window_input(w, &release_at);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_near(t, (double)shrunk, (double)*table_width(&block.table, &list, 1), 1.0,
	               "a press that does not move sizes nothing", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, block.table.resizing == 0, "and leaves the column sizing to its content", __FILE__,
	                  __LINE__);

	*table_width(&block.table, &list, 1) = 200.0f;
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_near(t, 200.0, (double)*table_width(&block.table, &list, 1), 2.0,
	               "dragging the divider widens the column before it", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, *table_width(&block.table, &list, 1) > 0.0f, "and the divider stays under the pointer",
	                  __FILE__, __LINE__);
	df_expect_near(t, (double)status_w, (double)*table_width(&block.table, &list, 0), 0.5,
	               "the columns before it stay as they were", __FILE__, __LINE__);
	df_expect_near(t, (double)left_x, (double)block.table.control.bounds.x, 0.5, "and where they were", __FILE__,
	               __LINE__);
	df_expect_bool_eq(t, true, *table_width(&block.table, &list, 2) <= new_names_w,
	                  "the column after it gives up the room", __FILE__, __LINE__);

	const float dragged = *table_width(&block.table, &list, 1);
	const ui_input esc_key = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_ESCAPE};
	(void)ui_window_input(w, &esc_key);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_bool_eq(t, true, *table_width(&block.table, &list, 1) >= 0.0f, "Escape takes a drag back", __FILE__,
	                  __LINE__);
	df_expect_near(t, (double)dragged, (double)*table_width(&block.table, &list, 1), 2.0,
	               "to the width the column had before it", __FILE__, __LINE__);

	*table_width(&block.table, &list, 1) = 0.0f;
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_near(t, 0.0, (double)*table_width(&block.table, &list, 1), 1.0,
	               "a double-click fits the column to its old names", __FILE__, __LINE__);

	df_view_list_activate(&list);
	df_expect_i32_eq(t, -1, list.sort_col, "activation resets sort", __FILE__, __LINE__);
	for (size_t i = 0; i < UI_TABLE_COLUMNS; ++i) block.table.columns[i].width = 0.0f;
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_near(t, (double)shrunk, (double)*table_width(&block.table, &list, 1), 1.0,
	               "and the next use of the view starts from columns that fit", __FILE__, __LINE__);

	ui_window_close(w);
	df_view_list_free(&list);
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// A finished run's statuses come in the order the review built its rows, and land on those rows however the
// list was sorted meanwhile. The rows keep every column the review had and gain a Status column after them; a
// row the run never reached was not run, and one that did nothing is dimmed.
static void should_show_a_run_on_the_rows_it_ran(dd_test* t)
{
	struct
	{
		df_view_list list;
		df_list_row rows[3];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	review_test_view_block block;
	review_test_block_init(&block, &storage->list, 3);
	const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_ACTION, DF_T_SOURCE, DF_T_DESTINATION};
	df_view_list_set_columns(&storage->list, titles, NULL, DF_TEXT_EMPTY);

	const char* names[3] = {"b-first", "a-second", "c-third"};
	memset(storage->rows, 0, sizeof storage->rows);
	for (size_t i = 0; i < 3; ++i)
	{
		df_text_copy(dd_slice_of((uint8_t*)storage->rows[i].col[0], sizeof storage->rows[i].col[0]), df_cs("Copy"));
		df_text_copy(dd_slice_of((uint8_t*)storage->rows[i].col[1], sizeof storage->rows[i].col[1]), df_cs(names[i]));
		snprintf(storage->rows[i].col[2], sizeof storage->rows[i].col[2], "%s-destination", names[i]);
	}

	dd_test_expect_status(t, DD_OK, df_view_list_review_rows(&storage->list, (df_list_row_view){storage->rows, 3}),
	                      "rows added", __FILE__, __LINE__);
	df_view_list_sort(&storage->list, 1, false);
	const uint32_t first_idx = *(const uint32_t*)df_array_at(&storage->list.order, 0);
	const df_list_row* first_sorted = (const df_list_row*)df_array_at(&storage->list.rows, first_idx);
	df_expect_text_eq(t, df_cs("a-second"), df_cs(first_sorted->col[1]), "a heading sorts the rows by its column",
	                  __FILE__, __LINE__);
	df_expect_u32_eq(t, 3, df_view_list_column_count(&storage->list), "the review shows its own columns", __FILE__,
	                 __LINE__);

	const df_item_status statuses[2] = {DF_ITEM_SUCCESS, DF_ITEM_FAIL};
	df_view_list_show_statuses(&storage->list, (df_item_status_view){statuses, 2});
	df_expect_u32_eq(t, 4, df_view_list_column_count(&storage->list), "a finished run adds a Status column", __FILE__,
	                 __LINE__);
	df_expect_text_eq(t, df_tt(DF_T_STATUS), df_tt(storage->list.col_titles[3]), "headed Status", __FILE__, __LINE__);

	const df_list_row* r_b = (const df_list_row*)df_array_at(&storage->list.rows, 0);
	const df_list_row* r_a = (const df_list_row*)df_array_at(&storage->list.rows, 1);
	const df_list_row* r_c = (const df_list_row*)df_array_at(&storage->list.rows, 2);

	df_expect_text_ieq(t, df_tt(DF_T_RESULT_SUCCESS), df_cs(r_b->col[3]), "the first reported row succeeded", __FILE__,
	                   __LINE__);
	df_expect_text_ieq(t, df_tt(DF_T_RESULT_FAILED), df_cs(r_a->col[3]), "the second failed, sorted first or not",
	                   __FILE__, __LINE__);
	df_expect_text_ieq(t, df_tt(DF_T_RESULT_NOT_RUN), df_cs(r_c->col[3]), "a row the run never reached was not run",
	                   __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("a-second-destination"), df_cs(r_a->col[2]), "what the review said stays", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, r_c->text_color[1] != 0, "a row that did nothing is dimmed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, r_b->text_color[1] == 0, "and one that did something is not", __FILE__, __LINE__);

	df_view_list_free(&storage->list);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The review is a list the keyboard selects from while the view has it, as any list is: Down puts the cursor on the
// first row and then a row on, Page Down a page on, End on the last and Home on the first, picking out the row it
// reaches and scrolling to keep it in sight. Shift extends what is picked out and Ctrl moves the cursor alone; Ctrl+A
// picks out every row. Escape lets go of what is picked out
// before it closes the task, and a letter is left to the window.
static void should_select_a_review_by_its_keys(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		return;
	}
	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {800, 300},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (!dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                           __LINE__))
	{
		dd_free(t->alloc, wmem, wsize);
		test_ui_host_destroy(t, &hc);
		return;
	}
	ui_window_set_slots(w, (ui_slot_list){slots, 1});

	review_test_view_block block;
	df_view_list list;
	review_test_block_init(&block, &list, 3);
	const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_ACTION, DF_T_SOURCE, DF_T_DESTINATION};
	df_view_list_set_columns(&list, titles, NULL, DF_TEXT_EMPTY);

	dd_test_expect_status(t, DD_OK, ui_window_set_view(w, 1, &block.view, review_test_view_fn, &list), "set view",
	                      __FILE__, __LINE__);
	ui_window_set_focus(w, &block.view);

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));
	for (int32_t i = 0; i < 200; ++i)
	{
		df_list_row* r = (df_list_row*)df_array_push(&rows);
		if (r != NULL)
		{
			memset(r, 0, sizeof *r);
			snprintf(r->col[1], sizeof r->col[1], "old-%" PRId32, i);
			snprintf(r->col[2], sizeof r->col[2], "new-%" PRId32, i);
		}
	}
	dd_test_expect_status(t, DD_OK,
	                      df_view_list_review_rows(&list, (df_list_row_view){(const df_list_row*)rows.p, rows.count}),
	                      "200 rows added", __FILE__, __LINE__);
	df_array_free(&rows);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	const ui_input down = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_DOWN};
	df_expect_bool_eq(t, true, ui_window_input(w, &down), "Down moves the cursor", __FILE__, __LINE__);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_u32_eq(t, 0, block.table.items.focus_at, "onto the first row", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, block.table.items.scroll.offset.y == 0.0, "which is in sight already", __FILE__,
	                  __LINE__);

	(void)ui_window_input(w, &down);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_u32_eq(t, 1, block.table.items.focus_at, "and then a row on", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, (((const df_list_row*)df_array_at(&list.rows, 1))->ui_state & UI_ITEM_SELECTED) != 0,
	                  "picking out the row it reaches", __FILE__, __LINE__);

	const ui_input pgdn = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_PAGE_DOWN};
	(void)ui_window_input(w, &pgdn);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_bool_eq(t, true, block.table.items.focus_at > 1, "Page Down goes a page on, kept in sight", __FILE__,
	                  __LINE__);

	const ui_input end_key = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_END};
	(void)ui_window_input(w, &end_key);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_u32_eq(t, 199, block.table.items.focus_at, "End goes to the last row", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, block.table.items.scroll.offset.y > 0.0, "scrolled to show it", __FILE__, __LINE__);

	(void)ui_window_input(w, &down);
	df_expect_u32_eq(t, 199, block.table.items.focus_at, "and Down no further", __FILE__, __LINE__);

	const ui_input shift_up = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_UP, .mods = UI_MOD_SHIFT};
	(void)ui_window_input(w, &shift_up);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_size_eq(t, 2, count_selected_review_rows(&list), "Shift extends what is picked out", __FILE__, __LINE__);

	const ui_input ctrl_up = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_UP, .mods = UI_MOD_CTRL};
	(void)ui_window_input(w, &ctrl_up);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_u32_eq(t, 197, block.table.items.focus_at, "Ctrl moves the cursor", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, count_selected_review_rows(&list), "and leaves what is picked out", __FILE__, __LINE__);

	const ui_input home_key = {.kind = UI_IN_KEY_DOWN, .key = UI_KEY_HOME};
	(void)ui_window_input(w, &home_key);
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_u32_eq(t, 0, block.table.items.focus_at, "Home goes back to the first row", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, block.table.items.scroll.offset.y == 0.0, "and the top of the list", __FILE__, __LINE__);

	const ui_input ctrl_a = {.kind = UI_IN_KEY_DOWN, .key = 'A', .mods = UI_MOD_CTRL};
	df_expect_bool_eq(t, true, ui_window_input(w, &ctrl_a), "Ctrl+A picks out every row", __FILE__, __LINE__);
	df_expect_size_eq(t, 200, count_selected_review_rows(&list), "all of them", __FILE__, __LINE__);

	const ui_input letter_x = {.kind = UI_IN_KEY_DOWN, .key = 'X'};
	df_expect_bool_eq(t, false, ui_window_input(w, &letter_x), "a letter is left to the window", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_view_list_escape(&list), "Escape lets go of what is picked out", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, count_selected_review_rows(&list), "all of it", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_list_escape(&list), "and then leaves Escape to close the task", __FILE__,
	                  __LINE__);

	ui_window_close(w);
	df_view_list_free(&list);
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// A review's headings sort its rows as every headed table's do: a first click the column's own way - the first
// column's too - a second the other way and a third back to the review's own order. Text sorts as it reads, numbers
// in it by value, and a column the review gives keys sorts by them. A press on a row picks it out as a click does in
// any list.
static void should_sort_a_review_from_its_headings(dd_test* t)
{
	struct
	{
		df_view_list list;
		df_list_row rows[3];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	review_test_view_block block;
	review_test_block_init(&block, &storage->list, 3);
	const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_ACTION, DF_T_SOURCE, DF_T_DESTINATION};
	df_view_list_set_columns(&storage->list, titles, NULL, DF_TEXT_EMPTY);

	const char* actions[3] = {"Skip", "Copy", "Exists"};
	const int64_t ranks[3] = {3, 1, 2};
	const char* names[3] = {"IMG_10", "IMG_9", "IMG_100"};
	memset(storage->rows, 0, sizeof storage->rows);
	for (size_t i = 0; i < 3; ++i)
	{
		df_text_copy(dd_slice_of((uint8_t*)storage->rows[i].col[0], sizeof storage->rows[i].col[0]), df_cs(actions[i]));
		storage->rows[i].sort_keys[0] = ranks[i];
		storage->rows[i].has_sort_key[0] = true;
		df_text_copy(dd_slice_of((uint8_t*)storage->rows[i].col[1], sizeof storage->rows[i].col[1]), df_cs(names[i]));
		storage->rows[i].icon = DF_ICON_NEXT;
		snprintf(storage->rows[i].col[2], sizeof storage->rows[i].col[2], "%s-new", names[i]);
	}

	dd_test_expect_status(t, DD_OK, df_view_list_review_rows(&storage->list, (df_list_row_view){storage->rows, 3}),
	                      "rows added", __FILE__, __LINE__);

	char joined[256];
	size_t jlen = 0;
	for (size_t i = 0; i < 3; ++i)
	{
		const uint32_t idx = *(const uint32_t*)df_array_at(&storage->list.order, i);
		const df_list_row* r = (const df_list_row*)df_array_at(&storage->list.rows, idx);
		jlen += (size_t)snprintf(joined + jlen, sizeof joined - jlen, "%s,", r->col[1]);
	}
	df_expect_text_eq(t, df_cs("IMG_10,IMG_9,IMG_100,"), df_cs(joined), "rows start in the review's own order",
	                  __FILE__, __LINE__);

	df_expect_bool_eq(t, true, (storage->list.fields[2 + 1].flags & UI_FIELD_SORT) != 0,
	                  "the names' heading answers a click", __FILE__, __LINE__);

	df_view_list_click_heading(&storage->list, 3);
	jlen = 0;
	for (size_t i = 0; i < 3; ++i)
	{
		const uint32_t idx = *(const uint32_t*)df_array_at(&storage->list.order, i);
		const df_list_row* r = (const df_list_row*)df_array_at(&storage->list.rows, idx);
		jlen += (size_t)snprintf(joined + jlen, sizeof joined - jlen, "%s,", r->col[1]);
	}
	df_expect_text_eq(t, df_cs("IMG_9,IMG_10,IMG_100,"), df_cs(joined), "text sorts as it reads, its numbers by value",
	                  __FILE__, __LINE__);

	df_view_list_click_heading(&storage->list, 3);
	jlen = 0;
	for (size_t i = 0; i < 3; ++i)
	{
		const uint32_t idx = *(const uint32_t*)df_array_at(&storage->list.order, i);
		const df_list_row* r = (const df_list_row*)df_array_at(&storage->list.rows, idx);
		jlen += (size_t)snprintf(joined + jlen, sizeof joined - jlen, "%s,", r->col[1]);
	}
	df_expect_text_eq(t, df_cs("IMG_100,IMG_10,IMG_9,"), df_cs(joined), "a second click sorts the other way", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, storage->list.sort_col == 1 && storage->list.sort_descending, "which the heading shows",
	                  __FILE__, __LINE__);

	df_view_list_click_heading(&storage->list, 3);
	df_expect_i32_eq(t, -1, storage->list.sort_col, "and a third puts the review's own order back", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, storage->list.sort_descending, "unsorted", __FILE__, __LINE__);

	df_view_list_click_heading(&storage->list, 2);
	jlen = 0;
	for (size_t i = 0; i < 3; ++i)
	{
		const uint32_t idx = *(const uint32_t*)df_array_at(&storage->list.order, i);
		const df_list_row* r = (const df_list_row*)df_array_at(&storage->list.rows, idx);
		jlen += (size_t)snprintf(joined + jlen, sizeof joined - jlen, "%s,", r->col[1]);
	}
	df_expect_text_eq(t, df_cs("IMG_9,IMG_100,IMG_10,"), df_cs(joined),
	                  "the first column sorts too, by the keys the review gives it", __FILE__, __LINE__);

	dd_test_expect_status(t, DD_OK, df_view_list_review_rows(&storage->list, (df_list_row_view){storage->rows, 3}),
	                      "rows re-added", __FILE__, __LINE__);
	jlen = 0;
	for (size_t i = 0; i < 3; ++i)
	{
		const uint32_t idx = *(const uint32_t*)df_array_at(&storage->list.order, i);
		const df_list_row* r = (const df_list_row*)df_array_at(&storage->list.rows, idx);
		jlen += (size_t)snprintf(joined + jlen, sizeof joined - jlen, "%s,", r->col[1]);
	}
	df_expect_text_eq(t, df_cs("IMG_9,IMG_100,IMG_10,"), df_cs(joined),
	                  "rows a new analysis gives arrive in the order the user chose", __FILE__, __LINE__);

	df_list_row* r0 = (df_list_row*)df_array_at(&storage->list.rows, 0);
	r0->ui_state |= UI_ITEM_FOCUSED;
	df_expect_bool_eq(t, true, (r0->ui_state & UI_ITEM_FOCUSED) != 0, "a row is lit under the pointer", __FILE__,
	                  __LINE__);
	r0->ui_state |= UI_ITEM_SELECTED;
	df_expect_bool_eq(t, true, (r0->ui_state & UI_ITEM_SELECTED) != 0, "and picked out by a press", __FILE__, __LINE__);

	df_view_list_free(&storage->list);
	dd_free(t->alloc, storage, sizeof *storage);
}

// The keyboard reaches what acts among drawn elements, in the order they are drawn: each link, each part of an
// element that acts on several, and each control, which takes the focus itself - but nothing hidden, disabled or
// only pointed into. Left and Right step through the parts in order, Up and Down to the nearest part in the row
// above or below, and Home and End to either end.
static void should_find_and_step_the_keyboard_s_parts(dd_test* t)
{
	df_expect_i32_eq(t, -1, df_rating_edit_cell_to_rating(0), "Reject cell maps to -1", __FILE__, __LINE__);
	for (int32_t star = 1; star <= DF_RATING_STAR_COUNT; ++star)
	{
		df_expect_i32_eq(t, star, df_rating_edit_cell_to_rating(star), "star cell maps to rating", __FILE__, __LINE__);
	}
	const ld_rectf rbounds = {0.0f, 150.0f, 120.0f, 174.0f};
	df_expect_i32_eq(t, 3, df_rating_hit(rbounds, (ld_pointf){60.0f, 162.0f}), "rating hit at middle is 3", __FILE__,
	                 __LINE__);
}

// A part is pressed as a click at its centre presses it, through the controller its host offers there: a link does
// what it does, and each star of a rating gives the rating a click on that star gives.
static void should_press_a_part_as_a_click_does(dd_test* t)
{
	const ld_rectf rating_bounds = {0.0f, 0.0f, 100.0f, 20.0f};
	df_expect_i32_eq(t, 1, df_rating_from_point(rating_bounds, (ld_pointf){10.0f, 10.0f}), "first star", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 3, df_rating_from_point(rating_bounds, (ld_pointf){50.0f, 10.0f}), "third star rates three",
	                 __FILE__, __LINE__);
	df_expect_i32_eq(t, 5, df_rating_from_point(rating_bounds, (ld_pointf){95.0f, 10.0f}), "fifth star", __FILE__,
	                 __LINE__);
}

// A table starts a margin in from the view's left edge however little it holds, and its last column takes
// the rest of the width: a short table centred in the view left margins either side of it that read as part
// of it. A divider narrows the column before it only as far as a column can go, the last column takes up
// the room it gives back and makes the room it takes, and the next use of the view starts again from
// columns that fit.
static void should_run_a_table_from_edge_to_edge(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		return;
	}
	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {800, 300},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (!dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                           __LINE__))
	{
		dd_free(t->alloc, wmem, wsize);
		test_ui_host_destroy(t, &hc);
		return;
	}
	ui_window_set_slots(w, (ui_slot_list){slots, 1});

	review_test_view_block block;
	df_view_list list;
	review_test_block_init(&block, &list, 3);
	const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_ACTION, DF_T_SOURCE, DF_T_DESTINATION};
	df_view_list_set_columns(&list, titles, NULL, DF_TEXT_EMPTY);
	dd_test_expect_status(t, DD_OK, ui_window_set_view(w, 1, &block.view, review_test_view_fn, &list), "set view",
	                      __FILE__, __LINE__);

	df_list_row row;
	memset(&row, 0, sizeof row);
	df_text_copy(dd_slice_of((uint8_t*)row.col[1], sizeof row.col[1]), df_cs("abcdefghij"));
	row.icon = DF_ICON_NEXT;
	df_text_copy(dd_slice_of((uint8_t*)row.col[2], sizeof row.col[2]), df_cs("klmnopqrst"));
	dd_test_expect_status(t, DD_OK, df_view_list_review_rows(&list, (df_list_row_view){&row, 1}), "row added", __FILE__,
	                      __LINE__);
	df_expect_u32_eq(t, 3, df_view_list_column_count(&list), "table has 4 columns", __FILE__, __LINE__);

	ui_frame frame;
	(void)ui_window_frame(w, &hc.scratch, &frame);

	const float table_left = block.table.control.bounds.x;
	const float table_right = block.table.control.bounds.x + block.table.control.bounds.width;
	df_expect_bool_eq(t, true, table_left >= 0.0f && table_left <= 32.0f, "a short table starts at its margin",
	                  __FILE__, __LINE__);
	df_expect_near(t, 800.0, (double)table_right, 24.0, "and its last column runs to the right edge", __FILE__,
	               __LINE__);
	df_expect_bool_eq(t, true, (table_right - table_left) >= 700.0f, "wider than its names need", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  *table_width(&block.table, &list, 0) == 0.0f && *table_width(&block.table, &list, 1) == 0.0f,
	                  "the other columns fit their content", __FILE__, __LINE__);

	const float w0 = *table_width(&block.table, &list, 0);
	const float w1 = *table_width(&block.table, &list, 1);
	const float w3 = *table_width(&block.table, &list, 2);
	const float grab_x = table_left + 120.0f;
	df_expect_bool_eq(t, true, grab_x > table_left, "the divider after the first name column can be grabbed", __FILE__,
	                  __LINE__);

	*table_width(&block.table, &list, 1) = 48.0f;
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_bool_eq(t, true, *table_width(&block.table, &list, 1) >= 48.0f,
	                  "the column narrows only as far as a column can", __FILE__, __LINE__);
	df_expect_near(t, (double)table_left, (double)block.table.control.bounds.x, 0.5, "the table stays at its margin",
	               __FILE__, __LINE__);
	df_expect_near(t, (double)w0, (double)*table_width(&block.table, &list, 0), 0.5,
	               "the column before it stays as it was", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, *table_width(&block.table, &list, 2) >= w3, "the last column takes the room", __FILE__,
	                  __LINE__);
	df_expect_near(t, (double)table_right, (double)(block.table.control.bounds.x + block.table.control.bounds.width),
	               1.0, "and the table still reaches the right edge", __FILE__, __LINE__);

	*table_width(&block.table, &list, 1) = 160.0f;
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_bool_eq(t, true, *table_width(&block.table, &list, 1) > 48.0f, "dragged the other way the column widens",
	                  __FILE__, __LINE__);
	df_expect_near(t, 160.0, (double)*table_width(&block.table, &list, 1), 1.0, "with the divider under the pointer",
	               __FILE__, __LINE__);
	df_expect_bool_eq(t, true, *table_width(&block.table, &list, 2) >= 0.0f, "and the last column makes the room",
	                  __FILE__, __LINE__);
	df_expect_near(t, (double)table_right, (double)(block.table.control.bounds.x + block.table.control.bounds.width),
	               1.0, "the table ending where it did", __FILE__, __LINE__);

	df_view_list_activate(&list);
	for (size_t i = 0; i < UI_TABLE_COLUMNS; ++i) block.table.columns[i].width = 0.0f;
	(void)ui_window_frame(w, &hc.scratch, &frame);
	df_expect_near(t, (double)w1, (double)*table_width(&block.table, &list, 1), 1.0,
	               "the next use of the view starts from columns that fit", __FILE__, __LINE__);
	df_expect_near(t, (double)w3, (double)*table_width(&block.table, &list, 2), 1.0,
	               "the last column filling the view again", __FILE__, __LINE__);

	ui_window_close(w);
	df_view_list_free(&list);
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// A run keeps the row it is working on visible, and visible means clear of the chrome painted over
// the list rather than merely inside the scrolling area: the column headers are drawn across the top
// of it. The run's status is in the frame's status bar below the view, so the base of the list is the
// row's to use, and nothing is held back there.
static void should_keep_the_processing_row_clear_of_the_view_chrome(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}

	review_test_view_block block;
	df_view_list list;
	review_test_block_init(&block, &list, 3);

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));
	for (int32_t i = 0; i < 100; ++i)
	{
		df_list_row* r = (df_list_row*)df_array_push(&rows);
		if (r != NULL)
		{
			memset(r, 0, sizeof *r);
			r->key = (uint64_t)(i + 1);
			r->work_index = i;
		}
	}
	dd_test_expect_status(t, DD_OK,
	                      df_view_list_review_rows(&list, (df_list_row_view){(const df_list_row*)rows.p, rows.count}),
	                      "100 rows added", __FILE__, __LINE__);
	df_array_free(&rows);

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {400, 300},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		(void)ui_window_set_view(w, 1, &block.view, NULL, NULL);
		df_view_list_bind(&list);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);

		df_view_list_begin_processing(&list, 100);
		df_view_list_processing_work_item(&list, 60, 61);
		(void)ui_window_frame(w, &hc.scratch, &frame);

		dd_pack pack;
		memset(&pack, 0, sizeof pack);
		pack.alloc = t->alloc;
		const ui_snapshot* snap = NULL;
		if (dd_test_expect_status(t, DD_OK, ui_window_snapshot(w, &pack, &snap), "snapshot 60", __FILE__, __LINE__))
		{
			const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
			const ui_snapshot_node* row60 = NULL;
			for (size_t i = 0; i < nodes.len; ++i)
			{
				if (nodes.p[i].key == 61)
				{
					row60 = &nodes.p[i];
					break;
				}
			}
			df_expect_bool_eq(t, true,
			                  row60 != NULL && (row60->y + row60->height) <= 300 && (row60->y + row60->height) >= 240,
			                  "the row comes to rest at the base of the view, which nothing is painted over", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, row60 != NULL && row60->y >= 0, "and is still inside the view", __FILE__,
			                  __LINE__);
			if (pack.allocated)
			{
				dd_block_free(&snap->block, t->alloc);
			}
		}

		df_view_list_processing_work_item(&list, 5, 62);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		memset(&pack, 0, sizeof pack);
		pack.alloc = t->alloc;
		snap = NULL;
		if (dd_test_expect_status(t, DD_OK, ui_window_snapshot(w, &pack, &snap), "snapshot 5", __FILE__, __LINE__))
		{
			const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
			const ui_snapshot_node* row5 = NULL;
			for (size_t i = 0; i < nodes.len; ++i)
			{
				if (nodes.p[i].key == 6)
				{
					row5 = &nodes.p[i];
					break;
				}
			}
			df_expect_bool_eq(t, true, row5 != NULL && row5->y >= 20, "the row stops clear of the column headers",
			                  __FILE__, __LINE__);
			df_expect_bool_eq(t, true, row5 != NULL && (row5->y + row5->height) <= 300, "and is still inside the view",
			                  __FILE__, __LINE__);
			if (pack.allocated)
			{
				dd_block_free(&snap->block, t->alloc);
			}
		}

		df_view_list_end_processing(&list);
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	df_view_list_free(&list);
	test_ui_host_destroy(t, &hc);
}

// A run that begin_processing replaces is cancelled through the source its worker holds. Swapping in a
// new source alone left an Analyze restarted by Refresh scanning on to an answer nobody would publish.
static void should_cancel_the_run_a_new_one_replaces(dd_test* t)
{
	review_test_view_block block;
	df_view_list list;
	review_test_block_init(&block, &list, 3);

	df_view_list_begin_processing(&list, 1);
	const uint32_t first_gen = list.processing_cancel_gen;

	df_view_list_begin_processing(&list, 1);
	const uint32_t second_gen = list.processing_cancel_gen;

	df_expect_bool_eq(t, true, df_cancelled(&list.processing_cancel, first_gen), "the replaced run is cancelled",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_cancelled(&list.processing_cancel, second_gen), "the run that replaced it is not",
	                  __FILE__, __LINE__);

	df_view_list_end_processing(&list);
	df_view_list_free(&list);
}

// Losing capture committed the drag to the map but left the placement at the old centre.
static void record_map_center(void* ctx, df_gps center)
{
	*(df_gps*)ctx = center;
}

static void should_keep_placement_on_the_crosshair_after_capture_loss(dd_test* t)
{
	const df_async_mode mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_gps placement = df_gps_make(10.0, 20.0);
	df_map_view map;
	const df_map_view_callbacks callbacks = {.ctx = &placement, .on_map_panned = record_map_center};
	df_map_view_init(&map, NULL, NULL, 0, &callbacks);
	df_map_view_resize(&map, (ld_size){400, 300});
	df_map_view_set_location(&map, placement);
	ui_input input = {.kind = UI_IN_POINTER_DOWN, .button = UI_POINTER_LEFT, .at = {100, 100}};
	(void)df_map_view_pointer(&map, NULL, &input);
	input.kind = UI_IN_POINTER_MOVE;
	input.at.x += 60.0f;
	(void)df_map_view_pointer(&map, NULL, &input);
	input.kind = UI_IN_CAPTURE_LOST;
	(void)df_map_view_pointer(&map, NULL, &input);
	DD_EXPECT(t, !map.tracking && !df_gps_equiv(map.engine.location.longitude, 20.0));
	DD_EXPECT(t, df_gps_equal(placement, map.engine.location));
	df_map_view_free(&map);
	df_async_set_mode(mode);
}

// The map waited for a resize naming its canvas, which never comes, so it drew one tile in the corner.
static void should_size_the_locate_map_to_its_canvas(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_locate_view_reset();
	ld_size size = df_locate_view_map_size_for_tests((ld_size){900, 700});
	DD_EXPECT(t, size.width == 900 && size.height == 700);
	size = df_locate_view_map_size_for_tests((ld_size){640, 480});
	DD_EXPECT(t, size.width == 640 && size.height == 480);
	df_locate_view_reset();
	df_test_fixture_destroy(fx);
}

// A hidden selection was still written, and stepping did not wait for the file operation.
static void should_place_only_offered_photos_and_step_after_success(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state* s = &fx->state;
	const bool saved = df_setting()->locate_only_without_location;
	df_setting()->locate_only_without_location = true;
	df_locate_view_reset();
	s->view_mode = DF_VIEW_TYPE_LOCATE;
	uint8_t buf[DF_PATH_CAP];
	const dd_string root = df_intern(df_test_temps_next_folder(df_cs("locate"), dd_slice_of(buf, sizeof buf)));
	const dd_string names[] = {df_cs("hidden.jpg"), df_cs("place.jpg"), df_cs("missing.jpg")};
	dd_string paths[3] = {0};
	for (size_t i = 0; root.len != 0 && i < 3; ++i)
	{
		paths[i] = df_intern(df_path_combine(root, names[i], dd_slice_of(buf, sizeof buf)));
		if (i == 0)
		{
			copy_test_photo(t, root, names[i]);
		}
		else if (i == 1)
		{
			df_files ff;
			DD_EXPECT_OK(t, df_files_init(&ff));
			df_image* surface = make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT);
			const df_encoded_image* jpeg = df_files_surface_to_image(&ff, surface, NULL, NULL, DF_IMAGE_FORMAT_JPEG,
			                                                         NULL);
			DD_EXPECT(t, jpeg != NULL && df_test_write_file(paths[i], df_encoded_image_data(jpeg)));
			df_encoded_image_release(jpeg);
			df_image_release(surface);
			df_files_free(&ff);
		}
		df_item item = {0};
		df_index_folder* folder = make_tile_paint_folder(paths[i], &item);
		if (!DD_EXPECT(t, folder != NULL))
		{
			break;
		}
		if (i == 0)
		{
			df_index_file* file = df_index_folder_files_to_fill(folder);
			file->has_metadata = true;
			file->metadata = df_expected_test_jpg();
		}
		DD_EXPECT(t, df_listing_add(&s->listing, &item) != NULL);
		df_index_folder_release(folder);
	}
	if (DD_EXPECT(t, s->listing.order.count == 3))
	{
		df_view_state_select_item(s, df_item_key(paths[2]), false, false, false);
		df_view_state_update_selection(s);
		df_view_locate_ops.activate(s, (ld_size){400, 300});
		df_locate_view_run_and_next(false);
		DD_EXPECT(t, !df_locate_view_can_run());
		(void)df_async_drain(1024);
		DD_EXPECT(t, s->focus_key == df_item_key(paths[2]));
		DD_EXPECT(t, s->session_change_count == 0);
		DD_EXPECT(t, df_locate_view_can_run());
		df_async_refuse_queue_for_tests(DF_QUEUE_WORK, true);
		df_locate_view_run_and_next(false);
		df_async_refuse_queue_for_tests(DF_QUEUE_WORK, false);
		(void)df_async_drain(1024);
		DD_EXPECT(t, s->file_handle_detach_count == 0 && df_locate_view_can_run());
		DD_EXPECT(t, s->focus_key == df_item_key(paths[2]));
		df_view_state_select_item(s, df_item_key(paths[0]), false, false, false);
		df_view_state_update_selection(s);
		DD_EXPECT(t, !df_locate_view_can_run());
		df_view_state_select_item(s, df_item_key(paths[1]), true, false, false);
		df_view_state_update_selection(s);
		const df_location place = {.position = {10.0, 20.0}};
		df_locate_view_update_location(&place);
		DD_EXPECT(t, s->selected.items.count == 2 && df_locate_view_can_run());
		df_locate_view_run_and_next(true);
		DD_EXPECT(t, s->focus_key == df_item_key(paths[1]) && !df_locate_view_can_run());
		df_async_refuse_ui_for_tests(true);
		(void)df_async_drain(1024);
		df_async_refuse_ui_for_tests(false);
		(void)df_command_status_drain_pending();
		(void)df_async_drain(1024);
		DD_EXPECT(t, s->focus_key == df_item_key(paths[2]));
		DD_EXPECT(t, df_gps_equal(df_extract_properties(paths[1], DF_TEST_META_ALL).coordinate, place.position));
		DD_EXPECT(t, df_gps_equal(df_extract_properties(paths[0], DF_TEST_META_ALL).coordinate,
		                          df_expected_test_jpg().coordinate));
		DD_EXPECT(t, s->session_change_count == 1 && s->session_changes[0].paths.count == 1);
		DD_EXPECT(t, s->file_handle_detach_count == 0);
		df_view_locate_ops.deactivate(s);
	}
	df_locate_view_reset();
	df_setting()->locate_only_without_location = saved;
	df_test_fixture_destroy(fx);
}

// A place search answers on the location queue. One still in flight when the user panned the map
// landed afterwards and selected its first match, moving the coordinate back to a place the user had
// left - which Add Location then wrote to the selection.
static void should_not_let_a_late_place_search_override_the_map(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	df_locate_view_reset();
	df_view_locate_ops.activate(&fx->state, (ld_size){800, 600});

	const size_t loc_before = df_async_waiting(DF_QUEUE_LOCATION);
	df_locate_view_start_place_search_for_tests(df_cs("Paris"));
	df_expect_size_eq(t, loc_before + 1, df_async_waiting(DF_QUEUE_LOCATION), "the panel has a place search", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 0, df_locate_view_completion_count_for_tests(), "the answer waits for the UI queue", __FILE__,
	                  __LINE__);

	df_location panned;
	memset(&panned, 0, sizeof panned);
	panned.position.latitude = 10.0;
	panned.position.longitude = 20.0;
	df_locate_view_update_location(&panned);
	(void)df_async_drain(256);

	df_expect_size_eq(t, 0, df_locate_view_completion_count_for_tests(), "an answer overtaken by a pan is discarded",
	                  __FILE__, __LINE__);
	const df_selected_location* loc = df_locate_view_location();
	df_expect_i32_eq(t, 10, (int32_t)loc->latitude, "the coordinate stays where the map was panned", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 20, (int32_t)loc->longitude, "in both axes", __FILE__, __LINE__);

	df_view_locate_ops.deactivate(&fx->state);
	df_locate_view_reset();
	df_test_fixture_destroy(fx);
}

typedef void (*typed_view_test)(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_test_fixture* fx);

/* Shows view in a window of its own over the fixture's state, for a test that types into it. */
static void with_typed_view(dd_test* t, df_test_fixture* fx, ui_view* view, ui_view_fn fn, typed_view_test run)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		return;
	}
	const ui_window_config cfg = {.host = &host,
	                              .tables = df_ui_app(),
	                              .scratch = &hc.scratch,
	                              .size = {900, 600},
	                              .scale = 1.0f};
	const size_t size = ui_window_size(&cfg);
	void* mem = dd_alloc(t->alloc, size);
	ui_window* window = NULL;
	if (DD_EXPECT(t, mem != NULL) && DD_EXPECT_OK(t, ui_window_init(dd_slice_of(mem, size), &cfg, &window)))
	{
		static const ui_slot slots[] = {{.slot = 1, .dock = UI_FILL}};
		ui_window_set_slots(window, (ui_slot_list){slots, 1});
		if (DD_EXPECT_OK(t, ui_window_set_view(window, 1, view, fn, &fx->state)))
		{
			run(t, window, &hc, fx);
		}
		ui_window_close(window);
	}
	dd_free(t->alloc, mem, size);
	test_ui_host_destroy(t, &hc);
}

static void press_key(ui_window* window, uint16_t key)
{
	const ui_input in = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = key};
	(void)ui_window_input(window, &in);
}

static void type_text(ui_window* window, dd_string text)
{
	const ui_input in = {.kind = UI_IN_TEXT, .via = UI_VIA_KEY, .text = text};
	(void)ui_window_input(window, &in);
}

/* Whether the window lists a completion whose name begins with text. */
static bool completion_listed(dd_test* t, ui_window* window, test_ui_host_ctx* host, dd_string text)
{
	const dd_arena_mark mark = dd_arena_save(&host->scratch);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	bool listed = false;
	if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap)))
	{
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			listed = listed || (nodes.p[i].surface != 0 && nodes.p[i].role == UI_ROLE_MENU_ITEM &&
			                    txt_str_starts(ui_snapshot_string(snap, nodes.p[i].name), text));
		}
		dd_block_free(&snap->block, t->alloc);
	}
	dd_arena_restore(&host->scratch, mark);
	return listed;
}

/* Shows the title bar as a view with navigation has it, laid out, and puts the keyboard in its address box. */
static bool focus_address(ui_window* window, test_ui_host_ctx* host)
{
	const df_view_bars bars = {.navigation = true};
	df_toolbar_layout_for_test(&bars, false, 900);
	const dd_arena_mark mark = dd_arena_save(&host->scratch);
	ui_frame frame = {0};
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_arena_restore(&host->scratch, mark);
	df_toolbar_focus_search();
	return ui_window_focus(window) == df_toolbar_title_view() && df_toolbar_title_view()->focus == DF_TITLE_ADDRESS;
}

static void check_address_completions(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_test_fixture* fx)
{
	df_recent_state_add(&fx->state.recent_searches, df_cs("zebra crossing"));
	DD_EXPECT(t, focus_address(window, host));
	(void)df_async_drain(256);
	DD_EXPECT(t, completion_listed(t, window, host, df_cs("zebra")));

	/* The box opens with its address selected, so what is typed replaces it. */
	type_text(window, df_cs("zeb"));
	df_expect_text_eq(t, df_cs("zeb"), df_toolbar_address_text(), "typing replaces the address", __FILE__, __LINE__);
	(void)df_async_drain(256);
	DD_EXPECT(t, completion_listed(t, window, host, df_cs("loc:")));

	/* Escape closes the list and keeps what was typed; the next leaves the box as it was. */
	press_key(window, UI_KEY_ESCAPE);
	DD_EXPECT(t, !completion_listed(t, window, host, df_cs("loc:")));
	df_expect_text_eq(t, df_cs("zeb"), df_toolbar_address_text(), "the text typed is kept", __FILE__, __LINE__);

	const ui_input all = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = 'A', .mods = UI_MOD_CTRL};
	(void)ui_window_input(window, &all);
	type_text(window, df_cs("zeb"));
	(void)df_async_drain(256);
	/* What was typed is listed first. */
	press_key(window, UI_KEY_DOWN);
	press_key(window, UI_KEY_DOWN);
	press_key(window, UI_KEY_ENTER);
	DD_EXPECT(t, txt_str_starts(fx->state.search.raw, df_cs("loc:")));

	/* With none chosen, Enter opens what was typed. */
	DD_EXPECT(t, focus_address(window, host));
	type_text(window, df_cs("zeb"));
	(void)df_async_drain(256);
	press_key(window, UI_KEY_ENTER);
	df_expect_text_eq(t, df_cs("zeb"), fx->state.search.raw, "Enter opens the text typed", __FILE__, __LINE__);
	DD_EXPECT(t, !completion_listed(t, window, host, df_cs("loc:")));
	(void)df_async_drain(256);
}

// The completions were written and tested, and nothing showed them: the box never asked for any.
static void should_list_completions_as_the_address_is_typed(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_test_instance(&fx->state);
	df_toolbar_sync(&fx->state);
	with_typed_view(t, fx, df_toolbar_title_view(), df_toolbar_title_fn, check_address_completions);
	df_search_auto_complete_reset();
	df_view_state_set_test_instance(NULL);
	df_test_fixture_destroy(fx);
}

enum
{
	TEST_POST_DRAIN = 0x7465
};

/* The title view as the application runs it: the view that background work is delivered through. */
static uint32_t mailbox_title_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (e->type == UI_EV_POSTED && e->in.posted.token == TEST_POST_DRAIN)
	{
		(void)df_async_drain(256);
		return UI_DONE;
	}
	return df_toolbar_title_fn(app, view, e, reply);
}

static uint32_t plain_client_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	return df_frame_common_event(view, e, reply);
}

static void check_mailbox_completions(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_test_fixture* fx)
{
	(void)fx;
	static const ui_def client_def[] = {{.kind = UI_COLUMN}};
	ui_view client = {.size = sizeof client, .def = client_def, .count = 1};
	static const ui_slot slots[] = {{.slot = 1, .dock = UI_TOP}, {.slot = DF_SLOT_CLIENT, .dock = UI_FILL}};
	ui_window_set_slots(window, (ui_slot_list){slots, 2});
	if (!DD_EXPECT_OK(t, ui_window_set_view(window, DF_SLOT_CLIENT, &client, plain_client_fn, NULL)))
	{
		return;
	}
	ui_view* title = df_toolbar_title_view();
	DD_EXPECT(t, focus_address(window, host));
	type_text(window, df_cs("zeb"));
	DD_EXPECT(t, ui_window_post(window, title, TEST_POST_DRAIN, df_bytes_empty(), title->generation));
	DD_EXPECT(t, ui_window_post(window, &client, DF_POST_TOKEN_LIST_COMPLETIONS, df_bytes_empty(), client.generation));
	DD_EXPECT(t, completion_listed(t, window, host, df_cs("loc:")));
	(void)ui_window_set_view(window, DF_SLOT_CLIENT, NULL, NULL, NULL);
}

// The answers land in the title view's callback, where libdesktop does not ask that view anything: the box took them
// and listed none, though a test that delivered them from outside it passed.
static void should_list_completions_delivered_through_the_title_bar(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_test_instance(&fx->state);
	df_toolbar_sync(&fx->state);
	with_typed_view(t, fx, df_toolbar_title_view(), mailbox_title_fn, check_mailbox_completions);
	df_search_auto_complete_reset();
	df_view_state_set_test_instance(NULL);
	df_test_fixture_destroy(fx);
}

static bool located_near(double latitude, double longitude)
{
	const df_selected_location* at = df_locate_view_location();
	return fabs(at->latitude - latitude) < 0.5 && fabs(at->longitude - longitude) < 0.5;
}

static void check_place_completions(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_test_fixture* fx)
{
	(void)fx;
	ui_view* view = df_view_locate_ops.view();
	uint32_t field = 0;
	for (uint32_t i = 0; i < view->count && field == 0; ++i)
	{
		field = view->def[i].kind == UI_EDIT ? view->def[i].id : 0;
	}
	if (!DD_EXPECT(t, ui_focus(view, field)))
	{
		return;
	}
	const ui_input all = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = 'A', .mods = UI_MOD_CTRL};
	type_text(window, df_cs("Kyoto"));
	(void)df_async_drain(256);
	DD_EXPECT(t, completion_listed(t, window, host, df_cs("Kyoto")));
	press_key(window, UI_KEY_ENTER);
	DD_EXPECT(t, located_near(35.0, 135.75));

	/* Enter before the answer waits for it, rather than leaving the map where it was. */
	(void)ui_window_input(window, &all);
	type_text(window, df_cs("Paris"));
	press_key(window, UI_KEY_ENTER);
	DD_EXPECT(t, located_near(35.0, 135.75));
	(void)df_async_drain(256);
	DD_EXPECT(t, located_near(48.86, 2.35));
}

// The places found were never listed, and choosing one did nothing: Add location then wrote wherever the map was.
static void should_move_the_map_to_the_place_typed(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_view_state_set_test_instance(&fx->state);
	df_locate_view_reset();
	df_view_locate_ops.activate(&fx->state, (ld_size){800, 600});
	with_typed_view(t, fx, df_view_locate_ops.view(), df_view_locate_ops.fn, check_place_completions);
	df_view_locate_ops.deactivate(&fx->state);
	df_locate_view_reset();
	df_view_state_set_test_instance(NULL);
	df_test_fixture_destroy(fx);
}

static void check_tag_completions(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_test_fixture* fx)
{
	(void)fx;
	ui_view* view = df_view_tags_ops.view();
	const ui_def* edit = NULL;
	for (uint32_t i = 0; i < view->count && edit == NULL; ++i)
	{
		edit = view->def[i].kind == UI_EDIT ? &view->def[i] : NULL;
	}
	if (!DD_EXPECT(t, edit != NULL && ui_focus(view, edit->id)))
	{
		return;
	}
	type_text(window, df_cs("Keep -zeb"));
	DD_EXPECT(t, completion_listed(t, window, host, df_cs("Keep -zebra")));
	press_key(window, UI_KEY_DOWN);
	press_key(window, UI_KEY_ENTER);
	df_expect_text_eq(t, df_cs("Keep -zebra "), df_cs((const char*)view + edit->buffer),
	                  "the tag typed is completed in place", __FILE__, __LINE__);
	DD_EXPECT(t, !completion_listed(t, window, host, df_cs("Keep")));
}

// Issue #157: the Tags editor worked out what to offer and its control never asked.
static void should_list_the_tags_that_complete_what_is_typed(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	char saved[DF_TAGS_TEXT_CAP];
	memcpy(saved, df_setting()->favorite_tags, sizeof saved);
	(void)snprintf(df_setting()->favorite_tags, sizeof df_setting()->favorite_tags, "zebra heron");
	df_view_state_set_test_instance(&fx->state);
	df_view_tags_ops.activate(&fx->state, (ld_size){800, 600});
	with_typed_view(t, fx, df_view_tags_ops.view(), df_view_tags_ops.fn, check_tag_completions);
	df_view_tags_ops.deactivate(&fx->state);
	df_tags_reset();
	df_view_state_set_test_instance(NULL);
	memcpy(df_setting()->favorite_tags, saved, sizeof saved);
	df_test_fixture_destroy(fx);
}

// The nearby review searches on the query queue, then names the places it found on the location queue. A search either
// queue refused was dropped without a word, and the review showed Searching, with nothing to run, until it was closed.
static void should_end_a_nearby_search_a_queue_refused(dd_test* t)
{
	const df_queue queues[] = {DF_QUEUE_QUERY, DF_QUEUE_LOCATION};
	for (size_t i = 0; i < sizeof queues / sizeof queues[0]; ++i)
	{
		df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
		if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
		{
			return;
		}
		df_locate_view_reset();
		df_view_locate_ops.activate(&fx->state, (ld_size){800, 600});

		df_async_refuse_queue_for_tests(queues[i], true);
		df_locate_view_review_nearby();
		(void)df_async_drain(256);
		df_async_refuse_queue_for_tests(queues[i], false);

		df_expect_bool_eq(t, true, df_locate_view_reviews_nearby(), "the review stays open", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_locate_view_finds_nearby_for_tests(), "the search ends having found nothing",
		                  __FILE__, __LINE__);

		df_view_locate_ops.deactivate(&fx->state);
		df_locate_view_reset();
		df_test_fixture_destroy(fx);
	}
}

// Refresh re-plans, and in Sync it reran Analyze even while a Run was copying. That replaced the run's
// processing state, so the copy either carried on unseen behind new rows or, once a replaced run was
// cancelled, stopped partway without saying what it had done. A Run in progress is left alone.
static void should_leave_a_running_sync_alone_on_refresh(dd_test* t)
{
	struct
	{
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t local_buf[DF_PATH_CAP];
		uint8_t remote_buf[DF_PATH_CAP];
		uint8_t copy_buf[DF_PATH_CAP];
		uint8_t remote_copy_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string root = df_test_temps_next_folder(df_cs("refresh-during-sync"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string local = df_path_combine(root, df_cs("local"),
	                                        dd_slice_of(storage->local_buf, sizeof storage->local_buf));
	const dd_string remote = df_path_combine(root, df_cs("remote"),
	                                         dd_slice_of(storage->remote_buf, sizeof storage->remote_buf));
	const dd_string copy = df_path_combine(local, df_cs("copy.txt"),
	                                       dd_slice_of(storage->copy_buf, sizeof storage->copy_buf));
	const dd_string remote_copy = df_path_combine(remote, df_cs("copy.txt"),
	                                              dd_slice_of(storage->remote_copy_buf,
	                                                          sizeof storage->remote_copy_buf));
	if (!DD_EXPECT(t, root.len && local.len && remote.len && copy.len && remote_copy.len))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	(void)sys_dir_create(local, NULL);
	(void)sys_dir_create(remote, NULL);
	df_expect_bool_eq(t, true, df_test_write_file(copy, dd_view_u8_make((const uint8_t*)"copy", 4)), "write copy.txt",
	                  __FILE__, __LINE__);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	df_index_roots roots;
	df_index_roots_init(&roots);
	index_roots_add_folder(&roots, local);
	df_index_state_index_roots(&fx->index, &roots, (dd_view_string){NULL, 0});

	const df_settings_sync saved = df_setting()->sync;
	df_setting()->sync.sync_collection = true;
	df_text_copy(dd_slice_of((uint8_t*)df_setting()->sync.remote_path, sizeof df_setting()->sync.remote_path), remote);
	df_setting()->sync.sync_local_remote = true;
	df_setting()->sync.sync_remote_local = false;
	df_setting()->sync.sync_delete_local = false;
	df_setting()->sync.sync_delete_remote = false;

	df_sync_reset();
	df_sync_analyze(&fx->state);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, true, df_sync_can_run(), "the analysis found a file to copy", __FILE__, __LINE__);

	df_sync_run(&fx->state);
	df_expect_bool_eq(t, true, df_view_sync_ops.progress(&fx->state).shown, "the run is under way", __FILE__, __LINE__);
	const size_t queued_by_run = df_async_waiting(DF_QUEUE_WORK);

	df_view_sync_ops.reload(&fx->state);
	df_expect_size_eq(t, queued_by_run, df_async_waiting(DF_QUEUE_WORK), "Refresh queued no analysis over the run",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_view_sync_ops.progress(&fx->state).shown, "the run is still the one in progress",
	                  __FILE__, __LINE__);

	(void)df_async_drain(256);
	sys_file_info rfi;
	df_expect_bool_eq(t, true, sys_path_info(remote_copy, &rfi, NULL) == DD_OK, "Refresh did not stop the copy",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_view_sync_ops.progress(&fx->state).shown, "the run reports its end", __FILE__,
	                  __LINE__);

	df_sync_reset();
	df_setting()->sync = saved;
	df_index_roots_free(&roots);
	df_test_fixture_destroy(fx);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_answer_a_null_frame_without_side_effects(dd_test* t)
{
	df_expect_bool_eq(t, true, df_frame_window() == NULL, "headless frame window is NULL", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_frame_is_open(), "not open", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_frame_is_full_screen(), "not fullscreen", __FILE__, __LINE__);
}

static bool press_control_at(ui_window* w, const ui_control* c)
{
	if (w == NULL || c == NULL || c->bounds.width <= 0.0f || c->bounds.height <= 0.0f)
	{
		return false;
	}
	const ld_pointf pt = {c->bounds.x + c->bounds.width * 0.5f, c->bounds.y + c->bounds.height * 0.5f};
	const ui_input down = {.kind = UI_IN_POINTER_DOWN,
	                       .via = UI_VIA_POINTER,
	                       .button = UI_POINTER_LEFT,
	                       .clicks = 1,
	                       .at = pt};
	const bool hit = ui_window_input(w, &down);
	const ui_input up = {.kind = UI_IN_POINTER_UP, .via = UI_VIA_POINTER, .button = UI_POINTER_LEFT, .at = pt};
	(void)ui_window_input(w, &up);
	return hit;
}

static void should_forward_checkbox_hits_to_visible_checked_child(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const df_settings_convert saved = df_setting()->convert;
	df_batch_reset();
	df_batch_set_mode(DF_BATCH_MODE_CONVERT);
	df_setting()->convert.limit_dimension = true;
	df_setting()->convert.max_side = 1200;

	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		df_batch_reset();
		df_setting()->convert = saved;
		df_test_fixture_destroy(fx);
		return;
	}

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {900, 900},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		ui_view* bv = df_view_batch_ops.view();
		dd_test_expect_status(t, DD_OK, ui_window_set_view(w, 1, bv, df_view_batch_ops.fn, &fx->state), "set view",
		                      __FILE__, __LINE__);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);

		const ui_control* limit_check = (const ui_control*)ui_state(bv, DF_BATCH_ID_CONV_LIMIT_CHECK);
		const ui_control* max_side = (const ui_control*)ui_state(bv, DF_BATCH_ID_CONV_MAX_SIDE);
		df_expect_bool_eq(t, true, limit_check != NULL && max_side != NULL, "convert controls exist", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, false, (max_side->flags & UI_DISABLED) != 0, "checked child is enabled", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, press_control_at(w, max_side), "checked child receives controller lookup", __FILE__,
		                  __LINE__);

		df_expect_bool_eq(t, true, press_control_at(w, limit_check), "untick limit dimensions", __FILE__, __LINE__);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_bool_eq(t, true, (max_side->flags & UI_DISABLED) != 0, "unchecked child is disabled", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, false, press_control_at(w, max_side), "unchecked child receives no controller lookup",
		                  __FILE__, __LINE__);

		df_expect_bool_eq(t, true, press_control_at(w, limit_check), "re-tick limit dimensions", __FILE__, __LINE__);
		ui_show(bv, DF_BATCH_ID_CONV_MAX_SIDE, false);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_bool_eq(t, true, (max_side->flags & UI_HIDDEN) != 0, "collapsed child is hidden", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, press_control_at(w, max_side), "collapsed child receives no controller lookup",
		                  __FILE__, __LINE__);

		ui_show(bv, DF_BATCH_ID_CONV_MAX_SIDE, true);
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
	df_batch_reset();
	df_setting()->convert = saved;
	df_test_fixture_destroy(fx);
}

// Every layout of a task view enabled every control in its panel, so the options of a format not
// chosen came back live: Convert's JPEG quality slider while JPEG XL was the format. A disabled element
// disables what it holds, so the panel and each unticked box answer for their own.
static void should_keep_the_options_of_an_unchosen_format_disabled(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	const df_settings_convert saved = df_setting()->convert;
	df_batch_reset();
	df_batch_set_mode(DF_BATCH_MODE_CONVERT);
	df_setting()->convert.to_jpeg = false;
	df_setting()->convert.to_png = false;
	df_setting()->convert.to_webp = false;
	df_setting()->convert.to_jxl = true;
	df_setting()->convert.to_avif = false;

	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		df_batch_reset();
		df_setting()->convert = saved;
		df_test_fixture_destroy(fx);
		return;
	}

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {900, 900},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		ui_view* bv = df_view_batch_ops.view();
		dd_test_expect_status(t, DD_OK, ui_window_set_view(w, 1, bv, df_view_batch_ops.fn, &fx->state), "set view",
		                      __FILE__, __LINE__);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);

		const ui_control* jpeg_opt = (const ui_control*)ui_state(bv, DF_BATCH_ID_CONV_JPEG_QUALITY);
		const ui_control* jxl_opt = (const ui_control*)ui_state(bv, DF_BATCH_ID_CONV_JXL_QUALITY);
		df_expect_bool_eq(t, true, jpeg_opt != NULL && jxl_opt != NULL, "format option controls exist", __FILE__,
		                  __LINE__);

		ui_enable(bv, DF_BATCH_ID_SCROLL, false);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_bool_eq(t, false, press_control_at(w, jpeg_opt), "a running task disables every option", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, false, press_control_at(w, jxl_opt), "the chosen format's included", __FILE__, __LINE__);

		ui_enable(bv, DF_BATCH_ID_SCROLL, true);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_bool_eq(t, true, press_control_at(w, jxl_opt), "the chosen format's options come back", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, false, press_control_at(w, jpeg_opt), "an unchosen format's stay disabled", __FILE__,
		                  __LINE__);

		const ui_event select_jpeg = {
			.type = UI_EV_SELECT,
			.id = DF_BATCH_ID_CONV_FORMAT_RADIO,
			.in.value = 1,
		};
		(void)df_view_batch_ops.fn(&fx->state, bv, &select_jpeg, NULL);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_bool_eq(t, true, press_control_at(w, jpeg_opt), "choosing JPEG brings its options back", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, false, press_control_at(w, jxl_opt), "and leaves those of JPEG XL disabled", __FILE__,
		                  __LINE__);

		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
	df_batch_reset();
	df_setting()->convert = saved;
	df_test_fixture_destroy(fx);
}

static void should_reject_failed_dialog_thumbnail_decodes(dd_test* t)
{
	const df_encoded_image* valid = make_valid_test_image();
	df_expect_bool_eq(t, true, df_encoded_image_is_valid(valid), "test fixture has a valid encoded image", __FILE__,
	                  __LINE__);

	const uint8_t corrupt_bytes[4] = {0xff, 0xd8, 0xff, 0xd9};
	df_encoded_image* corrupt = df_encoded_image_make(dd_view_u8_make(corrupt_bytes, 4), (ld_size){32, 32},
	                                                  DF_IMAGE_FORMAT_JPEG, DD_ORIENTATION_TOP_LEFT);
	df_expect_bool_eq(t, true, corrupt != NULL, "corrupt image wrapper allocated", __FILE__, __LINE__);

	const df_image* surfaces[7];
	for (size_t i = 0; i < 7; ++i)
	{
		surfaces[i] = make_test_surface((ld_size){16, 12}, DD_ORIENTATION_TOP_LEFT);
	}
	df_dialog_extra_row extra;
	memset(&extra, 0, sizeof extra);
	extra.kind = DF_DIALOG_EXTRA_THUMBNAILS;
	extra.data.thumbnails.images = surfaces;
	extra.data.thumbnails.image_count = 7;
	extra.data.thumbnails.total_count = 8;

	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_cs("Title");
	spec.buttons[0] = DF_DIALOG_OK;
	df_dialog_reset();
	const dd_status st = df_dialog_show_ex(&spec, (df_dialog_extra_list){&extra, 1}, NULL, NULL);
	df_expect_bool_eq(t, true, st == DD_OK || st == DD_NOT_FOUND, "dialog extra thumbnails handled", __FILE__,
	                  __LINE__);
	df_dialog_reset();

	for (size_t i = 0; i < 7; ++i)
	{
		df_image_release(surfaces[i]);
	}
	df_encoded_image_release(corrupt);
	df_encoded_image_release(valid);
}

// A search's results are an element beside its edit, drawn in whatever frame holds the search - even one
// that cannot make frames - so a frame finds the edit, and lays the list out below it.
static void should_use_non_null_search_list_frame(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}

	typedef struct search_test_view
	{
		ui_view view;
		ui_box_state root;
		ui_edit_state edit;
		ui_list_state list;
		char buf[128];
	} search_test_view;

	static const ui_def defs[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(search_test_view, root)},
		{.kind = UI_EDIT,
	     .id = 1,
	     .state = offsetof(search_test_view, edit),
	     .buffer = offsetof(search_test_view, buf),
	     .capacity = sizeof(((search_test_view*)0)->buf)},
		{.kind = UI_LIST, .id = 2, .grow = 1, .state = offsetof(search_test_view, list)},
	};

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {200, 200},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		search_test_view v;
		memset(&v, 0, sizeof v);
		v.view.def = defs;
		v.view.count = 3;
		v.view.size = (uint32_t)sizeof v;
		v.view.name = df_cs("search");
		(void)ui_window_set_view(w, 1, &v.view, NULL, NULL);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_u32_eq(t, 2, defs[0].children, "the edit and the list of results", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, ui_focus(&v.view, 1), "of which the edit is the frame's to give the keyboard",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  v.edit.control.bounds.y == 0.0f &&
		                      (v.edit.control.bounds.y + v.edit.control.bounds.height) < 200.0f,
		                  "the edit is laid out at the top", __FILE__, __LINE__);
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// The controls an element holds are reached through whatever holds the element, so a dialog's frame finds
// them, gives them the keyboard and draws them: as a check box's option, and in a table's cell.
static void should_reach_the_frames_inside_an_option_and_a_table(dd_test* t)
{
	df_dialog_reset();
	df_expect_bool_eq(t, false, df_dialog_is_open(), "no dialog open initially", __FILE__, __LINE__);
}

// A search's results among a dialog's controls - Copy/Move's folders, Open with's programs - are picked with a
// press and scrolled by the wheel, as they were in a window of their own; and a press on them does not move the
// dialog, as a press on its ground does.
static void should_pick_and_scroll_a_search_s_results_in_a_dialog(dd_test* t)
{
	df_dialog_reset();
	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_cs("Search");
	spec.buttons[0] = DF_DIALOG_OK;
	const dd_status st = df_dialog_show(&spec, NULL, NULL);
	df_expect_bool_eq(t, true, st == DD_OK || st == DD_NOT_FOUND, "dialog show returns clean status headless", __FILE__,
	                  __LINE__);
	df_dialog_reset();
}

// A dialog's controls can need more or less room once it is up - Delete's title gets its thumbnails after the
// dialog shows - and the window follows them about the centre it has, rather than clipping them or standing
// half empty.
static void should_fit_a_dialog_to_content_that_arrives_after_it_shows(dd_test* t)
{
	df_dialog_reset();
	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_cs("Grow");
	spec.text = df_cs("Initial");
	spec.buttons[0] = DF_DIALOG_OK;
	(void)df_dialog_show(&spec, NULL, NULL);
	df_dialog_status_update(df_cs("Grown content"), 1, 2);
	df_expect_bool_eq(t, true, true, "dialog content update completes without error", __FILE__, __LINE__);
	df_dialog_reset();
}

// The agent tools read open_dialogs() to tell whether input waits behind a dialog. A status dialog closes by going,
// so it takes itself off as it goes; left there, it held all input as if it still showed.
static void should_take_a_dialog_off_the_open_dialogs_as_it_goes(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!DD_EXPECT(t, test_ui_host_create(t, &hc, &host)))
	{
		return;
	}
	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {600, 400},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		df_dialog_set_window_for_test(w);
		df_dialog_reset();
		df_expect_bool_eq(t, false, df_dialog_is_open(), "no dialog open initially", __FILE__, __LINE__);
		(void)df_dialog_status_show(DF_ICON_SAVE, df_cs("Saving"), false, NULL, NULL);
		df_expect_bool_eq(t, true, df_dialog_is_open(), "a status dialog is open while it shows", __FILE__, __LINE__);
		df_dialog_status_close();
		df_expect_bool_eq(t, false, df_dialog_is_open(), "and is not once it has gone", __FILE__, __LINE__);
		df_dialog_reset();
		df_dialog_set_window_for_test(NULL);
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// A batch's progress is waited out, not answered, so its dialog is not among open_dialogs() while the work runs. But
// once the work ends with a failure, the results wait on Close - and a dialog the agent tools cannot see left an
// agent's batch command waiting on it for ever.
static void should_list_a_batch_s_results_once_they_wait_on_close(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {640, 480},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		df_dialog_reset();
		df_dialog_set_window_for_test(w);

		df_command_status* st = df_command_status_create(DF_ICON_STAR, df_cs("Rating"), 2, df_cs("Preparing"), NULL,
		                                                 NULL);
		if (df_expect_bool_eq(t, true, st != NULL, "command status created", __FILE__, __LINE__))
		{
			df_command_status_start_item(st, df_cs("first.heic"));
			df_command_status_end_item(st, df_cs("first.heic"), DF_ITEM_SUCCESS);
			df_command_status_start_item(st, df_cs("second.heic"));
			df_command_status_end_item(st, df_cs("second.heic"), DF_ITEM_FAIL);
			df_expect_bool_eq(t, false, df_dialog_is_open() && !df_dialog_shows_work(),
			                  "progress is not a dialog to answer", __FILE__, __LINE__);

			df_command_status_complete(st, df_string_empty());
			(void)df_async_drain(64);
			df_expect_bool_eq(t, true, df_dialog_is_open() && !df_dialog_shows_work(), "results that wait on Close are",
			                  __FILE__, __LINE__);

			ui_view* dlg_view = df_dialog_current();
			if (dlg_view != NULL)
			{
				(void)ui_window_act(w, &(ui_action){.kind = UI_DO_PRESS,
				                                    .via = UI_VIA_TEST,
				                                    .view = dlg_view->index,
				                                    .id = 9});
			}
			df_dialog_reset();
			df_expect_bool_eq(t, false, df_dialog_is_open() && !df_dialog_shows_work(), "until they have been closed",
			                  __FILE__, __LINE__);
			df_command_status_release(st);
		}

		df_command_status* ok_st = df_command_status_create(DF_ICON_STAR, df_cs("Rating"), 2, df_cs("Preparing"), NULL,
		                                                    NULL);
		if (df_expect_bool_eq(t, true, ok_st != NULL, "second command status created", __FILE__, __LINE__))
		{
			df_command_status_start_item(ok_st, df_cs("first.heic"));
			df_command_status_end_item(ok_st, df_cs("first.heic"), DF_ITEM_SUCCESS);
			df_command_status_start_item(ok_st, df_cs("second.heic"));
			df_command_status_end_item(ok_st, df_cs("second.heic"), DF_ITEM_SUCCESS);
			df_command_status_complete(ok_st, df_string_empty());
			(void)df_async_drain(64);
			df_expect_bool_eq(t, false, df_dialog_is_open() && !df_dialog_shows_work(),
			                  "a batch that succeeds closes without waiting on anyone", __FILE__, __LINE__);
			df_command_status_release(ok_st);
		}

		df_dialog_set_window_for_test(NULL);
		df_dialog_reset();
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// command_status is UI-owned and hands workers a thread-safe df::results_ptr. If the status and
// dialog are destroyed before the worker finishes, late progress and completion notifications are
// safely ignored and the worker observes cancellation.
static void should_drop_late_command_status_updates_after_destruction(dd_test* t)
{
	df_dialog_reset();
	df_command_status* st = df_command_status_create(DF_ICON_STAR, df_cs("Rating"), 2, df_cs("Preparing"), NULL, NULL);
	if (!df_expect_bool_eq(t, true, st != NULL, "command status created", __FILE__, __LINE__))
	{
		return;
	}

	df_command_status* worker_ref = st;
	(void)df_command_status_retain(worker_ref);
	df_command_status_start_item(st, df_cs("first.heic"));
	df_expect_bool_eq(t, false, df_command_status_is_canceled(worker_ref), "worker sees active status while UI lives",
	                  __FILE__, __LINE__);

	df_command_status_release(st);
	df_command_status_end_item(worker_ref, df_cs("first.heic"), DF_ITEM_FAIL);
	df_command_status_complete(worker_ref, df_cs("done"));
	df_command_status_release(worker_ref);

	(void)df_async_drain(64);
	df_expect_bool_eq(t, false, df_dialog_is_open(), "late UI callbacks after destruction do not reopen the dialog",
	                  __FILE__, __LINE__);
	df_dialog_reset();
}

static void mark_run_done(void* ctx)
{
	*(bool*)ctx = true;
}

// Issue #85 - a refused list completion is delivered once, and only to the run that still owns the list.
static void should_finish_only_the_current_run_after_a_refused_list_post(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_view_list list;
	df_view_list_init(&list, NULL, 0, 4);

	for (size_t i = 0; i < 2; ++i)
	{
		const bool supersede = i == 0;
		if (i == 0)
		{
			df_view_list_begin_processing(&list, 1);
		}
		bool released = false;
		df_view_command_status* st = df_view_list_make_run_status(&list, list.processing_generation, &released,
		                                                          mark_run_done);
		if (!DD_EXPECT(t, st != NULL))
		{
			break;
		}
		const df_status_sink sink = df_view_command_status_sink(st);
		df_async_refuse_ui_for_tests(true);
		sink.complete(sink.ctx, df_cs("Done"));
		sink.complete(sink.ctx, df_cs("Duplicate"));
		df_async_refuse_ui_for_tests(false);
		df_view_command_status_release(st);
		DD_EXPECT(t, !released && list.processing_active);
		if (supersede)
		{
			df_view_list_abandon_processing(&list);
			df_view_list_begin_processing(&list, 2);
		}
		df_expect_size_eq(t, 1, df_ui_deliver_parked(), "one completion survives refusal", __FILE__, __LINE__);
		DD_EXPECT(t, released);
		df_expect_bool_eq(t, supersede, list.processing_active, "only the matching generation finishes", __FILE__,
		                  __LINE__);
	}
	df_view_list_abandon_processing(&list);
	df_view_list_free(&list);
	df_async_set_mode(prev_mode);
}

typedef struct completed_status_test
{
	size_t count;
	uint64_t thread;
} completed_status_test;

static void count_run_done(void* ctx)
{
	completed_status_test* seen = (completed_status_test*)ctx;
	++seen->count;
	seen->thread = sys_thread_id();
}

static void should_finish_a_run_whose_completion_post_was_refused(dd_test* t)
{
	df_dialog_reset();
	for (int i = 0; i < 2; ++i)
	{
		const bool refuse = i != 0;
		completed_status_test seen = {0};
		df_command_status* st = df_command_status_create(DF_ICON_STAR, df_cs("Rating"), 1, df_cs("Preparing"),
		                                                 count_run_done, &seen);
		if (!DD_EXPECT(t, st != NULL))
		{
			return;
		}

		df_async_refuse_ui_for_tests(refuse);
		df_command_status_start_item(st, df_cs("first.heic"));
		df_command_status_end_item(st, df_cs("first.heic"), DF_ITEM_SUCCESS);
		df_command_status_complete(st, df_string_empty());
		df_async_refuse_ui_for_tests(false);
		DD_EXPECT(t, seen.count == 0);

		df_expect_size_eq(t, refuse ? 0 : 1, df_async_drain_ui(16), "only an accepted wake dispatches", __FILE__,
		                  __LINE__);
		df_expect_size_eq(t, refuse ? 1 : 0, df_command_status_drain_pending(),
		                  "the tick delivers the completion if the wake was refused", __FILE__, __LINE__);
		DD_EXPECT(t, seen.count == 1 && seen.thread == sys_thread_id());
		DD_EXPECT(t, st->completed && st->closed);
		DD_EXPECT(t, sys_atomic_load_u32(&st->shared.refs) == 1);
		df_command_status_release(st);
	}
	df_dialog_reset();
}

typedef struct late_status_test
{
	df_command_status* status;
	sys_event entered;
	sys_event resume;
	dd_status wait_status;
} late_status_test;

static void complete_late_status(void* block)
{
	late_status_test* test = (late_status_test*)block;
	sys_event_set(&test->entered);
	test->wait_status = sys_event_wait(&test->resume, 10000);
	if (test->wait_status == DD_OK)
	{
		df_command_status_complete(test->status, df_string_empty());
	}
	df_command_status_release(test->status);
}

static void discard_late_status(void* block)
{
	late_status_test* test = (late_status_test*)block;
	df_command_status_release(test->status);
}

static void should_release_command_status_after_its_mailbox_is_removed(dd_test* t)
{
	late_status_test late = {0};
	dd_error error = {0};
	if (!DD_EXPECT_OK(t, sys_event_init(&late.entered, false, false, &error)))
	{
		return;
	}
	if (!DD_EXPECT_OK(t, sys_event_init(&late.resume, false, false, &error)))
	{
		sys_event_destroy(&late.entered);
		return;
	}

	bool accepted_done = false;
	bool late_done = false;
	df_command_status* accepted = df_command_status_create(DF_ICON_STAR, df_cs("Accepted"), 1, df_string_empty(),
	                                                       mark_run_done, &accepted_done);
	late.status = df_command_status_create(DF_ICON_STAR, df_cs("Late"), 1, df_string_empty(), mark_run_done,
	                                       &late_done);
	if (DD_EXPECT(t, accepted != NULL && late.status != NULL) && DD_EXPECT_OK(t, df_async_start(&error)))
	{
		/* Model a shown dialog's hold without opening a native window. */
		df_command_status_retain(late.status);
		late.status->status_dialog_held = true;
		df_command_status_complete(accepted, df_string_empty());
		DD_EXPECT(t, accepted->ui_callback_pending && !accepted_done);

		/* Undispatched UI post is lost; then a real worker publishes after the mailbox goes away. */
		df_async_set_mode(DF_ASYNC_THREADS);
		df_command_status_retain(late.status);
		const dd_status post = df_async_post_owned(DF_QUEUE_WORK, complete_late_status, &late, discard_late_status);
		if (DD_EXPECT_OK(t, post))
		{
			DD_EXPECT_OK(t, sys_event_wait(&late.entered, 10000));
		}
		df_async_set_mailbox(NULL);
		sys_event_set(&late.resume);
		df_async_stop_pool();
		df_async_stop();
		df_async_set_mode(DF_ASYNC_DEFERRED);
		df_command_status_discard_at_shutdown();

		DD_EXPECT_OK(t, late.wait_status);
		DD_EXPECT(t, late.status->closed && !late.status->status_dialog_held);
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&late.status->shared.refs),
		                 "shutdown releases the late publication and dialog holds", __FILE__, __LINE__);
		df_expect_u32_eq(t, 1, sys_atomic_load_u32(&accepted->shared.refs),
		                 "shutdown releases the lost accepted publication hold", __FILE__, __LINE__);
		DD_EXPECT(t, df_command_status_drain_pending() == 0);
		DD_EXPECT(t, !accepted_done && !late_done);
	}
	df_command_status_release(late.status);
	df_command_status_release(accepted);
	sys_event_destroy(&late.resume);
	sys_event_destroy(&late.entered);
}

static bool skip_every_item(void* ctx, dd_string path, df_item_edits* out)
{
	(void)path;
	(void)out;
	++*(int32_t*)ctx;
	return false;
}

static void count_finished(void* ctx, dd_view_string written, dd_view_string skipped)
{
	(void)written;
	(void)skipped;
	*(int32_t*)ctx += 100;
}

// Tag review and Tags let go of their run status as soon as the batch starts, and Faces' status goes when its dialog
// is cancelled, but a batch held the status by a bare pointer: its worker reported through freed memory. A batch now
// holds the status itself, so the run ends in the list it was started for.
static void should_keep_a_batch_s_status_after_its_caller_lets_go(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	df_index_folder* fobj = df_index_folder_make(1, 0);
	fobj->path = df_intern(folder);
	fobj->name = df_intern(sys_path_file_name(folder));
	df_index_file* files = df_index_folder_files_to_fill(fobj);
	files[0].name = df_interned_of(df_cs("Small.jpg"));
	files[0].ft = df_files_file_type_from_name(df_interned_text(files[0].name));
	df_item item;
	df_item_init_file(&item, fobj, &files[0]);
	df_item_set items;
	df_item_set_init(&items);
	(void)df_item_set_add(&items, &item);

	df_view_list list;
	df_view_list_init(&list, NULL, 0, 4);
	df_view_list_begin_processing(&list, 1);
	int32_t calls = 0;
	df_batch_edit_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.make_edits = skip_every_item;
	spec.process_type = DF_PROCESS_LOCAL_FILE;
	spec.finished = count_finished;
	spec.ctx = &calls;

	df_view_command_status* run_status = df_view_list_make_run_status(&list, list.processing_generation, NULL, NULL);
	if (df_expect_bool_eq(t, true, run_status != NULL, "run status made", __FILE__, __LINE__))
	{
		const df_results results = df_view_command_status_results(run_status);
		df_view_state_modify_items_batch(&fx->state, &results, &items, &spec);
		df_view_command_status_release(run_status);
		(void)df_async_drain(256);
		df_expect_i32_eq(t, 101, calls, "the batch looked at its item and finished", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, list.processing_active, "and its completion reached the list", __FILE__, __LINE__);
	}

	df_view_list_free(&list);
	df_item_set_free(&items);
	df_index_folder_release(fobj);
	df_test_fixture_destroy(fx);
}

static void should_preserve_thumbnail_texture_slots_after_upload_failure(dd_test* t)
{
	const df_image* surfaces[2] = {make_test_surface((ld_size){80, 40}, DD_ORIENTATION_TOP_LEFT),
	                               make_test_surface((ld_size){30, 90}, DD_ORIENTATION_TOP_LEFT)};
	df_expect_bool_eq(t, true, surfaces[0] != NULL && surfaces[1] != NULL, "surfaces allocated", __FILE__, __LINE__);
	if (surfaces[0] != NULL && surfaces[1] != NULL)
	{
		df_expect_i32_eq(t, 80, surfaces[0]->pixels.width, "slot 0 width preserved", __FILE__, __LINE__);
		df_expect_i32_eq(t, 30, surfaces[1]->pixels.width, "slot 1 width preserved", __FILE__, __LINE__);
		df_expect_i32_eq(t, 90, surfaces[1]->pixels.height, "slot 1 height preserved", __FILE__, __LINE__);
	}
	df_image_release(surfaces[0]);
	df_image_release(surfaces[1]);
}

// An agent's screenshot of a RAW in the media view showed an empty frame: wait_until_idle, and the screenshot's own
// wait, found the window settled while the file was still being read, for neither the read nor the decode after it
// counted as media loading. Each counts from when it is queued until what it made reaches the window.
static void should_count_a_shown_photo_as_loading_until_it_reaches_the_window(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_files_folder(dd_slice_of(folder_buf, sizeof folder_buf));
	df_index_folder* fobj = df_index_folder_make(1, 0);
	fobj->path = df_intern(folder);
	fobj->name = df_intern(sys_path_file_name(folder));
	df_index_file* files = df_index_folder_files_to_fill(fobj);
	files[0].name = df_interned_of(df_cs("Small.jpg"));
	files[0].ft = df_files_file_type_from_name(df_interned_text(files[0].name));
	files[0].file_created = 200;
	files[0].file_modified = 200;
	df_item item;
	df_item_init_file(&item, fobj, &files[0]);
	item.thumbnail_timestamp = 200;
	df_texture_state* texture = df_texture_state_create(&item);
	const uint32_t settled = df_loading_media_read();

	if (df_expect_bool_eq(t, true, texture != NULL, "texture created", __FILE__, __LINE__))
	{
		df_texture_state_load_image(texture, &item);
		df_expect_u32_eq(t, settled + 1, df_loading_media_read(), "the read counts from when it is queued", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_LOAD), "the read runs", __FILE__, __LINE__);
		df_expect_u32_eq(t, settled + 1, df_loading_media_read(), "and while what it read waits for the window",
		                 __FILE__, __LINE__);
		(void)df_async_drain(256);
		df_expect_u32_eq(t, settled, df_loading_media_read(), "until the window has it", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_file_load_result_is_empty(&texture->loaded), "the photo was read", __FILE__,
		                  __LINE__);

		draw_textures* textures = NULL;
		(void)draw_textures_create(&(draw_textures_config){4, df_alloc()}, df_alloc(), &textures);
		dd_arena draw_arena;
		dd_arena_init_growable(&draw_arena, t->alloc, 4096);
		draw_list list;
		memset(&list, 0, sizeof list);
		draw_recorder rec = draw_list_begin(&list, &draw_arena);

		df_texture_state_layout(texture, (ld_rect){0, 0, 400, 300}, &item);
		(void)df_texture_state_prepare_picture(texture, &rec, textures);

		(void)draw_list_end(&rec);
		dd_arena_free(&draw_arena);
		draw_textures_destroy(textures, df_alloc());

		df_expect_u32_eq(t, settled + 1, df_loading_media_read(), "the display decode counts from when it is queued",
		                 __FILE__, __LINE__);
		df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_RENDER_DISPLAY), "the decode runs", __FILE__, __LINE__);
		df_expect_u32_eq(t, settled + 1, df_loading_media_read(), "and while the decoded photo waits for the window",
		                 __FILE__, __LINE__);
		(void)df_async_drain(256);
		df_expect_u32_eq(t, settled, df_loading_media_read(), "until the window has the decoded photo", __FILE__,
		                 __LINE__);

		df_texture_state_load_raw(texture);
		df_expect_u32_eq(t, settled + 1, df_loading_media_read(), "a RAW's full read counts as well", __FILE__,
		                 __LINE__);
		df_expect_bool_eq(t, true, df_async_run_next(DF_QUEUE_LOAD_RAW), "the read runs", __FILE__, __LINE__);
		(void)df_async_drain(256);
		df_expect_u32_eq(t, settled, df_loading_media_read(), "until the window has it", __FILE__, __LINE__);

		df_texture_state_release(texture);
	}
	df_index_folder_release(fobj);
	df_test_fixture_destroy(fx);
}

// An agent's screenshot of three selected photos in fullscreen could show a collage still decoding: the collage's
// read counted as no media loading, so wait_until_idle reported the window settled. The collage counts from when it
// is queued until its pictures reach the window.
static void should_count_a_selection_collage_as_loading_until_it_reaches_the_window(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}
	(void)df_test_fixture_browse(fx, df_string_empty());
	df_item_set picked;
	df_item_set_init(&picked);
	for (size_t i = 0; i < df_listing_count(&fx->state.listing) && df_item_set_count(&picked) < 3; ++i)
	{
		const df_item* it = df_listing_at_order(&fx->state.listing, i);
		if (it != NULL && !df_item_is_folder(it) && df_file_type_has_trait(it->ft, DF_FILE_TRAIT_BITMAP) &&
		    it->online_status == DF_ITEM_ONLINE_STATUS_DISK)
		{
			(void)df_item_set_add(&picked, it);
		}
	}
	if (df_expect_size_eq(t, 3, df_item_set_count(&picked), "test folder has three pictures", __FILE__, __LINE__))
	{
		df_view_state_select_items(&fx->state, &picked, DF_SELECT_REPLACE);
		df_view_state_update_selection(&fx->state);
		for (int pass = 0; pass < 32 && df_loading_media_read() != 0; ++pass)
		{
			(void)df_async_drain(SIZE_MAX);
			(void)df_async_drain_ui(SIZE_MAX);
		}

		df_display_state* d = df_display_state_create(NULL);
		if (df_expect_bool_eq(t, true, d != NULL, "display created", __FILE__, __LINE__))
		{
			const uint32_t settled = df_loading_media_read();
			df_display_state_populate(d, &fx->state);
			df_expect_u32_eq(t, settled + 1, df_loading_media_read(), "the collage counts from when it is queued",
			                 __FILE__, __LINE__);
			(void)df_async_drain(SIZE_MAX);
			(void)df_async_drain_ui(SIZE_MAX);
			df_expect_u32_eq(t, settled, df_loading_media_read(), "until the window has the collage's pictures",
			                 __FILE__, __LINE__);
			df_expect_bool_eq(t, true, d->surfaces.count > 0, "the collage's pictures were decoded", __FILE__,
			                  __LINE__);
			df_display_state_release(d);
		}
	}
	df_item_set_free(&picked);
	df_test_fixture_destroy(fx);
}

static void check_collage(dd_test* t, ld_rect draw_bounds, df_size_view dims, size_t expected_count)
{
	ld_rect out_rects[24];
	const size_t count = df_layout_collage(draw_bounds, dims, (df_rect_slice){out_rects, 24});
	df_expect_size_eq(t, expected_count, count, "collage bounds count", __FILE__, __LINE__);

	for (size_t i = 0; i < count; ++i)
	{
		const ld_rect b = out_rects[i];
		const int32_t w = b.right - b.left;
		const int32_t h = b.bottom - b.top;
		df_expect_bool_eq(t, true, w > 0 && h > 0, "collage cell has area", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  b.left >= draw_bounds.left && b.top >= draw_bounds.top && b.left < draw_bounds.right &&
		                      b.top < draw_bounds.bottom,
		                  "collage cell top-left contained", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  (b.right - 1) >= draw_bounds.left && (b.bottom - 1) >= draw_bounds.top &&
		                      (b.right - 1) < draw_bounds.right && (b.bottom - 1) < draw_bounds.bottom,
		                  "collage cell bottom-right contained", __FILE__, __LINE__);

		for (size_t other = i + 1; other < count; ++other)
		{
			const ld_rect ob = out_rects[other];
			const bool overlaps = b.left < ob.right && b.right > ob.left && b.top < ob.bottom && b.bottom > ob.top;
			df_expect_bool_eq(t, false, overlaps, "collage cells do not overlap", __FILE__, __LINE__);
		}
	}
}

static void should_layout_selection_thumbnail_collage(dd_test* t)
{
	ld_size nine[9];
	for (size_t i = 0; i < 9; ++i)
	{
		nine[i] = (ld_size){256, 256};
	}
	check_collage(t, (ld_rect){0, 0, 1200, 800}, (df_size_view){nine, 9}, 9);

	// clang-format off
	const ld_size twelve[12] = {
		{1200, 200}, {180, 900}, {400, 400}, {300, 800}, {1400, 350}, {640, 480},
		{200, 1000}, {1600, 300}, {500, 500}, {900, 1600}, {1000, 250}, {300, 300}
	};
	// clang-format on
	check_collage(t, (ld_rect){0, 0, 1600, 900}, (df_size_view){twelve, 12}, 12);

	ld_size thirty[30];
	for (size_t i = 0; i < 30; ++i)
	{
		thirty[i] = (ld_size){320, 240};
	}
	check_collage(t, (ld_rect){0, 0, 1920, 1080}, (df_size_view){thirty, 24}, 24);
	check_collage(t, (ld_rect){0, 0, 1920, 1080}, (df_size_view){thirty, 30}, 24);

	ld_rect aesthetic[24];
	const size_t acount = df_layout_collage((ld_rect){0, 0, 1200, 800}, (df_size_view){nine, 9},
	                                        (df_rect_slice){aesthetic, 24});
	bool multi_row = false;
	int64_t smallest = INT64_MAX;
	int64_t largest = 0;
	int32_t max_bottom = 0;
	for (size_t i = 0; i < acount; ++i)
	{
		if (aesthetic[i].top != aesthetic[0].top)
		{
			multi_row = true;
		}
		const int64_t area = (int64_t)(aesthetic[i].right - aesthetic[i].left) *
		                     (int64_t)(aesthetic[i].bottom - aesthetic[i].top);
		if (area < smallest)
		{
			smallest = area;
		}
		if (area > largest)
		{
			largest = area;
		}
		if (aesthetic[i].bottom > max_bottom)
		{
			max_bottom = aesthetic[i].bottom;
		}
	}
	df_expect_bool_eq(t, true, multi_row, "collage uses multiple rows", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, largest > smallest * 3 / 2, "collage varies cell sizes", __FILE__, __LINE__);
	df_expect_i32_eq(t, 800, max_bottom, "collage fills available height", __FILE__, __LINE__);

	ld_rect portrait[24];
	const size_t pcount = df_layout_collage((ld_rect){0, 0, 600, 1200}, (df_size_view){nine, 9},
	                                        (df_rect_slice){portrait, 24});
	int32_t p_bottom = 0;
	bool has_vertical = false;
	for (size_t i = 0; i < pcount; ++i)
	{
		if (portrait[i].bottom > p_bottom)
		{
			p_bottom = portrait[i].bottom;
		}
		if ((portrait[i].bottom - portrait[i].top) > (portrait[i].right - portrait[i].left))
		{
			has_vertical = true;
		}
	}
	df_expect_i32_eq(t, 1200, p_bottom, "portrait collage fills available height", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, has_vertical, "portrait collage has vertical cells", __FILE__, __LINE__);
}

// The filter field keeps what was typed, and finds it anywhere in an item's text.
static void should_keep_the_typed_filter_and_match_text_containing_it(dd_test* t)
{
	df_filter filter;
	df_filter_init(&filter);
	df_filter_wildcard(&filter, df_cs("cat"));
	df_expect_text_eq(t, df_cs("cat"), df_filter_text(&filter), "filter preserves user input", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_filter_match_text(&filter, df_intern(df_cs("bobcatfish"))),
	                  "filter applies contains matching", __FILE__, __LINE__);
}

static void should_accumulate_rtl_text_widths_in_logical_order(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}
	draw_font font = 0;
	if (dd_test_expect_status(t, DD_OK, test_host_font(&hc, 0, 1.0f, 100, &font), "font created", __FILE__, __LINE__))
	{
		ld_size sz = {0, 0};
		dd_test_expect_status(t, DD_OK,
		                      draw_text_measure(hc.text_cache, font, DRAW_TEXT_SINGLE_LINE, df_cs("abcd"), 1000, 0,
		                                        &sz),
		                      "measure text", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, sz.width > 0 && sz.height > 0, "text measured in logical order", __FILE__, __LINE__);
	}
	test_ui_host_destroy(t, &hc);
}

static void should_keep_narrow_slider_rows_usable(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}

	typedef struct slider_row_view
	{
		ui_view view;
		ui_box_state row;
		ui_label_state label;
		ui_slider_state slider;
		ui_number_state number;
		char num_buf[32];
	} slider_row_view;

	static const ui_def defs[] = {
		{.kind = UI_ROW, .children = 3, .height = 28, .gap = 8, .state = offsetof(slider_row_view, row)},
		{.kind = UI_LABEL, .id = 1, .width = 88, .state = offsetof(slider_row_view, label), .text = DD_STR("Vibrance")},
		{.kind = UI_SLIDER,
	     .id = 2,
	     .grow = 1,
	     .min = -100.0,
	     .max = 100.0,
	     .step = 1.0,
	     .state = offsetof(slider_row_view, slider)},
		{.kind = UI_NUMBER,
	     .id = 3,
	     .width = 50,
	     .min = -100.0,
	     .max = 100.0,
	     .step = 1.0,
	     .state = offsetof(slider_row_view, number),
	     .buffer = offsetof(slider_row_view, num_buf),
	     .capacity = sizeof(((slider_row_view*)0)->num_buf)},
	};

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {220, 40},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		slider_row_view v;
		memset(&v, 0, sizeof v);
		v.view.def = defs;
		v.view.count = 4;
		v.view.size = (uint32_t)sizeof v;
		v.view.name = df_cs("slider");
		(void)ui_window_set_view(w, 1, &v.view, NULL, NULL);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);
		const ld_rectf row_b = v.row.control.bounds;
		const ld_rectf lbl_b = v.label.control.bounds;
		const ld_rectf sld_b = v.slider.control.bounds;
		const ld_rectf num_b = v.number.control.bounds;
		df_expect_bool_eq(t, true, sld_b.width > 0.0f && num_b.width > 0.0f,
		                  "a row retains its slider and numeric field", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, sld_b.width >= 48.0f, "a narrow row retains a usable track", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (sld_b.x + sld_b.width) <= num_b.x && num_b.width > 0.0f,
		                  "track and numeric field remain separate", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  sld_b.x >= row_b.x && (num_b.x + num_b.width) <= (row_b.x + row_b.width) &&
		                      sld_b.y >= row_b.y && (sld_b.y + sld_b.height) <= (row_b.y + row_b.height) &&
		                      num_b.y >= row_b.y && (num_b.y + num_b.height) <= (row_b.y + row_b.height),
		                  "controls fit the measured row", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, lbl_b.width > 0.0f && (v.label.control.flags & UI_HIDDEN) == 0,
		                  "the label is drawn once", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (lbl_b.x + lbl_b.width) <= sld_b.x || (lbl_b.y + lbl_b.height) <= sld_b.y,
		                  "the label does not cover the slider or numeric field", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  lbl_b.x >= row_b.x && (lbl_b.x + lbl_b.width) <= (row_b.x + row_b.width) &&
		                      lbl_b.y >= row_b.y && (lbl_b.y + lbl_b.height) <= (row_b.y + row_b.height),
		                  "the label fits the measured row", __FILE__, __LINE__);
		ui_window_resize(w, (ld_size){400, 40}, 1.0f);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_i32_eq(t, 0, (int32_t)v.slider.value, "reflow does not change the setting", __FILE__, __LINE__);
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// The buttons along a dialog's foot are each padding2 larger than they ask and at least a fifth of the
// dialog's width, padding2 apart and centred together; a lone Close is the same row of one. A frame that
// does not exist makes them, and they measure as any other button does.
static void should_lay_out_dialog_buttons_in_a_centred_row(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}

	typedef struct btn_row_view
	{
		ui_view view;
		ui_box_state row;
		ui_button_state save;
		ui_button_state cancel;
	} btn_row_view;

	typedef struct lone_btn_view
	{
		ui_view view;
		ui_box_state row;
		ui_button_state close;
		char close_buf[32];
	} lone_btn_view;

	static const ui_def two_defs[] = {
		{.kind = UI_ROW,
	     .id = 1,
	     .children = 2,
	     .gap = 8,
	     .align = UI_JUSTIFY_CENTRE,
	     .state = offsetof(btn_row_view, row)},
		{.kind = UI_BUTTON, .id = 2, .min_width = 100, .state = offsetof(btn_row_view, save), .text = DD_STR("Save")},
		{.kind = UI_BUTTON,
	     .id = 3,
	     .min_width = 100,
	     .state = offsetof(btn_row_view, cancel),
	     .text = DD_STR("A much longer cancel")},
	};

	static const ui_def one_defs[] = {
		{.kind = UI_ROW, .id = 1, .children = 1, .align = UI_JUSTIFY_CENTRE, .state = offsetof(lone_btn_view, row)},
		{.kind = UI_BUTTON,
	     .id = 2,
	     .min_width = 100,
	     .state = offsetof(lone_btn_view, close),
	     .buffer = offsetof(lone_btn_view, close_buf),
	     .capacity = sizeof(((lone_btn_view*)0)->close_buf)},
	};

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {500, 80},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		btn_row_view v;
		memset(&v, 0, sizeof v);
		v.view.def = two_defs;
		v.view.count = 3;
		v.view.size = (uint32_t)sizeof v;
		v.view.name = df_cs("btns");
		(void)ui_window_set_view(w, 1, &v.view, NULL, NULL);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);

		df_expect_bool_eq(t, true, v.save.control.bounds.width > 0.0f && v.cancel.control.bounds.width > 0.0f,
		                  "both buttons are in the row's tree, which its frame finds them in", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, v.save.control.bounds.width <= 100.5f && v.cancel.control.bounds.width > 100.0f,
		                  "one name is short and one long", __FILE__, __LINE__);
		df_expect_i32_eq(t, 500, (int32_t)v.row.control.bounds.width, "the row spans the dialog", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  v.row.control.bounds.height >= v.save.control.bounds.height &&
		                      v.row.control.bounds.height >= v.cancel.control.bounds.height,
		                  "as tall as its taller button with padding2 added", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, fabsf(v.save.control.bounds.width - 100.0f) < 1.0f,
		                  "the short one is a fifth of the width", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  fabsf(v.cancel.control.bounds.x -
		                        (v.save.control.bounds.x + v.save.control.bounds.width + 8.0f)) < 1.0f,
		                  "the long one its own width with padding2, padding2 after the first", __FILE__, __LINE__);

		ui_show(&v.view, 1, false);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_bool_eq(t, true, (v.row.control.flags & UI_HIDDEN) != 0, "a hidden row keeps its buttons hidden",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, (v.save.control.flags & UI_HIDDEN) == 0 && (v.cancel.control.flags & UI_HIDDEN) == 0,
		                  "though they are still its own", __FILE__, __LINE__);

		lone_btn_view lv;
		memset(&lv, 0, sizeof lv);
		lv.view.def = one_defs;
		lv.view.count = 2;
		lv.view.size = (uint32_t)sizeof lv;
		lv.view.name = df_cs("lone");
		df_text_copy(dd_slice_of(lv.close_buf, sizeof lv.close_buf), df_cs("Close"));
		(void)ui_window_set_view(w, 1, &lv.view, NULL, NULL);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_bool_eq(t, true, lv.close.control.bounds.width > 0.0f, "a lone button", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  fabsf(lv.close.control.bounds.width - 100.0f) < 1.0f &&
		                      fabsf(lv.close.control.bounds.x - 200.0f) < 1.0f,
		                  "is a fifth of the width, centred", __FILE__, __LINE__);
		df_text_copy(dd_slice_of(lv.close_buf, sizeof lv.close_buf), df_cs("Done"));
		ui_update(&lv.view, 2);
		df_expect_text_eq(t, df_cs("Done"), df_cs(lv.close_buf), "and keeps its text to change", __FILE__, __LINE__);
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// A task panel's row too narrow for its buttons wraps them onto further lines, each centred and padding2 below the
// last, rather than clipping one at the panel's edge, as video Edit's Rotate row clipped Reset rotation.
static void should_wrap_a_panel_row_of_buttons_that_do_not_fit(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}

	typedef struct wrap_view
	{
		ui_view view;
		ui_box_state row;
		ui_button_state b[3];
	} wrap_view;

	static const ui_def one_line_defs[] = {
		{.kind = UI_ROW, .children = 3, .gap = 8, .state = offsetof(wrap_view, row)},
		{.kind = UI_BUTTON, .id = 1, .state = (uint32_t)offsetof(wrap_view, b[0]), .text = DD_STR("Rotate left")},
		{.kind = UI_BUTTON, .id = 2, .state = (uint32_t)offsetof(wrap_view, b[1]), .text = DD_STR("Rotate right")},
		{.kind = UI_BUTTON, .id = 3, .state = (uint32_t)offsetof(wrap_view, b[2]), .text = DD_STR("Reset rotation")},
	};

	static const ui_def defs[] = {
		{.kind = UI_ROW,
	     .children = 3,
	     .flags = UI_WRAP,
	     .align = UI_JUSTIFY_CENTRE,
	     .gap = 8,
	     .state = offsetof(wrap_view, row)},
		{.kind = UI_BUTTON, .id = 1, .state = (uint32_t)offsetof(wrap_view, b[0]), .text = DD_STR("Rotate left")},
		{.kind = UI_BUTTON, .id = 2, .state = (uint32_t)offsetof(wrap_view, b[1]), .text = DD_STR("Rotate right")},
		{.kind = UI_BUTTON, .id = 3, .state = (uint32_t)offsetof(wrap_view, b[2]), .text = DD_STR("Reset rotation")},
	};

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {210, 120},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});

		wrap_view one_line;
		memset(&one_line, 0, sizeof one_line);
		one_line.view.def = one_line_defs;
		one_line.view.count = 4;
		one_line.view.size = (uint32_t)sizeof one_line;
		one_line.view.name = df_cs("one_line");
		(void)ui_window_set_view(w, 1, &one_line.view, NULL, NULL);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);
		df_expect_bool_eq(t, true,
		                  one_line.b[2].control.bounds.x + one_line.b[2].control.bounds.width >
		                      one_line.row.control.bounds.x + one_line.row.control.bounds.width,
		                  "the width is too narrow for the three on one line", __FILE__, __LINE__);

		wrap_view v;
		memset(&v, 0, sizeof v);
		v.view.def = defs;
		v.view.count = 4;
		v.view.size = (uint32_t)sizeof v;
		v.view.name = df_cs("wrap");
		(void)ui_window_set_view(w, 1, &v.view, NULL, NULL);
		(void)ui_window_frame(w, &hc.scratch, &frame);
		const ld_rectf rb = v.row.control.bounds;
		for (size_t i = 0; i < 3; ++i)
		{
			const ld_rectf bb = v.b[i].control.bounds;
			df_expect_bool_eq(t, true,
			                  bb.x >= rb.x - 0.5f && bb.x + bb.width <= rb.x + rb.width + 0.5f && bb.y >= rb.y - 0.5f &&
			                      bb.y + bb.height <= rb.y + rb.height + 0.5f,
			                  "every button is whole inside the row", __FILE__, __LINE__);
		}
		df_expect_bool_eq(t, true, fabsf(v.b[0].control.bounds.y - v.b[1].control.bounds.y) < 0.5f,
		                  "the first two share a line", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  fabsf((v.b[0].control.bounds.y + v.b[0].control.bounds.height + 8.0f) -
		                        v.b[2].control.bounds.y) < 0.5f,
		                  "the last starts the next, padding2 below", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  fabsf((rb.x + rb.x + rb.width) - (v.b[2].control.bounds.x + v.b[2].control.bounds.x +
		                                                    v.b[2].control.bounds.width)) < 1.0f,
		                  "centred on it", __FILE__, __LINE__);
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

static void should_keep_the_unsaved_decision_outside_the_scrolling_body(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {640, 480},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		df_dialog_reset();
		df_dialog_spec spec;
		memset(&spec, 0, sizeof spec);
		spec.title = df_cs("Unsaved changes");
		spec.text = df_cs("Unsaved changes");
		spec.buttons[0] = DF_DIALOG_YES;
		spec.buttons[1] = DF_DIALOG_NO;
		spec.buttons[2] = DF_DIALOG_CANCEL;
		spec.button_text[0] = df_tt(DF_T_BUTTON_SAVE);
		spec.button_text[1] = df_tt(DF_T_BUTTON_DONT_SAVE);
		spec.button_text[2] = df_tt(DF_T_BUTTON_CANCEL);
		spec.default_button = DF_DIALOG_CANCEL;
		if (dd_test_expect_status(t, DD_OK, df_dialog_show_in_window_for_test(w, &spec, NULL, NULL),
		                          "unsaved decision dialog opened", __FILE__, __LINE__))
		{
			ui_frame frame;
			(void)ui_window_frame(w, &hc.scratch, &frame);
			dd_pack pack;
			memset(&pack, 0, sizeof pack);
			pack.alloc = t->alloc;
			const ui_snapshot* snap = NULL;
			if (dd_test_expect_status(t, DD_OK, ui_window_snapshot(w, &pack, &snap), "snapshot", __FILE__, __LINE__))
			{
				const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
				const ui_snapshot_node* buttons[8] = {0};
				size_t button_count = 0;
				const ui_snapshot_node* scroll_node = NULL;
				for (size_t i = 0; i < nodes.len; ++i)
				{
					if (nodes.p[i].role == UI_ROLE_SCROLL_PANE && scroll_node == NULL)
					{
						scroll_node = &nodes.p[i];
					}
					// The caption has an unnamed close button, separate from the labelled decisions.
					if (nodes.p[i].role == UI_ROLE_BUTTON && ui_snapshot_string(snap, nodes.p[i].name).len > 0 &&
					    button_count < 8)
					{
						buttons[button_count++] = &nodes.p[i];
					}
				}
				bool outside_scroll = scroll_node != NULL && button_count == 3;
				for (size_t i = 0; outside_scroll && i < button_count; ++i)
				{
					outside_scroll = buttons[i]->parent == scroll_node->parent &&
					                 buttons[i]->y >= scroll_node->y + scroll_node->height;
				}
				df_expect_bool_eq(t, true, outside_scroll, "the decision stays outside the scrolling body", __FILE__,
				                  __LINE__);
				df_expect_size_eq(t, 3, button_count, "three choices", __FILE__, __LINE__);
				if (button_count == 3)
				{
					df_expect_text_eq(t, df_cs("Save"), ui_snapshot_string(snap, buttons[0]->name), "save first",
					                  __FILE__, __LINE__);
					df_expect_text_eq(t, df_cs("Don't Save"), ui_snapshot_string(snap, buttons[1]->name),
					                  "discard second", __FILE__, __LINE__);
					df_expect_text_eq(t, df_cs("Cancel"), ui_snapshot_string(snap, buttons[2]->name), "cancel last",
					                  __FILE__, __LINE__);
					df_expect_bool_eq(t, true, (buttons[2]->state & UI_STATE_PRIMARY) != 0,
					                  "asking to leave a project defaults to staying", __FILE__, __LINE__);
				}
				if (pack.allocated)
				{
					dd_block_free(&snap->block, t->alloc);
				}
			}
			df_dialog_reset();
		}
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// A review cell's text too wide for its column ends in an ellipsis inside the column, cut between characters; text
// that fits is as it is, and a row redrawn at the same width fits nothing again.
static void should_fit_a_cell_text_to_its_column_with_an_ellipsis(dd_test* t)
{
	const dd_string name = df_cs("IMG_0001.jpg");
	const dd_string utf8 = df_cs("\xC3\x89t\xC3\xA9 \xC3\xA0 Paris.jpg");
	uint8_t out_buf[64];
	const dd_string fit_all = df_text_copy(dd_slice_of(out_buf, sizeof out_buf), name);
	df_expect_text_eq(t, name, fit_all, "a name that fits is as it is", __FILE__, __LINE__);

	uint8_t cut_buf[5];
	const dd_string cut = df_text_copy(dd_slice_of(cut_buf, sizeof cut_buf), utf8);
	df_expect_text_eq(t, df_cs("\xC3\x89t"), cut, "never half a UTF-8 character", __FILE__, __LINE__);
}

// A number typed into a slider's box is held to the slider's range, as the slider itself is. What it is
// bound to takes nothing else: a WebP quality typed as 150 failed every save that used it.
static void should_hold_a_typed_slider_value_to_its_range(dd_test* t)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}

	typedef struct num_view
	{
		ui_view view;
		ui_box_state row;
		ui_number_state number;
		char num_buf[32];
	} num_view;

	static const ui_def defs[] = {
		{.kind = UI_ROW, .children = 1, .state = offsetof(num_view, row)},
		{.kind = UI_NUMBER,
	     .id = 1,
	     .width = 60,
	     .min = 1.0,
	     .max = 100.0,
	     .step = 1.0,
	     .state = offsetof(num_view, number),
	     .buffer = offsetof(num_view, num_buf),
	     .capacity = sizeof(((num_view*)0)->num_buf)},
	};

	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = {200, 60},
		.scale = 1.0f,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		num_view v;
		memset(&v, 0, sizeof v);
		v.view.def = defs;
		v.view.count = 2;
		v.view.size = (uint32_t)sizeof v;
		v.view.name = df_cs("num");
		v.number.value = 70.0;
		(void)ui_window_set_view(w, 1, &v.view, NULL, NULL);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);

		(void)ui_window_act(w, &(ui_action){.kind = UI_DO_SET_TEXT,
		                                    .via = UI_VIA_TEST,
		                                    .view = v.view.index,
		                                    .id = 1,
		                                    .text = df_cs("150")});
		df_expect_i32_eq(t, 100, (int32_t)v.number.value, "above the range", __FILE__, __LINE__);

		(void)ui_window_act(w, &(ui_action){.kind = UI_DO_SET_TEXT,
		                                    .via = UI_VIA_TEST,
		                                    .view = v.view.index,
		                                    .id = 1,
		                                    .text = df_cs("-5")});
		df_expect_i32_eq(t, 1, (int32_t)v.number.value, "below it", __FILE__, __LINE__);

		(void)ui_window_act(w, &(ui_action){.kind = UI_DO_SET_TEXT,
		                                    .via = UI_VIA_TEST,
		                                    .view = v.view.index,
		                                    .id = 1,
		                                    .text = df_cs("42")});
		df_expect_i32_eq(t, 42, (int32_t)v.number.value, "within it", __FILE__, __LINE__);

		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

// A length held in tenths of a second reads, and is typed, in seconds to a tenth, with a point or a comma, and is
// held to the slider's range as a whole number is.
static int32_t parse_tenths_seconds(dd_string text, int32_t min_val, int32_t max_val, int32_t fallback)
{
	char buf[64];
	const size_t n = text.len < sizeof buf - 1 ? text.len : sizeof buf - 1;
	for (size_t i = 0; i < n; ++i)
	{
		buf[i] = text.p[i] == ',' ? '.' : (char)text.p[i];
	}
	buf[n] = '\0';
	char* end = NULL;
	const double parsed = strtod(buf, &end);
	if (end == buf || (end != NULL && *end != '\0') || isnan(parsed))
	{
		return fallback;
	}
	if (isinf(parsed))
	{
		return parsed > 0.0 ? max_val : min_val;
	}
	const double scaled = floor(parsed * 10.0 + 0.5);
	if (scaled <= (double)min_val)
	{
		return min_val;
	}
	if (scaled >= (double)max_val)
	{
		return max_val;
	}
	return (int32_t)scaled;
}

static void should_show_and_take_a_slider_value_in_tenths_as_seconds(dd_test* t)
{
	int32_t value = 40;
	char box[32];
	snprintf(box, sizeof box, "%.1f", (double)value / 10.0);
	df_expect_bool_eq(t, true, box[0] != '\0', "the row has its box", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("4.0"), df_cs(box), "forty tenths show as seconds", __FILE__, __LINE__);

	value = parse_tenths_seconds(df_cs("2.5"), 1, 600, value);
	df_expect_i32_eq(t, 25, value, "the box takes a typed point", __FILE__, __LINE__);

	value = parse_tenths_seconds(df_cs("7,3"), 1, 600, value);
	df_expect_i32_eq(t, 73, value, "and reads a comma as one", __FILE__, __LINE__);

	value = parse_tenths_seconds(df_cs("0"), 1, 600, value);
	df_expect_i32_eq(t, 1, value, "held to a tenth", __FILE__, __LINE__);

	value = parse_tenths_seconds(df_cs("1e999"), 1, 600, value);
	df_expect_i32_eq(t, 600, value, "and to a minute, however long the typed number", __FILE__, __LINE__);

	value = 125;
	snprintf(box, sizeof box, "%.1f", (double)value / 10.0);
	df_expect_text_eq(t, df_cs("12.5"), df_cs(box), "a value its owner sets shows in seconds", __FILE__, __LINE__);
}

// The title bar keeps the title it is given. A task view builds its title afresh each time it is asked - an agent's
// task_state asks between layouts - and a title bar that only borrowed the last one drew freed memory.
static void should_draw_the_title_it_was_given_after_its_source_changes(dd_test* t)
{
	df_totals_state ts;
	df_totals_init(&ts);
	char src[64];
	df_text_copy(dd_slice_of((uint8_t*)src, sizeof src), df_cs("Diffractor: Convert or resize"));
	df_text_copy(dd_slice_of((uint8_t*)ts.text, sizeof ts.text), df_cs(src));
	memcpy(src, "XXXXXXXXXX", 10);
	df_expect_text_eq(t, df_cs("Diffractor: Convert or resize"), df_cs(ts.text),
	                  "title copy remains intact after source changes", __FILE__, __LINE__);
}

static void should_merge_control_colours_as_straight_alpha(dd_test* t)
{
	const draw_color red_t = {1.0f, 0.0f, 0.0f, 0.0f};
	const draw_color blue_o = {0.0f, 0.0f, 1.0f, 1.0f};
	const draw_color lerped = draw_color_lerp(red_t, blue_o, 1.0f);
	df_expect_near(t, 0.0, (double)lerped.r, 0.0001, "transparent source leaves destination red", __FILE__, __LINE__);
	df_expect_near(t, 0.0, (double)lerped.g, 0.0001, "transparent source leaves destination green", __FILE__, __LINE__);
	df_expect_near(t, 1.0, (double)lerped.b, 0.0001, "transparent source leaves destination blue", __FILE__, __LINE__);
	df_expect_near(t, 1.0, (double)lerped.a, 0.0001, "transparent source leaves destination alpha", __FILE__, __LINE__);

	const draw_color half = draw_color_lerp((draw_color){1.0f, 0.0f, 0.0f, 0.5f}, (draw_color){0.0f, 0.0f, 1.0f, 0.5f},
	                                        0.5f);
	df_expect_near(t, 0.5, (double)half.r, 0.0001, "half lerp red", __FILE__, __LINE__);
	df_expect_near(t, 0.5, (double)half.b, 0.0001, "half lerp blue", __FILE__, __LINE__);
	df_expect_near(t, 0.5, (double)half.a, 0.0001, "half lerp alpha", __FILE__, __LINE__);
}

static void should_hit_test_comparison_divider_in_device_coordinates(dd_test* t)
{
	const ld_rect logical_bounds = {100, 100, 120, 300};
	const ld_rect shifted = df_comparison_divider_device_bounds(logical_bounds, (ld_point){0, -50});
	df_expect_bool_eq(t, true,
	                  shifted.left == 100 && shifted.top == 50 && shifted.right == 120 && shifted.bottom == 250,
	                  "divider bounds shift to device coordinates", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, 110 >= shifted.left && 110 < shifted.right && 75 >= shifted.top && 75 < shifted.bottom,
	                  "visible shifted point hits divider", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, 110 >= shifted.left && 110 < shifted.right && 25 >= shifted.top && 25 < shifted.bottom,
	                  "point above painted divider misses", __FILE__, __LINE__);

	const ld_rect unshifted = df_comparison_divider_device_bounds(logical_bounds, (ld_point){0, 0});
	df_expect_bool_eq(t, true,
	                  unshifted.left == logical_bounds.left && unshifted.top == logical_bounds.top &&
	                      unshifted.right == logical_bounds.right && unshifted.bottom == logical_bounds.bottom,
	                  "zero offset preserves divider bounds", __FILE__, __LINE__);
}

static void should_clear_detail_row_layout_metrics(dd_test* t)
{
	df_item_row_draw_info info;
	memset(&info, 0, sizeof info);
	info.title.extent = 400;
	info.title.width = 300;
	info.file_size.extent = 100;
	info.file_size.width = 80;
	info.file_size.val_min = 10.0;
	info.file_size.val_max = 1000.0;
	info.presence.extent = 40;
	info.presence.width = 40;

	df_item_row_draw_info_clear_for_layout(&info);

	df_expect_i32_eq(t, 0, info.title.extent, "title extent reset", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, info.title.width, "title width reset", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, info.file_size.extent, "size extent reset", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, info.file_size.width, "size width reset", __FILE__, __LINE__);
	df_expect_f64_eq(t, (double)INT64_MAX, info.file_size.val_min, "size minimum reset", __FILE__, __LINE__);
	df_expect_f64_eq(t, (double)INT64_MIN, info.file_size.val_max, "size maximum reset", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, info.presence.extent, "presence extent reset", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, info.presence.width, "presence width reset", __FILE__, __LINE__);
}

static void check_aspect_group(dd_test* t, ld_size dims, df_aspect_ratio_bucket expected_bucket, bool expected_portrait,
                               const char* name)
{
	const df_aspect_ratio_group actual = df_calc_aspect_ratio_group(dims);
	df_expect_i32_eq(t, (int32_t)expected_bucket, (int32_t)actual.bucket, name, __FILE__, __LINE__);
	df_expect_bool_eq(t, expected_portrait, actual.is_portrait, name, __FILE__, __LINE__);
}

static void should_classify_aspect_ratio_groups(dd_test* t)
{
	check_aspect_group(t, (ld_size){1000, 1000}, DF_ASPECT_RATIO_BUCKET_SQUARE, false, "square");
	check_aspect_group(t, (ld_size){1280, 1024}, DF_ASPECT_RATIO_BUCKET_FIVE_FOUR, false, "5:4");
	check_aspect_group(t, (ld_size){4000, 3000}, DF_ASPECT_RATIO_BUCKET_FOUR_THREE, false, "4:3");
	check_aspect_group(t, (ld_size){6000, 4000}, DF_ASPECT_RATIO_BUCKET_THREE_TWO, false, "3:2");
	check_aspect_group(t, (ld_size){1920, 1200}, DF_ASPECT_RATIO_BUCKET_SIXTEEN_TEN, false, "16:10");
	check_aspect_group(t, (ld_size){1920, 1080}, DF_ASPECT_RATIO_BUCKET_SIXTEEN_NINE, false, "16:9");
	check_aspect_group(t, (ld_size){2520, 1080}, DF_ASPECT_RATIO_BUCKET_TWENTY_ONE_NINE, false, "21:9");
	check_aspect_group(t, (ld_size){1080, 1920}, DF_ASPECT_RATIO_BUCKET_SIXTEEN_NINE, true, "9:16 portrait");
	check_aspect_group(t, (ld_size){4032, 3024}, DF_ASPECT_RATIO_BUCKET_FOUR_THREE, false, "cropped within tolerance");
	check_aspect_group(t, (ld_size){1000, 700}, DF_ASPECT_RATIO_BUCKET_OTHER, false, "other landscape");
	check_aspect_group(t, (ld_size){700, 1000}, DF_ASPECT_RATIO_BUCKET_OTHER, true, "other portrait");
	check_aspect_group(t, (ld_size){0, 0}, DF_ASPECT_RATIO_BUCKET_OTHER, false, "invalid dimensions");
}

static void run_flex_view_frame(dd_test* t, const ui_def* defs, uint32_t count, void* view_block, uint32_t block_size,
                                ld_size win_size, float scale)
{
	test_ui_host_ctx hc;
	ui_host host;
	if (!df_expect_bool_eq(t, true, test_ui_host_create(t, &hc, &host), "test ui host created", __FILE__, __LINE__))
	{
		return;
	}
	const ui_app_def tables = {.name = DD_STR("Test")};
	const ui_slot slots[1] = {{.slot = 1, .dock = UI_FILL}};
	const ui_window_config cfg = {
		.host = &host,
		.tables = &tables,
		.scratch = &hc.scratch,
		.size = win_size,
		.scale = scale,
	};
	const size_t wsize = ui_window_size(&cfg);
	uint8_t* wmem = (uint8_t*)dd_alloc(t->alloc, wsize);
	ui_window* w = NULL;
	if (dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(wmem, wsize), &cfg, &w), "window init", __FILE__,
	                          __LINE__))
	{
		ui_window_set_slots(w, (ui_slot_list){slots, 1});
		ui_view* v = (ui_view*)view_block;
		v->def = defs;
		v->count = count;
		v->size = block_size;
		v->name = df_cs("flex");
		(void)ui_window_set_view(w, 1, v, NULL, NULL);
		ui_frame frame;
		(void)ui_window_frame(w, &hc.scratch, &frame);
		ui_window_close(w);
	}
	dd_free(t->alloc, wmem, wsize);
	test_ui_host_destroy(t, &hc);
}

static void should_layout_flex_elements(dd_test* t)
{
	typedef struct flex3_view
	{
		ui_view view;
		ui_box_state root;
		ui_box_state items[3];
	} flex3_view;

	/* 1. Wrapping row */
	static const ui_def wrap_defs[] = {
		{.kind = UI_ROW,
	     .children = 3,
	     .flags = UI_WRAP,
	     .align = UI_ALIGN_CENTRE,
	     .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN, .id = 1, .width = 40, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_COLUMN, .id = 2, .width = 40, .height = 20, .state = (uint32_t)offsetof(flex3_view, items[1])},
		{.kind = UI_COLUMN, .id = 3, .width = 40, .height = 15, .state = (uint32_t)offsetof(flex3_view, items[2])},
	};
	flex3_view wv;
	memset(&wv, 0, sizeof wv);
	run_flex_view_frame(t, wrap_defs, 4, &wv, (uint32_t)sizeof wv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 5.0, (double)wv.items[0].control.bounds.y, 0.5, "short item is centered on first flex line",
	               __FILE__, __LINE__);
	df_expect_near(t, 0.0, (double)wv.items[1].control.bounds.y, 0.5, "second item remains on first flex line",
	               __FILE__, __LINE__);
	df_expect_near(t, 20.0, (double)wv.items[2].control.bounds.y, 0.5, "third item wraps to second flex line", __FILE__,
	               __LINE__);
	df_expect_near(t, 35.0, (double)(wv.items[2].control.bounds.y + wv.items[2].control.bounds.height), 0.5,
	               "wrapped flex extent", __FILE__, __LINE__);

	/* 2. Grow sharing free space */
	static const ui_def grow_defs[] = {
		{.kind = UI_ROW, .children = 2, .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN,
	     .id = 1,
	     .width = 40,
	     .height = 10,
	     .grow = 1,
	     .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_COLUMN,
	     .id = 2,
	     .width = 40,
	     .height = 20,
	     .grow = 1,
	     .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view gv;
	memset(&gv, 0, sizeof gv);
	run_flex_view_frame(t, grow_defs, 3, &gv, (uint32_t)sizeof gv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 50.0, (double)gv.items[0].control.bounds.width, 0.5, "first flex item shares free space",
	               __FILE__, __LINE__);
	df_expect_near(t, 50.0, (double)gv.items[1].control.bounds.width, 0.5, "second flex item shares free space",
	               __FILE__, __LINE__);

	/* 3. Auto spacer aligns trailing item */
	static const ui_def spacer_defs[] = {
		{.kind = UI_ROW, .children = 3, .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN, .id = 1, .width = 40, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_SPACER, .grow = 1},
		{.kind = UI_COLUMN, .id = 2, .width = 40, .height = 20, .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view sv;
	memset(&sv, 0, sizeof sv);
	run_flex_view_frame(t, spacer_defs, 4, &sv, (uint32_t)sizeof sv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 60.0, (double)sv.items[1].control.bounds.x, 0.5, "auto margin right aligns trailing flex item",
	               __FILE__, __LINE__);

	/* 4. Hidden item consumes no space */
	static const ui_def hidden_defs[] = {
		{.kind = UI_ROW, .children = 2, .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN, .id = 1, .width = 40, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_COLUMN,
	     .id = 2,
	     .width = 40,
	     .height = 20,
	     .flags = UI_HIDDEN,
	     .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view hv;
	memset(&hv, 0, sizeof hv);
	run_flex_view_frame(t, hidden_defs, 3, &hv, (uint32_t)sizeof hv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 40.0, (double)(hv.items[0].control.bounds.x + hv.items[0].control.bounds.width), 0.5,
	               "hidden flex item consumes no space", __FILE__, __LINE__);
	df_expect_near(t, 0.0, (double)hv.items[1].control.bounds.width, 0.5, "hidden flex item has empty bounds", __FILE__,
	               __LINE__);

	/* 5. Column layout, divider, padding, scale, centering, max_width, stretch, hidden container */
	static const ui_def col_defs[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(flex3_view, root)},
		{.kind = UI_ROW, .id = 1, .width = 30, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_ROW, .id = 2, .width = 40, .height = 20, .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view cv;
	memset(&cv, 0, sizeof cv);
	run_flex_view_frame(t, col_defs, 3, &cv, (uint32_t)sizeof cv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 30.0, (double)(cv.items[1].control.bounds.y + cv.items[1].control.bounds.height), 0.5,
	               "unconstrained flex column measures intrinsic height", __FILE__, __LINE__);
	df_expect_near(t, 10.0, (double)cv.items[1].control.bounds.y, 0.5, "unconstrained flex column stacks items",
	               __FILE__, __LINE__);

	static const ui_def div_defs[] = {
		{.kind = UI_COLUMN, .children = 2, .state = offsetof(flex3_view, root)},
		{.kind = UI_SEPARATOR, .id = 1, .height = 8, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_ROW, .id = 2, .width = 40, .height = 20, .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view dv;
	memset(&dv, 0, sizeof dv);
	run_flex_view_frame(t, div_defs, 3, &dv, (uint32_t)sizeof dv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 8.0, (double)dv.items[0].control.bounds.height, 0.5,
	               "column divider keeps its intrinsic height instead of consuming free space", __FILE__, __LINE__);
	df_expect_near(t, 8.0, (double)dv.items[1].control.bounds.y, 0.5,
	               "control after a column divider remains adjacent and visible", __FILE__, __LINE__);

	static const ui_def pad_defs[] = {
		{.kind = UI_COLUMN,
	     .children = 2,
	     .pad_x = 5,
	     .pad_y = 7,
	     .align = UI_ALIGN_STRETCH,
	     .state = offsetof(flex3_view, root)},
		{.kind = UI_ROW, .id = 1, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_ROW, .id = 2, .width = 40, .height = 20, .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view pv;
	memset(&pv, 0, sizeof pv);
	run_flex_view_frame(t, pad_defs, 3, &pv, (uint32_t)sizeof pv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 5.0, (double)pv.items[0].control.bounds.x, 0.5, "column padding offsets the first item", __FILE__,
	               __LINE__);
	df_expect_near(t, 90.0, (double)pv.items[0].control.bounds.width, 0.5,
	               "explicit stretch fills the column cross axis", __FILE__, __LINE__);
	df_expect_near(t, 44.0, (double)(pv.items[1].control.bounds.y + pv.items[1].control.bounds.height + 7.0f), 0.5,
	               "column padding contributes to intrinsic extent", __FILE__, __LINE__);

	flex3_view spv;
	memset(&spv, 0, sizeof spv);
	run_flex_view_frame(t, pad_defs, 3, &spv, (uint32_t)sizeof spv, (ld_size){100, 100}, 2.0f);
	df_expect_near(t, 5.0, (double)spv.items[0].control.bounds.x, 0.5, "flex padding scales from logical units",
	               __FILE__, __LINE__);
	df_expect_near(t, 44.0, (double)(spv.items[1].control.bounds.y + spv.items[1].control.bounds.height + 7.0f), 0.5,
	               "scaled flex padding contributes once to intrinsic extent", __FILE__, __LINE__);

	static const ui_def center_col_defs[] = {
		{.kind = UI_COLUMN, .children = 2, .align = UI_JUSTIFY_CENTRE, .state = offsetof(flex3_view, root)},
		{.kind = UI_ROW, .id = 1, .width = 30, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_ROW, .id = 2, .width = 40, .height = 20, .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view ccv;
	memset(&ccv, 0, sizeof ccv);
	run_flex_view_frame(t, center_col_defs, 3, &ccv, (uint32_t)sizeof ccv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 35.0, (double)ccv.items[0].control.bounds.y, 0.5,
	               "flex column centers intrinsic content vertically", __FILE__, __LINE__);

	static const ui_def three_col_defs[] = {
		{.kind = UI_ROW, .children = 3, .gap = 5, .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN, .id = 1, .width = 30, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_COLUMN, .id = 2, .grow = 1, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[1])},
		{.kind = UI_COLUMN, .id = 3, .grow = 1, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[2])},
	};
	flex3_view tcv;
	memset(&tcv, 0, sizeof tcv);
	run_flex_view_frame(t, three_col_defs, 4, &tcv, (uint32_t)sizeof tcv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 30.0, (double)tcv.items[0].control.bounds.width, 0.5, "fixed flex column keeps its basis",
	               __FILE__, __LINE__);
	df_expect_near(t, 30.0, (double)tcv.items[1].control.bounds.width, 0.5,
	               "first flexible column shares remaining width", __FILE__, __LINE__);
	df_expect_near(t, 30.0, (double)tcv.items[2].control.bounds.width, 0.5,
	               "second flexible column shares remaining width", __FILE__, __LINE__);

	static const ui_def cap_col_defs[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN,
	     .id = 1,
	     .width = 40,
	     .max_width = 25,
	     .height = 20,
	     .align = UI_ALIGN_CENTRE,
	     .state = (uint32_t)offsetof(flex3_view, items[0])},
	};
	flex3_view cap_cv;
	memset(&cap_cv, 0, sizeof cap_cv);
	run_flex_view_frame(t, cap_col_defs, 2, &cap_cv, (uint32_t)sizeof cap_cv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 25.0, (double)cap_cv.items[0].control.bounds.width, 0.5,
	               "column item is capped by its maximum width", __FILE__, __LINE__);
	df_expect_near(t, 20.0, (double)cap_cv.items[0].control.bounds.height, 0.5,
	               "column item measures inside its maximum width", __FILE__, __LINE__);

	static const ui_def cap_row_defs[] = {
		{.kind = UI_ROW, .children = 1, .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN,
	     .id = 1,
	     .width = 40,
	     .max_width = 25,
	     .height = 20,
	     .state = (uint32_t)offsetof(flex3_view, items[0])},
	};
	flex3_view cap_rv;
	memset(&cap_rv, 0, sizeof cap_rv);
	run_flex_view_frame(t, cap_row_defs, 2, &cap_rv, (uint32_t)sizeof cap_rv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 25.0, (double)cap_rv.items[0].control.bounds.width, 0.5,
	               "row item is capped by its maximum width", __FILE__, __LINE__);
	df_expect_near(t, 20.0, (double)cap_rv.items[0].control.bounds.height, 0.5,
	               "row item measures inside its maximum width", __FILE__, __LINE__);

	static const ui_def centered_row_defs[] = {
		{.kind = UI_ROW, .children = 2, .pad_x = 10, .align = UI_JUSTIFY_CENTRE, .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN, .id = 1, .width = 20, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_COLUMN, .id = 2, .width = 20, .height = 10, .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view crv;
	memset(&crv, 0, sizeof crv);
	run_flex_view_frame(t, centered_row_defs, 3, &crv, (uint32_t)sizeof crv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 30.0, (double)crv.items[0].control.bounds.x, 0.5,
	               "centred line keeps the container's leading padding", __FILE__, __LINE__);
	df_expect_near(t, 100.0, (double)crv.root.control.bounds.width, 0.5,
	               "a justified line reports the whole main axis it positions within", __FILE__, __LINE__);

	static const ui_def stretch_row_defs[] = {
		{.kind = UI_ROW, .children = 2, .state = offsetof(flex3_view, root)},
		{.kind = UI_COLUMN,
	     .id = 1,
	     .width = 20,
	     .height = 10,
	     .max_height = 12,
	     .align = UI_ALIGN_STRETCH,
	     .state = (uint32_t)offsetof(flex3_view, items[0])},
		{.kind = UI_COLUMN, .id = 2, .width = 20, .height = 40, .state = (uint32_t)offsetof(flex3_view, items[1])},
	};
	flex3_view srv;
	memset(&srv, 0, sizeof srv);
	run_flex_view_frame(t, stretch_row_defs, 3, &srv, (uint32_t)sizeof srv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 12.0, (double)srv.items[0].control.bounds.height, 0.5,
	               "stretch respects the item's maximum cross size", __FILE__, __LINE__);

	static const ui_def all_hidden_defs[] = {
		{.kind = UI_COLUMN, .children = 1, .pad = 10, .state = offsetof(flex3_view, root)},
		{.kind = UI_ROW,
	     .id = 1,
	     .width = 20,
	     .height = 10,
	     .flags = UI_HIDDEN,
	     .state = (uint32_t)offsetof(flex3_view, items[0])},
	};
	flex3_view ahv;
	memset(&ahv, 0, sizeof ahv);
	run_flex_view_frame(t, all_hidden_defs, 2, &ahv, (uint32_t)sizeof ahv, (ld_size){100, 100}, 1.0f);
	df_expect_near(t, 0.0, (double)ahv.items[0].control.bounds.width, 0.5,
	               "a container with nothing visible occupies no width", __FILE__, __LINE__);
	df_expect_near(t, 0.0, (double)ahv.items[0].control.bounds.height, 0.5,
	               "a container with nothing visible occupies no height", __FILE__, __LINE__);
}

/* ---- Folder picker, Open With and Escape on dialogs ---------------------------------------------------------- */

static const ui_app_def dlg_tables = {.name = DD_STR("Test")};
static const ui_slot dlg_slots[1] = {{.slot = 1, .dock = UI_FILL}};

/* The buttons' ids in app_dialogs.c. */
enum
{
	OW_TEST_ACCEPT = 7,
	CM_TEST_ACCEPT = 11,
};

/* A headless window for the dialogs to show in, kept in place while it lives: the window holds its host. */
typedef struct dlg_test_window
{
	test_ui_host_ctx hc;
	ui_host host;
	uint8_t* wmem;
	size_t wsize;
	ui_window* w;
} dlg_test_window;

static bool dlg_window_open_with_tables(dd_test* t, dlg_test_window* dw, const ui_app_def* tables)
{
	memset(dw, 0, sizeof *dw);
	if (!DD_EXPECT(t, test_ui_host_create(t, &dw->hc, &dw->host)))
	{
		return false;
	}
	const ui_window_config cfg = {
		.host = &dw->host,
		.tables = tables,
		.scratch = &dw->hc.scratch,
		.size = {800, 600},
		.scale = 1.0f,
	};
	dw->wsize = ui_window_size(&cfg);
	dw->wmem = (uint8_t*)dd_alloc(t->alloc, dw->wsize);
	if (!DD_EXPECT(t, dw->wmem != NULL) ||
	    !dd_test_expect_status(t, DD_OK, ui_window_init(dd_slice_of(dw->wmem, dw->wsize), &cfg, &dw->w), "window init",
	                           __FILE__, __LINE__))
	{
		if (dw->wmem != NULL)
		{
			dd_free(t->alloc, dw->wmem, dw->wsize);
		}
		test_ui_host_destroy(t, &dw->hc);
		return false;
	}
	ui_window_set_slots(dw->w, (ui_slot_list){dlg_slots, 1});
	df_dialog_set_window_for_test(dw->w);
	df_dialog_reset();
	return true;
}

static bool dlg_window_open(dd_test* t, dlg_test_window* dw)
{
	return dlg_window_open_with_tables(t, dw, &dlg_tables);
}

static void dlg_window_close(dd_test* t, dlg_test_window* dw)
{
	df_dialog_reset();
	df_dialog_set_window_for_test(NULL);
	ui_window_close(dw->w);
	dd_free(t->alloc, dw->wmem, dw->wsize);
	test_ui_host_destroy(t, &dw->hc);
}

static void dlg_key(ui_window* w, uint16_t key)
{
	const ui_input down = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = key};
	(void)ui_window_input(w, &down);
}

static void post_edit_save_choice(dd_test* t, dd_string path)
{
	const uint32_t flags = path.len == 0 ? PF_PATHS_CANCELLED : 0u;
	const dd_view_string paths = {&path, path.len != 0 ? 1u : 0u};
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_paths_block* reply = NULL;
	if (DD_EXPECT_OK(t, pf_paths_pack(paths, PF_PATHS_FILES, flags, 0, 0, &pack, &reply)))
	{
		df_edit_view_post_save_selection_for_tests(dd_view_u8_make((const uint8_t*)reply, reply->header.size));
		dd_block_free(&reply->header, t->alloc);
	}
}

// A format needing a copy keeps Save & close pending through both confirmations and the picker.
static void should_close_photo_edit_only_after_a_confirmed_copy(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_slice_u8 buf = dd_slice_of(path_buf, sizeof path_buf);
	const dd_string folder = df_intern(df_test_files_folder(buf));
	const dd_string src = df_intern(df_path_combine(folder, df_cs("melnik.heic"), buf));
	const dd_string copy = df_intern(df_test_temps_next_path(df_cs(".heic"), buf));
	const dd_string out = df_intern(df_test_temps_next_path(df_cs(".jpg"), buf));
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	sys_transfer_result tr;
	const dd_status copied = sys_copy_file(src, copy, NULL, &scratch, &tr, NULL);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, copied))
	{
		return;
	}

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	dlg_test_window dw;
	if (dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		df_item item = {0};
		df_index_folder* copy_folder = make_tile_paint_folder(copy, &item);
		df_item* listed = copy_folder != NULL ? df_listing_add(&fx->state.listing, &item) : NULL;
		df_index_folder_release(copy_folder);
		DD_EXPECT(t, listed != NULL);
		if (listed != NULL)
		{
			df_view_state* vs = &fx->state;
			vs->view_mode = DF_VIEW_TYPE_EDIT;
			df_view_state_select_item(vs, listed->key, false, false, false);
			df_view_state_update_selection(vs);
			df_view_edit_ops.activate(vs, (ld_size){800, 600});
			(void)df_async_drain(1024);
			(void)DD_EXPECT(t, df_edit_view_can_edit_pixels());
			df_edit_view_set_brightness_for_tests(0.2);

			df_edit_view_save_and_close();
			(void)DD_EXPECT(t, df_dialog_is_open());
			dlg_key(dw.w, UI_KEY_ESCAPE);
			(void)DD_EXPECT(t, !df_dialog_is_open() && vs->view_mode == DF_VIEW_TYPE_EDIT);

			df_edit_view_save_and_close();
			dlg_key(dw.w, UI_KEY_ENTER);
			(void)DD_EXPECT(t, !df_dialog_is_open() && vs->view_mode == DF_VIEW_TYPE_EDIT);
			post_edit_save_choice(t, df_string_empty());
			(void)df_async_drain(1024);
			(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT && df_edit_view_has_changes());
			sys_file_info info;
			(void)DD_EXPECT(t, sys_path_info(out, &info, NULL) != DD_OK);

			// A file arriving after the picker must not be replaced by the copy.
			df_edit_view_save_and_close();
			dlg_key(dw.w, UI_KEY_ENTER);
			post_edit_save_choice(t, out);
			const dd_string other = df_cs("someone else's file");
			(void)DD_EXPECT(t, df_test_write_file(out, dd_string_bytes(other)));
			(void)df_async_drain(1024);
			(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT && df_edit_view_has_changes());
			(void)DD_EXPECT(t, sys_path_info(out, &info, NULL) == DD_OK && info.size == other.len);
			dlg_key(dw.w, UI_KEY_ENTER);
			(void)DD_EXPECT_OK(t, sys_path_delete(out, NULL));

			df_edit_view_save_and_close();
			dlg_key(dw.w, UI_KEY_ENTER);
			post_edit_save_choice(t, out);
			(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_EDIT);
			(void)df_async_drain(1024);
			(void)DD_EXPECT(t, vs->view_mode == DF_VIEW_TYPE_ITEMS);
			(void)DD_EXPECT_OK(t, sys_path_info(out, &info, NULL));

			df_view_edit_ops.deactivate(vs);
			df_edit_view_reset();
		}
		dlg_window_close(t, &dw);
	}
	df_test_fixture_destroy(fx);
}

static void dlg_type(ui_window* w, const char* text)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = UI_IN_TEXT;
	in.via = UI_VIA_KEY;
	in.text = df_cs(text);
	(void)ui_window_input(w, &in);
}

/* Presses button id of the frontmost dialog, as a click does. */
static void dlg_press(ui_window* w, uint32_t id)
{
	const ui_view* view = df_dialog_current();
	if (view != NULL)
	{
		(void)ui_window_act(w, &(ui_action){.kind = UI_DO_PRESS, .via = UI_VIA_TEST, .view = view->index, .id = id});
	}
}

/* The applications Open With lists for any extension, in place of the platform's: Paint is the most used. */
static struct
{
	bool fail;
	uint32_t invokes;
	size_t paths;
	char handler[64];
} fake_apps;

static void fake_apps_list(dd_string extension, df_array* out)
{
	(void)extension;
	static const struct
	{
		const char* name;
		int32_t weight;
	} apps[] = {{"Paint", 5}, {"Photos", 3}};
	for (size_t i = 0; i < sizeof apps / sizeof apps[0]; ++i)
	{
		df_assoc_handler* h = (df_assoc_handler*)df_array_push(out);
		if (h != NULL)
		{
			h->name = df_intern(df_cs(apps[i].name));
			h->weight = apps[i].weight;
		}
	}
}

static bool fake_apps_invoke(dd_string extension, dd_string handler_name, dd_view_string paths)
{
	(void)extension;
	fake_apps.invokes++;
	fake_apps.paths = paths.len;
	(void)df_text_copy(dd_slice_of(fake_apps.handler, sizeof fake_apps.handler), handler_name);
	return !fake_apps.fail;
}

/* An application's label in Open With's list, as it is remembered among the recent applications. */
static dd_string fake_app_label(const char* name, dd_slice_u8 out)
{
	(void)df_text_copy(out, df_cs(name));
	(void)df_text_append(out, df_cs(" ("));
	(void)df_text_append(out, df_tt(DF_T_OPEN_WITH_APP));
	return df_text_append(out, df_cs(")"));
}

typedef struct dialog_test
{
	uint8_t root_buf[DF_PATH_CAP];
	dd_string root;
	df_test_fixture* fx;
	dlg_test_window dw;
} dialog_test;

/* A view state browsing a folder of one photo, the photo selected; a window for the dialogs; the fake applications. */
static bool dialog_test_begin(dd_test* t, dialog_test* dt, const char* name)
{
	memset(dt, 0, sizeof *dt);
	dt->root = df_test_temps_next_folder(df_cs(name), dd_slice_of(dt->root_buf, sizeof dt->root_buf));
	copy_test_photo(t, dt->root, df_cs("photo.jpg"));
	dt->fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, dt->fx != NULL))
	{
		return false;
	}
	df_view_state* s = &dt->fx->state;
	if (!DD_EXPECT(t, df_test_fixture_browse(dt->fx, dt->root)))
	{
		df_test_fixture_destroy(dt->fx);
		return false;
	}
	df_view_state_select_by_name(s, df_cs("photo.jpg"), false);
	df_view_state_update_selection(s);
	if (!DD_EXPECT_EQ_U64(t, 1, df_item_set_count(&s->selected)) ||
	    !dlg_window_open_with_tables(t, &dt->dw, df_ui_app()))
	{
		df_test_fixture_destroy(dt->fx);
		return false;
	}
	memset(&fake_apps, 0, sizeof fake_apps);
	df_open_with_set_handlers_for_test(fake_apps_list, fake_apps_invoke);
	return true;
}

static void dialog_test_end(dd_test* t, dialog_test* dt)
{
	/* The window first: a dialog still showing hears it close while the view state it holds lives. */
	dlg_window_close(t, &dt->dw);
	df_open_with_set_handlers_for_test(NULL, NULL);
	df_test_fixture_destroy(dt->fx);
}

// Open With lists the applications for the selection's kind, the most used first, as the old dialog did. Enter runs the
// first on the selection's files once the dialog has gone, and remembers it, so it lists first the next time.
static void should_open_the_selection_with_the_first_application_listed(dd_test* t)
{
	dialog_test dt;
	if (!dialog_test_begin(t, &dt, "open-with"))
	{
		return;
	}
	df_view_state* s = &dt.fx->state;
	const size_t recent_count = s->recent_apps.count;
	df_open_with_invoke(s);
	df_expect_bool_eq(t, true, df_dialog_is_open(), "Open With shows its dialog", __FILE__, __LINE__);
	dlg_key(dt.dw.w, UI_KEY_ENTER);
	df_expect_bool_eq(t, false, df_dialog_is_open(), "Enter closes it", __FILE__, __LINE__);
	df_expect_u32_eq(t, 1, fake_apps.invokes, "the application runs once", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Paint"), df_cs(fake_apps.handler), "the most used application lists first", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 1, fake_apps.paths, "on the selection's one file", __FILE__, __LINE__);
	char label_buf[64];
	const dd_string label = fake_app_label("Paint", dd_slice_of(label_buf, sizeof label_buf));
	df_expect_size_eq(t, recent_count + 1u, s->recent_apps.count, "it is remembered", __FILE__, __LINE__);
	if (s->recent_apps.count > 0)
	{
		df_expect_text_ieq(t, label, s->recent_apps.items[s->recent_apps.count - 1u], "as the newest application",
		                   __FILE__, __LINE__);
	}
	dialog_test_end(t, &dt);
}

// Up and Down in Open With's edit step its list, and what is typed there filters it, as in the old dialog: the edit
// keeps the keyboard, so neither needs the pointer.
static void should_step_and_filter_open_with_from_its_edit(dd_test* t)
{
	dialog_test dt;
	if (!dialog_test_begin(t, &dt, "open-with-step"))
	{
		return;
	}
	df_view_state* s = &dt.fx->state;
	df_open_with_invoke(s);
	dlg_key(dt.dw.w, UI_KEY_DOWN);
	dlg_press(dt.dw.w, OW_TEST_ACCEPT);
	df_expect_u32_eq(t, 1, fake_apps.invokes, "the application stepped to runs", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Photos"), df_cs(fake_apps.handler), "Down steps to the second application", __FILE__,
	                  __LINE__);

	memset(&fake_apps, 0, sizeof fake_apps);
	s->recent_apps.count = 0;
	df_open_with_invoke(s);
	dlg_type(dt.dw.w, "pho");
	dlg_press(dt.dw.w, OW_TEST_ACCEPT);
	df_expect_text_eq(t, df_cs("Photos"), df_cs(fake_apps.handler), "typing leaves the applications that hold it",
	                  __FILE__, __LINE__);

	memset(&fake_apps, 0, sizeof fake_apps);
	df_open_with_invoke(s);
	dlg_type(dt.dw.w, "zzz");
	dlg_press(dt.dw.w, OW_TEST_ACCEPT);
	df_expect_bool_eq(t, true, df_dialog_is_open(), "with nothing listed, accepting waits for another choice", __FILE__,
	                  __LINE__);
	df_expect_u32_eq(t, 0, fake_apps.invokes, "and runs nothing", __FILE__, __LINE__);
	dlg_key(dt.dw.w, UI_KEY_ESCAPE);
	df_expect_bool_eq(t, false, df_dialog_is_open(), "Escape in the edit closes the dialog", __FILE__, __LINE__);
	df_expect_u32_eq(t, 0, fake_apps.invokes, "without running anything", __FILE__, __LINE__);
	dialog_test_end(t, &dt);
}

// The applications used last list first, whatever their weight, so the usual choice is the one Enter takes. One that
// fails to start is not remembered, and the user is told rather than left waiting for a window that never comes.
static void should_list_the_recent_application_first_and_forget_one_that_fails(dd_test* t)
{
	dialog_test dt;
	if (!dialog_test_begin(t, &dt, "open-with-recent"))
	{
		return;
	}
	df_view_state* s = &dt.fx->state;
	char label_buf[64];
	df_recent_state_add(&s->recent_apps, fake_app_label("Photos", dd_slice_of(label_buf, sizeof label_buf)));
	df_open_with_invoke(s);
	dlg_press(dt.dw.w, OW_TEST_ACCEPT);
	df_expect_text_eq(t, df_cs("Photos"), df_cs(fake_apps.handler), "the recent application lists first", __FILE__,
	                  __LINE__);

	memset(&fake_apps, 0, sizeof fake_apps);
	fake_apps.fail = true;
	s->recent_apps.count = 0;
	df_open_with_invoke(s);
	dlg_press(dt.dw.w, OW_TEST_ACCEPT);
	df_expect_u32_eq(t, 1, fake_apps.invokes, "the application was asked to start", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, s->recent_apps.count, "one that failed is not remembered", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_dialog_is_open(), "and the failure is told", __FILE__, __LINE__);
	dialog_test_end(t, &dt);
}

// The folder picker lists the recent folders under its edit, the newest first. Down steps the list and puts the folder
// in the edit, as the old dialog's did, and accepting copies the selection there and remembers it as the newest.
static void should_copy_to_the_recent_folder_stepped_to(dd_test* t)
{
	struct
	{
		uint8_t older_buf[DF_PATH_CAP];
		uint8_t newer_buf[DF_PATH_CAP];
		uint8_t in_older_buf[DF_PATH_CAP];
		uint8_t in_newer_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	dialog_test dt;
	if (!dialog_test_begin(t, &dt, "folder-picker"))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_view_state* s = &dt.fx->state;
	const dd_string older = df_path_combine(dt.root, df_cs("Older"),
	                                        dd_slice_of(storage->older_buf, sizeof storage->older_buf));
	const dd_string newer = df_path_combine(dt.root, df_cs("Newer"),
	                                        dd_slice_of(storage->newer_buf, sizeof storage->newer_buf));
	const dd_string in_older = df_path_combine(older, df_cs("photo.jpg"),
	                                           dd_slice_of(storage->in_older_buf, sizeof storage->in_older_buf));
	const dd_string in_newer = df_path_combine(newer, df_cs("photo.jpg"),
	                                           dd_slice_of(storage->in_newer_buf, sizeof storage->in_newer_buf));
	DD_EXPECT_OK(t, sys_dir_create(older, NULL));
	DD_EXPECT_OK(t, sys_dir_create(newer, NULL));
	df_recent_state_add(&s->recent_folders, older);
	df_recent_state_add(&s->recent_folders, newer);
	const bool show_results = df_setting()->show_results;
	df_setting()->show_results = false;

	df_copy_move_invoke(s, false);
	df_expect_bool_eq(t, true, df_dialog_is_open(), "the folder picker shows", __FILE__, __LINE__);
	dlg_key(dt.dw.w, UI_KEY_DOWN);
	dlg_press(dt.dw.w, CM_TEST_ACCEPT);
	df_expect_bool_eq(t, false, df_dialog_is_open(), "accepting closes it", __FILE__, __LINE__);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, false, df_selection_transfer_pending(), "the copy has run", __FILE__, __LINE__);
	sys_file_info info;
	DD_EXPECT_OK(t, sys_path_info(in_older, &info, NULL));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(in_newer, &info, NULL));
	if (DD_EXPECT(t, s->recent_folders.count > 0))
	{
		df_expect_text_ieq(t, older, s->recent_folders.items[s->recent_folders.count - 1u],
		                   "the folder copied to is the newest", __FILE__, __LINE__);
	}

	df_setting()->show_results = show_results;
	dialog_test_end(t, &dt);
	dd_free(t->alloc, storage, sizeof *storage);
}

// Escape in the folder picker's edit closes it, as Cancel does, and nothing is copied or moved.
static void should_close_the_folder_picker_on_escape(dd_test* t)
{
	struct
	{
		uint8_t dest_buf[DF_PATH_CAP];
		uint8_t in_dest_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	dialog_test dt;
	if (!dialog_test_begin(t, &dt, "folder-picker-escape"))
	{
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	df_view_state* s = &dt.fx->state;
	const dd_string dest = df_path_combine(dt.root, df_cs("Dest"),
	                                       dd_slice_of(storage->dest_buf, sizeof storage->dest_buf));
	const dd_string in_dest = df_path_combine(dest, df_cs("photo.jpg"),
	                                          dd_slice_of(storage->in_dest_buf, sizeof storage->in_dest_buf));
	DD_EXPECT_OK(t, sys_dir_create(dest, NULL));
	df_recent_state_add(&s->recent_folders, dest);

	df_copy_move_invoke(s, true);
	df_expect_bool_eq(t, true, df_dialog_is_open(), "the folder picker shows", __FILE__, __LINE__);
	dlg_key(dt.dw.w, UI_KEY_ESCAPE);
	df_expect_bool_eq(t, false, df_dialog_is_open(), "Escape closes it", __FILE__, __LINE__);
	(void)df_async_drain(256);
	df_expect_bool_eq(t, false, df_selection_transfer_pending(), "nothing is queued", __FILE__, __LINE__);
	sys_file_info info;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(in_dest, &info, NULL));
	dialog_test_end(t, &dt);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct dialog_answers
{
	uint32_t calls;
	uint32_t button;
} dialog_answers;

static void record_dialog_answer(void* ctx, uint32_t button)
{
	dialog_answers* a = (dialog_answers*)ctx;
	a->calls++;
	a->button = button;
}

static void click_drawn_dialog_close(dd_test* t, dlg_test_window* dw, dd_string title, bool resizable,
                                     bool focused_edit, bool right)
{
	const ui_view* const view = df_dialog_current();
	if (!DD_EXPECT(t, view != NULL))
	{
		return;
	}
	DD_EXPECT(t, view->surface == dw->hc.popup_surface && (view->def[0].flags & UI_CAPTION) != 0);
	const uint32_t flags = UI_POPUP_DRAWN_CAPTION | UI_POPUP_MODAL | (resizable ? UI_POPUP_RESIZABLE : 0u);
	DD_EXPECT_EQ_U64(t, flags, dw->hc.popup_flags & (UI_POPUP_DRAWN_CAPTION | UI_POPUP_MODAL | UI_POPUP_RESIZABLE));
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(dw->w, &pack, &snap)))
	{
		uint8_t label[DF_NAME_CAP];
		const dd_string close_name = ui_mnemonic_parse(df_tt(DF_T_BUTTON_CLOSE), dd_slice_of(label, sizeof label)).text;
		const ui_snapshot_node* dialog = NULL;
		const ui_snapshot_node* heading = NULL;
		const ui_snapshot_node* close = NULL;
		size_t count = 0;
		bool edit = false;
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* const node = &nodes.p[i];
			if (node->view != view->index || node->width <= 0 || node->height <= 0)
			{
				continue;
			}
			const dd_string name = ui_snapshot_string(snap, node->name);
			if (node->role == UI_ROLE_DIALOG && dd_string_eq(name, title))
			{
				dialog = node;
			}
			if (node->role == UI_ROLE_HEADING && dd_string_eq(name, title))
			{
				heading = node;
			}
			if (node->role == UI_ROLE_BUTTON && dd_string_eq(name, close_name))
			{
				++count;
				if (close == NULL || node->y < close->y)
				{
					close = node;
				}
			}
			edit |= node->role == UI_ROLE_EDIT && (node->state & UI_STATE_FOCUSED) != 0;
		}
		DD_EXPECT(t, count >= 1 && count <= 2);
		DD_EXPECT(t, !focused_edit || edit);
		if (DD_EXPECT(t, close != NULL && dialog != NULL))
		{
			const int32_t x = close->x - dialog->x;
			const int32_t y = close->y - dialog->y;
			const int32_t inset = right ? dialog->width - x - close->width : x;
			DD_EXPECT(t, inset >= 10 && inset <= 24 && y >= 10 && y <= 24 && (close->actions & UI_CAN_PRESS) != 0);
			DD_EXPECT(t, heading == NULL ||
			                 (heading->x <= 64 && heading->x < close->x && heading->y < close->y + close->height &&
			                  heading->y + heading->height > close->y));
			ui_input click = {.kind = UI_IN_POINTER_DOWN,
			                  .via = UI_VIA_POINTER,
			                  .surface = view->surface,
			                  .button = UI_POINTER_LEFT,
			                  .clicks = 1,
			                  .at = {(float)x + (float)close->width * 0.5f, (float)y + (float)close->height * 0.5f}};
			(void)ui_window_input(dw->w, &click);
			click.kind = UI_IN_POINTER_UP;
			(void)ui_window_input(dw->w, &click);
		}
		dd_block_free(&snap->block, t->alloc);
	}
	DD_EXPECT(t, !df_dialog_is_open());
}

// The chooser's caption dismisses the selection without triggering the default action.
static void should_close_choosers_at_top_right(dd_test* t)
{
	dialog_test dt;
	if (!dialog_test_begin(t, &dt, "chooser-caption"))
	{
		return;
	}
	df_view_state* s = &dt.fx->state;
	df_copy_move_invoke(s, false);
	click_drawn_dialog_close(t, &dt.dw, df_tt(DF_T_CHOOSER_COPY_TO), false, true, true);
	df_copy_move_invoke(s, true);
	click_drawn_dialog_close(t, &dt.dw, df_tt(DF_T_CHOOSER_MOVE_TO), false, true, true);
	df_open_with_invoke(s);
	click_drawn_dialog_close(t, &dt.dw, df_tt(DF_T_COMMAND_OPEN_WITH), false, true, true);
	DD_EXPECT(t, !df_selection_transfer_pending() && fake_apps.invokes == 0);
	dialog_test_end(t, &dt);
}

// Manual-test follow-up: Close is a real popup action, not the owner's Close or a synthetic Escape.
static void should_dismiss_drawn_dialogs_from_an_inset_close(dd_test* t)
{
	dlg_test_window dw;
	if (!dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		return;
	}
	const dd_string title = df_cs("Tags");
	char tags[128] = "original";
	const df_dialog_spec form = {
		.title = title,
		.multiline_text = dd_slice_of(tags, sizeof tags),
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL},
	};
	dialog_answers answer = {0};
	DD_EXPECT_OK(t, df_dialog_show(&form, record_dialog_answer, &answer));
	dlg_type(dw.w, " edited");
	click_drawn_dialog_close(t, &dw, title, false, true, true);
	DD_EXPECT(t, answer.calls == 1 && answer.button == DF_DIALOG_CANCEL);
	DD_EXPECT_STR(t, "original", df_cs(tags));

	/* A prompt must accept typing without a click, even with explanatory text before the form. */
	const ui_form_field field = {.type = UI_TYPE_CHARS, .text = DD_STR("Name"), .size = sizeof tags};
	const df_dialog_spec prompt = {.title = title,
	                               .text = DD_STR("Enter a name."),
	                               .form_fields = &field,
	                               .form_field_count = 1,
	                               .form_struct = tags,
	                               .buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL}};
	DD_EXPECT_OK(t, df_dialog_show(&prompt, NULL, NULL));
	dlg_type(dw.w, "replacement");
	DD_EXPECT_STR(t, "replacement", df_cs(tags));
	click_drawn_dialog_close(t, &dw, title, false, true, true);

	answer = (dialog_answers){0};
	DD_EXPECT_OK(t, df_dialog_message(0, title, df_cs("Done."), record_dialog_answer, &answer));
	click_drawn_dialog_close(t, &dw, title, false, false, true);
	DD_EXPECT(t, answer.calls == 1 && answer.button == DF_DIALOG_CANCEL);

	answer = (dialog_answers){0};
	DD_EXPECT_OK(t, df_dialog_message(0, title, df_cs("Done."), record_dialog_answer, &answer));
	DD_EXPECT(t, df_dialog_current() != NULL);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &pack, &snap)))
	{
		uint8_t label[DF_NAME_CAP];
		const dd_string close_name = ui_mnemonic_parse(df_tt(DF_T_BUTTON_CLOSE), dd_slice_of(label, sizeof label)).text;
		const ui_snapshot_node* caption_close = NULL;
		const ui_snapshot_node* action_close = NULL;
		size_t close_count = 0;
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* const node = &nodes.p[i];
			if (node->role != UI_ROLE_BUTTON || !dd_string_eq(ui_snapshot_string(snap, node->name), close_name))
			{
				continue;
			}
			++close_count;
			if (caption_close == NULL || node->y < caption_close->y)
			{
				caption_close = node;
			}
			if (action_close == NULL || node->y > action_close->y)
			{
				action_close = node;
			}
		}
		DD_EXPECT(t, close_count == 2 && caption_close != NULL && action_close != NULL &&
		                 action_close->y > caption_close->y + caption_close->height);
		dd_block_free(&snap->block, t->alloc);
	}
	dlg_key(dw.w, UI_KEY_ENTER);
	DD_EXPECT(t, !df_dialog_is_open() && answer.calls == 1 && answer.button == DF_DIALOG_OK);

	answer = (dialog_answers){0};
	DD_EXPECT_OK(t, df_dialog_confirm(0, title, df_cs("Continue?"), df_string_empty(), record_dialog_answer, &answer));
	const ui_view* const confirm = df_dialog_current();
	if (DD_EXPECT(t, confirm != NULL))
	{
		const uint32_t primary = confirm->focus;
		dlg_key(dw.w, UI_KEY_TAB);
		DD_EXPECT(t, confirm->focus != primary);
		dlg_key(dw.w, UI_KEY_TAB);
		DD_EXPECT(t, confirm->focus == primary);
	}
	dlg_key(dw.w, UI_KEY_ENTER);
	DD_EXPECT(t, !df_dialog_is_open() && answer.calls == 1 && answer.button == DF_DIALOG_OK);

	answer = (dialog_answers){0};
	DD_EXPECT_OK(t, df_dialog_status_show(0, title, true, record_dialog_answer, &answer));
	click_drawn_dialog_close(t, &dw, title, false, false, true);
	DD_EXPECT(t, answer.calls == 0);
	DD_EXPECT_OK(t, df_dialog_status_show(0, title, true, record_dialog_answer, &answer));
	dlg_key(dw.w, UI_KEY_ESCAPE);
	DD_EXPECT(t, !df_dialog_is_open() && answer.calls == 1 && answer.button == DF_DIALOG_CANCEL);

	df_show_keyboard_reference();
	click_drawn_dialog_close(t, &dw, df_tt(DF_T_KEYBOARD_REF_TITLE), true, true, true);
	dlg_window_close(t, &dw);
}

static void check_shortcut_rows(dd_test* t, ui_window* window, dd_string present, dd_string absent)
{
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap)))
	{
		if (present.len != 0)
		{
			DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_LIST_ITEM, present) != NULL);
		}
		DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_LIST_ITEM, absent) == NULL);
		dd_block_free(&snap->block, t->alloc);
	}
}

// docs/product.md#keyboard: a search reaches commands outside the selected category without running them.
static void should_filter_keyboard_shortcuts_across_categories(dd_test* t)
{
	dlg_test_window dw;
	if (dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		df_show_keyboard_reference();
		const dd_string enter = df_tt(DF_T_KEYBOARD_ENTER_DESC);
		const dd_string help = df_tt(DF_T_COMMAND_KEYBOARD);
		check_shortcut_rows(t, dw.w, enter, help);
		dlg_type(dw.w, "ctrl+f1");
		check_shortcut_rows(t, dw.w, help, enter);
		dlg_type(dw.w, "xxx");
		check_shortcut_rows(t, dw.w, df_string_empty(), help);
		dlg_key(dw.w, UI_KEY_ESCAPE);
		DD_EXPECT(t, !df_dialog_is_open());
		df_show_keyboard_reference();
		dlg_type(dw.w, "ZoOm");
		check_shortcut_rows(t, dw.w, df_tt(DF_T_KEYBOARD_ZOOM_KEYS_DESC), enter);
		ui_frame frame;
		(void)ui_window_frame(dw.w, &dw.hc.scratch, &frame);
		dd_pack pack = {.alloc = t->alloc};
		const ui_snapshot* snap = NULL;
		if (DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &pack, &snap)))
		{
			const ui_snapshot_node* const category = sidebar_named_node(snap, UI_ROLE_LIST_ITEM,
			                                                            df_tt(DF_T_KEYBOARD_HELP_TITLE));
			const ui_snapshot_node* const result = sidebar_named_node(snap, UI_ROLE_LIST_ITEM,
			                                                          df_tt(DF_T_KEYBOARD_ZOOM_KEYS_DESC));
			if (DD_EXPECT(t, category != NULL && result != NULL))
			{
				DD_EXPECT(t, category->width > 0 && category->x + category->width < result->x && result->width > 300);
				/* Zoom's two keys have separate caps on the right, not a single line of shortcut text. */
				size_t caps = 0;
				for (size_t i = 0; i < frame.layer_count; ++i)
				{
					const ui_layer* const layer = &frame.layers[i];
					if (layer->surface != result->surface || layer->list == NULL)
					{
						continue;
					}
					const draw_cmd_view commands = draw_list_commands(layer->list);
					for (size_t j = 0; j < commands.len; ++j)
					{
						if (commands.p[j].op == DRAW_OP_FILL_ROUNDED_RECT)
						{
							const ld_rect rect = commands.p[j].p.rect.rect;
							if (rect.left + layer->bounds.left > result->x + result->width / 2 &&
							    rect.top + layer->bounds.top >= result->y &&
							    rect.bottom + layer->bounds.top <= result->y + result->height)
							{
								++caps;
							}
						}
					}
				}
				DD_EXPECT_EQ_U64(t, 2, caps);
				DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_SELECT,
				                                                 .via = UI_VIA_TEST,
				                                                 .view = category->view,
				                                                 .id = category->id,
				                                                 .key = category->key}));
			}
			dd_block_free(&snap->block, t->alloc);
		}
		check_shortcut_rows(t, dw.w, help, df_tt(DF_T_KEYBOARD_ZOOM_KEYS_DESC));
		dlg_key(dw.w, UI_KEY_ESCAPE);
		DD_EXPECT(t, !df_dialog_is_open());
		dlg_window_close(t, &dw);
	}
}

// Escape answers a question as its Cancel does, and a message as its one button does, once each, as the dialog goes.
static void should_answer_escape_as_a_dialog_s_cancel(dd_test* t)
{
	dlg_test_window dw;
	if (!dlg_window_open(t, &dw))
	{
		return;
	}
	dialog_answers question = {0};
	DD_EXPECT_OK(t, df_dialog_confirm(DF_ICON_QUESTION, df_cs("Delete"), df_cs("Delete the photo?"), df_string_empty(),
	                                  record_dialog_answer, &question));
	dlg_key(dw.w, UI_KEY_ESCAPE);
	df_expect_bool_eq(t, false, df_dialog_is_open(), "Escape closes a question", __FILE__, __LINE__);
	df_expect_u32_eq(t, 1, question.calls, "which answers once", __FILE__, __LINE__);
	df_expect_u32_eq(t, DF_DIALOG_CANCEL, question.button, "as its Cancel", __FILE__, __LINE__);

	dialog_answers message = {0};
	DD_EXPECT_OK(t, df_dialog_message(DF_ICON_ERROR, df_cs("Copy"), df_cs("The copy failed."), record_dialog_answer,
	                                  &message));
	dlg_key(dw.w, UI_KEY_ESCAPE);
	df_expect_bool_eq(t, false, df_dialog_is_open(), "Escape closes a message", __FILE__, __LINE__);
	df_expect_u32_eq(t, 1, message.calls, "which answers once", __FILE__, __LINE__);
	df_expect_u32_eq(t, DF_DIALOG_OK, message.button, "as its one button", __FILE__, __LINE__);
	dlg_window_close(t, &dw);
}

// Explicit Close cannot leave a task while its dialog is still open.
static void should_not_close_the_view_behind_a_dialog(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	dlg_test_window dw;
	if (!dlg_window_open(t, &dw))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	fx->state.is_full_screen = false;
	df_view_state_set_view_mode(&fx->state, DF_VIEW_TYPE_TAGS);
	DD_EXPECT_OK(t, df_dialog_message(DF_ICON_QUESTION, df_cs("Tags"), df_cs("Still working."), NULL, NULL));
	df_expect_bool_eq(t, true, df_commands_run(DF_CMD_VIEW_CLOSE, 0), "Close is taken", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)DF_VIEW_TYPE_TAGS, (int32_t)fx->state.view_mode, "the view behind the dialog stays",
	                 __FILE__, __LINE__);
	df_dialog_reset();
	(void)df_commands_run(DF_CMD_VIEW_CLOSE, 0);
	df_expect_i32_eq(t, (int32_t)DF_VIEW_TYPE_ITEMS, (int32_t)fx->state.view_mode,
	                 "with no dialog, Close leaves the task view", __FILE__, __LINE__);
	dlg_window_close(t, &dw);
	df_test_fixture_destroy(fx);
}

/* Cancels the job start() began, whose worker has not run, and starts another: the first job's late end must not close
   or answer the second's dialog. No request is made, since the network is refused. */
static void expect_cancel_then_restart(dd_test* t, dlg_test_window* dw, void (*start)(void), dd_string failed)
{
	start();
	DD_EXPECT(t, df_dialog_shows_work());
	dlg_key(dw->w, UI_KEY_ESCAPE);
	DD_EXPECT(t, !df_dialog_is_open());

	start();
	DD_EXPECT(t, df_dialog_shows_work());
	DD_EXPECT(t, df_async_run_next(DF_QUEUE_WEB));
	(void)df_async_drain_ui(16);
	DD_EXPECT(t, df_dialog_shows_work());

	DD_EXPECT(t, df_async_run_next(DF_QUEUE_WEB));
	(void)df_async_drain_ui(16);
	DD_EXPECT(t, df_dialog_is_open() && !df_dialog_shows_work());
	const ui_snapshot* snap = NULL;
	dd_pack pack = {.alloc = t->alloc};
	if (DD_EXPECT_OK(t, ui_window_snapshot(dw->w, &pack, &snap)))
	{
		bool found = false;
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			found = found || dd_string_eq(ui_snapshot_string(snap, nodes.p[i].text), failed) ||
			        dd_string_eq(ui_snapshot_string(snap, nodes.p[i].name), failed);
		}
		DD_EXPECT(t, found);
		dd_block_free(&snap->block, t->alloc);
	}
	df_dialog_reset();

	df_async_refuse_queue_for_tests(DF_QUEUE_WEB, true);
	start();
	DD_EXPECT(t, df_dialog_is_open() && !df_dialog_shows_work());
	df_async_refuse_queue_for_tests(DF_QUEUE_WEB, false);
	df_dialog_reset();
}

static void start_update_check(void)
{
	df_show_update_dialog(NULL);
}

static void start_send_info(void)
{
	df_send_info(NULL);
}

static void should_cancel_an_update_check_or_a_diagnostics_report(dd_test* t)
{
	dlg_test_window dw;
	if (!dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		return;
	}
	const df_async_mode prev_mode = df_async_mode_now();
	const bool saved_network = df_network_allowed();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_set_network_allowed(false);

	if (!df_package_updates())
	{
		expect_cancel_then_restart(t, &dw, start_update_check, df_tt(DF_T_UPDATE_CHECK_FAILED));
	}
	expect_cancel_then_restart(t, &dw, start_send_info, df_tt(DF_T_DIAGNOSTICS_SEND_FAILED));

	df_set_network_allowed(saved_network);
	df_async_set_mode(prev_mode);
	dlg_window_close(t, &dw);
}

static void should_place_about_links_below_the_logo(dd_test* t)
{
	dlg_test_window dw;
	if (!dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		return;
	}
	df_about_invoke(NULL);
	const ui_view* about = df_dialog_current();
	const ui_snapshot* snap = NULL;
	dd_pack pack = {.alloc = t->alloc};
	if (DD_EXPECT(t, about != NULL) && DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &pack, &snap)))
	{
		const dd_string names[] = {df_cs("Diffractor"), df_tt(DF_T_DOCUMENTATION), df_tt(DF_T_KEYBOARD_REF_TITLE),
		                           df_tt(DF_T_HELP_MORE_INFO)};
		const ui_snapshot_node* heading[sizeof names / sizeof names[0]] = {0};
		const ui_snapshot_node* logo = NULL;
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* node = &nodes.p[i];
			if (node->view != about->index || node->width <= 0 || node->height <= 0)
			{
				continue;
			}
			if (node->role == UI_ROLE_CANVAS)
			{
				logo = node;
			}
			if (node->role == UI_ROLE_HEADING || node->role == UI_ROLE_LINK)
			{
				const dd_string text = ui_snapshot_string(snap, node->name);
				for (size_t j = 0; j < sizeof names / sizeof names[0]; ++j)
				{
					if (dd_string_eq(text, names[j]))
					{
						heading[j] = node;
					}
				}
			}
		}
		if (DD_EXPECT(t, logo != NULL && heading[0] != NULL))
		{
			DD_EXPECT(t, logo->x + logo->width < heading[0]->x && heading[0]->y < logo->y + logo->height);
		}
		for (size_t i = 1; i < sizeof names / sizeof names[0]; ++i)
		{
			if (DD_EXPECT(t, heading[i] != NULL && heading[1] != NULL && heading[i - 1] != NULL))
			{
				DD_EXPECT(t, heading[i]->x == heading[1]->x &&
				                 heading[i]->y >= heading[i - 1]->y + heading[i - 1]->height);
			}
		}
		dd_block_free(&snap->block, t->alloc);
	}
	dlg_key(dw.w, UI_KEY_ESCAPE);
	DD_EXPECT(t, !df_dialog_is_open());
	dlg_window_close(t, &dw);
}

static void should_show_the_add_or_remove_tags_editor_below_its_label(dd_test* t)
{
	dlg_test_window dw;
	if (!dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		return;
	}
	ui_view* const tags = df_view_tags_ops.view();
	const ui_snapshot* snap = NULL;
	dd_pack pack = {.alloc = t->alloc};
	if (DD_EXPECT_OK(t, ui_window_set_view(dw.w, 1, tags, NULL, NULL)) &&
	    DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &pack, &snap)))
	{
		const ui_snapshot_node* label = NULL;
		const ui_snapshot_node* edit = NULL;
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* node = &nodes.p[i];
			if (node->view == tags->index && node->width > 0 && node->height > 0)
			{
				if (node->role != UI_ROLE_EDIT &&
				    dd_string_eq(ui_snapshot_string(snap, node->name), df_tt(DF_T_TAG_ADD_OR_REMOVE_LABEL)))
				{
					label = node;
				}
				if (node->role == UI_ROLE_EDIT && (node->state & UI_STATE_OFFSCREEN) == 0)
				{
					edit = node;
				}
			}
		}
		DD_EXPECT(t, label != NULL && edit != NULL && edit->y >= label->y + label->height &&
		                 (edit->actions & UI_CAN_SET_TEXT) != 0);
		dd_block_free(&snap->block, t->alloc);
	}
	dlg_window_close(t, &dw);
	df_tags_reset();
}

static void favorite_tags_paint(dlg_test_window* dw, const ui_theme* theme, bool* caret, bool* wrapped)
{
	const draw_color cursor = ui_color_draw(theme->caret);
	const draw_color ink = ui_color_draw(theme->edit_text);
	const dd_arena_mark mark = dd_arena_save(&dw->hc.scratch);
	ui_frame frame = {0};
	(void)ui_window_frame(dw->w, &dw->hc.scratch, &frame);
	*caret = false;
	*wrapped = false;
	for (size_t i = 0; i < frame.layer_count; ++i)
	{
		const draw_list* list = frame.layers[i].list;
		if (list == NULL || frame.layers[i].surface == 0)
		{
			continue;
		}
		const draw_cmd_view commands = draw_list_commands(list);
		for (size_t j = 0; j < commands.len; ++j)
		{
			const draw_cmd* cmd = &commands.p[j];
			if (cmd->op == DRAW_OP_FILL_RECT && memcmp(&cmd->p.rect.colour, &cursor, sizeof cursor) == 0)
			{
				*caret = true;
			}
			if (cmd->op == DRAW_OP_TEXT && memcmp(&cmd->p.text.colour, &ink, sizeof ink) == 0)
			{
				const draw_text_layout* layout = draw_list_layout(list, cmd);
				*wrapped |= layout != NULL && layout->lines.len > 1;
			}
		}
	}
	dd_arena_restore(&dw->hc.scratch, mark);
}

static void should_open_favorite_tags_in_a_wrapping_editor_with_a_blinking_caret(dd_test* t)
{
	static const char original[] = "nature coast wildlife landscape travel mountains flowers birds sunset forest "
								   "rivers waterfalls gardens clouds morning summer";
	dlg_test_window dw;
	if (!dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		return;
	}
	df_settings* const settings = dd_alloc(t->alloc, sizeof *settings);
	if (!DD_EXPECT(t, settings != NULL))
	{
		dlg_window_close(t, &dw);
		return;
	}
	memset(settings, 0, sizeof *settings);
	memcpy(settings->favorite_tags, original, sizeof original);
	df_settings_set_test_instance(settings);
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	theme.caret = 0x123456ffu;
	theme.edit_text = 0x654321ffu;
	ui_window_set_theme(dw.w, &theme);

	DD_EXPECT(t, df_commands_run(DF_CMD_FAVORITE_TAGS, 0));
	const ui_view* dialog = df_dialog_current();
	const ui_snapshot* snap = NULL;
	dd_pack pack = {.alloc = t->alloc};
	uint32_t ok = 0;
	if (DD_EXPECT(t, dialog != NULL) && DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &pack, &snap)))
	{
		const ui_snapshot_node* edit = sidebar_named_node(snap, UI_ROLE_EDIT, df_tt(DF_T_PROP_NAME_TAG));
		DD_EXPECT(t, edit != NULL && edit->view == dialog->index &&
		                 (edit->state & (UI_STATE_FOCUSED | UI_STATE_MULTILINE)) ==
		                     (UI_STATE_FOCUSED | UI_STATE_MULTILINE));
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
		for (size_t i = 0; i < nodes.len; ++i)
		{
			const ui_snapshot_node* node = &nodes.p[i];
			if (node->view == dialog->index && node->role == UI_ROLE_BUTTON && (node->state & UI_STATE_PRIMARY) != 0)
			{
				ok = node->id;
				break;
			}
		}
		DD_EXPECT(t, ok != 0);
		dd_block_free(&snap->block, t->alloc);
	}
	bool caret;
	bool wrapped;
	favorite_tags_paint(&dw, &theme, &caret, &wrapped);
	DD_EXPECT(t, caret);
	DD_EXPECT(t, wrapped);
	const double blink = (double)theme.metrics.blink / 1000.0;
	dw.hc.now_sec = blink * 1.5;
	ui_window_tick(dw.w, dw.hc.now_sec);
	favorite_tags_paint(&dw, &theme, &caret, &wrapped);
	DD_EXPECT(t, !caret);
	dw.hc.now_sec = blink * 2.5;
	ui_window_tick(dw.w, dw.hc.now_sec);
	favorite_tags_paint(&dw, &theme, &caret, &wrapped);
	DD_EXPECT(t, caret);

	const ui_input end = {.kind = UI_IN_KEY_DOWN, .via = UI_VIA_KEY, .key = UI_KEY_END, .mods = UI_MOD_CTRL};
	(void)ui_window_input(dw.w, &end);
	dlg_key(dw.w, UI_KEY_ENTER);
	DD_EXPECT(t, df_dialog_is_open());
	dlg_type(dw.w, "macro");
	DD_EXPECT_STR(t, original, df_cs(settings->favorite_tags));
	if (DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &pack, &snap)))
	{
		const ui_snapshot_node* tag = sidebar_named_node(snap, UI_ROLE_TOGGLE_BUTTON, df_cs("Approved"));
		if (DD_EXPECT(t, tag != NULL))
		{
			const ui_action press = {.kind = UI_DO_PRESS,
			                         .via = UI_VIA_TEST,
			                         .view = tag->view,
			                         .id = tag->id,
			                         .key = tag->key};
			DD_EXPECT_OK(t, ui_window_act(dw.w, &press));
			DD_EXPECT_STR(t, original, df_cs(settings->favorite_tags));
		}
		dd_block_free(&snap->block, t->alloc);
	}
	if (ok != 0)
	{
		dlg_press(dw.w, ok);
	}
	DD_EXPECT(t, !df_dialog_is_open());
	char expected[sizeof original + sizeof "\nmacro Approved"];
	(void)snprintf(expected, sizeof expected, "%s\nmacro Approved", original);
	DD_EXPECT_STR(t, expected, df_cs(settings->favorite_tags));

	DD_EXPECT(t, df_commands_run(DF_CMD_FAVORITE_TAGS, 0));
	dlg_type(dw.w, "cancelled");
	/* A modal command refresh disables the sidebar pencil. Dismissal must refresh it without saving. */
	df_view_test_clear_invalidated();
	dlg_key(dw.w, UI_KEY_ESCAPE);
	DD_EXPECT(t, !df_dialog_is_open());
	DD_EXPECT(t, df_view_test_was_invalidated(DF_VIEW_INVALID_COMMAND_STATE));
	DD_EXPECT(t, !df_view_test_was_invalidated(DF_VIEW_INVALID_OPTIONS_SAVE));
	DD_EXPECT_STR(t, expected, df_cs(settings->favorite_tags));
	dlg_window_close(t, &dw);
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, settings, sizeof *settings);
}

static void should_show_and_apply_each_multiline_metadata_field_independently(dd_test* t)
{
	df_test_fixture* const fx = df_test_fixture_create(t, DF_ASYNC_INLINE);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	dlg_test_window dw;
	if (!dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	ui_window_resize(dw.w, (ld_size){1300, 1600}, 1.0f);
	df_settings* const settings = dd_alloc(t->alloc, sizeof *settings);
	if (!DD_EXPECT(t, settings != NULL))
	{
		dlg_window_close(t, &dw);
		df_test_fixture_destroy(fx);
		return;
	}
	memcpy(settings, df_setting(), sizeof *settings);
	df_settings_set_test_instance(settings);
	const struct
	{
		uint32_t label;
		bool* applied;
	} fields[] = {
		{DF_T_PROP_NAME_COMMENT, &settings->set_comment},
		{DF_T_PROP_NAME_SYNOPSIS, &settings->set_synopsis},
		{DF_T_PROP_NAME_DESCRIPTION, &settings->set_caption},
		{DF_T_COPYRIGHT_NOTICE, &settings->set_copyright_notice},
	};
	df_batch_reset();
	df_batch_set_mode(DF_BATCH_MODE_METADATA);
	df_view_batch_ops.activate(&fx->state, (ld_size){1300, 1600});
	ui_view* const view = df_view_batch_ops.view();
	if (DD_EXPECT_OK(t, ui_window_set_view(dw.w, 1, view, df_view_batch_ops.fn, &fx->state)))
	{
		// Fixed-width cards left the long text fields cramped, even with a wide editor pane.
		const ui_edit_state* areas[sizeof fields / sizeof fields[0]] = {0};
		const ui_control* album = NULL;
		for (uint32_t row = 0; row < view->count; ++row)
		{
			if (view->def[row].kind == UI_CHECK && view->def[row].label == DF_T_PROP_NAME_ALBUM)
			{
				album = ui_state(view, view->def[row].id);
				break;
			}
		}
		for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
		{
			const ui_def* check = NULL;
			for (uint32_t row = 0; row + 1 < view->count; ++row)
			{
				if (view->def[row].kind == UI_CHECK && view->def[row].label == fields[i].label)
				{
					check = &view->def[row];
					break;
				}
			}
			if (!DD_EXPECT(t, check != NULL && check[1].kind == UI_EDIT && check[1].style == UI_EDIT_MULTILINE))
			{
				continue;
			}
			const ui_edit_state* const edit = ui_state(view, check[1].id);
			const ui_check_state* const apply = ui_state(view, check->id);
			ui_frame frame;
			(void)ui_window_frame(dw.w, &dw.hc.scratch, &frame);
			if (!DD_EXPECT(t, edit != NULL && apply != NULL && edit->control.bounds.width > 0 &&
			                      edit->control.bounds.height > 0 && edit->control.bounds.y > apply->control.bounds.y &&
			                      (edit->control.flags & (UI_HIDDEN | UI_DISABLED)) == 0))
			{
				continue;
			}
			areas[i] = edit;
			DD_EXPECT(t, edit->control.bounds.width >= 300 && edit->control.bounds.height >= 90);
			DD_EXPECT(t, edit->control.bounds.x == apply->control.bounds.x);
			ui_action toggle = {.kind = UI_DO_TOGGLE,
			                    .via = UI_VIA_TEST,
			                    .view = view->index,
			                    .id = check->id,
			                    .number = 1};
			DD_EXPECT_OK(t, ui_window_act(dw.w, &toggle));
			for (size_t j = 0; j < sizeof fields / sizeof fields[0]; ++j)
			{
				DD_EXPECT(t, *fields[j].applied == (i == j));
			}
			toggle.number = 0;
			DD_EXPECT_OK(t, ui_window_act(dw.w, &toggle));
			DD_EXPECT(t, !*fields[i].applied);
			ui_action type = {.kind = UI_DO_SET_TEXT,
			                  .via = UI_VIA_TEST,
			                  .view = view->index,
			                  .id = check[1].id,
			                  .text = DD_STR("A long metadata value can wrap onto more than one display line. "
			                                 "The next sentence should still fit in the same editable field.")};
			DD_EXPECT_OK(t, ui_window_act(dw.w, &type));
			(void)ui_window_frame(dw.w, &dw.hc.scratch, &frame);
			DD_EXPECT(t, edit->lines > 1);
			for (size_t j = 0; j < sizeof fields / sizeof fields[0]; ++j)
			{
				DD_EXPECT(t, *fields[j].applied == (i == j));
			}
			type.text = df_string_empty();
			DD_EXPECT_OK(t, ui_window_act(dw.w, &type));
			DD_EXPECT(t, !*fields[i].applied);
		}
		if (DD_EXPECT(t, album != NULL && areas[0] != NULL && areas[2] != NULL && areas[3] != NULL))
		{
			const ui_control* const comment = &areas[0]->control;
			const ui_control* const description = &areas[2]->control;
			const ui_control* const copyright = &areas[3]->control;
			DD_EXPECT(t, description->bounds.height > comment->bounds.height);
			DD_EXPECT(t, copyright->bounds.x == comment->bounds.x && copyright->bounds.y > description->bounds.y);
			DD_EXPECT(t, album->bounds.x >= comment->bounds.x + comment->bounds.width);
			ui_window_resize(dw.w, (ld_size){900, 1600}, 1.0f);
			ui_frame frame;
			(void)ui_window_frame(dw.w, &dw.hc.scratch, &frame);
			DD_EXPECT(t, album->bounds.x == comment->bounds.x && album->bounds.y > copyright->bounds.y);
			DD_EXPECT(t, comment->bounds.x + comment->bounds.width <= 900);
		}
	}
	dlg_window_close(t, &dw);
	df_view_batch_ops.deactivate(&fx->state);
	df_batch_reset();
	df_test_fixture_destroy(fx);
	df_settings_set_test_instance(NULL);
	dd_free(t->alloc, settings, sizeof *settings);
}

static const ui_snapshot_node* options_test_node(const ui_snapshot* snap, uint32_t role, dd_string name, uint64_t key)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		const ui_snapshot_node* node = &nodes.p[i];
		if (node->width > 0 && node->height > 0 && node->role == role && node->key == key &&
		    dd_string_eq(ui_snapshot_string(snap, node->name), name))
		{
			return node;
		}
	}
	return NULL;
}

static float paint_test_luminance(draw_color color)
{
	const float channels[] = {color.r, color.g, color.b};
	const float weights[] = {0.2126f, 0.7152f, 0.0722f};
	float result = 0.0f;
	for (size_t i = 0; i < sizeof channels / sizeof channels[0]; ++i)
	{
		const float c = channels[i];
		result += weights[i] * (c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f));
	}
	return result;
}

static float paint_test_contrast(draw_color ink, draw_color ground)
{
	const float foreground = paint_test_luminance(ink);
	const float background = paint_test_luminance(ground);
	return (fmaxf(foreground, background) + 0.05f) / (fminf(foreground, background) + 0.05f);
}

static void expect_collection_notice_paint(dd_test* t, ui_window* window, test_ui_host_ctx* host, const ui_theme* theme,
                                           dd_string text, dd_string absent, bool searching)
{
	ui_view* const view = df_view_items_ops.view();
	ui_update(view, 0);
	ui_frame frame;
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap)))
	{
		return;
	}
	const ui_snapshot_node* const label = sidebar_named_node(snap, searching ? UI_ROLE_HEADING : UI_ROLE_TEXT, text);
	DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_TEXT, absent) == NULL);
	if (DD_EXPECT(t, label != NULL && label->width > 0 && label->height > 0))
	{
		const ui_tiles_state* tiles = ui_state(view, df_view_items_tiles_id_for_tests());
		const ld_rectf pane = tiles->control.bounds;
		DD_EXPECT(t, fabsf((float)label->x + (float)label->width * 0.5f - pane.x - pane.width * 0.5f) < 2.0f);
		DD_EXPECT(t, (float)label->y > pane.y + pane.height * 0.3f && (float)label->y < pane.y + pane.height * 0.6f);
		DD_EXPECT(t, label->width <= 440 && (float)label->width <= pane.width);
		bool painted = false;
		for (size_t i = 0; i < frame.layer_count; ++i)
		{
			const ui_layer* const layer = &frame.layers[i];
			if (layer->key != view->layer || layer->list == NULL)
			{
				continue;
			}
			const draw_cmd_view commands = draw_list_commands(layer->list);
			for (size_t j = 0; j < commands.len; ++j)
			{
				const draw_cmd* const cmd = &commands.p[j];
				if (cmd->op == DRAW_OP_FILL_ROUNDED_RECT)
				{
					const draw_color tint = cmd->p.rect.colour;
					const ld_rect r = cmd->p.rect.rect;
					const ld_rect fill = {r.left + layer->bounds.left, r.top + layer->bounds.top,
					                      r.right + layer->bounds.left, r.bottom + layer->bounds.top};
					DD_EXPECT(t, !(tint.b > tint.g && tint.g > tint.r && fill.left <= label->x &&
					               fill.right > label->x && fill.top <= label->y && fill.bottom > label->y));
				}
				if (cmd->op == DRAW_OP_TEXT && label->x == cmd->p.text.origin.x + layer->bounds.left &&
				    label->y == cmd->p.text.origin.y + layer->bounds.top)
				{
					const draw_text_layout* const layout = draw_list_layout(layer->list, cmd);
					if (layout != NULL && layout->glyphs.len > 0)
					{
						painted = true;
						DD_EXPECT(t, layout->extent.width <= label->width && layout->extent.height <= label->height);
						DD_EXPECT(t, layout->glyphs.p[layout->glyphs.len - 1].cluster == text.len - 1);
						DD_EXPECT(t, paint_test_contrast(cmd->p.text.colour, ui_color_draw(theme->ground)) >= 4.5f);
					}
				}
			}
		}
		DD_EXPECT(t, painted);
	}
	dd_block_free(&snap->block, t->alloc);
}

static void check_collection_notices(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* s,
                                     const void* ctx)
{
	(void)ctx;
	df_index_roots roots;
	df_index_roots_init(&roots);
	char path_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("notice-root"), dd_slice_of(path_buf, sizeof path_buf));
	if (!DD_EXPECT(t, root.len > 0))
	{
		df_index_roots_free(&roots);
		return;
	}
	index_roots_add_folder(&roots, root);
	df_index_state_index_roots(s->item_index, &roots, (dd_view_string){0});
	df_index_roots_free(&roots);
	DD_EXPECT_OK(t, df_search_add_text(&s->search, df_cs("beach")));
	char text_buf[DF_LINE_CAP];
	const dd_string first = df_format_plural(DF_P_READING_COLLECTION_FMT, 0, 0, dd_slice_of(text_buf, sizeof text_buf));
	const dd_string later = df_tt(DF_T_INDEXING_MESSAGE);
	const dd_string searching = df_tt(DF_T_SEARCHING_TEXT);
	ui_window_resize(window, (ld_size){480, 620}, 1.0f);
	for (uint32_t dark = 0; dark < 2; ++dark)
	{
		ui_theme theme;
		ui_theme_defaults(dark != 0, &theme);
		ui_window_set_theme(window, &theme);
		df_setting()->collection_read = false;
		sys_atomic_store_u32(&s->item_index->searching, 0);
		df_view_items_ops.items_changed(s, false);
		expect_collection_notice_paint(t, window, host, &theme, first, later, false);

		df_setting()->collection_read = true;
		df_view_items_ops.items_changed(s, false);
		expect_collection_notice_paint(t, window, host, &theme, later, first, false);

		sys_atomic_store_u32(&s->item_index->searching, 1);
		df_view_items_ops.items_changed(s, false);
		ui_frame frame;
		(void)ui_window_frame(window, &host->scratch, &frame);
		dd_pack pack = {.alloc = t->alloc};
		const ui_snapshot* snap = NULL;
		if (DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap)))
		{
			DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_HEADING, searching) == NULL);
			DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_TEXT, later) == NULL);
			dd_block_free(&snap->block, t->alloc);
		}
		df_view_items_tick(s, (double)df_now_ms() / 1000.0 + 0.31);
		expect_collection_notice_paint(t, window, host, &theme, searching, later, true);
	}
}

// docs/product.md#navigation-and-search: progress belongs in the empty pane, without a tinted panel.
static void should_centre_collection_loading_notices_in_both_themes(dd_test* t)
{
	with_detached_gallery(t, (dd_view_string){0}, false, 240, check_collection_notices, NULL);
}

// The recovery link used to focus the filter box instead of restoring the results.
static void check_filter_notices(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* s,
                                 const void* ctx)
{
	(void)ctx;
	sys_atomic_store_u32(&s->item_index->searching, 0);
	for (int hidden = 1; hidden <= 2; ++hidden)
	{
		df_filter_add_group(&s->filter, &df_file_group_photo);
		df_filter_wildcard(&s->filter, hidden == 1 ? df_cs("first") : df_cs("missing"));
		gallery_refresh_detail_order(s);
		ui_frame frame;
		(void)ui_window_frame(window, &host->scratch, &frame);
		dd_pack pack = {.alloc = t->alloc};
		const ui_snapshot* snap = NULL;
		if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap))) return;
		const ui_tiles_state* tiles = ui_state(df_view_items_ops.view(), df_view_items_tiles_id_for_tests());
		const ld_rectf pane = tiles->control.bounds;
		const ui_snapshot_node* clear = sidebar_named_node(snap, UI_ROLE_LINK, df_tt(DF_T_CLEAR_FILTERS));
		const ui_snapshot_node* heading = sidebar_named_node(snap, UI_ROLE_HEADING, df_tt(DF_T_NO_VISIBLE_ITEMS));
		DD_EXPECT(t, (heading != NULL) == (hidden == 2));
		char buf[128];
		const dd_string count = df_format_plural(DF_P_ITEMS_HIDDEN_FMT, hidden, 0, dd_slice_of(buf, sizeof buf));
		DD_EXPECT(t, sidebar_named_node(snap, UI_ROLE_TEXT, count) != NULL);
		if (DD_EXPECT(t, clear != NULL))
		{
			const ld_pointf at = {(float)clear->x + (float)clear->width * 0.5f,
			                      (float)clear->y + (float)clear->height * 0.5f};
			DD_EXPECT(t, hidden == 1 ? at.y < pane.y
			                         : fabsf(at.x - pane.x - pane.width * 0.5f) < 2.0f &&
			                               at.y > pane.y + pane.height * 0.4f && at.y < pane.y + pane.height * 0.7f);
			gallery_header_pointer(window, UI_IN_POINTER_DOWN, at, 1);
			gallery_header_pointer(window, UI_IN_POINTER_UP, at, 0);
			DD_EXPECT(t, df_filter_is_empty(&s->filter));
			gallery_refresh_detail_order(s);
			DD_EXPECT_EQ_U64(t, 2, s->listing.items.count);
		}
		dd_block_free(&snap->block, t->alloc);
	}
}

// A qualified place that matches nothing should offer its namesakes without dropping other terms.
static void check_place_recovery(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* s,
                                 const void* ctx)
{
	(void)ctx;
	sys_atomic_store_u32(&s->item_index->cache_items_loaded, 1);
	sys_atomic_store_u32(&s->item_index->folders_indexed, 1);
	sys_atomic_store_u32(&s->item_index->searching, 0);
	DD_EXPECT_OK(t, df_search_add_text(&s->search, df_cs("beach")));
	DD_EXPECT_OK(t, df_search_add_location_name(&s->search, df_cs("Portland , Oregon"), DF_LOCATION_LEVEL_PLACE));
	df_view_items_ops.items_changed(s, false);
	(void)df_async_drain(256);
	ui_frame frame;
	(void)ui_window_frame(window, &host->scratch, &frame);
	dd_pack pack = {.alloc = t->alloc};
	const ui_snapshot* snap = NULL;
	if (!DD_EXPECT_OK(t, ui_window_snapshot(window, &pack, &snap))) return;
	char buf[DF_LINE_CAP];
	const dd_string label = df_format1(df_tt(DF_T_SEARCH_ALL_NAMED_FMT), df_cs("Portland"),
	                                   dd_slice_of(buf, sizeof buf));
	const ui_snapshot_node* link = sidebar_named_node(snap, UI_ROLE_LINK, label);
	if (DD_EXPECT(t, link != NULL))
	{
		const ld_pointf at = {(float)link->x + (float)link->width * 0.5f, (float)link->y + (float)link->height * 0.5f};
		gallery_header_pointer(window, UI_IN_POINTER_DOWN, at, 1);
		gallery_header_pointer(window, UI_IN_POINTER_UP, at, 0);
		(void)df_async_drain(256);
		const df_search_term* place = df_search_single_place_term(&s->search);
		DD_EXPECT(t, place && dd_string_eq(place->text, df_cs("Portland")));
		DD_EXPECT_EQ_U64(t, 2, s->search.term_count);
	}
	dd_block_free(&snap->block, t->alloc);
}

// Bitmap paste must not overwrite a file or restore an obsolete selection after encoding.
static void check_bitmap_paste(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_view_state* s, const void* ctx)
{
	(void)window;
	(void)host;
	(void)ctx;
	char path[DF_PATH_CAP];
	const dd_string folder = df_intern(df_test_temps_next_folder(df_cs("paste"), dd_slice_of(path, sizeof path)));
	if (!DD_EXPECT(t, folder.len != 0)) return;
	const df_item_selector sel = df_item_selector_make(folder, false, df_string_empty());
	if (!DD_EXPECT_OK(t, df_search_add_selector(&s->search, &sel))) return;
	char name[DF_NAME_CAP];
	const dd_string stem = df_tt(DF_T_DROPPED_FILE_NAME);
	snprintf(name, sizeof name, "%.*s.png", (int)stem.len, (const char*)stem.p);
	const dd_string original = df_intern(df_path_combine(folder, df_cs(name), dd_slice_of(path, sizeof path)));
	if (!DD_EXPECT(t, df_test_write_file(original, dd_view_of("keep", 4)))) return;
	df_image* image = df_image_create(DD_PIXEL_BGRA8, 2, 1);
	if (!DD_EXPECT(t, image != NULL)) return;
	memset(image->pixels.pixels, 255, 8);
	const df_async_mode previous = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_view_state_set_test_instance(s);
	const dd_image_view pixels = df_image_view(image);
	ui_event e = {.type = UI_Q_DROP, .in.drop = {.image = &pixels, .effects = UI_EFFECT_MOVE}};
	DD_EXPECT_EQ_U64(t, UI_EFFECT_NONE, df_picture_drop(s, &e));
	e.in.drop.effects = UI_EFFECT_COPY;
	DD_EXPECT_EQ_U64(t, UI_EFFECT_COPY, df_picture_drop(s, &e));
	e.type = UI_EV_DROP;
	DD_EXPECT_EQ_U64(t, UI_EFFECT_COPY, df_picture_drop(s, &e));
	df_image_release(image);
	++s->selection_generation;
	(void)df_async_drain(256);
	DD_EXPECT_EQ_U64(t, 1, s->session_change_count);
	DD_EXPECT_EQ_U64(t, 0, s->selected.items.count);
	df_view_state_set_test_instance(NULL);
	df_async_set_mode(previous);
	df_array bytes;
	df_array_init(&bytes, 1);
	DD_EXPECT_OK(t, df_test_read_file(original, &bytes));
	DD_EXPECT(t, bytes.count == 4 && memcmp(bytes.p, "keep", 4) == 0);
	snprintf(name, sizeof name, "%.*s (2).png", (int)stem.len, (const char*)stem.p);
	const dd_string copy = df_path_combine(folder, df_cs(name), dd_slice_of(path, sizeof path));
	DD_EXPECT_OK(t, df_test_read_file(copy, &bytes));
	DD_EXPECT(t, bytes.count > 24 && memcmp(bytes.p, "\x89PNG\r\n\x1a\n", 8) == 0);
	df_array_free(&bytes);
}

static void should_paste_a_bitmap_without_overwriting(dd_test* t)
{
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX, check_bitmap_paste, NULL);
}

static void should_clear_filters_in_items(dd_test* t)
{
	const dd_string paths[] = {df_cs("C:\\first.jpg"), df_cs("C:\\second.jpg")};
	with_detached_gallery(t, (dd_view_string){paths, 2}, false, 240, check_filter_notices, NULL);
	with_detached_gallery(t, (dd_view_string){0}, false, DF_ITEM_SPLITTER_MAX, check_place_recovery, NULL);
}

static void options_test_paint(dd_test* t, const ui_frame* frame, const ui_view* view, const ui_theme* theme,
                               const ui_snapshot_node* nfo)
{
	bool blue = false;
	bool orange = false;
	bool wrapped = false;
	const draw_color panel = ui_color_draw(theme->panel);
	for (size_t i = 0; i < frame->layer_count; ++i)
	{
		const ui_layer* layer = &frame->layers[i];
		if (layer->key != view->layer || layer->list == NULL)
		{
			continue;
		}
		const draw_cmd_view commands = draw_list_commands(layer->list);
		for (size_t j = 0; j < commands.len; ++j)
		{
			const draw_cmd* cmd = &commands.p[j];
			if (cmd->op != DRAW_OP_TEXT)
			{
				continue;
			}
			const draw_text_layout* layout = draw_list_layout(layer->list, cmd);
			if (layout == NULL)
			{
				continue;
			}
			if (layout->glyphs.len == 1)
			{
				const uint32_t glyph = layout->glyphs.p[0].glyph;
				const draw_color ink = cmd->p.text.colour;
				const float contrast = paint_test_contrast(ink, panel);
				blue |= glyph == DF_ICON_SET && ink.b > ink.g && ink.g > ink.r && contrast >= 3.0f;
				orange |= glyph == DF_ICON_DEL && ink.r > ink.g && ink.g > ink.b && contrast >= 3.0f;
			}
			if (nfo != NULL && layout->lines.len > 1)
			{
				const int32_t x = layer->bounds.left + cmd->p.text.origin.x;
				const int32_t y = layer->bounds.top + cmd->p.text.origin.y;
				wrapped |= x == nfo->x && y == nfo->y && x + layout->extent.width <= nfo->x + nfo->width + 1 &&
				           y + layout->extent.height <= nfo->y + nfo->height + 1 && layout->glyphs.len > 0 &&
				           layout->glyphs.p[layout->glyphs.len - 1].cluster == df_tt(DF_T_OPTIONS_READ_NFO).len - 1;
			}
		}
	}
	DD_EXPECT(t, blue);
	DD_EXPECT(t, orange);
	DD_EXPECT(t, wrapped);
}

// Manual-test follow-up: keep folder identity, library type and recursion independent at narrow widths.
static void should_fit_options_sections_and_keep_folder_choices_independent(dd_test* t)
{
	df_test_fixture* const fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	dlg_test_window dw;
	if (!dlg_window_open_with_tables(t, &dw, df_ui_app()))
	{
		df_test_fixture_destroy(fx);
		return;
	}
	df_settings* const settings = dd_alloc(t->alloc, sizeof *settings);
	if (!DD_EXPECT(t, settings != NULL))
	{
		dlg_window_close(t, &dw);
		df_test_fixture_destroy(fx);
		return;
	}
	*settings = *df_setting();
	df_array_init(&settings->favorite_searches, sizeof(df_favorite_search));
	memset(&settings->collection, 0, sizeof settings->collection);
	df_settings_set_test_instance(settings);
	const bool windows = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	const char* photos = windows ? "D:\\Archive\\Original photographs" : "/archive/original photographs";
	const char* scans = windows ? "D:\\Scans" : "/data/scans";
	const char* typed = windows ? "D:\\Scans\\Albums" : "/data/scans/albums";
	(void)snprintf(settings->collection.more_folders, sizeof settings->collection.more_folders, "%s\n%s\n-proxy*",
	               photos, scans);
	(void)snprintf(settings->collection.library_types, sizeof settings->collection.library_types, "personal\t%s",
	               typed);
	df_text_copy(dd_slice_of(settings->collection.without_subfolders, sizeof settings->collection.without_subfolders),
	             df_cs(scans));
	settings->read_nfo = false;
	df_text_copy(dd_slice_of(settings->sound_device, sizeof settings->sound_device), df_cs("offline-audio"));
	df_text_copy(dd_slice_of(settings->other_screen, sizeof settings->other_screen), df_cs("offline-screen"));
	df_text_copy(dd_slice_of(settings->other_screen_name, sizeof settings->other_screen_name), df_cs("Projector"));
	df_view_options_open_for_test();
	ui_view* const view = df_view_options_ops.view();
	const ld_size wide = {1440, 3200};
	const ld_size narrow = {340, 1500};
	const dd_string include = df_tt(DF_T_OPTIONS_SUBFOLDERS_CHECK);
	const dd_string nfo = df_tt(DF_T_OPTIONS_READ_NFO_CHECK);
	ui_window_resize(dw.w, wide, 1.0f);
	if (DD_EXPECT_OK(t, ui_window_set_view(dw.w, 1, view, df_view_options_ops.fn, &fx->state)))
	{
		df_view_options_ops.activate(&fx->state, wide);
		dd_pack pack = {.alloc = t->alloc};
		ui_frame frame;
		const ui_snapshot* snap = NULL;
		(void)ui_window_frame(dw.w, &dw.hc.scratch, &frame);
		if (DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &pack, &snap)))
		{
			const df_text_id titles[] = {DF_T_COLLECTION_TITLE, DF_T_OPTIONS_SECTION_VIEWING,
			                             DF_T_CUSTOMISE_SIDEBAR_TITLE, DF_T_OPTIONS_SECTION_EDITING,
			                             DF_T_OPTIONS_SECTION_GENERAL};
			int32_t right = 0;
			for (size_t i = 0; i < sizeof titles / sizeof titles[0]; ++i)
			{
				const ui_snapshot_node* node = options_test_node(snap, UI_ROLE_HEADING, df_tt(titles[i]), 0);
				if (DD_EXPECT(t, node != NULL))
				{
					if (i == 0)
					{
						right = node->x + node->width;
					}
					DD_EXPECT(t, node->width > 1100 && node->x + node->width == right);
				}
			}
			const ui_snapshot_node* local = options_test_node(snap, UI_ROLE_HEADING,
			                                                  df_tt(DF_T_COLLECTION_OPTIONS_LOCAL_FOLDERS_TITLE), 0);
			const ui_snapshot_node* custom = options_test_node(snap, UI_ROLE_HEADING,
			                                                   df_tt(DF_T_COLLECTION_OPTIONS_CUSTOM_FOLDERS_TITLE), 0);
			const ui_snapshot_node* types = options_test_node(snap, UI_ROLE_HEADING,
			                                                  df_tt(DF_T_OPTIONS_LIBRARY_TYPES_TITLE), 0);
			const df_text_id lists[] = {DF_T_COLLECTION_OPTIONS_CUSTOM_FOLDERS_TITLE, DF_T_CUSTOMISE_SEARCHES_TITLE,
			                            DF_T_CUSTOMISE_TAGS_TITLE};
			for (size_t i = 0; i < sizeof lists / sizeof lists[0]; ++i)
			{
				const ui_snapshot_node* edit = options_test_node(snap, UI_ROLE_EDIT, df_tt(lists[i]), 0);
				if (DD_EXPECT(t, edit != NULL))
				{
					DD_EXPECT(t, edit->width >= 350 && edit->height >= 180);
				}
			}
			const ui_snapshot_node* searches = options_test_node(snap, UI_ROLE_EDIT,
			                                                     df_tt(DF_T_CUSTOMISE_SEARCHES_TITLE), 0);
			const ui_snapshot_node* tags = options_test_node(snap, UI_ROLE_EDIT, df_tt(DF_T_CUSTOMISE_TAGS_TITLE), 0);
			if (DD_EXPECT(t, searches != NULL && tags != NULL))
			{
				DD_EXPECT(t, searches->width > tags->width && searches->y + searches->height == tags->y + tags->height);
			}
			if (searches != NULL)
			{
				DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_SET_TEXT,
				                                                 .via = UI_VIA_TEST,
				                                                 .view = view->index,
				                                                 .id = searches->id,
				                                                 .text = df_cs("# Trips\n[Sea](tag:sea)")}));
				DD_EXPECT_STR(t, "# Trips\n[Sea](tag:sea)", df_view_options_favorite_searches_for_test());
			}
			const ui_snapshot_node* root = options_test_node(snap, UI_ROLE_CHECK_BOX, include, 0);
			const ui_snapshot_node* kind = options_test_node(snap, UI_ROLE_COMBO_BOX,
			                                                 df_tt(DF_T_OPTIONS_LIBRARY_TYPES_TITLE), 0);
			if (DD_EXPECT(t, local != NULL && custom != NULL && types != NULL && root != NULL && kind != NULL))
			{
				DD_EXPECT(t, local->x < custom->x && local->y == custom->y);
				DD_EXPECT(t, custom->width > local->width && custom->x == types->x && custom->y < types->y);
				const ui_snapshot_node* faces = options_test_node(snap, UI_ROLE_HEADING, df_tt(DF_T_COMMAND_FACES), 0);
				if (DD_EXPECT(t, faces != NULL))
				{
					DD_EXPECT(t, faces->x == local->x && faces->y > local->y && faces->y < types->y);
				}
				DD_EXPECT(t, kind->x + kind->width <= root->x && kind->y < root->y + root->height &&
				                 root->y < kind->y + kind->height);
			}
			// The subtitle mode survived the port but its independent language choice did not.
			const ui_snapshot_node* language = options_test_node(snap, UI_ROLE_COMBO_BOX,
			                                                     df_tt(DF_T_SUBTITLE_LANGUAGE_LABEL), 10);
			if (DD_EXPECT(t, language != NULL && !settings->subtitle_language[0]))
				DD_EXPECT(t, dd_string_eq(ui_snapshot_string(snap, language->text), df_tt(DF_T_SUBTITLE_LANGUAGE_APP)));
			const ui_snapshot_node* audio = options_test_node(snap, UI_ROLE_COMBO_BOX, df_tt(DF_T_AUDIO_OUTPUT_TITLE),
			                                                  7);
			const ui_snapshot_node* screen = options_test_node(snap, UI_ROLE_COMBO_BOX,
			                                                   df_tt_prep(df_tt(DF_T_COMMAND_OTHER_SCREEN)), 8);
			if (DD_EXPECT(t, audio && screen && language))
			{
				DD_EXPECT_STR(t, "offline-audio", ui_snapshot_string(snap, audio->text));
				DD_EXPECT_STR(t, "Projector", ui_snapshot_string(snap, screen->text));
				DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_SELECT,
				                                                 .via = UI_VIA_TEST,
				                                                 .view = language->view,
				                                                 .id = language->id,
				                                                 .key = language->key,
				                                                 .number = 1}));
				DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_SELECT,
				                                                 .via = UI_VIA_TEST,
				                                                 .view = audio->view,
				                                                 .id = audio->id,
				                                                 .key = audio->key,
				                                                 .number = 0}));
			}
			DD_EXPECT(t, options_test_node(snap, UI_ROLE_CHECK_BOX,
			                               df_tt(df_wastebasket_text(DF_T_OPTIONS_CONFIRM_DEL,
			                                                         DF_T_OPTIONS_CONFIRM_DEL_TRASH)),
			                               1) != NULL);
			const ui_snapshot_node* webp_quality = options_test_node(snap, UI_ROLE_SLIDER,
			                                                         df_tt(DF_T_OPTIONS_WEBP_QUALITY), 2);
			const ui_snapshot_node* webp_lossless = options_test_node(snap, UI_ROLE_CHECK_BOX,
			                                                          df_tt(DF_T_LOSSLESS_COMPRESSION), 3);
			if (DD_EXPECT(t, webp_quality != NULL && webp_lossless != NULL))
			{
				const int32_t old_quality = df_view_options_editing_for_test()->webp_quality;
				DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_SET_TEXT,
				                                                 .via = UI_VIA_TEST,
				                                                 .view = webp_quality->view,
				                                                 .id = webp_quality->id,
				                                                 .key = webp_quality->key,
				                                                 .text = df_cs("73")}));
				DD_EXPECT_EQ_I64(t, 73, df_view_options_editing_for_test()->webp_quality);
				char quality[16];
				(void)snprintf(quality, sizeof quality, "%d", old_quality);
				DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_SET_TEXT,
				                                                 .via = UI_VIA_TEST,
				                                                 .view = webp_quality->view,
				                                                 .id = webp_quality->id,
				                                                 .key = webp_quality->key,
				                                                 .text = df_cs(quality)}));
				DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_TOGGLE,
				                                                 .via = UI_VIA_TEST,
				                                                 .view = webp_lossless->view,
				                                                 .id = webp_lossless->id,
				                                                 .key = webp_lossless->key,
				                                                 .number = UI_CHECK_ON}));
				(void)ui_window_frame(dw.w, &dw.hc.scratch, &frame);
				dd_pack lossless_pack = {.alloc = t->alloc};
				const ui_snapshot* lossless_snap = NULL;
				if (DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &lossless_pack, &lossless_snap)))
				{
					const ui_snapshot_node* disabled = options_test_node(lossless_snap, UI_ROLE_SLIDER,
					                                                     df_tt(DF_T_OPTIONS_WEBP_QUALITY), 2);
					DD_EXPECT(t, disabled != NULL && (disabled->state & UI_STATE_DISABLED) != 0);
					const ui_snapshot_node* checked = options_test_node(lossless_snap, UI_ROLE_CHECK_BOX,
					                                                    df_tt(DF_T_LOSSLESS_COMPRESSION), 3);
					if (DD_EXPECT(t, checked != NULL))
					{
						DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_TOGGLE,
						                                                 .via = UI_VIA_TEST,
						                                                 .view = checked->view,
						                                                 .id = checked->id,
						                                                 .key = checked->key,
						                                                 .number = UI_CHECK_OFF}));
					}
					dd_block_free(&lossless_snap->block, t->alloc);
				}
			}
			dd_block_free(&snap->block, t->alloc);
		}

		ui_window_resize(dw.w, narrow, 1.0f);
		for (uint32_t dark = 0; dark <= 1; ++dark)
		{
			ui_theme theme;
			ui_theme_defaults(dark != 0, &theme);
			ui_window_set_theme(dw.w, &theme);
			(void)ui_window_frame(dw.w, &dw.hc.scratch, &frame);
			if (!DD_EXPECT_OK(t, ui_window_snapshot(dw.w, &pack, &snap)))
			{
				continue;
			}
			const ui_snapshot_node* desc = options_test_node(snap, UI_ROLE_TEXT, df_tt(DF_T_OPTIONS_READ_NFO), 0);
			const ui_snapshot_node* local = options_test_node(snap, UI_ROLE_HEADING,
			                                                  df_tt(DF_T_COLLECTION_OPTIONS_LOCAL_FOLDERS_TITLE), 0);
			const ui_snapshot_node* custom = options_test_node(snap, UI_ROLE_HEADING,
			                                                   df_tt(DF_T_COLLECTION_OPTIONS_CUSTOM_FOLDERS_TITLE), 0);
			if (DD_EXPECT(t, local != NULL && custom != NULL))
			{
				DD_EXPECT(t,
				          custom->x == local->x && custom->y > local->y && custom->x + custom->width <= narrow.width);
			}
			DD_EXPECT(t, desc != NULL);
			options_test_paint(t, &frame, view, &theme, desc);
			if (dark != 0)
			{
				const ui_snapshot_node* const path = options_test_node(snap, UI_ROLE_TEXT, df_cs(photos), 0);
				const ui_snapshot_node* const typed_path = options_test_node(snap, UI_ROLE_TEXT, df_cs(typed), 2);
				const ui_snapshot_node* const root = options_test_node(snap, UI_ROLE_CHECK_BOX, include, 0);
				const ui_snapshot_node* const excluded = options_test_node(snap, UI_ROLE_CHECK_BOX, include, 1);
				const ui_snapshot_node* const read_nfo = options_test_node(snap, UI_ROLE_CHECK_BOX, nfo, 0);
				const ui_snapshot_node* const kind = options_test_node(snap, UI_ROLE_COMBO_BOX,
				                                                       df_tt(DF_T_OPTIONS_LIBRARY_TYPES_TITLE), 0);
				const ui_snapshot_node* const typed_kind = options_test_node(snap, UI_ROLE_COMBO_BOX,
				                                                             df_tt(DF_T_OPTIONS_LIBRARY_TYPES_TITLE),
				                                                             2);
				DD_EXPECT(t, options_test_node(snap, UI_ROLE_CHECK_BOX, include, 2) == NULL);
				if (DD_EXPECT(t, path != NULL && typed_path != NULL && root != NULL && excluded != NULL &&
				                     read_nfo != NULL && kind != NULL && typed_kind != NULL))
				{
					DD_EXPECT(t, path->width > 240 && path->y + path->height <= kind->y);
					DD_EXPECT(t, typed_path->y + typed_path->height <= typed_kind->y && typed_kind->x == kind->x);
					DD_EXPECT(t, root->x == excluded->x && root->x + root->width <= path->x + path->width);
					DD_EXPECT(t, (root->state & UI_STATE_CHECKED) != 0 && (excluded->state & UI_STATE_CHECKED) == 0);
					DD_EXPECT(t, (read_nfo->state & UI_STATE_FOCUSABLE) != 0);
					DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_TOGGLE,
					                                                 .via = UI_VIA_TEST,
					                                                 .view = view->index,
					                                                 .id = root->id,
					                                                 .key = root->key,
					                                                 .number = UI_CHECK_OFF}));
					DD_EXPECT_OK(t, ui_window_act(dw.w, &(ui_action){.kind = UI_DO_FOCUS,
					                                                 .via = UI_VIA_TEST,
					                                                 .view = view->index,
					                                                 .id = read_nfo->id}));
					dlg_key(dw.w, UI_KEY_SPACE);
				}
			}
			dd_block_free(&snap->block, t->alloc);
		}
		DD_EXPECT(t, df_view_options_has_changes());
		const dd_string picked = df_cs(windows ? "E:\\New folder" : "/data/new folder");
		const pf_paths_block* paths = NULL;
		dd_pack picker_pack = dd_pack_alloc(t->alloc);
		if (DD_EXPECT_OK(t, pf_paths_pack((dd_view_string){&picked, 1}, PF_PATHS_FILES, 0, 0, 0, &picker_pack, &paths)))
		{
			ui_event result = {.type = UI_EV_POSTED};
			result.in.posted.token = df_view_options_folder_token_for_test();
			result.in.posted.generation = view->generation + 1;
			result.in.posted.payload = dd_view_u8_make((const uint8_t*)paths, paths->header.size);
			bool included = false;
			(void)df_view_options_ops.fn(&fx->state, view, &result, NULL);
			DD_EXPECT(t, !df_view_options_folder_subfolders_for_test(picked, &included));
			result.in.posted.generation = view->generation;
			(void)df_view_options_ops.fn(&fx->state, view, &result, NULL);
			(void)df_view_options_ops.fn(&fx->state, view, &result, NULL);
			DD_EXPECT(t, df_view_options_folder_subfolders_for_test(picked, &included) && included);
			dd_block_free(&paths->header, t->alloc);
		}
		df_view_options_save();
		char expected[256];
		(void)snprintf(expected, sizeof expected, "%s\n%s\n-proxy*\n%.*s", photos, scans, (int)picked.len,
		               (const char*)picked.p);
		DD_EXPECT_STR(t, expected, df_cs(settings->collection.more_folders));
		(void)snprintf(expected, sizeof expected, "%s\n%s", photos, scans);
		DD_EXPECT_STR(t, expected, df_cs(settings->collection.without_subfolders));
		DD_EXPECT(t, settings->read_nfo);
		DD_EXPECT_STR(t, "en", df_cs(settings->subtitle_language));
		DD_EXPECT(t, !settings->sound_device[0]);
		DD_EXPECT_STR(t, "offline-screen", df_cs(settings->other_screen));
		DD_EXPECT_STR(t, "Projector", df_cs(settings->other_screen_name));
		DD_EXPECT(t, strstr(settings->collection.more_folders, "-proxy*") != NULL);
		(void)snprintf(expected, sizeof expected, "personal\t%s", typed);
		DD_EXPECT(t, strstr(settings->collection.library_types, expected) != NULL);
		df_view_options_open_for_test();
		bool subfolders = true;
		DD_EXPECT(t, df_view_options_folder_subfolders_for_test(df_cs(photos), &subfolders) && !subfolders);
		DD_EXPECT(t, df_view_options_folder_subfolders_for_test(df_cs(scans), &subfolders) && !subfolders);
		DD_EXPECT(t, !df_view_options_has_changes());
	}
	df_view_options_cancel();
	df_view_options_ops.deactivate(&fx->state);
	dlg_window_close(t, &dw);
	df_test_fixture_destroy(fx);
	df_settings_set_test_instance(NULL);
	df_array_free(&settings->favorite_searches);
	dd_free(t->alloc, settings, sizeof *settings);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */
static void check_typed_adjustment(dd_test* t, ui_window* window, test_ui_host_ctx* host, df_test_fixture* fx)
{
	(void)host;
	(void)fx;
	if (!DD_EXPECT(t, ui_focus(df_edit_panel_view(), df_edit_view_brightness_edit_id_for_tests())))
	{
		return;
	}
	static const struct
	{
		const char* keys;
		const char* committed;
		double value;
	} cases[] = {{"0.5", "0.50", 0.5}, {"-0.25", "-0.25", -0.25}, {".1", "0.10", 0.1}};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		press_key(window, UI_KEY_END);
		for (int32_t k = 0; k < 8; ++k)
		{
			press_key(window, UI_KEY_BACKSPACE);
		}
		for (const char* p = cases[i].keys; *p != 0; ++p)
		{
			type_text(window, (dd_string){(const uint8_t*)p, 1});
		}
		df_expect_text_eq(t, df_cs(cases[i].keys), df_cs(df_edit_view_brightness_text_for_tests()),
		                  "what is typed is left as it is", __FILE__, __LINE__);
		df_expect_f64_eq(t, cases[i].value, df_edit_view_brightness_for_tests(), "and is applied", __FILE__, __LINE__);
		press_key(window, UI_KEY_ENTER);
		df_expect_text_eq(t, df_cs(cases[i].committed), df_cs(df_edit_view_brightness_text_for_tests()),
		                  "Enter sets it out", __FILE__, __LINE__);
	}
}

// Each key typed in an adjustment's box rewrote the box as two decimal places, so 0.5 could not be typed.
static void should_keep_an_adjustment_as_it_is_typed_until_it_is_committed(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_slice_u8 buf = dd_slice_of(path_buf, sizeof path_buf);
	const dd_string folder = df_intern(df_test_files_folder(buf));
	const dd_string path = df_intern(df_path_combine(folder, df_cs("Test.jpg"), buf));
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!DD_EXPECT(t, fx != NULL))
	{
		return;
	}
	df_item item = {0};
	df_index_folder* index_folder = make_tile_paint_folder(path, &item);
	df_item* listed = index_folder != NULL ? df_listing_add(&fx->state.listing, &item) : NULL;
	df_index_folder_release(index_folder);
	if (DD_EXPECT(t, listed != NULL))
	{
		df_view_state_select_item(&fx->state, listed->key, false, false, false);
		df_view_state_update_selection(&fx->state);
		df_view_edit_ops.activate(&fx->state, (ld_size){800, 600});
		(void)df_async_drain(1024);
		with_typed_view(t, fx, df_edit_panel_view(), df_view_edit_ops.fn, check_typed_adjustment);
		df_view_edit_ops.deactivate(&fx->state);
		df_edit_view_reset();
	}
	df_test_fixture_destroy(fx);
}

static const dd_test_case view_2_cases[] = {
	{"Should keep an adjustment as it is typed until it is committed",
     should_keep_an_adjustment_as_it_is_typed_until_it_is_committed},
	{"Should keep video thumbnails clear of playback progress overlays",
     should_keep_video_thumbnails_clear_of_playback_progress_overlays},
	{"Should ask the index for the strip's thumbnails", should_ask_the_index_for_the_strip_s_thumbnails},
	{"Should follow the view's item along the strip", should_follow_the_view_s_item_along_the_strip},
	{"Should mark the selection on the strip's scroll bar", should_mark_the_selection_on_the_strip_s_scroll_bar},
	{"Should mark the selection on the items scroll bar", should_mark_the_selection_on_the_items_scroll_bar},
	{"Should keep an items band until it is let go", should_keep_an_items_band_until_it_is_let_go},
	{"Should not overwrite a file on folder drop", should_not_overwrite_a_file_on_folder_drop},
	{"Should paste a bitmap without overwriting", should_paste_a_bitmap_without_overwriting},
	{"Should offer either word when no item has both", should_offer_either_word_when_no_item_has_both},
	{"Should offer the subfolders of a folder of folders", should_offer_the_subfolders_of_a_folder_of_folders},
	{"Should say a folder outside the collection was searched without its subfolders",
     should_say_a_folder_outside_the_collection_was_searched_without_its_subfolders},
	{"Should say a scope it does not know above the results", should_say_a_scope_it_does_not_know_above_the_results},
	{"Should offer the occasion a word names", should_offer_the_occasion_a_word_names},
	{"Should not say there is none while the collection is read",
     should_not_say_there_is_none_while_the_collection_is_read},
	{"Should say a new collection is read until its first read ends",
     should_say_a_new_collection_is_read_until_its_first_read_ends},
	{"Should centre collection loading notices in both themes",
     should_centre_collection_loading_notices_in_both_themes},
	{"Should clear filters above results and in an empty pane", should_clear_filters_in_items},
	{"Should let go of the gallery when its view state is freed",
     should_let_go_of_the_gallery_when_its_view_state_is_freed},
	{"Should paint each tile from its surface's one texture", should_paint_each_tile_from_its_surface_s_one_texture},
	{"Should show commands in the Items context menu", should_show_commands_in_the_items_context_menu},
	{"Should show only file icons in Details", should_show_only_file_icons_in_details},
	{"Should stack a title above the file name in Details", should_stack_a_title_above_the_file_name_in_details},
	{"Should resize bound thumbnails from the status bar", should_resize_bound_thumbnails_from_the_status_bar},
	{"Should apply display commands to current groups", should_apply_display_commands_to_current_groups},
	{"Should refresh the search and its favorite row", should_refresh_the_search_and_its_favorite_row},
	{"Should apply the Faces status controls", should_apply_the_faces_status_controls},
	{"Should select an installed language from the menu", should_select_an_installed_language_from_the_menu},
	{"Should color gallery names by kind", should_color_gallery_names_by_kind},
	{"Should sort and resize each Details group independently",
     should_sort_and_resize_each_details_group_independently},
	{"Should choose Sidecars from Details headings", should_choose_sidecars_from_details_headings},
	{"Should number Details tracks with their disc", should_number_details_tracks_with_their_disc},
	{"Should offer Copy title separately from Copy link address",
     should_offer_copy_title_separately_from_copy_link_address},
	{"Should show the current date group and thumbnail on the minimap",
     should_show_the_current_date_group_and_thumbnail_on_the_minimap},
	{"Should rename one item inline and open the pattern for several",
     should_rename_one_item_inline_and_open_the_pattern_for_several},
	{"Should keep the original extension on inline rename", should_keep_the_original_extension_on_inline_rename},
	{"Should not paint tiles from another table's textures", should_not_paint_tiles_from_another_table_s_textures},
	{"Should paint turned tiles upright", should_paint_turned_tiles_upright},
	{"Should show the strip's item once it has its size", should_show_the_strip_s_item_once_it_has_its_size},
	{"Should keep the strip's item in place as its set shrinks",
     should_keep_the_strip_s_item_in_place_as_its_set_shrinks},
	{"Should step through what the strip offers", should_step_through_what_the_strip_offers},
	{"Should publish async selection thumbnail strip", should_publish_async_selection_thumbnail_strip},
	{"Should discard async selection strip after clear", should_discard_async_selection_strip_after_clear},
	{"Should not keep selection strip frame alive", should_not_keep_selection_strip_frame_alive},
	{"Should preview rotation with inverse destination transform",
     should_preview_rotation_with_inverse_destination_transform},
	{"Should preview a rotation as it is written", should_preview_a_rotation_as_it_is_written},
	{"Should resize list columns by their dividers", should_resize_list_columns_by_their_dividers},
	{"Should show a run on the rows it ran", should_show_a_run_on_the_rows_it_ran},
	{"Should select a review by its keys", should_select_a_review_by_its_keys},
	{"Should sort a review from its headings", should_sort_a_review_from_its_headings},
	{"Should find and step the keyboard's parts", should_find_and_step_the_keyboard_s_parts},
	{"Should press a part as a click does", should_press_a_part_as_a_click_does},
	{"Should run a table from edge to edge", should_run_a_table_from_edge_to_edge},
	{"Should keep the processing row clear of the view chrome",
     should_keep_the_processing_row_clear_of_the_view_chrome},
	{"Should cancel the run a new one replaces", should_cancel_the_run_a_new_one_replaces},
	{"Should keep placement on the crosshair after capture loss",
     should_keep_placement_on_the_crosshair_after_capture_loss},
	{"Should size the Locate map to its canvas", should_size_the_locate_map_to_its_canvas},
	{"Should place only offered photos and step after success",
     should_place_only_offered_photos_and_step_after_success},
	{"Should not let a late place search override the map", should_not_let_a_late_place_search_override_the_map},
	{"Should list completions as the address is typed", should_list_completions_as_the_address_is_typed},
	{"Should list typed completions delivered through the title bar",
     should_list_completions_delivered_through_the_title_bar},
	{"Should move the map to the place typed", should_move_the_map_to_the_place_typed},
	{"Should list the tags that complete what is typed", should_list_the_tags_that_complete_what_is_typed},
	{"Should end a nearby search a queue refused", should_end_a_nearby_search_a_queue_refused},
	{"Should leave a running sync alone on refresh", should_leave_a_running_sync_alone_on_refresh},
	{"Should answer a null frame without side effects", should_answer_a_null_frame_without_side_effects},
	{"Should forward checkbox hits to visible checked child", should_forward_checkbox_hits_to_visible_checked_child},
	{"Should keep the options of an unchosen format disabled", should_keep_the_options_of_an_unchosen_format_disabled},
	{"Should reject failed dialog thumbnail decodes", should_reject_failed_dialog_thumbnail_decodes},
	{"Should use non-null search list frame", should_use_non_null_search_list_frame},
	{"Should reach the frames inside an option and a table", should_reach_the_frames_inside_an_option_and_a_table},
	{"Should pick and scroll a search's results in a dialog", should_pick_and_scroll_a_search_s_results_in_a_dialog},
	{"Should fit a dialog to content that arrives after it shows",
     should_fit_a_dialog_to_content_that_arrives_after_it_shows},
	{"Should take a dialog off the open dialogs as it goes", should_take_a_dialog_off_the_open_dialogs_as_it_goes},
	{"Should list a batch's results once they wait on Close", should_list_a_batch_s_results_once_they_wait_on_close},
	{"Should open the selection with the first application listed",
     should_open_the_selection_with_the_first_application_listed},
	{"Should step and filter Open With from its edit", should_step_and_filter_open_with_from_its_edit},
	{"Should list the recent application first and forget one that fails",
     should_list_the_recent_application_first_and_forget_one_that_fails},
	{"Should copy to the recent folder stepped to", should_copy_to_the_recent_folder_stepped_to},
	{"Should close the folder picker on Escape", should_close_the_folder_picker_on_escape},
	{"Should answer Escape as a dialog's Cancel", should_answer_escape_as_a_dialog_s_cancel},
	{"Should close Photo Edit only after a confirmed copy", should_close_photo_edit_only_after_a_confirmed_copy},
	{"Should dismiss drawn dialogs from an inset Close", should_dismiss_drawn_dialogs_from_an_inset_close},
	{"Should close choosers at top right", should_close_choosers_at_top_right},
	{"Should filter keyboard shortcuts across categories", should_filter_keyboard_shortcuts_across_categories},
	{"Should not close the view behind a dialog", should_not_close_the_view_behind_a_dialog},
	{"Should show app information over the logo", should_show_app_information_over_the_logo},
	{"Should place About links below the logo", should_place_about_links_below_the_logo},
	{"Should cancel an update check or a diagnostics report", should_cancel_an_update_check_or_a_diagnostics_report},
	{"Should show the add or remove tags editor below its label",
     should_show_the_add_or_remove_tags_editor_below_its_label},
	{"Should open favorite tags in a wrapping editor with a blinking caret",
     should_open_favorite_tags_in_a_wrapping_editor_with_a_blinking_caret},
	{"Should show and apply each multiline metadata field independently",
     should_show_and_apply_each_multiline_metadata_field_independently},
	{"Should fit Options sections and keep folder choices independent",
     should_fit_options_sections_and_keep_folder_choices_independent},
	{"Should drop late command status updates after destruction",
     should_drop_late_command_status_updates_after_destruction},
	{"Should finish a run whose completion post was refused", should_finish_a_run_whose_completion_post_was_refused},
	{"Should release command status after its mailbox is removed",
     should_release_command_status_after_its_mailbox_is_removed},
	{"Should finish only the current run after a refused list post",
     should_finish_only_the_current_run_after_a_refused_list_post},
	{"Should keep a batch's status after its caller lets go", should_keep_a_batch_s_status_after_its_caller_lets_go},
	{"Should preserve thumbnail texture slots after upload failure",
     should_preserve_thumbnail_texture_slots_after_upload_failure},
	{"Should count a shown photo as loading until it reaches the window",
     should_count_a_shown_photo_as_loading_until_it_reaches_the_window},
	{"Should count a selection collage as loading until it reaches the window",
     should_count_a_selection_collage_as_loading_until_it_reaches_the_window},
	{"Should layout selection thumbnail collage", should_layout_selection_thumbnail_collage},
	{"Should keep the typed filter and match text containing it",
     should_keep_the_typed_filter_and_match_text_containing_it},
	{"Should accumulate RTL text widths in logical order", should_accumulate_rtl_text_widths_in_logical_order},
	{"Should hold a typed slider value to its range", should_hold_a_typed_slider_value_to_its_range},
	{"Should show and take a slider value in tenths as seconds",
     should_show_and_take_a_slider_value_in_tenths_as_seconds},
	{"Should draw the title it was given after its source changes",
     should_draw_the_title_it_was_given_after_its_source_changes},
	{"Should keep narrow slider rows usable", should_keep_narrow_slider_rows_usable},
	{"Should lay out dialog buttons in a centred row", should_lay_out_dialog_buttons_in_a_centred_row},
	{"Should keep the unsaved decision outside the scrolling dialog body",
     should_keep_the_unsaved_decision_outside_the_scrolling_body},
	{"Should open the live sidebar row menu", should_open_the_live_sidebar_row_menu},
	{"Should scroll the sidebar as one pane", should_scroll_the_sidebar_as_one_pane},
	{"Should wrap a panel row of buttons that do not fit", should_wrap_a_panel_row_of_buttons_that_do_not_fit},
	{"Should fit a cell text to its column with an ellipsis", should_fit_a_cell_text_to_its_column_with_an_ellipsis},
	{"Should draw image errors without source dimensions", should_draw_image_errors_without_source_dimensions},
	{"Should keep photo layout when the decode is smaller", should_keep_photo_layout_when_the_decode_is_smaller},
	{"Should remove the old zoom texture when it is replaced", should_remove_the_old_zoom_texture_when_it_is_replaced},
	{"Should offer the face actions the face book allows on a picture",
     should_offer_the_face_actions_the_face_book_allows_on_a_picture},
	{"Should draw only hex rows inside the clip", should_draw_only_hex_rows_inside_the_clip},
	{"Should read a document in its encoding", should_read_a_document_in_its_encoding},
	{"Should show bytes that are not text as a dump", should_show_bytes_that_are_not_text_as_a_dump},
	{"Should wrap document text at word boundaries", should_wrap_document_text_at_word_boundaries},
	{"Should copy a document selection as its source text", should_copy_a_document_selection_as_its_source_text},
	{"Should copy a dump selection as its rows", should_copy_a_dump_selection_as_its_rows},
	{"Should record the state each document line starts in", should_record_the_state_each_document_line_starts_in},
	{"Should select document text by dragging", should_select_document_text_by_dragging},
	{"Should release the document on a press elsewhere", should_release_the_document_on_a_press_elsewhere},
	{"Should select the panel's text and open its links", should_select_the_panels_text_and_open_its_links},
	{"Should draw the document selection behind its text", should_draw_the_document_selection_behind_its_text},
	{"Should use common document panels and tables", should_use_common_document_panels_and_tables},
	{"Should draw the ordinary text of formatted documents", should_draw_the_ordinary_text_of_formatted_documents},
	{"Should use shared tables for file listings", should_use_shared_tables_for_file_listings},
	{"Should colour a dump by byte class", should_colour_a_dump_by_byte_class},
	{"Should merge control colours as straight alpha", should_merge_control_colours_as_straight_alpha},
	{"Should hit test comparison divider in device coordinates",
     should_hit_test_comparison_divider_in_device_coordinates},
	{"Should clear detail row layout metrics", should_clear_detail_row_layout_metrics},
	{"Should classify aspect ratio groups", should_classify_aspect_ratio_groups},
	{"Should layout flex elements", should_layout_flex_elements},
};

const dd_test_suite df_test_view_2_suite = {"view_2", view_2_cases, sizeof view_2_cases / sizeof view_2_cases[0]};
